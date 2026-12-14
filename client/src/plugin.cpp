// vimp-client.asi: the VISE native plugin. Wires the game (ViseGame), the session,
// the embedded server (when hosting) and the UI together.
#include "config.hpp"
#include "key_guard.hpp"
#include "ui.hpp"
#include "vise_game_impl.hpp"
#include "vise_menu_ext_abi.h"

#include "vimp/discovery.hpp"
#include "vimp/i18n.hpp"
#include "vimp/net.hpp"
#include "vimp/server.hpp"
#include "vimp/session.hpp"

#include <vise.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <dlfcn.h>
#endif

#ifndef VIMP_VERSION
#  define VIMP_VERSION "0.0.0"
#endif

namespace {

using namespace vimp;

// ---------------------------------------------------------------------------
// Paths and logging

std::string module_dir()
{
#ifdef _WIN32
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&module_dir), &mod))
        return ".";
    wchar_t wpath[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(mod, wpath, MAX_PATH);
    if (n == 0)
        return ".";
    char path[MAX_PATH * 3] = {};
    WideCharToMultiByte(CP_UTF8, 0, wpath, static_cast<int>(n), path, sizeof(path) - 1, nullptr, nullptr);
    std::string p = path;
    const auto slash = p.find_last_of("\\/");
    return slash == std::string::npos ? "." : p.substr(0, slash);
#else
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(&module_dir), &info) && info.dli_fname) {
        std::string p = info.dli_fname;
        const auto slash = p.find_last_of('/');
        return slash == std::string::npos ? "." : p.substr(0, slash);
    }
    return ".";
#endif
}

class Logger {
public:
    void open(const std::string& path)
    {
        std::lock_guard<std::mutex> lk(mu_);
        file_.open(path, std::ios::trunc);
    }
    void write(vise::Host host, LogLevel lvl, const std::string& text)
    {
        const char* tag = lvl == LogLevel::Error ? "ERROR" : lvl == LogLevel::Warn ? "WARN" : lvl == LogLevel::Debug ? "debug" : "info";
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (file_) {
                const std::time_t t = std::time(nullptr);
                char ts[16] = {};
                std::strftime(ts, sizeof(ts), "%H:%M:%S", std::localtime(&t));
                file_ << ts << " [" << tag << "] " << text << "\n";
                file_.flush();
            }
        }
        if (host && lvl != LogLevel::Debug) {
            const vise_log_level_t vl = lvl == LogLevel::Error ? VISE_LOG_ERROR
                                        : lvl == LogLevel::Warn ? VISE_LOG_WARN
                                                                : VISE_LOG_INFO;
            host.log(vl, "vimp: " + text);
        }
    }

private:
    std::mutex mu_;
    std::ofstream file_;
};

// ---------------------------------------------------------------------------
// Plugin state

struct Plugin {
    vise::Host host{nullptr};
    vise_handle_t tick{}, hud{}, key{};
    bool has_hud = false;
    bool has_keyboard = false;

    std::string dir;
    std::string ini_path;
    PluginConfig cfg;
    Logger logger;

    std::unique_ptr<ViseGame> game;
    std::unique_ptr<Session> session;
    std::unique_ptr<Ui> ui;
    std::unique_ptr<Server> server;
    std::string hosting_error;
    std::vector<std::string> my_ips;

    std::thread lan_thread;
    std::atomic<bool> lan_busy{false};
    std::mutex lan_mu;
    std::vector<LanServerInfo> lan_results;
    bool lan_searched = false;

    bool auto_connect_done = false;
    bool first_ready_logged = false;
    double last_diag_ms = 0;
    LocalPlayer last_local;

#ifdef _WIN32
    uint8_t poll_down[256] = {};
#endif

    // Work posted from other threads (VISE Menu callbacks) to run on the script tick.
    std::mutex cmd_mu;
    std::vector<std::function<void()>> cmds;
    void post(std::function<void()> fn)
    {
        std::lock_guard<std::mutex> lk(cmd_mu);
        cmds.push_back(std::move(fn));
    }

