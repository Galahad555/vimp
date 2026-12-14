#include "ui.hpp"

#include "vimp/i18n.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace vimp {

namespace {

constexpr uint32_t kVkBack = 0x08, kVkEnter = 0x0D, kVkEsc = 0x1B, kVkUp = 0x26, kVkDown = 0x28;
constexpr double kChatShowMs = 15000;

void text(std::vector<DrawCmd>& out, float x, float y, const std::string& s, float scale = 1.f,
          float r = 1, float g = 1, float b = 1, float a = 1, int align = 0)
{
    DrawCmd c;
    c.kind = DrawCmd::Kind::Text;
    c.x = x;
    c.y = y;
    c.text = s;
    c.scale = scale;
    c.r = r;
    c.g = g;
    c.b = b;
    c.a = a;
    c.align = align;
    out.push_back(std::move(c));
}

void rect(std::vector<DrawCmd>& out, float x, float y, float w, float h, float r, float g, float b, float a)
{
    DrawCmd c;
    c.kind = DrawCmd::Kind::Rect;
    c.x = x;
    c.y = y;
    c.w = w;
    c.h = h;
    c.r = r;
    c.g = g;
    c.b = b;
    c.a = a;
    out.push_back(std::move(c));
}

std::string fmt(const char* f, double a, double b, double c)
{
    char buf[128];
    std::snprintf(buf, sizeof(buf), f, a, b, c);
    return buf;
}

} // namespace

std::string to_utf8(const std::u32string& s)
{
    std::string out;
    for (char32_t c : s) {
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
        } else if (c < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (c >> 6)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else if (c < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (c >> 12)));
            out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (c >> 18)));
            out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        }
    }
    return out;
}

std::u32string from_utf8(const std::string& s)
{
    std::u32string out;
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        char32_t cp = 0;
        int n = 0;
        if (c < 0x80) {
            cp = c;
            n = 1;
        } else if ((c >> 5) == 6) {
            cp = c & 0x1F;
            n = 2;
        } else if ((c >> 4) == 14) {
            cp = c & 0x0F;
            n = 3;
        } else {
            cp = c & 0x07;
            n = 4;
        }
        for (int k = 1; k < n && i + k < s.size(); ++k)
            cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
        out.push_back(cp);
        i += static_cast<std::size_t>(n);
    }
    return out;
}

void Ui::push_key(const KeyEvent& ev)
{
    std::lock_guard<std::mutex> lk(mu_);
    if (keys_.size() < 256)
        keys_.push_back(ev);
}

std::vector<DrawCmd> Ui::frame() const
{
    std::lock_guard<std::mutex> lk(mu_);
    return frame_;
}

void Ui::notify(const std::string& t, double now_ms)
{
    notice_ = t;
    notice_until_ = now_ms + 6000;
}

