# village_exterior QA 配置

从 `qa/configs/village_play/` 演进出的一层：场景内容拆进 `scenes/village_exterior.lua`，
`scene.lua` 只留全局默认与 `scene_profile`；`play` 块和 `cell_map` 在场景档里。

## 文件

| 路径 | 作用 |
|---|---|
| `project.lua` | 项目清单（`rgl.project.v1`）：项目身份 + 入口场景 + 场景列表；缺省时仍是隐式项目 |
| `scene.lua` | environment / 太阳 / exposure / AO；`scene_profile = "village_exterior"` |
| `scenes/village_exterior.lua` | 原 `village_play` 的 entities（顺序不变）+ `spin = false` + `camera` + `play` 块 + `cell_map` |
| `data/cell_map_village.lua` | 原 `village_play/data/cell_map.lua` 的副本，已升 v3 + `terrain_source` + portal |
| `data/terrain.rgl.lua` | 原样副本（`terrain_source` 同目录解析） |
| `camera.lua` | 原样副本（只放 fov/近远裁/灵敏度等光学与控制参数；机位在场景档 `camera` 段） |
| 其余 | 原样复制的通用档（diagnostics/input/render_graph/runtime/shadow/sim/audio） |

## 资产准备（不把 glb 提交进仓）

运行期 CWD = `build/rgl/`，模型放 `build/rgl/models/`。本配置的实体名是
`models/village_<name>.glb`，对应的是 **`goldensun_assets/export/` 的小村庄套件**
（32×32 地图，`unit_meters = 0.5`）——同名，不需要改名。

> ⚠ **不要**把 `goldensun_assets/village_fantasy/export/village_fantasy_*.glb` 拷成
> `village_*.glb`。那是另一套更大的 64×64 村庄（`origin = -16`，terrain SHA1
> `6ba7fdf5…`），本目录的 `data/cell_map_village.lua` / `data/terrain.rgl.lua` 的尺寸、
> 足迹和 `mesh_hash` 都是为小套件写的：大 mesh 配小地图 = 建筑错位，且
> `terrain.rgl.lua` 的 `mesh_hash` 对账直接失败。大套件请保持 `village_fantasy_*`
> 原名供其他工具（如 `cell_map_bench`）使用。

```bash
G=/home/robin/mounts/robin-nas/raid5/goldensun_assets/export
mkdir -p build/rgl/models
for m in terrain house_small inn windmill well tree crate barrel fence lamp; do
  cp "$G/village_$m.glb" "$G/village_$m.rgl.lua" build/rgl/models/
  # 小套件没有 meshlets.bin；清掉旧的大资产残留，避免同名 bin 与新 glb 不配对
  rm -f "build/rgl/models/village_$m.glb.meshlets.bin"
done
# 主角/宝箱只在 export/ 有（village_fantasy/export 没有这两件）
cp "$G"/village_hero.glb "$G"/village_hero.rgl.lua \
   "$G"/village_chest.glb "$G"/village_chest.rgl.lua build/rgl/models/
# 自检：必须等于 data/terrain.rgl.lua 的 mesh_hash
sha1sum build/rgl/models/village_terrain.glb
# 期望 1daac9d91bc0a88b10ae5c126b93daa26acaa8f3
```

2026-12-21 核查：当时 `build/rgl/models/village_*` 的 glb/sidecar 与大套件
`village_fantasy_*` 逐字节相同（`sha256` 相等），是错的；按上面重拷后才是小套件。
`village_hero` / `village_chest` 当时已正确（与 `export/` 的 `sha256` 相同）。

同名的 `village_*` 模型也被 `qa/configs/{village,village_play,interior_walk}` 引用，
它们三份 `data/terrain.rgl.lua` 的 `mesh_hash` 同样是
`1daac9d91bc0a88b10ae5c126b93daa26acaa8f3`（小套件），所以这份准备命令是共享的，
不要把 `build/rgl/models/village_*` 换回大套件。

## 项目清单（project.lua）

按 `docs/编辑器通用设计.md` §2：项目 = 一个目录 + 一份项目清单，场景是项目内的单位。
`project.lua` 显式声明 `format = "rgl.project.v1"`、`id`、`name`、`entry_scene` 与
`scenes` 列表（`id` / `label` / `kind`，只写设计里的字段，未知键会被严格解析拒绝）。
场景清单 = 外景 `village_exterior` ↔ 室内一楼 `interior_ground` ↔ 室内二楼 `interior_upper`
（portal 的 `target_scene` 都落在项目清单内；后两者的场景档/地图从各自 QA 目录复制进
本项目的 `scenes/` 与 `data/`，两边暂时并存，待室内 QA 配置迁入后收敛）。
本目录仍是兼容旧路径的只读 `configDir`：`scene.lua` 的 `scene_profile` 和 `scenes/`
扫描保持不变，没有 `project.lua` 时行为不变。

## 运行

```bash
# 窗口/试玩（仓库根执行）
python tools/run_engine.py --config-dir qa/configs/village_exterior
# 或 wx CellMap 编辑器
just wx-editor qa/configs/village_exterior
```

控制器脚本源文件 = `rgl/data/scripts/play_village_exterior.lua`（由主 agent 维护，运行期由 CMake
拷到 `build/rgl/data/scripts/`）；本目录只保留 `play.script` 路径。

## portal

`data/cell_map_village.lua` = v3 + `terrain_source = "terrain.rgl.lua"` + 一条 portal：

| id | 目标格（格心） | level | radius | target_scene | spawn position / target |
|---|---|---|---|---|---|
| 1 | `(2,14)` = `(-6.75, -0.75)` | 0 | 1.5 | `interior_ground` | `(-0.125, 1.85, 0.875)` / `(-0.125, 1.65, -1.125)` |

- 该 portal 由主 agent 注入；`interior_ground` 的 portal 1 反向指向本场景，出生点 = 本场景格
  `(6,18)` 格心 `(-4.75, 1.7, 1.25)`。
- 两个出生点都落在对方 portal 的 `radius_m` 之外：`(6,18)` 距 `(2,14)` 2.828 m > 1.5 m；
  `(15,15)`（interior 侧）距 interior portal `(15,22)` 1.75 m > 1.5 m。

## asset id

entities 顺序与 `village_play` 完全相同：

```
0=terrain 1=house_small 2=inn 3=windmill 4=well 5=tree 6=crate 7=barrel 8=fence 9=lamp
10=hero 11=chest
```

`scene.lua` 的 `play.hero_asset = 10`、`play.chest_asset = 11` 依赖这个顺序；改 entities 顺序
必须同步这两个数。