    // Our page inside VISE Menu (works even when VISE cannot draw a HUD for us).
    KeyGuard key_guard;
    double tick_total_ms = 0;
    double tick_max_ms = 0;
    int tick_count = 0;
    bool input_blocked = false;
    double block_controls_until = 0;

    struct MenuPage {
        const vise_menu_ext_v1* ext = nullptr;
        bool attached = false;
        bool updates = false;
        double next_try_ms = 0;
        double next_refresh_ms = 0;
        vise_menu_ext_handle_t submenu = 0, status = 0, ips = 0, players = 0, search = 0, host = 0,
                               join_last = 0, leave = 0, debug = 0, status_line = 0, language = 0,
                               blips = 0, open_panel = 0;
        vise_menu_ext_handle_t lan[6] = {};
        std::vector<vise_menu_ext_handle_t> all;
    } menu;

    void log(LogLevel lvl, const std::string& text) { logger.write(host, lvl, text); }
};

Plugin* g = nullptr;

void save_config()
{
    if (g && !g->cfg.save(g->ini_path))
        g->log(LogLevel::Warn, "could not save " + g->ini_path);
}

void start_lan_search()
{
    if (!g || g->lan_busy)
        return;
    if (g->lan_thread.joinable())
        g->lan_thread.join();
    g->lan_busy = true;
    g->lan_thread = std::thread([] {
        auto found = discover_lan_servers(1500);
        {
            std::lock_guard<std::mutex> lk(g->lan_mu);
            g->lan_results = std::move(found);
            g->lan_searched = true;
        }
        g->lan_busy = false;
    });
}

void join(const std::string& host, uint16_t port)
{
    g->session->config().name = g->cfg.name;
    g->log(LogLevel::Info, "joining " + host + ":" + std::to_string(port));
    g->session->connect(host, port);
}

void host_game()
{
    if (!g->server) {
        ServerConfig sc;
        sc.port = g->cfg.port;
        sc.name = g->cfg.server_name.empty() ? g->cfg.name + "'s game" : g->cfg.server_name;
        sc.max_players = static_cast<std::size_t>(g->cfg.max_players);
        auto server = std::make_unique<Server>(sc, [](const std::string& s) {
            if (g)
                g->log(LogLevel::Info, "[server] " + s);
        });
        if (!server->start_async()) {
            g->hosting_error = trs("Could not host: ", "No se pudo hostear: ") + server->error();
            g->log(LogLevel::Error, g->hosting_error);
            g->ui->notify(g->hosting_error, now_ms_f());
            return;
        }
        g->server = std::move(server);
        g->hosting_error.clear();
        g->my_ips = describe_addresses(sc.port);
        std::string ips;
        for (const auto& ip : g->my_ips)
            ips += (ips.empty() ? "" : ", ") + ip;
        g->log(LogLevel::Info, "hosting on port " + std::to_string(sc.port) + "; this PC's IPs: " + ips);
        g->ui->notify(tr("Game created. Your friends see it in 'Find LAN games'", "Partida creada. Tus amigos la ven en 'Buscar partidas en la LAN'"), now_ms_f());
    }
    join("127.0.0.1", g->cfg.port);
}

void stop_hosting()
{
    g->session->disconnect(g->game.get(), tr("you closed the game", "cerraste la partida"));
    if (g->server) {
        g->server->stop_async();
        g->server->stop();
        g->server.reset();
    }
}


// ---------------------------------------------------------------------------
// VISE Menu page

constexpr const char* kMenuPage = "vimp_multiplayer";

const vise_menu_ext_v1* resolve_menu_ext()
{
#ifdef _WIN32
    HMODULE mod = GetModuleHandleW(L"vise-menu.asi");
    if (!mod)
        return nullptr;
    auto get_ext = reinterpret_cast<vise_menu_get_ext_v1_fn>(GetProcAddress(mod, "vise_menu_get_ext_v1"));
    if (!get_ext)
        return nullptr;
    const vise_menu_ext_v1* ext = get_ext();
    if (!vise_menu_ext_compatible(ext) || !ext->register_submenu || !ext->register_action ||
        !ext->register_toggle || !ext->unregister_item || !ext->unregister_submenu)
        return nullptr;
    return ext;
#else
    return nullptr;
#endif
}

