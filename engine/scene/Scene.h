#pragma once

#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "engine/scene/Components.h"
#include "engine/scene/Prefab.h"

namespace orange {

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
        ++version_;
        return dense_.emplace_back();
    }

    void remove(std::uint32_t index) {
        if (index >= sparse_.size() || sparse_[index] == kNone) {
            return;
        }
        const std::uint32_t slot = sparse_[index];
        const std::uint32_t last = static_cast<std::uint32_t>(dense_.size()) - 1;
        if (slot != last) {
            dense_[slot] = std::move(dense_[last]);
            entities_[slot] = entities_[last];
            sparse_[entities_[slot] & 0xFFFFFFu] = slot;
        }
        dense_.pop_back();
        entities_.pop_back();
        sparse_[index] = kNone;
        ++version_;
    }

    void clear() {
        sparse_.clear();
        dense_.clear();
        entities_.clear();
        ++version_;
    }

    std::uint32_t slotOf(std::uint32_t index) const { return index < sparse_.size() ? sparse_[index] : kNone; }
    std::size_t size() const { return dense_.size(); }
    std::vector<T>& data() { return dense_; }
    const std::vector<Entity>& entities() const { return entities_; }
    void touch() { ++version_; }
    std::uint64_t version() const { return version_; }

private:
    std::vector<std::uint32_t> sparse_;
    std::vector<T> dense_;
    std::vector<Entity> entities_;
    std::uint64_t version_ = 1;
};

class Scene {
public:
    Scene() = default;
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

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
    Entity loadEntity(const Json& json, bool keepUuid);
    void applyEntity(Entity e, const Json& json);
    Json saveSubtree(Entity e);
    Entity loadSubtree(const Json& json, Entity parent = kNoEntity);
    Json save();
    bool load(const Json& json, std::string* error = nullptr);
    bool saveFile(const std::string& path);
    bool loadFile(const std::string& path);
    Entity duplicate(Entity e);

    Environment environment;
    PrefabSource prefabs;  // Where saveFile and loadFile look prefabs up.
    // The top of the prefab instance that an entity is part of, or no entity.
    Entity instanceOf(Entity e);
    std::uint64_t structureVersion = 1;

private:
    void unlink(Entity e);
    void collectSubtree(Entity e, std::vector<Entity>& out);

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
