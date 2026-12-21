# interior_ground QA 配置

`two_story_interior` 一楼试玩场景：一块 8 m × 6 m 的室内地板 + 花园/窗外 +
一楼家具/灯 + 主角池，配一份 32×24 的 CellMap v3（含楼梯逐级 link 与两个 portal）。

## 文件

| 路径 | 作用 |
|---|---|
| `scene.lua` | 全局环境/太阳/exposure/AO；`play` 块在场景档里；`scene_profile = "interior_ground"` |
| `scenes/interior_ground.lua` | 场景档：entities / 点光 / spin / camera(+follow) / cutaway / play / `cell_map`（严格键集） |
| `data/cell_map_interior_ground.lua` | CellMap v3：level/flags/terrain RLE + placements + links + portals |
| `camera.lua` | 只留光学/灵敏度/跟随控制参数；机位在场景档 `camera` 段（两边同时写 = 启动报错） |
| 其余 | 从 `qa/configs/village_play/` 复制的通用档（diagnostics/input/render_graph/runtime/shadow/sim/audio） |

`data/cell_map_interior_ground.lua` 与 `scenes/interior_ground.lua` 由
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

只拷本场景用得到的 8 个 glb 也可以：`interior_ground_floor`、`garden_courtyard`、
`interior_table`、`interior_chair`、`interior_cabinet`、`interior_vase`、`interior_lamp_pendant`、
`interior_lamp_table`（各带 `.rgl.lua` 与可选 `.glb.meshlets.bin`）。

## 运行

```bash
# 窗口/试玩（仓库根执行）
python tools/run_engine.py --config-dir qa/configs/interior_ground
# 或 wx CellMap 编辑器
just wx-editor qa/configs/interior_ground
```

控制器脚本源文件 = `rgl/data/scripts/play_interior_ground.lua`（由主 agent 维护，运行期由 CMake
拷到 `build/rgl/data/scripts/`）；本目录只保留 `play.script` 路径。

## 坐标与 id（生成时的读数）

网格：32×24 格，`unit_meters = 0.25`，`level_height = 0.20`，原点 `(-4, -3)`，
`base_y = 0.15`；格心世界坐标 = `origin + (格号 + 0.5) × 0.25`。
室内可走区 `x=1..30, z=1..22`（660 格）；外墙一圈不可走。

asset id（entities 首次出现序）：

| id | 资产 | 池 | placement |
|---|---|---|---|
| 0 | `interior_ground_floor` | 1 | — |
| 1 | `garden_courtyard` | 1 | — |
| 2 | `interior_table` | 1 | id 1 |
| 3 | `interior_chair` | 2 | id 2、3 |
| 4 | `interior_cabinet` | 1 | id 4 |
| 5 | `interior_vase` | 1 | id 5 |
| 6 | `interior_lamp_pendant` | 1 | 不转换（场景实体） |
| 7 | `interior_lamp_table` | 1 | 不转换（场景实体） |
| 8 | `village_hero` | 1 | `play.hero_asset = 8` |

楼梯：`x=27..30, z=21..7`，`level = 22 - z`（z=21 → 1，z=7 → 15）；
每列 `z=22(level 0) → z=21(level 1) → … → z=7(level 15)`，共 60 条 `kind="stairs"` link。

placements（足迹最小角 / 尺寸 / 世界中心）：

| id | asset | 格矩形 | 世界中心 | 来源 |
|---|---|---|---|---|
| 1 | 2 table | `(10,4) 7×4` | `(-0.625, -1.5)` | 源中心 `(-0.65,-1.55)` |
| 2 | 3 chair | `(11,2) 2×2` | `(-1.0, -2.25)` | 源中心 `(-0.95,-2.294)`，yaw 0 |
| 3 | 3 chair | `(14,8) 2×2` | `(-0.25, -0.75)` | 源中心 `(-0.25,-0.806)`，yaw 180 |
| 4 | 4 cabinet | `(1,1) 6×3` | `(-3.0, -2.375)` | 源中心 `(-2.95,-2.6385)`；z 0→1 夹到墙内 |
| 5 | 5 vase | `(13,2) 2×2` | `(-0.5, -2.25)` | 源在桌面 `(-0.62,-1.58)`；二维足迹不许重叠 ⟹ 最近空足迹 |

portals：

| id | 目标格（格心） | level | radius | target_scene | spawn position / target |
|---|---|---|---|---|---|
| 1 | `(15,22)` = `(-0.125, 2.625)` | 0 | 1.5 | `village_exterior` | `(-4.75, 1.7, 1.25)` / `(-4.75, 1.5, -1.75)` |
| 2 | `(29,7)` = `(3.375, -1.125)` | 15 | 1.2 | `interior_upper` | `(2.125, 5.05, -1.875)` / `(1.125, 4.85, -1.875)` |

- portal 1 的出生点 = 村庄 doc 格 `(6,18)` 格心（村庄 `origin=(-8,-8)`、`unit=0.5`：
  `x=-8+6.5×0.5=-4.75`，`z=-8+18.5×0.5=1.25`）。村庄侧 portal 1 在格 `(2,14)`
  （格心 `(-6.75, -0.75)`，radius 1.5），与该出生点的水平距离
  `sqrt(2² + 2²) = 2.828 m > 1.5 m`，防换场后原地再触发；该 portal 的 spawn 落在本场景格
  `(15,15)`（距本场景 portal 1 `(15,22)` 1.75 m > 1.5 m）。
- portal 2 的出生点 = 二楼 doc 格 `(24,4)` 格心，`y = 3.35 + 1.7`（二楼完成面 + 眼高）；
  与二楼反向 portal `(29,6)` 的水平距离 1.346 m > 1.2 m。