void VISE_CALL menu_search(void*) { g->post([] { start_lan_search(); }); }
void VISE_CALL menu_host(void*) { g->post([] { host_game(); }); }
void VISE_CALL menu_leave(void*)
{
    g->post([] {
        if (g->server)
            stop_hosting();
        else
            g->session->disconnect(g->game.get(), tr("you disconnected", "te desconectaste"));
    });
}
void VISE_CALL menu_join_last(void*)
{
    g->post([] {
        if (g->cfg.last_host.empty()) {
            g->ui->notify(tr("No saved IP: use F8 -> Join by IP, or last_host in vimp.ini", "No hay IP guardada: usa F8 -> Unirse por IP, o last_host en vimp.ini"), now_ms_f());
            return;
        }
        std::string h;
        uint16_t p = 0;
        split_host_port(g->cfg.last_host, h, p, kDefaultPort);
        join(h, p);
    });
}
void VISE_CALL menu_join_lan(void* user)
{
    const auto idx = static_cast<std::size_t>(reinterpret_cast<uintptr_t>(user));
    g->post([idx] {
        LanServerInfo s;
        {
            std::lock_guard<std::mutex> lk(g->lan_mu);
            if (idx >= g->lan_results.size())
                return;
            s = g->lan_results[idx];
        }
        join(s.address, s.port);
    });
}
void VISE_CALL menu_debug(void*, int32_t on)
{
    g->post([on] {
        g->cfg.debug_overlay = on != 0;
        save_config();
    });
}

void VISE_CALL menu_status_line(void*, int32_t on)
{
    g->post([on] {
        g->cfg.show_status = on != 0;
        save_config();
    });
}
void VISE_CALL menu_blips(void*, int32_t on)
{
    g->post([on] {
        g->cfg.map_blips = on != 0;
        g->session->config().map_blips = g->cfg.map_blips;
        save_config();
    });
}
void apply_language();
void VISE_CALL menu_language(void*, int32_t on)
{
    g->post([on] {
        g->cfg.language = on ? "es" : "en";
        apply_language();
        save_config();
    });
}
void VISE_CALL menu_open_panel(void*)
{
    g->post([] {
        if (!g->ui->panel_open())
            g->ui->toggle_panel();
    });
}

