#!/usr/bin/env python3
"""Builds the project templates offered by the editor. The output is committed:
    python3 tools/make_templates.py
"""
import math
import random
import shutil
import struct
from pathlib import Path

import make_character
import make_samples
from make_samples import Scene, mat, mesh, script, write

HERE = Path(__file__).resolve().parent
OUT = HERE.parent / "projects" / "templates"

NOISE = {"albedoMap": "builtin:noise", "normalMap": "builtin:bumps", "worldUv": True}
MATERIALS = {
    "ground": {"baseColor": [0.4, 0.47, 0.3, 1], "roughness": 0.95, "uvScale": 0.25, "normalStrength": 0.5, "grassHeight": 0.3, "grassDensity": 0.7, "grassWidth": 0.014, "grassColor": [0.45, 0.52, 0.24], **NOISE},
    "soil": {"baseColor": [0.42, 0.32, 0.21, 1], "roughness": 0.95, "uvScale": 0.35, "normalStrength": 0.7, **NOISE},
    "rock": {"baseColor": [0.45, 0.43, 0.4, 1], "roughness": 0.85, "uvScale": 0.16, "normalStrength": 1.2, **NOISE},
    "bark": {"baseColor": [0.36, 0.27, 0.2, 1], "roughness": 0.95, "uvScale": 1, "normalStrength": 1.4, "albedoMap": "builtin:noise", "normalMap": "builtin:bumps"},
    "leaves": {"baseColor": [0.36, 0.46, 0.16, 1], "roughness": 0.75, "uvScale": 0.7, "albedoMap": "builtin:noise"},
    "needles": {"baseColor": [0.17, 0.29, 0.17, 1], "roughness": 0.8, "uvScale": 0.7, "albedoMap": "builtin:noise"},
    "floor": {"baseColor": [0.55, 0.56, 0.6, 1], "roughness": 0.6, "albedoMap": "builtin:grid", "worldUv": True, "uvScale": 0.5},
    "wall": {"baseColor": [0.74, 0.73, 0.7, 1], "roughness": 0.85, "uvScale": 0.3, "normalStrength": 0.35, **NOISE},
    "block": {"baseColor": [0.3, 0.42, 0.62, 1], "roughness": 0.6, "uvScale": 0.4, "normalStrength": 0.2, **NOISE},
    "accent": {"baseColor": [1.0, 0.42, 0.06, 1], "roughness": 0.45},
    "crate": {"baseColor": [0.72, 0.5, 0.28, 1], "roughness": 0.8, "albedoMap": "builtin:noise", "normalMap": "builtin:bumps", "normalStrength": 0.8},
    "glow": {"baseColor": [1, 0.75, 0.4, 1], "emissive": [1.0, 0.6, 0.2], "emissiveStrength": 9},
}
DAY = {"skyTop": [0.12, 0.3, 0.68], "skyHorizon": [0.62, 0.74, 0.88], "ground": [0.3, 0.29, 0.26], "skyIntensity": 1.0, "ambient": 1.0, "fogColor": [0.6, 0.72, 0.86], "fogDensity": 0.004, "exposure": 1.0, "bloom": 0.05}
DUSK = {"skyTop": [0.02, 0.03, 0.07], "skyHorizon": [0.16, 0.14, 0.2], "ground": [0.08, 0.07, 0.08], "skyIntensity": 1.0, "ambient": 1.2, "fogColor": [0.06, 0.06, 0.09], "fogDensity": 0.008, "exposure": 1.3, "bloom": 0.08}
MESH = {"shape": "Mesh"}




def state(name, x, y, clip=None, **more):
    return {"name": name, "x": x, "y": y, **({"clip": clip} if clip else {}), **more}


def when(parameter, op="on", value=None):
    return {"parameter": parameter, "is": op, **({"value": value} if value is not None else {})}


