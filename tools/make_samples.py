#!/usr/bin/env python3
"""Builds the sample project's scenes, prefabs, materials and sounds.

The output is committed, so this only has to run after editing the layouts below:
    python3 tools/make_samples.py
"""
import json
import math
import random
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent / "projects" / "samples"


def quat(pitch=0.0, yaw=0.0, roll=0.0):
    """Degrees, applied as yaw * pitch * roll. Matches fromEuler() in engine/core/Math.h."""
    x, y, z = (math.radians(a) / 2 for a in (pitch, yaw, roll))
    sx, cx, sy, cy, sz, cz = math.sin(x), math.cos(x), math.sin(y), math.cos(y), math.sin(z), math.cos(z)
    return [cy * sx * cz + sy * cx * sz, sy * cx * cz - cy * sx * sz, cy * cx * sz - sy * sx * cz, cy * cx * cz + sy * sx * sz]


class Scene:
    def __init__(self, seed, **environment):
        self.entities = []
        self.environment = environment
        self.random = random.Random(seed)

    def add(self, name, position=(0, 0, 0), rotation=(0, 0, 0), scale=(1, 1, 1), parent=None, active=True, **components):
        uid = f"{self.random.getrandbits(64) | 1:016x}"
        entity = {"id": uid, "name": name}
        if parent:
            entity["parent"] = parent
        if not active:
            entity["active"] = False
        entity["components"] = {"Transform": {
            "position": [round(v, 4) for v in position],
            "rotation": [round(v, 6) for v in quat(*rotation)],
            "scale": [round(v, 4) for v in scale]}, **components}
        self.entities.append(entity)
        return uid

    def group(self, name, parent=None):
        return self.add(name, parent=parent)

    def block(self, name, position, size, material, parent=None, rotation=(0, 0, 0), body=None, mesh="builtin:cube", solid=True, **more):
        parts = {"MeshRenderer": {"mesh": mesh, "material": material}}
        if solid:
            parts["Collider"] = {"shape": "Box"}
        if body:
            parts["RigidBody"] = body
        parts.update(more)
        return self.add(name, position, rotation, size, parent, **parts)

    def light(self, name, position, color, intensity, reach, parent=None, shadows=True, **more):
        return self.add(name, position, parent=parent, Light={"type": "Point", "color": color, "intensity": intensity, "range": reach, **({} if shadows else {"castShadows": False})}, **more)

    def save(self, path, prefab=False):
        document = {"version": 1}
        if not prefab:
            document["environment"] = self.environment
        document["entities"] = self.entities
        write(path, document)


def write(path, document):
    target = ROOT / path
    target.parent.mkdir(parents=True, exist_ok=True)
    text = json.dumps(document, indent=1)
    target.write_text(text + "\n")


def mesh(shape, material, **more):
    return {"mesh": f"builtin:{shape}", "material": material if material.startswith("builtin") else f"materials/{material}.mat", **more}


def mat(name):
    return f"materials/{name}.mat"


def script(name, **properties):
    return {"file": f"scripts/{name}.lua", "properties": properties}


ORANGE, TEAL, RED = [1.0, 0.45, 0.08], [0.1, 0.75, 0.9], [1.0, 0.12, 0.06]


