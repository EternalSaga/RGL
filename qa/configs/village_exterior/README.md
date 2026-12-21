# village_exterior QA 配置

从 `qa/configs/village_play/` 演进出的一层：场景内容拆进 `scenes/village_exterior.lua`，
`scene.lua` 只留全局默认与 `play` 块，并显式声明 `cell_map`。

## 文件

| 路径 | 作用 |
|---|---|
| `scene.lua` | environment / 太阳 / exposure / AO + `play` 块；`scene_profile = "village_exterior"` |
| `scenes/village_exterior.lua` | 原 `village_play` 的 entities（顺序不变）+ `spin = false` + `cell_map` |
| `data/cell_map_village.lua` | 原 `village_play/data/cell_map.lua` 的副本，已升 v3 + `terrain_source` + portal |
| `data/terrain.rgl.lua` | 原样副本（`terrain_source` 同目录解析） |
| `camera.lua` | 原样副本（trackball 机位；本场景档没有 camera 段，不冲突） |
| 其余 | 原样复制的通用档（diagnostics/input/render_graph/runtime/shadow/sim/audio） |

## 资产准备（不把 glb 提交进仓）

运行期 CWD = `build/rgl/`，模型放 `build/rgl/models/`。`village_play` 的实体名是
`models/village_<name>.glb`，而 NAS 导出名是 `village_fantasy_<name>.glb`，所以拷贝时改名：

```bash
V=/home/robin/mounts/robin-nas/raid5/goldensun_assets/village_fantasy/export
G=/home/robin/mounts/robin-nas/raid5/goldensun_assets/export
mkdir -p build/rgl/models
for m in terrain house_small inn windmill well tree crate barrel fence lamp; do
  cp "$V/village_fantasy_$m.glb"        "build/rgl/models/village_$m.glb"
  cp "$V/village_fantasy_$m.rgl.lua"    "build/rgl/models/village_$m.rgl.lua"
  [ -f "$V/village_fantasy_$m.glb.meshlets.bin" ] && \
    cp "$V/village_fantasy_$m.glb.meshlets.bin" "build/rgl/models/village_$m.glb.meshlets.bin"
done
cp "$G"/village_hero.glb "$G"/village_hero.rgl.lua \
   "$G"/village_chest.glb "$G"/village_chest.rgl.lua build/rgl/models/
```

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
