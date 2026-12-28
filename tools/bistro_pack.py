#!/usr/bin/env python3
# assimp .gltf (dds-by-uri) -> conformant PBR .glb (embedded PNG).
# Rule: BaseColor->baseColorTexture(sRGB), Normal->normalTexture(DX -Y green flipped to
#       glTF/OpenGL +Y; 2026-12-28 起真的执行 negate green，不再依赖 sidecar normal_convention),
#       Specular(R:AO G:rough B:metal)->metallicRoughnessTexture + occlusionTexture.
# Emissive fix (2026-09-29): emissiveTexture was in NEITHER the referenced set NOR the
# index-remap loop, so emissive images were never packed and the stale index pointed at a
# re-ordered image (Bistro's 1x1 constant _Specular.dds (0,188,0) -> green emissive).
# Metadata backfill (2026-09-13): assimp FBX importer drops Source2 blend/double-sided
# semantics (output = 132x OPAQUE, doubleSided=0), but leaf-texture alpha cutouts and
# material names (".DoubleSided") survive -> restore STANDARD glTF fields here:
#   doubleSided  : material name contains ".DoubleSided"
#   MASK + cutoff: baseColor PNG alpha non-trivial (PIL scan; no PIL -> skip MASK)
#   KHR_materials_emissive_strength: on emissive materials. EMISSIVE_STRENGTH below is a
#     baseline look-dev value, NOT the official one: the official global multiplier
#     (`emissiveFactor *= 1000`) lives in the scene's .pyscene -> step 3c multiplies it onto
#     this baseline (Wine + --pyscene => strength 1000.0).
# Falcor .pyscene backfill (2026-11-21, `--pyscene X.pyscene`): the lines above only recover
# what survives the FBX round-trip. The official material parameters that FBX cannot carry
# at all (specularTransmission / IOR / volumeAbsorption / nestedPriority, glass doubleSided,
# and the global `emissiveFactor *= 1000`) live ONLY in the scene's .pyscene. Parsing + the
# Falcor->glTF mapping are a separate module: tools/pyscene_materials.py (ast-based, no exec).
# Omitting --pyscene leaves this script's behaviour byte-identical to before.
# Per-material emissive calibration (2026-12-28, `--emissive-strength NAME=VALUE` repeatable):
# overrides KHR_materials_emissive_strength.emissiveStrength with the final calibrated value
# after --pyscene has applied its global multiplier. Exact material name required (1 hit);
# missing/duplicate/non-emissive/non-finite/negative = hard failure.
import sys, os, json, struct, subprocess, tempfile, math

# Tangent baking (2026-09-13, plan A): assimp glTF exporter never writes the core
# TANGENT attribute (verified: default export, WEBCGL_GLTF_TANGENTS cfg, via-FBX round
# trip -- all produce POSITION/NORMAL/TEXCOORD_0 only). Bistro has normal maps but no
# tangents -> engine was forced into screen-space-derivative TBN, which degenerates at
# grazing angles (det->0, specular salt noise). We bake SMOOTH TANGENTS HERE instead
# (Lengyel per-triangle Jacobian + per-vertex accumulate + Gram-Schmidt, same family as
# Filament's CPU TangentSpaceMesh fallback) and emit glTF 2.0 CORE attribute TANGENT
# (vec3 float32). Handedness W is NOT in glTF core (spec: infer from geometry) -- the
# engine loader derives it per-triangle from the uv Jacobian sign, so we deliberately
# do not need to store it. Degenerate/uv-less primitives fall back to Frisvad analytic
# basis so every baked vertex gets a unit tangent perpendicular to its normal.
# 自发光强度（2026-09-29 由 4.0 归位到 1.0，见下）：
#   曾经填 4.0（官方 Falcor 强度未在 .pyscene/README 公布，纯猜值），而 forward 的
#   model_light.frag.slang 又用 `emission * (1.0/4.0)` 把它除回去 —— 一来一回正好抵消，
#   净效果 = glTF 原值 0.5。那个 ×1/4 的代价是**只有 forward 有**：deferred 的
#   model_pbr_ibl.frag.slang 与共用的 model_vegetation.frag.slang 都是原样加，
#   于是同一份资产在两条路径上自发光差 4 倍 = D1 对等破口（批 11.0c 修掉）。
#   1.0 = 不加强（= glTF 原值语义），三条路径同值，对等成立。
#   （注：forward 路已随图变体收敛刀②.2 删除，本段是当年 D1 对等修复的历史论证；
#    今天 ×1/4 只剩 deferred light.frag 的光源类分支一处。）
EMISSIVE_STRENGTH = 1.0   # engine loader premultiplies into emissiveFactor
                          # （`--pyscene` 传了时，官方全局倍率会乘在这个基准上 → Wine = 1000.0）
