#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "engine/scene/Components.h"
#include "engine/scene/Prefab.h"

namespace orange {

// What was changed, so that whoever made something out of it can redo just that part.
class ChangeLog {
public:
    // Further back than this it answers "everything". It counts from the caller's version and not from what happens to
    // be stored, so that two runs of a game get the same answers.
    static constexpr std::size_t kKept = 1024;

    void add(Entity e) {
        ++version_;
        if (entries_.size() >= 2 * kKept) entries_.erase(entries_.begin(), entries_.begin() + kKept);
        entries_.push_back(e);
    }
    void all() {
        add(kNoEntity);
        all_ = version_;
    }
    std::uint64_t version() const { return version_; }
    // Appends what changed after that version. False: too much to tell.
    bool since(std::uint64_t version, std::vector<Entity>& out) const {
        const std::uint64_t n = version_ - version;
        if (version < all_ || n > kKept) return false;
        out.insert(out.end(), entries_.end() - static_cast<std::ptrdiff_t>(n), entries_.end());
        return true;
    }

private:
    std::vector<Entity> entries_;
    std::uint64_t version_ = 1;
    std::uint64_t all_ = 1;
};

// Sparse set: O(1) add, remove and lookup, dense iteration.
template <class T>
class Pool {
public:
    static constexpr std::uint32_t kNone = 0xFFFFFFFFu;

    T* find(std::uint32_t index) {
        return index < sparse_.size() && sparse_[index] != kNone ? &dense_[sparse_[index]] : nullptr;
    }

    T& add(std::uint32_t index, Entity entity) {
        if (index >= sparse_.size()) {
            sparse_.resize(static_cast<std::size_t>(index) + 1, kNone);
        }
        if (sparse_[index] != kNone) {
            return dense_[sparse_[index]];
        }
        sparse_[index] = static_cast<std::uint32_t>(dense_.size());
        entities_.push_back(entity);
        log_.add(entity);
        return dense_.emplace_back();
    }

    void remove(std::uint32_t index) {
        if (index >= sparse_.size() || sparse_[index] == kNone) {
            return;
        }
        const std::uint32_t slot = sparse_[index];
        const std::uint32_t last = static_cast<std::uint32_t>(dense_.size()) - 1;
        log_.add(entities_[slot]);
        if (slot != last) {
            dense_[slot] = std::move(dense_[last]);
            entities_[slot] = entities_[last];
            sparse_[entities_[slot] & 0xFFFFFFu] = slot;
            log_.add(entities_[slot]);  // It has another place now.
        }
        dense_.pop_back();
        entities_.pop_back();
        sparse_[index] = kNone;
    }

    void clear() {
        sparse_.clear();
        dense_.clear();
        entities_.clear();
        log_.all();
    }

    std::uint32_t slotOf(std::uint32_t index) const { return index < sparse_.size() ? sparse_[index] : kNone; }
    std::size_t size() const { return dense_.size(); }
    std::vector<T>& data() { return dense_; }
    const std::vector<Entity>& entities() const { return entities_; }
    void touch() { log_.all(); }           // Anything may be different.
    void touch(Entity e) { log_.add(e); }  // Only this one is.
    std::uint64_t version() const { return log_.version(); }
    const ChangeLog& changes() const { return log_; }

private:
    std::vector<std::uint32_t> sparse_;
    std::vector<T> dense_;
    std::vector<Entity> entities_;
    ChangeLog log_;
};

class Scene {
public:
    Scene() = default;
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;
    // Takes over everything from another one, numbers of entities and changes included.
    void copyFrom(const Scene& other);
    // Goes up when copyFrom has set the scene back. What changed since some version is then not known to those who were
    // not set back along with it.
    std::uint64_t epoch = 1;

    Entity create(std::string name = "Entity", Entity parent = kNoEntity, std::uint64_t uuid = 0);
    void destroy(Entity entity);  // Also destroys children.
    void clear();

    bool valid(Entity e) const {
        const std::uint32_t i = e & 0xFFFFFFu;
        return e != kNoEntity && i < generations_.size() && alive_[i] && generations_[i] == (e >> 24);
    }

