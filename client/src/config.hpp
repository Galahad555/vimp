// vimp.ini next to the plugin. Simple key=value lines; unknown keys are kept.
#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace vimp {

struct PluginConfig {
    std::string name = "Jugador";
    std::string last_host;              // "ip" or "ip:port"
    uint16_t port = 7777;
    std::string server_name;            // empty = "Partida de <name>"
    int max_players = 8;
    uint32_t menu_key = 0x77;           // F8
    uint32_t chat_key = 0x54;           // T
    uint64_t ped_model = 0x6CDD53B4F85A54FCULL;
    bool sync_world = true;
    bool debug_overlay = true;          // H1: show the local player's numbers on screen
    bool name_tags = true;
    std::string auto_connect;           // "ip[:port]" or "lan" to join on start
    float ui_scale = 1.0f;

    bool load(const std::string& path);
    bool save(const std::string& path) const;
};

// Splits "host:port"; keeps default_port when there is no port.
void split_host_port(const std::string& in, std::string& host, uint16_t& port, uint16_t default_port);

} // namespace vimp
