"""Makes the files that the import tests read, with Blender:

    blender -b --factory-startup -P tools/make_import_test.py -- tests/data

A bit of everything that people export: several materials on one object, a parent, cut-outs, a glowing picture, a shape
key, a bending arm with two clips, a lamp, a spot, a sun and a camera.
"""
import math
import sys

import bpy

out = sys.argv[sys.argv.index("--") + 1]
bpy.ops.wm.read_factory_settings(use_empty=True)


def image(name, pixel, size=16):
    picture = bpy.data.images.new(name, size, size, alpha=True)
    values = []
    for y in range(size):
        for x in range(size):
            values += pixel(x * 8 // size, y * 8 // size)
    picture.pixels = values
    picture.pack()
    return picture


def material(name, color=(0.8, 0.8, 0.8), picture=None, glow=None, cut=False, metal=0.0, rough=0.5, thin=False):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    m.use_backface_culling = not thin
    nodes = m.node_tree
    main = nodes.nodes["Principled BSDF"]
    main.inputs["Base Color"].default_value = (*color, 1)
    main.inputs["Metallic"].default_value = metal
    main.inputs["Roughness"].default_value = rough

    def read(p):
        t = nodes.nodes.new("ShaderNodeTexImage")
        t.image = p
        t.interpolation = "Closest"
        return t

    if picture:
        t = read(picture)
        nodes.links.new(t.outputs["Color"], main.inputs["Base Color"])
        if cut:
            r = nodes.nodes.new("ShaderNodeMath")
            r.operation = "ROUND"
            nodes.links.new(t.outputs["Alpha"], r.inputs[0])
            nodes.links.new(r.outputs[0], main.inputs["Alpha"])
    if glow:
        nodes.links.new(read(glow).outputs["Color"], main.inputs["Emission Color"])
        main.inputs["Emission Strength"].default_value = 2
    return m


def named(name):
    bpy.context.object.name = name
    return bpy.context.object


checker = image("checker", lambda x, y: [1, 0.4, 0.1, 1] if (x + y) % 2 else [0.1, 0.1, 0.3, 1])
holes = image("holes", lambda x, y: [0.2, 0.8, 0.2, 1 if (x + y) % 2 else 0])
glow = image("glow", lambda x, y: [0, 1, 0, 1] if x < 4 else [1, 0, 0, 1])

bpy.ops.mesh.primitive_cube_add(location=(-3, 0, 1), rotation=(0, 0, 0.5), scale=(1, 0.6, 1))
crate = named("Crate")
crate.data.materials.append(material("Checker", picture=checker))
crate.data.materials.append(material("Metal", metal=1, rough=0.2))
crate.data.polygons[0].material_index = 1
bpy.ops.mesh.primitive_uv_sphere_add(segments=12, ring_count=8, radius=0.3, location=(-3, 0, 2.4))
knob = named("Knob")
knob.parent = crate
knob.matrix_parent_inverse = crate.matrix_world.inverted()
knob.data.materials.append(material("Red", (0.8, 0.05, 0.05)))

bpy.ops.mesh.primitive_plane_add(size=2, location=(0, 0, 1), rotation=(math.pi / 2, 0, 0))
named("Leaf").data.materials.append(material("Holes", picture=holes, cut=True, thin=True))
bpy.ops.mesh.primitive_cube_add(size=1, location=(0, 0, 3))
named("Glow").data.materials.append(material("Glow", (0, 0, 0), glow=glow))

bpy.ops.mesh.primitive_uv_sphere_add(segments=16, ring_count=10, radius=0.6, location=(3, -3, 1))
face = named("Face")
face.shape_key_add(name="Basis")
for key, change in (("Smile", (1.0, 1.0, 1.6)), ("Wide", (1.8, 1.0, 1.0))):
    shape = face.shape_key_add(name=key)
    for point in shape.data:
        point.co = [a * b for a, b in zip(point.co, change)]
face.data.shape_keys.key_blocks["Smile"].value = 0.25
face.data.shape_keys.key_blocks["Wide"].value = 0

# An arm of two bones.
rings, around = 24, 24
points = [(0.3 * math.cos(a * math.tau / around), 0.3 * math.sin(a * math.tau / around), 3 * r / rings) for r in range(rings + 1) for a in range(around)]
faces = [(r * around + a, r * around + (a + 1) % around, (r + 1) * around + (a + 1) % around, (r + 1) * around + a) for r in range(rings) for a in range(around)]
mesh = bpy.data.meshes.new("Arm")
mesh.from_pydata(points, [], faces)
arm = bpy.data.objects.new("Arm", mesh)
bpy.context.collection.objects.link(arm)
arm.location = (3, 0, 0)
for bone in ("Low", "Up"):
    group = arm.vertex_groups.new(name=bone)
    for v in mesh.vertices:
        up = min(max((v.co.z - 1.35) / 0.3, 0), 1)
        weight = up if bone == "Up" else 1 - up
        if weight > 0:
            group.add([v.index], weight, "REPLACE")
bpy.ops.object.armature_add(location=(3, 0, 0))
rig = named("Rig")
bpy.ops.object.mode_set(mode="EDIT")
bones = rig.data.edit_bones
bones[0].name = "Low"
bones[0].tail = (0, 0, 1.5)
upper = bones.new("Up")
upper.head, upper.tail, upper.parent = (0, 0, 1.5), (0, 0, 3), bones["Low"]
bpy.ops.object.mode_set(mode="OBJECT")
arm.parent = rig
arm.location = (0, 0, 0)
arm.modifiers.new("Armature", "ARMATURE").object = rig
rig.animation_data_create()
for name, angle in (("Wave", 1.0), ("Nod", 0.4)):
    action = bpy.data.actions.new(name)
    rig.animation_data.action = action
    bone = rig.pose.bones["Up"]
    bone.rotation_mode = "XYZ"
    for frame, value in ((1, 0), (15, angle), (30, 0)):
        bone.rotation_euler = (value, 0, 0)
        bone.keyframe_insert("rotation_euler", frame=frame)
    track = rig.animation_data.nla_tracks.new()
    track.name = name
    track.strips.new(name, 1, action)
rig.animation_data.action = None

for kind, place in (("POINT", (0, -2, 4)), ("SPOT", (-3, -2, 5)), ("SUN", (0, 0, 9))):
    bpy.ops.object.light_add(type=kind, location=place, rotation=(0.6, 0, 0) if kind != "POINT" else (0, 0, 0))
    lamp = named(kind.capitalize())
    lamp.data.energy = 3 if kind == "SUN" else 300
    lamp.data.color = (1, 0.8, 0.5)
bpy.ops.object.camera_add(location=(0, -9, 2.2), rotation=(math.pi / 2, 0, 0))
named("Eye").data.lens = 35

everything = dict(export_lights=True, export_cameras=True)
bpy.ops.export_scene.gltf(filepath=out + "/import.glb", **everything)
bpy.ops.export_scene.gltf(filepath=out + "/import_draco.glb", export_draco_mesh_compression_enable=True, **everything)
bpy.ops.wm.save_as_mainfile(filepath=out + "/import.blend", compress=True)
