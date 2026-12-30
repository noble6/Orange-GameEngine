#!/usr/bin/env python3
"""Builds the animated character used by the templates: a skinned mesh, a skeleton and nine clips.

Everything is computed here, so the model carries no third party license.
    python3 tools/make_character.py OUTPUT.glb
"""
import json
import math
import struct
import sys

TAU = math.tau

# name, parent, offset from the parent. The rest pose has no rotations, the character looks along -Z.
BONES = [("Hips", None, (0, 0.93, 0)), ("Spine", "Hips", (0, 0.13, 0)), ("Chest", "Spine", (0, 0.17, 0)), ("Neck", "Chest", (0, 0.25, 0)), ("Head", "Neck", (0, 0.08, 0))]
for side, x in (("L", -1), ("R", 1)):
    BONES += [(f"UpperArm.{side}", "Chest", (x * 0.235, 0.17, 0)), (f"LowerArm.{side}", f"UpperArm.{side}", (0, -0.27, 0)), (f"Hand.{side}", f"LowerArm.{side}", (0, -0.25, 0)),
              (f"UpperLeg.{side}", "Hips", (x * 0.1, -0.04, 0)), (f"LowerLeg.{side}", f"UpperLeg.{side}", (0, -0.41, 0)), (f"Foot.{side}", f"LowerLeg.{side}", (0, -0.41, 0))]
INDEX = {b[0]: i for i, b in enumerate(BONES)}
WORLD = {}
for name, parent, offset in BONES:
    base = WORLD[parent] if parent else (0, 0, 0)
    WORLD[name] = tuple(base[k] + offset[k] for k in range(3))


class Mesh:
    def __init__(self):
        self.positions, self.weights, self.faces = [], [], {}

    def tube(self, material, rings, sides=16):
        """rings: (center, radius x, radius z, {bone: weight}, squareness). Ends are closed."""
        rows = []
        for (cx, cy, cz), rx, rz, weights, power in rings:
            row = []
            for i in range(sides):
                a = TAU * i / sides
                c, s = math.cos(a), math.sin(a)
                k = 1 / (abs(c) ** power + abs(s) ** power) ** (1 / power)
                row.append(self.vertex((cx + c * k * rx, cy, cz + s * k * rz), weights))
            rows.append(row)
        out = self.faces.setdefault(material, [])
        for a, b in zip(rows, rows[1:]):
            for i in range(sides):
                j = (i + 1) % sides
                out += [(a[i], b[i], b[j]), (a[i], b[j], a[j])]
        for row, ring, flip in ((rows[0], rings[0], False), (rows[-1], rings[-1], True)):
            middle = self.vertex(ring[0], ring[3])
            for i in range(sides):
                j = (i + 1) % sides
                out.append((middle, row[j], row[i]) if flip else (middle, row[i], row[j]))

    def vertex(self, p, weights):
        self.positions.append(p)
        self.weights.append(weights)
        return len(self.positions) - 1

    def normals(self):
        total = [[0.0, 0.0, 0.0] for _ in self.positions]
        for faces in self.faces.values():
            for f in faces:
                a, b, c = (self.positions[i] for i in f)
                u, v = [b[k] - a[k] for k in range(3)], [c[k] - a[k] for k in range(3)]
                n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
                for i in f:
                    for k in range(3):
                        total[i][k] += n[k]
        return [tuple(x / max(math.sqrt(sum(y * y for y in n)), 1e-9) for x in n) for n in total]


def at(bone, dx=0, dy=0, dz=0):
    w = WORLD[bone]
    return (w[0] + dx, w[1] + dy, w[2] + dz)


def capsule_rings(bottom, top, r0, r1, weights, power=2.0, depth=1.0):
    """A closed, rounded shape from bottom to top. weights(t) gives the skin weights at height t."""
    length = top - bottom
    h0, h1 = min(r0, length * 0.42), min(r1, length * 0.42)
    rings = []
    for k in range(1, 6):
        a = k / 5 * math.pi / 2
        rings.append((bottom + h0 * (1 - math.cos(a)), r0 * math.sin(a)))
    for k in range(1, 6):
        t = k / 6
        rings.append((bottom + h0 + (length - h0 - h1) * t, r0 + (r1 - r0) * t))
    for k in range(5, 0, -1):
        a = k / 5 * math.pi / 2
        rings.append((top - h1 * (1 - math.cos(a)), r1 * math.sin(a)))
    return [(y, r, r * depth, weights((y - bottom) / (top - bottom)), power) for y, r in rings]


