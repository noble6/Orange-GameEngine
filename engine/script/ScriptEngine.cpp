#include "engine/script/ScriptEngine.h"

#include <cstring>
#include <fstream>
#include <sstream>
#include <utility>

// Lua is compiled as C++, so script errors unwind the stack and run destructors.
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>

#include "engine/core/Log.h"
#include "engine/net/Finder.h"
#include "engine/net/Session.h"
#include "engine/runtime/World.h"
#include "engine/script/ScriptGraph.h"
#include "engine/water/Water.h"
#include "engine/core/Calc.h"

namespace fs = std::filesystem;

namespace orange {
namespace {

constexpr int kStepBudget = 5000000;  // Passes of loops and calls.
constexpr const char* kEntityMeta = "orange.entity";
constexpr const char* kComponentMeta = "orange.component";

const char* kPrelude = R"LUA(
local mt = {}
mt.__index = mt
function vec3(x, y, z) return setmetatable({x = x or 0, y = y or x or 0, z = z or x or 0}, mt) end
function mt.__add(a, b) return vec3(a.x + b.x, a.y + b.y, a.z + b.z) end
function mt.__sub(a, b) return vec3(a.x - b.x, a.y - b.y, a.z - b.z) end
function mt.__unm(a) return vec3(-a.x, -a.y, -a.z) end
function mt.__mul(a, b)
  if type(a) == "number" then return vec3(a * b.x, a * b.y, a * b.z) end
  if type(b) == "number" then return vec3(a.x * b, a.y * b, a.z * b) end
  return vec3(a.x * b.x, a.y * b.y, a.z * b.z)
end
function mt.__div(a, b) return vec3(a.x / b, a.y / b, a.z / b) end
function mt.__eq(a, b) return a.x == b.x and a.y == b.y and a.z == b.z end
function mt.__tostring(a) return string.format("(%.3f, %.3f, %.3f)", a.x, a.y, a.z) end
function mt:length() return math.sqrt(self.x * self.x + self.y * self.y + self.z * self.z) end
function mt:dot(b) return self.x * b.x + self.y * b.y + self.z * b.z end
function mt:cross(b)
  return vec3(self.y * b.z - self.z * b.y, self.z * b.x - self.x * b.z, self.x * b.y - self.y * b.x)
end
function mt:normalized()
  local l = self:length()
  if l < 1e-8 then return vec3(0, 0, 0) end
  return vec3(self.x / l, self.y / l, self.z / l)
end
function mt:lerp(b, t) return vec3(self.x + (b.x - self.x) * t, self.y + (b.y - self.y) * t, self.z + (b.z - self.z) * t) end
function mt:distance(b) return (self - b):length() end
function math.clamp(v, lo, hi) return math.max(lo, math.min(hi, v)) end
function math.lerp(a, b, t) return a + (b - a) * t end
function math.angle_lerp(a, b, t) return a + ((b - a + 180) % 360 - 180) * t end
_vec3_meta = mt
)LUA";

// Runs after the engine's own tables exist. Written in Lua, as it only combines what they offer.
const char* kKit = R"LUA(
local arm, report, current, run_as, debug_trace = _arm, _report, _current, _as, debug_trace
_arm, _report, _current, _as = nil, nil, nil, nil

-- A coroutine gets its own allowance of instructions each time it goes on.
local resume = coroutine.resume
function coroutine.resume(co, ...) arm(co) return resume(co, ...) end
function coroutine.wrap(f)
  local co = coroutine.create(f)
  local function check(ok, ...) if ok then return ... end error((...), 0) end
  return function(...) return check(coroutine.resume(co, ...)) end
end

-- Tasks: functions that can wait. They end with the entity whose script started them.
local tasks, now = {}, 0
Task = {}
local function go(t, ...)
  local before = run_as(t.owner)
  local ok, seconds = coroutine.resume(t.co, ...)
  run_as(before)
  if not ok then
    report(debug_trace(t.co, seconds))
    t.done = true
  elseif coroutine.status(t.co) == "dead" then
    t.done = true
  else
    t.at = now + (tonumber(seconds) or 0) - 1e-6
  end
end
function Task.run(fn, ...)
  local t = {co = coroutine.create(fn), at = 0, owner = current()}
  tasks[#tasks + 1] = t
  go(t, ...)
  return t
end
function Task.cancel(t) if t then t.done = true end end
function Task.running(t) return t ~= nil and not t.done end
function Task.wait(seconds)
  if not coroutine.isyieldable() then error("Task.wait() works only inside Task.run()", 2) end
  coroutine.yield(seconds or 0)
end
function Task.wait_until(fn) while not fn() do Task.wait() end end
local ease = {
  linear = function(t) return t end,
  smooth = function(t) return t * t * (3 - 2 * t) end,
  ["in"] = function(t) return t * t * t end,
  out = function(t) return 1 - (1 - t) ^ 3 end,
  back = function(t) local u = t - 1 return 1 + 2.7 * u * u * u + 1.7 * u * u end,
  bounce = function(t)
    if t < 1 / 2.75 then return 7.5625 * t * t end
    if t < 2 / 2.75 then t = t - 1.5 / 2.75 return 7.5625 * t * t + 0.75 end
    if t < 2.5 / 2.75 then t = t - 2.25 / 2.75 return 7.5625 * t * t + 0.9375 end
    t = t - 2.625 / 2.75
    return 7.5625 * t * t + 0.984375
  end,
}
function Task.tween(seconds, fn, shape)
  local curve = ease[shape or "smooth"] or error("there is no curve " .. tostring(shape), 2)
  local ticks = math.max(1, math.floor(seconds * 60 + 0.5))
  for i = 1, ticks do
    Task.wait()
    fn(curve(i / ticks))
  end
end
function _tasks(dt)
  now = now + dt
  local count = #tasks
  for i = 1, count do
    local t = tasks[i]
    if not t.done then
      if t.owner and not t.owner.valid then t.done = true
      elseif t.owner and not t.owner.active then t.at = t.at + dt
      elseif now >= t.at then go(t) end
    end
  end
  local kept = 0
  for i = 1, #tasks do
    local t = tasks[i]
    tasks[i] = nil
    if not t.done then kept = kept + 1 tasks[kept] = t end
  end
end

-- Menus. Mouse, arrow keys and gamepad all move the same focus.
local focus, items, last, drag, over_any, was_over = 1, 0, 0, nil, false, false
local mx, my, moved = -1, -1, false
local typed = Input._typed
Input._typed = nil
local writes, wrote, blink = false, false, 0
local function utf8_length(s) return select(2, s:gsub("[^\128-\191]", "")) end
UI.style = {back = {0.10, 0.11, 0.13, 0.86}, focus = {1.0, 0.48, 0.1, 1}, text = {1, 1, 1, 1}, focus_text = {0.08, 0.05, 0.02, 1}, size = 22, rounding = 8}
function _gui()
  if wrote and not writes then typed(false) end
  blink = blink + 1  -- Also while the game is paused.
  wrote, writes = writes, false
  if items ~= last then focus = 1 end
  last, items = items, 0
  was_over, over_any = over_any, false
  local x, y = Input.cursor()
  moved = x ~= mx or y ~= my
  mx, my = x, y
  if not Input.button(1) then drag = nil end
  if last > 0 then
    if Input.control_pressed("Down") or Input.control_pressed("pad down") then focus = focus % last + 1 end
    if Input.control_pressed("Up") or Input.control_pressed("pad up") then focus = (focus - 2) % last + 1 end
  end
end
local function item(x, y, w, h)
  items = items + 1
  local over = mx >= x and my >= y and mx < x + w and my < y + h
  if over then
    over_any = true
    if moved or Input.button_pressed(1) then focus = items end
  end
  local pressed = over and Input.button_pressed(1)
  local confirmed = focus == items and (Input.control_pressed("Return") or Input.control_pressed("pad a"))
  return items, focus == items, pressed, confirmed
end
local function panel(x, y, w, h, focused, label, align)
  local s = UI.style
  UI.rect(x, y, w, h, focused and s.focus or s.back, s.rounding)
  UI.text(align == "left" and x + 16 or x + w / 2, y + h / 2 - s.size * 0.6, label, s.size, focused and s.focus_text or s.text, align or "center")
end
function UI.button(x, y, w, h, label)
  local _, focused, pressed, confirmed = item(x, y, w, h)
  panel(x, y, w, h, focused, label)
  return pressed or confirmed, focused
end
function UI.toggle(x, y, w, h, label, value)
  local _, focused, pressed, confirmed = item(x, y, w, h)
  if pressed or confirmed then value = not value end
  panel(x, y, w, h, focused, label, "left")
  UI.text(x + w - 16, y + h / 2 - UI.style.size * 0.6, value and "On" or "Off", UI.style.size, focused and UI.style.focus_text or UI.style.text, "right")
  return value, pressed or confirmed
end
function UI.slider(x, y, w, h, label, value, lo, hi)
  lo, hi = lo or 0, hi or 1
  local id, focused, pressed = item(x, y, w, h)
  local before = value
  if pressed then drag = id end
  if drag == id then value = lo + (hi - lo) * math.clamp((mx - x) / w, 0, 1) end
  if focused then
    local step = (hi - lo) / 20
    if Input.control_pressed("Left") or Input.control_pressed("pad left") then value = value - step end
    if Input.control_pressed("Right") or Input.control_pressed("pad right") then value = value + step end
  end
  value = math.clamp(value, lo, hi)
  UI.rect(x, y, w, h, UI.style.back, UI.style.rounding)
  local c = UI.style.focus
  UI.rect(x, y, w * (value - lo) / (hi - lo), h, {c[1], c[2], c[3], focused and 0.9 or 0.45}, UI.style.rounding)
  UI.text(x + 16, y + h / 2 - UI.style.size * 0.6, label, UI.style.size, UI.style.text, "left")
  return value, value ~= before
end
-- A line of text. Returns it, and whether Enter was pressed.
function UI.field(x, y, w, h, label, value, most)
  local _, focused, _, confirmed = item(x, y, w, h)
  value = tostring(value or "")
  if focused then
    writes = true
    for c in typed(true):gmatch("[%z\1-\127\194-\244][\128-\191]*") do
      if c == "\b" then value = value:gsub("[%z\1-\127\194-\244][\128-\191]*$", "")
      elseif c:byte() >= 32 and c ~= "\127" and utf8_length(value) < (most or 64) then value = value .. c end
    end
  end
  panel(x, y, w, h, false, "")
  local s = UI.style
  local line = y + h / 2 - s.size * 0.6
  local empty = value == "" and not focused
  UI.text(x + 16, line, empty and label or value .. (focused and blink % 60 < 30 and "|" or ""), s.size, empty and {s.text[1], s.text[2], s.text[3], 0.45} or s.text, "left")
  if focused then UI.rect(x, y + h - 3, w, 3, s.focus) end
  return value, confirmed
end
function UI.hovered() return was_over or over_any end
)LUA";

ScriptEngine& engineOf(lua_State* L) {
    return **static_cast<ScriptEngine**>(lua_getextraspace(L));
}

World& worldOf(lua_State* L) {
    return engineOf(L).world();
}

// Of whoever plays the entity whose script runs.
Input& inputOf(lua_State* L) {
    return worldOf(L).inputFor(engineOf(L).current());
}

void pushVec3(lua_State* L, const Vec3& v) {
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, static_cast<double>(v.x));
    lua_setfield(L, -2, "x");
    lua_pushnumber(L, static_cast<double>(v.y));
    lua_setfield(L, -2, "y");
    lua_pushnumber(L, static_cast<double>(v.z));
    lua_setfield(L, -2, "z");
    lua_getfield(L, LUA_REGISTRYINDEX, "orange.vec3");
    lua_setmetatable(L, -2);
}

Vec3 toVec3(lua_State* L, int index) {
    luaL_checktype(L, index, LUA_TTABLE);
    index = lua_absindex(L, index);
    Vec3 v;
    const auto read = [&](const char* key) {
        lua_getfield(L, index, key);
        const float f = static_cast<float>(luaL_checknumber(L, -1));
        lua_pop(L, 1);
        if (!std::isfinite(f)) luaL_error(L, "vector component '%s' is not finite", key);
        return f;
    };
    v.x = read("x");
    v.y = read("y");
    v.z = read("z");
    return v;
}