STEP = [{"name": "step", "phase": 0.0}, {"name": "step", "phase": 0.5}]
CHARACTER = {
    "rig": "models/character.glb",
    "parameters": [{"name": "speed", "value": 0}, {"name": "pace", "value": 1}, {"name": "grounded", "value": 1}, {"name": "jump", "trigger": True}, {"name": "wave", "trigger": True}],
    "layers": [
        {"name": "Body", "start": "Idle",
         "states": [state("Idle", 40, 60, "Idle"),
                    state("Move", 280, 60, blend="speed", motions=[{"clip": "Walk", "at": 1.55}, {"clip": "Run", "at": 5.6}], speedParameter="pace", events=STEP),
                    state("Jump", 40, 180, "Jump", loop=False), state("Fall", 280, 180, "Fall"), state("Land", 520, 120, "Land", loop=False)],
         "transitions": [{"from": "Idle", "to": "Move", "fade": 0.18, "when": [when("speed", ">", 0.3)]},
                         {"from": "Move", "to": "Idle", "fade": 0.22, "when": [when("speed", "<", 0.2)]},
                         {"to": "Jump", "fade": 0.08, "when": [when("jump")]},
                         {"from": "Jump", "to": "Fall", "fade": 0.25, "after": 1.0},
                         {"from": "Idle", "to": "Fall", "fade": 0.2, "when": [when("grounded", "off")]},
                         {"from": "Move", "to": "Fall", "fade": 0.2, "when": [when("grounded", "off")]},
                         {"from": "Fall", "to": "Move", "fade": 0.12, "when": [when("grounded"), when("speed", ">", 1)]},
                         {"from": "Fall", "to": "Land", "fade": 0.06, "when": [when("grounded")]},
                         {"from": "Land", "to": "Move", "fade": 0.15, "when": [when("speed", ">", 1)]},
                         {"from": "Land", "to": "Idle", "fade": 0.2, "after": 0.8}]},
        {"name": "Arm", "bone": "UpperArm.R", "start": "Nothing",
         "states": [state("Nothing", 40, 60), state("Wave", 280, 60, "Wave", loop=False)],
         "transitions": [{"from": "Nothing", "to": "Wave", "fade": 0.15, "when": [when("wave")]}, {"from": "Wave", "to": "Nothing", "fade": 0.2, "after": 0.9}]}],
}


def begin(folder, title, about, materials, scripts, character=True):
    make_samples.ROOT = OUT / folder
    if make_samples.ROOT.exists():
        shutil.rmtree(make_samples.ROOT)
    write("project.json", {"name": title, "startScene": "scenes/main.scene", "about": about})
    for name in materials:
        write(mat(name), MATERIALS[name])
    for source, target in scripts.items():
        (make_samples.ROOT / "scripts").mkdir(exist_ok=True)
        shutil.copy(HERE / "templates" / f"{source}.lua", make_samples.ROOT / "scripts" / f"{target}.lua")
    if character:
        (make_samples.ROOT / "models").mkdir(exist_ok=True)
        make_character.write(str(make_samples.ROOT / "models" / "character.glb"))


def sun(s, pitch=-48, yaw=35, intensity=3.4, color=(1.0, 0.95, 0.86)):
    s.add("Sun", (0, 20, 0), (pitch, yaw, 0), Light={"type": "Directional", "color": list(color), "intensity": intensity})


def player(s, name, position, yaw=0, body=True, graph=None, **properties):
    root = s.add("Player", position, (0, yaw, 0), CharacterController={"radius": 0.32, "height": 1.8}, Script=script(name, **properties))
    if body:
        part = s.add("Body", parent=root, Animator={"rig": "models/character.glb", "clip": "Idle", **({"graph": graph} if graph else {})})
        for i in range(4):
            s.add(f"Body {i + 1}", parent=part, MeshRenderer={"mesh": f"models/character.glb#mesh0.{i}", "material": f"models/character.glb#material{i}"})
    return root


