#include "engine/scene/Scene.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>

#include "engine/core/Jobs.h"
#include "engine/core/Log.h"
#include "engine/core/Files.h"

namespace orange {
namespace {

// Scene files come from disk, downloads and merges: a field of the wrong type falls back to its default.
std::string textOr(const Json& json, const char* key, const char* fallback) {
    const auto it = json.find(key);
    return it != json.end() && it->is_string() ? it->get<std::string>() : fallback;
}

bool activeOr(const Json& json) {
    const auto it = json.find("active");
    return it == json.end() || !it->is_boolean() || it->get<bool>();
}

}  // namespace


std::string uuidToString(std::uint64_t uuid) {
    char text[20];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(uuid));
    return text;
}

std::uint64_t uuidFromString(const std::string& text) {
    return std::strtoull(text.c_str(), nullptr, 16);
}

std::uint64_t Scene::newUuid() {
    if (uuidState_ == 0) {
        std::random_device device;
        uuidState_ = (static_cast<std::uint64_t>(device()) << 32) ^ device();
    }
    for (;;) {
        uuidState_ += 0x9E3779B97F4A7C15ull;
        std::uint64_t z = uuidState_;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        z ^= z >> 31;
        if (z != 0 && byUuid_.count(z) == 0) {
            return z;
        }
    }
}

void Scene::copyFrom(const Scene& o) {
    environment = o.environment;
    structureVersion = o.structureVersion;
    hierarchy = o.hierarchy;
    pools_ = o.pools_;
    generations_ = o.generations_;
    alive_ = o.alive_;
    free_ = o.free_;
    roots_ = o.roots_;
    dirty_ = o.dirty_;
    moved_ = o.moved_;
    byUuid_ = o.byUuid_;
    uuidState_ = o.uuidState_;
    transformEpoch_ = o.transformEpoch_;
    ++epoch;
}

Entity Scene::create(std::string name, Entity parent, std::uint64_t uuid) {
    std::uint32_t index;
    if (!free_.empty()) {
        index = free_.back();
        free_.pop_back();
    } else {
        index = static_cast<std::uint32_t>(generations_.size());
        generations_.push_back(0);
        alive_.push_back(false);
    }
    alive_[index] = true;
    const Entity e = index | (static_cast<Entity>(generations_[index]) << 24);

    Info& i = add<Info>(e);
    i.name = std::move(name);
    i.uuid = uuid != 0 && byUuid_.count(uuid) == 0 ? uuid : newUuid();
    byUuid_[i.uuid] = e;

    add<Transform>(e).parent = valid(parent) ? parent : kNoEntity;
    if (valid(parent)) {
        transform(parent).children.push_back(e);
    } else {
        roots_.push_back(e);
    }
    markDirty(e);
    ++structureVersion;
    return e;
}

void Scene::unlink(Entity e) {
    const Entity parent = transform(e).parent;
    std::vector<Entity>& list = valid(parent) ? transform(parent).children : roots_;
    list.erase(std::remove(list.begin(), list.end(), e), list.end());
}

void Scene::collectSubtree(Entity e, std::vector<Entity>& out) {
    const std::size_t first = out.size();
    out.push_back(e);
    for (std::size_t i = first; i < out.size(); ++i) {
        for (const Entity c : transform(out[i]).children) {
            out.push_back(c);
        }
    }
}

void Scene::destroy(Entity entity) {
    if (!valid(entity)) {
        return;
    }
    unlink(entity);
    std::vector<Entity> all;
    collectSubtree(entity, all);
    for (const Entity e : all) {
        const std::uint32_t index = e & 0xFFFFFFu;
        byUuid_.erase(info(e).uuid);
        std::apply([index](auto&... pools) { (pools.remove(index), ...); }, pools_);
        alive_[index] = false;
        generations_[index] = static_cast<std::uint8_t>((generations_[index] + 1) & 0x7F);
        free_.push_back(index);
    }
    ++structureVersion;
}

void Scene::clear() {
    std::apply([](auto&... pools) { (pools.clear(), ...); }, pools_);
    generations_.clear();
    alive_.clear();
    free_.clear();
    roots_.clear();
    dirty_.clear();
    moved_.clear();
    byUuid_.clear();
    ++structureVersion;
    hierarchy.all();
}

void Scene::markDirty(Entity e) {
    Transform* t = get<Transform>(e);
    if (t != nullptr && !t->queued) {
        t->queued = true;
        dirty_.push_back(e);
    }
}