Vec4 toColor(lua_State* L, int index, const Vec4& fallback) {
    if (lua_isnoneornil(L, index)) return fallback;
    luaL_checktype(L, index, LUA_TTABLE);
    float c[4] = {1, 1, 1, 1};
    for (int i = 0; i < 4; ++i) {
        lua_rawgeti(L, index, i + 1);
        if (lua_isnumber(L, -1)) c[i] = static_cast<float>(lua_tonumber(L, -1));
        lua_pop(L, 1);
    }
    return Vec4{c[0], c[1], c[2], c[3]};
}

// Entity handles are cached so the same entity is always the same Lua value and works as a table key.
void pushEntity(lua_State* L, Entity e) {
    if (!worldOf(L).scene.valid(e)) {
        lua_pushnil(L);
        return;
    }
    lua_getfield(L, LUA_REGISTRYINDEX, "orange.entities");
    lua_rawgeti(L, -1, static_cast<lua_Integer>(e));
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        *static_cast<Entity*>(lua_newuserdatauv(L, sizeof(Entity), 0)) = e;
        luaL_setmetatable(L, kEntityMeta);
        lua_pushvalue(L, -1);
        lua_rawseti(L, -3, static_cast<lua_Integer>(e));
    }
    lua_remove(L, -2);
}

Entity rawEntity(lua_State* L, int index) {
    return *static_cast<Entity*>(luaL_checkudata(L, index, kEntityMeta));
}

Entity toEntity(lua_State* L, int index) {
    const Entity e = rawEntity(L, index);
    if (!worldOf(L).scene.valid(e)) luaL_error(L, "entity was destroyed (check entity.valid first)");
    return e;
}

Entity optEntity(lua_State* L, int index) {
    return lua_isnoneornil(L, index) ? kNoEntity : rawEntity(L, index);
}

void pushJson(lua_State* L, const Json& j) {
    luaL_checkstack(L, 4, "json");
    if (j.is_boolean()) {
        lua_pushboolean(L, j.get<bool>());
    } else if (j.is_number()) {
        lua_pushnumber(L, j.get<double>());
    } else if (j.is_string()) {
        lua_pushstring(L, j.get<std::string>().c_str());
    } else if (j.is_array() && j.size() == 3 && j[0].is_number() && j[1].is_number() && j[2].is_number()) {
        pushVec3(L, Vec3{j[0], j[1], j[2]});
    } else {
        lua_pushnil(L);
    }
}

// Reflection visitors: script access to every component field comes from the same reflect() as saving.
struct LuaGet {
    lua_State* L;
    const char* key;
    bool found = false;
    bool match(const char* n) { return !found && (found = std::strcmp(n, key) == 0); }
    void field(const char* n, bool& v, const FieldInfo& = {}) { if (match(n)) lua_pushboolean(L, v); }
    void field(const char* n, float& v, const FieldInfo& = {}) { if (match(n)) lua_pushnumber(L, static_cast<double>(v)); }
    void field(const char* n, std::string& v, const FieldInfo& = {}) { if (match(n)) lua_pushstring(L, v.c_str()); }
    void field(const char* n, int& v, const FieldInfo& f = {}) {
        if (!match(n)) return;
        if (f.enumNames != nullptr) lua_pushstring(L, f.enumNames[v]);
        else lua_pushinteger(L, v);
    }
    void field(const char* n, Vec3& v, const FieldInfo& = {}) { if (match(n)) pushVec3(L, v); }
    void field(const char* n, Vec4& v, const FieldInfo& = {}) {
        if (!match(n)) return;
        lua_createtable(L, 4, 0);
        const float c[4] = {v.x, v.y, v.z, v.w};
        for (int i = 0; i < 4; ++i) {
            lua_pushnumber(L, static_cast<double>(c[i]));
            lua_rawseti(L, -2, i + 1);
        }
    }
    void field(const char* n, Quat& v, const FieldInfo& = {}) { if (match(n)) pushVec3(L, toEuler(v)); }
};

struct LuaSet {
    lua_State* L;
    const char* key;
    int value;
    bool found = false;
    bool match(const char* n) { return !found && (found = std::strcmp(n, key) == 0); }
    void field(const char* n, bool& v, const FieldInfo& = {}) { if (match(n)) v = lua_toboolean(L, value) != 0; }
    void field(const char* n, float& v, const FieldInfo& = {}) { if (match(n)) v = static_cast<float>(luaL_checknumber(L, value)); }
    void field(const char* n, std::string& v, const FieldInfo& = {}) { if (match(n)) v = luaL_checkstring(L, value); }
    void field(const char* n, int& v, const FieldInfo& f = {}) {
        if (!match(n)) return;
        if (f.enumNames == nullptr) {
            v = static_cast<int>(luaL_checkinteger(L, value));
            return;
        }
        const char* s = luaL_checkstring(L, value);
        for (int i = 0; i < f.enumCount; ++i) {
            if (std::strcmp(s, f.enumNames[i]) == 0) {
                v = i;
                return;
            }
        }
        luaL_error(L, "'%s' is not a valid %s", s, n);
    }
    void field(const char* n, Vec3& v, const FieldInfo& = {}) { if (match(n)) v = toVec3(L, value); }
    void field(const char* n, Vec4& v, const FieldInfo& = {}) { if (match(n)) v = toColor(L, value, v); }
    void field(const char* n, Quat& v, const FieldInfo& = {}) { if (match(n)) v = fromEuler(toVec3(L, value)); }
};

struct ComponentRef {
    Entity entity;
    int type;
};

template <class Fn>
bool withComponent(Scene& scene, Entity e, int type, Fn&& fn) {
    int i = 0;
    bool done = false;
    forEachType(OptionalComponents{}, [&]<class T>() {
        if (i++ == type) {
            if (T* c = scene.get<T>(e)) {
                fn(*c);
                done = true;
            }
        }
    });
    return done;
}

int componentType(const char* name) {
    int i = 0;
    int found = -1;
    forEachType(OptionalComponents{}, [&]<class T>() {
        if (std::strcmp(T::kName, name) == 0) found = i;
        ++i;
    });
    return found;
}

int componentIndex(lua_State* L) {
    const ComponentRef& ref = *static_cast<ComponentRef*>(luaL_checkudata(L, 1, kComponentMeta));
    LuaGet get{L, luaL_checkstring(L, 2)};
    if (!withComponent(worldOf(L).scene, ref.entity, ref.type, [&](auto& c) { c.reflect(get); })) {
        return luaL_error(L, "component no longer exists");
    }
    if (!get.found) return luaL_error(L, "component has no field '%s'", get.key);
    return 1;
}

int componentNewIndex(lua_State* L) {
    const ComponentRef& ref = *static_cast<ComponentRef*>(luaL_checkudata(L, 1, kComponentMeta));
    Scene& scene = worldOf(L).scene;
    LuaSet set{L, luaL_checkstring(L, 2), 3};
    const bool exists = withComponent(scene, ref.entity, ref.type, [&](auto& c) {
        c.reflect(set);
        using T = std::decay_t<decltype(c)>;
        if constexpr (std::is_same_v<T, MeshRenderer> || std::is_same_v<T, RigidBody> || std::is_same_v<T, Collider> ||
                      std::is_same_v<T, CharacterController> || std::is_same_v<T, Joint>) {
            scene.pool<T>().touch(ref.entity);
        }
    });
    if (!exists) return luaL_error(L, "component no longer exists");
    if (!set.found) return luaL_error(L, "component has no field '%s'", set.key);
    return 0;
}

Vec3 worldPosition(Scene& scene, Entity e) {
    scene.updateTransforms();
    const Mat4& w = scene.transform(e).world;
    return Vec3{w.m[3][0], w.m[3][1], w.m[3][2]};
}

int entityIndex(lua_State* L) {
    const Entity e = rawEntity(L, 1);
    const char* key = luaL_checkstring(L, 2);
    World& world = worldOf(L);
    Scene& scene = world.scene;
    const std::string_view k(key);
    if (k == "valid") {
        lua_pushboolean(L, scene.valid(e));
        return 1;
    }
    // Methods live in the metatable.
    luaL_getmetatable(L, kEntityMeta);
    lua_getfield(L, -1, key);
    if (!lua_isnil(L, -1) && k.substr(0, 2) != "__") return 1;
    lua_pop(L, 2);
    toEntity(L, 1);
    const Transform& t = scene.transform(e);
    if (k == "name") lua_pushstring(L, scene.info(e).name.c_str());
    else if (k == "active") lua_pushboolean(L, scene.info(e).active);
    else if (k == "position") pushVec3(L, t.position);
    else if (k == "rotation") pushVec3(L, toEuler(t.rotation));
    else if (k == "scale") pushVec3(L, t.scale);
    else if (k == "world_position") pushVec3(L, worldPosition(scene, e));
    else if (k == "forward") pushVec3(L, rotate(t.rotation, Vec3{0, 0, -1}));
    else if (k == "right") pushVec3(L, rotate(t.rotation, Vec3{1, 0, 0}));
    else if (k == "up") pushVec3(L, rotate(t.rotation, Vec3{0, 1, 0}));
    else if (k == "parent") pushEntity(L, t.parent);
    else if (k == "submerged") {
        const CharacterController* c = scene.get<CharacterController>(e);
        lua_pushnumber(L, c != nullptr ? static_cast<double>(c->submerged) : 0.0);
    } else if (k == "grounded") {
        const CharacterController* cc = scene.get<CharacterController>(e);
        lua_pushboolean(L, cc != nullptr && cc->grounded);
    } else if (k == "velocity") {
        const CharacterController* cc = scene.get<CharacterController>(e);
        pushVec3(L, cc != nullptr ? cc->velocity : world.physics.velocity(e));
    } else {
        return luaL_error(L, "entity has no field '%s'", key);
    }
    return 1;
}

int entityNewIndex(lua_State* L) {
    const Entity e = toEntity(L, 1);
    const std::string_view k(luaL_checkstring(L, 2));
    World& world = worldOf(L);
    Scene& scene = world.scene;
    Transform& t = scene.transform(e);
    if (k == "name") scene.info(e).name = luaL_checkstring(L, 3);
    else if (k == "active") scene.setActive(e, lua_toboolean(L, 3) != 0);
    else if (k == "velocity") {
        const Vec3 v = toVec3(L, 3);
        if (CharacterController* cc = scene.get<CharacterController>(e)) cc->velocity = v;
        else world.physics.setVelocity(e, v);
    } else if (k == "position" || k == "rotation" || k == "scale") {
        const Vec3 v = toVec3(L, 3);
        if (k == "position") t.position = v;
        else if (k == "rotation") t.rotation = fromEuler(v);
        else {
            const bool changed = lengthSquared(t.scale - v) > 0;
            t.scale = v;
            std::vector<Entity> below;  // Colliders have the size of what they are on.
            if (changed) scene.collectSubtree(e, below);
            for (const Entity b : below) {
                if (scene.get<Collider>(b) != nullptr) scene.pool<Collider>().touch(b);
            }
        }
        scene.markDirty(e);
        world.physics.teleport(scene, e);
    } else {
        return luaL_error(L, "entity field '%s' cannot be set", lua_tostring(L, 2));
    }
    return 0;
}

int entityEqual(lua_State* L) {
    lua_pushboolean(L, luaL_testudata(L, 1, kEntityMeta) != nullptr && luaL_testudata(L, 2, kEntityMeta) != nullptr && rawEntity(L, 1) == rawEntity(L, 2));
    return 1;
}

int entityGet(lua_State* L) {
    const Entity e = toEntity(L, 1);
    const char* name = luaL_checkstring(L, 2);
    const int type = componentType(name);
    if (type < 0) return luaL_error(L, "unknown component '%s'", name);
    if (!withComponent(worldOf(L).scene, e, type, [](auto&) {})) {
        lua_pushnil(L);
        return 1;
    }
    *static_cast<ComponentRef*>(lua_newuserdatauv(L, sizeof(ComponentRef), 0)) = ComponentRef{e, type};
    luaL_setmetatable(L, kComponentMeta);
    return 1;
}

int entityAdd(lua_State* L) {
    const Entity e = toEntity(L, 1);
    const char* name = luaL_checkstring(L, 2);
    if (componentType(name) < 0) return luaL_error(L, "unknown component '%s'", name);
    Scene& scene = worldOf(L).scene;
    forEachType(OptionalComponents{}, [&]<class T>() {
        if (std::strcmp(T::kName, name) == 0) scene.add<T>(e);
    });
    return entityGet(L);
}

