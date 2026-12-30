#!/usr/bin/env python3
"""Builds the project templates offered by the editor. The output is committed:
    python3 tools/make_templates.py
"""
import json
import math
import random
import shutil
import struct
from pathlib import Path

import make_character
import make_samples
from make_samples import Scene, mat, mesh, quat, script, write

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
    music = {}
    if make_samples.ROOT.exists():
        music = {f: f.read_bytes() for f in make_samples.ROOT.rglob("*.ogg")}  # Made by make_music.py.
        shutil.rmtree(make_samples.ROOT)
    write("project.json", {"name": title, "startScene": "scenes/main.scene", "about": about})
    for file, data in music.items():
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_bytes(data)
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


def player(s, name, position, yaw=0, body=True, graph=None, together=False, **properties):
    several = {"Player": {}} if together else {}  # Others can join the game.
    root = s.add("Player", position, (0, yaw, 0), CharacterController={"radius": 0.32, "height": 1.8}, Script=script(name, **properties), **several)
    if body:
        part = s.add("Body", parent=root, Animator={"rig": "models/character.glb", "clip": "Idle", **({"graph": graph} if graph else {})}, Limbs={})
        for i in range(4):
            s.add(f"Body {i + 1}", parent=part, MeshRenderer={"mesh": f"models/character.glb#mesh0.{i}", "material": f"models/character.glb#material{i}"})
    return root


def terrain(path, cells, cell, height, paint=None):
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
            soil, top = paint((x - cells / 2) * cell, (z - cells / 2) * cell, at(x, z), soil) if paint else (soil, 0)
            w = [0, int(soil * 200), int(rock * 255), 0]
            w[3] = min(int(top * 255), 255 - w[2])
            w[1] = min(w[1], 255 - w[2] - w[3])
            w[0] = 255 - w[1] - w[2] - w[3]
            weights.append(w[0] | w[1] << 8 | w[2] << 16 | w[3] << 24)
    target = make_samples.ROOT / path
    target.parent.mkdir(exist_ok=True)
    target.write_bytes(b"OTR1" + struct.pack("<if", cells, cell) + struct.pack(f"<{len(h)}f", *h) + struct.pack(f"<{len(weights)}I", *weights))


def plants():
    """The same trees as Create, Scattered trees makes in the editor."""
    def part(p, name, y, size, shape, material, top):
        p.add(name, (0, y, 0), scale=size, parent=top, MeshRenderer={"mesh": f"builtin:{shape}", "material": mat(material), **({} if shape == "trunk" else {"clearView": 2.6})})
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
    player(s, "player", (0, 0.1, 9), graph="models/character.anim", together=True)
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
    player(s, "player", (0, 0.05, 6), together=True)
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


# --- Beacon Island: a small complete game ---

SITES = {"Ruin": (-16, 27), "Grove": (30, 13), "Islet": (70, -12), "Cliff": (-36, -9), "Fort": (8, -38)}
HILL = (0, -6)
PATHS = (((2, 46), (0, 30), (-16, 27)), ((0, 30), (10, 18), (30, 13), (46, -4)), ((10, 18), (5, 6), (0, -1)), ((0, 30), (-14, 10), (-26, -4), (-36, -9)), ((5, 6), (17, -10), (15, -28), (8, -38)))


def smooth(t):
    t = min(1, max(0, t))
    return t * t * (3 - 2 * t)


def island_base(x, z):
    d = math.hypot(x, z) * (1 + 0.07 * math.sin(3 * math.atan2(z, x) + 1))
    main = -5.5 + 7.6 * smooth((66 - d) / 28)
    main += smooth((44 - d) / 20) * (0.5 * math.sin(x * 0.19 + 1) * math.cos(z * 0.16) + 0.25 * math.sin(x * 0.4 + z * 0.33))
    main += 9 * math.exp(-((x - HILL[0]) ** 2 + (z - HILL[1]) ** 2) / (2 * 13 ** 2))
    main += 5 * smooth((15 - math.hypot(x + 36, z + 9)) / (12 if x > -36 else 6))
    islet = -5.5 + 7.8 * smooth((20 - math.hypot(x - 70, z + 12)) / 14)
    return max(main, islet)


