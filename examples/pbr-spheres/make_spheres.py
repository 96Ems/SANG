import math
import json, struct, zlib, sys, math, random, os

OUT = sys.argv[1]
W = 256

def png(w, h, px):
    # px: bytes RGB, row-major
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw += px[y * w * 3:(y + 1) * w * 3]
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")

def tex(fn):
    px = bytearray()
    for y in range(W):
        for x in range(W):
            r, g, b = fn(x, y)
            px += bytes((max(0, min(255, int(r))), max(0, min(255, int(g))), max(0, min(255, int(b)))))
    return png(W, W, bytes(px))

rnd = random.Random(7)
noise = [[rnd.random() for _ in range(64)] for _ in range(64)]

# MR textures: R unused, G = roughness, B = metallic (glTF convention)
def mr_rough_metal(x, y):
    n = noise[(y // 4) % 64][(x // 4) % 64]
    return (0, 110 + 110 * n, 255)            # roughness 0.43..0.86, metal
def mr_polished(x, y):
    return (0, 14, 255)                       # roughness ~0.06, metal
def mr_paint(x, y):
    return (0, 90, 0)                         # roughness ~0.35, dielectric
def mr_wet(x, y):
    tile = ((x // 32) + (y // 32)) % 2
    return (0, 12 if tile else 26, 0)         # puddles: glossy, dielectric
# occlusion: R = ao, dark grooves in a grid
def occ(x, y):
    g = (x % 64) < 6 or (y % 64) < 6
    return (70 if g else 255, 0, 0)
# emissive: neon stripes, sRGB colour
def emis(x, y):
    if os.environ.get('EMISSOLID'): return (255, 40, 170)
    s = ((x + y) // 16) % 4 == 0
    return (255, 40, 170) if s else (0, 0, 0)

images = [tex(mr_wet), tex(occ), tex(emis)]
# texture index = image index (one texture per image, sampler default)

pos = []; nor = []; uv = []; idx = []
prims = []

# UV sphere; triangles wound so the normal points outward (checked against n = e_phi x e_theta).
def sphere(cx, cy, cz, r, mat, lat=24, lon=40):
    base = len(pos)
    indices = []
    for i in range(lat + 1):
        th = math.pi * i / lat
        for j in range(lon + 1):
            ph = 2 * math.pi * j / lon
            nx = math.sin(th) * math.cos(ph); ny = math.cos(th); nz = math.sin(th) * math.sin(ph)
            pos.append((cx + r * nx, cy + r * ny, cz + r * nz)); nor.append((nx, ny, nz)); uv.append((j / lon, i / lat))
    for i in range(lat):
        for j in range(lon):
            a = base + i * (lon + 1) + j; b = a + lon + 1
            indices += [a, a + 1, b, a + 1, b + 1, b]
    prims.append((base, len(pos) - base, indices, mat))

def quad_ground(x0, x1, z0, z1, mat, rep):
    base = len(pos)
    for (x, z), u in zip([(x0, z0), (x1, z0), (x1, z1), (x0, z1)], [(0, 0), (rep, 0), (rep, rep), (0, rep)]):
        pos.append((x, 0.0, z)); nor.append((0, 1, 0)); uv.append(u)
    prims.append((base, 4, [base, base + 2, base + 1, base, base + 3, base + 2], mat))

# Materials (index = primitive order):
# 0-4 metal, roughness 0, 0.25, 0.5, 0.75, 1 (row A, left to right)
# 5 dielectric smooth, 6 dielectric rough, 7 paint, 8 neon emissive, 9 occluded metal, 10 wet ground
quad_ground(-3.0, 3.0, -2.2, 2.2, 10, 4)
# Row A (back): metal roughness 0 -> 1, left to right.
for k, x in enumerate([-1.6, -0.8, 0.0, 0.8, 1.6]):
    sphere(x, 0.35, 0.0, 0.35, k)
# Row B (front): smooth plastic, rough plastic, paint, neon, occluded metal.
sphere(-1.6, 0.35, 1.0, 0.35, 5)
sphere(-0.8, 0.35, 1.0, 0.35, 6)
sphere(0.0, 0.35, 1.0, 0.35, 7)
sphere(0.8, 0.35, 1.0, 0.35, 8)
sphere(1.6, 0.35, 1.0, 0.35, 9)

# binary buffer
blob = bytearray()
def put(data):
    while len(blob) % 4: blob.append(0)
    off = len(blob); blob.extend(data); return off

n = len(pos)
bviews = []
accessors = []
def view(data, target=None):
    off = put(data)
    v = {"buffer": 0, "byteOffset": off, "byteLength": len(data)}
    if target: v["target"] = target
    bviews.append(v); return len(bviews) - 1
def acc(bv, ct, count, typ, extra=None):
    a = {"bufferView": bv, "componentType": ct, "count": count, "type": typ}
    if extra: a.update(extra)
    accessors.append(a); return len(accessors) - 1

bv_pos = view(b"".join(struct.pack("<3f", *p) for p in pos), 34962)
bv_nor = view(b"".join(struct.pack("<3f", *v) for v in nor), 34962)
bv_uv = view(b"".join(struct.pack("<2f", *u) for u in uv), 34962)
bv_jnt = view(b"".join(struct.pack("<4B", 0, 0, 0, 0) for _ in pos), 34962)
bv_wgt = view(b"".join(struct.pack("<4f", 1.0, 0.0, 0.0, 0.0) for _ in pos), 34962)
bv_ibm = view(struct.pack("<16f", 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1))
A_POS = acc(bv_pos, 5126, n, "VEC3", {"min": [min(p[i] for p in pos) for i in range(3)], "max": [max(p[i] for p in pos) for i in range(3)]})
A_NOR = acc(bv_nor, 5126, n, "VEC3")
A_UV = acc(bv_uv, 5126, n, "VEC2")
A_JNT = acc(bv_jnt, 5121, n, "VEC4")
A_WGT = acc(bv_wgt, 5126, n, "VEC4")
A_IBM = acc(bv_ibm, 5126, 1, "MAT4")
bv_t = view(struct.pack("<2f", 0.0, 1.0))
bv_tv = view(struct.pack("<6f", 0,0,0, 0,0,0))
A_T = acc(bv_t, 5126, 2, "SCALAR", {"min": [0.0], "max": [1.0]})
A_TV = acc(bv_tv, 5126, 2, "VEC3")

all_idx = []
ranges = []
for base, cnt, ind, mat in prims:
    ranges.append((len(all_idx), len(ind), mat))
    all_idx += ind
bv_idx = view(b"".join(struct.pack("<I", i) for i in all_idx), 34963)

img_bv = [view(im) for im in images]

meshprims = []
for start, count, mat in ranges:
    a = acc(bv_idx, 5125, count, "SCALAR", {"byteOffset": start * 4})
    meshprims.append({"attributes": {"POSITION": A_POS, "NORMAL": A_NOR, "TEXCOORD_0": A_UV, "JOINTS_0": A_JNT, "WEIGHTS_0": A_WGT},
                      "indices": a, "material": mat, "mode": 4})

T = lambda i: {"index": i}
def M(name, base, metal, rough, mr_texture=None, **kw):
    pbr = {"baseColorFactor": base, "metallicFactor": metal, "roughnessFactor": rough}
    # metallicRoughnessTexture belongs to pbrMetallicRoughness; the others are material-level.
    if mr_texture is not None: pbr["metallicRoughnessTexture"] = mr_texture
    m = {"name": name, "pbrMetallicRoughness": pbr}
    m.update(kw)
    return m
OCC = {"occlusionTexture": {"index": 1, "strength": 1.0}}
materials = [
    M("metal_r00", [1.0, 0.78, 0.34, 1.0], 1.0, 0.0),
    M("metal_r025", [1.0, 0.78, 0.34, 1.0], 1.0, 0.25),
    M("metal_r050", [1.0, 0.78, 0.34, 1.0], 1.0, 0.5),
    M("metal_r075", [1.0, 0.78, 0.34, 1.0], 1.0, 0.75),
    M("metal_r100", [1.0, 0.78, 0.34, 1.0], 1.0, 1.0),
    M("plastic_smooth", [0.85, 0.85, 0.85, 1.0], 0.0, 0.05),
    M("plastic_rough", [0.85, 0.85, 0.85, 1.0], 0.0, 0.9),
    M("paint", [0.8, 0.08, 0.06, 1.0], 0.0, 0.35),
    M("neon", [0.04, 0.04, 0.05, 1.0], 0.0, 0.4, emissiveTexture=T(2), emissiveFactor=[1.0, 1.0, 1.0]),
    M("metal_occluded", [0.9, 0.9, 0.92, 1.0], 1.0, 0.2, **OCC),
    M("wet_ground", [0.18, 0.2, 0.24, 1.0], 0.0, 1.0, mr_texture=T(0), occlusionTexture={"index": 1, "strength": 0.5}),
]
gltf = {
    "asset": {"version": "2.0", "generator": "gen16-spheres"},
    "scene": 0,
    "scenes": [{"nodes": list(range(len(meshprims) + 1))}],
    "nodes": [{"mesh": i, "skin": 0} for i in range(len(meshprims))] + [{"name": "root"}],
    "skins": [{"joints": [len(meshprims)], "inverseBindMatrices": A_IBM}],
    "animations": [{"channels": [{"sampler": 0, "target": {"node": len(meshprims), "path": "translation"}}], "samplers": [{"input": A_T, "output": A_TV, "interpolation": "LINEAR"}]}],
    "meshes": [{"primitives": [mp]} for mp in meshprims],
    "materials": materials,
    "textures": [{"source": i} for i in range(len(images))],
    "images": [{"mimeType": "image/png", "bufferView": b} for b in img_bv],
    "accessors": accessors,
    "bufferViews": bviews,
    "buffers": [{"byteLength": len(blob)}],
}
js = json.dumps(gltf, separators=(",", ":")).encode()
while len(js) % 4: js += b" "
bl = bytes(blob)
while len(bl) % 4: bl += b"\x00"
total = 12 + 8 + len(js) + 8 + len(bl)
with open(OUT, "wb") as f:
    f.write(struct.pack("<III", 0x46546C67, 2, total))
    f.write(struct.pack("<II", len(js), 0x4E4F534A)); f.write(js)
    f.write(struct.pack("<II", len(bl), 0x004E4942)); f.write(bl)
print("ok", OUT, total)