def limb(mesh, material, x, z, bottom, top, r0, r1, weights, power=2.0, depth=1.0):
    mesh.tube(material, [((x, y, z), rx, rz, w, p) for y, rx, rz, w, p in capsule_rings(bottom, top, r0, r1, weights, power, depth)])


def build():
    m = Mesh()
    whole = lambda bone: (lambda t: {bone: 1.0})

    def blend(low, high, middle, width):
        def weights(t):
            k = min(1, max(0, (t - middle) / width + 0.5))
            return {low: 1 - k, high: k} if 0 < k < 1 else ({high: 1.0} if k >= 1 else {low: 1.0})
        return weights

    # Torso: soft suit below, hard shell above.
    limb(m, "suit", 0, 0, 0.82, 1.2, 0.135, 0.12, blend("Hips", "Spine", 0.55, 0.5), 2.4, 0.78)
    limb(m, "shell", 0, 0, 1.1, 1.52, 0.145, 0.2, blend("Spine", "Chest", 0.3, 0.4), 2.8, 0.74)
    limb(m, "accent", 0, 0.13, 1.18, 1.46, 0.11, 0.12, whole("Chest"), 3.2, 0.55)
    limb(m, "suit", 0, 0, 1.44, 1.6, 0.055, 0.055, whole("Neck"))
    limb(m, "shell", 0, 0, 1.53, 1.83, 0.125, 0.135, whole("Head"), 2.6, 1.0)
    limb(m, "visor", 0, -0.062, 1.615, 1.735, 0.108, 0.108, whole("Head"), 2.6, 0.78)
    limb(m, "accent", 0, 0, 0.9, 0.97, 0.142, 0.142, whole("Hips"), 2.4, 0.8)
    for side, x in (("L", -1), ("R", 1)):
        arm, fore, hand = f"UpperArm.{side}", f"LowerArm.{side}", f"Hand.{side}"
        ax = WORLD[arm][0]
        elbow, wrist = WORLD[fore][1], WORLD[hand][1]
        limb(m, "suit", ax, 0, wrist - 0.02, WORLD[arm][1] + 0.05, 0.04, 0.055, blend(fore, arm, (elbow - wrist + 0.02) / (WORLD[arm][1] + 0.07 - wrist), 0.18))
        limb(m, "shell", ax + x * 0.012, 0, WORLD[arm][1] - 0.1, WORLD[arm][1] + 0.085, 0.07, 0.085, whole(arm), 2.4)
        limb(m, "shell", ax, 0, wrist + 0.015, elbow - 0.035, 0.05, 0.062, whole(fore), 2.6)
        limb(m, "suit", ax, -0.005, wrist - 0.125, wrist + 0.02, 0.042, 0.045, whole(hand), 2.6, 1.15)
        leg, shin, foot = f"UpperLeg.{side}", f"LowerLeg.{side}", f"Foot.{side}"
        lx = WORLD[leg][0]
        knee, ankle = WORLD[shin][1], WORLD[foot][1]
        limb(m, "suit", lx, 0, ankle - 0.02, WORLD[leg][1] + 0.06, 0.05, 0.085, blend(shin, leg, (knee - ankle + 0.02) / (WORLD[leg][1] + 0.08 - ankle), 0.16))
        limb(m, "shell", lx, -0.004, ankle + 0.03, knee - 0.03, 0.06, 0.074, whole(shin), 2.6)
        limb(m, "accent", lx, -0.03, knee - 0.05, knee + 0.055, 0.055, 0.055, blend(shin, leg, 0.5, 1.2), 2.6)
        limb(m, "shell", lx, -0.045, 0.0, ankle + 0.03, 0.068, 0.056, whole(foot), 3.0, 1.95)
    return m


def quat(x=0.0, y=0.0, z=0.0):
    x, y, z = (math.radians(a) / 2 for a in (x, y, z))
    sx, cx, sy, cy, sz, cz = math.sin(x), math.cos(x), math.sin(y), math.cos(y), math.sin(z), math.cos(z)
    return (cy * sx * cz + sy * cx * sz, sy * cx * cz - cy * sx * sz, cy * cx * sz - sy * sx * cz, cy * cx * cz + sy * sx * sz)


def multiply(a, b):
    return (a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
            a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2])


def turn(q, v):
    t = tuple(2 * (q[(k + 1) % 3] * v[(k + 2) % 3] - q[(k + 2) % 3] * v[(k + 1) % 3]) for k in range(3))
    return tuple(v[k] + q[3] * t[k] + q[(k + 1) % 3] * t[(k + 2) % 3] - q[(k + 2) % 3] * t[(k + 1) % 3] for k in range(3))