# Wet-pavement roughness 缩放（2026-09-29）：effective = 本值 × ORM.G(0.737) ≈ 0.12（水膜）。
# 逐条依据见下方 roughnessFactor 处的注释。
WET_ROUGHNESS_SCALE = 0.163
ALPHA_CUTOFF = 0.5        # glTF default

USAGE = ("usage: pack.py OUT.gltf TEXTURE_DIR OUT.glb [MAXSIDE] [--pyscene X.pyscene] "
         "[--emissive-strength NAME=VALUE ...]")

# 先从参数里摘掉可选开关，剩下按原样当位置参数读 ⟹ 不传时后面的代码路径与改动前相同。
argv = sys.argv[1:]
PYSCENE = None
EMISSIVE_OVERRIDES = []
i = 0
positional = []
while i < len(argv):
    a = argv[i]
    if a == "--pyscene":
        if i + 1 >= len(argv):
            print(USAGE)
            print("FAIL: --pyscene 后面要跟一个 .pyscene 路径")
            sys.exit(2)
        PYSCENE = argv[i + 1]
        i += 2
        continue
    if a == "--emissive-strength":
        if i + 1 >= len(argv) or "=" not in argv[i + 1]:
            print(USAGE)
            print("FAIL: --emissive-strength 后面要跟 NAME=VALUE（材质精确名=非负有限数）")
            sys.exit(2)
        name, raw = argv[i + 1].split("=", 1)
        try:
            value = float(raw)
        except ValueError:
            print(f"FAIL: --emissive-strength {name}={raw!r} 不是数字")
            sys.exit(2)
        if not name or not math.isfinite(value) or value < 0.0:
            print(f"FAIL: --emissive-strength {name}={raw!r} 非法（名字非空、值非负有限）")
            sys.exit(2)
        if any(n == name for n, _ in EMISSIVE_OVERRIDES):
            print(f"FAIL: --emissive-strength 材质 {name!r} 重复登记")
            sys.exit(2)
        EMISSIVE_OVERRIDES.append((name, value))
        i += 2
        continue
    if a.startswith("--"):
        print(USAGE)
        print(f"FAIL: 不认识的参数 {[a]}")
        sys.exit(2)
    positional.append(a)
    i += 1
argv = positional
if len(argv) < 3:
    print(USAGE)
    sys.exit(2)
GLTF, TEXDIR, OUTGLB = argv[0], argv[1], argv[2]
MAXSIDE = int(argv[3]) if len(argv) > 3 else 0

g = json.load(open(GLTF, "r"))
geombin = os.path.join(os.path.dirname(GLTF), "out.bin")
geom = open(geombin, "rb").read()

images = g["images"]
materials = g["materials"]

def uri_to_src(u):
    # 大小写兜底（2026-10-15，ZeroDay/MEASURE_ONE 首转实测）：FBX 里引用 `tex\floor_BaseColor.dds`
    # 而磁盘上是 `FLOOR_BaseColor.dds`——作者机是 Windows（大小写不敏感）⟹ 这个洞只在 Linux 暴露，
    # 且**只有两张图**中招（同目录其余 736 张精确命中），所以不是"整个资产路径风格不同"。
    # 精确名命中优先；不中才在同目录按大小写不敏感找一次；再不中交回精确路径让调用方报 MISSING。
    name = os.path.basename(u.replace("\\", "/"))
    exact = os.path.join(TEXDIR, name)
    if os.path.exists(exact):
        return exact
    low = name.lower()
    for entry in sorted(os.listdir(TEXDIR)):
        if entry.lower() == low:
            return os.path.join(TEXDIR, entry)
    return exact