void Scene::updateTransforms() {
    if (dirty_.empty()) {
        return;
    }
    ++transformEpoch_;
    std::vector<Entity> stack;
    for (const Entity e : dirty_) {
        Transform* t = get<Transform>(e);
        if (t == nullptr || !t->queued) {
            continue;
        }
        // Start from the topmost dirty ancestor so each subtree is walked once.
        Entity top = e;
        for (Entity p = t->parent; valid(p); p = transform(p).parent) {
            if (transform(p).queued) {
                top = p;
            }
        }
        stack.push_back(top);
        while (!stack.empty()) {
            const Entity current = stack.back();
            stack.pop_back();
            Transform& c = transform(current);
            c.queued = false;
            const Mat4 local = composeTransform(c.position, c.rotation, c.scale);
            c.world = valid(c.parent) ? transform(c.parent).world * local : local;
            c.display = c.world;
            if (c.fresh) {
                c.previous = c.world;
                c.fresh = false;
            }
            moved_.push_back(current);
            stack.insert(stack.end(), c.children.begin(), c.children.end());
        }
    }
    dirty_.clear();
}

bool Scene::isAncestor(Entity ancestor, Entity e) {
    for (Entity p = e; valid(p); p = transform(p).parent) {
        if (p == ancestor) {
            return true;
        }
    }
    return false;
}

void Scene::setParent(Entity child, Entity parent, bool keepWorld, int position) {
    if (!valid(child) || isAncestor(child, parent)) {
        return;
    }
    updateTransforms();
    const Mat4 world = transform(child).world;
    unlink(child);
    Transform& t = transform(child);
    t.parent = valid(parent) ? parent : kNoEntity;
    std::vector<Entity>& list = valid(parent) ? transform(parent).children : roots_;
    if (position >= 0 && position < static_cast<int>(list.size())) {
        list.insert(list.begin() + position, child);
    } else {
        list.push_back(child);
    }
    if (keepWorld) {
        const Mat4 local = valid(parent) ? inverse(transform(parent).world) * world : world;
        decomposeTransform(local, t.position, t.rotation, t.scale);
    }
    markDirty(child);
    ++structureVersion;
    hierarchy.add(child);
}

void Scene::setWorldTransform(Entity e, const Vec3& position, const Quat& rotation) {
    Transform& t = transform(e);
    if (valid(t.parent)) {
        updateTransforms();
        Vec3 pp;
        Quat pq;
        Vec3 ps;
        decomposeTransform(transform(t.parent).world, pp, pq, ps);
        t.position = transformPoint(inverse(transform(t.parent).world), position);
        t.rotation = normalized(conjugate(pq) * rotation);
    } else {
        t.position = position;
        t.rotation = rotation;
    }
    markDirty(e);
}

bool Scene::activeInHierarchy(Entity e) {
    for (Entity p = e; valid(p); p = transform(p).parent) {
        if (!info(p).active) {
            return false;
        }
    }
    return true;
}

void Scene::setActive(Entity e, bool active) {
    if (valid(e) && info(e).active != active) {
        info(e).active = active;
        ++structureVersion;
        hierarchy.add(e);
    }
}

Entity Scene::find(std::string_view name) {
    Pool<Info>& infos = pool<Info>();
    for (std::size_t i = 0; i < infos.size(); ++i) {
        if (infos.data()[i].name == name) {
            return infos.entities()[i];
        }
    }
    return kNoEntity;
}

Entity Scene::findUuid(std::uint64_t uuid) const {
    const auto it = byUuid_.find(uuid);
    return it != byUuid_.end() ? it->second : kNoEntity;
}

Json Scene::saveEntity(Entity e) {
    Json json;
    const Info& i = info(e);
    json["id"] = uuidToString(i.uuid);
    json["name"] = i.name;
    if (!i.active) {
        json["active"] = false;
    }
    if (!i.prefab.empty()) json["prefab"] = i.prefab;
    if (i.source != 0) json["source"] = uuidToString(i.source);
    if (i.packed) json["packed"] = *i.packed;
    Transform& t = transform(e);
    if (valid(t.parent)) {
        json["parent"] = uuidToString(info(t.parent).uuid);
    }
    Json& components = json["components"];
    JsonWriter tw{components["Transform"]};
    t.reflect(tw);
    forEachType(OptionalComponents{}, [&]<class T>() {
        if (T* c = get<T>(e)) {
            Json& out = components[T::kName];
            out = Json::object();
            JsonWriter w{out};
            c->reflect(w);
            if constexpr (std::is_same_v<T, Script>) {
                out["properties"] = c->properties;
            }
            if constexpr (std::is_same_v<T, Sequence>) out["tracks"] = c->tracks;
        }
    });
    return json;
}