void try_attach_menu(double now)
{
    auto& m = g->menu;
    if (m.attached || now < m.next_try_ms)
        return;
    m.next_try_ms = now + 2000;
    const vise_menu_ext_v1* ext = resolve_menu_ext();
    if (!ext)
        return;
    if (ext->register_submenu(kMenuPage, tr("vimp - Multiplayer", "vimp - Multijugador"),
                              tr("Play online with friends: host, find LAN games or join by IP.",
                                 "Jugar online con amigos: hostear, buscar partidas en la LAN o unirse por IP."),
                              &m.submenu) != VISE_OK)
        return;
    m.ext = ext;
    m.updates = vise_menu_ext_has_item_updates(ext);
    auto add = [&](vise_menu_ext_handle_t h) {
        if (h)
            m.all.push_back(h);
        return h;
    };
    if (m.updates) {
        ext->register_info(kMenuPage, tr("Status", "Estado"), tr("Disconnected", "Desconectado"), &m.status);
        add(m.status);
    }
    ext->register_action(kMenuPage, tr("Find LAN games", "Buscar partidas en la LAN"),
                         tr("Looks for games on your network (Radmin VPN / Hamachi too). Found games show up below.",
                            "Busca partidas en tu red (tambien Radmin VPN / Hamachi). Las encontradas aparecen abajo."),
                         &menu_search, nullptr, &m.search);
    add(m.search);
    for (std::size_t i = 0; i < 6; ++i) {
        ext->register_action(kMenuPage, "-", tr("Join this game", "Entrar a esta partida"), &menu_join_lan,
                             reinterpret_cast<void*>(static_cast<uintptr_t>(i)), &m.lan[i]);
        add(m.lan[i]);
        if (m.updates && m.lan[i])
            ext->set_visible(m.lan[i], 0);
    }
    ext->register_action(kMenuPage, tr("Host a game (LAN)", "Hostear partida (LAN)"),
                         tr("Creates a game on your PC. Your friends find it with 'Find LAN games'.",
                            "Crea una partida en tu PC. Tus amigos la encuentran con 'Buscar partidas en la LAN'."),
                         &menu_host, nullptr, &m.host);
    add(m.host);
    ext->register_action(kMenuPage, tr("Join the last IP", "Unirse a la ultima IP"),
                         tr("Uses the saved IP (F8 -> Join by IP, or last_host in plugins\\vimp.ini).",
                            "Usa la IP guardada (F8 -> Unirse por IP, o last_host en plugins\\vimp.ini)."),
                         &menu_join_last, nullptr, &m.join_last);
    add(m.join_last);
    ext->register_action(kMenuPage, tr("Disconnect / close game", "Desconectar / cerrar partida"),
                         tr("Leaves the game (or closes it if you are the host).", "Sale de la partida (o la cierra si sos el host)."),
                         &menu_leave, nullptr, &m.leave);
    add(m.leave);
    ext->register_action(kMenuPage, tr("Open the vimp menu on screen", "Abrir el menu de vimp en pantalla"),
                         tr("Opens the same menu as the menu key (keys are changed there too).",
                            "Abre el mismo menu que la tecla del menu (ahi tambien se cambian las teclas)."),
                         &menu_open_panel, nullptr, &m.open_panel);
    add(m.open_panel);
    ext->register_toggle(kMenuPage, "Espanol / Spanish", tr("Menu and messages in Spanish.", "Menu y mensajes en espanol."),
                         ui_lang() == Lang::Es ? 1 : 0, &menu_language, nullptr, &m.language);
    add(m.language);
    ext->register_toggle(kMenuPage, tr("Status text always on top", "Texto de estado arriba siempre"),
                         tr("When off, the text at the top left shows only for a while after connecting.",
                            "Si esta apagado, el texto de arriba a la izquierda aparece solo un rato al conectar."),
                         g->cfg.show_status ? 1 : 0, &menu_status_line, nullptr, &m.status_line);
    add(m.status_line);
    ext->register_toggle(kMenuPage, tr("Players on the map", "Jugadores en el mapa"),
                         tr("Shows the other players as a blue dot.", "Muestra a los otros jugadores como un punto azul."),
                         g->cfg.map_blips ? 1 : 0, &menu_blips, nullptr, &m.blips);
    add(m.blips);
    ext->register_toggle(kMenuPage, tr("Player data on screen", "Datos del jugador en pantalla"),
                         tr("Position, heading, speed and vehicle.", "Posicion, rumbo, velocidad y vehiculo."),
                         g->cfg.debug_overlay ? 1 : 0, &menu_debug, nullptr, &m.debug);
    add(m.debug);
    if (m.updates) {
        ext->register_info(kMenuPage, tr("Players", "Jugadores"), "-", &m.players);
        add(m.players);
        ext->register_info(kMenuPage, tr("This PC's IPs", "IPs de esta PC"), "-", &m.ips);
        add(m.ips);
    }
    m.attached = true;
    g->log(LogLevel::Info, "page added in VISE Menu -> Extensions & Custom Menus -> vimp");
}