# 1. Decide per-image output kind + role, collect referenced indices.
#    Determine role by filename tag (authoritative from Bistro naming convention).
kind = {}   # idx -> 'base'|'normal'|'spec'|'other'
for i, im in enumerate(images):
    s = os.path.basename(im.get("uri", "")).lower()
    if "_normal" in s: kind[i] = "normal"
    elif "_specular" in s: kind[i] = "spec"
    elif "_basecolor" in s: kind[i] = "base"
    else: kind[i] = "other"

# 2. Rewire materials: attach metallicRoughness+occlusion from specular, factors->1,
#    drop KHR_materials_specular. Collect referenced image indices.
referenced = set()
for m in materials:
    p = m.setdefault("pbrMetallicRoughness", {})
    spec_idx = None
    ext = m.get("extensions", {})
    if "KHR_materials_specular" in ext:
        st = ext["KHR_materials_specular"].get("specularTexture")
        if st: spec_idx = st["index"]
        del ext["KHR_materials_specular"]
        if not ext: del m["extensions"]
    if spec_idx is not None:
        p["metallicRoughnessTexture"] = {"index": spec_idx}
        m["occlusionTexture"] = {"index": spec_idx}
        p["metallicFactor"] = 1.0
        # Wet-pavement look-dev (2026-09-29): Bistro 的 *_Specular.dds 是 16x16 常量
        # (0,188,0) -> ORM 的 G 通道恒 0.737，**wet 与 dry 材质的 PBR 参数逐字节相同**
        # （README/README 未发布湿面数据，官方参考图是 Falcor 路径追踪）。湿沥青/湿石板
        # 的物理近似 = 一层水膜 = roughness 大幅下降，于是这里给名字含 "_Wet" 的材质
        # 一个 roughness 缩放：effective = WET_ROUGHNESS_SCALE * 0.737 = 0.12。
        #
        # 为什么是 0.12 而非更镜面：实测路面带 p90 在 effective roughness
        # 0.221 / 0.120 / 0.059 三档分别是 197.0 / 197.3 / 197.0 —— **0.12 就到平台期**。
        # 因为没有 SSR/局部反射，能被反射的只有 IBL cubemap 的高 mip（近似均匀天空辉光），
        # 再锐化也反射不出任何新信息。这是无 SSR 的已知代价，不是调参没调到位。
        #
        # 已知残留偏差（未做，需 shader 侧 wetness 通道）：真实湿面会**同时**压暗漫反射
        # （水填进微观凹凸），这里只加高光、不压暗，故湿区整体比官方略"亮而奶"，
        # 缺湿面特有的暗部对比。补它需要 per-material 的 wetness 分量进 scene data
        # （draw data schema 扩列 = 反射管线改动），列 Phase 12 候选。
        p["roughnessFactor"] = (WET_ROUGHNESS_SCALE if "_Wet" in (m.get("name") or "")
                                else 1.0)
    if p.get("baseColorTexture"): referenced.add(p["baseColorTexture"]["index"])
    if m.get("normalTexture"): referenced.add(m["normalTexture"]["index"])
    # emissiveTexture 同样要收：漏了则贴图不打包，且 step 5 的索引 remap 拿不到映射，
    # emissiveTexture.index 会保留旧下标、指向重排后的另一张图（Bistro 的
    # *_Specular.dds 是 1x1 常量 (0,188,0) → 自发光纯绿，2026-09-29 实测 10 个材质受害）
    if m.get("emissiveTexture"): referenced.add(m["emissiveTexture"]["index"])
    if spec_idx is not None: referenced.add(spec_idx)