void Scene::applyEntity(Entity e, const Json& json) {
    Info& i = info(e);
    i.name = textOr(json, "name", "Entity");
    i.active = activeOr(json);
    i.prefab = textOr(json, "prefab", "");
    i.source = uuidFromString(textOr(json, "source", ""));
    const auto packed = json.find("packed");
    i.packed = packed != json.end() ? std::make_shared<const Json>(*packed) : nullptr;
    const auto it = json.find("components");
    if (it == json.end() || !it->is_object()) {
        return;
    }
    const Json& components = *it;
    if (const auto t = components.find("Transform"); t != components.end()) {
        JsonReader r{*t};
        transform(e).reflect(r);
    }
    forEachType(OptionalComponents{}, [&]<class T>() {
        const auto c = components.find(T::kName);
        if (c == components.end() || !c->is_object()) {
            remove<T>(e);
            return;
        }
        T fresh{};
        JsonReader r{*c};
        if constexpr (std::is_same_v<T, ShapeKeys>) {
            for (const auto& [name, value] : c->items()) {
                if (value.is_number()) fresh.values.emplace_back(name, 0.0f);
            }
        }
        fresh.reflect(r);
        if constexpr (std::is_same_v<T, Script>) {
            const auto p = c->find("properties");
            if (p != c->end() && p->is_object()) {
                fresh.properties = *p;
            }
        }
        if constexpr (std::is_same_v<T, Sequence>) {
            const auto p = c->find("tracks");
            if (p != c->end() && p->is_array()) fresh.tracks = *p;
        }
        add<T>(e) = std::move(fresh);
        pool<T>().touch(e);
    });
    markDirty(e);
    ++structureVersion;
    hierarchy.add(e);
}

Entity Scene::loadEntity(const Json& json, bool keepUuid, std::uint64_t otherwise) {
    std::uint64_t uuid = keepUuid ? uuidFromString(textOr(json, "id", "")) : 0;
    if (uuid == 0) uuid = otherwise;
    const Entity e = create("Entity", kNoEntity, uuid);
    applyEntity(e, json);
    return e;
}

Json Scene::saveSubtree(Entity e) {
    std::vector<Entity> all;
    collectSubtree(e, all);
    Json list = Json::array();
    for (const Entity c : all) {
        if (info(c).transient) continue;
        list.push_back(saveEntity(c));
    }
    list[0].erase("parent");
    return Json{{"version", 1}, {"entities", std::move(list)}};
}

Entity Scene::loadSubtree(const Json& json, Entity parent, bool sameIds) {
    const auto list = json.find("entities");
    if (list == json.end() || !list->is_array() || list->empty()) {
        return kNoEntity;
    }
    std::unordered_map<std::string, Entity> remap;
    Entity root = kNoEntity;
    for (const Json& item : *list) {
        const auto p = remap.find(item.value("parent", std::string("-")));
        // Copies of an instance stay linked. A part copied on its own does not.
        const std::uint64_t source = uuidFromString(textOr(item, "source", ""));
        const Entity top = source != 0 && p != remap.end() ? instanceOf(p->second) : kNoEntity;
        const std::uint64_t id = sameIds ? uuidFromString(textOr(item, "id", "")) : (top != kNoEntity ? prefabId(info(top).uuid, source) : 0);
        const Entity e = create("Entity", kNoEntity, id);
        applyEntity(e, item);
        if (top == kNoEntity && !sameIds) info(e).source = 0;
        remap[textOr(item, "id", "")] = e;
        if (root == kNoEntity) {
            root = e;
            if (valid(parent)) {
                setParent(e, parent, false);
            }
        } else {
            setParent(e, p != remap.end() ? p->second : root, false);
        }
    }
    return root;
}

Entity Scene::instanceOf(Entity e) {
    for (; valid(e); e = transform(e).parent) {
        if (!info(e).prefab.empty() && info(e).source == 0) return e;
    }
    return kNoEntity;
}

Entity Scene::duplicate(Entity e) {
    const Entity copy = loadSubtree(saveSubtree(e), transform(e).parent);
    return copy;
}