int entityScript(lua_State* L) {
    const Entity e = toEntity(L, 1);
    engineOf(L).startNow(e);  // Scripts may ask for each other in start(), in any order.
    const Script* s = worldOf(L).scene.get<Script>(e);
    if (s == nullptr || s->instanceRef < 0) lua_pushnil(L);
    else lua_rawgeti(L, LUA_REGISTRYINDEX, s->instanceRef);
    return 1;
}

int entityDestroy(lua_State* L) {
    const Entity e = rawEntity(L, 1);
    if (worldOf(L).scene.valid(e)) worldOf(L).requestDestroy(e);
    return 0;
}

int entityChildren(lua_State* L) {
    std::vector<Entity> children = worldOf(L).scene.transform(toEntity(L, 1)).children;
    std::erase_if(children, [&](Entity c) { return worldOf(L).scene.info(c).transient; });
    lua_createtable(L, static_cast<int>(children.size()), 0);
    for (std::size_t i = 0; i < children.size(); ++i) {
        pushEntity(L, children[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int entityFindChild(lua_State* L) {
    Scene& scene = worldOf(L).scene;
    const std::string name = luaL_checkstring(L, 2);
    std::vector<Entity> stack{toEntity(L, 1)};
    while (!stack.empty()) {
        const Entity e = stack.back();
        stack.pop_back();
        for (const Entity c : scene.transform(e).children) {
            if (scene.info(c).name == name) {
                pushEntity(L, c);
                return 1;
            }
            stack.push_back(c);
        }
    }
    lua_pushnil(L);
    return 1;
}

int entityMove(lua_State* L) {
    World& world = worldOf(L);
    const Entity e = toEntity(L, 1);
    CharacterController* cc = world.scene.get<CharacterController>(e);
    if (cc == nullptr) return luaL_error(L, "move() needs a CharacterController");
    const Vec3 wish = toVec3(L, 2);
    cc->velocity.x = wish.x;
    cc->velocity.z = wish.z;
    world.physics.moveCharacter(world.scene, e, World::kTick);
    return 0;
}

int entityImpulse(lua_State* L) {
    const Entity e = toEntity(L, 1);
    const Vec3 impulse = toVec3(L, 2);
    if (lua_isnoneornil(L, 3)) {
        worldOf(L).physics.applyImpulse(e, impulse);
    } else {
        const Vec3 point = toVec3(L, 3);
        worldOf(L).physics.applyImpulse(e, impulse, &point);
    }
    return 0;
}

int entitySpin(lua_State* L) {
    worldOf(L).physics.setAngularVelocity(toEntity(L, 1), toVec3(L, 2));
    return 0;
}

int entityLookAt(lua_State* L) {
    Scene& scene = worldOf(L).scene;
    const Entity e = toEntity(L, 1);
    const Vec3 d = toVec3(L, 2) - worldPosition(scene, e);
    if (lengthSquared(d) > 1e-10f) {
        const float yaw = degrees(calc::atan2(-d.x, -d.z));
        const float pitch = degrees(calc::atan2(d.y, std::sqrt(d.x * d.x + d.z * d.z)));
        scene.transform(e).rotation = fromEuler(Vec3{pitch, yaw, 0});
        scene.markDirty(e);
    }
    return 0;
}

int entityRestartParticles(lua_State* L) {
    worldOf(L).particles.restart(toEntity(L, 1));
    return 0;
}

// e:play("Run", 0.2) cross fades to a clip. Asking for the clip that already plays changes nothing.
int entityPlay(lua_State* L) {
    World& world = worldOf(L);
    Animator* a = world.scene.get<Animator>(toEntity(L, 1));
    if (a == nullptr) return luaL_error(L, "play() needs an Animator");
    if (!a->graph.empty()) return luaL_error(L, "play() does nothing while %s chooses the clips. Use animate()", a->graph.c_str());
    const char* clip = luaL_checkstring(L, 2);
    const Rig* rig = world.assets.rig(a->rig);
    if (rig == nullptr || rig->findClip(clip) < 0) return luaL_error(L, "'%s' has no clip '%s'", a->rig.c_str(), clip);
    if (a->clip == clip && a->finished) {  // A one shot clip starts over.
        a->time = 0;
        a->finished = false;
    }
    a->clip = clip;
    a->playing = true;
    if (!lua_isnoneornil(L, 3)) a->fade = std::max(0.0f, static_cast<float>(luaL_checknumber(L, 3)));
    return 0;
}

Entity sequenceOf(lua_State* L) {
    const Entity e = toEntity(L, 1);
    if (worldOf(L).scene.get<Sequence>(e) == nullptr) luaL_error(L, "the entity has no Sequence");
    return e;
}

int sequencePlay(lua_State* L) {
    worldOf(L).sequences.play(worldOf(L).scene, sequenceOf(L), static_cast<float>(luaL_optnumber(L, 2, 0)));
    return 0;
}

int sequenceStop(lua_State* L) {
    World& w = worldOf(L);
    w.sequences.stop(w.scene, w.assets, &w.audio, sequenceOf(L), false);
    return 0;
}

int sequenceSkip(lua_State* L) {
    World& w = worldOf(L);
    w.sequences.stop(w.scene, w.assets, &w.audio, sequenceOf(L), true);
    return 0;
}

// Seconds since it began, or nil when it is not playing.
int sequenceTime(lua_State* L) {
    const Sequence& s = *worldOf(L).scene.get<Sequence>(sequenceOf(L));
    if (s.playing) lua_pushnumber(L, static_cast<double>(s.time));
    else lua_pushnil(L);
    return 1;
}

// The entity itself, the model below it, or the one it is part of.
Entity animatorNear(lua_State* L) {
    Scene& scene = worldOf(L).scene;
    const Entity e = toEntity(L, 1);
    std::vector<Entity> stack{e};
    while (!stack.empty()) {
        const Entity c = stack.back();
        stack.pop_back();
        if (scene.get<Animator>(c) != nullptr) return c;
        const std::vector<Entity>& children = scene.transform(c).children;
        stack.insert(stack.end(), children.rbegin(), children.rend());
    }
    const Entity above = AnimationSystem::animatorOf(scene, e);
    if (above == kNoEntity) luaL_error(L, "the entity has no Animator");
    return above;
}

// Ragdoll.start(entity, {mass, velocity})
int ragdollStart(lua_State* L) {
    World& w = worldOf(L);
    const Entity e = animatorNear(L);
    RagdollOptions options;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "mass");
        options.mass = std::max(static_cast<float>(luaL_optnumber(L, -1, 70)), 0.1f);
        lua_getfield(L, 2, "velocity");
        if (!lua_isnil(L, -1)) options.velocity = toVec3(L, lua_gettop(L));
        lua_pop(L, 2);
    }
    lua_pushboolean(L, w.ragdolls.active(e) || w.ragdolls.start(w.scene, w.assets, w.physics, w.animation, e, options));
    return 1;
}

int ragdollStop(lua_State* L) {
    World& w = worldOf(L);
    w.ragdolls.stop(w.scene, w.assets, w.animation, animatorNear(L), static_cast<float>(luaL_optnumber(L, 2, 0.6)));
    return 0;
}

int ragdollActive(lua_State* L) {
    lua_pushboolean(L, worldOf(L).ragdolls.active(animatorNear(L)));
    return 1;
}

// The body of a bone, to push it or to ask how fast it is.
int ragdollPart(lua_State* L) {
    World& w = worldOf(L);
    const Entity part = w.ragdolls.part(w.scene, w.assets, animatorNear(L), luaL_optstring(L, 2, ""));
    if (part == kNoEntity) lua_pushnil(L);
    else pushEntity(L, part);
    return 1;
}

// Whose body a part belongs to, as after a raycast. The character if there is one, otherwise the model.
int ragdollOwner(lua_State* L) {
    World& w = worldOf(L);
    Entity e = w.ragdolls.ownerOf(toEntity(L, 1));
    if (e == kNoEntity) {
        lua_pushnil(L);
        return 1;
    }
    for (Entity p = e; w.scene.valid(p); p = w.scene.transform(p).parent) {
        if (w.scene.get<CharacterController>(p) != nullptr) e = p;
    }
    pushEntity(L, e);
    return 1;
}

// Limbs.look(entity, point or entity), or nil to look ahead.
int limbsLook(lua_State* L) {
    World& w = worldOf(L);
    const Entity e = animatorNear(L);
    if (w.scene.get<Limbs>(e) == nullptr) w.scene.add<Limbs>(e).feet = false;
    if (lua_isnoneornil(L, 2)) w.limbs.lookAhead(e);
    else if (luaL_testudata(L, 2, kEntityMeta) != nullptr) w.limbs.lookAt(e, toEntity(L, 2));
    else w.limbs.lookAt(e, toVec3(L, 2));
    return 0;
}

// Limbs.reach(entity, bone, point, seconds), or nil for the point to let go.
int limbsReach(lua_State* L) {
    World& w = worldOf(L);
    const Entity e = animatorNear(L);
    const Rig* rig = w.assets.rig(w.scene.get<Animator>(e)->rig);
    const char* name = luaL_checkstring(L, 2);
    const int bone = rig != nullptr ? rig->findNode(name) : -1;
    if (bone < 0) return luaL_error(L, "there is no bone '%s'", name);
    if (w.scene.get<Limbs>(e) == nullptr) w.scene.add<Limbs>(e).feet = false;
    const float seconds = static_cast<float>(luaL_optnumber(L, 4, 0.25));
    if (lua_isnoneornil(L, 3)) w.limbs.letGo(e, bone, seconds);
    else w.limbs.hold(e, bone, toVec3(L, 3), seconds);
    return 0;
}

// Height and normal of the surface at a time that matches what is drawn, or nil.
int waterHeight(lua_State* L) {
    World& world = worldOf(L);
    float height = 0;
    Vec3 normal;
    if (!waterAt(world.scene, world.time, static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2)), height, &normal)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushnumber(L, static_cast<double>(height));
    pushVec3(L, normal);
    return 2;
}

int waterDepth(lua_State* L) {
    World& world = worldOf(L);
    const Vec3 p = toVec3(L, 1);
    float height = 0;
    lua_pushnumber(L, waterAt(world.scene, world.time, p.x, p.z, height) ? std::max(static_cast<double>(height - p.y), 0.0) : 0.0);
    return 1;
}

// The curve of an entity with a Path. A script may ask before the first tick has looked at it.
const PathCurve& pathOf(lua_State* L) {
    World& world = worldOf(L);
    const Entity e = toEntity(L, 1);
    const PathCurve* curve = world.paths.curve(e);
    if (curve == nullptr && world.scene.get<Path>(e) != nullptr) {
        world.scene.updateTransforms();
        world.paths.sync(world.scene, world.assets);
        curve = world.paths.curve(e);
    }
    if (curve == nullptr) luaL_error(L, "this entity has no Path with at least two points");
    return *curve;
}

int pathLength(lua_State* L) {
    lua_pushnumber(L, static_cast<double>(pathOf(L).length()));
    return 1;
}

int pathAt(lua_State* L) {
    const PathCurve& path = pathOf(L);
    const float distance = static_cast<float>(luaL_checknumber(L, 2));
    pushVec3(L, path.at(distance));
    pushVec3(L, path.direction(distance));
    return 2;
}

int pathNearest(lua_State* L) {
    const PathCurve& path = pathOf(L);
    const float distance = path.nearest(toVec3(L, 2));
    lua_pushnumber(L, static_cast<double>(distance));
    pushVec3(L, path.at(distance));
    return 2;
}

// Height, normal and layer (1 to 4) of the ground at x, z, or nil.
int terrainGround(lua_State* L) {
    World& world = worldOf(L);
    Vec3 point;
    Vec3 normal;
    int layer = 0;
    if (!TerrainSystem::ground(world.scene, world.assets, static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2)), point, normal, &layer)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushnumber(L, static_cast<double>(point.y));
    pushVec3(L, normal);
    lua_pushinteger(L, layer + 1);
    return 3;
}

