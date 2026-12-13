#include "config.hpp"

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
            menu_key = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 0));
        else if (k == "chat_key")
            chat_key = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 0));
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
    if (!menu_key)
        menu_key = 0x77;
    if (!chat_key)
        chat_key = 0x54;
    return true;
}

bool PluginConfig::save(const std::string& path) const
{
    std::ofstream f(path, std::ios::trunc);
    if (!f)
        return false;
    f << "; vimp - configuracion. Se puede editar con el juego cerrado.\n"
      << "[vimp]\n"
      << "; tu nombre en la partida\n"
      << "name=" << name << "\n"
      << "; ultima IP a la que te uniste (ip o ip:puerto)\n"
      << "last_host=" << last_host << "\n"
      << "; puerto UDP para hostear\n"
      << "port=" << port << "\n"
      << "; nombre de tu partida cuando hosteas (vacio = Partida de <nombre>)\n"
      << "server_name=" << server_name << "\n"
      << "max_players=" << max_players << "\n"
      << "; teclas (codigos virtuales de Windows): 0x77 = F8, 0x54 = T\n"
      << "menu_key=0x" << std::hex << menu_key << "\n"
      << "chat_key=0x" << chat_key << std::dec << "\n"
      << "; modelo que se usa para mostrar a los otros jugadores\n"
      << "ped_model=" << hex64(ped_model) << "\n"
      << "; sincronizar hora y clima con el host (1/0)\n"
      << "sync_world=" << (sync_world ? 1 : 0) << "\n"
      << "; mostrar posicion, rumbo y velocidad en pantalla (1/0)\n"
      << "debug_overlay=" << (debug_overlay ? 1 : 0) << "\n"
      << "name_tags=" << (name_tags ? 1 : 0) << "\n"
      << "; unirse solo al abrir el juego: ip[:puerto] o lan (vacio = no)\n"
      << "auto_connect=" << auto_connect << "\n"
      << "ui_scale=" << ui_scale << "\n";
    return true;
}

} // namespace vimp
