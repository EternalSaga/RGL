#!/usr/bin/env python3
"""生成 two_story_interior 的 QA 配置：两份 CellMap v3 文档 + 两份场景档。

**stdlib-only、确定性**：同一输入连跑两次逐字节相同；不读时钟/随机数/环境。
输入是资产侧 scene_layout.py 的布局常量（抄在本文件下方的常量表里，带出处注释），
不是运行期真相；改资产布局后重跑本脚本即可。

用法（仓库根）：
    python3 tools/gen_interior_configs.py            # 写文件
    python3 tools/gen_interior_configs.py --check    # 只对账，不写（CI/复核用）

产出（全部相对仓库根）：
    qa/configs/interior_ground/data/cell_map_interior_ground.lua
    qa/configs/interior_ground/scenes/interior_ground.lua
    qa/configs/interior_upper/data/cell_map_interior_upper.lua
    qa/configs/interior_upper/scenes/interior_upper.lua

网格约定（与 docs/编辑器场景切换与实体脚本_plan.md §2.3 一致）：
    建筑外框 8 m × 6 m（scene_layout.OUTER），unit_meters = 0.25 ⟹ 32 × 24 格；
    网格 (0,0) 角 = 世界 (-4, -3)，行主序 index = z*width + x；
    一楼完成面 y=0.15（GROUND_FLOOR_WORLD_Y），二楼 y=3.35（UPPER_FLOOR_WORLD_Y），
    踢面 0.20 m（STAIR.rise）⟹ level_height = 0.20。

自检（失败即非零退出，不写半份文件）：
    - 三列 RLE 展开恰好 width*height 格，且 run 相邻值不同（canonical）；
    - placement id 唯一升序、足迹界内、两两不重叠；
    - link 端点界内、非自环、level 端点与 level 列一致、canonical 排序；
    - portal id 唯一升序、目标格界内且 level == level 列、radius > 0、target_scene 合法；
    - 目标场景的出生点不在该场景任一 portal 的 radius_m 内（防换场后原地再触发）。
"""

from __future__ import annotations

import argparse
import math
from pathlib import Path

# ---------------------------------------------------------------- 网格常量
WIDTH = 32
HEIGHT = 24
CELLS = WIDTH * HEIGHT
UNIT_METERS = 0.25
LEVEL_HEIGHT = 0.20
ORIGIN_X = -4.0
ORIGIN_Z = -3.0
GROUND_BASE_Y = 0.15
UPPER_BASE_Y = 3.35

# 楼梯条带（plan §2.3 / 本批任务书）：东侧直跑，x=27..30，z=21..7 由南向北，
# z=21 第 1 级 … z=7 第 15 级；z=22 是楼梯口前的地面格（level 0）。
STAIR_X0, STAIR_X1 = 27, 30
STAIR_Z_BOTTOM, STAIR_Z_TOP = 21, 7
STAIR_APPROACH_Z = 22

# ---------------------------------------------------------------- 资产 id
# 场景档 entities 的**首次出现序**（改顺序必须同步 scene.lua 的 play.hero_asset）。
GROUND_ASSET_IDS = {
    "interior_ground_floor": 0,
    "garden_courtyard": 1,
    "interior_table": 2,
    "interior_chair": 3,
    "interior_cabinet": 4,
    "interior_vase": 5,
    "interior_lamp_pendant": 6,
    "interior_lamp_table": 7,
    "village_hero": 8,
}
UPPER_ASSET_IDS = dict(GROUND_ASSET_IDS)
UPPER_ASSET_IDS.pop("interior_ground_floor")
UPPER_ASSET_IDS["interior_upper_floor"] = 0


# ---------------------------------------------------------------- 小工具
def num(value) -> str:
    """Lua 数字字面量：整数原样；浮点用 Python 最短往返表示并保证带小数点。

    与 C++ 侧 toLuaSource 的 `std::to_chars` 最短往返同一目标（本题的所有数都是
    二进制可精确表示或短十进制，两侧文本一致；--check 只对账本脚本自己的产物）。
    """
    if isinstance(value, int):
        return str(value)
    text = repr(float(value))
    if "e" in text or "E" in text:  # 本题不产生指数形态；出现即说明引入了新数
        raise ValueError(f"暂不支持指数形态的数字: {value!r}")
    if "." not in text:
        text += ".0"
    return text


def cell_index(x: int, z: int) -> int:
    return z * WIDTH + x