std::vector<Ui::RowDef> Ui::rows(const Session& session, const UiModel& model) const
{
    std::vector<RowDef> r;
    const bool online = session.state() != SessionState::Offline;
    if (!online) {
        r.push_back({Row::Search, model.searching ? trs("Searching for LAN games...", "Buscando partidas en la LAN...") : trs("Find LAN games", "Buscar partidas en la LAN")});
        for (std::size_t i = 0; i < model.lan_results.size(); ++i) {
            const auto& s = model.lan_results[i];
            r.push_back({Row::LanResult,
                         "   > " + s.name + "  (" + s.address + ":" + std::to_string(s.port) + ")  " +
                             std::to_string(s.players) + "/" + std::to_string(s.max_players),
                         i});
        }
        if (model.lan_searched && !model.searching && model.lan_results.empty())
            r.push_back({Row::LanResult, trs("   (no games found)", "   (no se encontro ninguna partida)"), static_cast<std::size_t>(-1)});
        r.push_back({Row::Host, model.hosting ? trs("Hosting: join my game", "Hosteando: entrar a mi partida") : trs("Host a game (LAN)", "Hostear partida (LAN)")});
        const std::string ip = editing_ == Field::Ip ? to_utf8(edit_) + "_" : (cfg_.last_host.empty() ? trs("(type the IP)", "(escribi la IP)") : cfg_.last_host);
        r.push_back({Row::Join, trs("Join by IP: ", "Unirse por IP: ") + ip});
        const std::string nm = editing_ == Field::Name ? to_utf8(edit_) + "_" : cfg_.name;
        r.push_back({Row::Name, trs("Name: ", "Nombre: ") + nm});
    } else {
        r.push_back({Row::Disconnect, model.hosting ? trs("Close my game", "Cerrar mi partida") : trs("Disconnect", "Desconectarme")});
    }
    const auto key_label = [&](Capture c, const Hotkey& k) {
        return capture_ == c ? trs("(press the new key, Esc cancels)", "(apreta la tecla nueva, Esc cancela)") : k.to_string();
    };
    const auto yes_no = [](bool on) { return on ? trs("ON", "SI") : trs("OFF", "NO"); };
    r.push_back({Row::Language, trs("Language: ", "Idioma: ") + lang_name(ui_lang())});
    r.push_back({Row::MenuKey, trs("Menu key: ", "Tecla del menu: ") + key_label(Capture::Menu, cfg_.menu_key)});
    r.push_back({Row::ChatKey, trs("Chat key: ", "Tecla del chat: ") + key_label(Capture::Chat, cfg_.chat_key)});
    r.push_back({Row::Status, trs("Status text always on top: ", "Texto de estado arriba siempre: ") + yes_no(cfg_.show_status)});
    r.push_back({Row::Blips, trs("Players on the map: ", "Jugadores en el mapa: ") + yes_no(cfg_.map_blips)});
    r.push_back({Row::Debug, trs("Player data on screen: ", "Datos del jugador en pantalla: ") + yes_no(cfg_.debug_overlay)});
    return r;
}

void Ui::activate(const RowDef& row, Session& session, const UiModel& model, UiActions& actions)
{
    switch (row.kind) {
    case Row::Search:
        if (!model.searching && actions.search_lan)
            actions.search_lan();
        break;
    case Row::LanResult:
        if (row.lan_index < model.lan_results.size() && actions.join) {
            const auto& s = model.lan_results[row.lan_index];
            actions.join(s.address, s.port);
            panel_open_ = false;
        }
        break;
    case Row::Host:
        if (actions.host)
            actions.host();
        panel_open_ = false;
        break;
    case Row::Join:
        editing_ = Field::Ip;
        edit_ = from_utf8(cfg_.last_host);
        break;
    case Row::Name:
        editing_ = Field::Name;
        edit_ = from_utf8(cfg_.name);
        break;
    case Row::Disconnect:
        if (model.hosting && actions.stop_hosting)
            actions.stop_hosting();
        else if (actions.disconnect)
            actions.disconnect();
        break;
    case Row::Language:
        cfg_.language = ui_lang() == Lang::En ? "es" : "en";
        set_ui_lang(parse_lang(cfg_.language));
        if (actions.apply_config)
            actions.apply_config();
        if (actions.save_config)
            actions.save_config();
        break;
    case Row::MenuKey:
        capture_ = Capture::Menu;
        break;
    case Row::ChatKey:
        capture_ = Capture::Chat;
        break;
    case Row::Status:
        cfg_.show_status = !cfg_.show_status;
        if (actions.save_config)
            actions.save_config();
        break;
    case Row::Blips:
        cfg_.map_blips = !cfg_.map_blips;
        if (actions.apply_config)
            actions.apply_config();
        if (actions.save_config)
            actions.save_config();
        break;
    case Row::Debug:
        cfg_.debug_overlay = !cfg_.debug_overlay;
        if (actions.save_config)
            actions.save_config();
        break;
    }
    (void)session;
}

namespace {
bool matches(const KeyEvent& ev, const Hotkey& k)
{
    return k.valid() && ev.vk == k.vk && ev.ctrl == k.ctrl && ev.alt == k.alt && ev.shift == k.shift;
}
} // namespace