def materials():
    noise = {"albedoMap": "builtin:noise", "normalMap": "builtin:bumps", "worldUv": True}
    table = {
        "concrete": {"baseColor": [0.66, 0.66, 0.67, 1], "roughness": 0.88, "uvScale": 0.22, "normalStrength": 0.4, **noise},
        "asphalt": {"baseColor": [0.42, 0.43, 0.46, 1], "roughness": 0.78, "uvScale": 0.3, "normalStrength": 0.35, **noise},
        "bricks": {"baseColor": [0.72, 0.42, 0.32, 1], "roughness": 0.9, "albedoMap": "builtin:bricks", "normalMap": "builtin:bricks_normal", "uvScale": 0.4, "worldUv": True},
        "steel": {"baseColor": [0.56, 0.58, 0.62, 1], "metallic": 1.0, "roughness": 0.36, "normalMap": "builtin:bumps", "normalStrength": 0.25, "worldUv": True, "uvScale": 0.5},
        "dark_steel": {"baseColor": [0.16, 0.17, 0.2, 1], "metallic": 0.9, "roughness": 0.42},
        "crate": {"baseColor": [0.72, 0.5, 0.28, 1], "roughness": 0.8, "albedoMap": "builtin:noise", "normalMap": "builtin:bumps", "normalStrength": 0.8},
        "barrel": {"baseColor": [0.96, 0.47, 0.08, 1], "roughness": 0.42, "metallic": 0.15},
        "armor": {"baseColor": [0.9, 0.9, 0.92, 1], "roughness": 0.35},
        "suit": {"baseColor": [0.13, 0.14, 0.17, 1], "roughness": 0.7},
        "drone": {"baseColor": [0.2, 0.21, 0.25, 1], "roughness": 0.35, "metallic": 0.8},
        "orange": {"baseColor": [1.0, 0.55, 0.08, 1], "roughness": 0.45, "normalMap": "builtin:bumps", "normalStrength": 0.8, "uvScale": 3},
        "leaf": {"baseColor": [0.18, 0.5, 0.12, 1], "roughness": 0.55},
        "floor_tiles": {"baseColor": [0.62, 0.62, 0.66, 1], "roughness": 0.35, "albedoMap": "builtin:grid", "worldUv": True, "uvScale": 0.25},
        "glass": {"baseColor": [0.55, 0.8, 0.9, 0.22], "roughness": 0.05, "transparent": True},
        "gold": {"baseColor": [1.0, 0.78, 0.34, 1], "metallic": 1.0, "roughness": 0.22},
        "paint_white": {"baseColor": [0.92, 0.92, 0.9, 1], "roughness": 0.5},
        "paint_blue": {"baseColor": [0.12, 0.36, 0.75, 1], "roughness": 0.4},
        "paint_teal": {"baseColor": [0.08, 0.55, 0.55, 1], "roughness": 0.4},
        "glow_orange": {"baseColor": [1.0, 0.5, 0.1, 1], "emissive": ORANGE, "emissiveStrength": 9},
        "glow_teal": {"baseColor": [0.3, 0.9, 1.0, 1], "emissive": TEAL, "emissiveStrength": 7},
        "glow_red": {"baseColor": [1.0, 0.2, 0.1, 1], "emissive": RED, "emissiveStrength": 14},
        "glow_white": {"baseColor": [1, 1, 1, 1], "emissive": [1.0, 0.86, 0.68], "emissiveStrength": 8},
        "glow_green": {"baseColor": [0.3, 1, 0.4, 1], "emissive": [0.2, 1.0, 0.35], "emissiveStrength": 6},
        "tracer": {"baseColor": [1.0, 0.7, 0.3, 1], "emissive": [1.0, 0.6, 0.2], "emissiveStrength": 22},
    }
    for metal in range(2):
        for step in range(6):
            table[f"ball_{'metal' if metal else 'plastic'}_{step}"] = {
                "baseColor": [0.95, 0.64, 0.38, 1] if metal else [0.85, 0.2, 0.09, 1], "metallic": metal, "roughness": round(0.05 + step * 0.18, 2)}
    for name, value in table.items():
        write(mat(name), value)


def sounds():
    table = {
        "shoot": {"wave": "saw", "seconds": 0.16, "frequency": 320, "slide": -2.6, "noise": 0.55, "decay": 6, "lowpass": 0.45, "drive": 2.5, "gain": 0.5},
        "hit": {"wave": "square", "seconds": 0.09, "frequency": 640, "slide": -1.2, "noise": 0.35, "decay": 5, "lowpass": 0.5, "gain": 0.4},
        "explode": {"wave": "sine", "seconds": 0.8, "frequency": 110, "slide": -2, "noise": 0.75, "decay": 5, "lowpass": 0.16, "drive": 6, "gain": 0.7},
        "zap": {"wave": "square", "seconds": 0.22, "frequency": 900, "slide": -1.5, "vibrato": 0.5, "vibratoRate": 45, "noise": 0.3, "decay": 4, "lowpass": 0.5, "gain": 0.35},
        "hurt": {"wave": "sine", "seconds": 0.28, "frequency": 170, "slide": -1, "noise": 0.25, "decay": 4, "lowpass": 0.3, "drive": 3, "gain": 0.6},
        "jump": {"wave": "sine", "seconds": 0.18, "frequency": 210, "slide": 0.9, "noise": 0.25, "decay": 4, "lowpass": 0.4, "gain": 0.4},
        "step": {"wave": "sine", "seconds": 0.09, "frequency": 95, "slide": -1, "noise": 0.6, "decay": 6, "lowpass": 0.14, "drive": 3, "gain": 0.6},
        "pickup": {"wave": "triangle", "seconds": 0.35, "frequency": 520, "slide": 1, "decay": 3, "gain": 0.5},
        "wave": {"wave": "saw", "seconds": 0.9, "frequency": 110, "slide": 0.6, "vibrato": 0.04, "attack": 0.08, "decay": 2, "lowpass": 0.12, "drive": 3, "gain": 0.5},
        "win": {"wave": "triangle", "seconds": 1.6, "frequency": 392, "slide": 1, "vibrato": 0.06, "vibratoRate": 7, "attack": 0.05, "decay": 1.6, "gain": 0.5},
        "lose": {"wave": "saw", "seconds": 1.6, "frequency": 220, "slide": -1.6, "vibrato": 0.05, "attack": 0.02, "decay": 1.8, "lowpass": 0.15, "drive": 2, "gain": 0.5},
        "knock": {"wave": "sine", "seconds": 0.12, "frequency": 240, "slide": -1.4, "noise": 0.4, "decay": 7, "lowpass": 0.3, "drive": 2, "gain": 0.6},
        "hum": {"wave": "saw", "seconds": 4, "frequency": 55, "vibrato": 0.01, "vibratoRate": 0.5, "attack": 0.2, "decay": 0, "lowpass": 0.03, "drive": 2, "gain": 0.4},
    }
    for name, value in table.items():
        write(f"sounds/{name}.sfx", value)