def terrain(path, cells, cell, height):
    """A .terrain file: heights, and how much of four layers lies on each point. See engine/terrain/Terrain.h."""
    side = cells + 1
    h = [height((x - cells / 2) * cell, (z - cells / 2) * cell) for z in range(side) for x in range(side)]

    def at(x, z):
        return h[min(max(z, 0), cells) * side + min(max(x, 0), cells)]
    weights = []
    r = random.Random(9)
    for z in range(side):
        for x in range(side):
            slope = math.hypot(at(x + 1, z) - at(x - 1, z), at(x, z + 1) - at(x, z - 1)) / (2 * cell)
            rock = min(1, max(0, (slope - 0.42) / 0.2))
            hollow = (at(x - 3, z) + at(x + 3, z) + at(x, z - 3) + at(x, z + 3)) / 4 - at(x, z)
            soil = min(1, max(0, hollow * 2 + r.random() * 0.12)) * (1 - rock)
            w = [0, int(soil * 200), int(rock * 255), 0]
            w[1] = min(w[1], 255 - w[2])
            w[0] = 255 - w[1] - w[2]
            weights.append(w[0] | w[1] << 8 | w[2] << 16)
    target = make_samples.ROOT / path
    target.parent.mkdir(exist_ok=True)
    target.write_bytes(b"OTR1" + struct.pack("<if", cells, cell) + struct.pack(f"<{len(h)}f", *h) + struct.pack(f"<{len(weights)}I", *weights))


def plants():
    """The same trees as Create, Scattered trees makes in the editor."""
    def part(p, name, y, size, shape, material, top):
        p.add(name, (0, y, 0), scale=size, parent=top, MeshRenderer={"mesh": f"builtin:{shape}", "material": mat(material)})
    stem = {"shape": "Capsule", "radius": 0.3, "height": 3, "offset": [0, 1.5, 0]}
    for seed, (name, parts) in enumerate((("tree", (("Trunk", 0, (0.9, 3.4, 0.9), "trunk", "bark"), ("Crown", 4.4, (5, 4.2, 5), "crown", "leaves"))),
                                          ("pine", (("Trunk", 0, (0.7, 5, 0.7), "trunk", "bark"), ("Needles", 0.4, (8.5, 8.5, 8.5), "pine", "needles"))),
                                          ("bush", (("Leaves", 0.4, (1.7, 1.3, 1.7), "crown", "leaves"),)))):
        p = Scene(90 + seed)
        top = p.add(name.capitalize(), **({"Collider": stem} if name != "bush" else {}))
        for x in parts:
            part(p, *x, top)
        p.save(f"prefabs/{name}.prefab", prefab=True)