def cell_center_world(x: int, z: int) -> tuple[float, float]:
    """格心世界 x/z（与 mesh_play_rules::cellCenterWorld 同一公式）。"""
    return ORIGIN_X + (x + 0.5) * UNIT_METERS, ORIGIN_Z + (z + 0.5) * UNIT_METERS


def world_to_cell(world_x: float, world_z: float) -> tuple[float, float]:
    """世界坐标 → 连续格坐标（格边为整数；格心 = +0.5）。"""
    return (world_x - ORIGIN_X) / UNIT_METERS, (world_z - ORIGIN_Z) / UNIT_METERS


def rect_of(placement: dict) -> tuple[int, int, int, int]:
    """玩法足迹（yaw 90/270 交换 w/d，与 mesh_cell_map::footprintOf 一致）。"""
    swapped = placement["yaw"] in (90, 270)
    width = placement["d"] if swapped else placement["w"]
    depth = placement["w"] if swapped else placement["d"]
    return placement["x"], placement["z"], width, depth


def rects_overlap(a, b) -> bool:
    ax, az, aw, ad = a
    bx, bz, bw, bd = b
    return ax < bx + bw and bx < ax + aw and az < bz + bd and bz < az + ad


def rle(column: list[int]) -> list[list[int]]:
    runs: list[list[int]] = []
    for value in column:
        if runs and runs[-1][0] == value:
            runs[-1][1] += 1
        else:
            runs.append([value, 1])
    return runs


def expand(runs: list[list[int]]) -> list[int]:
    out: list[int] = []
    for value, count in runs:
        out.extend([value] * count)
    return out


# ---------------------------------------------------------------- 文档模型
def make_doc(base_y: float) -> dict:
    return {
        "base_y": base_y,
        "level": [0] * CELLS,
        "flags": [0] * CELLS,
        "terrain": [0] * CELLS,
        "placements": [],
        "links": [],  # (from, from_level, to, to_level, kind)
        "portals": [],
    }


def mark_walkable(doc: dict, x0: int, z0: int, x1: int, z1: int) -> None:
    """闭区间矩形标 Walkable=1。"""
    for z in range(z0, z1 + 1):
        for x in range(x0, x1 + 1):
            doc["flags"][cell_index(x, z)] |= 1


def add_placement(doc: dict, *, pid: int, asset: int, x: int, z: int, w: int, d: int,
                  level: int = 0, yaw: int = 0, scale: float = 1.0) -> dict:
    placement = {"id": pid, "asset": asset, "x": x, "z": z, "w": w, "d": d,
                 "level": level, "yaw": yaw, "scale": scale}
    doc["placements"].append(placement)
    return placement


def snap_placement(doc: dict, *, source_cx: float, source_cz: float, w: int, d: int,
                   yaw: int, margin: int = 1) -> tuple[int, int]:
    """把源 AABB 中心的连续格坐标吸附成最小角，并夹在 margin..width-margin 内。"""
    rect_w, rect_d = (d, w) if yaw in (90, 270) else (w, d)
    x = int(round(source_cx - rect_w / 2.0))
    z = int(round(source_cz - rect_d / 2.0))
    x = max(margin, min(x, WIDTH - margin - rect_w))
    z = max(margin, min(z, HEIGHT - margin - rect_d))
    return x, z


def nearest_free_footprint(doc: dict, source_cx: float, source_cz: float, w: int,
                           d: int, margin: int = 1) -> tuple[int, int]:
    """离源中心最近的不重叠足迹；并列按 (距离², z, x) 决胜 = 确定性。"""
    occupied = [rect_of(p) for p in doc["placements"]]
    best_key = None
    best = None
    for z in range(margin, HEIGHT - margin - d + 1):
        for x in range(margin, WIDTH - margin - w + 1):
            rect = (x, z, w, d)
            if any(rects_overlap(rect, other) for other in occupied):
                continue
            center_x = x + w / 2.0
            center_z = z + d / 2.0
            key = ((center_x - source_cx) ** 2 + (center_z - source_cz) ** 2, z, x)
            if best_key is None or key < best_key:
                best_key, best = key, (x, z)
    if best is None:
        raise AssertionError("找不到空余足迹")
    return best