void Ui::handle_key(const KeyEvent& ev, Session& session, const UiModel& model, UiActions& actions)
{
    if (!ev.down || (ev.repeat && !(chat_open_ || editing_ != Field::None)))
        return;

    // Waiting for a new hotkey.
    if (capture_ != Capture::None) {
        if (is_modifier_key(ev.vk))
            return;
        if (ev.vk == kVkEsc) {
            capture_ = Capture::None;
            return;
        }
        if (ev.vk == kVkEnter || ev.vk == kVkUp || ev.vk == kVkDown || ev.vk == kVkBack) {
            notify(tr("That key moves around the menu, pick another one", "Esa tecla se usa para moverse en el menu, elegi otra"), now_);
            return;
        }
        Hotkey k{ev.vk, ev.ctrl, ev.shift, ev.alt};
        Hotkey& target = capture_ == Capture::Menu ? cfg_.menu_key : cfg_.chat_key;
        const Hotkey& other = capture_ == Capture::Menu ? cfg_.chat_key : cfg_.menu_key;
        if (k == other) {
            notify(k.to_string() + tr(" is already used for something else", " ya se usa para otra cosa"), now_);
            return;
        }
        target = k;
        capture_ = Capture::None;
        notify(trs("Done: ", "Listo: ") + k.to_string(), now_);
        if (actions.save_config)
            actions.save_config();
        return;
    }

    // Typing into a field.
    if (chat_open_ || editing_ != Field::None) {
        if (ev.vk == kVkEsc) {
            chat_open_ = false;
            editing_ = Field::None;
            edit_.clear();
            return;
        }
        if (ev.vk == kVkBack) {
            if (!edit_.empty())
                edit_.pop_back();
            return;
        }
        if (ev.vk == kVkEnter) {
            const std::string value = to_utf8(edit_);
            if (chat_open_) {
                if (!value.empty())
                    session.send_chat(value);
                chat_open_ = false;
            } else if (editing_ == Field::Ip) {
                cfg_.last_host = value;
                if (actions.save_config)
                    actions.save_config();
                if (!value.empty() && actions.join) {
                    std::string h;
                    uint16_t p = 0;
                    split_host_port(value, h, p, kDefaultPort);
                    actions.join(h, p);
                    panel_open_ = false;
                }
            } else if (editing_ == Field::Name) {
                const std::string n = sanitize_text(value, kMaxNameLen);
                if (!n.empty()) {
                    cfg_.name = n;
                    session.config().name = n;
                    if (actions.save_config)
                        actions.save_config();
                }
            }
            editing_ = Field::None;
            edit_.clear();
            return;
        }
        const std::size_t max_len = chat_open_ ? kMaxChatLen : (editing_ == Field::Ip ? 64 : kMaxNameLen);
        if (ev.ch >= 0x20 && ev.ch != 0x7F && edit_.size() < max_len)
            edit_.push_back(ev.ch);
        return;
    }

    if (matches(ev, cfg_.menu_key)) {
        panel_open_ = !panel_open_;
        selected_ = 0;
        return;
    }
    if (panel_open_) {
        const auto list = rows(session, model);
        const int n = static_cast<int>(list.size());
        if (ev.vk == kVkEsc || ev.vk == kVkBack) {
            panel_open_ = false;
        } else if (ev.vk == kVkUp) {
            selected_ = (selected_ + n - 1) % std::max(n, 1);
        } else if (ev.vk == kVkDown) {
            selected_ = (selected_ + 1) % std::max(n, 1);
        } else if (ev.vk == kVkEnter && selected_ < n) {
            activate(list[static_cast<std::size_t>(selected_)], session, model, actions);
        }
        return;
    }
    if (matches(ev, cfg_.chat_key) && session.state() == SessionState::Online) {
        chat_open_ = true;
        edit_.clear();
    }
}

void Ui::tick(Session& session, const UiModel& model, UiActions& actions, double now)
{
    now_ = now;
    std::vector<KeyEvent> keys;
    {
        std::lock_guard<std::mutex> lk(mu_);
        keys.swap(keys_);
    }
    for (const auto& k : keys)
        handle_key(k, session, model, actions);
    const int n = static_cast<int>(rows(session, model).size());
    if (selected_ >= n)
        selected_ = std::max(0, n - 1);
    build(session, model, now);
}