def island_height(x, z):
    h = island_base(x, z)
    for (a, b), reach in [(s, 7) for s in SITES.values()] + [(HILL, 8)]:
        d = math.hypot(x - a, z - b)
        if d < reach:
            level = island_base(a, b) - (0.6 if (a, b) == HILL else 0)
            h += (level - h) * smooth((reach - d) / 3.5)
    return h


def off_path(x, z):
    best = 1e9
    for line in PATHS:
        for (ax, az), (bx, bz) in zip(line, line[1:]):
            t = min(1, max(0, ((x - ax) * (bx - ax) + (z - az) * (bz - az)) / ((bx - ax) ** 2 + (bz - az) ** 2)))
            best = min(best, math.hypot(x - ax - t * (bx - ax), z - az - t * (bz - az)))
    return best


def facing(eye, target):
    """Degrees that make a camera at eye look at target."""
    x, y, z = (target[i] - eye[i] for i in range(3))
    return math.degrees(math.atan2(y, math.hypot(x, z))), math.degrees(math.atan2(-x, -z)), 0


def instance(s, prefab, top, position, yaw=0, parent=None, name=None, script_values=None):
    """A linked copy of a prefab. top is the id of the first entity in its file."""
    uid = f"{s.random.getrandbits(64) | 1:016x}"
    change = {"components": {"Transform": {"position": [round(v, 4) for v in position], "rotation": [round(v, 6) for v in quat(0, yaw)]}}}
    if script_values:
        change["components"]["Script"] = {"properties": script_values}
    if name:
        change["name"] = name
    s.entities.append({"id": uid, **({"parent": parent} if parent else {}), "prefab": f"prefabs/{prefab}.prefab", "changes": {top: change}})
    return uid


def keys(*rows, ease=None):
    return [{"t": t, "v": v, **({"ease": ease} if ease else {})} for t, v in rows]


