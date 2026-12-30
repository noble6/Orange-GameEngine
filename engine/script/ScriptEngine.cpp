#include "engine/script/ScriptEngine.h"

#include <cstring>
#include <fstream>
#include <sstream>

// Lua is compiled as C++, so script errors unwind the stack and run destructors.
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>

#include "engine/core/Log.h"
#include "engine/runtime/World.h"

namespace fs = std::filesystem;

namespace orange {
namespace {

constexpr int kInstructionBudget = 20000000;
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

ScriptEngine& engineOf(lua_State* L) {
    return **static_cast<ScriptEngine**>(lua_getextraspace(L));
}

World& worldOf(lua_State* L) {
    return engineOf(L).world();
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
            scene.pool<T>().touch();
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
    else if (k == "grounded") {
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
        else t.scale = v;
        scene.markDirty(e);
        world.physics.teleport(scene, e);
    } else {
        return luaL_error(L, "entity field '%s' cannot be set", lua_tostring(L, 2));
    }
    return 0;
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
    const Script* s = worldOf(L).scene.get<Script>(toEntity(L, 1));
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
        const float yaw = degrees(std::atan2(-d.x, -d.z));
        const float pitch = degrees(std::atan2(d.y, std::sqrt(d.x * d.x + d.z * d.z)));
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
    lua_pushboolean(L, worldOf(L).input.key(checkKey(L)));
    return 1;
}

int inputPressed(lua_State* L) {
    lua_pushboolean(L, worldOf(L).input.keyPressed(checkKey(L)));
    return 1;
}

int inputButton(lua_State* L) {
    lua_pushboolean(L, worldOf(L).input.button(static_cast<int>(luaL_checkinteger(L, 1))));
    return 1;
}

int inputButtonPressed(lua_State* L) {
    lua_pushboolean(L, worldOf(L).input.buttonPressed(static_cast<int>(luaL_checkinteger(L, 1))));
    return 1;
}

int inputMouse(lua_State* L) {
    const Vec2 d = worldOf(L).input.mouseDelta();
    lua_pushnumber(L, static_cast<double>(d.x));
    lua_pushnumber(L, static_cast<double>(d.y));
    return 2;
}

int inputWheel(lua_State* L) {
    lua_pushnumber(L, static_cast<double>(worldOf(L).input.wheel()));
    return 1;
}

int inputAxis(lua_State* L) {
    lua_pushnumber(L, static_cast<double>(worldOf(L).input.axis(luaL_checkstring(L, 1))));
    return 1;
}

int inputLock(lua_State* L) {
    worldOf(L).input.wantMouseLock = lua_toboolean(L, 1) != 0;
    return 0;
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

int audioPlay(lua_State* L) {
    const char* clip = luaL_checkstring(L, 1);
    float volume = 1;
    float pitch = 1;
    float range = 0;
    Vec3 position;
    if (lua_istable(L, 2)) {
        const auto number = [&](const char* key, float fallback) {
            lua_getfield(L, 2, key);
            const float v = static_cast<float>(luaL_optnumber(L, -1, static_cast<double>(fallback)));
            lua_pop(L, 1);
            return v;
        };
        volume = number("volume", 1);
        pitch = number("pitch", 1);
        lua_getfield(L, 2, "position");
        if (!lua_isnil(L, -1)) {
            position = toVec3(L, -1);
            range = 40;
        }
        lua_pop(L, 1);
        range = number("range", range);
    }
    worldOf(L).audio.play(clip, volume, pitch, false, position, range);
    return 0;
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
    worldOf(L).ui.push_back(std::move(item));
    return 0;
}

int uiRect(lua_State* L) {
    UiItem item;
    item.position = Vec2{static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2))};
    item.size = Vec2{static_cast<float>(luaL_checknumber(L, 3)), static_cast<float>(luaL_checknumber(L, 4))};
    item.color = packColor(toColor(L, 5, Vec4{1, 1, 1, 1}));
    item.rounding = static_cast<float>(luaL_optnumber(L, 6, 0));
    worldOf(L).ui.push_back(std::move(item));
    return 0;
}

int uiSize(lua_State* L) {
    lua_pushnumber(L, 720.0 * static_cast<double>(worldOf(L).aspect));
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

int gameQuit(lua_State* L) {
    worldOf(L).quitRequested = true;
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

int luaRequire(lua_State* L) {
    const std::string name = luaL_checkstring(L, 1);
    luaL_getsubtable(L, LUA_REGISTRYINDEX, "orange.modules");
    lua_getfield(L, -1, name.c_str());
    if (!lua_isnil(L, -1)) return 1;
    lua_pop(L, 1);
    std::string text;
    if (name.find("..") != std::string::npos || !readText(worldOf(L).assets.resolve(name), text)) {
        return luaL_error(L, "cannot open module '%s'", name.c_str());
    }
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

bool ScriptEngine::call(int args, int results, const std::string& what) {
    const int base = lua_gettop(lua_) - args;
    lua_pushcfunction(lua_, traceback);
    lua_insert(lua_, base);
    lua_sethook(lua_, budgetHook, LUA_MASKCOUNT, kInstructionBudget);
    const int status = lua_pcall(lua_, args, results, base);
    lua_sethook(lua_, nullptr, 0, 0);
    if (status != LUA_OK) {
        ++errors_;
        ORANGE_ERROR("%s: %s", what.c_str(), lua_tostring(lua_, -1));
        lua_pop(lua_, 1);
        lua_remove(lua_, base);
        return false;
    }
    lua_remove(lua_, base);
    return true;
}

void ScriptEngine::start(unsigned seed) {
    stop();
    errors_ = 0;
    lua_ = luaL_newstate();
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

    setFunctions(L, "Scene", {{"find", sceneFind}, {"create", sceneCreate}, {"instantiate", sceneInstantiate}, {"load", sceneLoad}, {"with", sceneWith}});
    setFunctions(L, "Input", {{"key", inputKey}, {"pressed", inputPressed}, {"button", inputButton}, {"button_pressed", inputButtonPressed},
                              {"mouse", inputMouse}, {"wheel", inputWheel}, {"axis", inputAxis}, {"lock_mouse", inputLock}});
    setFunctions(L, "Physics", {{"raycast", physicsRaycast}, {"overlap_sphere", physicsOverlap}});
    setFunctions(L, "Nav", {{"path", navPath}, {"nearest", navNearest}, {"random", navRandom}, {"clear", navClear}, {"rebuild", navRebuild}});
    setFunctions(L, "Terrain", {{"ground", terrainGround}});
    setFunctions(L, "Audio", {{"play", audioPlay}});
    setFunctions(L, "UI", {{"text", uiText}, {"rect", uiRect}, {"size", uiSize}});
    setFunctions(L, "Debug", {{"line", debugLine}});
    setFunctions(L, "Time", {{"scale", timeScale}, {"now", timeNow}});
    setFunctions(L, "Game", {{"quit", gameQuit}});
    lua_pushcfunction(L, luaPrint);
    lua_setglobal(L, "print");
    lua_pushcfunction(L, luaRequire);
    lua_setglobal(L, "require");

    lua_getglobal(L, "math");
    lua_getfield(L, -1, "randomseed");
    lua_pushinteger(L, static_cast<lua_Integer>(seed));
    lua_pushinteger(L, 0);
    lua_call(L, 2, 0);
    lua_pop(L, 1);
}

void ScriptEngine::stop() {
    if (lua_ == nullptr) return;
    Pool<Script>& pool = world_.scene.pool<Script>();
    for (Script& s : pool.data()) {
        s.instanceRef = LUA_NOREF;
        s.started = s.failed = false;
    }
    lua_close(lua_);
    lua_ = nullptr;
    classes_.clear();
}

int ScriptEngine::loadClass(const std::string& file) {
    if (const auto it = classes_.find(file); it != classes_.end()) return it->second.ref;
    Class& c = classes_[file];
    c.ref = LUA_NOREF;
    const fs::path path = world_.assets.resolve(file);
    std::error_code ec;
    c.modified = fs::last_write_time(path, ec);
    std::string text;
    if (!readText(path, text)) {
        ++errors_;
        ORANGE_ERROR("Cannot open script %s", file.c_str());
        return c.ref;
    }
    if (luaL_loadbufferx(lua_, text.data(), text.size(), ("@" + file).c_str(), "t") != LUA_OK) {
        ++errors_;
        ORANGE_ERROR("%s", lua_tostring(lua_, -1));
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
    const std::string file = s->file;
    lua_rawgeti(lua_, LUA_REGISTRYINDEX, s->instanceRef);
    lua_getfield(lua_, -1, method);
    if (!lua_isfunction(lua_, -1)) {
        lua_pop(lua_, 2 + extraArgs);
        return;
    }
    lua_insert(lua_, -2 - extraArgs);
    lua_insert(lua_, -1 - extraArgs);
    if (!call(1 + extraArgs, 0, file + ":" + method)) {
        // Stop calling a broken script instead of repeating the error every tick.
        if (Script* again = world_.scene.get<Script>(e)) again->failed = true;
    }
}

void ScriptEngine::update(float dt) {
    if (lua_ == nullptr) return;
    // Copy: scripts may create or destroy scripted entities while we iterate.
    const std::vector<Entity> list = world_.scene.pool<Script>().entities();
    for (const Entity e : list) {
        if (!world_.scene.valid(e) || !world_.scene.activeInHierarchy(e) || !ensureInstance(e)) continue;
        Script* s = world_.scene.get<Script>(e);
        if (!s->started) {
            s->started = true;
            callMethod(e, "start", 0);
        }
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

void ScriptEngine::reloadChanged() {
    if (lua_ == nullptr) return;
    std::vector<std::string> changed;
    for (auto& [file, c] : classes_) {
        std::error_code ec;
        const auto now = fs::last_write_time(world_.assets.resolve(file), ec);
        if (!ec && now != c.modified) changed.push_back(file);
    }
    for (const std::string& file : changed) {
        const Class old = classes_[file];
        classes_.erase(file);
        const int fresh = loadClass(file);
        if (fresh < 0) {
            // Keep running the previous version until the file is fixed.
            classes_[file].ref = old.ref;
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
        ORANGE_INFO("Reloaded %s", file.c_str());
    }
}

Json ScriptEngine::readProperties(const fs::path& file) {
    Json out = Json::object();
    std::string text;
    if (!readText(file, text)) return out;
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
    lua_sethook(L, budgetHook, LUA_MASKCOUNT, 1000000);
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