void refresh_menu(double now)
{
    auto& m = g->menu;
    if (!m.attached || !m.updates || now < m.next_refresh_ms)
        return;
    m.next_refresh_ms = now + 1000;
    const auto* ext = m.ext;
    std::string status = g->session->status_text();
    if (g->server)
        status = "[HOST] " + status;
    ext->set_info_text(m.status, status.c_str());
    std::string ps;
    for (const auto& p : g->session->players())
        ps += (ps.empty() ? "" : ", ") + p.name + " " + std::to_string(p.ping_ms) + "ms";
    ext->set_info_text(m.players, ps.empty() ? "-" : ps.c_str());
    std::string ips;
    for (const auto& ip : describe_addresses(g->cfg.port))
        ips += (ips.empty() ? "" : ", ") + localize(ip);
    ext->set_info_text(m.ips, ips.empty() ? "-" : ips.c_str());
    ext->set_label(m.search, g->lan_busy ? tr("Searching for games...", "Buscando partidas...") : tr("Find LAN games", "Buscar partidas en la LAN"));
    std::vector<LanServerInfo> found;
    {
        std::lock_guard<std::mutex> lk(g->lan_mu);
        found = g->lan_results;
    }
    for (std::size_t i = 0; i < 6; ++i) {
        if (!m.lan[i])
            continue;
        if (i < found.size()) {
            const auto& s = found[i];
            const std::string label = trs("  Join: ", "  Entrar: ") + s.name + " (" + s.address + ") " + std::to_string(s.players) + "/" +
                                      std::to_string(s.max_players);
            ext->set_label(m.lan[i], label.c_str());
            ext->set_visible(m.lan[i], 1);
        } else {
            ext->set_visible(m.lan[i], 0);
        }
    }
}

void detach_menu()
{
    auto& m = g->menu;
    if (!m.attached)
        return;
    if (resolve_menu_ext() == m.ext) {
        for (auto h : m.all)
            m.ext->unregister_item(h);
        m.ext->unregister_submenu(m.submenu);
    }
    m = {};
}

UiActions make_actions()
{
    UiActions a;
    a.search_lan = start_lan_search;
    a.host = host_game;
    a.stop_hosting = stop_hosting;
    a.join = join;
    a.disconnect = [] { g->session->disconnect(g->game.get(), tr("you disconnected", "te desconectaste")); };
    a.save_config = save_config;
    a.apply_config = [] {
        g->session->config().map_blips = g->cfg.map_blips;
        apply_language();
    };
    return a;
}

// Switches the language; the VISE Menu page is built again with the new texts.
void apply_language()
{
    const Lang l = parse_lang(g->cfg.language);
    const bool changed = l != ui_lang();
    set_ui_lang(l);
    if (changed && g->menu.attached) {
        detach_menu();
        g->menu.next_try_ms = 0;
    }
}

// ---------------------------------------------------------------------------
// Keyboard

#ifdef _WIN32
char32_t char_for_key(uint32_t vk, const BYTE* state)
{
    wchar_t buf[4] = {};
    const UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    const int n = ToUnicode(vk, scan, state, buf, 4, 0x4 /* do not change keyboard state */);
    if (n == 1 && buf[0] >= 0x20)
        return static_cast<char32_t>(buf[0]);
    return 0;
}

bool our_window_focused()
{
    HWND w = GetForegroundWindow();
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    return pid == GetCurrentProcessId();
}

// Used when VISE does not give us keyboard callbacks (no overlay on this runner).
void poll_keyboard()
{
    if (!our_window_focused())
        return;
    BYTE state[256] = {};
    for (int vk = 0; vk < 256; ++vk)
        state[vk] = (GetAsyncKeyState(vk) & 0x8000) ? 0x80 : 0;
    state[VK_CAPITAL] = (GetKeyState(VK_CAPITAL) & 1) ? 1 : 0;
    for (int vk = 0x08; vk < 0xE0; ++vk) {
        if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || (vk >= VK_LSHIFT && vk <= VK_RMENU))
            continue;
        const bool down = (state[vk] & 0x80) != 0;
        if (down && !g->poll_down[vk]) {
            KeyEvent ev;
            ev.vk = static_cast<uint32_t>(vk);
            ev.down = true;
            ev.shift = (state[VK_SHIFT] & 0x80) != 0;
            ev.ctrl = (state[VK_CONTROL] & 0x80) != 0;
            ev.alt = (state[VK_MENU] & 0x80) != 0;
            ev.ch = char_for_key(static_cast<uint32_t>(vk), state);
            g->ui->push_key(ev);
        }
        g->poll_down[vk] = down ? 1 : 0;
    }
}
#endif