def add_portal(doc: dict, *, pid: int, x: int, z: int, level: int, radius_m: float,
               target_scene: str, spawn_position, spawn_target,
               camera_mode: str = "fps") -> dict:
    portal = {
        "id": pid,
        "x": x,
        "z": z,
        "level": level,
        "trigger": "interact",
        "radius_m": radius_m,
        "target_scene": target_scene,
        "spawn": {
            "position": spawn_position,
            "target": spawn_target,
            "camera_mode": camera_mode,
        },
    }
    doc["portals"].append(portal)
    return portal


# ---------------------------------------------------------------- 一楼
def build_ground() -> dict:
    doc = make_doc(GROUND_BASE_Y)
    # 室内可走区 = 外墙内一圈（x 1..30, z 1..22）。
    mark_walkable(doc, 1, 1, WIDTH - 2, HEIGHT - 2)
    # 楼梯：z=21 → level 1 … z=7 → level 15（level = 22 - z）。
    for x in range(STAIR_X0, STAIR_X1 + 1):
        for z in range(STAIR_Z_TOP, STAIR_Z_BOTTOM + 1):
            doc["level"][cell_index(x, z)] = STAIR_APPROACH_Z - z
            assert doc["flags"][cell_index(x, z)] & 1, "楼梯格必须 Walkable"

    # 家具（asset id 见 GROUND_ASSET_IDS）：
    #   table 源中心 (-0.65, -1.55) 1.6×0.86 → 7×4 格；chair×2、cabinet、vase 同法。
    #   vase 在源布局里放在桌面（x/z 落在 table 足迹内）；本格式的足迹是二维的、
    #   不分层，所以按「最近空足迹」落到桌旁地面（偏移写进输出文件头注释）。
    furniture = [
        # (asset 名, source world x/z, w, d, yaw)
        ("interior_table", -0.65, -1.55, 7, 4, 0),
        ("interior_chair", -0.95, -2.294, 2, 2, 0),
        ("interior_chair", -0.25, -0.806, 2, 2, 180),
        ("interior_cabinet", -2.95, -2.6385, 6, 3, 0),
    ]
    pid = 1
    for name, wx, wz, w, d, yaw in furniture:
        cx, cz = world_to_cell(wx, wz)
        x, z = snap_placement(doc, source_cx=cx, source_cz=cz, w=w, d=d, yaw=yaw)
        add_placement(doc, pid=pid, asset=GROUND_ASSET_IDS[name], x=x, z=z, w=w, d=d,
                      level=0, yaw=yaw)
        pid += 1
    # vase：最近空足迹（源在桌面，二维足迹不能重叠）。
    vase_cx, vase_cz = world_to_cell(-0.62, -1.58)
    vx, vz = nearest_free_footprint(doc, vase_cx, vase_cz, 2, 2)
    add_placement(doc, pid=pid, asset=GROUND_ASSET_IDS["interior_vase"], x=vx, z=vz,
                  w=2, d=2, level=0, yaw=0)
    pid += 1

    # links：每列 x 从 z=22/level0 进第 1 级，再逐级 1→2 … 14→15。
    for x in range(STAIR_X0, STAIR_X1 + 1):
        doc["links"].append((cell_index(x, STAIR_APPROACH_Z), 0,
                             cell_index(x, STAIR_Z_BOTTOM), 1, "stairs"))
        for z in range(STAIR_Z_BOTTOM, STAIR_Z_TOP, -1):
            doc["links"].append((cell_index(x, z), STAIR_APPROACH_Z - z,
                                 cell_index(x, z - 1), STAIR_APPROACH_Z - (z - 1),
                                 "stairs"))
    # canonical 排序 = (from, from_level, to, to_level, kind)；只用 stairs，字符串序与枚举序一致。
    doc["links"].sort()

    # portal 1：南侧出口 → 村庄。村庄出生点 = 村庄 doc 格 (6,18) 的格心：
    #   x = -8 + 6.5*0.5 = -4.75，z = -8 + 18.5*0.5 = 1.25；这里只写世界坐标。
    # portal 2：楼梯顶平台 (29,7) level 15 → 二楼；二楼出生点 = 二楼 doc 格 (24,4)。
    add_portal(doc, pid=1, x=15, z=22, level=0, radius_m=1.5,
               target_scene="village_exterior",
               spawn_position=(-4.75, 1.7, 1.25),
               spawn_target=(-4.75, 1.5, -1.75))
    upper_spawn_x, upper_spawn_z = cell_center_world(24, 4)
    add_portal(doc, pid=2, x=29, z=7, level=15, radius_m=1.2,
               target_scene="interior_upper",
               spawn_position=(upper_spawn_x, round(UPPER_BASE_Y + 1.7, 6), upper_spawn_z),
               spawn_target=(upper_spawn_x - 1.0, round(UPPER_BASE_Y + 1.5, 6), upper_spawn_z))
    return doc