Json Scene::save() {
    Json json;
    json["version"] = 1;
    JsonWriter w{json["environment"]};
    environment.reflect(w);
    Json& list = json["entities"];
    list = Json::array();
    std::vector<Entity> all;
    for (const Entity r : roots_) {
        collectSubtree(r, all);
    }
    for (const Entity e : all) {
        if (info(e).transient) continue;
        list.push_back(saveEntity(e));
    }
    return json;
}

bool Scene::load(const Json& json, std::string* error) {
    const auto list = json.find("entities");
    if (!json.is_object() || list == json.end() || !list->is_array()) {
        if (error != nullptr) {
            *error = "not a scene file (no entity list)";
        }
        return false;
    }
    clear();
    environment = Environment{};
    if (const auto env = json.find("environment"); env != json.end()) {
        JsonReader r{*env};
        environment.reflect(r);
    }
    // Two passes, so a parent may appear after its children in the file.
    std::vector<std::pair<Entity, std::uint64_t>> links;
    std::uint64_t place = 0;
    for (const Json& item : *list) {
        ++place;
        // Files made by hand or by a script may have no ids. Then the place in the file counts, so that it is the same each time.
        const Entity e = loadEntity(item, true, place * 0x9E3779B97F4A7C15ull);
        const std::string parent = textOr(item, "parent", "");
        links.emplace_back(e, parent.empty() ? 0 : uuidFromString(parent));
    }
    roots_.clear();
    for (const auto& [e, parentId] : links) {
        const Entity parent = parentId != 0 ? findUuid(parentId) : kNoEntity;
        if (valid(parent) && !isAncestor(e, parent)) {
            transform(e).parent = parent;
            transform(parent).children.push_back(e);
        } else {
            roots_.push_back(e);
        }
    }
    updateTransforms();
    return true;
}

bool Scene::saveFile(const std::string& path) {
    // Write next to the target and rename, so a crash cannot leave half a scene behind.
    const std::string temp = path + ".tmp";
    {
        std::ofstream out(temp);
        if (!out) {
            ORANGE_ERROR("Cannot write %s", path.c_str());
            return false;
        }
        Json json = save();
        if (std::filesystem::path(path).extension() == ".prefab" && !json["entities"].empty()) {
            // A prefab has one top entity and no environment.
            json.erase("environment");
            const Json top = json["entities"][0]["id"];
            for (std::size_t i = 1; i < json["entities"].size(); ++i) {
                if (!json["entities"][i].contains("parent")) json["entities"][i]["parent"] = top;
            }
        }
        out << packPrefabs(json, prefabs).dump(1) << '\n';
        if (!out.flush()) {
            ORANGE_ERROR("Cannot write %s", path.c_str());
            return false;
        }
    }
    std::error_code ec;
    replaceFile(temp, path, ec);
    if (ec) {
        ORANGE_ERROR("Cannot write %s: %s", path.c_str(), ec.message().c_str());
        return false;
    }
    return true;
}

namespace {

// Cuts the text of a scene file into that of its entities, without understanding more of it than it has to.
class SceneCutter {
public:
    std::vector<std::string> entities;  // Complete ones, to be taken by whoever reads them.
    std::string rest;                   // The file without them.
    bool good = true;