void VISE_CALL on_key(void*, uint32_t vk, int32_t down, uint32_t modifiers)
{
    try {
        if (!g || !g->ui)
            return;
        KeyEvent ev;
        ev.vk = vk;
        ev.down = down != 0;
        ev.shift = (modifiers & VISE_KEY_MOD_SHIFT) != 0;
        ev.ctrl = (modifiers & VISE_KEY_MOD_CTRL) != 0;
        ev.alt = (modifiers & VISE_KEY_MOD_ALT) != 0;
        ev.repeat = (modifiers & VISE_KEY_MOD_REPEAT) != 0;
#ifdef _WIN32
        if (ev.down) {
            BYTE state[256] = {};
            if (GetKeyboardState(state))
                ev.ch = char_for_key(vk, state);
        }
#else
        if (vk >= 0x20 && vk < 0x7F)
            ev.ch = static_cast<char32_t>(ev.shift || vk < 0x41 ? vk : vk + 32);
#endif
        g->ui->push_key(ev);
    } catch (...) {
    }
}

// ---------------------------------------------------------------------------
// Tick (game script thread) and HUD (overlay thread)

void VISE_CALL on_tick(void*, double)
{
    try {
        if (!g)
            return;
        const double now = now_ms_f();
#ifdef _WIN32
        if (!g->has_keyboard)
            poll_keyboard();
#endif
        {
            std::vector<std::function<void()>> cmds;
            {
                std::lock_guard<std::mutex> lk(g->cmd_mu);
                cmds.swap(g->cmds);
            }
            for (auto& c : cmds)
                c();
        }
        try_attach_menu(now);
        refresh_menu(now);

        UiModel model;
        model.version = VIMP_VERSION;
        model.hosting = g->server != nullptr;
        model.hosting_error = g->hosting_error;
        model.my_ips = g->my_ips;
        model.has_keyboard = g->has_keyboard;
        model.searching = g->lan_busy;
        {
            std::lock_guard<std::mutex> lk(g->lan_mu);
            model.lan_results = g->lan_results;
            model.lan_searched = g->lan_searched;
        }

        const bool ready = g->game->ready();
        model.natives_live = g->host.has_natives();
        model.can_create_peds = g->game->can_create_peds();
        model.can_create_vehicles = g->game->can_create_vehicles();
        if (ready) {
            model.local = g->game->read_local();
            if (!g->first_ready_logged) {
                g->first_ready_logged = true;
                const auto& lp = model.local;
                char buf[256];
                std::snprintf(buf, sizeof(buf), "player ready: pos (%.1f, %.1f, %.1f) heading %.2f rad model 0x%016llX",
                              lp.pos.x, lp.pos.y, lp.pos.z, lp.heading, static_cast<unsigned long long>(lp.model));
                g->log(LogLevel::Info, buf);
            }
            // Every 10 s, one diagnostic line (useful in the logs players send back).
            if (now - g->last_diag_ms > 10000) {
                g->last_diag_ms = now;
                const auto& lp = model.local;
                char buf[256];
                std::snprintf(buf, sizeof(buf), "state: pos (%.1f, %.1f, %.1f) speed %.1f vehicle %s seat %d | %s",
                              lp.pos.x, lp.pos.y, lp.pos.z, length(lp.vel), lp.vehicle.valid() ? "yes" : "no",
                              lp.seat, g->session->status_text().c_str());
                g->log(LogLevel::Debug, buf);
                const std::string perf = g->session->take_perf_report();
                if (!perf.empty())
                    g->log(LogLevel::Debug, perf);
                if (g->tick_count > 0) {
                    std::snprintf(buf, sizeof(buf), "vimp tick: %.2f ms average, max %.1f ms (%d ticks)",
                                  g->tick_total_ms / g->tick_count, g->tick_max_ms, g->tick_count);
                    g->log(LogLevel::Debug, buf);
                }
                g->tick_total_ms = 0;
                g->tick_max_ms = 0;
                g->tick_count = 0;
            }
            if (!g->auto_connect_done && !g->cfg.auto_connect.empty()) {
                g->auto_connect_done = true;
                if (g->cfg.auto_connect == "lan") {
                    start_lan_search();
                } else {
                    std::string h;
                    uint16_t p = 0;
                    split_host_port(g->cfg.auto_connect, h, p, kDefaultPort);
                    join(h, p);
                }
            }
        }
        // Auto-join the first LAN result when auto_connect=lan.
        if (g->cfg.auto_connect == "lan" && g->session->state() == SessionState::Offline && model.lan_searched &&
            !model.lan_results.empty() && g->auto_connect_done) {
            g->auto_connect_done = true;
            g->cfg.auto_connect = "lan-done";
            join(model.lan_results.front().address, model.lan_results.front().port);
        }

        g->session->tick(*g->game, now);
        UiActions actions = make_actions();
        g->ui->tick(*g->session, model, actions, now);

        // While the menu or the chat is open the game must not get the keys:
        // hide the keyboard from the runner and switch off the player's controls.
        const bool block = g->ui->wants_input();
        if (block != g->input_blocked) {
            g->input_blocked = block;
            g->key_guard.set_active(block);
            if (!block)
                g->block_controls_until = now + 300;   // let Enter / Esc be released first
        }
        if (ready && (block || now < g->block_controls_until))
            g->game->block_controls();
        const double spent = now_ms_f() - now;
        g->tick_total_ms += spent;
        g->tick_max_ms = std::max(g->tick_max_ms, spent);
        ++g->tick_count;
    } catch (const std::exception& e) {
        if (g)
            g->log(LogLevel::Error, std::string("exception in tick: ") + e.what());
    } catch (...) {
        if (g)
            g->log(LogLevel::Error, "unknown exception in tick");
    }
}

