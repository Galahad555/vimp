// In-game UI of vimp: the F8 panel (search LAN / host / join by IP / name),
// the chat (T), the status line, name tags and the debug overlay.
//
// Keys arrive from the game window thread (push_key); everything else runs on the
// script tick, which builds a list of draw commands that the overlay thread
// draws (frame()).
#pragma once

#include "config.hpp"

#include "vimp/discovery.hpp"
#include "vimp/game.hpp"
#include "vimp/session.hpp"

#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace vimp {

struct KeyEvent {
    uint32_t vk = 0;
    bool down = true;
    bool shift = false;
    bool ctrl = false;
    bool alt = false;
    bool repeat = false;
    char32_t ch = 0;   // character typed (layout aware on Windows), 0 if none
};

struct DrawCmd {
    enum class Kind { Rect, Text } kind = Kind::Text;
    float x = 0, y = 0, w = 0, h = 0;   // virtual 1920x1080 canvas
    float r = 1, g = 1, b = 1, a = 1;
    std::string text;
    float scale = 1.f;
    int align = 0;                      // 0 left, 1 center, 2 right
};

struct UiModel {
    bool hosting = false;
    std::string hosting_error;
    std::vector<std::string> my_ips;
    bool searching = false;
    std::vector<LanServerInfo> lan_results;
    bool lan_searched = false;
    LocalPlayer local;
    bool natives_live = false;
    bool can_create_peds = false;
    bool can_create_vehicles = false;
    bool has_keyboard = false;
    std::string version;
};

struct UiActions {
    std::function<void()> search_lan;
    std::function<void()> host;
    std::function<void()> stop_hosting;
    std::function<void(const std::string& host, uint16_t port)> join;
    std::function<void()> disconnect;
    std::function<void()> save_config;
    std::function<void()> apply_config;   // after a setting that the session / game uses changed
};

class Ui {
public:
    explicit Ui(PluginConfig& cfg) : cfg_(cfg) {}

    void push_key(const KeyEvent& ev);
    void tick(Session& session, const UiModel& model, UiActions& actions, double now_ms);
    std::vector<DrawCmd> frame() const;

    bool panel_open() const { return panel_open_; }
    bool typing() const { return chat_open_ || editing_ != Field::None; }
    // True while the menu, the chat or a text field is open: the game must not get the keys.
    bool wants_input() const { return panel_open_ || chat_open_ || editing_ != Field::None || capture_ != Capture::None; }
    void toggle_panel() { panel_open_ = !panel_open_; selected_ = 0; }
    void notify(const std::string& text, double now_ms);

private:
    enum class Field { None, Ip, Name, Chat };
    enum class Row { Search, Host, Join, Name, Disconnect, Language, MenuKey, ChatKey, Status, Blips, Debug, LanResult };
    enum class Capture { None, Menu, Chat };
    struct RowDef {
        Row kind;
        std::string label;
        std::size_t lan_index = 0;
    };

    void handle_key(const KeyEvent& ev, Session& session, const UiModel& model, UiActions& actions);
    std::vector<RowDef> rows(const Session& session, const UiModel& model) const;
    void activate(const RowDef& row, Session& session, const UiModel& model, UiActions& actions);
    void build(const Session& session, const UiModel& model, double now);

    PluginConfig& cfg_;
    mutable std::mutex mu_;
    std::vector<KeyEvent> keys_;
    std::vector<DrawCmd> frame_;

    bool panel_open_ = false;
    bool chat_open_ = false;
    int selected_ = 0;
    Field editing_ = Field::None;
    Capture capture_ = Capture::None;
    SessionState last_state_ = SessionState::Offline;
    double status_until_ = -1;
    double now_ = 0;
    std::u32string edit_;
    std::string notice_;
    double notice_until_ = 0;
};

std::string to_utf8(const std::u32string& s);
std::u32string from_utf8(const std::string& s);

} // namespace vimp