def prefabs():
    s = Scene(11)
    root = s.add("Drone", CharacterController={"radius": 0.45, "height": 1.7, "pushForce": 6}, Script=script("enemy"))
    body = s.add("Body", (0, 1, 0), parent=root)
    s.add("Hull", scale=(0.95, 0.72, 0.95), parent=body, MeshRenderer=mesh("sphere", "drone"))
    s.add("Ring", rotation=(12, 0, 0), scale=(1.5, 0.9, 1.5), parent=body, MeshRenderer=mesh("torus", "dark_steel"))
    s.add("Eye", (0, 0.05, -0.47), scale=(0.42, 0.2, 0.2), parent=body, MeshRenderer=mesh("sphere", "glow_red", castShadows=False))
    for side in (-1, 1):
        s.add("Fin", (0.62 * side, 0.12, 0.1), (0, 0, -24 * side), (0.07, 0.62, 0.34), body, MeshRenderer=mesh("cube", "barrel"))
    s.add("Claw", (0, -0.42, -0.1), (180, 0, 0), (0.26, 0.42, 0.26), body, MeshRenderer=mesh("cone", "steel"))
    s.save("prefabs/drone.prefab", prefab=True)

    s = Scene(12)
    s.add("Tracer", scale=(1, 1, 1), MeshRenderer=mesh("cube", "tracer", castShadows=False), Script=script("lifetime", seconds=0.06))
    # The script stretches z, so the thin cross section lives in a child.
    s.entities[0]["components"].pop("MeshRenderer")
    s.add("Beam", scale=(0.025, 0.025, 1), parent=s.entities[0]["id"], MeshRenderer=mesh("cube", "tracer", castShadows=False))
    s.save("prefabs/tracer.prefab", prefab=True)

    s = Scene(13)
    root = s.add("Sparks", Script=script("lifetime", seconds=0.6))
    s.add("Burst", rotation=(-90, 0, 0), parent=root, ParticleEmitter={
        "rate": 0, "burst": 14, "duration": 0.1, "lifetime": 0.35, "speed": 5, "spread": 45, "radius": 0.02, "gravity": -12, "sizeStart": 0.05, "sizeEnd": 0.01,
        "colorStart": [1, 0.75, 0.4, 1], "colorEnd": [1, 0.3, 0.05, 0], "glow": 6})
    s.save("prefabs/sparks.prefab", prefab=True)

    s = Scene(14)
    s.add("Hit", Script=script("lifetime", seconds=0.5), ParticleEmitter={
        "rate": 0, "burst": 12, "duration": 0.1, "lifetime": 0.3, "speed": 4, "spread": 180, "radius": 0.05, "gravity": -6, "sizeStart": 0.09, "sizeEnd": 0.01,
        "colorStart": [1, 0.5, 0.2, 1], "colorEnd": [1, 0.1, 0.05, 0], "glow": 7})
    s.save("prefabs/hit.prefab", prefab=True)

    s = Scene(15)
    root = s.add("Explosion", Script=script("lifetime", seconds=1.6), Light={"type": "Point", "color": ORANGE, "intensity": 90, "range": 9})
    s.add("Fire", parent=root, ParticleEmitter={
        "rate": 0, "burst": 46, "duration": 0.1, "lifetime": 0.55, "speed": 5.5, "speedJitter": 0.7, "spread": 180, "radius": 0.25, "drag": 3, "sizeStart": 0.42, "sizeEnd": 0.05,
        "colorStart": [1, 0.62, 0.2, 1], "colorEnd": [0.9, 0.12, 0.02, 0], "glow": 5})
    s.add("Embers", parent=root, ParticleEmitter={
        "rate": 0, "burst": 34, "duration": 0.1, "lifetime": 1.1, "speed": 8, "speedJitter": 0.6, "spread": 180, "radius": 0.1, "gravity": -12, "drag": 0.5, "sizeStart": 0.07, "sizeEnd": 0.02,
        "colorStart": [1, 0.8, 0.45, 1], "colorEnd": [1, 0.25, 0.05, 0], "glow": 9})
    s.add("Smoke", parent=root, ParticleEmitter={
        "rate": 0, "burst": 14, "duration": 0.1, "lifetime": 1.3, "speed": 1.6, "spread": 180, "radius": 0.3, "gravity": 1.2, "drag": 1, "sizeStart": 0.5, "sizeEnd": 1.4,
        "colorStart": [0.12, 0.11, 0.11, 0.5], "colorEnd": [0.1, 0.1, 0.1, 0], "glow": 1, "additive": False})
    s.save("prefabs/explosion.prefab", prefab=True)

    s = Scene(16)
    root = s.add("Health", Collider={"shape": "Sphere", "radius": 0.8, "trigger": True}, Script=script("pickup"), Light={"type": "Point", "color": [0.2, 1, 0.4], "intensity": 6, "range": 5})
    s.add("Bar", scale=(0.46, 0.15, 0.15), parent=root, MeshRenderer=mesh("cube", "glow_green"))
    s.add("Bar", scale=(0.15, 0.46, 0.15), parent=root, MeshRenderer=mesh("cube", "glow_green"))
    s.save("prefabs/health.prefab", prefab=True)

    s = Scene(17)
    s.add("Ball", scale=(0.7, 0.7, 0.7), MeshRenderer=mesh("sphere", "orange"), Collider={"shape": "Sphere"}, RigidBody={"mass": 6, "restitution": 0.35}, Script=script("impact_sound"))
    s.save("prefabs/ball.prefab", prefab=True)

    s = Scene(18)
    s.block("Crate", (0, 0, 0), (1, 1, 1), mat("crate"), body={"mass": 3})
    s.save("prefabs/crate.prefab", prefab=True)

    s = Scene(19)
    giant_orange(s, (0, 0, 0), 1)
    s.save("prefabs/orange.prefab", prefab=True)


