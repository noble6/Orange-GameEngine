// Instances that stay linked to their prefab: following edits of the file, writing changes back, and letting go.
#include <fstream>
#include <unordered_set>

#include "editor/Editor.h"
#include "engine/core/Log.h"
#include "engine/core/Files.h"

namespace fs = std::filesystem;

namespace orange {

namespace {

std::string idOf(const Json& e) { return e.value("id", std::string()); }

bool writeJson(const fs::path& path, const Json& json) {
    const fs::path temp = path.string() + ".tmp";
    {
        std::ofstream out(temp);
        out << json.dump(1) << '\n';
        if (!out.flush()) return false;
    }
    std::error_code ec;
    replaceFile(temp, path, ec);
    return !ec;
}

}  // namespace

// Brings every instance up to date after prefab files changed. What an instance changed itself stays.
void Editor::refreshPrefabs() {
    if (playing()) return;
    updateEdit();
    const Unposed plain(*this);
    const std::unordered_map<std::string, Json> old = world_.loadedPrefabs();
    world_.clearPrefabCache();
    std::unordered_set<std::string> affected;
    for (const auto& [file, before] : old) {
        const Json* now = world_.prefabEntities(file);
        if (now != nullptr && *now != before) affected.insert(file);
    }
    if (affected.empty()) return;
    const auto before = [&](const std::string& file) -> const Json* {
        const auto it = old.find(file);
        return affected.count(file) != 0 && it != old.end() && !it->second.is_null() ? &it->second : nullptr;
    };
    std::vector<std::uint64_t> kept;
    for (const Entity e : selection_) {
        if (world_.scene.valid(e)) kept.push_back(world_.scene.info(e).uuid);
    }
    world_.scene.load(unpackPrefabs(packPrefabs(world_.scene.save(), before), world_.scene.prefabs));
    selection_.clear();
    for (const std::uint64_t id : kept) {
        if (const Entity e = world_.scene.findUuid(id); e != kNoEntity) selection_.push_back(e);
    }
    // Undo must not bring back values that came from the old file.
    const auto rebase = [&](Json& e) {
        if (!e.is_object()) return;
        const bool top = e.contains("prefab") && !e.contains("source");
        if (!top && !e.contains("source")) return;
        for (const std::string& file : affected) {
            const Json* base = before(file);
            if (base == nullptr || (top && e["prefab"] != file)) continue;
            const Json* was = top ? &(*base)["entities"][0] : findEntity(*base, e["source"].get<std::string>());
            if (was == nullptr) continue;
            const Json* now = findEntity(*world_.prefabEntities(file), idOf(*was));
            if (now == nullptr) return;
            const Json changes = entityChanges(e, *was, top);
            Json next = *now;
            next.erase("parent");
            changeEntity(next, changes);
            for (const char* key : {"id", "parent", "prefab", "source"}) {
                if (e.contains(key)) next[key] = e[key];
            }
            e = std::move(next);
            return;
        }
    };
    for (std::vector<Change>* history : {&undo_, &redo_}) {
        for (Change& c : *history) {
            for (Change::Item& i : c.items) {
                rebase(i.before);
                rebase(i.after);
            }
        }
    }
    editing_ = false;
    audited_ = false;
    for (const std::string& file : affected) ORANGE_INFO("Updated the instances of %s", file.c_str());
}

// Makes the entities below e members of the prefab in that file, which must have been written from them.
void Editor::linkInstance(Entity e, const std::string& file) {
    Scene& s = world_.scene;
    const Json* base = world_.prefabEntities(file);
    if (base == nullptr) return;
    std::unordered_set<std::uint64_t> known;
    for (const Json& b : (*base)["entities"]) known.insert(uuidFromString(idOf(b)));
    const std::uint64_t top = s.info(e).uuid;
    std::vector<std::pair<Entity, std::uint64_t>> sources;
    std::vector<Entity> stack{e};
    while (!stack.empty()) {
        const Entity c = stack.back();
        stack.pop_back();
        const Info& i = s.info(c);
        std::uint64_t source = prefabId(top, i.uuid);
        if (const Entity inner = i.source != 0 ? s.instanceOf(c) : kNoEntity; inner != kNoEntity) {
            const std::uint64_t nested = prefabId(prefabId(top, s.info(inner).uuid), i.source);
            if (known.count(nested) != 0) source = nested;
        }
        sources.emplace_back(c, source);
        const std::vector<Entity>& children = s.transform(c).children;
        stack.insert(stack.end(), children.begin(), children.end());
    }
    for (const auto& [c, source] : sources) {
        s.info(c).prefab.clear();
        s.info(c).source = c == e ? 0 : source;
    }
    s.info(e).prefab = file;
}

void Editor::savePrefab(Entity e) {
    const Unposed plain(*this);
    Scene& s = world_.scene;
    if (!s.valid(e) || playing()) return;
    std::string stem = s.info(e).name;
    for (char& c : stem) c = std::isalnum(static_cast<unsigned char>(c)) != 0 ? static_cast<char>(std::tolower(c)) : '_';
    std::error_code ec;
    fs::create_directories(project_.root / "prefabs", ec);
    const std::string file = "prefabs/" + uniqueName(project_.root / "prefabs", stem, ".prefab");
    // The ids in the file are chosen so that this instance keeps its own.
    const std::uint64_t top = s.info(e).uuid;
    const auto inFile = [&](const Json& id) { return Json(uuidToString(prefabId(top, uuidFromString(id.get<std::string>())))); };
    Json packed = packPrefabs(s.saveSubtree(e), s.prefabs);
    for (Json& item : packed["entities"]) {
        item["id"] = inFile(item["id"]);
        if (item.contains("parent")) item["parent"] = inFile(item["parent"]);
        if (item.contains("ids")) {
            for (Json& id : item["ids"]) id = inFile(id);
        }
        if (item.contains("changes")) {
            for (Json& c : item["changes"]) {
                if (c.contains("parent")) c["parent"] = inFile(c["parent"]);
            }
        }
    }
    if (!writeJson(project_.root / file, packed)) {
        ORANGE_ERROR("Cannot write %s", file.c_str());
        return;
    }
    const Snapshot before = capture({e});
    linkInstance(e, file);
    record("Save as prefab", before, {});
    ORANGE_INFO("Saved %s", file.c_str());
}

// Writes what this instance changed into the prefab. Every other instance follows.
bool Editor::applyInstance(Entity e) {
    const Unposed plain(*this);
    Scene& s = world_.scene;
    e = s.instanceOf(e);
    if (e == kNoEntity || playing() || AssetLibrary::isModel(s.info(e).prefab)) return false;
    updateEdit();
    const std::string file = s.info(e).prefab;
    const Json* base = world_.prefabEntities(file);
    Json target = world_.readPrefab(file);
    if (base == nullptr || !target.is_object()) return false;
    const std::string first = idOf((*base)["entities"][0]);
    const std::uint64_t top = s.info(e).uuid;

    std::vector<Entity> added;
    std::unordered_map<std::string, std::string> inFile;  // Ids of the scene to ids of the prefab.
    const Json all = s.saveSubtree(e);
    for (const Json& j : all["entities"]) {
        const Entity c = s.findUuid(uuidFromString(idOf(j)));
        const bool member = c == e || (s.info(c).source != 0 && s.instanceOf(c) == e && findEntity(*base, uuidToString(s.info(c).source)) != nullptr);
        inFile[idOf(j)] = c == e ? first : (member ? uuidToString(s.info(c).source) : uuidToString(prefabId(top, s.info(c).uuid)));
        if (!member) added.push_back(c);
    }
    const Json packed = packPrefabs(all, s.prefabs);
    const Json& instance = packed["entities"][0];
    Json& entities = target["entities"];
    if (instance.contains("removed")) {
        std::unordered_set<std::string> gone;
        for (const Json& id : instance["removed"]) gone.insert(id.get<std::string>());
        Json left = Json::array();
        for (Json& t : entities) {
            if (gone.count(idOf(t)) == 0) left.push_back(std::move(t));
        }
        entities = std::move(left);
    }
    if (instance.contains("changes")) {
        for (Json& t : entities) {
            const auto it = instance["changes"].find(idOf(t));
            if (it == instance["changes"].end()) continue;
            Json changes = *it;
            if (idOf(t) == first && changes.contains("components") && changes["components"].contains("Transform")) {
                changes["components"]["Transform"].erase("position");
                changes["components"]["Transform"].erase("rotation");
            }
            changeEntity(t, changes);
            if (changes.contains("parent")) t["parent"] = inFile[changes["parent"].get<std::string>()];
        }
    }
    for (const Entity c : added) {
        Json j = s.saveEntity(c);
        if (s.instanceOf(c) == e) j.erase("source");
        j["id"] = inFile[idOf(j)];
        j["parent"] = inFile[j.value("parent", std::string())];
        entities.push_back(std::move(j));
    }
    // Loading once puts parents before their children again.
    Scene sorted;
    if (!sorted.load(target)) return false;
    target["entities"] = sorted.save()["entities"];
    if (!writeJson(world_.assets.resolve(file), packPrefabs(target, s.prefabs))) {
        ORANGE_ERROR("Cannot write %s", file.c_str());
        return false;
    }
    // The added parts come back as members, with the same ids.
    for (const Entity c : added) {
        if (s.valid(c)) s.destroy(c);
    }
    refreshPrefabs();
    savedAt_ = static_cast<std::size_t>(-1);
    return true;
}

void Editor::revertInstance(Entity e) {
    const Unposed plain(*this);
    Scene& s = world_.scene;
    e = s.instanceOf(e);
    const Json* base = e != kNoEntity ? world_.prefabEntities(s.info(e).prefab) : nullptr;
    if (base == nullptr) return;
    updateEdit();
    const Json now = s.saveEntity(e);
    Json item{{"id", now["id"]}, {"prefab", now["prefab"]}};
    if (now.contains("parent")) item["parent"] = now["parent"];
    const Json& t = now["components"]["Transform"];
    item["changes"][idOf((*base)["entities"][0])]["components"]["Transform"] = Json{{"position", t["position"]}, {"rotation", t["rotation"]}};
    const Json fresh = unpackPrefabs(Json{{"entities", Json::array({item})}}, s.prefabs);

    Change change;
    change.label = "Revert to prefab";
    std::unordered_map<std::uint64_t, std::size_t> index;
    for (const auto& [uuid, state] : capture({e})) {
        index[uuid] = change.items.size();
        change.items.push_back({uuid, state.first, Json(), state.second, -1});
    }
    std::unordered_map<std::string, int> order;
    for (const Json& j : fresh["entities"]) {
        const std::uint64_t uuid = uuidFromString(idOf(j));
        const int at = change.items.front().uuid == uuid ? siblingIndex(e) : order[j.value("parent", std::string())]++;
        const auto known = index.find(uuid);
        if (known == index.end()) change.items.push_back({uuid, Json(), j, -1, at});
        else {
            change.items[known->second].after = j;
            change.items[known->second].orderAfter = at;
        }
    }
    apply(change, true);
    push(std::move(change));
}

void Editor::unlinkInstance(Entity e) {
    Scene& s = world_.scene;
    e = s.instanceOf(e);
    if (e == kNoEntity) return;
    updateEdit();
    const Snapshot before = capture({e});
    for (const auto& [uuid, state] : before) {
        const Entity c = s.findUuid(uuid);
        if (c != e && s.instanceOf(c) == e) s.info(c).source = 0;
    }
    s.info(e).prefab.clear();
    record("Unlink from prefab", before, {});
}

// The version of an entity in its prefab, or null.
const Json* Editor::prefabVersion(Entity e) {
    Scene& s = world_.scene;
    const Entity top = s.instanceOf(e);
    if (top == kNoEntity) return nullptr;
    const Json* base = world_.prefabEntities(s.info(top).prefab);
    if (base == nullptr) return nullptr;
    if (e == top) return &(*base)["entities"][0];
    return s.info(e).source != 0 ? findEntity(*base, uuidToString(s.info(e).source)) : nullptr;
}

}  // namespace orange