def lowest(pose):
    """Lowest sole point with the hips at height zero."""
    world = {}
    low = 1e9
    for name, parent, offset in BONES:
        q = quat(*pose.get(name, (0, 0, 0)))
        if parent is None:
            world[name] = ((0, 0, 0), q)
        else:
            p, r = world[parent]
            o = turn(r, offset)
            world[name] = (tuple(p[k] + o[k] for k in range(3)), multiply(r, q))
        if name.startswith("Foot"):
            p, r = world[name]
            for z in (0.075, -0.17):
                low = min(low, p[1] + turn(r, (0, -WORLD[name][1], z))[1])
    return low


def bump(p):
    return max(0.0, math.cos(p))


def idle(t):
    b = math.sin(t * TAU)
    pose = {"Spine": (-1 - b, 0, 0), "Chest": (-1 - 1.5 * b, 4 * math.sin(t * TAU + 1), 0), "Head": (2 + b, 6 * math.sin(t * TAU + 0.5), 0), "Hips": (0, -8, 0)}
    for side, x in (("L", -1), ("R", 1)):
        pose[f"UpperArm.{side}"] = (-4 + 2 * b, 0, x * (9 + b))
        pose[f"LowerArm.{side}"] = (18 + 3 * b, 0, 0)
        pose[f"UpperLeg.{side}"] = (5 - 7 * x, 8, x * 4)
        pose[f"LowerLeg.{side}"] = (-8 - 3 * x - b, 0, 0)
        pose[f"Foot.{side}"] = (3 + 10 * x + b, 0, -x * 4)
    return pose, 0


def gait(swing, center, knee_swing, knee_rest, arm, elbow, lean, twist, flight):
    def clip(t):
        p = t * TAU
        s = math.sin(p)
        pose = {"Hips": (lean * 0.4, twist * s, 1.5 * math.cos(p)), "Spine": (lean * 0.35, -twist * 0.8 * s, 0), "Chest": (lean * 0.25, -twist * 1.2 * s, 0), "Head": (-lean * 0.8, twist * s, 0)}
        for side, x, q in (("L", -1, p), ("R", 1, p + math.pi)):
            hip = center + swing * math.sin(q)
            knee = -(knee_rest + knee_swing * bump(q + 0.25) ** 1.3)
            pose[f"UpperLeg.{side}"] = (hip, 0, x * 1.5)
            pose[f"LowerLeg.{side}"] = (knee, 0, 0)
            pose[f"Foot.{side}"] = (-(hip + knee) * 0.55 + 12 * max(0, math.sin(q)) - 26 * max(0, -math.sin(q + 0.35)), 0, 0)
            pose[f"UpperArm.{side}"] = (-arm * math.sin(q), 0, x * 9)
            pose[f"LowerArm.{side}"] = (elbow - 0.35 * arm * math.sin(q), 0, 0)
        return pose, flight * bump(2 * p + math.pi - 0.6)
    return clip


def jump(t):
    k = math.sin(min(1, t * 1.6) * math.pi / 2)
    pose = {"Spine": (-6 * k, 0, 0), "Chest": (-4 * k, 0, 0), "Head": (8 * k, 0, 0)}
    for side, x, lift in (("L", -1, 62), ("R", 1, 18)):
        pose[f"UpperArm.{side}"] = (38 * k * -x, 0, x * (12 + 34 * k))
        pose[f"LowerArm.{side}"] = (55 * k, 0, 0)
        pose[f"UpperLeg.{side}"] = (lift * k, 0, x * 3)
        pose[f"LowerLeg.{side}"] = (-(28 + lift * 0.75) * k, 0, 0)
        pose[f"Foot.{side}"] = (-22 * k, 0, 0)
    return pose, None


def fall(t):
    w = math.sin(t * TAU)
    pose = {"Spine": (-9 + 2 * w, 0, 0), "Head": (-6, 0, 0)}
    for side, x in (("L", -1), ("R", 1)):
        pose[f"UpperArm.{side}"] = (12 + 9 * w * x, 0, x * (66 + 9 * w))
        pose[f"LowerArm.{side}"] = (34, 0, x * 12)
        pose[f"UpperLeg.{side}"] = (20 - x * 13 + 4 * w, 0, x * 5)
        pose[f"LowerLeg.{side}"] = (-38 - 5 * w * x, 0, 0)
        pose[f"Foot.{side}"] = (-18, 0, 0)
    return pose, None


