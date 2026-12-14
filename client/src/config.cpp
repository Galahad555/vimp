#include "config.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace vimp {

namespace {
std::string trim(const std::string& s)
{
    const auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos)
        return {};
    const auto b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

bool to_bool(const std::string& v) { return v == "1" || v == "true" || v == "si" || v == "yes" || v == "on"; }

std::string hex64(uint64_t v)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%016llX", static_cast<unsigned long long>(v));
    return buf;
}
} // namespace

bool is_modifier_key(uint32_t vk)
{
    return (vk >= 0x10 && vk <= 0x12) || (vk >= 0xA0 && vk <= 0xA5) || vk == 0x5B || vk == 0x5C;
}

std::string key_name(uint32_t vk)
{
    if (vk >= 0x70 && vk <= 0x87)
        return "F" + std::to_string(vk - 0x70 + 1);
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))
        return std::string(1, static_cast<char>(vk));
    if (vk >= 0x60 && vk <= 0x69)
        return "Num" + std::to_string(vk - 0x60);
    switch (vk) {
    case 0x08: return "Backspace";
    case 0x09: return "Tab";
    case 0x0D: return "Enter";
    case 0x13: return "Pause";
    case 0x14: return "CapsLock";
    case 0x1B: return "Esc";
    case 0x20: return "Space";
    case 0x21: return "PageUp";
    case 0x22: return "PageDown";
    case 0x23: return "End";
    case 0x24: return "Home";
    case 0x25: return "Left";
    case 0x26: return "Up";
    case 0x27: return "Right";
    case 0x28: return "Down";
    case 0x2D: return "Insert";
    case 0x2E: return "Delete";
    case 0x6A: return "Num*";
    case 0x6B: return "Num+";
    case 0x6D: return "Num-";
    case 0x6E: return "Num.";
    case 0x6F: return "Num/";
    case 0xBA: return "OEM1";
    case 0xBB: return "+";
    case 0xBC: return ",";
    case 0xBD: return "-";
    case 0xBE: return ".";
    case 0xC0: return "OEM3";
    case 0xDC: return "OEM5";
    case 0xDE: return "OEM7";
    default: break;
    }
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%02X", vk);
    return buf;
}

std::string Hotkey::to_string() const
{
    if (!vk)
        return "(none)";
    std::string s;
    if (ctrl)
        s += "Ctrl+";
    if (alt)
        s += "Alt+";
    if (shift)
        s += "Shift+";
    return s + key_name(vk);
}

Hotkey Hotkey::parse(const std::string& text)
{
    Hotkey k;
    std::string rest = trim(text);
    for (;;) {
        const auto plus = rest.find('+');
        if (plus == std::string::npos || plus + 1 >= rest.size())
            break;
        std::string mod = rest.substr(0, plus);
        for (auto& ch : mod)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (mod == "ctrl" || mod == "control")
            k.ctrl = true;
        else if (mod == "alt")
            k.alt = true;
        else if (mod == "shift" || mod == "mayus")
            k.shift = true;
        else
            break;
        rest = rest.substr(plus + 1);
    }
    if (rest.size() > 2 && rest[0] == '0' && (rest[1] == 'x' || rest[1] == 'X')) {
        k.vk = static_cast<uint32_t>(std::strtoul(rest.c_str(), nullptr, 16));
        return k;
    }
    // Key names from older (Spanish) config files.
    static const std::pair<const char*, const char*> kSpanish[] = {
        {"borrar", "Backspace"},
        {"pausa", "Pause"},
        {"bloqmayus", "CapsLock"},
        {"espacio", "Space"},
        {"repag", "PageUp"},
        {"avpag", "PageDown"},
        {"fin", "End"},
        {"inicio", "Home"},
        {"izquierda", "Left"},
        {"arriba", "Up"},
        {"derecha", "Right"},
        {"abajo", "Down"},
        {"supr", "Delete"},
    };
    {
        std::string low = rest;
        for (auto& ch : low)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        for (const auto& [es, en] : kSpanish)
            if (low == es)
                rest = en;
    }
    for (uint32_t vk = 1; vk < 0xFF; ++vk) {
        const std::string n = key_name(vk);
        if (n.size() == rest.size() &&
            std::equal(n.begin(), n.end(), rest.begin(), [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
            })) {
            k.vk = vk;
            return k;
        }
    }
    k.vk = 0;
    return k;
}

void split_host_port(const std::string& in, std::string& host, uint16_t& port, uint16_t default_port)
{
    const std::string s = trim(in);
    const auto colon = s.rfind(':');
    if (colon != std::string::npos && s.find(':') == colon) {
        host = s.substr(0, colon);
        const int p = std::atoi(s.substr(colon + 1).c_str());
        port = (p > 0 && p < 65536) ? static_cast<uint16_t>(p) : default_port;
    } else {
        host = s;
        port = default_port;
    }
}

