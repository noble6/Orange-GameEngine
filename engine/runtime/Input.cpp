#include "engine/runtime/Input.h"

#include <SDL2/SDL.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

#include "engine/core/Log.h"

namespace orange {

void Input::setKey(int s, bool down) {
    if (!valid(s)) return;
    const std::size_t i = static_cast<std::size_t>(s);
    if (down && !down_[i]) {
        pressed_[i] = true;
        last_ = SDL_GetScancodeName(static_cast<SDL_Scancode>(s));
        padUsed_ = false;
    }
    down_[i] = down;
}

void Input::setButton(int b, bool down) {
    if (b < 1 || b > 5) return;
    const std::size_t i = static_cast<std::size_t>(b);
    if (down && !buttons_[i]) {
        buttonsPressed_[i] = true;
        last_ = "mouse " + std::to_string(b);
        padUsed_ = false;
    }
    buttons_[i] = down;
}

namespace {
constexpr const char* kPad[] = {"a", "b", "x", "y", "back", "guide", "start", "l3", "r3", "lb", "rb", "up", "down", "left", "right", "misc", "lt", "rt"};

int padButton(const std::string& control) {
    if (control.rfind("pad ", 0) != 0) return -1;
    for (int i = 0; i < 18; ++i) {
        if (control.compare(4, std::string::npos, kPad[i]) == 0) return i;
    }
    return -1;
}

int mouseButton(const std::string& control) {
    return control.size() == 7 && control.rfind("mouse ", 0) == 0 && control[6] >= '1' && control[6] <= '5' ? control[6] - '0' : 0;
}
}  // namespace

void Input::setPad(int b, bool down) {
    if (b < 0 || b >= 16) return;
    const std::size_t i = static_cast<std::size_t>(b);
    if (down && !padDown_[i]) {
        padPressed_[i] = true;
        last_ = std::string("pad ") + kPad[b];
        padUsed_ = true;
    }
    padDown_[i] = down;
}

void Input::setPadAxis(int axis, float v) {
    if (axis < 0 || axis >= 6) return;
    float& value = pad_[static_cast<std::size_t>(axis)];
    if (axis >= 4 && v > 0.5f && value <= 0.5f) {
        padPressed_[static_cast<std::size_t>(axis) + 12] = true;
        last_ = std::string("pad ") + kPad[axis + 12];
    }
    value = std::fabs(v) < 0.18f ? 0.0f : v;
    if (value != 0) padUsed_ = true;
}

bool Input::known(const std::string& c) {
    return padButton(c) >= 0 || mouseButton(c) > 0 || c == "wheel up" || c == "wheel down" || scancode(c) != 0;
}

float Input::strength(const std::string& c) const {
    if (const int b = padButton(c); b >= 0) return b >= 16 ? std::max(0.0f, pad_[static_cast<std::size_t>(b) - 12]) : static_cast<float>(padDown_[static_cast<std::size_t>(b)]);
    if (const int b = mouseButton(c); b > 0) return static_cast<float>(button(b));
    if (c == "wheel up") return static_cast<float>(wheel_ > 0);
    if (c == "wheel down") return static_cast<float>(wheel_ < 0);
    return static_cast<float>(key(scancode(c)));
}

bool Input::controlPressed(const std::string& c) const {
    if (const int b = padButton(c); b >= 0) return padPressed_[static_cast<std::size_t>(b)];
    if (const int b = mouseButton(c); b > 0) return buttonPressed(b);
    if (c == "wheel up" || c == "wheel down") return strength(c) > 0;
    return keyPressed(scancode(c));
}

float Input::action(const std::string& name) const {
    const auto it = actions.find(name);
    float most = 0;
    if (it != actions.end()) {
        for (const std::string& c : it->second) most = std::max(most, strength(c));
    }
    return most;
}

bool Input::actionPressed(const std::string& name) const {
    const auto it = actions.find(name);
    return it != actions.end() && std::any_of(it->second.begin(), it->second.end(), [&](const std::string& c) { return controlPressed(c); });
}

bool Input::uses(const std::string& control) const {
    for (const auto& [name, controls] : actions) {
        if (std::find(controls.begin(), controls.end(), control) != controls.end()) return true;
    }
    return false;
}

void Input::setActions(const nlohmann::json& j) {
    actions.clear();
    if (!j.is_object()) return;
    for (const auto& [name, controls] : j.items()) {
        std::vector<std::string>& list = actions[name];
        if (!controls.is_array()) continue;
        for (const auto& c : controls) {
            if (c.is_string() && known(c.get<std::string>())) list.push_back(c.get<std::string>());
            else ORANGE_WARN("Input action %s: there is no control %s", name.c_str(), c.dump().c_str());
        }
    }
}

nlohmann::json Input::saveActions() const {
    nlohmann::json j = nlohmann::json::object();
    for (const auto& [name, controls] : actions) j[name] = controls;
    return j;
}

namespace {
struct InputBytes {
    std::array<std::uint8_t, 512> down;
    std::array<std::uint8_t, 512> pressed;
    std::array<std::uint8_t, 6> buttons;
    std::array<std::uint8_t, 6> buttonsPressed;
    std::array<std::uint8_t, 16> padDown;
    std::array<std::uint8_t, 18> padPressed;
    std::array<char, 26> last;
    std::array<float, 6> pad;
    float mouseX, mouseY, wheel, cursorX, cursorY;
    std::uint32_t padUsed;
    std::array<char, 24> typed;
};
static_assert(sizeof(InputBytes) == 1096 + 24 + 24 + 24);

template <class To, class From>
void copyEach(To& to, const From& from) {
    std::transform(from.begin(), from.end(), to.begin(), [](auto v) { return static_cast<typename To::value_type>(v); });
}
}  // namespace

std::vector<std::uint8_t> Input::state() const {
    InputBytes b{};
    copyEach(b.down, down_);
    copyEach(b.pressed, pressed_);
    copyEach(b.buttons, buttons_);
    copyEach(b.buttonsPressed, buttonsPressed_);
    copyEach(b.padDown, padDown_);
    copyEach(b.padPressed, padPressed_);
    std::copy_n(last_.begin(), std::min(last_.size(), b.last.size() - 1), b.last.begin());
    b.pad = pad_;
    b.mouseX = mouseDelta_.x;
    b.mouseY = mouseDelta_.y;
    b.wheel = wheel_;
    b.cursorX = cursor.x;
    b.cursorY = cursor.y;
    b.padUsed = padUsed_ ? 1 : 0;
    std::copy_n(typed_.begin(), std::min(typed_.size(), b.typed.size() - 1), b.typed.begin());
    std::vector<std::uint8_t> out(sizeof b);
    std::memcpy(out.data(), &b, sizeof b);
    return out;
}

void Input::setState(const std::vector<std::uint8_t>& bytes) {
    InputBytes b{};
    std::memcpy(&b, bytes.data(), std::min(sizeof b, bytes.size()));
    // It may come from a file or from another machine.
    for (float* f : {&b.mouseX, &b.mouseY, &b.wheel, &b.cursorX, &b.cursorY}) *f = std::isfinite(*f) ? *f : 0.0f;
    for (float& f : b.pad) f = std::isfinite(f) ? std::clamp(f, -1.0f, 1.0f) : 0.0f;
    copyEach(down_, b.down);
    copyEach(pressed_, b.pressed);
    copyEach(buttons_, b.buttons);
    copyEach(buttonsPressed_, b.buttonsPressed);
    copyEach(padDown_, b.padDown);
    copyEach(padPressed_, b.padPressed);
    b.last.back() = 0;
    last_ = b.last.data();
    pad_ = b.pad;
    mouseDelta_ = Vec2{b.mouseX, b.mouseY};
    wheel_ = b.wheel;
    cursor = Vec2{b.cursorX, b.cursorY};
    padUsed_ = b.padUsed != 0;
    b.typed.back() = 0;
    typed_ = b.typed.data();
}

void Input::type(const std::string& text) {
    if (typing_.size() + text.size() > 4096) return;
    typing_ += text;
    if (typed_.empty()) nextTyped();
}

// As many whole characters as fit into the state of one tick.
void Input::nextTyped() {
    std::size_t n = std::min<std::size_t>(typing_.size(), 23);
    while (n > 0 && n < typing_.size() && (static_cast<unsigned char>(typing_[n]) & 0xC0) == 0x80) --n;
    typed_ = typing_.substr(0, n);
    typing_.erase(0, n == 0 ? typing_.size() : n);
}

void Input::handleEvent(const SDL_Event& e) {
    switch (e.type) {
        case SDL_TEXTINPUT:
            if (wantText) type(e.text.text);
            break;
        case SDL_KEYDOWN:
            if (wantText && e.key.keysym.sym == SDLK_BACKSPACE) type("\b");
            if (wantText && e.key.keysym.sym == SDLK_v && (e.key.keysym.mod & KMOD_CTRL) != 0) {
                char* text = SDL_GetClipboardText();
                if (text != nullptr) type(text);
                SDL_free(text);
            }
            if (e.key.repeat == 0) setKey(e.key.keysym.scancode, true);
            break;
        case SDL_KEYUP:
            setKey(e.key.keysym.scancode, false);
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
            padDown_.fill(false);
            break;
        case SDL_CONTROLLERAXISMOTION:
            setPadAxis(e.caxis.axis, static_cast<float>(e.caxis.value) / 32767.0f);
            break;
        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP: {
            // Pad buttons map onto common keys in projects without actions.
            const bool down = e.type == SDL_CONTROLLERBUTTONDOWN;
            if (actions.empty()) {
                if (e.cbutton.button == SDL_CONTROLLER_BUTTON_A) setKey(SDL_SCANCODE_SPACE, down);
                if (e.cbutton.button == SDL_CONTROLLER_BUTTON_X) setKey(SDL_SCANCODE_R, down);
                if (e.cbutton.button == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) setButton(1, down);
                if (e.cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER) setButton(3, down);
            }
            setPad(e.cbutton.button, down);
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
    padPressed_.fill(false);
    last_.clear();
    nextTyped();
    mouseDelta_ = Vec2{};
    wheel_ = 0.0f;
}

void Input::reset() {
    down_.fill(false);
    buttons_.fill(false);
    pad_.fill(0.0f);
    padDown_.fill(false);
    typing_.clear();
    wantText = false;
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
