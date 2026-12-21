# interior_upper QA 配置

`two_story_interior` 二楼试玩场景：带楼梯井洞口的 8 m × 6 m 楼板 + 花园/窗外 +
二楼家具/灯 + 主角池，配一份 32×24 的 CellMap v3（平台 + 反向 portal）。

## 文件

| 路径 | 作用 |
|---|---|
| `scene.lua` | 全局环境/太阳/exposure/AO；`play` 块在场景档里；`scene_profile = "interior_upper"` |
| `scenes/interior_upper.lua` | 场景档：entities / 点光 / spin / camera(+follow) / cutaway / play / `cell_map`（严格键集） |
| `data/cell_map_interior_upper.lua` | CellMap v3：level/flags/terrain RLE + placements + links + portals |
| `camera.lua` | 只留光学/灵敏度/跟随控制参数；机位在场景档 `camera` 段（两边同时写 = 启动报错） |
| 其余 | 从 `qa/configs/village_play/` 复制的通用档（diagnostics/input/render_graph/runtime/shadow/sim/audio） |

`data/cell_map_interior_upper.lua` 与 `scenes/interior_upper.lua` 由
`python3 tools/gen_interior_configs.py` 确定性生成（`--check` 只对账）；勿手改。

## 资产准备（不把 glb 提交进仓）

运行期 CWD = `build/rgl/`，模型按既有惯例放 `build/rgl/models/`：

```bash
NAS=/home/robin/mounts/robin-nas/raid5/goldensun_assets/two_story_interior
mkdir -p build/rgl/models
cp "$NAS"/export/*.glb "$NAS"/export/*.rgl.lua "$NAS"/export/*.glb.meshlets.bin build/rgl/models/
# 主角（室内档只引用，不新增资产）
cp /home/robin/mounts/robin-nas/raid5/goldensun_assets/export/village_hero.glb \
   /home/robin/mounts/robin-nas/raid5/goldensun_assets/export/village_hero.rgl.lua \
   build/rgl/models/
```

## 运行

```bash
# 窗口/试玩（仓库根执行）
python tools/run_engine.py --config-dir qa/configs/interior_upper
# 或 wx CellMap 编辑器
just wx-editor qa/configs/interior_upper
```

控制器脚本源文件 = `rgl/data/scripts/play_interior_upper.lua`（由主 agent 维护，运行期由 CMake
拷到 `build/rgl/data/scripts/`）；本目录只保留 `play.script` 路径。

## 坐标与 id（生成时的读数）

网格：32×24 格，`unit_meters = 0.25`，`level_height = 0.20`，原点 `(-4, -3)`，
`base_y = 3.35`（= 一楼 0.15 + 16 × 0.20）；格心世界坐标 = `origin + (格号 + 0.5) × 0.25`。
可走区 = `x=1..30, z=1..22` 减去楼梯井洞 `x=27..30, z=8..22`（600 格）；
平台 `x=27..30, z=1..7` 保持可走，洞内 flags=0。

asset id（entities 首次出现序）：

| id | 资产 | 池 | placement |
|---|---|---|---|
| 0 | `interior_upper_floor` | 1 | — |
| 1 | `garden_courtyard` | 1 | — |
| 2 | `interior_table` | 1 | id 1 |
| 3 | `interior_chair` | 1 | id 2 |
| 4 | `interior_cabinet` | 1 | id 3 |
| 5 | `interior_vase` | 1 | id 4 |
| 6 | `interior_lamp_pendant` | 1 | 不转换（场景实体） |
| 7 | `interior_lamp_table` | 1 | 不转换（场景实体） |
| 8 | `village_hero` | 1 | `play.hero_asset = 8` |

placements（足迹最小角 / 尺寸 / 世界中心）：

| id | asset | 格矩形 | 世界中心 | 来源 |
|---|---|---|---|---|
| 1 | 2 table | `(9,1) 7×4` | `(-0.875, -2.25)` | 源中心 `(-0.8,-2.25)` |
| 2 | 3 chair | `(12,6) 2×2` | `(-0.75, -1.25)` | 源中心 `(-0.85,-1.27)`，yaw 180 |
| 3 | 4 cabinet | `(1,8) 6×3`（yaw 90 ⟹ 实占 3×6） | `(-3.375, -0.25)` | 源中心 `(-3.6385,-0.2)`；x 夹到 1 |
| 4 | 5 vase | `(7,2) 2×2` | `(-2.0, -2.25)` | 源在桌面 `(-1.25,-2.28)`；最近空足迹 |

portals：

| id | 目标格（格心） | level | radius | target_scene | spawn position / target |
|---|---|---|---|---|---|
| 1 | `(29,6)` = `(3.375, -1.375)` | 0 | 1.2 | `interior_ground` | `(1.875, 1.85, -1.875)` / `(0.875, 1.65, -1.875)` |

- 出生点 = 一楼 doc 格 `(23,4)` 格心，`y = 0.15 + 1.7`；与一楼楼梯口 portal `(29,7)`
  的水平距离 = `sqrt(6² + 3²) × 0.25 = 1.677 m` > 1.5 m（防换场后原地再触发）。
- 从一楼 portal 2 上来的出生点 = 本场景 `(24,4)`，与本场景 portal 1 `(29,6)` 的水平距离
  `sqrt(5² + 2²) × 0.25 = 1.346 m` > 1.2 m。