def third_person():
    begin("third_person", "Third Person", "Animated character with an orbit camera on rolling hills.", ("ground", "soil", "rock", "wall", "block", "accent", "crate", "bark", "leaves", "needles"),
          {"third_person": "player", "platform": "platform"})

    def height(x, z):
        away = min(1, max(0, (math.hypot(x, z) - 17) / 14))
        rim = min(1, max(0, (max(abs(x), abs(z)) - 48) / 12))
        return away * away * (3 - 2 * away) * (1.4 + 1.5 * math.sin(x * 0.17 + 0.6) * math.cos(z * 0.14) + 0.7 * math.sin(x * 0.31 + z * 0.23)) + 9 * rim * rim
    terrain("terrain/hills.terrain", 128, 1.0, height)
    s = Scene(21, **DAY)
    sun(s)
    s.add("Main Camera", (0, 2.4, 13.5), (-10, 0, 0), Camera={"fov": 62})
    s.add("Terrain", Terrain={"file": "terrain/hills.terrain", "ground": mat("ground"), "soil": mat("soil"), "rock": mat("rock"), "top": mat("rock")})
    write("models/character.anim", CHARACTER)
    player(s, "player", (0, 0.1, 9), graph="models/character.anim")
    course = s.group("Course")
    for i in range(6):
        s.block("Step", (-6, 0.15 + i * 0.3, 1 - i * 0.9), (3, 0.3 + i * 0.6, 0.9), mat("wall"), course)
    s.block("Landing", (-6, 1.65, -7.4), (3, 3.3, 5), mat("wall"), course)
    s.block("Ramp", (5.5, 1.05, -1.2), (3, 0.3, 7.6), mat("block"), course, (18, 0, 0))
    s.block("Ledge", (5.5, 1.1, -7), (3, 2.3, 4.4), mat("wall"), course)
    s.block("Lift", (-1.6, 0.2, -7.4), (3, 0.3, 3), mat("accent"), course, body={"type": "Kinematic"}, Script=script("platform", travel=[0, 3, 0], seconds=6))
    s.block("Bridge", (2.4, 3.2, -7.4), (3.6, 0.2, 2), mat("block"), course)
    s.add("Arch", (0, 2.2, 1.5), (90, 0, 0), (5.4, 5.4, 5.4), MeshRenderer={"mesh": "builtin:torus", "material": mat("accent")}, Collider=MESH)
    crates = s.group("Crates")
    for i, (x, y, z) in enumerate(((10, .4, 4), (10.9, .4, 4.2), (10.4, 1.2, 4.1), (11.6, .4, 5.4), (-11, .4, 5), (-11.2, 1.2, 5))):
        s.block("Crate", (x, y, z), (.8, .8, .8), mat("crate"), crates, (0, i * 13, 0), body={"mass": 14})
    plants()
    s.add("Trees", (0, 0, 0), Scatter={"thing": "prefabs/tree.prefab", "radius": 62, "clearing": 24, "spacing": 6, "coverage": 0.4, "clumps": 0.7, "layer": "Ground", "maxSlope": 24})
    s.add("Pines", (0, 0, 0), Scatter={"thing": "prefabs/pine.prefab", "radius": 88, "clearing": 40, "spacing": 5.5, "coverage": 0.45, "clumps": 0.6, "maxSlope": 40, "seed": 3})
    s.add("Bushes", (0, 0, 0), Scatter={"thing": "prefabs/bush.prefab", "radius": 60, "clearing": 17, "spacing": 4, "coverage": 0.25, "clumps": 0.8, "layer": "Ground", "seed": 5})
    s.add("Rocks", (0, 0, 0), Scatter={"thing": "builtin:rock", "material": mat("rock"), "radius": 60, "clearing": 19, "spacing": 6, "coverage": 0.2, "clumps": 0.3, "minScale": 0.4, "maxScale": 2.2, "followGround": 1, "sink": 0.1, "maxSlope": 60, "seed": 7})
    s.save("scenes/main.scene")


def first_person():
    begin("first_person", "First Person", "Walk, look, pick up and throw things in a lit building.", ("floor", "wall", "block", "accent", "crate", "glow"), {"first_person": "player", "platform": "platform"}, character=False)
    s = Scene(22, **DUSK)
    sun(s, -30, 60, 0.35, (0.6, 0.72, 1.0))
    s.add("Main Camera", (0, 1.62, 9), Camera={"fov": 75, "near": 0.05})
    player(s, "player", (0, 0.05, 9), body=False)
    s.block("Floor", (0, -0.25, 0), (28, 0.5, 28), mat("floor"))
    walls = s.group("Building")
    for name, p, size in (("North", (0, 2.2, -14), (28, 4.4, 0.4)), ("South", (0, 2.2, 14), (28, 4.4, 0.4)), ("West", (-14, 2.2, 0), (0.4, 4.4, 28)), ("East", (14, 2.2, 0), (0.4, 4.4, 28)),
                          ("Divider left", (-8.5, 2.2, 2), (11, 4.4, 0.4)), ("Divider right", (8.5, 2.2, 2), (11, 4.4, 0.4)), ("Lintel", (0, 3.7, 2), (6, 1.4, 0.4)), ("Room wall", (3, 2.2, -5), (0.4, 4.4, 9))):
        s.block(name, p, size, mat("wall"), walls)
    for x in (-9, -3, 9):
        for z in (-9.5, -3):
            s.block("Pillar", (x, 2.2, z), (0.7, 4.4, 0.7), mat("block"), walls)
    lamps = s.group("Lamps")
    for x, z, color in ((0, 9, [1, 0.72, 0.42]), (-6, -6, [1, 0.6, 0.3]), (8, -6, [0.4, 0.7, 1.0])):
        lamp = s.add("Lamp", (x, 3.6, z), parent=lamps, Light={"type": "Point", "color": color, "intensity": 26, "range": 13})
        s.add("Bulb", (0, 0.2, 0), scale=(0.3, 0.3, 0.3), parent=lamp, MeshRenderer={"mesh": "builtin:sphere", "material": mat("glow"), "castShadows": False})
    s.add("Spot", (-11.5, 4, 8), (-55, -90, 0), Light={"type": "Spot", "color": [1, 0.5, 0.15], "intensity": 90, "range": 14, "outerAngle": 30, "innerAngle": 20})
    loose = s.group("Loose things")
    r = random.Random(3)
    for level in range(4):
        for i in range(4 - level):
            s.block("Crate", (-7.5 + i * 0.75 + level * 0.37, 0.35 + level * 0.7, -10), (0.7, 0.7, 0.7), mat("crate"), loose, body={"mass": 8})
    for i in range(8):
        shape = ("sphere", "cube", "capsule")[i % 3]
        k = 0.35 + 0.2 * r.random()
        s.add(shape.capitalize(), (r.uniform(-4, 4), 0.6, r.uniform(4, 7.5)), (0, r.random() * 360, 0), (k, k, k), loose, MeshRenderer=mesh(shape, ("accent", "block", "crate")[i % 3]),
              Collider={"shape": shape.capitalize() if shape != "cube" else "Box"}, RigidBody={"mass": 3, "restitution": 0.35 if shape == "sphere" else 0.05})
    s.save("scenes/main.scene")