def land(t):
    k = math.sin(math.pi * min(1, t * 1.15 + 0.12)) ** 1.5 if t < 0.77 else 0.0
    pose = {"Spine": (-16 * k, 0, 0), "Chest": (-10 * k, 0, 0), "Head": (16 * k, 0, 0)}
    for side, x in (("L", -1), ("R", 1)):
        pose[f"UpperArm.{side}"] = (-14 * k, 0, x * (9 + 24 * k))
        pose[f"LowerArm.{side}"] = (18 + 24 * k, 0, 0)
        pose[f"UpperLeg.{side}"] = (42 * k + 4, 0, x * 4)
        pose[f"LowerLeg.{side}"] = (-76 * k - 8, 0, 0)
        pose[f"Foot.{side}"] = (34 * k + 4, 0, 0)
    return pose, 0


def wave(t):
    k = min(1, 5 * t, 5 * (1 - t))
    k = k * k * (3 - 2 * k)
    pose = idle(0)[0]
    pose["UpperArm.R"] = (12 * k - 4, 0, 10 + 118 * k)
    pose["LowerArm.R"] = (18 - 8 * k, 0, k * (34 + 26 * math.sin(t * TAU * 3)))
    return pose, 0


def push(t):
    """Both hands thrust forward, one foot in front."""
    k = min(1, 4.5 * t) if t < 0.5 else 1 - (t - 0.5) * 2
    k = k * k * (3 - 2 * k)
    pose = {"Hips": (-9 * k, 0, 0), "Spine": (-7 * k, 0, 0), "Chest": (-5 * k, 0, 0), "Head": (10 * k, 0, 0)}
    for side, x in (("L", -1), ("R", 1)):
        pose[f"UpperArm.{side}"] = (92 * k, 0, x * (7 - 2 * k))
        pose[f"LowerArm.{side}"] = (18 + 70 * math.sin(min(1, 3 * t) * math.pi) * (t < 0.34), 0, 0)
        pose[f"Hand.{side}"] = (55 * k, 0, 0)
        pose[f"UpperLeg.{side}"] = ((34 if x < 0 else -22) * k, 0, x * 4)
        pose[f"LowerLeg.{side}"] = ((-30 if x < 0 else -8) * k, 0, 0)
    return pose, -0.06 * k


def swim(t):
    """Breast stroke: glide, sweep, and a kick to follow."""
    p = t * TAU
    pull = 0.5 - 0.5 * math.cos(p)
    kick = bump(p - 0.8 * math.pi)
    pose = {"Hips": (-68 + 5 * math.sin(p), 0, 0), "Spine": (4, 0, 0), "Chest": (8 + 5 * pull, 0, 0), "Neck": (18, 0, 0), "Head": (26 + 6 * pull, 0, 0)}
    for side, x in (("L", -1), ("R", 1)):
        pose[f"UpperArm.{side}"] = (150 - 70 * pull, 0, x * (12 + 58 * math.sin(p / 2) ** 2))
        pose[f"LowerArm.{side}"] = (8 + 62 * bump(p - math.pi), 0, 0)
        pose[f"UpperLeg.{side}"] = (-6 + 48 * kick, 0, x * (6 + 20 * kick))
        pose[f"LowerLeg.{side}"] = (-12 - 74 * kick, 0, 0)
        pose[f"Foot.{side}"] = (-38 + 30 * kick, 0, 0)
    return pose, 0


# name, seconds, keys, loops, pose function
CLIPS = [("Idle", 3.2, 24, True, idle), ("Walk", 1.0, 30, True, gait(25, 3, 44, 6, 22, 20, -3, 7, 0)), ("Run", 0.64, 24, True, gait(43, 11, 82, 16, 46, 84, -13, 10, 0.07)),
         ("Jump", 0.5, 14, False, jump), ("Fall", 0.9, 14, True, fall),
         ("Land", 0.42, 14, False, land), ("Wave", 2.0, 40, False, wave), ("Push", 0.55, 20, False, push), ("Swim", 1.5, 36, True, swim)]

# In the order build() first uses them, so primitive and material numbers match.
MATERIALS = {"suit": ([0.09, 0.1, 0.13, 1], 0.1, 0.72, None), "shell": ([0.86, 0.87, 0.9, 1], 0.05, 0.38, None), "accent": ([1.0, 0.36, 0.04, 1], 0.1, 0.42, None),
             "visor": ([0.02, 0.05, 0.07, 1], 0.3, 0.12, [0.03, 0.42, 0.55])}