def island():
    begin("island", "Beacon Island", "A small complete game: menus, cutscenes, guards, swimming, saved best time.", ("ground", "soil", "rock", "wall", "crate", "bark", "leaves", "needles", "accent"),
          {f"island_{n}": n for n in ("game", "player", "guard", "beacon")})
    write("project.json", {"name": "Beacon Island", "startScene": "scenes/main.scene", "about": "A small complete game: menus, cutscenes, guards, swimming, saved best time.",
                           "input": {"jump": ["Space", "pad a"], "run": ["Left Shift", "pad lb"], "use": ["E", "pad x"], "push": ["F", "mouse 1", "pad b"], "menu": ["Escape", "pad start"]}})
    write(mat("sand"), {"baseColor": [0.72, 0.6, 0.42, 1], "roughness": 0.95, "uvScale": 0.5, "normalStrength": 0.5, **NOISE})
    write(mat("wood"), {"baseColor": [0.42, 0.3, 0.2, 1], "roughness": 0.85, "uvScale": 0.7, "normalStrength": 0.6, **NOISE})
    write(mat("iron"), {"baseColor": [0.2, 0.19, 0.19, 1], "metallic": 0.8, "roughness": 0.5, "albedoMap": "builtin:noise"})
    write(mat("print"), {"baseColor": [0.3, 0.23, 0.15, 0.55], "roughness": 1, "albedoMap": "builtin:splat", "transparent": True})
    write(mat("guard_shell"), {"baseColor": [0.32, 0.07, 0.05, 1], "roughness": 0.4})
    write(mat("guard_visor"), {"baseColor": [0.1, 0.02, 0.01, 1], "roughness": 0.15, "emissive": [1, 0.2, 0.05], "emissiveStrength": 5})
    for name, sound in {
            "step": {"wave": "sine", "seconds": 0.09, "frequency": 95, "slide": -1.5, "noise": 0.8, "decay": 7, "lowpass": 0.2, "gain": 0.5},
            "splash": {"wave": "sine", "seconds": 0.7, "frequency": 160, "slide": -1, "noise": 0.95, "decay": 5, "lowpass": 0.35, "gain": 0.6},
            "swing": {"wave": "sine", "seconds": 0.2, "frequency": 200, "slide": 1, "noise": 0.9, "attack": 0.05, "decay": 6, "lowpass": 0.25, "gain": 0.5},
            "thud": {"wave": "sine", "seconds": 0.3, "frequency": 90, "slide": -1.5, "noise": 0.4, "decay": 6, "lowpass": 0.25, "drive": 3, "gain": 0.7},
            "alert": {"wave": "square", "seconds": 0.35, "frequency": 320, "slide": 0.8, "decay": 3, "lowpass": 0.3, "gain": 0.35},
            "ignite": {"wave": "sine", "seconds": 1.4, "frequency": 70, "slide": 0.6, "noise": 0.85, "attack": 0.08, "decay": 3, "lowpass": 0.22, "drive": 2, "gain": 0.8},
            "fire": {"wave": "sine", "seconds": 2, "frequency": 50, "noise": 0.9, "decay": 0, "lowpass": 0.06, "vibrato": 0.2, "vibratoRate": 6, "gain": 0.5},
            "sea": {"wave": "sine", "seconds": 6, "frequency": 40, "noise": 0.97, "attack": 2, "decay": 0.5, "lowpass": 0.05, "gain": 0.6}}.items():
        write(f"sounds/{name}.sfx", sound)

    graph = json.loads(json.dumps(CHARACTER))
    graph["parameters"] += [{"name": "push", "trigger": True}, {"name": "swimming", "value": 0}]
    body = graph["layers"][0]
    body["states"] += [state("Push", 520, 240, "Push", loop=False), state("Swim", 280, 300, "Swim")]
    body["transitions"] = [{"to": "Swim", "fade": 0.35, "when": [when("swimming")]}, {"to": "Push", "fade": 0.05, "when": [when("push")]}] + body["transitions"] + [
        {"from": "Push", "to": "Idle", "fade": 0.18, "after": 0.85}, {"from": "Swim", "to": "Idle", "fade": 0.3, "when": [when("swimming", "off")]}]
    write("models/character.anim", graph)

    def paint(x, z, h, soil):
        sand = smooth((1.35 - h) / 0.5)
        near = min(math.hypot(x - a, z - b) for a, b in list(SITES.values()) + [HILL])
        worn = max(smooth((2.1 - off_path(x, z)) / 1.1), smooth((6.5 - near) / 2))
        return max(soil * 0.5, worn), sand
    terrain("terrain/island.terrain", 192, 1.0, island_height, paint)

    flame = {"emitting": False, "rate": 90, "lifetime": 0.8, "speed": 1.6, "spread": 16, "radius": 0.28, "gravity": 1.5, "sizeStart": 0.42, "sizeEnd": 0.06, "colorStart": [1, 0.55, 0.14, 0.9], "colorEnd": [0.9, 0.12, 0.02, 0], "glow": 7}
    p = Scene(70)
    beacon = p.add("Beacon", Script=script("beacon"))
    p.block("Foot", (0, 0.15, 0), (1.5, 0.3, 1.5), mat("wall"), beacon)
    p.add("Stem", (0, 0.65, 0), scale=(0.6, 0.8, 0.6), parent=beacon, MeshRenderer={"mesh": "builtin:cylinder", "material": mat("wall")}, Collider={"shape": "Box"})
    p.add("Bowl", (0, 1.12, 0), scale=(1.15, 0.24, 1.15), parent=beacon, MeshRenderer={"mesh": "builtin:cylinder", "material": mat("iron")}, Collider={"shape": "Box"})
    p.add("Flame", (0, 1.3, 0), parent=beacon, ParticleEmitter=flame, Light={"type": "Point", "color": [1, 0.5, 0.16], "intensity": 0, "range": 16})
    p.save("prefabs/beacon.prefab", prefab=True)

    p = Scene(71)
    guard = p.add("Guard", CharacterController={"radius": 0.32, "height": 1.8}, NavAgent={"speed": 1.5, "radius": 0.4, "acceleration": 12}, Script=script("guard"))
    part = p.add("Body", parent=guard, Animator={"rig": "models/character.glb", "clip": "Idle", "graph": "models/character.anim"}, Limbs={"lookAt": "Player"})
    for i, material in enumerate(("models/character.glb#material0", mat("guard_shell"), mat("iron"), mat("guard_visor"))):
        p.add(f"Body {i + 1}", parent=part, MeshRenderer={"mesh": f"models/character.glb#mesh0.{i}", "material": material})
    p.save("prefabs/guard.prefab", prefab=True)

    s = Scene(72, skyTop=[0.09, 0.16, 0.36], skyHorizon=[0.8, 0.54, 0.38], ground=[0.2, 0.18, 0.17], skyIntensity=0.95, ambient=1.3, fogColor=[0.5, 0.45, 0.47], fogDensity=0.003, fogHeight=0.04, fogLight=1.2, exposure=1.45, eyeAdaptation=0.3, bloom=0.07, saturation=1.0)
    sun(s, -13, 118, 3.0, (1.0, 0.74, 0.5))
    s.add("Main Camera", (2, 4, 52), (-8, 0, 0), Camera={"fov": 62, "motionBlur": 0.3})
    s.add("Terrain", Terrain={"file": "terrain/island.terrain", "ground": mat("ground"), "soil": mat("soil"), "rock": mat("rock"), "top": mat("sand")})
    s.add("Sea", (0, 0, 0), Water={"width": 1600, "length": 1600, "color": [0.12, 0.4, 0.42], "clarity": 5, "waveHeight": 0.28, "waveLength": 11, "waveDirection": 70, "foam": 1.2})
    s.add("Navigation", (0, 6, 0), NavArea={"size": [112, 22, 112], "maxWater": 0.4, "agentRadius": 0.35})
    player(s, "player", (2, island_height(2, 44) + 0.1, 44), graph="models/character.anim")

    def on_ground(x, z, up=0.0):
        return x, island_height(x, z) + up, z
    beacons = s.group("Beacons")
    for name, (x, z) in SITES.items():
        instance(s, "beacon", beacon, on_ground(x, z), facing((x, 0, z), (0, 0, 0) if name != "Islet" else (60, 0, -10))[1], beacons, name)

    guards = s.group("Guards")
    for x, z in ((-11, 31), (34, 8), (-30, -5), (2, -34), (14, -33)):
        instance(s, "guard", guard, on_ground(x, z, 0.05), s.random.random() * 360, guards)

    ruins = s.group("Ruins")
    r = random.Random(5)

    def column(x, z, high):
        y = island_height(x, z)
        part = s.add("Column", (x, y - 0.3, z), (0, r.random() * 90, 0), parent=ruins)
        s.add("Shaft", (0, high / 2, 0), scale=(0.7, high, 0.7), parent=part, MeshRenderer={"mesh": "builtin:cylinder", "material": mat("wall")}, Collider={"shape": "Capsule", "radius": 0.5, "height": 1})
        s.block("Plinth", (0, 0.3, 0), (1.05, 0.5, 1.05), mat("wall"), part)
        if high > 3:
            s.block("Capital", (0, high, 0), (1.0, 0.3, 1.0), mat("wall"), part)
    for name in ("Ruin", "Cliff", "Islet"):
        x, z = SITES[name]
        for i in range(7):
            a = i / 7 * math.tau + 0.4
            if name != "Ruin" and i % 2:
                continue
            column(x + 5 * math.cos(a), z + 5 * math.sin(a), r.choice((1.2, 2.1, 3.6, 3.6)))
    s.add("Fallen column", on_ground(-11.5, 24, 0.3), (90, 35, 0), (0.7, 3.4, 0.7), ruins, MeshRenderer={"mesh": "builtin:cylinder", "material": mat("wall")}, Collider=MESH)
    fx, fz = SITES["Fort"]
    ground = island_height(fx, fz)
    for name, dx, dz, w, d, h in (("Back wall", 0, -7, 14.8, 0.8, 3.6), ("West wall", -7, 0, 0.8, 14, 3.0), ("East wall", 7, -1.5, 0.8, 11, 3.0), ("Gate left", -4.7, 7, 5.4, 0.8, 3.2), ("Gate right", 4.7, 7, 5.4, 0.8, 2.0)):
        s.block(name, (fx + dx, ground + h / 2 - 1, fz + dz), (w, h + 2, d), mat("wall"), ruins)
    for dx, dz in ((-7, -7), (7, -7), (-7, 7), (7, 7)):
        s.block("Corner", (fx + dx, ground + 1.2, fz + dz), (1.8, 6.4, 1.8), mat("wall"), ruins)
    s.block("Cover", (fx - 3, ground + 0.6, fz + 3), (2.4, 1.3, 0.7), mat("wall"), ruins, (0, 25, 0))
    s.block("Cover", (fx + 3.4, ground + 0.6, fz - 2), (2.0, 1.3, 0.7), mat("wall"), ruins, (0, -60, 0))

    tower = s.add("Tower", on_ground(*HILL))
    high = 7.5
    for name, y, wide, tall, material in (("Step", 0.2, 6.4, 0.6, "wall"), ("Shaft", high / 2, 3.2, high, "wall"), ("Crown", high, 4.4, 0.5, "wall"), ("Bowl", high + 0.6, 2.8, 0.7, "iron")):
        s.add(name, (0, y, 0), scale=(wide, tall, wide), parent=tower, MeshRenderer={"mesh": "builtin:cylinder", "material": mat(material)}, Collider=MESH)
    great = s.add("Great flame", (0, high + 1, 0), parent=tower, ParticleEmitter={**flame, "rate": 260, "speed": 4, "radius": 0.8, "lifetime": 1.2, "sizeStart": 1.2, "sizeEnd": 0.2, "glow": 9}, Light={"type": "Point", "color": [1, 0.5, 0.16], "intensity": 0, "range": 60})

    pier = s.group("Pier")
    for i in range(9):
        s.block("Plank", (6.5, 0.62, 45.5 + i * 1.25), (2.6, 0.12, 1.12), mat("wood"), pier, (0, r.uniform(-2, 2), 0))
        if i % 2 == 0:
            for side in (-1.25, 1.25):
                s.add("Post", (6.5 + side, -0.8, 45.5 + i * 1.25), scale=(0.22, 3.6, 0.22), parent=pier, MeshRenderer={"mesh": "builtin:cylinder", "material": mat("wood")}, Collider={"shape": "Box"})
    loose = s.group("Loose things")
    for x, z, up in ((4.2, 43, .4), (4.9, 42.3, .4), (4.5, 42.7, 1.2), (52, -3, 3), (56, -9, 3), (55, -5, 3), (12, 54, 2.5), (-2, 53, 2.5), (-19, 23, .4), (5, -41, .4), (5.8, -41.3, .4)):
        s.block("Crate", (x, max(0, island_height(x, z)) + up, z), (.8, .8, .8), mat("crate"), loose, (0, r.random() * 90, 0), body={"mass": 14})

    plants()
    s.add("Trees", (0, 0, 0), Scatter={"thing": "prefabs/tree.prefab", "radius": 46, "clearing": 9, "spacing": 6, "coverage": 0.42, "clumps": 0.6, "layer": "Ground", "maxSlope": 24})
    s.add("Pines", (0, 0, 0), Scatter={"thing": "prefabs/pine.prefab", "radius": 50, "clearing": 11, "spacing": 5.6, "coverage": 0.36, "clumps": 0.7, "layer": "Ground", "maxSlope": 34, "seed": 3})
    s.add("Bushes", (0, 0, 0), Scatter={"thing": "prefabs/bush.prefab", "radius": 52, "clearing": 9, "spacing": 3.4, "coverage": 0.3, "clumps": 0.7, "layer": "Ground", "seed": 5})
    s.add("Rocks", (0, 0, 0), Scatter={"thing": "builtin:rock", "material": mat("rock"), "radius": 90, "clearing": 48, "spacing": 5, "coverage": 0.22, "clumps": 0.4, "minScale": 0.4, "maxScale": 2.6, "followGround": 1, "sink": 0.15, "maxSlope": 60, "seed": 7, "underwater": True})
    s.add("Sea sound", (0, 1, 48), AudioSource={"clip": "sounds/sea.sfx", "loop": True, "volume": 0.5, "range": 90, "group": "Ambience"})

    # The three sequences and their cameras.
    cameras = s.group("Cameras")
    top = island_height(*HILL) + high

    def camera(name, eye, target, **more):
        return s.add(name, eye, facing(eye, target), parent=cameras, Camera={"fov": 50, "primary": False, **more})

    def shot(t, uid=None, name=None, blend=0):
        return {"t": t, **({"id": uid, "name": name} if uid else {}), **({"blend": blend} if blend else {})}

    def path(uid, name, rows, ease=None):
        """rows: time, eye, target."""
        common = {"kind": "value", "id": uid, "name": name, "component": "Transform"}
        return [{**common, "field": "position", "keys": keys(*((t, list(eye)) for t, eye, _ in rows), ease=ease)},
                {**common, "field": "rotation", "keys": keys(*((t, quat(*facing(eye, target))) for t, eye, target in rows), ease=ease)}]
    around = camera("Title camera", (0, 22, 82), (0, 4, 0))
    rows = [(i * 4, (math.sin(i / 16 * math.tau + 0.5) * 78, 17 + 5 * math.sin(i / 16 * math.tau), math.cos(i / 16 * math.tau + 0.5) * 78), (0, 5, 0)) for i in range(17)]
    s.add("Title", Sequence={"length": 64, "loop": True, "tracks": [{"kind": "camera", "keys": [shot(0, around, "Title camera")]}, *path(around, "Title camera", rows, "linear")]})

    sea, shore = camera("Sea camera", (40, 3, 84), (0, 8, 0)), camera("Shore camera", (8, 2, 40), (2, 1.6, 44), focus=7.2, focusBlur=0.9)
    y = island_height(2, 44)
    s.add("Game", Script=script("game"), Sequence={"length": 10, "tracks": [
        {"kind": "camera", "keys": [shot(0, sea, "Sea camera"), shot(4.5, shore, "Shore camera"), shot(8, blend=2)]},
        *path(sea, "Sea camera", [(0, (46, 2.2, 86), (0, 9, 0)), (4.6, (24, 7, 74), (0, 9, 0))]),
        *path(shore, "Shore camera", [(4.5, (-3.5, y + 0.7, 40), (2, y + 1.3, 44)), (8.5, (-2, y + 1.7, 47.5), (2, y + 1.4, 44))]),
        {"kind": "text", "keys": [{"t": 0.6, "v": "The keepers left, and the fires went out.", "length": 3.4}, {"t": 4.8, "v": "Nobody has come home by sea since.", "length": 2.8}]}]})

    end = camera("Tower camera", (20, top + 2, 20), (0, top, HILL[1]))
    circle = [(i * 1.5, (HILL[0] + math.sin(0.6 + i * 0.16) * (15 + i * 2.2), top - 4 + i * 1.5, HILL[1] + math.cos(0.6 + i * 0.16) * (15 + i * 2.2)), (HILL[0], top - 0.5 + i * 0.1, HILL[1])) for i in range(8)]
    lamp = {"kind": "value", "id": great, "name": "Great flame"}
    s.add("Finale", Sequence={"length": 10.5, "tracks": [
        {"kind": "camera", "keys": [shot(0, end, "Tower camera", 1.2)]}, *path(end, "Tower camera", circle),
        {**lamp, "component": "ParticleEmitter", "field": "emitting", "keys": keys((0, False), (2, True))},
        {**lamp, "component": "Light", "field": "intensity", "keys": keys((0, 0.0), (2, 0.0), (2.6, 1500.0), (4, 900.0))},
        {"kind": "sound", "keys": [{"t": 2, "v": "sounds/ignite.sfx", "volume": 1}]},
        {"kind": "text", "keys": [{"t": 3.2, "v": "Far out, a sail turns towards the light.", "length": 5}]}]})
    s.save("scenes/main.scene")


if __name__ == "__main__":
    island()
    third_person()
    first_person()
    top_down()
    print("wrote", sum(1 for p in OUT.rglob("*") if p.is_file()), "files to", OUT)