# ---------------------------------------------------------------- 二楼
def build_upper() -> dict:
    doc = make_doc(UPPER_BASE_Y)
    # 可走：外圈内整层，减去东侧楼梯井洞（x 27..30, z 8..22）；平台 x 27..30, z 1..7 保留。
    mark_walkable(doc, 1, 1, WIDTH - 2, HEIGHT - 2)
    for x in range(STAIR_X0, STAIR_X1 + 1):
        for z in range(STAIR_Z_TOP + 1, STAIR_APPROACH_Z + 1):  # 8..22
            doc["flags"][cell_index(x, z)] = 0

    furniture = [
        ("interior_table", -0.80, -2.25, 7, 4, 0),
        ("interior_chair", -0.85, -1.27, 2, 2, 180),
        ("interior_cabinet", -3.6385, -0.20, 6, 3, 90),
    ]
    pid = 1
    for name, wx, wz, w, d, yaw in furniture:
        cx, cz = world_to_cell(wx, wz)
        x, z = snap_placement(doc, source_cx=cx, source_cz=cz, w=w, d=d, yaw=yaw)
        add_placement(doc, pid=pid, asset=UPPER_ASSET_IDS[name], x=x, z=z, w=w, d=d,
                      level=0, yaw=yaw)
        pid += 1
    vase_cx, vase_cz = world_to_cell(-1.25, -2.28)
    vx, vz = nearest_free_footprint(doc, vase_cx, vase_cz, 2, 2)
    add_placement(doc, pid=pid, asset=UPPER_ASSET_IDS["interior_vase"], x=vx, z=vz,
                  w=2, d=2, level=0, yaw=0)
    pid += 1

    # portal：平台 (29,6) → 一楼；一楼出生点 = 一楼 doc 格 (23,4) 格心。
    ground_spawn_x, ground_spawn_z = cell_center_world(23, 4)
    add_portal(doc, pid=1, x=29, z=6, level=0, radius_m=1.2,
               target_scene="interior_ground",
               spawn_position=(ground_spawn_x, round(GROUND_BASE_Y + 1.7, 6), ground_spawn_z),
               spawn_target=(ground_spawn_x - 1.0, round(GROUND_BASE_Y + 1.5, 6), ground_spawn_z))
    return doc


# ---------------------------------------------------------------- 校验
def validate_doc(name: str, doc: dict) -> None:
    assert len(doc["level"]) == CELLS
    assert len(doc["flags"]) == CELLS
    assert len(doc["terrain"]) == CELLS
    for key in ("level", "flags", "terrain"):
        runs = rle(doc[key])
        assert expand(runs) == doc[key], f"{name}.{key}: RLE 不是无损的"
        assert sum(count for _, count in runs) == CELLS, f"{name}.{key}: run 总数不是 {CELLS}"
        assert all(count > 0 for _, count in runs)
        assert all(runs[i][0] != runs[i + 1][0] for i in range(len(runs) - 1)), \
            f"{name}.{key}: 相邻 run 同值（非 canonical）"

    ids = [p["id"] for p in doc["placements"]]
    assert ids == sorted(ids) and len(set(ids)) == len(ids), f"{name}: placement id 非唯一升序"
    rects = [rect_of(p) for p in doc["placements"]]
    for p, (x, z, w, d) in zip(doc["placements"], rects):
        assert w > 0 and d > 0
        assert x >= 0 and z >= 0 and x + w <= WIDTH and z + d <= HEIGHT, \
            f"{name}: placement id={p['id']} 越界"
        assert p["yaw"] in (0, 90, 180, 270)
    for i in range(len(rects)):
        for j in range(i + 1, len(rects)):
            assert not rects_overlap(rects[i], rects[j]), \
                f"{name}: placement id={doc['placements'][i]['id']} 与 " \
                f"id={doc['placements'][j]['id']} 重叠"

    link_keys = []
    for frm, frm_level, to, to_level, kind in doc["links"]:
        assert 0 <= frm < CELLS and 0 <= to < CELLS
        assert frm != to
        assert kind in {"ramp", "stairs", "ladder", "drop", "elevator"}
        assert doc["level"][frm] == frm_level, f"{name}: link from level 与 level 列不一致"
        assert doc["level"][to] == to_level, f"{name}: link to level 与 level 列不一致"
        link_keys.append((frm, frm_level, to, to_level, kind))
    assert link_keys == sorted(link_keys), f"{name}: links 非 canonical 排序"

    portal_ids = [p["id"] for p in doc["portals"]]
    assert portal_ids == sorted(portal_ids) and len(set(portal_ids)) == len(portal_ids)
    for portal in doc["portals"]:
        assert 0 <= portal["x"] < WIDTH and 0 <= portal["z"] < HEIGHT
        assert portal["level"] == doc["level"][cell_index(portal["x"], portal["z"])], \
            f"{name}: portal id={portal['id']} level 与 level 列不一致"
        assert portal["trigger"] == "interact"
        assert math.isfinite(portal["radius_m"]) and portal["radius_m"] > 0
        assert portal["target_scene"] and "/" not in portal["target_scene"] \
            and "\\" not in portal["target_scene"] and ".." not in portal["target_scene"]
        for key in ("position", "target"):
            assert len(portal["spawn"][key]) == 3
            assert all(math.isfinite(v) for v in portal["spawn"][key])
        assert portal["spawn"]["camera_mode"] in ("fps", "trackball")


