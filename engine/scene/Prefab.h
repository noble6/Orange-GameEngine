#pragma once

#include <functional>
#include <string>

#include "engine/scene/Reflect.h"

namespace orange {

// Instances of a prefab stay linked to it. While a scene is open every entity is complete; "prefab" on the top
// entity names the file and "source" on the others the entity they come from. Scene files hold only what an
// instance changed, so an edit of the prefab reaches every instance that did not change the same field.
//
//   {"id": .., "parent": .., "prefab": "prefabs/crate.prefab",
//    "changes": {source id: {"name", "active", "parent", "components": {name: {field: value} or null}}},
//    "removed": [source ids]}
//
// Entities that were added to an instance are normal entries of the file.

// Gives the complete entities of a prefab, the top one first, or null when it cannot be read. See World.
using PrefabSource = std::function<const Json*(const std::string& file)>;

// Ids follow from the top entity, so they are the same every time a file is loaded. Works in both directions.
std::uint64_t prefabId(std::uint64_t top, std::uint64_t source);

Json packPrefabs(const Json& scene, const PrefabSource& source);
Json unpackPrefabs(const Json& scene, const PrefabSource& source);

// What differs between two versions of an entity, and the reverse. A null removes a field or component.
Json entityChanges(const Json& now, const Json& base, bool top);
void changeEntity(Json& entity, const Json& changes);

const Json* findEntity(const Json& scene, const std::string& id);

}  // namespace orange
