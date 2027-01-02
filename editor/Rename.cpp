// Renaming an asset keeps the project working: every scene, prefab and material that uses it follows along.
#include <algorithm>
#include <fstream>

#include "editor/Editor.h"
#include "engine/core/Log.h"
#include "engine/core/Files.h"

namespace fs = std::filesystem;

namespace orange {
namespace {

// Matches the asset itself, a part of it ("models/a.glb#mesh0") and, for folders, everything inside.
bool follow(std::string& text, const std::string& from, const std::string& to) {
    if (text.compare(0, from.size(), from) != 0) return false;
    if (text.size() > from.size() && text[from.size()] != '#' && text[from.size()] != '/') return false;
    text = to + text.substr(from.size());
    return true;
}

int follow(Json& j, const std::string& from, const std::string& to) {
    int changed = 0;
    if (j.is_string()) {
        if (std::string text = j.get<std::string>(); follow(text, from, to)) {
            j = text;
            ++changed;
        }
    } else if (j.is_structured()) {
        for (Json& child : j) changed += follow(child, from, to);
    }
    return changed;
}

}  // namespace

bool Editor::renameAsset(const std::string& from, const std::string& to, std::string& message) {
    const fs::path source = project_.root / from;
    const fs::path target = project_.root / to;
    std::error_code ec;
    if (playing()) message = "Stop the game first.";
    else if (from.empty() || to.empty() || fs::exists(target, ec)) message = "That name is taken or not valid.";
    else if (fs::rename(source, target, ec); ec) message = ec.message();
    else message.clear();
    if (!message.empty()) return false;
    if (source.extension() == ".blend") {
        // What was made of it goes along, as that is what scenes refer to.
        blends_.erase(from);
        if (fs::exists(source.string() + ".glb", ec)) {
            if (target.extension() == ".blend") blends_[to];
            return renameAsset(from + ".glb", to + ".glb", message);
        }
    }

    settleModel();
    int references = 0;
    int files = 0;
    for (fs::recursive_directory_iterator it(project_.root, ec), end; it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (it->is_directory(ec)) {
            if (name[0] == '.' || (it.depth() == 0 && name == "build")) it.disable_recursion_pending();
            continue;
        }
        const std::string type = it->path().extension().string();
        if (type == ".lua") {
            // Code is the author's. Point at the line instead of rewriting it.
            std::ifstream in(it->path());
            std::string line;
            for (int n = 1; std::getline(in, line); ++n) {
                if (line.find(from) != std::string::npos) ORANGE_WARN("%s:%d still names %s", fs::relative(it->path(), project_.root, ec).string().c_str(), n, from.c_str());
            }
            continue;
        }
        if (type != ".scene" && type != ".prefab" && type != ".mat" && type != ".anim" && type != ".shape" && type != ".flow") continue;
        std::ifstream in(it->path());
        Json j = Json::parse(in, nullptr, false);
        in.close();
        const int changed = j.is_discarded() ? 0 : follow(j, from, to);
        if (changed == 0) continue;
        const fs::path temp = it->path().string() + ".tmp";
        {
            std::ofstream out(temp);
            out << j.dump(type == ".mat" ? 2 : 1) << '\n';
            if (!out.flush()) {
                ORANGE_ERROR("Cannot write %s", temp.string().c_str());
                continue;
            }
        }
        replaceFile(temp, it->path(), ec);
        references += changed;
        ++files;
    }

    const auto renamed = [&](const std::string& name) {
        std::string now = name;
        follow(now, from, to);
        return now;
    };
    world_.assets.renameShapes(renamed);  // With edits that are not saved yet.
    std::set<std::string> dirty;
    for (const std::string& name : dirtyShapes_) dirty.insert(renamed(name));
    dirtyShapes_ = std::move(dirty);
    if (!flow_.path.empty()) {
        flow_.path = renamed(flow_.path);
        for (Json* j : {&flow_.saved, &flow_.last}) follow(*j, from, to);
        for (std::vector<Json>* steps : {&flow_.undo, &flow_.redo}) for (Json& j : *steps) follow(j, from, to);
        flow_.graph.load(flow_.last);
    }
    world_.clearPrefabCache();  // Instances and their prefabs were changed alike.
    // The open scene may have unsaved edits, so it is updated in place, and so is its undo history.
    const Unposed plain(*this);
    Json live = world_.scene.save();
    if (follow(live, from, to) > 0) {
        std::vector<std::uint64_t> kept;
        for (const Entity e : selection_) {
            if (world_.scene.valid(e)) kept.push_back(world_.scene.info(e).uuid);
        }
        world_.scene.load(live);
        selection_.clear();
        for (const std::uint64_t id : kept) {
            if (const Entity e = world_.scene.findUuid(id); e != kNoEntity) selection_.push_back(e);
        }
    }
    for (std::vector<Change>* history : {&undo_, &redo_}) {
        for (Change& c : *history) {
            for (Change::Item& i : c.items) {
                follow(i.before, from, to);
                follow(i.after, from, to);
            }
            follow(c.shape, from, to);
            for (std::shared_ptr<const ShapeState>* state : {&c.shapeBefore, &c.shapeAfter}) {
                if (*state == nullptr) continue;
                ShapeState copy = **state;
                for (std::string& m : copy.materials) follow(m, from, to);
                *state = std::make_shared<const ShapeState>(std::move(copy));
            }
            follow(c.environmentBefore, from, to);
            follow(c.environmentAfter, from, to);
        }
    }
    follow(scenePath_, from, to);
    follow(materialName_, from, to);
    if (follow(graphName_, from, to)) openGraph(graphName_);
    follow(selectedAsset_, from, to);
    if (follow(project_.startScene, from, to)) project_.save();
    editing_ = false;
    audited_ = false;
    ORANGE_INFO("Renamed %s to %s, %d references updated in %d files", from.c_str(), to.c_str(), references, files);
    return true;
}

}  // namespace orange