def validate_portal_spawn_clearance(docs: dict[str, dict]) -> None:
    """出生点不得落在目标场景任一 portal 的 radius_m 内（plan §2.2 防连触发）。

    距离口径按 3D（格心世界点 vs 出生点），与引擎「目标格格心（含层高）」同口径；
    额外打印水平距离供人复核（本批任务书要求 > radius）。
    """
    for source_name, doc in docs.items():
        for portal in doc["portals"]:
            target = docs.get(portal["target_scene"])
            if target is None:
                continue  # 目标不在本脚本生成范围（village_exterior 的 portal 由主 agent 接）
            spawn = portal["spawn"]["position"]
            for other in target["portals"]:
                ox, oz = cell_center_world(other["x"], other["z"])
                oy = target["base_y"] + other["level"] * LEVEL_HEIGHT
                horizontal = math.hypot(spawn[0] - ox, spawn[2] - oz)
                distance = math.sqrt(horizontal ** 2 + (spawn[1] - oy) ** 2)
                assert distance > other["radius_m"], \
                    f"{source_name} portal id={portal['id']} 的出生点在 " \
                    f"{portal['target_scene']} portal id={other['id']} 的 radius_m 内"
                if horizontal <= other["radius_m"]:
                    print(f"  ! {source_name} portal {portal['id']} → "
                          f"{portal['target_scene']} portal {other['id']}: "
                          f"水平 {horizontal:.3f} m <= radius {other['radius_m']}，"
                          f"仅靠层高差 {abs(spawn[1] - oy):.3f} m 拉开")


