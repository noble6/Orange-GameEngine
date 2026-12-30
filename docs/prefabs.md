# Prefabs

A prefab is an object with everything below it, saved in a `.prefab` file. Save one with Edit, Save selection as prefab, and drag it from Assets into the scene.

Objects made from a prefab stay linked to it. The scene file stores only what differs, so when the prefab changes, every instance in every scene follows, except for the fields it changed itself.

| Action | Effect |
| --- | --- |
| Open | Edits the prefab on its own, like a scene |
| Apply | Writes the changes of this instance to the prefab. All others follow |
| Revert | Drops the changes of this instance. Its place stays |
| Unlink | Makes it a normal object |

Instances are blue in the hierarchy. In the inspector a mark shows every field that differs from the prefab: right click it to revert that field alone.

Prefabs can contain other prefabs. Editing the file with a text editor updates the open scene too. If a prefab file is missing, its instances turn red, keep what they know, and come back once the file does.

`Scene.instantiate` in scripts gives copies that are not linked, as there is nothing to save.
