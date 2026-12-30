#include "engine/scene/Prefab.h"

#include <cmath>
#include <unordered_map>
#include <unordered_set>

#include "engine/core/Log.h"
#include "engine/scene/Scene.h"

namespace orange {

namespace {

std::string text(const Json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// Loading and saving goes through 32 bit floats, so equal numbers can differ in the last digits.
bool same(const Json& a, const Json& b) {
    if (a.is_number() && b.is_number()) {
        const double x = a.get<double>();
        const double y = b.get<double>();
        return std::fabs(x - y) <= 1e-6 * std::max(1.0, std::fabs(x));
    }
    if (a.is_array() && b.is_array()) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (!same(a[i], b[i])) return false;
        }
        return true;
    }
    return a == b;
}

Json objectChanges(const Json& now, const Json& base) {
    Json out = Json::object();
    for (const auto& [key, value] : now.items()) {
        const auto old = base.find(key);
        if (old == base.end()) {
            out[key] = value;
        } else if (value.is_object() && old->is_object()) {
            Json inner = objectChanges(value, *old);
            if (!inner.empty()) out[key] = std::move(inner);
        } else if (!same(value, *old)) {
            out[key] = value;
        }
    }
    for (const auto& [key, value] : base.items()) {
        if (!now.contains(key)) out[key] = nullptr;
    }
    return out;
}

void change(Json& object, const Json& changes) {
    for (const auto& [key, value] : changes.items()) {
        if (value.is_null()) object.erase(key);
        else if (value.is_object() && object.contains(key) && object[key].is_object()) change(object[key], value);
        else object[key] = value;
    }
}

const Json kNone = Json::object();

const Json& objectAt(const Json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_object() ? *it : kNone;
}

// Ids written by hand can be short.
std::string whole(const std::string& id) { return uuidToString(uuidFromString(id)); }

const Json& listOf(const Json& scene) {
    static const Json none = Json::array();
    const auto it = scene.find("entities");
    return it != scene.end() && it->is_array() ? *it : none;
}

}  // namespace

std::uint64_t prefabId(std::uint64_t top, std::uint64_t source) {
    std::uint64_t x = top + 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return source ^ x ^ (x >> 31);
}

const Json* findEntity(const Json& scene, const std::string& id) {
    for (const Json& e : listOf(scene)) {
        if (text(e, "id") == id) return &e;
    }
    return nullptr;
}

Json entityChanges(const Json& now, const Json& base, bool top) {
    Json out = Json::object();
    if (text(now, "name") != text(base, "name")) out["name"] = text(now, "name");
    if (now.value("active", true) != base.value("active", true)) out["active"] = now.value("active", true);
    Json parts = objectChanges(objectAt(now, "components"), objectAt(base, "components"));
    if (top) {
        // Where an instance stands is its own business.
        const Json& t = objectAt(objectAt(now, "components"), "Transform");
        for (const char* key : {"position", "rotation"}) {
            if (t.contains(key)) parts["Transform"][key] = t[key];
        }
    }
    if (!parts.empty()) out["components"] = std::move(parts);
    return out;
}

void changeEntity(Json& entity, const Json& changes) {
    if (const std::string name = text(changes, "name"); !name.empty()) entity["name"] = name;
    if (const auto active = changes.find("active"); active != changes.end() && active->is_boolean()) {
        if (active->get<bool>()) entity.erase("active");
        else entity["active"] = false;
    }
    if (!entity.contains("components")) entity["components"] = Json::object();
    change(entity["components"], objectAt(changes, "components"));
}