# ---------------------------------------------------------------- 渲染
def render_cell_map(name: str, doc: dict, notes: list[str]) -> str:
    lines: list[str] = []
    lines.append(f"-- {name} CellMap（tools/gen_interior_configs.py 生成，勿手改）")
    lines.append(f"-- 网格：{WIDTH}×{HEIGHT} 格，unit_meters={num(UNIT_METERS)}，"
                 f"level_height={num(LEVEL_HEIGHT)}，")
    lines.append(f"--       origin=({num(ORIGIN_X)}, {num(ORIGIN_Z)})，base_y={num(doc['base_y'])}；")
    lines.append("--       index = z*width + x（行主序），格心世界坐标 = origin + (格号+0.5)*unit。")
    for note in notes:
        lines.append(f"-- {note}")
    lines.append("return {")
    lines.append("    cell_map_version = 3,")
    lines.append(f"    unit_meters = {num(UNIT_METERS)},")
    lines.append(f"    level_height = {num(LEVEL_HEIGHT)},")
    lines.append(f"    origin_x = {num(ORIGIN_X)},")
    lines.append(f"    origin_z = {num(ORIGIN_Z)},")
    lines.append(f"    base_y = {num(doc['base_y'])},")
    lines.append(f"    width = {WIDTH},")
    lines.append(f"    height = {HEIGHT},")

    def append_runs(key: str, column: list[int]) -> None:
        runs = rle(column)
        body = ", ".join("{%d, %d}" % (value, count) for value, count in runs)
        lines.append(f"    {key} = {{ {body} }},")

    append_runs("level_runs", doc["level"])
    append_runs("flags_runs", doc["flags"])
    append_runs("terrain_runs", doc["terrain"])

    lines.append("    placements = {")
    for p in sorted(doc["placements"], key=lambda item: item["id"]):
        lines.append(
            f"        {{ id = {p['id']}, asset = {p['asset']}, x = {p['x']}, z = {p['z']}, "
            f"w = {p['w']}, d = {p['d']}, level = {p['level']}, yaw = {p['yaw']}, "
            f"scale = {num(p['scale'])} }},")
    lines.append("    },")

    lines.append("    links = {")
    for frm, frm_level, to, to_level, kind in sorted(doc["links"]):
        lines.append(
            f"        {{ from = {frm}, from_level = {frm_level}, to = {to}, "
            f"to_level = {to_level}, kind = \"{kind}\" }},")
    lines.append("    },")

    lines.append("    portals = {")
    for portal in sorted(doc["portals"], key=lambda item: item["id"]):
        lines.append("        {")
        lines.append(f"            id = {portal['id']},")
        lines.append(f"            cell = {{ x = {portal['x']}, z = {portal['z']} }},")
        lines.append(f"            level = {portal['level']},")
        lines.append(f"            trigger = \"{portal['trigger']}\",")
        lines.append(f"            radius_m = {num(portal['radius_m'])},")
        lines.append(f"            target_scene = \"{portal['target_scene']}\",")
        lines.append("            spawn = {")
        px, py, pz = portal["spawn"]["position"]
        tx, ty, tz = portal["spawn"]["target"]
        lines.append(f"                position = {{ x = {num(px)}, y = {num(py)}, "
                     f"z = {num(pz)} }},")
        lines.append(f"                target = {{ x = {num(tx)}, y = {num(ty)}, "
                     f"z = {num(tz)} }},")
        lines.append(f"                camera_mode = \"{portal['spawn']['camera_mode']}\",")
        lines.append("            },")
        lines.append("        },")
    lines.append("    },")
    lines.append("}")
    return "\n".join(lines) + "\n"


def render_entity(entity: dict) -> str:
    px, py, pz = entity["position"]
    rx, ry, rz = entity["rotation"]
    return (f"        {{ type = \"model\", file = \"{entity['file']}\", "
            f"position = {{ {num(px)}, {num(py)}, {num(pz)} }}, "
            f"rotation = {{ {num(rx)}, {num(ry)}, {num(rz)} }}, "
            f"scale = {num(entity['scale'])} }},")


def render_light(light: dict) -> str:
    px, py, pz = light["position"]
    cr, cg, cb = light["color"]
    return (f"        {{ type = 1, position = {{ {num(px)}, {num(py)}, {num(pz)} }}, "
            f"color = {{ {num(cr)}, {num(cg)}, {num(cb)} }}, "
            f"intensity = {num(light['intensity'])}, range = {num(light['range'])} }},")