def giant_orange(s, position, size, parent=None, **more):
    fruit = s.add("Orange", position, scale=(size, size, size), parent=parent, **more)
    s.add("Fruit", scale=(1, 0.95, 1), parent=fruit, MeshRenderer=mesh("sphere", "orange"))
    s.add("Stem", (0, 0.5, 0), (0, 0, 10), (0.05, 0.14, 0.05), fruit, MeshRenderer=mesh("cylinder", "leaf"))
    s.add("Leaf", (0.17, 0.55, 0), (0, 0, 14), (0.36, 0.03, 0.17), fruit, MeshRenderer=mesh("sphere", "leaf"))
    return fruit


def sun(s, pitch, yaw, color, intensity):
    s.add("Sun", (0, 20, 0), (pitch, yaw, 0), Light={"type": "Directional", "color": color, "intensity": intensity})


def arena():
    s = Scene(1, skyTop=[0.3, 0.42, 0.68], skyHorizon=[0.96, 0.76, 0.62], ground=[0.3, 0.26, 0.25], skyIntensity=1.0, ambient=1.1,
              fogColor=[0.86, 0.7, 0.62], fogDensity=0.0035, fogHeight=0.05, exposure=1.0, bloom=0.07, shadowDistance=70, saturation=1.08)
    sun(s, -34, 142, [1.0, 0.8, 0.58], 5.5)
    level = s.group("Level")
    s.block("Floor", (0, -0.5, 0), (62, 1, 62), mat("asphalt"), level)
    walls = s.group("Walls", level)
    for x, z, w, d in ((0, -31, 64, 2), (0, 31, 64, 2), (-31, 0, 2, 64), (31, 0, 2, 64)):
        s.block("Wall", (x, 2.5, z), (w, 5, d), mat("bricks"), walls)
        s.block("Cap", (x, 5.1, z), (w + 0.3, 0.25, d + 0.3), mat("concrete"), walls, solid=False)
        inner = (0 if x == 0 else x - math.copysign(1.03, x), 3.9, 0 if z == 0 else z - math.copysign(1.03, z))
        s.block("Strip", inner, (56 if z else 0.06, 0.1, 56 if x else 0.06), mat("glow_orange"), walls, solid=False)
    for x in (-31, 31):
        for z in (-31, 31):
            s.block("Tower", (x, 4.5, z), (5, 9, 5), mat("concrete"), walls)
            s.block("Beacon", (x, 9.3, z), (1.2, 0.6, 1.2), mat("glow_orange"), walls, solid=False)

    center = s.group("Monument", level)
    for i, (r, h) in enumerate(((4.6, 0.3), (3.5, 0.6), (2.4, 1.4))):
        s.add("Step", (0, h / 2, 0), scale=(r * 2, h, r * 2), parent=center, MeshRenderer=mesh("cylinder", "concrete" if i < 2 else "dark_steel"))
        s.add("Step Collider", (0, h / 2, 0), (0, 0, 0), (1, 1, 1), center, Collider={"shape": "Box", "size": [r * 1.6, h, r * 1.6]})
        s.add("Step Collider", (0, h / 2, 0), (0, 45, 0), (1, 1, 1), center, Collider={"shape": "Box", "size": [r * 1.6, h, r * 1.6]})
    s.add("Halo", (0, 1.42, 0), scale=(5.4, 0.5, 5.4), parent=center, MeshRenderer=mesh("torus", "glow_orange"))
    giant_orange(s, (0, 3.6, 0), 2.6, center, Script=script("spin", degrees=[0, 30, 0], bob=0.18))
    s.light("Monument Light", (0, 2.2, 0), ORANGE, 40, 12, center)
    s.add("Hum", (0, 2, 0), parent=center, AudioSource={"clip": "sounds/hum.sfx", "loop": True, "volume": 0.35, "range": 18})

    cover = s.group("Cover", level)
    for sx in (-1, 1):
        for sz in (-1, 1):
            s.block("Pillar", (12 * sx, 2, 12 * sz), (1.6, 4, 1.6), mat("concrete"), cover)
            s.block("Lamp", (12 * sx, 3.3, 12 * sz), (1.68, 0.16, 1.68), mat("glow_teal"), cover, solid=False)
            s.light("Lamp Light", (10.4 * sx, 3.2, 10.4 * sz), TEAL, 22, 10, cover)
            s.block("Barricade", (18 * sx, 0.6, 7 * sz), (5, 1.2, 0.7), mat("concrete"), cover, (0, 18 * sx * sz, 0))
            s.block("Barricade", (7 * sx, 0.6, 19 * sz), (0.7, 1.2, 5), mat("concrete"), cover, (0, 15 * sx * sz, 0))
            s.block("Ramp", (22.5 * sx, 0.62, 17 * sz), (4, 0.3, 6), mat("steel"), cover, (-14 * sz, 0, 0))
            s.block("Platform", (22.5 * sx, 0.68, 22 * sz), (6, 1.36, 4.4), mat("concrete"), cover)
    s.block("Container", (-21, 1.3, -2), (2.6, 2.6, 6), mat("paint_blue"), cover, (0, 8, 0))
    s.block("Container", (21.5, 1.3, 1.5), (2.6, 2.6, 6), mat("paint_teal"), cover, (0, -6, 0))
    s.block("Container", (21.2, 3.9, 1.0), (2.6, 2.6, 6), mat("barrel"), cover, (0, 5, 0))

    props = s.group("Props")
    for bx, bz in ((-15, -17), (16, -9), (-9, 23), (8, -24), (24, 9)):
        for i in range(3):
            for y in range(2 if i < 2 else 1):
                s.block("Crate", (bx + i * 1.12, 0.5 + y * 1.001, bz + (i % 2) * 0.2), (1, 1, 1), mat("crate"), props, body={"mass": 3}, Script=script("impact_sound"))
    for bx, bz in ((-24, 9), (-23, 10.2), (-24.4, 10.8), (14, 21), (15.2, 21.4), (3.5, 14), (-13, 4), (13, -20)):
        s.add("Barrel", (bx, 0.6, bz), scale=(0.8, 1.2, 0.8), parent=props, MeshRenderer=mesh("cylinder", "barrel"),
              Collider={"shape": "Capsule", "radius": 0.5, "height": 1.0}, RigidBody={"mass": 4, "angularDamping": 0.6}, Script=script("impact_sound"))

    outside = s.group("Skyline")
    r = random.Random(4)
    for i in range(46):
        a = i / 46 * math.tau + r.random() * 0.08
        distance = 62 + r.random() * 50
        w, h = 7 + r.random() * 10, 10 + r.random() * 34
        s.block("Building", (math.sin(a) * distance, h / 2 - 2, math.cos(a) * distance), (w, h, w), mat("concrete"), outside, (0, r.random() * 90, 0), solid=False)
    s.block("Ground", (0, -2.2, 0), (400, 1, 400), mat("asphalt"), outside, solid=False)

    dust = {"rate": 26, "lifetime": 7, "speed": 0.35, "spread": 180, "radius": 22, "gravity": 0.03, "sizeStart": 0.035, "sizeEnd": 0.02,
            "colorStart": [1, 0.75, 0.5, 0.7], "colorEnd": [1, 0.6, 0.35, 0], "glow": 1.4}
    s.add("Dust", (0, 2.5, 0), ParticleEmitter=dust)

    player = s.add("Player", (0, 0.05, 15), CharacterController={"radius": 0.38, "height": 1.8}, Script=script("player"))
    body = s.add("Body", parent=player)
    s.add("Torso", (0, 1.12, 0), scale=(0.62, 0.36, 0.42), parent=body, MeshRenderer=mesh("capsule", "armor"))
    s.add("Belt", (0, 0.84, 0), scale=(0.5, 0.12, 0.36), parent=body, MeshRenderer=mesh("cylinder", "suit"))
    s.add("Head", (0, 1.63, 0), scale=(0.34, 0.36, 0.36), parent=body, MeshRenderer=mesh("sphere", "armor"))
    s.add("Visor", (0, 1.65, -0.08), scale=(0.29, 0.13, 0.24), parent=body, MeshRenderer=mesh("sphere", "glow_orange", castShadows=False))
    for side in (-1, 1):
        s.add("Leg", (0.14 * side, 0.42, 0), scale=(0.22, 0.42, 0.24), parent=body, MeshRenderer=mesh("capsule", "suit"))
        s.add("Boot", (0.14 * side, 0.07, -0.05), scale=(0.2, 0.14, 0.36), parent=body, MeshRenderer=mesh("cube", "armor"))
        s.add("Shoulder", (0.37 * side, 1.34, 0), scale=(0.26, 0.24, 0.28), parent=body, MeshRenderer=mesh("sphere", "barrel"))
    s.add("Pack", (0, 1.2, 0.26), scale=(0.36, 0.44, 0.18), parent=body, MeshRenderer=mesh("cube", "dark_steel"))
    s.add("Pack Light", (0, 1.3, 0.355), scale=(0.2, 0.04, 0.02), parent=body, MeshRenderer=mesh("cube", "glow_teal", castShadows=False))
    arm = s.add("Arm", (0.34, 1.3, 0), parent=body)
    s.add("Upper", (0.04, -0.08, -0.16), (62, 0, 0), (0.15, 0.24, 0.15), arm, MeshRenderer=mesh("capsule", "suit"))
    s.add("Left Hand", (-0.34, -0.06, -0.34), (64, -46, 0), (0.13, 0.27, 0.13), arm, MeshRenderer=mesh("capsule", "suit"))
    s.add("Rifle", (0, 0, -0.5), scale=(0.075, 0.13, 0.7), parent=arm, MeshRenderer=mesh("cube", "dark_steel"))
    s.add("Barrel", (0, 0.015, -0.95), (90, 0, 0), (0.045, 0.3, 0.045), arm, MeshRenderer=mesh("cylinder", "steel"))
    s.add("Sight", (0, 0.095, -0.45), scale=(0.03, 0.05, 0.16), parent=arm, MeshRenderer=mesh("cube", "glow_orange", castShadows=False))
    s.add("Muzzle", (0, 0.015, -1.12), parent=arm)
    s.add("Flash", (0, 0.015, -1.14), (-90, 0, 0), parent=arm, ParticleEmitter={
        "emitting": True, "rate": 0, "burst": 9, "duration": 0.05, "lifetime": 0.07, "speed": 5, "spread": 24, "radius": 0.01, "sizeStart": 0.14, "sizeEnd": 0.03,
        "colorStart": [1, 0.75, 0.4, 1], "colorEnd": [1, 0.35, 0.05, 0], "glow": 6})
    s.add("Main Camera", (0.6, 2.2, 18.5), (-8, 0, 0), Camera={"fov": 68})
    s.add("Director", Script=script("director"))
    s.save("scenes/arena.scene")


