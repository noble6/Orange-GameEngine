#pragma once

#include <array>
#include <string>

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

    bool key(int scancode) const { return valid(scancode) && down_[static_cast<std::size_t>(scancode)]; }
    bool keyPressed(int scancode) const { return valid(scancode) && pressed_[static_cast<std::size_t>(scancode)]; }
    bool button(int b) const { return b >= 1 && b <= 5 && buttons_[static_cast<std::size_t>(b)]; }
    bool buttonPressed(int b) const { return b >= 1 && b <= 5 && buttonsPressed_[static_cast<std::size_t>(b)]; }
    Vec2 mouseDelta() const { return mouseDelta_; }
    float wheel() const { return wheel_; }
    float axis(const std::string& name) const;  // horizontal, vertical, look_x, look_y, trigger
    static int scancode(const std::string& name);

    // Used by tests and scripted runs.
    void setKey(int scancode, bool down);
    void setButton(int button, bool down);
    void addMouse(float dx, float dy) { mouseDelta_.x += dx; mouseDelta_.y += dy; }

    bool wantMouseLock = false;

private:
    static bool valid(int s) { return s > 0 && s < 512; }
    std::array<bool, 512> down_{};
    std::array<bool, 512> pressed_{};
    std::array<bool, 6> buttons_{};
    std::array<bool, 6> buttonsPressed_{};
    std::array<float, 6> pad_{};
    Vec2 mouseDelta_{};
    float wheel_ = 0.0f;
};

}  // namespace orange