void Ui::build(const Session& session, const UiModel& model, double now)
{
    std::vector<DrawCmd> out;
    const float s = cfg_.ui_scale;

    // Status line, top left. Shown for a while after the game starts and after
    // each change (connecting, online, offline), always while connecting, or all
    // the time if the player wants it.
    if (status_until_ < 0)
        status_until_ = now + 20000;
    if (session.state() != last_state_) {
        last_state_ = session.state();
        status_until_ = now + 8000;
    }
    const bool show_status = cfg_.show_status || panel_open_ || now < status_until_ ||
                             session.state() == SessionState::Connecting ||
                             session.state() == SessionState::Reconnecting;
    if (show_status) {
        std::string status;
        switch (session.state()) {
        case SessionState::Offline:
            status = "vimp " + model.version + " - " + cfg_.menu_key.to_string() + tr(": play online", ": jugar online");
            if (!session.last_error().empty())
                status += "  (" + session.last_error() + ")";
            break;
        case SessionState::Connecting:
        case SessionState::Reconnecting:
            status = "vimp - " + session.status_text();
            break;
        case SessionState::Online:
            status = "vimp - " + session.server_name() + " - " + std::to_string(session.players().size()) +
                     tr(" players - ping ", " jugadores - ping ") + std::to_string(session.rtt_ms()) + " ms - " +
                     cfg_.chat_key.to_string() + ": chat, " + cfg_.menu_key.to_string() + ": menu";
            break;
        }
        if (model.hosting)
            status += "  [HOST]";
        rect(out, 12, 10, 980 * s, 30 * s, 0, 0, 0, 0.45f);
        text(out, 20, 14, status, 0.9f * s, 1, 1, 1, 0.95f);
    }

    // H1 debug overlay: what the plugin reads from the game.
    if (cfg_.debug_overlay) {
        float y = (show_status ? 48 : 10) * s;
        rect(out, 12, y, 520 * s, 150 * s, 0, 0, 0, 0.45f);
        y += 6;
        const auto& lp = model.local;
        if (!model.natives_live) {
            text(out, 20, y, tr("natives: NOT available (VISE without the game?)", "natives: NO disponibles (VISE sin juego?)"), 0.8f * s, 1, 0.5f, 0.4f);
        } else if (!lp.valid) {
            text(out, 20, y, tr("waiting for the player...", "esperando al jugador..."), 0.8f * s);
        } else {
            text(out, 20, y, fmt("pos  %.2f  %.2f  %.2f", lp.pos.x, lp.pos.y, lp.pos.z), 0.8f * s);
            y += 22 * s;
            text(out, 20, y,
                 fmt(tr("heading %.1f deg   speed %.2f m/s   health %.0f", "rumbo %.1f grados   vel %.2f m/s   vida %.0f"), lp.heading * 57.29578f, length(lp.vel),
                     lp.health),
                 0.8f * s);
            y += 22 * s;
            char buf[160];
            if (lp.vehicle.valid())
                std::snprintf(buf, sizeof(buf), tr("vehicle: yes, seat %d, model 0x%016llX", "vehiculo: si, asiento %d, modelo 0x%016llX"), lp.seat,
                              static_cast<unsigned long long>(lp.vehicle_model));
            else
                std::snprintf(buf, sizeof(buf), tr("vehicle: no%s", "vehiculo: no%s"), (lp.flags & kPfEnteringVehicle) ? tr(" (getting in)", " (subiendo)") : "");
            text(out, 20, y, buf, 0.8f * s);
            y += 22 * s;
            std::snprintf(buf, sizeof(buf), tr("model 0x%016llX  flags %02X", "modelo 0x%016llX  flags %02X"), static_cast<unsigned long long>(lp.model),
                          lp.flags);
            text(out, 20, y, buf, 0.8f * s);
            y += 22 * s;
            text(out, 20, y,
                 trs("create peds: ", "crear peds: ") + (model.can_create_peds ? tr("yes", "si") : "NO") +
                     tr("   create cars: ", "   crear autos: ") + (model.can_create_vehicles ? tr("yes", "si") : "NO") +
                     tr("   keyboard: ", "   teclado: ") + (model.has_keyboard ? tr("yes", "si") : tr("polling", "sondeo")),
                 0.8f * s, 0.8f, 0.9f, 1.f);
        }
    }

    // Name tags.
    if (cfg_.name_tags) {
        for (const auto& t : session.name_tags()) {
            const float x = t.at.x * 1920.f;
            const float y = t.at.y * 1080.f;
            const float alpha = std::clamp(1.f - t.distance / 80.f, 0.35f, 1.f);
            text(out, x, y - 20, t.name, 0.9f * s, 1, 1, 1, alpha, 1);
        }
    }

    // Chat, bottom left.
    {
        const auto& chat = session.chat();
        std::vector<const ChatLine*> show;
        for (auto it = chat.rbegin(); it != chat.rend() && show.size() < 8; ++it)
            if (chat_open_ || now - it->time_ms < kChatShowMs)
                show.push_back(&*it);
        float y = 1080.f - 160.f * s - static_cast<float>(show.size()) * 24.f * s;
        if (!show.empty() || chat_open_)
            rect(out, 12, y - 6, 760 * s, static_cast<float>(show.size()) * 24.f * s + (chat_open_ ? 36.f * s : 8.f),
                 0, 0, 0, 0.35f);
        for (auto it = show.rbegin(); it != show.rend(); ++it) {
            const ChatLine& c = **it;
            if (c.from.empty())
                text(out, 20, y, c.text, 0.85f * s, 1.f, 0.85f, 0.4f);
            else
                text(out, 20, y, c.from + ": " + c.text, 0.85f * s);
            y += 24 * s;
        }
        if (chat_open_)
            text(out, 20, y + 4, trs("Say: ", "Decir: ") + to_utf8(edit_) + "_", 0.9f * s, 0.6f, 1.f, 0.6f);
    }

    // Notice in the middle top.
    if (!notice_.empty() && now < notice_until_) {
        rect(out, 960 - 420 * s, 60, 840 * s, 36 * s, 0, 0, 0, 0.6f);
        text(out, 960, 66, notice_, 1.0f * s, 1, 1, 0.6f, 1, 1);
    }

    // F8 panel.
    if (panel_open_) {
        const auto list = rows(session, model);
        const float w = 760 * s;
        const float row_h = 34 * s;
        const float h = 120 * s + row_h * static_cast<float>(list.size()) + 90 * s;
        const float x0 = 960 - w / 2;
        const float y0 = 540 - h / 2;
        rect(out, x0, y0, w, h, 0.03f, 0.05f, 0.09f, 0.9f);
        rect(out, x0, y0, w, 46 * s, 0.85f, 0.25f, 0.55f, 0.95f);
        text(out, x0 + 16, y0 + 10 * s, tr("vimp - multiplayer", "vimp - multijugador"), 1.1f * s);
        float y = y0 + 58 * s;
        text(out, x0 + 16, y, session.status_text(), 0.8f * s, 0.8f, 0.85f, 0.9f);
        y += 28 * s;
        if (model.hosting && !model.my_ips.empty()) {
            std::string ips;
            for (const auto& ip : model.my_ips)
                ips += (ips.empty() ? "" : "   ") + localize(ip);
            text(out, x0 + 16, y, trs("Your friends join with: ", "Tus amigos entran con: ") + ips, 0.8f * s, 0.7f, 1.f, 0.7f);
        } else if (!model.hosting_error.empty()) {
            text(out, x0 + 16, y, model.hosting_error, 0.8f * s, 1.f, 0.5f, 0.4f);
        }
        y += 34 * s;
        for (std::size_t i = 0; i < list.size(); ++i) {
            const bool sel = static_cast<int>(i) == selected_;
            if (sel)
                rect(out, x0 + 8, y - 4, w - 16, row_h - 2, 0.25f, 0.45f, 0.85f, 0.8f);
            text(out, x0 + 20, y, list[i].label, 0.95f * s);
            y += row_h;
        }
        y += 10 * s;
        // Player list when online.
        if (session.state() == SessionState::Online) {
            std::string ps;
            for (const auto& p : session.players())
                ps += (ps.empty() ? "" : "   ") + p.name + " (" + std::to_string(p.ping_ms) + " ms)";
            text(out, x0 + 16, y, trs("Players: ", "Jugadores: ") + ps, 0.8f * s, 0.85f, 0.85f, 0.85f);
            y += 26 * s;
        }
        text(out, x0 + 16, y,
             editing_ != Field::None ? trs("Type, then Enter to confirm, Esc to cancel", "Escribi y Enter para confirmar, Esc para cancelar")
                                     : trs("Arrows to pick, Enter to accept, ", "Flechas para elegir, Enter para aceptar, ") +
                                           cfg_.menu_key.to_string() + tr(" or Esc to close", " o Esc para cerrar"),
             0.75f * s, 0.7f, 0.7f, 0.7f);
    }

    std::lock_guard<std::mutex> lk(mu_);
    frame_.swap(out);
}

} // namespace vimp