Json packPrefabs(const Json& scene, const PrefabSource& source) {
    const Json& list = listOf(scene);
    std::unordered_map<std::string, std::size_t> byId;
    for (std::size_t i = 0; i < list.size(); ++i) byId[text(list[i], "id")] = i;

    struct Instance {
        const Json* base = nullptr;
        std::unordered_map<std::string, std::size_t> members;  // By source id.
    };
    std::unordered_map<std::size_t, Instance> instances;
    std::unordered_map<std::string, std::unordered_set<std::string>> known;  // Entities of each prefab.
    for (std::size_t i = 0; i < list.size(); ++i) {
        const std::string file = text(list[i], "prefab");
        if (file.empty() || list[i].contains("source") || list[i].contains("packed")) continue;
        const Json* base = source ? source(file) : nullptr;
        if (base == nullptr) continue;
        std::unordered_set<std::string>& ids = known[file];
        if (ids.empty()) {
            for (const Json& e : listOf(*base)) ids.insert(text(e, "id"));
        }
        instances[i].base = base;
    }
    // The nearest linked entity above owns a member, unless it already has one from the same source.
    std::vector<bool> owned(list.size(), false);
    std::vector<bool> loose(list.size(), false);
    for (std::size_t i = 0; i < list.size(); ++i) {
        const std::string from = text(list[i], "source");
        if (from.empty()) continue;
        std::size_t at = i;
        bool found = false;
        for (std::size_t depth = 0; depth < list.size(); ++depth) {
            const auto up = byId.find(text(list[at], "parent"));
            if (up == byId.end()) break;
            at = up->second;
            if (list[at].contains("prefab") && !list[at].contains("source")) {
                found = true;
                break;
            }
        }
        const auto instance = found ? instances.find(at) : instances.end();
        if (found && instance == instances.end()) continue;  // The prefab is missing. Keep everything as it is.
        if (found && known[text(list[at], "prefab")].count(from) != 0 && instance->second.members.emplace(from, i).second) owned[i] = true;
        else loose[i] = true;
    }

    Json out = scene;
    Json& result = out["entities"] = Json::array();
    for (std::size_t i = 0; i < list.size(); ++i) {
        const Json& e = list[i];
        if (owned[i]) continue;
        if (e.contains("packed") && !e["packed"].contains("prefab")) {
            result.push_back(e);
            result.back().erase("packed");
            if (!e.contains("parent")) result.back()["parent"] = e["packed"]["parent"];
            continue;
        }
        if (e.contains("packed")) {
            Json kept = e["packed"];
            kept.erase("parent");
            if (e.contains("parent")) kept["parent"] = e["parent"];
            result.push_back(std::move(kept));
            continue;
        }
        const auto it = instances.find(i);
        if (it == instances.end()) {
            result.push_back(e);
            if (loose[i]) result.back().erase("source");
            continue;
        }
        const Json& base = listOf(*it->second.base);
        const std::uint64_t top = uuidFromString(text(e, "id"));
        const std::string first = text(base[0], "id");
        std::unordered_map<std::string, std::string> idOf{{first, text(e, "id")}};
        for (const auto& [from, index] : it->second.members) idOf[from] = text(list[index], "id");
        Json item{{"id", e["id"]}, {"prefab", e["prefab"]}};
        if (e.contains("parent")) item["parent"] = e["parent"];
        Json changes = Json::object();
        Json removed = Json::array();
        Json ids = Json::object();
        for (std::size_t b = 0; b < base.size(); ++b) {
            const std::string from = text(base[b], "id");
            const auto member = it->second.members.find(from);
            if (b > 0 && member == it->second.members.end()) {
                removed.push_back(from);
                continue;
            }
            const Json& now = b == 0 ? e : list[member->second];
            Json difference = entityChanges(now, base[b], b == 0);
            if (b > 0) {
                const auto expected = idOf.find(text(base[b], "parent"));
                if (expected == idOf.end() || expected->second != text(now, "parent")) difference["parent"] = text(now, "parent");
                if (uuidFromString(text(now, "id")) != prefabId(top, uuidFromString(from))) ids[from] = now["id"];
            }
            if (!difference.empty()) changes[from] = std::move(difference);
        }
        if (!changes.empty()) item["changes"] = std::move(changes);
        if (!removed.empty()) item["removed"] = std::move(removed);
        if (!ids.empty()) item["ids"] = std::move(ids);
        result.push_back(std::move(item));
    }
    return out;
}

Json unpackPrefabs(const Json& scene, const PrefabSource& source) {
    const Json& list = listOf(scene);
    bool any = false;
    for (const Json& e : list) any = any || (e.contains("prefab") && !e.contains("components"));
    if (!any) return scene;
    Json out = scene;
    Json& result = out["entities"] = Json::array();
    bool missing = false;
    for (const Json& item : list) {
        if (!item.contains("prefab") || item.contains("components")) {
            result.push_back(item);
            continue;
        }
        const std::string file = text(item, "prefab");
        const Json* from = source ? source(file) : nullptr;
        Json changes = Json::object();
        for (const auto& [id, c] : objectAt(item, "changes").items()) changes[whole(id)] = c;
        if (from == nullptr || listOf(*from).empty()) {
            // Hold on to what the file said, so nothing is lost when the scene is saved without the prefab.
            missing = true;
            ORANGE_WARN("%s is missing, its instances are empty", file.c_str());
            Json stand{{"id", text(item, "id")}, {"name", "Missing " + file}, {"components", Json::object()}, {"packed", item}};
            if (item.contains("parent")) stand["parent"] = item["parent"];
            for (const auto& [id, c] : changes.items()) {
                const Json& t = objectAt(objectAt(c, "components"), "Transform");
                if (t.contains("position") && t.contains("rotation")) stand["components"]["Transform"] = t;
                break;
            }
            result.push_back(std::move(stand));
            continue;
        }
        const Json& base = listOf(*from);
        const std::uint64_t top = uuidFromString(text(item, "id"));
        const Json& ids = objectAt(item, "ids");
        std::unordered_set<std::string> gone;
        if (const auto r = item.find("removed"); r != item.end() && r->is_array()) {
            for (const Json& id : *r) {
                if (id.is_string()) gone.insert(whole(id.get<std::string>()));
            }
        }
        std::unordered_map<std::string, std::string> idOf;
        for (std::size_t b = 0; b < base.size(); ++b) {
            const std::string id = text(base[b], "id");
            const std::string own = text(ids, id.c_str());
            idOf[id] = b == 0 ? text(item, "id") : (own.empty() ? uuidToString(prefabId(top, uuidFromString(id))) : own);
        }
        for (std::size_t b = 0; b < base.size(); ++b) {
            const std::string id = text(base[b], "id");
            const Json& mine = objectAt(changes, id.c_str());
            const std::string moved = text(mine, "parent");
            if (b > 0 && moved.empty() && gone.count(text(base[b], "parent")) != 0) gone.insert(id);
            if (b > 0 && gone.count(id) != 0) continue;
            Json e = base[b];
            changeEntity(e, mine);
            e["id"] = idOf[id];
            e.erase("parent");
            if (b == 0) {
                e["prefab"] = file;
                if (item.contains("parent")) e["parent"] = item["parent"];
            } else {
                e["source"] = id;
                e["parent"] = moved.empty() ? idOf[text(base[b], "parent")] : moved;
            }
            result.push_back(std::move(e));
        }
    }
    if (missing) {
        // Entities added to a missing instance remember where they belong.
        std::unordered_set<std::string> ids;
        for (const Json& e : result) ids.insert(text(e, "id"));
        for (Json& e : result) {
            const std::string parent = text(e, "parent");
            if (!parent.empty() && ids.count(parent) == 0 && !e.contains("packed")) e["packed"] = Json{{"parent", parent}};
        }
    }
    return out;
}

}  // namespace orange