bool PluginConfig::load(const std::string& path)
{
    std::ifstream f(path);
    if (!f)
        return false;
    std::string line;
    int version = 1;
    while (std::getline(f, line)) {
        line = trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[')
            continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = trim(line.substr(0, eq));
        const std::string v = trim(line.substr(eq + 1));
        if (k == "name" && !v.empty())
            name = v;
        else if (k == "last_host")
            last_host = v;
        else if (k == "port")
            port = static_cast<uint16_t>(std::atoi(v.c_str()));
        else if (k == "server_name")
            server_name = v;
        else if (k == "max_players")
            max_players = std::atoi(v.c_str());
        else if (k == "menu_key")
            menu_key = Hotkey::parse(v);
        else if (k == "chat_key")
            chat_key = Hotkey::parse(v);
        else if (k == "config_version")
            version = std::atoi(v.c_str());
        else if (k == "language")
            language = v;
        else if (k == "show_status")
            show_status = to_bool(v);
        else if (k == "sync_bodies")
            sync_bodies = to_bool(v);
        else if (k == "use_player_model")
            use_player_model = to_bool(v);
        else if (k == "sync_outfits")
            sync_outfits = to_bool(v);
        else if (k == "share_world")
            share_world = to_bool(v);
        else if (k == "join_near_host")
            join_near_host = to_bool(v);
        else if (k == "map_blips")
            map_blips = to_bool(v);
        else if (k == "blip_style")
            blip_style = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 0));
        else if (k == "blip_colour")
            blip_colour = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 0));
        else if (k == "blip_scale")
            blip_scale = static_cast<float>(std::atof(v.c_str()));
        else if (k == "ped_model")
            ped_model = std::strtoull(v.c_str(), nullptr, 0);
        else if (k == "sync_world")
            sync_world = to_bool(v);
        else if (k == "debug_overlay")
            debug_overlay = to_bool(v);
        else if (k == "name_tags")
            name_tags = to_bool(v);
        else if (k == "auto_connect")
            auto_connect = v;
        else if (k == "ui_scale")
            ui_scale = static_cast<float>(std::atof(v.c_str()));
    }
    if (port == 0)
        port = 7777;
    if (max_players < 2 || max_players > 32)
        max_players = 8;
    if (ui_scale < 0.5f || ui_scale > 3.f)
        ui_scale = 1.f;
    if (!menu_key.valid() || is_modifier_key(menu_key.vk))
        menu_key = Hotkey{0x77};
    if (!chat_key.valid() || is_modifier_key(chat_key.vk))
        chat_key = Hotkey{0x54};
    if (blip_scale <= 0.f || blip_scale > 3.f)
        blip_scale = 0.9f;
    // 0.1.0 files had the debug numbers on by default; start 0.2.0 with them off.
    if (version < 2)
        debug_overlay = false;
    // Up to 0.4 vimp was only in Spanish: whoever already played keeps Spanish.
    if (language.empty())
        language = version < 3 ? "es" : "en";
    if (language != "es")
        language = "en";
    return true;
}

bool PluginConfig::save(const std::string& path) const
{
    std::ofstream f(path, std::ios::trunc);
    if (!f)
        return false;
    f << "; vimp settings. Edit with the game closed.\n"
      << "[vimp]\n"
      << "; language of the in-game menu and messages: en or es\n"
      << "language=" << language << "\n"
      << "; your name in the game\n"
      << "name=" << name << "\n"
      << "; last IP you joined (ip or ip:port)\n"
      << "last_host=" << last_host << "\n"
      << "; UDP port when hosting\n"
      << "port=" << port << "\n"
      << "; name of your game when hosting (empty = <name>'s game)\n"
      << "server_name=" << server_name << "\n"
      << "max_players=" << max_players << "\n"
      << "config_version=3\n"
      << "; keys (also changed from the menu): e.g. F8, F7, Ctrl+T, Alt+Y\n"
      << "menu_key=" << menu_key.to_string() << "\n"
      << "chat_key=" << chat_key.to_string() << "\n"
      << "; model used to show other players\n"
      << "ped_model=" << hex64(ped_model) << "\n"
      << "; sync time and weather with the host (1/0)\n"
      << "sync_world=" << (sync_world ? 1 : 0) << "\n"
      << "; show position, heading and speed on screen (1/0)\n"
      << "debug_overlay=" << (debug_overlay ? 1 : 0) << "\n"
      << "name_tags=" << (name_tags ? 1 : 0) << "\n"
      << "; status line at the top left always visible (1/0). With 0 it shows only for a while.\n"
      << "show_status=" << (show_status ? 1 : 0) << "\n"
      << "; send your clothes/look and dress the others' copies in theirs (1/0)\n"
      << "sync_outfits=" << (sync_outfits ? 1 : 0) << "\n"
      << "; Modmee body (size, skin, sliders); needs Modmee for vimp (1/0)\n"
      << "sync_bodies=" << (sync_bodies ? 1 : 0) << "\n"
      << "; experimental: copies use each player's own model (1/0)\n"
      << "use_player_model=" << (use_player_model ? 1 : 0) << "\n"
      << "; shared world: near the player who was there first, see their traffic and parked cars (1/0)\n"
      << "share_world=" << (share_world ? 1 : 0) << "\n"
      << "; when joining a game, appear next to the host (1/0). In chat: /tp or /tp NAME\n"
      << "join_near_host=" << (join_near_host ? 1 : 0) << "\n"
      << "; other players as a dot on the map (1/0), and how the dot looks\n"
      << "map_blips=" << (map_blips ? 1 : 0) << "\n"
      << "blip_style=0x" << std::hex << blip_style << "\n"
      << "blip_colour=0x" << blip_colour << std::dec << "\n"
      << "blip_scale=" << blip_scale << "\n"
      << "; join on game start: ip[:port] or lan (empty = no)\n"
      << "auto_connect=" << auto_connect << "\n"
      << "ui_scale=" << ui_scale << "\n";
    return true;
}

} // namespace vimp