# 2b. Shared BIN tail allocator: geometry (padded to 4) + tangent chunks + png chunks.
#     All appended chunks are 4-byte aligned (float32 accessors require it).
cur = len(geom)
cur = (cur + 3) & ~3
tail_chunks = []   # bytes (already padded), in bufferView order

def append_bv(blob):
    """Append a 4-aligned chunk to the BIN tail, return its new bufferView index."""
    global cur
    pad = (-len(blob)) & 3
    g["bufferViews"].append({"buffer": 0, "byteOffset": cur, "byteLength": len(blob)})
    cur += len(blob) + pad
    tail_chunks.append(blob + b"\x00" * pad)
    return len(g["bufferViews"]) - 1

# ---- tangent baking (see header note) ----------------------------------------
import numpy as np

_CT = {5120: "<i1", 5121: "<u1", 5122: "<i2", 5123: "<u2",
       5125: "<u4", 5124: "<i4", 5126: "<f4"}
_NC = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}

def read_acc(ai):
    """Read an accessor as (count, ncomp) float/int numpy array (strided bv aware)."""
    a = g["accessors"][ai]
    bv = g["bufferViews"][a["bufferView"]]
    dt = np.dtype(_CT[a["componentType"]])
    n, c = a["count"], _NC[a["type"]]
    base = bv.get("byteOffset", 0)
    if a.get("normalized"):
        raise ValueError("normalized accessors unexpected here")
    if "byteStride" in bv:
        item = dt.itemsize
        raw = np.frombuffer(geom, dtype=dt, count=(len(geom) - base) // item)
        arr = np.lib.stride_tricks.as_strided(
            raw, shape=(n, c), strides=(bv["byteStride"], item))
    else:
        arr = np.frombuffer(geom, dtype=dt, count=n * c, offset=base).reshape(n, c)
    return np.array(arr, copy=True)

def frisvad(n):
    """Frisvad 2012 analytic ONB tangent (vectorized): unit t perpendicular to unit n."""
    nx, ny, nz = n[:, 0], n[:, 1], n[:, 2]
    out = np.empty_like(n)
    sing = nz < -0.9999999
    out[sing] = (0.0, -1.0, 0.0)
    reg = ~sing
    # 2026-10-01 修（黑面 bug 同源，两版记忆公式都已证伪）：
    # ① 原式 1/(1-nz) 奇点在 nz=+1（guard 守的是 -1，方向反了）→ nz=+1 顶点得 NaN 切线；
    # ② -1/(nz+1) NaN 安全但正交性错（靠 shader 端 Gram-Schmidt 兜）。
    # 真式 a = 1/(1+nz)：构造即单位长且 ⟂ n（worst |dot| 2e-14），奇点 -1 已被 sing 排除。
    a = 1.0 / (1.0 + nz[reg])
    b = -nx[reg] * ny[reg] * a
    out[reg, 0] = 1.0 - nx[reg] * nx[reg] * a
    out[reg, 1] = b
    out[reg, 2] = -nx[reg]
    return out / np.maximum(np.linalg.norm(out, axis=1, keepdims=True), 1e-30)

def bake_tangents():
    """For every primitive with POSITION+NORMAL+TEXCOORD_0+indices and no TANGENT:
    Lengyel smooth tangents -> core TANGENT accessor. Returns (n_baked, n_skip)."""
    n_baked = n_skip = 0
    for mesh in g["meshes"]:
        for prim in mesh["primitives"]:
            at = prim["attributes"]
            if "TANGENT" in at or "POSITION" not in at or "NORMAL" not in at \
               or "TEXCOORD_0" not in at or "indices" not in prim:
                n_skip += 1
                continue
            pos = read_acc(at["POSITION"]).astype(np.float64)
            nrm = read_acc(at["NORMAL"]).astype(np.float64)
            uv = read_acc(at["TEXCOORD_0"]).astype(np.float64)
            idx = read_acc(prim["indices"]).astype(np.int64).reshape(-1, 3)
            n_v = pos.shape[0]
            e1 = pos[idx[:, 1]] - pos[idx[:, 0]]
            e2 = pos[idx[:, 2]] - pos[idx[:, 0]]
            s1 = uv[idx[:, 1]] - uv[idx[:, 0]]
            s2 = uv[idx[:, 2]] - uv[idx[:, 0]]
            det = s1[:, 0] * s2[:, 1] - s2[:, 0] * s1[:, 1]
            valid = np.abs(det) > 1e-12
            r = np.where(valid, 1.0 / np.where(valid, det, 1.0), 0.0)[:, None]
            T = (e1 * s2[:, 1:2] - e2 * s1[:, 1:2]) * r          # (m,3) per-triangle
            B = (e2 * s1[:, 0:1] - e1 * s2[:, 0:1]) * r
            wtri = np.sign(np.einsum("ij,ij->i", np.cross(nrm[idx[:, 0]], T), B))
            wtri[~valid] = 0.0
            flat = idx.ravel()
            Trep = np.repeat(T, 3, axis=0)
            Tacc = np.stack([np.bincount(flat, Trep[:, k], minlength=n_v)
                             for k in range(3)], axis=1)
            gs = Tacc - nrm * np.einsum("ij,ij->i", nrm, Tacc)[:, None]  # Gram-Schmidt
            bad = np.linalg.norm(gs, axis=1) < 1e-12                     # no valid tri
            if bad.any():
                gs[bad] = frisvad(nrm[bad] / np.maximum(
                    np.linalg.norm(nrm[bad], axis=1, keepdims=True), 1e-30))
            tan = gs / np.maximum(np.linalg.norm(gs, axis=1, keepdims=True), 1e-30)
            bv = append_bv(np.ascontiguousarray(tan, dtype="<f4").tobytes())
            at["TANGENT"] = len(g["accessors"])
            g["accessors"].append({"bufferView": bv, "componentType": 5126,
                                   "count": int(n_v), "type": "VEC3"})
            n_baked += 1
    return n_baked, n_skip

n_tan, n_tan_skip = bake_tangents()

# 3. Transcode each referenced dds -> png, build new image entries + bin chunks.
new_images = []
old2new = {}
tmp = tempfile.mkdtemp()

def run_ff(inp, outp, flip):
    vf = []
    if flip:
        # 法线贴图统一 glTF 标准 OpenGL +Y。Bistro 的源 *_Normal.dds 是 DirectX -Y，
        # 这里把绿通道按 1-g 翻转（只换分量，不重采样、不改 alpha/其余通道）。
        vf.append("negate=components=g")
    if MAXSIDE > 0:
        vf.append(f"scale={MAXSIDE}:{MAXSIDE}:force_original_aspect_ratio=decrease:flags=lanczos")
    cmd = ["ffmpeg", "-y", "-loglevel", "error", "-i", inp]
    if vf:
        cmd += ["-vf", ",".join(vf)]
    cmd += [outp]
    r = subprocess.run(cmd, capture_output=True, text=True)
    return r.returncode == 0

def has_real_alpha(png_blob):
    # baseColor alpha 非平凡判据：存在 <250 的像素（cutout 迹象）且存在 >5 的像素
    # （全 0 alpha 多半是误分类/掩码图而非 cutout）。PIL 缺失 = False（宁漏不错 MASK）。
    try:
        import io
        from PIL import Image
        im = Image.open(io.BytesIO(png_blob))
        if im.mode != "RGBA":
            return False
        ah = im.histogram()[3 * 256:4 * 256]  # RGBA -> alpha 直方图 256 bin
        return sum(ah[:250]) > 0 and sum(ah[3:]) > 0
    except Exception:
        return False

done = 0
failed = []       # 没能转成 PNG 的引用图（旧版只 print 不拦 ⟹ 后面 remap 抛 `KeyError: 46`，
                  # 症状与"脚本坏了"无法区分，2026-10-15 ZeroDay 首转踩到；下面就地退出并点名）
alpha_real = {}   # old image idx -> baseColor alpha 非平凡（MASK 判据）
for i in sorted(referenced):
    src = uri_to_src(images[i]["uri"])
    if not os.path.exists(src):
        print("MISSING", src); failed.append((i, "MISSING", src)); continue
    png = os.path.join(tmp, f"t{i}.png")
    if not run_ff(src, png, kind[i] == "normal"):
        print("FFMPEG FAIL", src); failed.append((i, "FFMPEG FAIL", src)); continue
    blob = open(png, "rb").read()
    new_images.append({"bufferView": append_bv(blob), "mimeType": "image/png"})
    old2new[i] = len(new_images) - 1
    if kind[i] == "base":
        alpha_real[i] = has_real_alpha(blob)
    done += 1

if failed:
    print(f"FAIL: {len(failed)}/{len(referenced)} 张被材质引用的贴图没能转成 PNG：")
    for i, why, src in failed:
        print(f"  image[{i}] {why}  {src}")
    print("不继续写 glb：漏一张就会让该材质的 texture.index 指向错图（旧版在此之后 KeyError，"
          "或更坏——写出一份只有 JSON 变了、贴图错位的 glb）。补素材/补大小写后重跑。")
    sys.exit(1)

# 3b. Metadata backfill (see header): MASK from baseColor alpha scan, doubleSided from
#     name, emissive strength on emissive materials. Runs BEFORE the index remap in step 5
#     (reads OLD base texture indices).
n_mask = n_ds = n_str = 0
for m in materials:
    name = (m.get("name") or "").lower()
    if ".doublesided" in name:
        m["doubleSided"] = True; n_ds += 1
    base = m.get("pbrMetallicRoughness", {}).get("baseColorTexture")
    if base and alpha_real.get(base["index"], False):
        m["alphaMode"] = "MASK"; m["alphaCutoff"] = ALPHA_CUTOFF; n_mask += 1
    if any(m.get("emissiveFactor", [0, 0, 0])) or "emissiveTexture" in m:
        m.setdefault("extensions", {})["KHR_materials_emissive_strength"] = \
            {"emissiveStrength": EMISSIVE_STRENGTH}
        n_str += 1
# extensionsUsed = 材质实际使用的扩展（step 5 统一重建——assimp 中间件 over-declare：
# specular 被本脚本删除、volume/ngon 从未出现在材质里，残留即 conformant 违规）

# 3c. Falcor .pyscene backfill（`--pyscene` 才跑；必须在 3b 之后 —— emissive 基准值由 3b 写、
#     这里按「原值 × 官方倍率」放大；也必须在 step 5 重建 extensionsUsed 之前）。
# 解析/映射的实现在 tools/pyscene_materials.py（那条职责见它的头注释），这里只做接线。
# 放在 if 里 import：不传 --pyscene 时本脚本连这个模块都不加载，改动前的路径保持零依赖。
if PYSCENE:
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from pyscene_materials import apply_to_gltf_materials, parse_pyscene
    data = parse_pyscene(PYSCENE)
    ps = apply_to_gltf_materials(materials, data, emissive_default=EMISSIVE_STRENGTH,
                                 warn=lambda msg: print(msg))
    print(f".pyscene {os.path.basename(PYSCENE)}: materials={len(data['materials'])} "
          f"emissive x{data['emissive_multiplier']:g} -> doubleSided={ps['doubleSided']} "
          f"factors={ps['factors']} ior={ps['ior']} transmission={ps['transmission']} "
          f"volume={ps['volume']} nested={ps['nested']} emissive={ps['emissive']} "
          f"skipped_in_pyscene={len(data['skipped'])}"
          + (f" missing_in_gltf={ps['missing']}" if ps["missing"] else ""))
    for line in data["skipped"]:
        print(f"  .pyscene {line}")

# 3d. 逐材质自发光强度标定（`--emissive-strength NAME=VALUE`，重复出现）：
#     覆盖 `KHR_materials_emissive_strength.emissiveStrength` 为最终值（不是乘在当前值上，
#     所以与 `--pyscene` 的全局倍率组合时传最终标定值）。名字按 glTF 材质精确匹配，
#     0 命中 / 重名 / 材质无自发光 = 直接失败（与 sidecar 的登记纪律同口径）。
n_emissive_override = 0
if EMISSIVE_OVERRIDES:
    by_name = {}
    for m in materials:
        by_name.setdefault(m.get("name"), []).append(m)
    for name, value in EMISSIVE_OVERRIDES:
        targets = by_name.get(name, [])
        if len(targets) != 1:
            print(f"FAIL: --emissive-strength 材质 {name!r} 精确命中 {len(targets)} 个（必须恰 1 个）")
            sys.exit(2)
        m = targets[0]
        if not (any(m.get("emissiveFactor", [0.0, 0.0, 0.0])) or "emissiveTexture" in m):
            print(f"FAIL: --emissive-strength 材质 {name!r} 没有自发光（emissiveFactor/emissiveTexture 均空）")
            sys.exit(2)
        m.setdefault("extensions", {})["KHR_materials_emissive_strength"] = \
            {"emissiveStrength": value}
        n_emissive_override += 1

# 4. Assemble BIN: geometry (padded) + png blobs.
geompad = (b"\x00" * ((-len(geom)) & 3))
bin_data = geom + geompad + b"".join(tail_chunks)
buffer0_len = len(bin_data)

# 5. Rewrite gltf JSON.
g["buffers"] = [{"byteLength": buffer0_len}]   # drop uri -> embedded
for m in materials:
    p = m.setdefault("pbrMetallicRoughness", {})
    def remap(d, k):
        if d.get(k): d[k]["index"] = old2new[d[k]["index"]]
    remap(p, "baseColorTexture")
    if p.get("metallicRoughnessTexture") and p["metallicRoughnessTexture"]["index"] in old2new:
        p["metallicRoughnessTexture"]["index"] = old2new[p["metallicRoughnessTexture"]["index"]]
    if m.get("normalTexture") and m["normalTexture"]["index"] in old2new:
        m["normalTexture"]["index"] = old2new[m["normalTexture"]["index"]]
    if m.get("emissiveTexture") and m["emissiveTexture"]["index"] in old2new:
        m["emissiveTexture"]["index"] = old2new[m["emissiveTexture"]["index"]]
    if m.get("occlusionTexture") and m["occlusionTexture"]["index"] in old2new:
        m["occlusionTexture"]["index"] = old2new[m["occlusionTexture"]["index"]]
g["images"] = new_images

used_exts = sorted({k for m in materials for k in m.get("extensions", {})})
if used_exts:
    g["extensionsUsed"] = used_exts
else:
    g.pop("extensionsUsed", None)
g.pop("extensionsRequired", None)

json_bytes = json.dumps(g, separators=(",", ":")).encode("utf-8")
json_bytes += b" " * ((-len(json_bytes)) & 3)
# strip samplers that referenced removed images? keep as-is (unused ok)

# 6. Write GLB.
total = 12 + 8 + len(json_bytes) + 8 + len(bin_data)
with open(OUTGLB, "wb") as f:
    f.write(struct.pack("<4sII", b"glTF", 2, total))
    f.write(struct.pack("<I4s", len(json_bytes), b"JSON"))
    f.write(json_bytes)
    f.write(struct.pack("<I4s", len(bin_data), b"BIN\x00"))
    f.write(bin_data)

print(f"OK wrote {OUTGLB}  {buffer0_len/1e6:.1f}MB  geom={len(geom)/1e6:.1f}MB  pngs={done}/{len(referenced)}  json={len(json_bytes)/1e6:.1f}MB")
print(f"backfill: MASK={n_mask} doubleSided={n_ds} emissive_strength={n_str} "
      f"override={n_emissive_override} (PIL={'yes' if alpha_real else 'no-scan'})")
print(f"tangents: baked={n_tan} skipped={n_tan_skip}")
if EMISSIVE_OVERRIDES:
    print("emissive overrides: " + ", ".join(f"{n}={v:g}" for n, v in EMISSIVE_OVERRIDES))
