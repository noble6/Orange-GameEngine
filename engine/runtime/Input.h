#pragma once

#include <array>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "engine/core/Math.h"

union SDL_Event;

namespace orange {

// Keyboard, mouse and first gamepad. Edges and mouse motion accumulate until a simulation tick reads them,
// so nothing is lost when frames and ticks do not line up.
class Input {
public:
    void handleEvent(const SDL_Event& event);
    void endTick();
    void reset();
    // All that a tick can read, as plain bytes of a fixed size. For recordings.
    std::vector<std::uint8_t> state() const;
    void setState(const std::vector<std::uint8_t>& bytes);

    bool key(int scancode) const { return valid(scancode) && down_[static_cast<std::size_t>(scancode)]; }
    bool keyPressed(int scancode) const { return valid(scancode) && pressed_[static_cast<std::size_t>(scancode)]; }
    bool button(int b) const { return b >= 1 && b <= 5 && buttons_[static_cast<std::size_t>(b)]; }
    bool buttonPressed(int b) const { return b >= 1 && b <= 5 && buttonsPressed_[static_cast<std::size_t>(b)]; }
    Vec2 mouseDelta() const { return mouseDelta_; }
    float wheel() const { return wheel_; }
    float axis(const std::string& name) const;  // horizontal, vertical, look_x, look_y, trigger
    static int scancode(const std::string& name);

    // Used by tests and scripted runs.
    // Names for controls, such as "jump": ["Space", "pad a"]. A control is a key name, "mouse 1" to "mouse 5",
    // "wheel up", "wheel down", or "pad" and a, b, x, y, back, start, l3, r3, lb, rb, lt, rt, up, down, left, right.
    std::map<std::string, std::vector<std::string>> actions;
    void setActions(const nlohmann::json& j);
    nlohmann::json saveActions() const;
    float strength(const std::string& control) const;  // 0 to 1.
    bool controlPressed(const std::string& control) const;
    float action(const std::string& name) const;
    bool actionPressed(const std::string& name) const;
    bool uses(const std::string& control) const;  // Whether any action is bound to it.
    static bool known(const std::string& control);
    // The control that went down since the last tick, for screens that change bindings. Empty if none did.
    const std::string& lastPressed() const { return last_; }
    Vec2 cursor{-1, -1};  // In UI units. Set by whoever shows the picture.
    // What was written in this tick, as UTF-8. Backspace is '\\b'. A long paste arrives over several ticks.
    const std::string& typed() const { return typed_; }
    void type(const std::string& text);
    bool wantText = false;  // A text field has the focus.
    bool padUsed() const { return padUsed_; }  // The last thing touched was a gamepad.

    void setKey(int scancode, bool down);
    void setButton(int button, bool down);
    void setPad(int button, bool down);
    void setPadAxis(int axis, float value);
    void addMouse(float dx, float dy) { mouseDelta_.x += dx; mouseDelta_.y += dy; }

    bool wantMouseLock = false;

private:
    void nextTyped();
    static bool valid(int s) { return s > 0 && s < 512; }
    std::array<bool, 512> down_{};
    std::array<bool, 512> pressed_{};
    std::array<bool, 6> buttons_{};
    std::array<bool, 6> buttonsPressed_{};
    std::array<float, 6> pad_{};
    std::array<bool, 16> padDown_{};
    std::array<bool, 18> padPressed_{};  // The triggers are 16 and 17.
    std::string last_;
    bool padUsed_ = false;
    std::string typed_;
    std::string typing_;  // Still to come.
    Vec2 mouseDelta_{};
    float wheel_ = 0.0f;
};

}  // namespace orange