void VISE_CALL on_hud(void*, const vise_draw_api_v1* draw)
{
    try {
        if (!g || !g->ui || !draw || draw->size < sizeof(vise_draw_api_v1))
            return;
        const float sx = draw->viewport_width / 1920.f;
        const float sy = draw->viewport_height / 1080.f;
        if (sx <= 0.f || sy <= 0.f)
            return;
        for (const auto& c : g->ui->frame()) {
            if (c.kind == DrawCmd::Kind::Rect) {
                if (draw->draw_rect)
                    draw->draw_rect(draw->ctx, c.x * sx, c.y * sy, c.w * sx, c.h * sy, c.r, c.g, c.b, c.a, 4.f);
            } else if (draw->draw_text) {
                draw->draw_text(draw->ctx, c.x * sx, c.y * sy, vise_str_view_t{c.text.data(), c.text.size()},
                                c.scale * sy, c.r, c.g, c.b, c.a, c.align);
            }
        }
    } catch (...) {
    }
}

bool host_usable(const vise_host_api_v1* host)
{
    // We accept any ABI 1.x host from 1.1 on and use newer features only if present,
    // so the plugin also loads on older VISE builds.
    return host && host->abi_major == VISE_ABI_MAJOR && host->abi_minor >= 1 &&
           host->size >= offsetof(vise_host_api_v1, invoke_native) + sizeof(host->invoke_native) && host->log &&
           host->register_tick && host->unregister_tick && host->query_capability;
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    try {
        if (!host_usable(host))
            return VISE_ERR_ABI_MISMATCH;
        if (g)
            return VISE_ERR_ALREADY_REGISTERED;
        if (const auto st = vise::fill_info(info, "vimp-client", VIMP_VERSION, "vimp"); st != VISE_OK)
            return st;
        info->abi_minor = std::min<uint16_t>(VISE_ABI_MINOR, host->abi_minor);

        g = new Plugin();
        g->host = vise::Host(host);
        g->dir = module_dir();
        g->ini_path = g->dir + "/vimp.ini";
        g->logger.open(g->dir + "/vimp.log");
        if (!g->cfg.load(g->ini_path)) {
            g->cfg.language = "en";
            save_config(); // write the defaults so the player can find and edit them
        }
        set_ui_lang(parse_lang(g->cfg.language));
        g->log(LogLevel::Info, std::string("vimp ") + VIMP_VERSION + " loaded (protocol v" +
                                   std::to_string(kProtocolVersion) + ", VISE ABI " + std::to_string(host->abi_major) +
                                   "." + std::to_string(host->abi_minor) + ")");
        vise_target_image_info_v1 img{};
        img.size = sizeof(img);
        if (g->host.target_image(&img) == VISE_OK)
            g->log(LogLevel::Info, "game: build " + std::string(img.build.data ? img.build.data : "", img.build.len));
        else
            g->log(LogLevel::Warn, "VISE did not recognize the game executable (natives not available)");

        g->game = std::make_unique<ViseGame>(g->host, [](LogLevel l, const std::string& s) {
            if (g)
                g->log(l, s);
        });
        SessionConfig sc;
        sc.name = g->cfg.name;
        sc.remote_ped_model = g->cfg.ped_model;
        sc.sync_world = g->cfg.sync_world;
        sc.mod_version = VIMP_VERSION;
        sc.map_blips = g->cfg.map_blips;
        sc.join_near_host = g->cfg.join_near_host;
        sc.share_world = g->cfg.share_world;
        sc.sync_outfits = g->cfg.sync_outfits;
        sc.use_player_model = g->cfg.use_player_model;
        sc.sync_bodies = g->cfg.sync_bodies;
        g->game->set_blip_look(g->cfg.blip_style, g->cfg.blip_colour, g->cfg.blip_scale);
        g->log(LogLevel::Info, "keyboard block for the game: " + g->key_guard.install());
        g->session = std::make_unique<Session>(sc);
        g->ui = std::make_unique<Ui>(g->cfg);

        if (const auto st = g->host.register_tick(&on_tick, nullptr, &g->tick); st != VISE_OK) {
            g->log(LogLevel::Error, std::string("register_tick failed: ") + vise_status_name(st));
            delete g;
            g = nullptr;
            return st;
        }
        if (g->host.has_overlay_draw() && g->host.register_hud(&on_hud, nullptr, &g->hud) == VISE_OK)
            g->has_hud = true;
        if (g->host.has_keyboard() && g->host.register_key(&on_key, nullptr, &g->key) == VISE_OK)
            g->has_keyboard = true;
        g->log(LogLevel::Info, std::string("screen drawing: ") + (g->has_hud ? "yes" : "NO") +
                                   ", VISE keyboard: " + (g->has_keyboard ? "yes" : "no (polling keys)") +
                                   ", natives: " + (g->host.has_natives() ? "yes" : "no") +
                                   ", language: " + g->cfg.language);
        g->log(LogLevel::Info, "config: " + g->ini_path + " | log: " + g->dir + "/vimp.log");
        return VISE_OK;
    } catch (...) {
        delete g;
        g = nullptr;
        return VISE_ERR_INTERNAL;
    }
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    try {
        if (!g || g->host.get() != host)
            return;
        if (vise_handle_valid(g->key))
            (void)g->host.unregister_key(g->key);
        if (vise_handle_valid(g->hud))
            (void)g->host.unregister_hud(g->hud);
        if (vise_handle_valid(g->tick))
            (void)g->host.unregister_tick(g->tick);
        detach_menu();
        g->key_guard.uninstall();
        if (g->game)
            g->game->shutdown_pose();
        if (g->session)
            g->session->disconnect(nullptr, "the game closed");
        if (g->server) {
            g->server->stop_async();
            g->server->stop();
        }
        if (g->lan_thread.joinable())
            g->lan_thread.join();
        g->log(LogLevel::Info, "vimp unloaded");
        delete g;
        g = nullptr;
    } catch (...) {
    }
}
