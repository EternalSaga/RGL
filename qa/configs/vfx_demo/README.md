# vfx_demo —— VFX 粒子的 P1 真机验收场景

固定机位 headless 场景，给 `fireball` / `ice_spike` 出关键帧截图。触发 = 环境变量
`KDX_VFX_PROBE=<效果 id>`（P1 QA 探针，读点 `kdx/app/render_features/main_vfx.cppm`；P3 由 play_script 的
`play_vfx` 取代）。无 env = 空场景（只画地面与参考物）。

## 跑法

`just shot`（tools/smoke.py）会在 staging 副本里自动把 `headless` 改成 true 并打开 RPC，
`--config-base` 把本目录（含 `data/vfx/`）整个拷进 `build/kdx/.smoke/`，所以效果数据从
`configDir()/data/vfx/<id>.kdx.lua` 正常加载。

```sh
# 本机三卡轮换：不加 VK_DRIVER_FILES 时打分器今天选 RTX 5090；下面钉 Arc Pro B50。
VK_DRIVER_FILES=/usr/share/vulkan/icd.d/intel_icd.x86_64.json \
  KDX_VFX_PROBE=fireball just shot --config-base qa/configs/vfx_demo \
  --name vfx_fireball_f36 --start-frame 36

VK_DRIVER_FILES=/usr/share/vulkan/icd.d/intel_icd.x86_64.json \
  KDX_VFX_PROBE=ice_spike just shot --config-base qa/configs/vfx_demo \
  --name vfx_ice_f30 --start-frame 30
```

## 帧号 ↔ 效果时间

`sim.lua` = deterministic 60 Hz（一帧一固定步），VFX 帧槽每帧 `dt = 1/60 s` 从第 0 帧起推进。
`--start-frame N`（绝对帧号，1 起）截的是 frameId = N−1 那一帧 ⟹ **效果时间 = N/60 秒**：

| N | 秒 | 看点 |
|---|---|---|
| 12 | 0.20 | fireball `release`（蓄力火星） |
| 27 | 0.45 | fireball 飞行中段 |
| 36 | 0.60 | fireball `hit`（命中爆发） |
| 21 | 0.35 | ice_spike 冰锥喷发 |
| 30 | 0.50 | ice_spike `hit`（碎裂） |
| 36 | 0.60 | ice_spike 余韵（碎屑 + 霜雾） |

## 锚点与机位（换锚点必须重算取景）

- 锚点（`main_vfx.cppm` 的 QA 固定坐标）：caster `(-2, 0, 0)`、target `(2, 0, 0)`，yaw 0。
- 机位（`camera.lua`）：`position (0, 1.7, 5.2)` → `target (0, 1.0, 0)`，fov 45°。

## 目录

`runtime.lua`（`vfx.enabled = true`、headless 1280×720、湿面关）· `scene.lua`（暗背景 +
地面 + 两枚参考物）· `camera.lua` · `shadow.lua`（关）· `sim.lua`（60 Hz 确定性）·
`diagnostics.lua`（全关，RPC 由 smoke 打开）· `render_graph.lua`（空 = 内建图）·
`log_level.json` / `shaderRefLogLevel.json` · `data/vfx/{fireball,ice_spike}.kdx.lua`
（`tests/fixtures/vfx/` 的真导出产物副本）。
