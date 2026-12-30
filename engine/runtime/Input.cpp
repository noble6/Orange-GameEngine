#include "engine/runtime/Input.h"

#include <SDL2/SDL.h>

#include <cctype>

namespace orange {

void Input::setKey(int s, bool down) {
    if (!valid(s)) return;
    const std::size_t i = static_cast<std::size_t>(s);
    if (down && !down_[i]) pressed_[i] = true;
    down_[i] = down;
}

void Input::setButton(int b, bool down) {
    if (b < 1 || b > 5) return;
    const std::size_t i = static_cast<std::size_t>(b);
    if (down && !buttons_[i]) buttonsPressed_[i] = true;
    buttons_[i] = down;
}

void Input::handleEvent(const SDL_Event& e) {
    switch (e.type) {
        case SDL_KEYDOWN:
        case SDL_KEYUP:
            if (e.key.repeat == 0) setKey(e.key.keysym.scancode, e.type == SDL_KEYDOWN);
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
            setButton(e.button.button, e.type == SDL_MOUSEBUTTONDOWN);
            break;
        case SDL_MOUSEMOTION:
            addMouse(static_cast<float>(e.motion.xrel), static_cast<float>(e.motion.yrel));
            break;
        case SDL_MOUSEWHEEL:
            wheel_ += static_cast<float>(e.wheel.y);
            break;
        case SDL_CONTROLLERDEVICEADDED:
            SDL_GameControllerOpen(e.cdevice.which);
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            if (SDL_GameController* pad = SDL_GameControllerFromInstanceID(e.cdevice.which)) SDL_GameControllerClose(pad);
            pad_.fill(0.0f);
            break;
        case SDL_CONTROLLERAXISMOTION:
            if (e.caxis.axis < 6) {
                const float v = static_cast<float>(e.caxis.value) / 32767.0f;
                pad_[e.caxis.axis] = std::fabs(v) < 0.18f ? 0.0f : v;
            }
            break;
        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP: {
            // Pad buttons map onto the keys sample scripts already use.
            const bool down = e.type == SDL_CONTROLLERBUTTONDOWN;
            if (e.cbutton.button == SDL_CONTROLLER_BUTTON_A) setKey(SDL_SCANCODE_SPACE, down);
            if (e.cbutton.button == SDL_CONTROLLER_BUTTON_X) setKey(SDL_SCANCODE_R, down);
            if (e.cbutton.button == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) setButton(1, down);
            if (e.cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER) setButton(3, down);
            break;
        }
        case SDL_WINDOWEVENT:
            if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) reset();
            break;
        default:
            break;
    }
}

void Input::endTick() {
    pressed_.fill(false);
    buttonsPressed_.fill(false);
    mouseDelta_ = Vec2{};
    wheel_ = 0.0f;
}

void Input::reset() {
    down_.fill(false);
    buttons_.fill(false);
    pad_.fill(0.0f);
    endTick();
}

float Input::axis(const std::string& name) const {
    const auto keys = [&](int negative, int positive, int negative2, int positive2) {
        return static_cast<float>(static_cast<int>(key(positive) || key(positive2)) - static_cast<int>(key(negative) || key(negative2)));
    };
    if (name == "horizontal") {
        return std::clamp(keys(SDL_SCANCODE_A, SDL_SCANCODE_D, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT) + pad_[0], -1.0f, 1.0f);
    }
    if (name == "vertical") {
        return std::clamp(keys(SDL_SCANCODE_S, SDL_SCANCODE_W, SDL_SCANCODE_DOWN, SDL_SCANCODE_UP) - pad_[1], -1.0f, 1.0f);
    }
    if (name == "look_x") return pad_[2];
    if (name == "look_y") return pad_[3];
    if (name == "trigger") return pad_[5];
    return 0.0f;
}

int Input::scancode(const std::string& name) {
    const int code = SDL_GetScancodeFromName(name.c_str());
    if (code != SDL_SCANCODE_UNKNOWN) return code;
    if (name == "shift") return SDL_SCANCODE_LSHIFT;
    if (name == "ctrl") return SDL_SCANCODE_LCTRL;
    if (name == "alt") return SDL_SCANCODE_LALT;
    if (name == "enter") return SDL_SCANCODE_RETURN;
    return 0;
}

}  // namespace orange