def render_profile(name: str, entities: list[dict], lights: list[dict], camera: dict,
                   cutaway: dict, cell_map: str, play: dict) -> str:
    lines = [
        f"-- {name} 场景档（tools/gen_interior_configs.py 生成，勿手改）",
        "-- 严格键集：entities / lights / spin / camera / cutaway / cell_map / play。",
        "-- asset id = entities 的文件首次出现序；play.hero_asset 引用它。",
        "return {",
        "    entities = {",
    ]
    lines.extend(render_entity(entity) for entity in entities)
    lines.append("    },")
    lines.append("    lights = {")
    lines.extend(render_light(light) for light in lights)
    lines.append("    },")
    lines.append("    spin = false,")
    cx, cy, cz = camera["position"]
    tx, ty, tz = camera["target"]
    follow = camera.get("follow")
    follow_text = ""
    if follow:
        follow_text = (f", follow = {{ enabled = {str(follow['enabled']).lower()}, "
                       f"height = {num(follow['height'])}, distance = {num(follow['distance'])}, "
                       f"yaw = {num(follow['yaw'])}, pitch = {num(follow['pitch'])} }}")
    lines.append(f"    camera = {{ mode = \"{camera['mode']}\", "
                 f"position = {{ {num(cx)}, {num(cy)}, {num(cz)} }}, "
                 f"target = {{ {num(tx)}, {num(ty)}, {num(tz)} }}{follow_text} }},")
    enabled = "true" if cutaway["enabled"] else "false"
    auto = "true" if cutaway["auto"] else "false"
    groups = ", ".join(f"\"{group}\"" for group in sorted(cutaway["hidden_groups"]))
    lines.append(f"    cutaway = {{ enabled = {enabled}, auto = {auto}, "
                 f"hidden_groups = {{ {groups} }} }},")
    lines.append(f"    play = {{ script = \"{play['script']}\", hero_asset = {play['hero_asset']} }},")
    lines.append(f"    cell_map = \"{cell_map}\",")
    lines.append("}")
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------- 场景档数据
def ground_profile() -> str:
    entities = [
        {"file": "models/interior_ground_floor.glb", "position": (0.0, 2.0377, -0.03),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
        {"file": "models/garden_courtyard.glb", "position": (0.0404, 2.9329, -9.0552),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
        {"file": "models/interior_table.glb", "position": (-0.65, 0.53, -1.55),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
        {"file": "models/interior_chair.glb", "position": (-0.95, 0.62, -2.294),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
        {"file": "models/interior_chair.glb", "position": (-0.25, 0.62, -0.806),
         "rotation": (0.0, 180.0, 0.0), "scale": 1.0},
        {"file": "models/interior_cabinet.glb", "position": (-2.95, 1.175, -2.6385),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
        {"file": "models/interior_vase.glb", "position": (-0.62, 1.2557, -1.5507),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
        {"file": "models/interior_lamp_pendant.glb", "position": (-0.65, 2.61, -1.55),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
        {"file": "models/interior_lamp_table.glb", "position": (-0.65, 1.16, -1.55),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
        {"file": "models/village_hero.glb", "position": (0.0, -3.0, 0.0),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
    ]
    lights = [
        {"position": (-0.65, 2.42, -1.55), "color": (1.0, 0.74, 0.48),
         "intensity": 11.25, "range": 6.0},
    ]
    camera = {"mode": "fps", "position": (-2.55, 1.72, 2.35), "target": (-0.35, 1.35, -1.6),
              "follow": {"enabled": True, "height": 2.4, "distance": 5.0, "yaw": 0.0, "pitch": 0.0}}
    cutaway = {"enabled": True, "auto": True, "hidden_groups": ["ceiling", "pendant"]}
    return render_profile("interior_ground", entities, lights, camera, cutaway,
                          "data/cell_map_interior_ground.lua",
                          {"script": "data/scripts/play_interior_ground.lua", "hero_asset": 8})


def upper_profile() -> str:
    entities = [
        {"file": "models/interior_upper_floor.glb", "position": (0.0, 4.8, -0.0125),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
        {"file": "models/garden_courtyard.glb", "position": (0.0404, 2.9329, -9.0552),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
        {"file": "models/interior_table.glb", "position": (-0.8, 3.73, -2.25),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
        {"file": "models/interior_chair.glb", "position": (-0.85, 3.82, -1.246),
         "rotation": (0.0, 180.0, 0.0), "scale": 1.0},
        {"file": "models/interior_cabinet.glb", "position": (-3.6385, 4.375, -0.2),
         "rotation": (0.0, 90.0, 0.0), "scale": 1.0},
        {"file": "models/interior_vase.glb", "position": (-1.25, 4.4557, -2.2507),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
        {"file": "models/interior_lamp_pendant.glb", "position": (0.45, 5.81, 0.35),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
        {"file": "models/interior_lamp_table.glb", "position": (-0.25, 4.36, -2.22),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
        {"file": "models/village_hero.glb", "position": (0.0, -3.0, 0.0),
         "rotation": (0.0, 0.0, 0.0), "scale": 1.0},
    ]
    lights = [
        {"position": (0.45, 5.62, 0.35), "color": (1.0, 0.78, 0.52),
         "intensity": 15.0, "range": 7.0},
        {"position": (-0.25, 4.51, -2.22), "color": (1.0, 0.68, 0.40),
         "intensity": 4.6875, "range": 4.0},
    ]
    camera = {"mode": "fps", "position": (0.35, 4.86, 2.58), "target": (-0.56, 4.43, -1.62),
              "follow": {"enabled": True, "height": 2.4, "distance": 5.0, "yaw": 0.0, "pitch": 0.0}}
    cutaway = {"enabled": True, "auto": True, "hidden_groups": ["ceiling", "pendant"]}
    return render_profile("interior_upper", entities, lights, camera, cutaway,
                          "data/cell_map_interior_upper.lua",
                          {"script": "data/scripts/play_interior_upper.lua", "hero_asset": 8})


# ---------------------------------------------------------------- 主入口
def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", default=str(Path(__file__).resolve().parents[1]),
                        help="仓库根（默认 = 本脚本上一级）")
    parser.add_argument("--check", action="store_true", help="只对账，不写文件")
    args = parser.parse_args()
    root = Path(args.root)

    ground = build_ground()
    upper = build_upper()
    docs = {"interior_ground": ground, "interior_upper": upper}
    for name, doc in docs.items():
        validate_doc(name, doc)
    validate_portal_spawn_clearance(docs)

    ground_notes = [
        "一楼：level 0 = 完成面 y=0.15；东侧楼梯 x=27..30 / z=21..7 = level 1..15",
        "（level = 22 - z，第 15 级表面 y=3.15，第 16 级 = 二楼面 y=3.35）。",
        "flags：室内可走区 x=1..30 / z=1..22 = Walkable(1)，外墙一圈 0；楼梯格同样 1。",
        "links：每列 x=27..30 一条从 z=22(level0) 进 z=21(level1) 的 link，",
        "       再 z=21→20 … z=8→7 逐级相连（共 4×15 = 60 条，kind=stairs）。",
        "placements（asset id：2=table 3=chair 4=cabinet 5=vase）：",
        "  1 table  源中心 (-0.65,-1.55) 1.6×0.86 m → 7×4 格",
        "  2 chair  源中心 (-0.95,-2.294) → 2×2 格 yaw=0",
        "  3 chair  源中心 (-0.25,-0.806) → 2×2 格 yaw=180",
        "  4 cabinet 源中心 (-2.95,-2.6385) → 6×3 格（z 从 0 夹到 1，避开北墙行）",
        "  5 vase   源在桌面 (-0.62,-1.58)；二维足迹不许重叠 ⟹ 最近空足迹（桌旁地面）",
        "portals：1 = 南侧 (15,22) level0 → village_exterior；",
        "         2 = 楼梯顶 (29,7) level15 → interior_upper。",
    ]
    upper_notes = [
        "二楼：level 0 = 完成面 y=3.35（= 一楼 base_y + 16×0.20）。",
        "flags：x=1..30 / z=1..22 Walkable，减去楼梯井洞 x=27..30 / z=8..22（0）；",
        "       平台 x=27..30 / z=1..7 保持可走。",
        "placements（asset id：2=table 3=chair 4=cabinet 5=vase）：",
        "  1 table  源中心 (-0.80,-2.25) → 7×4 格",
        "  2 chair  源中心 (-0.85,-1.27) → 2×2 格 yaw=180",
        "  3 cabinet 源中心 (-3.6385,-0.20) → 6×3 格 yaw=90（足迹 3×6；x 夹到 1）",
        "  4 vase   源在桌面 (-1.25,-2.28)；二维足迹不许重叠 ⟹ 最近空足迹（桌旁地面）",
        "portals：1 = 平台 (29,6) level0 → interior_ground（出生点 = 一楼 (23,4)）。",
    ]

    files = {
        root / "qa/configs/interior_ground/data/cell_map_interior_ground.lua":
            render_cell_map("interior_ground", ground, ground_notes),
        root / "qa/configs/interior_upper/data/cell_map_interior_upper.lua":
            render_cell_map("interior_upper", upper, upper_notes),
        root / "qa/configs/interior_ground/scenes/interior_ground.lua": ground_profile(),
        root / "qa/configs/interior_upper/scenes/interior_upper.lua": upper_profile(),
    }

    failed = False
    for path, text in files.items():
        if args.check:
            current = path.read_text(encoding="utf-8") if path.exists() else None
            if current != text:
                print(f"DIFF {path}")
                failed = True
            else:
                print(f"OK   {path}")
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
            print(f"WROTE {path}")

    # 读数：格数/可走格/placement/link/portal 数
    for name, doc in docs.items():
        walkable = sum(1 for f in doc["flags"] if f & 1)
        print(f"{name}: cells={CELLS} walkable={walkable} "
              f"placements={len(doc['placements'])} links={len(doc['links'])} "
              f"portals={len(doc['portals'])} runs(level/flags/terrain)="
              f"{len(rle(doc['level']))}/{len(rle(doc['flags']))}/{len(rle(doc['terrain']))}")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