def showcase():
    s = Scene(2, skyTop=[0.05, 0.09, 0.2], skyHorizon=[0.3, 0.36, 0.5], ground=[0.09, 0.08, 0.09], skyIntensity=0.7, ambient=0.75, fogColor=[0.2, 0.25, 0.36],
              fogDensity=0.008, exposure=1.15, bloom=0.09, shadowDistance=60)
    sun(s, -38, 35, [1.0, 0.86, 0.7], 2.2)
    room = s.group("Gallery")
    s.block("Floor", (0, -0.5, 0), (60, 1, 60), mat("floor_tiles"), room)
    for i in range(7):
        x = (i - 3) * 5.4
        s.block("Column", (x, 3, -13), (1, 6, 1), mat("concrete"), room)
        s.block("Column Light", (x, 0.12, -12.2), (0.8, 0.08, 0.3), mat("glow_orange" if i % 2 else "glow_teal"), room, solid=False)
        s.light("Uplight", (x, 0.7, -11.8), ORANGE if i % 2 else TEAL, 14, 7, room)
    s.block("Back Wall", (0, 3, -14.5), (40, 7, 1), mat("bricks"), room)

    balls = s.group("Materials")
    for metal in range(2):
        for i in range(6):
            x, z = (i - 2.5) * 1.75, 2.2 + metal * 2.0
            s.block("Plinth", (x, 0.25 + 0.2 * (1 - metal), z), (1.15, 0.5 + 0.4 * (1 - metal), 1.15), mat("dark_steel"), balls)
            s.add("Sphere", (x, 1.1 + 0.4 * (1 - metal), z), scale=(1.2, 1.2, 1.2), parent=balls,
                  MeshRenderer=mesh("sphere", f"ball_{'metal' if metal else 'plastic'}_{i}"), Collider={"shape": "Sphere"})
    center = s.group("Centerpiece")
    s.add("Base", (0, 0.4, -4), scale=(5, 0.8, 5), parent=center, MeshRenderer=mesh("cylinder", "dark_steel"), Collider={"shape": "Box", "size": [0.8, 1, 0.8]})
    s.add("Halo", (0, 0.85, -4), scale=(4.9, 0.4, 4.9), parent=center, MeshRenderer=mesh("torus", "glow_orange"))
    giant_orange(s, (0, 3.1, -4), 2.8, center, Script=script("spin", degrees=[0, 24, 0], bob=0.15))
    s.light("Glow", (0, 1.4, -4), ORANGE, 30, 8, center)
    for i in range(3):
        a = i / 3 * math.tau
        s.block("Glass", (math.sin(a) * 3.6, 2.2, -4 + math.cos(a) * 3.6), (3.2, 3.4, 0.08), mat("glass"), center, (0, math.degrees(a), 0), solid=False)
    for i, (shape, material) in enumerate((("torus", "gold"), ("rock", "steel"), ("cone", "paint_teal"), ("capsule", "armor"))):
        x = (-10, -7, 7, 10)[i]
        s.block("Stand", (x, 0.5, -5), (1.6, 1, 1.6), mat("concrete"), center)
        s.add("Exhibit", (x, 2.1 if shape != "capsule" else 2.3, -5), (18, 0, 0), (1.6, 1.6, 1.6) if shape != "capsule" else (1, 1, 1), center, MeshRenderer=mesh(shape, material), Script=script("spin", degrees=[0, 35, 0]))
    for x in (-6, 6):
        s.add("Fountain", (x, 0.2, 7.5), ParticleEmitter={
            "rate": 260, "lifetime": 1.7, "speed": 7, "speedJitter": 0.12, "spread": 9, "radius": 0.08, "gravity": -9, "drag": 0.1, "sizeStart": 0.07, "sizeEnd": 0.03,
            "colorStart": [1, 0.62, 0.2, 1] if x < 0 else [0.35, 0.85, 1, 1], "colorEnd": [1, 0.15, 0.02, 0] if x < 0 else [0.1, 0.3, 1, 0], "glow": 4})
        s.block("Fountain Base", (x, 0.1, 7.5), (0.9, 0.2, 0.9), mat("dark_steel"), room)
        s.light("Fountain Light", (x, 1.6, 7.5), ORANGE if x < 0 else TEAL, 10, 6, room)
    s.add("Camera", (0, 4, 14), (-10, 0, 0), Camera={"fov": 55}, Script=script("fly_camera", tour=True, tour_radius=13, tour_height=4.6, tour_target=[0, 1.4, -1]))
    s.save("scenes/showcase.scene")


