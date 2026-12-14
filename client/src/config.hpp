// vimp.ini next to the plugin. Simple key=value lines; unknown keys are kept.
#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace vimp {

// A key with optional modifiers, e.g. F8 or Ctrl+T (Windows virtual-key codes).
struct Hotkey {
    uint32_t vk = 0;
    bool ctrl = false;
    bool shift = false;
    bool alt = false;

    bool operator==(const Hotkey&) const = default;
    bool valid() const { return vk != 0; }
    // "Ctrl+Shift+T", "F8", "Num 5"...
    std::string to_string() const;
    // Accepts the names to_string writes, and plain hex codes (0x77) from older files.
    static Hotkey parse(const std::string& text);
};

// Name of a virtual key ("F8", "T", "Space"...).
std::string key_name(uint32_t vk);
// True for Shift / Ctrl / Alt / Windows keys, which cannot be a hotkey alone.
bool is_modifier_key(uint32_t vk);

struct PluginConfig {
    std::string name = "Player";
    std::string language;               // "en" or "es"; empty = decided by load()
    std::string last_host;              // "ip" or "ip:port"
    uint16_t port = 7777;
    std::string server_name;            // empty = "<name>'s game"
    int max_players = 8;
    Hotkey menu_key{0x77};              // F8
    Hotkey chat_key{0x54};              // T
    uint64_t ped_model = 0x6CDD53B4F85A54FCULL;
    bool sync_world = true;
    bool debug_overlay = false;         // H1: show the local player's numbers on screen
    bool show_status = false;           // keep the status line at the top on all the time
    bool share_world = true;            // near the player in charge of the area, show their traffic
    bool join_near_host = true;         // when joining, appear next to the host
    bool map_blips = true;              // other players as dots on the map
    bool sync_outfits = true;           // send my look, dress the others' copies in theirs
    bool use_player_model = false;      // copies use each player's own model (experimental)
    bool sync_bodies = true;            // Modmee bodies (needs the vimp build of Modmee)
    uint32_t blip_style = 0x1857A152u;  // blip_style_objective
    uint32_t blip_colour = 0x20D8288Eu; // COLOR_BLUE
    float blip_scale = 0.9f;
    bool name_tags = true;
    std::string auto_connect;           // "ip[:port]" or "lan" to join on start
    float ui_scale = 1.0f;

    bool load(const std::string& path);
    bool save(const std::string& path) const;
};

// Splits "host:port"; keeps default_port when there is no port.
void split_host_port(const std::string& in, std::string& host, uint16_t& port, uint16_t default_port);

} // namespace vimp