// Sends an agent somewhere. on_arrive(complete) follows, where complete is false if it could only come near.
int entityGoTo(lua_State* L) {
    World& world = worldOf(L);
    if (!world.navigation.send(world.scene, toEntity(L, 1), toVec3(L, 2))) return luaL_error(L, "go_to() needs a NavAgent");
    return 0;
}

int entityHalt(lua_State* L) {
    World& world = worldOf(L);
    world.navigation.halt(world.scene, toEntity(L, 1));
    return 0;
}

int entityWalking(lua_State* L) {
    const NavAgent* a = worldOf(L).scene.get<NavAgent>(toEntity(L, 1));
    lua_pushboolean(L, a != nullptr && (a->state == NavAgent::Waiting || a->state == NavAgent::Walking));
    return 1;
}

// A list of corners and whether it leads all the way, or nil.
int navPath(lua_State* L) {
    World& world = worldOf(L);
    std::vector<Vec3> path;
    bool complete = false;
    if (!world.navigation.map.path(toVec3(L, 1), toVec3(L, 2), path, &complete)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, static_cast<int>(path.size()), 0);
    for (std::size_t i = 0; i < path.size(); ++i) {
        pushVec3(L, path[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_pushboolean(L, complete);
    return 2;
}

int navNearest(lua_State* L) {
    Vec3 out;
    if (worldOf(L).navigation.map.nearest(toVec3(L, 1), std::clamp(static_cast<float>(luaL_optnumber(L, 2, 3)), 0.0f, 100.0f), out)) pushVec3(L, out);
    else lua_pushnil(L);
    return 1;
}

int navRandom(lua_State* L) {
    World& world = worldOf(L);
    Vec3 out;
    if (world.navigation.map.randomPoint(toVec3(L, 1), static_cast<float>(luaL_checknumber(L, 2)), world.navigation.nextPick(), out)) pushVec3(L, out);
    else lua_pushnil(L);
    return 1;
}

int navClear(lua_State* L) {
    lua_pushboolean(L, worldOf(L).navigation.map.clear(toVec3(L, 1), toVec3(L, 2)));
    return 1;
}

int navRebuild(lua_State* L) {
    World& world = worldOf(L);
    const Vec3 middle = toVec3(L, 1);
    const Vec3 half = toVec3(L, 2) * 0.5f;
    world.navigation.rebuild(world.scene, world.assets, middle - half, middle + half);
    return 0;
}

int entityAnimate(lua_State* L) {
    World& world = worldOf(L);
    Animator* a = world.scene.get<Animator>(toEntity(L, 1));
    if (a == nullptr || a->graph.empty()) return luaL_error(L, "animate() needs an Animator with a graph");
    const char* name = luaL_checkstring(L, 2);
    const float value = lua_isnoneornil(L, 3) ? 1.0f : (lua_isboolean(L, 3) ? static_cast<float>(lua_toboolean(L, 3)) : static_cast<float>(luaL_checknumber(L, 3)));
    if (!world.animation.setParameter(world.assets, *a, name, value)) return luaL_error(L, "'%s' has no parameter '%s'", a->graph.c_str(), name);
    return 0;
}

int entityAnimationState(lua_State* L) {
    World& world = worldOf(L);
    const Animator* a = world.scene.get<Animator>(toEntity(L, 1));
    const AnimGraph* graph = a != nullptr ? world.assets.animGraph(a->graph) : nullptr;
    if (graph == nullptr) return luaL_error(L, "animation_state() needs an Animator with a graph");
    const std::size_t layer = static_cast<std::size_t>(luaL_optinteger(L, 2, 1) - 1);
    if (a->playback.version != graph->version || layer >= a->playback.layers.size() || a->playback.layers[layer].state < 0) lua_pushnil(L);
    else lua_pushstring(L, graph->layers[layer].states[static_cast<std::size_t>(a->playback.layers[layer].state)].name.c_str());
    return 1;
}

int entityAnimationDone(lua_State* L) {
    const Animator* a = worldOf(L).scene.get<Animator>(toEntity(L, 1));
    lua_pushboolean(L, a != nullptr && a->finished);
    return 1;
}

int entityBone(lua_State* L) {
    World& world = worldOf(L);
    Mat4 m;
    if (!world.animation.boneTransform(world.scene, world.assets, toEntity(L, 1), luaL_checkstring(L, 2), m)) {
        lua_pushnil(L);
        return 1;
    }
    Vec3 p;
    Quat q;
    Vec3 s;
    decomposeTransform(m, p, q, s);
    pushVec3(L, p);
    pushVec3(L, toEuler(q));
    return 2;
}

int entityToString(lua_State* L) {
    const Entity e = rawEntity(L, 1);
    Scene& scene = worldOf(L).scene;
    lua_pushfstring(L, "Entity(%s)", scene.valid(e) ? scene.info(e).name.c_str() : "destroyed");
    return 1;
}

// Lets a task run as the entity that started it. Returns who it was before.
int runAs(lua_State* L) {
    const auto* e = static_cast<const Entity*>(luaL_testudata(L, 1, kEntityMeta));  // It may be gone by now.
    pushEntity(L, engineOf(L).as(e != nullptr ? *e : kNoEntity));
    return 1;
}

int sceneCamera(lua_State* L) {
    World& w = worldOf(L);
    const World::Player* p = w.playerOf(engineOf(L).current());
    pushEntity(L, p != nullptr && w.scene.valid(p->camera) ? p->camera : w.mainCamera());
    return 1;
}

int inputPlayer(lua_State* L) {
    const World::Player* p = worldOf(L).playerOf(engineOf(L).current());
    lua_pushinteger(L, p != nullptr ? p->number : 1);
    return 1;
}

int scenePlayers(lua_State* L) {
    World& w = worldOf(L);
    lua_newtable(L);
    lua_Integer n = 0;
    if (w.players.empty()) {
        for (const Entity e : w.scene.pool<PlayerEntity>().entities()) {
            pushEntity(L, e);
            lua_rawseti(L, -2, ++n);
        }
    }
    for (const World::Player& p : w.players) {
        if (!w.scene.valid(p.entity)) continue;
        pushEntity(L, p.entity);
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

int sceneFind(lua_State* L) {
    pushEntity(L, worldOf(L).scene.find(luaL_checkstring(L, 1)));
    return 1;
}

int sceneCreate(lua_State* L) {
    pushEntity(L, worldOf(L).scene.create(luaL_optstring(L, 1, "Entity")));
    return 1;
}

int sceneInstantiate(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    Vec3 position;
    Quat rotation;
    const bool hasPosition = !lua_isnoneornil(L, 2);
    const bool hasRotation = !lua_isnoneornil(L, 3);
    if (hasPosition) position = toVec3(L, 2);
    if (hasRotation) rotation = fromEuler(toVec3(L, 3));
    pushEntity(L, worldOf(L).instantiate(name, hasPosition ? &position : nullptr, hasRotation ? &rotation : nullptr));
    return 1;
}

// Scene.decal(material, point, normal, {size, depth, angle, life, fade, opacity, order, on}).
int sceneDecal(lua_State* L) {
    World& world = worldOf(L);
    Scene& scene = world.scene;
    const std::string material = luaL_checkstring(L, 1);
    const Vec3 point = toVec3(L, 2);
    const Vec3 normal = lua_isnoneornil(L, 3) ? Vec3{0, 1, 0} : normalizedOrZero(toVec3(L, 3));
    const bool options = lua_istable(L, 4);
    const auto number = [&](const char* key, float fallback) {
        if (!options) return fallback;
        lua_getfield(L, 4, key);
        const float v = static_cast<float>(luaL_optnumber(L, -1, static_cast<double>(fallback)));
        lua_pop(L, 1);
        return v;
    };
    const float size = number("size", 1);
    const float depth = number("depth", std::max(size * 0.5f, 0.1f));
    const float angle = number("angle", 0);
    Decal d;
    d.material = material;
    d.life = number("life", 0);
    d.fade = number("fade", 1);
    d.opacity = number("opacity", 1);
    d.order = number("order", 0);
    Entity on = kNoEntity;
    if (options) {
        lua_getfield(L, 4, "on");
        on = optEntity(L, -1);
        lua_pop(L, 1);
    }
    const Entity e = scene.create("Decal");
    Transform& t = scene.transform(e);
    t.position = point;
    t.rotation = fromTo(Vec3{0, 1, 0}, normal) * axisAngle(Vec3{0, 1, 0}, radians(angle));
    t.scale = Vec3{size, depth, size};
    scene.add<Decal>(e) = d;
    scene.markDirty(e);
    if (scene.valid(on)) {
        // Turning a box inside something stretched would skew it, so it keeps its own size.
        scene.updateTransforms();
        Vec3 p, scale;
        Quat turn;
        decomposeTransform(scene.transform(on).world, p, turn, scale);
        const Quat own = scene.transform(e).rotation;
        scene.get<Decal>(e)->fixed = scene.transform(e).scale;
        scene.setParent(e, on, true);
        scene.transform(e).rotation = conjugate(turn) * own;
        scene.transform(e).scale = Vec3{1, 1, 1};
        scene.markDirty(e);
    }
    pushEntity(L, e);
    return 1;
}

int sceneLoad(lua_State* L) {
    worldOf(L).requestScene(luaL_checkstring(L, 1));
    return 0;
}

int sceneWith(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    if (componentType(name) < 0) return luaL_error(L, "unknown component '%s'", name);
    std::vector<Entity> list;
    forEachType(OptionalComponents{}, [&]<class T>() {
        if (std::strcmp(T::kName, name) == 0) list = worldOf(L).scene.pool<T>().entities();
    });
    lua_createtable(L, static_cast<int>(list.size()), 0);
    for (std::size_t i = 0; i < list.size(); ++i) {
        pushEntity(L, list[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int checkKey(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    const int code = Input::scancode(name);
    if (code == 0) luaL_error(L, "unknown key '%s'", name);
    return code;
}

int inputKey(lua_State* L) {
    lua_pushboolean(L, inputOf(L).key(checkKey(L)));
    return 1;
}

int inputPressed(lua_State* L) {
    lua_pushboolean(L, inputOf(L).keyPressed(checkKey(L)));
    return 1;
}

int inputButton(lua_State* L) {
    lua_pushboolean(L, inputOf(L).button(static_cast<int>(luaL_checkinteger(L, 1))));
    return 1;
}

int inputButtonPressed(lua_State* L) {
    lua_pushboolean(L, inputOf(L).buttonPressed(static_cast<int>(luaL_checkinteger(L, 1))));
    return 1;
}

int inputMouse(lua_State* L) {
    const Vec2 d = inputOf(L).mouseDelta();
    lua_pushnumber(L, static_cast<double>(d.x));
    lua_pushnumber(L, static_cast<double>(d.y));
    return 2;
}

int inputWheel(lua_State* L) {
    lua_pushnumber(L, static_cast<double>(inputOf(L).wheel()));
    return 1;
}

int inputAxis(lua_State* L) {
    lua_pushnumber(L, static_cast<double>(inputOf(L).axis(luaL_checkstring(L, 1))));
    return 1;
}

int inputLock(lua_State* L) {
    inputOf(L).wantMouseLock = lua_toboolean(L, 1) != 0;
    return 0;
}

// Physics.aim(origin, direction, distance, ignore, most): a shot. See World::aim.
int physicsAim(lua_State* L) {
    RayHit hit;
    Vec3 off;
    const float distance = static_cast<float>(luaL_optnumber(L, 3, 1000.0));
    const float most = std::clamp(static_cast<float>(luaL_optnumber(L, 5, 4.0)), 0.0f, 100.0f);
    if (!worldOf(L).aim(engineOf(L).current(), toVec3(L, 1), toVec3(L, 2), distance, hit, optEntity(L, 4), most, off)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 5);
    pushEntity(L, hit.entity);
    lua_setfield(L, -2, "entity");
    pushVec3(L, hit.point);
    lua_setfield(L, -2, "point");
    pushVec3(L, hit.point + off);
    lua_setfield(L, -2, "seen");
    pushVec3(L, hit.normal);
    lua_setfield(L, -2, "normal");
    lua_pushnumber(L, static_cast<double>(hit.distance));
    lua_setfield(L, -2, "distance");
    return 1;
}

int physicsRaycast(lua_State* L) {
    RayHit hit;
    const Vec3 origin = toVec3(L, 1);
    const Vec3 direction = toVec3(L, 2);
    const float distance = static_cast<float>(luaL_optnumber(L, 3, 1000.0));
    if (!worldOf(L).physics.raycast(origin, direction, distance, hit, optEntity(L, 4))) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 4);
    pushEntity(L, hit.entity);
    lua_setfield(L, -2, "entity");
    pushVec3(L, hit.point);
    lua_setfield(L, -2, "point");
    pushVec3(L, hit.normal);
    lua_setfield(L, -2, "normal");
    lua_pushnumber(L, static_cast<double>(hit.distance));
    lua_setfield(L, -2, "distance");
    return 1;
}

int physicsOverlap(lua_State* L) {
    std::vector<Entity> list;
    worldOf(L).physics.overlapSphere(toVec3(L, 1), static_cast<float>(luaL_checknumber(L, 2)), list);
    lua_createtable(L, static_cast<int>(list.size()), 0);
    int n = 0;
    for (const Entity e : list) {
        pushEntity(L, e);
        if (lua_isnil(L, -1)) lua_pop(L, 1);
        else lua_rawseti(L, -2, ++n);
    }
    return 1;
}

int groupArgument(lua_State* L, const char* name) {
    const int group = SoundGroup::find(name);
    return group >= 0 ? group : luaL_error(L, "there is no sound group '%s', only Effects, Music, Voice, Ambience and Interface", name);
}

// Audio.play(file, {volume, pitch, position, range, on, group, loop, fade}) or Audio.play(entity), for its AudioSource.
// Returns a number for Audio.stop and Audio.change. It says nothing about whether the sound can be heard, because
// that differs between computers, and a recording has to play back the same on all of them.
int audioPlay(lua_State* L) {
    World& w = worldOf(L);
    if (luaL_testudata(L, 1, kEntityMeta) != nullptr) {
        const Entity e = toEntity(L, 1);
        if (w.scene.get<AudioSource>(e) == nullptr) return luaL_error(L, "the entity has no AudioSource");
        w.startSource(e);
        return 0;
    }
    const char* clip = luaL_checkstring(L, 1);
    PlaySound how;
    Entity on = kNoEntity;
    if (lua_istable(L, 2)) {
        const auto number = [&](const char* name, float otherwise) {
            lua_getfield(L, 2, name);
            const float v = static_cast<float>(luaL_optnumber(L, -1, static_cast<double>(otherwise)));
            lua_pop(L, 1);
            return v;
        };
        lua_getfield(L, 2, "on");
        if (!lua_isnil(L, -1)) {
            on = toEntity(L, lua_gettop(L));
            how.position = translationOf(w.scene.transform(on).world);
            how.range = 40;
        }
        lua_getfield(L, 2, "position");
        if (!lua_isnil(L, -1)) {
            how.position = toVec3(L, lua_gettop(L));
            how.range = 40;
        }
        lua_getfield(L, 2, "group");
        if (!lua_isnil(L, -1)) how.group = groupArgument(L, luaL_checkstring(L, -1));
        lua_getfield(L, 2, "loop");
        how.loop = lua_toboolean(L, -1) != 0;
        lua_pop(L, 4);
        how.volume = number("volume", 1);
        how.pitch = number("pitch", 1);
        how.fade = number("fade", 0);
        how.range = number("range", how.range);
    }
    if (how.range <= 0 && !w.shownHere(engineOf(L).current())) how.volume = 0;  // Only for the ears of somebody else.
    const std::uint32_t id = w.audio.play(clip, how);
    if (on != kNoEntity) w.carry(on, id);
    lua_pushinteger(L, id);
    return 1;
}

// Audio.stop(sound or entity, seconds)
int audioStop(lua_State* L) {
    World& w = worldOf(L);
    const float fade = static_cast<float>(luaL_optnumber(L, 2, 0.05));
    if (luaL_testudata(L, 1, kEntityMeta) != nullptr) w.stopSource(toEntity(L, 1), fade);
    else w.audio.stop(static_cast<std::uint32_t>(luaL_checkinteger(L, 1)), fade);
    return 0;
}

// Audio.change(sound, volume, pitch, seconds)
int audioChange(lua_State* L) {
    worldOf(L).audio.change(static_cast<std::uint32_t>(luaL_checkinteger(L, 1)), static_cast<float>(luaL_checknumber(L, 2)), static_cast<float>(luaL_optnumber(L, 3, 1)),
                            static_cast<float>(luaL_optnumber(L, 4, 0.1)));
    return 0;
}

// Audio.music(file, {volume, fade}), or nil for silence.
int audioMusic(lua_State* L) {
    float volume = 1;
    float fade = 1.5f;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "volume");
        volume = static_cast<float>(luaL_optnumber(L, -1, 1));
        lua_getfield(L, 2, "fade");
        fade = static_cast<float>(luaL_optnumber(L, -1, 1.5));
        lua_pop(L, 2);
    }
    worldOf(L).audio.music(luaL_optstring(L, 1, ""), volume, fade);
    return 0;
}

// Loudness of everything or of one group, 0 to 1: Audio.volume(0.5), Audio.volume("Music", 0.5). Returns it.
int audioVolume(lua_State* L) {
    AudioEngine& audio = worldOf(L).audio;
    const bool all = lua_isnoneornil(L, 1) || lua_type(L, 1) == LUA_TNUMBER;
    float& volume = all ? audio.masterVolume : audio.groupVolume[static_cast<std::size_t>(groupArgument(L, luaL_checkstring(L, 1)))];
    const int value = all ? 1 : 2;
    if (lua_isnumber(L, value)) volume = std::clamp(static_cast<float>(lua_tonumber(L, value)), 0.0f, 1.0f);
    lua_pushnumber(L, static_cast<double>(volume));
    return 1;
}

int uiText(lua_State* L) {
    UiItem item;
    item.type = UiItem::Text;
    item.position = Vec2{static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2))};
    item.text = luaL_tolstring(L, 3, nullptr);
    lua_pop(L, 1);
    item.fontSize = std::clamp(static_cast<float>(luaL_optnumber(L, 4, 20)), 4.0f, 300.0f);
    item.color = packColor(toColor(L, 5, Vec4{1, 1, 1, 1}));
    const std::string align = luaL_optstring(L, 6, "left");
    item.align = align == "center" ? 1 : (align == "right" ? 2 : 0);
    if (worldOf(L).shownHere(engineOf(L).current())) worldOf(L).ui.push_back(std::move(item));
    return 0;
}

int uiRect(lua_State* L) {
    UiItem item;
    item.position = Vec2{static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2))};
    item.size = Vec2{static_cast<float>(luaL_checknumber(L, 3)), static_cast<float>(luaL_checknumber(L, 4))};
    item.color = packColor(toColor(L, 5, Vec4{1, 1, 1, 1}));
    item.rounding = static_cast<float>(luaL_optnumber(L, 6, 0));
    if (worldOf(L).shownHere(engineOf(L).current())) worldOf(L).ui.push_back(std::move(item));
    return 0;
}

int uiSize(lua_State* L) {
    lua_pushnumber(L, 720.0 * static_cast<double>(worldOf(L).aspectFor(engineOf(L).current())));
    lua_pushnumber(L, 720.0);
    return 2;
}

int debugLine(lua_State* L) {
    worldOf(L).debugLines.line(toVec3(L, 1), toVec3(L, 2), packColor(toColor(L, 3, Vec4{1, 0.5f, 0, 1})));
    return 0;
}

int timeScale(lua_State* L) {
    World& w = worldOf(L);
    if (lua_isnumber(L, 1)) w.timeScale = std::clamp(static_cast<float>(lua_tonumber(L, 1)), 0.05f, 4.0f);
    lua_pushnumber(L, static_cast<double>(w.timeScale));
    return 1;
}

int timeNow(lua_State* L) {
    lua_pushnumber(L, worldOf(L).time);
    return 1;
}

// Stops everything but the gui() functions of scripts.
int gamePause(lua_State* L) {
    World& w = worldOf(L);
    if (!lua_isnone(L, 1)) w.gamePaused = lua_toboolean(L, 1) != 0;
    lua_pushboolean(L, w.gamePaused);
    return 1;
}

// Returns what is wrong instead of raising an error, which would skip the destructors of the values so far.
const char* readValue(lua_State* L, int index, int depth, Json& out) {
    index = lua_absindex(L, index);
    if (depth > 16 || lua_checkstack(L, 4) == 0) return "a table inside itself cannot be saved";
    switch (lua_type(L, index)) {
        case LUA_TNIL: return nullptr;
        case LUA_TBOOLEAN: out = lua_toboolean(L, index) != 0; return nullptr;
        case LUA_TSTRING: out = lua_tostring(L, index); return nullptr;
        case LUA_TNUMBER:
            if (lua_isinteger(L, index) != 0) out = static_cast<std::int64_t>(lua_tointeger(L, index));
            else if (std::isfinite(lua_tonumber(L, index))) out = lua_tonumber(L, index);
            return nullptr;
        case LUA_TTABLE: break;
        default: return "only numbers, texts, booleans, vectors and tables can be saved";
    }
    const lua_Unsigned length = lua_rawlen(L, index);
    out = length > 0 ? Json::array() : Json::object();
    for (lua_Unsigned i = 1; i <= length; ++i) {
        lua_rawgeti(L, index, static_cast<lua_Integer>(i));
        out.emplace_back();
        const char* problem = readValue(L, -1, depth + 1, out.back());
        lua_pop(L, 1);
        if (problem != nullptr) return problem;
    }
    lua_pushnil(L);
    while (lua_next(L, index) != 0) {
        const char* problem = nullptr;
        if (length == 0 && lua_type(L, -2) == LUA_TSTRING) problem = readValue(L, -1, depth + 1, out[lua_tostring(L, -2)]);
        else if (length == 0 || lua_type(L, -2) != LUA_TNUMBER) problem = "only lists and tables with names can be saved, not a mix";
        lua_pop(L, 1);
        if (problem != nullptr) {
            lua_pop(L, 1);
            return problem;
        }
    }
    return nullptr;
}

void pushValue(lua_State* L, const Json& j) {
    luaL_checkstack(L, 4, "save");
    if (j.is_number_integer()) {
        lua_pushinteger(L, j.get<lua_Integer>());
    } else if (j.is_array()) {
        lua_createtable(L, static_cast<int>(j.size()), 0);
        for (std::size_t i = 0; i < j.size(); ++i) {
            pushValue(L, j[i]);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
    } else if (j.is_object()) {
        const auto number = [&](const char* k) { return j.contains(k) && j[k].is_number(); };
        if (j.size() == 3 && number("x") && number("y") && number("z")) {
            pushVec3(L, Vec3{j["x"], j["y"], j["z"]});
            return;
        }
        lua_createtable(L, 0, static_cast<int>(j.size()));
        for (const auto& [key, value] : j.items()) {
            pushValue(L, value);
            lua_setfield(L, -2, key.c_str());
        }
    } else {
        pushJson(L, j);
    }
}

int saveGet(lua_State* L) {
    const Json& all = worldOf(L).saves.values;
    const auto it = all.find(luaL_checkstring(L, 1));
    if (it != all.end()) pushValue(L, *it);
    else if (lua_isnone(L, 2)) lua_pushnil(L);
    else lua_pushvalue(L, 2);
    return 1;
}

int saveSet(lua_State* L) {
    const char* key = luaL_checkstring(L, 1);
    const char* problem = nullptr;
    {
        SaveData& saves = worldOf(L).saves;
        Json value;
        problem = readValue(L, 2, 0, value);
        if (problem == nullptr) {
            if (value.is_null()) saves.values.erase(key);
            else saves.values[key] = std::move(value);
            saves.touch();
        }
    }
    return problem != nullptr ? luaL_error(L, "%s", problem) : 0;
}

int saveClear(lua_State* L) {
    worldOf(L).saves.values = Json::object();
    worldOf(L).saves.touch();
    return 0;
}

int inputAction(lua_State* L) {
    const Input& input = inputOf(L);
    const char* name = luaL_checkstring(L, 1);
    if (input.actions.find(name) == input.actions.end()) return luaL_error(L, "there is no action '%s'. Actions are set up in Window, Input", name);
    const float v = input.action(name);
    lua_pushboolean(L, v > 0.5f);
    lua_pushnumber(L, static_cast<double>(v));
    return 2;
}

int inputActionPressed(lua_State* L) {
    const Input& input = inputOf(L);
    const char* name = luaL_checkstring(L, 1);
    if (input.actions.find(name) == input.actions.end()) return luaL_error(L, "there is no action '%s'. Actions are set up in Window, Input", name);
    lua_pushboolean(L, input.actionPressed(name));
    return 1;
}

// For UI.field. Asking is what makes the keyboard write.
int inputTyped(lua_State* L) {
    Input& input = inputOf(L);
    input.wantText = lua_toboolean(L, 1) != 0;
    lua_pushstring(L, input.typed().c_str());
    return 1;
}

int inputControlPressed(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    if (!Input::known(name)) return luaL_error(L, "there is no control '%s'", name);
    lua_pushboolean(L, inputOf(L).controlPressed(name));
    return 1;
}

// Without a list it returns the controls of an action. With one it replaces them until the game ends.
int inputBind(lua_State* L) {
    Input& input = inputOf(L);
    std::vector<std::string>& list = input.actions[luaL_checkstring(L, 1)];
    if (lua_istable(L, 2)) {
        std::vector<std::string> next;
        for (lua_Integer i = 1; i <= static_cast<lua_Integer>(lua_rawlen(L, 2)); ++i) {
            lua_rawgeti(L, 2, i);
            const char* c = lua_tostring(L, -1);
            if (c != nullptr && Input::known(c)) next.emplace_back(c);
            lua_pop(L, 1);
        }
        list = std::move(next);
    }
    lua_createtable(L, static_cast<int>(list.size()), 0);
    for (std::size_t i = 0; i < list.size(); ++i) {
        lua_pushstring(L, list[i].c_str());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int inputLast(lua_State* L) {
    const std::string& last = inputOf(L).lastPressed();
    if (last.empty()) lua_pushnil(L);
    else lua_pushstring(L, last.c_str());
    return 1;
}

int inputPadUsed(lua_State* L) {
    lua_pushboolean(L, inputOf(L).padUsed());
    return 1;
}

int inputCursor(lua_State* L) {
    const Input& input = inputOf(L);
    lua_pushnumber(L, input.wantMouseLock ? -1.0 : static_cast<double>(input.cursor.x));
    lua_pushnumber(L, input.wantMouseLock ? -1.0 : static_cast<double>(input.cursor.y));
    return 2;
}

int uiImage(lua_State* L) {
    UiItem item;
    item.type = UiItem::Image;
    item.position = Vec2{static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2))};
    item.size = Vec2{static_cast<float>(luaL_checknumber(L, 3)), static_cast<float>(luaL_checknumber(L, 4))};
    item.text = luaL_checkstring(L, 5);
    item.color = packColor(toColor(L, 6, Vec4{1, 1, 1, 1}));
    item.rounding = static_cast<float>(luaL_optnumber(L, 7, 0));
    if (worldOf(L).shownHere(engineOf(L).current())) worldOf(L).ui.push_back(std::move(item));
    return 0;
}

// All machines run the scripts of all players. Whether to leave, each player decides alone.
bool decidesHere(lua_State* L) { return worldOf(L).shownHere(engineOf(L).current()); }

// Game.host("scenes/main.scene", port, "name", "password", "code" or "list"): starts the scene and lets others in.
int gameHost(lua_State* L) {
    const char* scene = luaL_checkstring(L, 1);
    static const char* const kinds[] = {"", "code", "list", nullptr};
    const int online = luaL_checkoption(L, 5, "", kinds);
    if (decidesHere(L)) worldOf(L).wish = {World::Wish::Host, scene, static_cast<int>(std::clamp<lua_Integer>(luaL_optinteger(L, 2, Session::kPort), 1, 65535)), luaL_optstring(L, 3, ""), luaL_optstring(L, 4, ""), online};
    return 0;
}

// Game.find(port, online): the games in the local network, and those in the list of the relay if online is true, as
// {name, address, port, players, locked, online}. To be called all the time while
// the list is on the screen.
int gameFind(lua_State* L) {
    World& w = worldOf(L);
    lua_newtable(L);
    const int port = static_cast<int>(std::clamp<lua_Integer>(luaL_optinteger(L, 1, Session::kPort), 1, 65535));
    if (w.session != nullptr) return 1;  // All machines have to see the same.
    int n = 0;
    for (const FoundGame& g : w.findGames({port}, lua_toboolean(L, 2) != 0)) {
        if (g.players >= Session::kMaxPlayers) continue;
        lua_createtable(L, 0, 4);
        lua_pushlstring(L, g.name.data(), g.name.size());
        lua_setfield(L, -2, "name");
        lua_pushlstring(L, g.address.data(), g.address.size());
        lua_setfield(L, -2, "address");
        lua_pushinteger(L, g.port);
        lua_setfield(L, -2, "port");
        lua_pushinteger(L, g.players);
        lua_setfield(L, -2, "players");
        lua_pushboolean(L, g.locked ? 1 : 0);
        lua_setfield(L, -2, "locked");
        lua_pushboolean(L, g.online ? 1 : 0);
        lua_setfield(L, -2, "online");
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

int gameJoin(lua_State* L) {
    const char* address = luaL_checkstring(L, 1);
    if (decidesHere(L)) worldOf(L).wish = {World::Wish::Join, address, static_cast<int>(std::clamp<lua_Integer>(luaL_optinteger(L, 2, Session::kPort), 1, 65535)), {}, luaL_optstring(L, 3, "")};
    return 0;
}

int gameLeave(lua_State* L) {
    if (decidesHere(L)) worldOf(L).wish = {World::Wish::Leave, {}, 0};
    return 0;
}

// Game.code(): what others type in to join over the internet, or nil while there is none. To be shown, not to decide.
int gameCode(lua_State* L) {
    const Session* s = worldOf(L).session;
    const std::string code = s != nullptr ? s->code() : std::string();
    if (code.empty()) lua_pushnil(L);
    else lua_pushstring(L, code.c_str());
    return 1;
}

int gameTrouble(lua_State* L) {
    const std::string& why = worldOf(L).sessionTrouble;
    if (why.empty()) lua_pushnil(L);
    else lua_pushstring(L, why.c_str());
    return 1;
}

int gameQuit(lua_State* L) {
    if (decidesHere(L)) worldOf(L).quitRequested = true;
    return 0;
}

int luaPrint(lua_State* L) {
    std::string text;
    for (int i = 1; i <= lua_gettop(L); ++i) {
        if (i > 1) text += "  ";
        text += luaL_tolstring(L, i, nullptr);
        lua_pop(L, 1);
    }
    ORANGE_INFO("%s", text.c_str());
    return 0;
}

int traceback(lua_State* L) {
    const char* message = luaL_tolstring(L, 1, nullptr);
    luaL_traceback(L, L, message, 1);
    return 1;
}

void budgetHook(lua_State* L, lua_Debug*) {
    luaL_error(L, "script ran for too long (endless loop?)");
}

// Without a function to call, Lua only keeps the number. The interpreter counts it down, see cmake/Engine.cmake.
void setBudget(lua_State* L, int steps) { lua_sethook(L, nullptr, 0, steps); }

int armThread(lua_State* L) {
    lua_State* co = lua_tothread(L, 1);
    if (co != nullptr && co != L) setBudget(co, kStepBudget);
    return 0;
}

int reportError(lua_State* L) {
    engineOf(L).report(luaL_checkstring(L, 1));
    return 0;
}

int threadTrace(lua_State* L) {
    lua_State* co = lua_tothread(L, 1);
    luaL_traceback(L, co != nullptr ? co : L, luaL_tolstring(L, 2, nullptr), 0);
    return 1;
}

// From scripts made of nodes, while the editor shows one: what was done and what came out of it.
int markStep(lua_State* L) {
    std::vector<std::string> values;
    for (int i = 2; i <= lua_gettop(L); ++i) {
        if (lua_type(L, i) == LUA_TNUMBER) {
            char text[32];
            std::snprintf(text, sizeof text, "%.4g", lua_tonumber(L, i));
            values.emplace_back(text);
            continue;
        }
        const bool speaks = luaL_getmetafield(L, i, "__tostring") != LUA_TNIL;
        if (speaks) lua_pop(L, 1);
        if (lua_type(L, i) == LUA_TTABLE && !speaks) {
            values.push_back(std::to_string(lua_rawlen(L, i)) + " things");
            continue;
        }
        values.emplace_back(luaL_tolstring(L, i, nullptr));
        lua_pop(L, 1);
        if (values.back().size() > 40) values.back().resize(40);
    }
    engineOf(L).seen(engineOf(L).current(), static_cast<int>(luaL_checkinteger(L, 1)), std::move(values));
    return 0;
}

int currentEntity(lua_State* L) {
    const Entity e = engineOf(L).current();
    if (e == kNoEntity) lua_pushnil(L);
    else pushEntity(L, e);
    return 1;
}

void openSafeLibraries(lua_State* L) {
    luaL_requiref(L, "_G", luaopen_base, 1);
    luaL_requiref(L, "table", luaopen_table, 1);
    luaL_requiref(L, "string", luaopen_string, 1);
    luaL_requiref(L, "math", luaopen_math, 1);
    luaL_requiref(L, "coroutine", luaopen_coroutine, 1);
    lua_pop(L, 5);
    // These read files or accept precompiled code, which can crash the interpreter.
    for (const char* name : {"dofile", "loadfile", "load", "collectgarbage"}) {
        lua_pushnil(L);
        lua_setglobal(L, name);
    }
    lua_getglobal(L, "string");
    lua_pushnil(L);
    lua_setfield(L, -2, "dump");
    lua_pop(L, 1);
}

bool readText(const fs::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::stringstream s;
    s << in.rdbuf();
    out = s.str();
    return true;
}

// What a script is made of: Lua, or nodes that become Lua.
bool readScript(const fs::path& path, FlowCode& out, bool marks = false) {
    out = {};
    std::string text;
    if (!readText(path, text)) return false;
    if (path.extension() != ".flow") {
        out.lua = std::move(text);
        return true;
    }
    ScriptGraph graph;
    std::string wrong;
    const Json json = Json::parse(text, nullptr, false);
    if (json.is_discarded()) out.trouble = "the file is damaged";
    else if (!graph.load(json, &wrong)) ORANGE_WARN("%s: left out %s", path.filename().string().c_str(), wrong.c_str());
    if (out.trouble.empty()) out = compileFlow(graph, marks);
    if (out.trouble.empty()) return true;
    if (const ScriptGraph::Node* n = graph.find(out.troubleNode); n != nullptr) out.trouble = std::string("\"") + n->kind->label + "\": " + out.trouble;
    return true;
}

int luaRequire(lua_State* L) {
    const std::string name = luaL_checkstring(L, 1);
    luaL_getsubtable(L, LUA_REGISTRYINDEX, "orange.modules");
    lua_getfield(L, -1, name.c_str());
    if (!lua_isnil(L, -1)) return 1;
    lua_pop(L, 1);
    FlowCode code;
    if (name.find("..") != std::string::npos || !readScript(worldOf(L).assets.resolve(name), code)) {
        return luaL_error(L, "cannot open module '%s'", name.c_str());
    }
    if (!code.trouble.empty()) return luaL_error(L, "%s: %s", name.c_str(), code.trouble.c_str());
    const std::string& text = code.lua;
    if (luaL_loadbufferx(L, text.data(), text.size(), ("@" + name).c_str(), "t") != LUA_OK) return lua_error(L);
    lua_call(L, 0, 1);
    lua_pushvalue(L, -1);
    lua_setfield(L, -3, name.c_str());
    return 1;
}

void setFunctions(lua_State* L, const char* table, std::initializer_list<std::pair<const char*, lua_CFunction>> list) {
    lua_createtable(L, 0, static_cast<int>(list.size()));
    for (const auto& [name, fn] : list) {
        lua_pushcfunction(L, fn);
        lua_setfield(L, -2, name);
    }
    lua_setglobal(L, table);
}

}  // namespace
}  // namespace orange

// From now on the hook runs with every instruction, so catching the error does not help either.
void scriptBudgetOver(lua_State* L) { lua_sethook(L, orange::budgetHook, LUA_MASKCOUNT, 1); }

namespace orange {

bool ScriptEngine::call(int args, int results, std::string_view file, const char* method) {
    const int base = lua_gettop(lua_) - args;
    lua_pushcfunction(lua_, traceback);
    lua_insert(lua_, base);
    // A script that makes another one run shares its budget with it.
    if (depth_++ == 0) setBudget(lua_, kStepBudget);
    const int status = lua_pcall(lua_, args, results, base);
    if (--depth_ == 0) setBudget(lua_, 0);
    if (status != LUA_OK) {
        ++errors_;
        ORANGE_ERROR("%.*s%s%s: %s", static_cast<int>(file.size()), file.data(), method != nullptr ? ":" : "", method != nullptr ? method : "", flowNames(lua_tostring(lua_, -1)).c_str());
        lua_pop(lua_, 1);
        lua_remove(lua_, base);
        return false;
    }
    lua_remove(lua_, base);
    return true;
}

void ScriptEngine::start(unsigned seed) {
    stop();
    seen_.clear();
    flowTrouble_.clear();
    errors_ = 0;
    memory_ = std::make_shared<ScriptMemory>();
    lua_ = lua_newstate(ScriptMemory::allocate, memory_.get());
    lua_State* L = lua_;
    *static_cast<ScriptEngine**>(lua_getextraspace(L)) = this;
    openSafeLibraries(L);

    if (luaL_dostring(L, kPrelude) != LUA_OK) {
        ORANGE_ERROR("Script prelude: %s", lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    lua_getglobal(L, "_vec3_meta");
    lua_setfield(L, LUA_REGISTRYINDEX, "orange.vec3");
    lua_pushnil(L);
    lua_setglobal(L, "_vec3_meta");

    lua_newtable(L);  // Weak cache of entity handles.
    lua_newtable(L);
    lua_pushstring(L, "v");
    lua_setfield(L, -2, "__mode");
    lua_setmetatable(L, -2);
    lua_setfield(L, LUA_REGISTRYINDEX, "orange.entities");

    luaL_newmetatable(L, kEntityMeta);
    const luaL_Reg entity[] = {{"__index", entityIndex},
                               {"__newindex", entityNewIndex},
                               {"__tostring", entityToString},
                               {"__eq", entityEqual},
                               {"get", entityGet},
                               {"add", entityAdd},
                               {"script", entityScript},
                               {"destroy", entityDestroy},
                               {"children", entityChildren},
                               {"find_child", entityFindChild},
                               {"move", entityMove},
                               {"impulse", entityImpulse},
                               {"spin", entitySpin},
                               {"look_at", entityLookAt},
                               {"restart_particles", entityRestartParticles},
                               {"play", entityPlay},
                               {"animate", entityAnimate},
                               {"go_to", entityGoTo},
                               {"halt", entityHalt},
                               {"walking", entityWalking},
                               {"animation_state", entityAnimationState},
                               {"animation_done", entityAnimationDone},
                               {"bone", entityBone},
                               {nullptr, nullptr}};
    luaL_setfuncs(L, entity, 0);
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);
    luaL_newmetatable(L, kComponentMeta);
    const luaL_Reg component[] = {{"__index", componentIndex}, {"__newindex", componentNewIndex}, {nullptr, nullptr}};
    luaL_setfuncs(L, component, 0);
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);

    setFunctions(L, "Scene", {{"find", sceneFind}, {"camera", sceneCamera}, {"players", scenePlayers}, {"create", sceneCreate}, {"instantiate", sceneInstantiate}, {"decal", sceneDecal}, {"load", sceneLoad}, {"with", sceneWith}});
    setFunctions(L, "Input", {{"key", inputKey}, {"pressed", inputPressed}, {"button", inputButton}, {"button_pressed", inputButtonPressed},
                              {"mouse", inputMouse}, {"wheel", inputWheel}, {"axis", inputAxis}, {"lock_mouse", inputLock}, {"action", inputAction}, {"action_pressed", inputActionPressed}, {"control_pressed", inputControlPressed}, {"_typed", inputTyped},
                              {"bind", inputBind}, {"last_pressed", inputLast}, {"pad_used", inputPadUsed}, {"cursor", inputCursor}, {"player", inputPlayer}});
    setFunctions(L, "Save", {{"get", saveGet}, {"set", saveSet}, {"clear", saveClear}});
    setFunctions(L, "Physics", {{"raycast", physicsRaycast}, {"aim", physicsAim}, {"overlap_sphere", physicsOverlap}});
    setFunctions(L, "Nav", {{"path", navPath}, {"nearest", navNearest}, {"random", navRandom}, {"clear", navClear}, {"rebuild", navRebuild}});
    setFunctions(L, "Terrain", {{"ground", terrainGround}});
    setFunctions(L, "Ragdoll", {{"start", ragdollStart}, {"stop", ragdollStop}, {"active", ragdollActive}, {"part", ragdollPart}, {"owner", ragdollOwner}});
    setFunctions(L, "Limbs", {{"look", limbsLook}, {"reach", limbsReach}});
    setFunctions(L, "Sequence", {{"play", sequencePlay}, {"stop", sequenceStop}, {"skip", sequenceSkip}, {"time", sequenceTime}});
    setFunctions(L, "Path", {{"length", pathLength}, {"at", pathAt}, {"nearest", pathNearest}});
    setFunctions(L, "Water", {{"height", waterHeight}, {"depth", waterDepth}});
    setFunctions(L, "Audio", {{"play", audioPlay}, {"stop", audioStop}, {"change", audioChange}, {"music", audioMusic}, {"volume", audioVolume}});
    setFunctions(L, "UI", {{"text", uiText}, {"rect", uiRect}, {"image", uiImage}, {"size", uiSize}});
    setFunctions(L, "Debug", {{"line", debugLine}});
    setFunctions(L, "Time", {{"scale", timeScale}, {"now", timeNow}});
    setFunctions(L, "Game", {{"quit", gameQuit}, {"pause", gamePause}, {"host", gameHost}, {"join", gameJoin}, {"leave", gameLeave}, {"trouble", gameTrouble}, {"code", gameCode}, {"find", gameFind}});
    lua_pushcfunction(L, luaPrint);
    lua_setglobal(L, "print");
    lua_pushcfunction(L, luaRequire);
    lua_setglobal(L, "require");
    for (const auto& [name, fn] : std::initializer_list<std::pair<const char*, lua_CFunction>>{{"_mark", markStep}, {"_arm", armThread}, {"_report", reportError}, {"_current", currentEntity}, {"_as", runAs}, {"debug_trace", threadTrace}}) {
        lua_pushcfunction(L, fn);
        lua_setglobal(L, name);
    }
    if (luaL_dostring(L, kKit) != LUA_OK) {
        ORANGE_ERROR("Script kit: %s", lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    for (const char* name : {"_tasks", "_gui"}) {
        lua_getglobal(L, name);
        lua_setfield(L, LUA_REGISTRYINDEX, name);
    }
    for (const char* name : {"_tasks", "_gui", "debug_trace"}) {
        lua_pushnil(L);
        lua_setglobal(L, name);
    }

    lua_getglobal(L, "math");
    lua_getfield(L, -1, "randomseed");
    lua_pushinteger(L, static_cast<lua_Integer>(seed));
    lua_pushinteger(L, 0);
    lua_call(L, 2, 0);
    lua_pop(L, 1);
}

bool ScriptEngine::keep(State& out) const {
    if (lua_ == nullptr || depth_ > 0 || !memory_->keep(out.image)) return false;
    out.memory = memory_;
    out.lua = lua_;
    out.classes = classes_;
    out.errors = errors_;
    return true;
}

// Also brings back a Lua state that was closed since then: its memory is still there, and gets its content again.
void ScriptEngine::putBack(const State& state) {
    if (lua_ != nullptr && lua_ != state.lua) lua_close(lua_);
    memory_ = state.memory;
    memory_->putBack(state.image);
    lua_ = state.lua;
    classes_ = state.classes;
    errors_ = state.errors;
    current_ = kNoEntity;
    seen_.clear();
}

void ScriptEngine::stop() {
    if (lua_ == nullptr) return;
    Pool<Script>& pool = world_.scene.pool<Script>();
    for (Script& s : pool.data()) {
        s.instanceRef = LUA_NOREF;
        s.started = s.failed = false;
    }
    current_ = kNoEntity;
    lua_close(lua_);
    lua_ = nullptr;
    memory_.reset();
    classes_.clear();
}

int ScriptEngine::loadClass(const std::string& file) {
    if (const auto it = classes_.find(file); it != classes_.end()) return it->second.ref;
    Class& c = classes_[file];
    c.ref = LUA_NOREF;
    const fs::path path = world_.assets.resolve(file);
    std::error_code ec;
    c.modified = fs::last_write_time(path, ec);
    FlowCode code;
    c.marked = file == watched_;
    if (!readScript(path, code, c.marked)) {
        ++errors_;
        ORANGE_ERROR("Cannot open script %s", file.c_str());
        return c.ref;
    }
    if (!code.trouble.empty()) {
        ++errors_;
        ORANGE_ERROR("%s: %s", file.c_str(), code.trouble.c_str());
        flowTrouble_[file] = {code.troubleNode, code.trouble};
        return c.ref;
    }
    flowTrouble_.erase(file);
    c.nodes = std::move(code.nodes);
    const std::string& text = code.lua;
    if (text.find("Physics.aim") != std::string::npos) world_.aims = true;  // Before the first shot.
    if (luaL_loadbufferx(lua_, text.data(), text.size(), ("@" + file).c_str(), "t") != LUA_OK) {
        ++errors_;
        ORANGE_ERROR("%s", flowNames(lua_tostring(lua_, -1)).c_str());
        lua_pop(lua_, 1);
        return c.ref;
    }
    if (!call(0, 1, file)) return c.ref;
    if (!lua_istable(lua_, -1)) {
        ++errors_;
        ORANGE_ERROR("%s must return a table", file.c_str());
        lua_pop(lua_, 1);
        return c.ref;
    }
    c.ref = luaL_ref(lua_, LUA_REGISTRYINDEX);
    return c.ref;
}

bool ScriptEngine::ensureInstance(Entity e) {
    Script* s = world_.scene.get<Script>(e);
    if (s == nullptr || s->failed || s->file.empty()) return false;
    if (s->instanceRef >= 0) return true;
    const Json properties = s->properties;
    const int cls = loadClass(s->file);
    if (cls < 0) {
        s->failed = true;
        return false;
    }
    lua_State* L = lua_;
    lua_newtable(L);
    pushEntity(L, e);
    lua_setfield(L, -2, "entity");
    // Defaults first, then the values saved in the scene.
    lua_rawgeti(L, LUA_REGISTRYINDEX, cls);
    lua_getfield(L, -1, "properties");
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        while (lua_next(L, -2) != 0) {
            lua_pushvalue(L, -2);
            lua_insert(L, -2);
            lua_settable(L, -6);
        }
    }
    lua_pop(L, 1);
    for (const auto& [key, value] : properties.items()) {
        pushJson(L, value);
        lua_setfield(L, -3, key.c_str());
    }
    lua_newtable(L);
    lua_insert(L, -2);
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
    s->instanceRef = luaL_ref(L, LUA_REGISTRYINDEX);
    return true;
}

// Expects extraArgs values on the stack; always consumes them.
void ScriptEngine::callMethod(Entity e, const char* method, int extraArgs) {
    Script* s = world_.scene.get<Script>(e);
    if (s == nullptr || s->instanceRef < 0 || s->failed) {
        lua_pop(lua_, extraArgs);
        return;
    }
    lua_rawgeti(lua_, LUA_REGISTRYINDEX, s->instanceRef);
    lua_getfield(lua_, -1, method);
    if (!lua_isfunction(lua_, -1)) {
        lua_pop(lua_, 2 + extraArgs);
        return;
    }
    lua_insert(lua_, -2 - extraArgs);
    lua_insert(lua_, -1 - extraArgs);
    // A copy, as the script may remove itself. Without memory from the heap, as this happens very often.
    std::array<char, 200> file;
    const std::size_t length = std::min(s->file.size(), file.size());
    std::memcpy(file.data(), s->file.data(), length);
    const Entity outer = std::exchange(current_, e);
    const bool fine = call(1 + extraArgs, 0, std::string_view(file.data(), length), method);
    current_ = outer;
    if (!fine) {
        // Stop calling a broken script instead of repeating the error every tick.
        if (Script* again = world_.scene.get<Script>(e)) again->failed = true;
    }
}

void ScriptEngine::report(const std::string& message) {
    ++errors_;
    ORANGE_ERROR("%s", flowNames(message).c_str());
}

// In messages about scripts that are made of nodes, lines become the nodes that they came from.
std::string ScriptEngine::flowNames(std::string text) {
    bool first = true;
    for (std::size_t at = text.find(".flow:"); at != std::string::npos; at = text.find(".flow:", at + 6)) {
        std::size_t begin = text.find_last_of("\n\t", at);
        begin = begin == std::string::npos ? 0 : begin + 1;
        const std::string file = text.substr(begin, at + 5 - begin);
        std::size_t end = at + 6;
        int line = 0;
        while (end < text.size() && text[end] >= '0' && text[end] <= '9' && line < 1000000) line = line * 10 + (text[end++] - '0');
        const auto c = classes_.find(file);
        if (c == classes_.end() || line < 1 || static_cast<std::size_t>(line) > c->second.nodes.size()) continue;
        const int node = c->second.nodes[static_cast<std::size_t>(line - 1)];
        if (node == 0) continue;
        if (std::exchange(first, false)) {
            const std::size_t stop = text.find('\n', end);
            const std::size_t from = std::min(end + 2, text.size());
            flowTrouble_[file] = {node, text.substr(from, stop == std::string::npos ? stop : stop - from)};
        }
        text.replace(at + 6, end - at - 6, "node " + std::to_string(node));
    }
    return text;
}

void ScriptEngine::watch(const std::string& file, Entity only) {
    watchedEntity_ = only;
    if (file == watched_) return;
    watched_ = file;
    seen_.clear();
}

void ScriptEngine::seen(Entity e, int node, std::vector<std::string> values) {
    if (watchedEntity_ != kNoEntity && e != watchedEntity_) return;
    if (seen_.size() > ScriptGraph::kMaxNodes) seen_.clear();
    Seen& s = seen_[node];
    s.tick = world_.ticks;
    ++s.times;
    if (!values.empty()) s.values = std::move(values);
}

// Runs in every tick, also while the game is paused.
void ScriptEngine::gui(float dt) {
    if (lua_ == nullptr) return;
    lua_getfield(lua_, LUA_REGISTRYINDEX, "_gui");
    call(0, 0, "gui");
    const std::vector<Entity> list = world_.scene.pool<Script>().entities();
    for (const Entity e : list) {
        const Script* s = world_.scene.get<Script>(e);
        if (s == nullptr || !s->started || !world_.scene.activeInHierarchy(e)) continue;
        lua_pushnumber(lua_, static_cast<double>(dt));
        callMethod(e, "gui", 1);
    }
}

void ScriptEngine::startNow(Entity e) {
    if (!world_.scene.valid(e) || !world_.scene.activeInHierarchy(e)) return;
    const Script* known = world_.scene.get<Script>(e);
    if (known == nullptr || known->started || !ensureInstance(e)) return;
    Script& s = *world_.scene.get<Script>(e);
    s.started = true;
    const Json kept = std::exchange(s.kept, Json());
    if (kept.is_null()) return callMethod(e, "start", 0);
    pushValue(lua_, kept);
    callMethod(e, "start", 1);
}

void ScriptEngine::update(float dt) {
    if (lua_ == nullptr) return;
    lua_getfield(lua_, LUA_REGISTRYINDEX, "_tasks");
    lua_pushnumber(lua_, static_cast<double>(dt));
    call(1, 0, "tasks");
    // Copy: scripts may create or destroy scripted entities while we iterate.
    const std::vector<Entity> list = world_.scene.pool<Script>().entities();
    for (const Entity e : list) {
        startNow(e);
    }
    for (const Entity e : list) {
        const Script* s = world_.scene.get<Script>(e);
        if (s == nullptr || !s->started || !world_.scene.activeInHierarchy(e)) continue;
        lua_pushnumber(lua_, static_cast<double>(dt));
        callMethod(e, "update", 1);
    }
    lua_gc(lua_, LUA_GCSTEP, 0);
}

void ScriptEngine::dispatch(const std::vector<CollisionEvent>& events) {
    if (lua_ == nullptr) return;
    for (const CollisionEvent& ev : events) {
        const char* method = !ev.trigger ? "on_collision" : (ev.begin ? "on_trigger_enter" : "on_trigger_exit");
        for (const auto& [self, other] : {std::pair{ev.a, ev.b}, std::pair{ev.b, ev.a}}) {
            if (!world_.scene.valid(self) || !world_.scene.valid(other)) continue;
            pushEntity(lua_, other);
            if (ev.trigger) {
                callMethod(self, method, 1);
            } else {
                pushVec3(lua_, ev.point);
                lua_pushnumber(lua_, static_cast<double>(ev.impulse));
                callMethod(self, method, 3);
            }
        }
    }
}

void ScriptEngine::arrived(const std::vector<Entity>& agents) {
    if (lua_ == nullptr) return;
    for (const Entity e : agents) {
        const NavAgent* a = world_.scene.valid(e) ? world_.scene.get<NavAgent>(e) : nullptr;
        const Script* s = a != nullptr ? world_.scene.get<Script>(e) : nullptr;
        if (s == nullptr || !s->started) continue;
        lua_pushboolean(lua_, a->complete);
        callMethod(e, "on_arrive", 1);
    }
}

void ScriptEngine::sequenceEvents(const std::vector<std::pair<Entity, std::string>>& events, const std::vector<Entity>& ended) {
    if (lua_ == nullptr) return;
    const auto listens = [&](Entity e) {
        const Script* s = world_.scene.valid(e) ? world_.scene.get<Script>(e) : nullptr;
        return s != nullptr && s->started;
    };
    for (const auto& [e, name] : events) {
        if (!listens(e)) continue;
        lua_pushstring(lua_, name.c_str());
        callMethod(e, "on_sequence", 1);
    }
    for (const Entity e : ended) {
        if (listens(e)) callMethod(e, "on_sequence_end", 0);
    }
}

// The script is often on a parent of the model.
void ScriptEngine::dispatch(const std::vector<std::pair<Entity, std::string>>& animationEvents) {
    if (lua_ == nullptr) return;
    for (const auto& [source, name] : animationEvents) {
        for (Entity e = source; world_.scene.valid(e); e = world_.scene.transform(e).parent) {
            const Script* s = world_.scene.get<Script>(e);
            if (s == nullptr) continue;
            if (!s->started) break;
            lua_pushstring(lua_, name.c_str());
            callMethod(e, "on_animation", 1);
            break;
        }
    }
}

Json ScriptEngine::pack(Entity e) {
    Json out;
    const Script* s = world_.scene.get<Script>(e);
    if (lua_ == nullptr || s == nullptr) return out;
    if (!s->started) return s->kept;  // Packed again before it ever ran.
    if (s->instanceRef < 0 || s->failed) return out;
    const std::string file = s->file;
    lua_rawgeti(lua_, LUA_REGISTRYINDEX, s->instanceRef);
    lua_getfield(lua_, -1, "pack");
    if (!lua_isfunction(lua_, -1)) {
        lua_pop(lua_, 2);
        return out;
    }
    lua_insert(lua_, -2);
    const Entity outer = std::exchange(current_, e);
    if (call(1, 1, file, "pack")) {
        if (const char* problem = readValue(lua_, lua_gettop(lua_), 0, out)) report(file + ":pack: " + problem);
        lua_pop(lua_, 1);
    }
    current_ = outer;
    return out;
}

void ScriptEngine::entityDestroyed(Script& s) {
    if (lua_ != nullptr && s.instanceRef >= 0) {
        luaL_unref(lua_, LUA_REGISTRYINDEX, s.instanceRef);
        s.instanceRef = LUA_NOREF;
        s.failed = true;
    }
}

std::string ScriptEngine::evaluate(const std::string& code) {
    if (lua_ == nullptr) return "Press Play first: the console runs inside the game.";
    // Try as an expression so "1 + 1" prints a value.
    const std::string expression = "return " + code;
    if (luaL_loadbufferx(lua_, expression.data(), expression.size(), "=console", "t") != LUA_OK) {
        lua_pop(lua_, 1);
        if (luaL_loadbufferx(lua_, code.data(), code.size(), "=console", "t") != LUA_OK) {
            const std::string error = lua_tostring(lua_, -1);
            lua_pop(lua_, 1);
            return error;
        }
    }
    if (!call(0, 1, "console")) return {};
    std::string text = lua_isnil(lua_, -1) ? "ok" : luaL_tolstring(lua_, -1, nullptr);
    lua_settop(lua_, 0);
    return text;
}

int ScriptEngine::reloadChanged() {
    if (lua_ == nullptr) return 0;
    int count = 0;
    std::vector<std::string> changed;
    for (auto& [file, c] : classes_) {
        std::error_code ec;
        const auto now = fs::last_write_time(world_.assets.resolve(file), ec);
        if ((!ec && now != c.modified) || c.marked != (file == watched_)) changed.push_back(file);
    }
    for (const std::string& file : changed) {
        const Class old = classes_[file];
        classes_.erase(file);
        const int fresh = loadClass(file);
        if (fresh < 0) {
            // Keep running the previous version until the file is fixed.
            classes_[file].ref = old.ref;
            classes_[file].nodes = old.nodes;
            continue;
        }
        Pool<Script>& pool = world_.scene.pool<Script>();
        for (Script& s : pool.data()) {
            if (s.file != file) continue;
            s.failed = false;
            if (s.instanceRef < 0) continue;
            lua_rawgeti(lua_, LUA_REGISTRYINDEX, s.instanceRef);
            lua_getmetatable(lua_, -1);
            lua_rawgeti(lua_, LUA_REGISTRYINDEX, fresh);
            lua_setfield(lua_, -2, "__index");
            lua_pop(lua_, 2);
        }
        if (old.ref >= 0) luaL_unref(lua_, LUA_REGISTRYINDEX, old.ref);
        if (classes_[file].modified == old.modified) continue;  // Only watched, or not any more.
        ORANGE_INFO("Reloaded %s", file.c_str());
        ++count;
    }
    return count;
}

Json ScriptEngine::readProperties(const fs::path& file) {
    Json out = Json::object();
    FlowCode code;
    if (!readScript(file, code) || !code.trouble.empty()) return out;
    const std::string& text = code.lua;
    lua_State* L = luaL_newstate();
    openSafeLibraries(L);
    if (luaL_dostring(L, kPrelude) != LUA_OK) lua_pop(L, 1);
    lua_getglobal(L, "_vec3_meta");
    lua_setfield(L, LUA_REGISTRYINDEX, "orange.vec3");
    lua_newtable(L);  // require() is a stub here: only the properties table matters.
    lua_newtable(L);
    lua_pushcfunction(L, [](lua_State* S) -> int {
        lua_newtable(S);
        return 1;
    });
    lua_setfield(L, -2, "__call");
    lua_setmetatable(L, -2);
    lua_setglobal(L, "require");
    setBudget(L, 250000);
    if (luaL_loadbufferx(L, text.data(), text.size(), "=script", "t") == LUA_OK && lua_pcall(L, 0, 1, 0) == LUA_OK && lua_istable(L, -1)) {
        lua_getfield(L, -1, "properties");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            while (lua_next(L, -2) != 0) {
                if (lua_type(L, -2) == LUA_TSTRING) {
                    const char* key = lua_tostring(L, -2);
                    switch (lua_type(L, -1)) {
                        case LUA_TBOOLEAN: out[key] = lua_toboolean(L, -1) != 0; break;
                        case LUA_TNUMBER: out[key] = lua_tonumber(L, -1); break;
                        case LUA_TSTRING: out[key] = lua_tostring(L, -1); break;
                        case LUA_TTABLE: {
                            lua_getfield(L, -1, "x");
                            lua_getfield(L, -2, "y");
                            lua_getfield(L, -3, "z");
                            if (lua_isnumber(L, -1)) out[key] = {lua_tonumber(L, -3), lua_tonumber(L, -2), lua_tonumber(L, -1)};
                            lua_pop(L, 3);
                            break;
                        }
                        default: break;
                    }
                }
                lua_pop(L, 1);
            }
        }
    }
    lua_close(L);
    return out;
}

}  // namespace orange