def write(path):
    m = build()
    normals = m.normals()
    blob = bytearray()
    views, accessors = [], []

    def add(data, kind, component, count, **more):
        while len(blob) % 4:
            blob.append(0)
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(data)})
        blob.extend(data)
        accessors.append({"bufferView": len(views) - 1, "componentType": component, "count": count, "type": kind, **more})
        return len(accessors) - 1

    def floats(rows, kind, **more):
        flat = [x for r in rows for x in (r if isinstance(r, (tuple, list)) else (r,))]
        return add(struct.pack(f"<{len(flat)}f", *flat), kind, 5126, len(rows), **more)

    count = len(m.positions)
    joints, weights = bytearray(), []
    for w in m.weights:
        items = [(INDEX[b], k) for b, k in w.items()] + [(0, 0.0)] * 4
        joints += bytes(i for i, _ in items[:4])
        weights.append(tuple(k for _, k in items[:4]))
    attributes = {"POSITION": floats(m.positions, "VEC3", min=[min(p[k] for p in m.positions) for k in range(3)], max=[max(p[k] for p in m.positions) for k in range(3)]),
                  "NORMAL": floats(normals, "VEC3"), "JOINTS_0": add(bytes(joints), "VEC4", 5121, count), "WEIGHTS_0": floats(weights, "VEC4")}
    names = list(MATERIALS)
    assert list(m.faces) == names
    primitives = []
    for material, faces in m.faces.items():
        flat = [i for f in faces for i in f]
        primitives.append({"attributes": attributes, "indices": add(struct.pack(f"<{len(flat)}I", *flat), "SCALAR", 5125, len(flat)), "material": names.index(material)})
    inverse = floats([(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -WORLD[b[0]][0], -WORLD[b[0]][1], -WORLD[b[0]][2], 1) for b in BONES], "MAT4")

    animations = []
    for name, seconds, keys, loops, pose_at in CLIPS:
        times = [seconds * k / keys for k in range(keys + 1)]
        input_ = floats(times, "SCALAR", min=[0], max=[seconds])
        rotations = {b[0]: [] for b in BONES}
        hips = []
        for k in range(keys + 1):
            pose, lift = pose_at(k / keys)
            for b in rotations:
                rotations[b].append(quat(*pose.get(b, (0, 0, 0))))
            # The supporting foot stays on the ground, whatever the legs do.
            hips.append((0, WORLD["Hips"][1] if lift is None else lift - lowest(pose), 0))
        samplers, channels = [], []
        for b, rows in rotations.items():
            samplers.append({"input": input_, "output": floats(rows, "VEC4")})
            channels.append({"sampler": len(samplers) - 1, "target": {"node": INDEX[b] + 1, "path": "rotation"}})
        samplers.append({"input": input_, "output": floats(hips, "VEC3")})
        channels.append({"sampler": len(samplers) - 1, "target": {"node": 1, "path": "translation"}})
        animations.append({"name": name, "samplers": samplers, "channels": channels})

    nodes = [{"name": "Body", "mesh": 0, "skin": 0}]
    for name, _, offset in BONES:
        node = {"name": name, "translation": list(offset)}
        children = [INDEX[c[0]] + 1 for c in BONES if c[1] == name]
        if children:
            node["children"] = children
        nodes.append(node)
    materials = []
    for name, (color, metal, rough, glow) in MATERIALS.items():
        entry = {"name": name, "pbrMetallicRoughness": {"baseColorFactor": color, "metallicFactor": metal, "roughnessFactor": rough}}
        if glow:
            entry["emissiveFactor"] = glow
        materials.append(entry)
    document = {"asset": {"version": "2.0", "generator": "tools/make_character.py"}, "scene": 0, "scenes": [{"nodes": [0, 1]}], "nodes": nodes, "meshes": [{"primitives": primitives}],
                "skins": [{"joints": [i + 1 for i in range(len(BONES))], "inverseBindMatrices": inverse}], "materials": materials, "animations": animations,
                "buffers": [{"byteLength": len(blob)}], "bufferViews": views, "accessors": accessors}
    text = json.dumps(document, separators=(",", ":")).encode()
    text += b" " * (-len(text) % 4)
    blob += b"\0" * (-len(blob) % 4)
    with open(path, "wb") as f:
        f.write(struct.pack("<4sII", b"glTF", 2, 28 + len(text) + len(blob)) + struct.pack("<I4s", len(text), b"JSON") + text + struct.pack("<I4s", len(blob), b"BIN\0") + blob)
    print(f"{path}: {count} vertices, {sum(len(f) for f in m.faces.values())} triangles, {len(BONES)} bones, {len(CLIPS)} clips")


if __name__ == "__main__":
    write(sys.argv[1] if len(sys.argv) > 1 else "character.glb")