def physics():
    s = Scene(3, skyTop=[0.16, 0.32, 0.6], skyHorizon=[0.68, 0.76, 0.84], fogDensity=0.004, shadowDistance=80, exposure=0.95)
    sun(s, -46, -40, [1.0, 0.93, 0.82], 3.6)
    s.block("Ground", (0, -0.5, 0), (80, 1, 80), mat("floor_tiles"))
    tower = s.group("Pyramid")
    rows = 11
    for y in range(rows):
        for x in range(rows - y):
            s.block("Brick", ((x - (rows - y - 1) / 2) * 1.06, 0.5 + y * 1.0, -8), (1.04, 1, 1), mat("crate" if (x + y) % 3 else "barrel"), tower, body={"mass": 2}, Script=script("impact_sound"))
    walls = s.group("Tower")
    for y in range(12):
        for i in range(3):
            turn = 90 if y % 2 else 0
            o = (i - 1) * 0.72
            s.block("Plank", (13 + (o if turn else 0), 0.25 + y * 0.5, -5 + (0 if turn else o)), (2.2, 0.5, 0.7), mat("paint_white" if y % 2 else "orange"), walls, (0, turn, 0), body={"mass": 1.5})
    dominoes = s.group("Dominoes")
    for i in range(44):
        a = i / 44 * math.pi * 1.5
        r = 6.5
        s.block("Domino", (-13 + math.sin(a) * r, 0.75, -4 + math.cos(a) * r), (0.9, 1.5, 0.18), mat("paint_blue" if i % 2 else "paint_teal"), dominoes, (0, math.degrees(a) + 90, 0), body={"mass": 1})
    ramp = s.group("Ramp")
    s.block("Slope", (5, 2.0, 5), (3, 0.3, 11), mat("steel"), ramp, (22, 0, 0))
    for i in range(6):
        shape = ("sphere", "capsule")[i % 2]
        s.add("Roller", (4.2 + (i % 3) * 0.8, 5.2 + i * 0.8, 0.4), (0, 0, 90 if shape == "capsule" else 0), (0.7, 0.7, 0.7), ramp, MeshRenderer=mesh(shape, "orange" if i % 2 == 0 else "gold"),
              Collider={"shape": "Sphere" if shape == "sphere" else "Capsule"}, RigidBody={"mass": 2, "restitution": 0.3})
    s.add("Camera", (0, 6, 16), (-14, 0, 0), Camera={"fov": 60}, Script=script("fly_camera", projectile="prefabs/ball.prefab"))
    s.save("scenes/physics.scene")