    void add(const char* p, const char* end) {
        const char* from = p;  // What is not kept anywhere yet.
        const auto keep = [&](const char* to) {
            if (depth_ >= 2 && inList_) entity_.append(from, to);
            else if (!inList_) rest.append(from, to);
            from = to;
        };
        for (; p < end; ++p) {
            const char c = *p;
            if (text_) {
                if (escaped_) escaped_ = false;
                else if (c == '\\') escaped_ = true;
                else if (c == '"') {
                    text_ = false;
                    if (depth_ == 1 && !inList_) key_ = word_;
                    continue;
                }
                if (depth_ == 1 && word_.size() < 16) word_ += c;
                continue;
            }
            switch (c) {
                case '"':
                    text_ = true;
                    word_.clear();
                    good = good && !(inList_ && depth_ == 1);
                    break;
                case '[':
                    if (depth_ == 1 && !inList_ && key_ == "entities") {
                        keep(p + 1);
                        inList_ = true;
                    } else {
                        ++depth_;
                    }
                    break;
                case '{':
                    if (inList_ && depth_ == 1) from = p;
                    ++depth_;
                    break;
                case ']':
                    if (inList_ && depth_ == 1) {
                        from = p;
                        inList_ = false;
                        key_.clear();
                    } else {
                        --depth_;
                    }
                    break;
                case '}':
                    if (inList_ && depth_ == 2) {
                        keep(p + 1);
                        entities.push_back(std::move(entity_));
                        entity_.clear();
                    }
                    --depth_;
                    break;
                case ' ': case '\n': case '\t': case '\r': case ',': break;
                default: good = good && !(inList_ && depth_ == 1);
            }
        }
        keep(end);
    }

private:
    int depth_ = 0;
    bool text_ = false;
    bool escaped_ = false;
    bool inList_ = false;
    std::string word_, key_, entity_;
};

// A whole file, on all cores if it is a large one.
Json readScene(std::istream& in) {
    std::string text;
    std::vector<char> block(1 << 20);
    while (in) {
        in.read(block.data(), static_cast<std::streamsize>(block.size()));
        text.append(block.data(), static_cast<std::size_t>(in.gcount()));
    }
    if (text.size() > std::size_t{1} << 20) {
        SceneCutter cutter;
        cutter.add(text.data(), text.data() + text.size());
        Json whole = Json::parse(cutter.rest, nullptr, false);
        if (cutter.good && whole.is_object() && whole.contains("entities")) {
            Json list = Json::array();
            auto& items = list.get_ref<Json::array_t&>();
            items.resize(cutter.entities.size());
            Jobs::inPieces(items.size(), 64, [&](std::size_t i) { items[i] = Json::parse(cutter.entities[i], nullptr, false); });
            if (std::none_of(items.begin(), items.end(), [](const Json& i) { return i.is_discarded(); })) {
                whole["entities"] = std::move(list);
                return whole;
            }
        }
    }
    return Json::parse(text);  // Says what is wrong and where.
}

}  // namespace

bool Scene::loadFile(const std::string& path) {
    std::ifstream in(path);
    if (!in) {
        ORANGE_ERROR("Cannot open scene %s", path.c_str());
        return false;
    }
    std::string error;
    try {
        if (load(unpackPrefabs(readScene(in), prefabs), &error)) {
            return true;
        }
    } catch (const std::exception& e) {
        error = e.what();
    }
    ORANGE_ERROR("Cannot load scene %s: %s", path.c_str(), error.c_str());
    return false;
}

bool Scene::loadPieces(const std::string& path, const std::function<void(const std::vector<Entity>&)>& piece) {
    constexpr std::size_t kPiece = 4096;
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    clear();
    environment = Environment{};
    SceneCutter cutter;
    std::uint64_t place = 0;
    std::vector<Entity> fresh;
    const auto take = [&]() -> bool {
        if (cutter.entities.empty()) return true;
        std::vector<Json> items(cutter.entities.size());
        Jobs::inPieces(items.size(), 64, [&](std::size_t i) { items[i] = Json::parse(cutter.entities[i], nullptr, false); });
        cutter.entities.clear();
        bool packed = false;
        for (const Json& item : items) {
            if (!item.is_object()) return false;
            packed = packed || (item.contains("prefab") && !item.contains("components"));
        }
        if (packed) items = unpackPrefabs(Json{{"entities", std::move(items)}}, prefabs)["entities"].get<std::vector<Json>>();
        fresh.clear();
        for (const Json& item : items) {
            ++place;
            const std::string named = textOr(item, "parent", "");
            const Entity parent = named.empty() ? kNoEntity : findUuid(uuidFromString(named));
            // Parents come first in what the editor writes. The rest is for loadFile.
            if (item.contains("packed") || (!named.empty() && !valid(parent))) return false;
            const Entity e = loadEntity(item, true, place * 0x9E3779B97F4A7C15ull);
            if (valid(parent)) {
                roots_.pop_back();
                transform(e).parent = parent;
                transform(parent).children.push_back(e);
            }
            fresh.push_back(e);
        }
        piece(fresh);
        return true;
    };
    std::vector<char> block(1 << 20);
    while (in && cutter.good) {
        in.read(block.data(), static_cast<std::streamsize>(block.size()));
        cutter.add(block.data(), block.data() + in.gcount());
        if (cutter.entities.size() >= kPiece && !take()) return false;
    }
    const Json rest = Json::parse(cutter.rest, nullptr, false);
    if (!cutter.good || !rest.is_object() || !rest.contains("entities") || !take()) return false;
    if (const auto env = rest.find("environment"); env != rest.end()) {
        JsonReader r{*env};
        environment.reflect(r);
    }
    updateTransforms();
    return true;
}

}  // namespace orange