def top_down():
    begin("top_down", "Top Down", "Collect the orbs before time runs out. A small complete game loop.", ("floor", "wall", "block", "accent", "glow"), {"top_down": "player", "orb": "orb"})
    s = Scene(23, **DAY)
    sun(s, -58, 30, 3.0)
    s.add("Main Camera", (0, 11, 13), (-58, 0, 0), Camera={"fov": 52})
    player(s, "player", (0, 0.05, 6))
    s.block("Floor", (0, -0.25, 0), (36, 0.5, 36), mat("floor"))
    walls = s.group("Walls")
    for p, size in (((0, 0.8, -18), (36.6, 1.6, 0.6)), ((0, 0.8, 18), (36.6, 1.6, 0.6)), ((-18, 0.8, 0), (0.6, 1.6, 36.6)), ((18, 0.8, 0), (0.6, 1.6, 36.6))):
        s.block("Border", p, size, mat("wall"), walls)
    r = random.Random(11)
    taken = [(0, 6)]

    def spot(gap):
        while True:
            x, z = r.uniform(-15.5, 15.5), r.uniform(-15.5, 15.5)
            if all(math.hypot(x - a, z - b) > gap for a, b in taken):
                taken.append((x, z))
                return x, z
    for i in range(22):
        x, z = spot(3.4)
        h = r.choice((1, 1.6, 2.4))
        s.block("Block", (x, h / 2, z), (r.uniform(1, 2.6), h, r.uniform(1, 2.6)), mat(("block", "wall", "accent")[i % 7 % 3]), walls, (0, r.choice((0, 0, 45, 20)), 0))
    orbs = s.group("Orbs")
    for _ in range(16):
        x, z = spot(2.1)
        s.add("Orb", (x, 0.8, z), scale=(0.45, 0.45, 0.45), parent=orbs, MeshRenderer={"mesh": "builtin:sphere", "material": mat("glow"), "castShadows": False},
              Collider={"shape": "Sphere", "radius": 1.0, "trigger": True}, Light={"type": "Point", "color": [1, 0.6, 0.2], "intensity": 3, "range": 3.5, "castShadows": False}, Script=script("orb"))
    s.save("scenes/main.scene")


if __name__ == "__main__":
    third_person()
    first_person()
    top_down()
    print("wrote", sum(1 for p in OUT.rglob("*") if p.is_file()), "files to", OUT)