    template <class T>
    T* get(Entity e) {
        return valid(e) ? pool<T>().find(e & 0xFFFFFFu) : nullptr;
    }
    template <class T>
    T& add(Entity e) {
        return pool<T>().add(e & 0xFFFFFFu, e);
    }
    template <class T>
    void remove(Entity e) {
        if (valid(e)) {
            pool<T>().remove(e & 0xFFFFFFu);
        }
    }
    template <class T>
    Pool<T>& pool() {
        return std::get<Pool<T>>(pools_);
    }

    Info& info(Entity e) { return *get<Info>(e); }
    Transform& transform(Entity e) { return *get<Transform>(e); }

    // Call after editing a Transform so world matrices (and the renderer) pick it up.
    void markDirty(Entity e);
    void updateTransforms();
    // Entities whose display matrix changed since the last consumeMoved(). May contain duplicates.
    const std::vector<Entity>& moved() const { return moved_; }
    void setDisplay(Entity e, const Mat4& m) {
        transform(e).display = m;
        moved_.push_back(e);
    }
    void consumeMoved() { moved_.clear(); }
    std::uint64_t transformEpoch() const { return transformEpoch_; }

    void setParent(Entity child, Entity parent, bool keepWorld = true, int position = -1);
    void setWorldTransform(Entity e, const Vec3& position, const Quat& rotation);
    bool isAncestor(Entity ancestor, Entity e);
    bool activeInHierarchy(Entity e);
    void setActive(Entity e, bool active);

    Entity find(std::string_view name);
    Entity findUuid(std::uint64_t uuid) const;
    const std::vector<Entity>& roots() const { return roots_; }
    std::size_t entityCount() const { return byUuid_.size(); }
    std::uint64_t newUuid();
    void seedUuids(std::uint64_t seed) { uuidState_ = seed; }

    // Serialization. Entity JSON holds one entity; subtree JSON holds an entity and its descendants.
    Json saveEntity(Entity e);
    Entity loadEntity(const Json& json, bool keepUuid, std::uint64_t otherwise = 0);
    void applyEntity(Entity e, const Json& json);
    Json saveSubtree(Entity e);
    // sameIds: it is the same thing that was saved, and not a copy of it.
    Entity loadSubtree(const Json& json, Entity parent = kNoEntity, bool sameIds = false);
    Json save();
    bool load(const Json& json, std::string* error = nullptr);
    bool saveFile(const std::string& path);
    bool loadFile(const std::string& path);
    // The same for large files, a few thousand entities at a time. piece gets each lot, in the order of the file, and may
    // destroy any of them again. False if the file is not as the editor writes it, or has to be read as a whole. Then
    // nobody has been told, and loadFile may still work.
    bool loadPieces(const std::string& path, const std::function<void(const std::vector<Entity>&)>& piece);
    Entity duplicate(Entity e);

    Environment environment;
    PrefabSource prefabs;  // Where saveFile and loadFile look prefabs up.
    // The top of the prefab instance that an entity is part of, or no entity.
    Entity instanceOf(Entity e);
    std::uint64_t structureVersion = 1;
    ChangeLog hierarchy;  // Got another parent, or was switched on or off. That goes for everything below it, too.
    void collectSubtree(Entity e, std::vector<Entity>& out);

private:
    void unlink(Entity e);

    template <class List>
    struct PoolsOf;
    template <class... Ts>
    struct PoolsOf<TypeList<Ts...>> {
        using Type = std::tuple<Pool<Info>, Pool<Transform>, Pool<Ts>...>;
    };
    PoolsOf<OptionalComponents>::Type pools_;

    std::vector<std::uint8_t> generations_;
    std::vector<bool> alive_;
    std::vector<std::uint32_t> free_;
    std::vector<Entity> roots_;
    std::vector<Entity> dirty_;
    std::vector<Entity> moved_;
    std::unordered_map<std::uint64_t, Entity> byUuid_;
    std::uint64_t uuidState_ = 0;
    std::uint64_t transformEpoch_ = 1;
};

std::string uuidToString(std::uint64_t uuid);
std::uint64_t uuidFromString(const std::string& text);

}  // namespace orange