def lights():
    s = Scene(5, skyTop=[0.008, 0.012, 0.03], skyHorizon=[0.1, 0.12, 0.2], ground=[0.06, 0.06, 0.08], skyIntensity=1.0, ambient=1.0, fogColor=[0.02, 0.025, 0.05],
              fogDensity=0.012, exposure=1.2, bloom=0.1)
    s.block("Floor", (0, -0.5, 0), (90, 1, 90), mat("asphalt"))
    blocks = s.group("Blocks")
    r = random.Random(8)
    for x in range(-9, 10):
        for z in range(-9, 10):
            h = 0.6 + 3.4 * r.random() ** 2
            s.block("Block", (x * 4, h / 2, z * 4), (1.7, h, 1.7), mat(("concrete", "steel", "bricks")[(x * 7 + z * 3) % 3]), blocks, (0, r.random() * 40 - 20, 0))
    colors = ([1, 0.42, 0.08], [0.1, 0.6, 1], [1, 0.12, 0.3], [0.25, 1, 0.45], [0.7, 0.3, 1], [1, 0.8, 0.3])
    group = s.group("Lights")
    for i in range(500):
        c = colors[i % len(colors)]
        s.light("Light", (0, 1, 0), c, 5 + r.random() * 6, 4.2, group, False,
                Script=script("orbit", center=[round(r.uniform(-36, 36), 2), round(0.8 + r.random() * 1.6, 2), round(r.uniform(-36, 36), 2)], radius=round(1.5 + r.random() * 3, 2),
                              speed=round(r.uniform(15, 55) * r.choice((-1, 1)), 1), phase=round(r.random() * 360, 1), wobble=0.4))
    s.add("Camera", (0, 14, 30), (-25, 0, 0), Camera={"fov": 58}, Script=script("fly_camera", tour=True, tour_radius=27, tour_height=13, tour_target=[0, 0, 0]))
    s.save("scenes/lights.scene")


if __name__ == "__main__":
    materials()
    sounds()
    prefabs()
    arena()
    showcase()
    physics()
    lights()
    print("wrote", sum(1 for p in ROOT.rglob("*") if p.is_file()), "files to", ROOT)
