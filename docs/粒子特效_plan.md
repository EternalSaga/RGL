# 粒子特效 / 魔法演出（VFX）计划

> 状态：P0–P2 已完成并在 B50 上验收（2026-12-23）；P3-a～P3-d 代码与无设备单测已完成
> （2026-12-26）；2026-12-30 在 B50（gentoo-9950x）完成 P3-c `light_flash` 真机 A/B 验收并修复
> 帧序（VFX 时间轴帧槽挪到 `preRenderList`，点光同帧可见）：`just test`
> 2598 cases / 427051 assertions（两轮一致）；`just regress-vfx` 火球 f36 `a06da595c398`、冰锥
> f21 `0e6778158b72`（各 2/2 逐位稳定、errors=0）。**未完成**：8060S 复测（strixhalo-gentoo 本次
> 不可达，未测）；编辑器 wx 真机交互演示（P3-d 只验了协议/纯值控制器单测）。验收读数与遗留项见 §10。
> 目标：为格子地图上的**回合制 / ATB** 法术提供 GPU 驱动的 **3D 程序化粒子**特效；
> Blender 只做时间轴与发射器轨迹，参数走 Lua 配置，运行时不依赖 `.blend`。
>
> 目标机：Intel Arc Pro B50 与 AMD Radeon 8060S（RDNA3.5，共享内存带宽受限）。

## 0. 结论速览（拍板）

| 项 | 决定 |
|---|---|
| 玩法形态 | 传统回合制 / ATB；法术演出按 CPU 逻辑时间轴推进，可暂停/倍速/跳过/取消 |
| 美术路线 | 3D 程序化为主：billboard 用程序化 shader（SDF/噪声/色带），配合程序化网格粒子与后续 ribbon；**零贴图依赖** |
| 作者管线 | 作者在 Blender 做**时间轴**（时长、发射器轨迹、阶段 marker）；`.kdx.lua` 配置粒子/材质参数与事件语义；导出脚本把两者合并成运行时 Lua 数据 |
| 运行时切分 | **CPU 时间轴 + GPU 粒子**：CPU 只做时间轴求值/事件/生成指令；GPU 负责粒子模拟与绘制；**零逐帧回读** |
| 渲染集成 | 渲染图 catalog 特性 `vfx`（plan/ops 挂 compute 模拟 + 粒子绘制节点，写 `scene_hdr`）；不塞内建固定图 |
| 与编辑器/玩法 | 玩法 `play_script` 发播放意图；格子编辑器经协议发预览命令；渲染层不反向依赖游戏层 |
| 首版两个样板 | `fireball` 1.20 s（蓄力→飞行→命中余韵）/ `ice_spike` 1.00 s（凝霜→冰锥喷发→碎裂余韵） |

## 1. 范围与明确不做

做：
- 声明式效果数据（Lua sidecar）与 Blender 时间轴导出/校验管线
- 持久化 GPU 粒子池、compute 模拟、indirect 绘制、程序化材质（billboard + 程序化低模网格）
- CPU 时间轴实例、阶段 marker、暂停/倍速/跳过/取消
- 回合制/ATB 玩法触发、格子编辑器选中实体/格子的预览
- B50 / 8060S 两机实测与截图回归

明确不做（首版）：
- 不做通用节点图/完整 VFX 编辑器；Blender 是离线时间轴工具，不替代引擎编辑
- 粒子不参与光照、阴影、物理碰撞与 gameplay 判定；不改变 `simHash`
- 不做粒子间碰撞、吸引子、GPU 侧时间轴逻辑、GPU 回读
- 不做贴图/序列帧资产依赖（需要时另议）
- 不做骨骼 socket 挂点（首版锚点 = 实体摆放原点 + 朝向 yaw；后续再扩骨骼挂点）
- 不做透明粒子严格深度排序（见 §8）

## 2. 分层与模块归属

| 层 | 职责 |
|---|---|
| `kdxbase` | VFX 描述类型、Lua 解析/校验、曲线求值、时间轴运行时（`VfxRuntime`：效果实例表、锚点换算 caster/target/between、生命周期/时间缩放/marker/light_flash 事件）、时间轴采样后的纯数学、生成指令枚举；零设备可单测 |
| `kdxscene` | 只留渲染图特性侧：图契约（`vfx_graph_contracts`）、catalog 登记（`render_graph_features_catalog*`）、Lua plan/ops 消费（`data/plans/vfx_plan.lua`） |
| `kdxgfx` | 持久粒子存储缓冲池、资源/管线持有 |
| `kdxframe` | compute 模拟与粒子绘制的录制、与图执行/ShaderRegistry/StateKit 接线 |
| `kdxgame` | `play_script` 侧的 VFX 播放/查询绑定（经通用 FFI 宿主与外接上下文，不 import 渲染器） |
| `kdxeditor` / `app` | 编辑器协议里的预览命令；`app` 组合根接线配置装载、玩法触发、场景锚点、渲染器 |
| Blender 侧（NAS `goldensun_assets/vfx/`） | `.blend` 时间轴、作者 `.kdx.lua`、`export_vfx.py` 合并导出、`validate_vfx.py` 结构校验 |

命名占位（落地时按行数/职责再拆，不以此为准）：`kdx/base/vfx/vfx_descriptor.cppm`、`kdx/base/vfx/vfx_runtime*.cppm`、`kdx/frame/vfx_particles*.cppm`、`kdx/gfx/resources/vkresources_vfx.cppm`、`kdx/shaders/vfx_*.slang`、`tests/test_vfx_descriptor.cppm`。

## 3. 数据契约

### 3.1 文件与目录（NAS 侧）

```text
goldensun_assets/vfx/
  fireball.blend           # Blender 时间轴源工程（30 fps，0..36 帧）
  fireball.kdx.lua         # 作者配置：粒子/事件参数（不含 track）
  ice_spike.blend          # 30 fps，0..30 帧
  ice_spike.kdx.lua
  export_vfx.py            # Blender 内运行：读 .blend + .kdx.lua → 合并写 export/
  validate_vfx.py          # stdlib 校验导出的 sidecar（结构/时间/预算/未知键）
  export/
    fireball.kdx.lua       # 运行时产物（含 baked track），勿手改
    ice_spike.kdx.lua
```

引擎侧从配置目录加载：`data/vfx/<id>.kdx.lua`（如 `qa/configs/<name>/data/vfx/fireball.kdx.lua`，来自 `vfx/export/` 安装）。玩法脚本/场景配置以 id 引用效果。

> 现状注记（2026-12-30）：NAS 上当前文件名仍是 fireball.rgl.lua / ice_spike.rgl.lua，
> 导出目录 export/ 下为 *.rgl.lua（2026-12-30 用户确认「资产还没改名，以后顺手改」）；本计划的 `.kdx.lua`
> 是目标命名，仓内配置目录与接口口径不变，待 NAS 改名后同步。

### 3.2 Blender 工程约定（作者按此做）

- **单位/坐标**：米；引擎坐标 = `x=Blender x`、`y=Blender z`、`z=-Blender y`（与资产导出同口径）。
  **效果本地正前方 = 引擎 +Z = Blender -Y**，上方 = 引擎 +Y = Blender +Z。
- **场景时间**：`fps = 30`（`scene.render.fps=30`），`frame_start = 0`，`frame_end = duration*30`；
  导出时长 `duration = (frame_end - frame_start) / fps`。所有曲线/轨迹按真实秒数导出。
- **集合**：一个 `.blend` = 一个效果；内容放集合 `VFX_<id>`。仅用于预览的网格/相机/灯放 `PREVIEW_*` 集合，导出忽略。
- **锚点空物体**（集合内必须存在）：
  - `A_caster`：位于 `(0,0,0)`；
  - `A_target`：位于 `(0,-1,0)`（仅作 1 m 参考方向/直观摆放；`between` 的 u=1 位置）；
  - `A_between`：位于 `(0,0,0)`（`between` 空间父级）。
- **发射器空物体**：命名 `E_<emitter_id>`，其 **Parent** 必须是 `A_caster` / `A_target` / `A_between` 三者之一，
  父级决定 `space`：分别为 `caster` / `target` / `between`。
  - 发射器运动 = 对象本地 location/rotation/scale 关键帧（`A_caster`/`A_target` 空间下为米制刚体局部坐标；
    `between` 空间下：`-Y_Blender` 为归一化进度 `u ∈ [0,1]`（0=施法者、1=目标），`X_Blender`/`Z_Blender`
    为横向/高度偏移（米）。`between` 供投射物等点状发射器用，避免大尺度形状随目标距离拉伸）。
  - 无关键帧 = 常量本地变换（导出为单 key）。**30 fps 只是 key 的密度，不是运行时帧率**：
    导出器按误差阈值自适应加密关键帧（快轨迹可 >30fps key），旋转导出单位四元数走最短弧 slerp，
    不允许把 Euler 角直接线性插值；只支持 location/rotation/scale/自定义空对象，
    不支持约束、驱动器、几何节点、形态键、粒子系统烘焙（遇到就报错）。
  - 发射器自身不建模、不挂材质；形状/程序化材质由 `.kdx.lua` 决定。
- **时间轴 marker**（`scene.timeline_markers`，名字精确）：
  - `release`（必填）：出手/释放点；
  - `hit`（必填）：命中结算点（伤害/效果生效逻辑读取此时刻）；
  - 其他 marker 名 = 事件名，其语义与参数在 `.kdx.lua` 的 `events` 同名键声明（例如 `hit` 同名挂 `light_flash` 也可以）；
  - `end` 可省略（导出自动补 `duration`）；未知 marker 名且无 `events` 同名项 = 导出报错。
- **运行时锚点**（首版）：`caster`/`target` 锚点原点 = 实体摆放原点（脚底/地表基准），朝向 = 实体 yaw；
  高度偏移写在发射器轨迹里（如胸口 +1.2 m）。`between` 用 caster 位置指向 target 位置的实际距离映射 `u`。
  效果自身不假设固定世界坐标，也不写死目标距离。

### 3.3 侧枝（sidecar）schema

作者配置（`vfx/<id>.kdx.lua`）的顶层：

| 键 | 类型 | 说明 |
|---|---|---|
| `format` | int | 必须为 `1` |
| `id` | string | 必须 = 文件名基名 = Blender 集合名后缀 |
| `mode` | string | `"oneshot"` 或 `"loop"` |
| `budget` | table | `{ maxParticles = int }`，单效果存活粒子上限（缺省 2048，硬上限 8192） |
| `events` | table | 可选；键 = Blender marker 名，值 = 事件描述（首版只有 `kind = "light_flash"`） |
| `emitters` | array | 发射器列表（必须与 `.blend` 中全部 `E_*` 一一对应，不多不少） |

每个 emitter：

| 键 | 类型 | 说明 |
|---|---|---|
| `id` | string | 唯一；对应 Blender `E_<id>` |
| `space` | string | 必须与父级一致：`"caster"` / `"target"` / `"between"` |
| `shape` | string | `"billboard"` / `"mesh"`（首版；`"ribbon"` 留后续） |
| `mesh` | string | `shape="mesh"` 必填：`"proc:shard"`（首版程序化低模碎片，后续可扩 `proc:cone` 等） |
| `material` | string | 程序化材质预设 id；首版白名单：`spark` / `fire_core` / `ember` / `smoke` / `frost_mist` / `ice_crystal` |
| `blend` | string | 可选覆盖：`"add"` / `"alpha"`；缺省按材质预设 |
| `soft` | bool | 可选，是否软粒子（深度衰减）；缺省按材质预设 |
| `emit` | table | `rate = <标量时间曲线>`（个/秒，效果时间秒）；可省略（只用 bursts） |
| `bursts` | array | 可选；`{ at = <秒数或 marker 名>, count = <正整数> }`，按时间升序 |
| `lifetime` | number/曲线 | 粒子寿命（秒）；标量或效果时间曲线 |
| `speed` | number/曲线 | 初速（m/s）；标量或效果时间曲线 |
| `spread` | table | `{ angle = 0..180, radius = 米, direction? = {x,y,z} }`；`angle` 为绕方向的半锥角（180=全向），`direction` 为发射器本地单位向量（缺省 `{0,0,1}`），`radius` 为生成球半径 |
| `gravity` | vec3 | 世界坐标加速度（m/s²，引擎 Y-up），缺省 `{0,0,0}` |
| `drag` | number | 每秒速度衰减系数（0=无阻力），缺省 0 |
| `overLife` | table | 归一化寿命 `x∈[0,1]` 的曲线：`size`（标量，米/网格缩放，标量曲线）、`color`（vec4 线性 RGBA 曲线，RGB≥0，A∈[0,1]）、可选 `spin`（°/秒，标量曲线） |

曲线格式统一：`{ { t = <秒或归一化值>, v = <数或向量> }, ... }`，时间严格升序，段内线性插值；
效果时间曲线须落在 `[0, duration]`，`overLife` 须落在 `[0, 1]`。角度单位统一为**度**（与 `scene.lua` 的 rotation 一致），
位置为米，时间为秒，颜色为线性空间。

事件（`events[name]`，首版仅此一种）：

```lua
hit = { kind = "light_flash", space = "target",   -- caster | target | between；between 取该 marker 时刻位置
        offset = { 0.0, 1.0, 0.0 },                -- 锚点本地偏移（米）
        color = { 1.0, 0.55, 0.25 }, intensity = 8.0, range = 6.0, duration = 0.18 }
```

导出产物（`vfx/export/<id>.kdx.lua`，由 `export_vfx.py` 生成）另含：

- `duration`：秒（来自 Blender 帧范围）；
- `markers`：`{ release = <秒>, hit = <秒>, end = <秒>, ...每个 Blender marker }`；
- 每个 emitter 的 `track`：由 Blender 按误差自适应采样得到的本地变换 key 数组；
  - `caster`/`target`：`{ t, pos = {x,y,z}, rot = {x,y,z,w}, scale = {sx,sy,sz} }`
    （引擎局部坐标，`rot` 为单位四元数 glTF xyzw 序，相邻 key 最短弧 slerp，禁止 Euler 线性插值）；
  - `between`：`{ t, u = <0..1>, offset = {x,y}, scale = {sx,sy,sz}, yaw_deg = <number> }`
    （`offset.x` 横向、`offset.y` 向上，均米；`u` 归一化前向进度；`yaw_deg` 走最短路径增量插值）。

运行时在连续秒 `t` 上对值求值，不把帧数当自变量：位置/尺度/颜色/标量分段线性（或导出 cubic），
旋转 slerp，VFX 曲线 LUT 与 CPU 求值同一规则。

校验规则（`validate_vfx.py` 与引擎装载器同口径，失败即启动/导出报错，不静默回落）：
未知键/非法枚举/重复 emitter id；emitter 与 `E_<id>` 不一一对应；缺 `release`/`hit`；
marker 越界或非单调；曲线时间不升序或越界；`budget.maxParticles` 小于 burst 之和；
`shape`/`mesh`/`material` 交叉字段不完整；未知 `events.kind`。

### 3.4 首版两个样板（作者按此建模，时长短可调参数、marker 语义不变）

**`fireball` — 1.20 s（30 fps，帧 0..36）**

| 阶段 | 时间 | Blender marker | 视觉/发射器 |
|---|---|---|---|
| 蓄力/起手 | 0.00–0.20 s | `release` @ f6 (0.20) | `E_cast_spark`（caster）：少量火星向外散 |
| 飞行 | 0.20–0.60 s | — | `E_projectile`（between）：从 caster(u=0) 线性飞到 target(u=1)；拖尾火核+火星 |
| 命中 | 0.60 s | `hit` @ f18 (0.60) | `E_impact_burst`（target）：全向爆发火星；`E_impact_core`（target）：瞬时火核闪光；`hit` 事件挂 `light_flash` |
| 余韵 | 0.60–1.20 s | — | `E_impact_smoke`（target）：余烬/烟缓慢消散至 1.20 结束 |

Emitter 建议参数（写进 `fireball.kdx.lua`，数值允许调，形状/材质按表）：
- `cast_spark`：`shape="billboard"`, `material="spark"`, `space="caster"`, `rate` 0→~180 到 0.2 后归零，`bursts` `{ at="release", count=30 }`，`lifetime=0.22`, `speed=1.4`, `spread={angle=40,radius=0.05}`, `gravity={0,-0.5,0}`, `drag=0.5`, `overLife.size` 0.08→0.01、`color` 橙黄→红透明。
- `projectile`：`space="between"`, `shape="billboard"`, `material="fire_core"`, `rate` 只在 0.20–0.60 为 ~160（两端归零），`lifetime=0.25`, `speed=0.4`, `spread={angle=12,radius=0.06}`, `drag=1.5`, `overLife.size` 0.25→0.05、颜色亮橙→暗红；`track` 在 f6→f18 从 u=0 到 u=1（LINEAR）。
- `impact_burst`：`space="target"`, `material="ember"`, `bursts={{at="hit",count=140}}`, `lifetime=0.45`, `speed=3.5`, `spread={angle=180,radius=0.06}`, `gravity={0,-2.0,0}`, `drag=1.0`，尺寸 0.12→0.01。
- `impact_core`：`space="target"`, `material="fire_core"`, `bursts={{at="hit",count=12}}`, `lifetime=0.20`, `speed=0.8`, `spread={angle=180,radius=0.02}`，尺寸 0.35→0.0。
- `impact_smoke`：`space="target"`, `material="smoke"`, `rate` 约 0.60–1.20 从 40 降到 0，`lifetime=0.55`, `speed=0.4`, `spread={angle=45,radius=0.25,direction={0,1,0}}`, `gravity={0,0.3,0}`, `drag=1.2`，尺寸 0.25→0.8、灰色 alpha 淡出。
- `budget.maxParticles = 1200`。

**`ice_spike` — 1.00 s（30 fps，帧 0..30）**

| 阶段 | 时间 | Blender marker | 视觉/发射器 |
|---|---|---|---|
| 凝霜预警 | 0.00–0.20 s | `release` @ f6 (0.20) | `E_frost_gather`（target）：地面环形霜雾聚起 |
| 冰锥喷发 | 0.20–0.50 s | — | `E_ice_shards`（target）：程序化 3D 碎片（`proc:shard`）向上锥形喷发，0.50 前消亡 |
| 命中/碎裂 | 0.50 s | `hit` @ f15 (0.50) | `E_shatter_shards`（target）：碎片全向飞散；`E_frost_burst`（target）：冷雾爆开；`hit` 事件挂冷色 `light_flash` |
| 余韵 | 0.50–1.00 s | — | `E_frost_mist`（target）+ 碎屑淡出至 1.00 |

Emitter 建议参数：
- `frost_gather`：`billboard`, `frost_mist`, `rate` 0–0.20 约 80 后归零，`lifetime=0.25`, `speed=0.2`, `spread={angle=20,radius=0.5,direction={0,1,0}}`, 尺寸 0.15→0.35（淡蓝白低 alpha）。
- `ice_shards`：`shape="mesh"`, `mesh="proc:shard"`, `material="ice_crystal"`, `bursts={{at="release",count=24}}`, `lifetime=0.30`, `speed=3.2`, `spread={angle=15,radius=0.15,direction={0,1,0}}`, `gravity={0,-8.0,0}`, `overLife.size` 0.18→0.35 再收?（size 曲线可只给增长/衰减段，首版 0.20→0.30）。
- `shatter_shards`：`shape="mesh"`, `mesh="proc:shard"`, `material="ice_crystal"`, `bursts={{at="hit",count=80}}`, `lifetime=0.35`, `speed=2.5`, `spread={angle=180,radius=0.2}`, `gravity={0,-5.0,0}`, `drag=0.8`, 尺寸 0.08→0.02。
- `frost_burst`：`billboard`, `frost_mist`, `bursts={{at="hit",count=50}}`, `lifetime=0.40`, `speed=1.4`, `spread={angle=180,radius=0.2}`, `drag=1.5`, 尺寸 0.25→0.6。
- `frost_mist`：`billboard`, `frost_mist`, `rate` 0.50–1.00 从 50 降到 0，`lifetime=0.45`, `speed=0.3`, `spread={angle=30,radius=0.45,direction={0,1,0}}`, `gravity={0,0.2,0}`, 尺寸 0.3→0.7。
- `budget.maxParticles = 1200`。

> 上述参数是首版作者配置的起点，不是引擎硬编码；材质预设 `spark`/`fire_core`/`ember`/`smoke`/`frost_mist`/`ice_crystal` 的程序化图案与混合方式在 shader 侧实现并登记白名单。

### 3.5 交付与检查流程（“我做好了你检查”）

作者交付：
1. `goldensun_assets/vfx/<id>.blend`（按 §3.2 约定；至少先交 `fireball`、`ice_spike`）；
2. `goldensun_assets/vfx/<id>.kdx.lua`（按 §3.3 作者配置，emitter id/material/参数/事件；不含 `track`）；
3. 运行 `export_vfx.py` 与 `validate_vfx.py`，产物落 `vfx/export/<id>.kdx.lua`（如工具尚未就绪，先交前两项，由引擎侧补跑）。

引擎侧检查（接入时）：
- `validate_vfx.py` 结构校验 + 引擎 `vfx_descriptor` 装载单测同口径；
- Blender 时间轴/时长/marker 与 sidecar 对账（`release/hit` 与发射 windows 是否一致）；
- 用固定机位 headless 预览（`qa/configs/vfx_demo` 或 app 的预览命令）出关键帧截图，检查阶段时间、粒子数量级、无黑屏/暴亮/穿帮；
- 双机（B50 / 8060S）跑通并用 GpuProfiler 记录 `vfx_sim`/`vfx_draw` 读数。

## 4. 时间插值契约与 GPU 粒子后端

### 4.1 时间与插值契约

Blender 30 fps 只是关键帧密度，不是运行时帧率；**帧数不需要对齐，需要的是在连续秒上求值**。
跑之前先定死三层，避免「插值」变成一个含糊口号：

1. **关键帧/曲线重建（值层，`kdxbase`）**：统一 sampler 接口——标量/向量分段线性（可选 cubic/Hermite）、
   旋转**最短弧四元数 slerp**、时间 clamp/loop；与骨骼动画 `animation.cppm` 现有 sampler 同口径
   （Step/Linear + rotation slerp；CUBICSPLINE 现仍拒绝，后续若统一扩展则两边共享）。
   **不在 VFX 里再造第二套旋转插值**；CPU 曲线求值与 GPU LUT 烘焙用同一份规则与单测向量。
2. **逻辑时钟 vs 表现时钟**：`release/hit/end` marker、伤害结算、ATB 倍速/暂停走玩法逻辑时钟
   （固定步/确定性口径）；渲染画面用连续展示时间——若逻辑按固定步推进，效果展示时间取
   `t_prev + alpha * (t_cur - t_prev)`，`alpha` = 固定步累积余量（来自调度层，是派生量不是新状态；
   方向见 `docs/确定性_讨论稿.md`）。发射器轨迹与参数曲线是纯函数，直接按展示时间采样，
   **不靠逐帧快照插值**。
3. **GPU 粒子在展示帧上模拟**：视觉粒子不参与 `simHash`/玩法确定性，按渲染帧 dt（展示时间差）积分；
   不为它做 tick 双缓冲状态插值（贵且不必要）。dt 做上限/子步，低帧率不乱穿/不乱爆；
   spawn 计数 = rate 曲线在展示时间区间上的积分累加余数，**连续发射不卡在 30fps/tick 上**。
   marker 事件在逻辑时钟跨越时触发，与画面最多差 ≤1 tick，回合制/ATB 可接受且可记录。

**插值不解决的事**（别混）：命中判定/事件时刻仍是离散逻辑时间；大 dt 的物理/粒子需要子步而不是插值；
运动模糊/时序抗锯齿不属于插值；跨厂商 GPU 模拟不保证逐位一致。

> 引擎层面「固定步 → 渲染帧 alpha 插值」尚未落地：设计在 `docs/T2b_渲染插值_设计稿.md`
> （默认 `off`、必须成片改），它在议题二里的位置与现行时间层 → `docs/确定性_讨论稿.md` §2 T2b
> （`kdx/base/physics/physics.cppm` 头注释明确暂不做位姿插值，高刷屏 1 帧级台阶）。它属于通用时间层，
> 不夹带进 VFX；VFX 首版只落 §4.1 第 1–3 条，全局 alpha 落地时展示时间直接接同源 alpha，不另造时钟。

### 4.2b GPU 优先原则（2026-12-23 拍板）

**CPU 只产"发射指令"，不产粒子状态**：CPU 只做时间轴求值/代码级 marker/事件、每 emitter 的生成数
（rate 积分 + 小数余数）与发射器变换，写小批量 `VfxSpawnCommand`；**不维护 CPU 粒子数组、不逐粒子
算位置/速度/颜色/尺寸/寿命、不逐粒子循环**。粒子初态（生成位置/方向/速度/随机属性）、积分、曲线
求值（LUT）、culling 压缩与 indirect 绘制参数全部住 GPU。任何「先在 CPU 算好再上传」的粒子字段
都算偏离本原则（需要在读数/偏差表里点名理由）。曲线 LUT 由 CPU 侧同一采样规则烘焙、GPU 侧查表。

## 4.2 GPU 粒子后端

- **存储**：持久化 storage buffer 粒子池（默认总容量 32768 粒子），按效果预留/回收槽位；**不逐帧分配、不回读**。
  每粒子紧凑定长布局（位置/速度、年龄/寿命、seed、颜色/尺寸/旋转、emitter 索引等），shader 与 C++ 共用同一布局契约。
- **每帧数据流**：
  1. CPU 时间轴求值 → 每 emitter 计算本帧整数生成数（rate 曲线积分累加小数余数，保证确定性、不靠 GPU 计数器）与
     burst 计数 + 发射器变换（含锚点合成）→ 写入小批次生成指令（`VfxSpawnCommand`）上传；
  2. compute pass：`spawn`（按指令在粒子槽位生成初态：随机方向/速度/寿命/颜色，用 per-particle hash +
     实例 seed）→ `simulate`（积分、重力/阻力、寿命/尺寸/颜色/旋转 LUT 求值、culling 标记）；
     曲线在实例启动时烘成小 LUT 上传，逐粒子查表插值，避免 shader 内搜索关键帧；
  3. 绘制（**mesh shader 主路线**，2026-12-23 裁决）：无独立「compute 压缩 + 间接参数」pass——
     `vfx.draw` 是 `RgPassKind::graphics` 自定义节点（`GraphicsPassBody`，先例 = `shadow_meshlet`
     task/mesh pipeline），task shader 读粒子 buffer 做死粒子/视锥/预算 cull 并 `EmitMeshTasksEXT`
     发 mesh workgroup；mesh shader 按粒子属性直接发射 billboard 四边形或 `proc:shard` 几何
     （无顶点/索引缓冲、无 vertex pulling 固定管线），fragment 用程序化材质。
     **走直派（`vkCmdDrawMeshTasksEXT`）而不是间接 mesh draw**：gfx1151 上该间接×mesh 取数链
     缺陷 Mesa 已修复（2026-12-23 用户确认），直派不再是 bug 规避而是**更简单的主线**——
     照 `shadow_meshlet` 的 `MDI_DIRECT` 先例，grid X = CPU 从**活动实例槽位表**算出的 task
     组数（每实例按预留槽位/每 task 组覆盖的粒子数上界，CPU 不读粒子存活数；组数本来就是 CPU
     已知的，无需间接参数 buffer），task shader 对空组/死粒子早退（`gcX==0` 不发
     `EmitMeshTasksEXT`）；单次直派组数设上限常量，超限按活动实例槽位区间拆多次直派。
     无活动 VFX 实例时由 CPU 实例表跳过整个 draw。粒子 buffer 只是「sim compute 写 → draw 读」
     的一条图边；
  4. 实例结束/取消：CPU 释放槽位并换代（粒子的 generation 不匹配即丢弃），不等自然消亡。
- **渲染原语（mesh shader 统一发射）**：
  - `billboard`：task cull 后 mesh shader 每粒子发 4 顶点 2 三角，fragment 用程序化 shader
    （软圆/SDF 噪声/色带/溶解；`add` 或预乘 `alpha`），面向相机，可选按速度拉伸（后续）；
  - `mesh`：`proc:shard` 等程序化低模实例模板（模板顶点/索引由引擎生成并缓存到 shader/常量，
    mesh shader 按每粒子变换发射），首版用于冰锥；
  - `ribbon`/拖尾、屏幕扭曲/径向模糊不在首版（后续阶段）。
- **mesh shader 边界与代价**：task/mesh 只省几何装配与 cull，**不省 fragment 填充/带宽**——
  8060S 的瓶颈仍是程序化噪声与大面片 overdraw，`vfx.draw` 的真实瓶颈按 GpuProfiler 读数判；
  每 workgroup 的 `maxMeshOutputVertices/Primitives` 与 task payload 上限决定每批粒子数，
  billboard 与 `proc:shard` 分 workgroup 尺寸；mesh shader 不做透明排序（与首版不排序口径一致）。
  不做 vertex-pulling 固定管线备用分支（单管线路线；仅当实测证明 mesh shader 在 B50/8060S
  有阻塞缺陷才回评审）。
- **混合/深度**：HDR 加色为主，alpha 用预乘、深度测试开、深度写关；`soft` 开时在 fragment 采样场景深度做边缘衰减。
  首版不排序（加色无序；alpha 烟用低不透明度+软边缘接受），若验收出现明显残影再补排序/分层。
- **预算与性能（B50 / 8060S）**：单效果 `budget.maxParticles`；全局池耗尽 = 打 warning + 诊断计数并丢弃超限生成，不静默。
  不作 evict 逻辑；B50/8060S 均只用标准 Vulkan compute + `EXT_mesh_shader`（多厂商扩展、主路线；
  不用任何厂商私有扩展）。8060S 是共享带宽受限，
  控制大面片加色 overdraw 与噪声循环档数；若实测填充受限，再加半分辨率加色/软辉光分支（由读数驱动，先不做）。
- **不做光照/阴影**：粒子不写 G-buffer、不投影、不进 TLAS；亮感靠 HDR 自发光 + 现有 bloom/tonemap。

## 5. 渲染图与 TAA 集成

- 按 `kdx-render-feature` 裁决：登记 catalog 特性 `vfx`，由 plan/ops 往图里挂：
  - `vfx_sim`（compute，state=`vfx_sim`）：写粒子 buffer，读生成指令/曲线 LUT；
  - `vfx_copy`（blit）：把消费者当前色输入整幅拷到 `vfx_out`（rgba16_sfloat offscreen）——
    与 `water` 的链尾接法同形，避免直接改 TAA 输出污染 `taa_hist` 历史；无活动实例时
    节点体可跳过拷贝（图仍走布局链）；
  - `vfx_draw`（`RgPassKind::graphics` 自定义节点：task+mesh shader 管线，state=`vfx_draw`）：
    **图属 `vfx_out` 作为 colorWrite 输出**（load/store、不写深度）+ `depth` sampleRead 做 soft test，
    读粒子 buffer；这是 graphics pass 新增的「图属颜色附件」能力（见 `render_graph_precheck`
    的 graphics 白名单必须放行 `colorWrite`，`GraphicsPassBody` 拿到执行器解析好的目标
    view/layout/load-store）。完成后把 `swapchain_color_consumer()` 的当前色输入 redirect 到
    `vfx_out`（与 water/bloom 同一条链尾接线）；依赖用 `rg.*` 生成常量。
    `catalog` 登记：`providesPasses = {"vfx_sim", "vfx_copy", "vfx_draw"}`、
    `providesAttachments = {"vfx_out"}`、`after = {"aa.taa", "aa.fsr", "ssr", "ao_apply", "water"}`、
    `before = {"bloom"}`；锚点用 `swapchain_color_consumer()`（缺色输入 = 结构化拒绝），
    这样内建图与自定义 Lua 图两档都成立。
  不塞进 `deferredRenderGraphDesc` 固定图；自定义 Lua 图与内建图两档都要有 golden/装配判据。
> **前置能力（已落地）**：① `LuaPlanProvider` 已支持多 feature（water + vfx 同装一个 provider）；
> ② graphics pass 已可声明图属 `colorWrite` 输出，执行器经 `GraphicsPassTargets` 把解析好的
> view/layout/load-store/renderRect 交给 `GraphicsPassBody`（`buildGraphicsPassTargets`，图产布局链/barrier）。
> **裁决（2026-12-23，已按此实现）**：渲染图侧按 **Lua 扩展**落地，不写进 built-in C++ 固定图，也不新增生产
> C++ plan（一个特性一个 plan owner）：
> - catalog 登记特性 `vfx`（`providesPasses = {"vfx_sim", "vfx_copy", "vfx_draw"}`、
>   `providesAttachments` 含 `vfx_out` 与四张 buffer 附件），图内 pass 名/state 名/附件名进
>   `kdx/scene/render_graph/render_graph_contracts.cppm`（单一来源），再 `just lua-graph-api` 生成 `rg.*` 常量；
> - 生产 plan = `kdx/data/plans/vfx_plan.lua`（对象 builder，模板 `water_plan.lua`；只发 `RgEditOp`，
>   不碰 Vulkan/shader/资源生命周期），`LuaPlanProvider` 在 `main_graph` 按 `vfx` 门装载并挂
>   `RgGraphAssemblyContext::planProvider`；门开而脚本装载失败 = 拒启动，不回落 C++；
> - 不登记同一个 `vfx` 的 C++ 生产 plan；需要 oracle 时只进 tests；
> - `vfx_sim`（compute bodyOwned）、`vfx_copy`（blit）、`vfx_draw`（graphics，写 `vfx_out`）的
>   插入点同时覆盖内建图与自定义 Lua 图（`configs/render_graph.lua` 有 `attachments`/`passes` 时也成立），
>   两档都有形状 golden。链尾除图上的 redirect 外，还要同步烘焙成片消费者的描述符通道
>   （`tonemap_vfx` / FSR 色输入 `vfx_out` 档，见 `render_graph_runtime_plan*` 与 `main_vfx.cppm`）。

- **TAA 口径（已实测，B50）**：`vfx_draw` 执行序在 `taa` 之后、`bloom`/`tonemap` 之前，且 `vfx` 三枚 pass
  对 `taa_hist` 零读写（`vfx_copy` 拷的是 `taa_out`，不污染历史）；11 帧 `aa=off` vs `aa=taa` 对比
  粒子能量比 ∈ [0.999, 1.001]、面积差 ≤0.2%、质心差 ≤0.6px，无时域滞后混合；验收硬判据保持
  = 高速粒子无可见残影、无闪烁。FSR 时域档粒子无 motion vector，实测能量比 off 高约 3.4%
  （纯空间 0.13%），暂登记为后续观感风险，非接线 bug。

- 现有 `GpuProfiler` 已自动有 `vfx_sim` / `vfx_draw`（及 `vfx_copy`）段读数；`just regress-vfx` 截图回归
  覆盖火球命中（f36）与冰锥喷发（f21）两锚；`just regress` 既有锚共用 `tools/regress.py` 的 `--config-base`。

## 6. 与格子编辑器 / 回合制 ATB 的接口

- **玩法时间轴**：`play_script` 只发意图 `play_vfx(id, caster_entity/cell, target_entity/cell, opts)`，返回句柄
  （可查询 `duration` 与 `markers.release/hit/end`，可 `cancel()`）。战斗逻辑读取 `hit` 时刻做伤害结算与顿帧/音效同步，
  **不硬编码演出时长**。ATB 倍速/暂停/跳过作用于玩法时钟→效果展示时钟（`dt * speed`）；跳过 = 推进到结束并回收实例。
- **锚点**：从 ECS/格子位置取 caster/target 摆放原点与 yaw；`between` 由两位置算前向与距离；无骨骼 socket（后续扩）。
- **事件**：`light_flash` 等事件由时间轴跨越 marker 时发到场景事件/ECS/点光通道（复用现有动态灯），不在 VFX 层自持灯。
- **格子编辑器预览**：编辑器通过类型化协议提交预览命令（effect id + 选中实体/cell + play/stop），`app` 转给 VFX 运行时，
  以独立预览实例播放（不计入玩法状态、不写 doc、不存档）；未知 id/坏 sidecar 通过协议回错误并点名。编辑器不 import 渲染器。
- **常驻效果**：`mode="loop"` 复用同一时间轴/实例系统（后续用于火把、魔法阵、陷阱预警）；首版只需把循环与实例槽位留好接口。

## 7. 阶段与验收

| 阶段 | 内容 | 验收判据 |
|---|---|---|
| **P0 数据层 + 工具** | `vfx_descriptor`（解析/校验/曲线求值/四元数 slerp/生成指令枚举）+ 单测；NAS `export_vfx.py` / `validate_vfx.py`；缓存 fireball/ice_spike 样例（作者交付后合并导出） | `just test` 新用例绿：合法样例通过；未知键/乱序曲线/缺 marker/emitter 不匹配/超预算逐条必红；标量/向量曲线+旋转最短弧 slerp+clamp/loop+时间缩放单测；`validate_vfx.py` 对两样板产物通过 |
| **P1 GPU 粒子后端** | 粒子池/资源、compute spawn+sim、task/mesh 直派 billboard + `proc:shard` 网格、程序化材质白名单；QA 场景固定机位出图 | 无 CPU 回读、无逐帧分配；headless 帧序列非黑屏且粒子随帧演进；B50 已出图并落盘 GpuProfiler 读数（8060S 待测） |
| **P2 渲染图 + TAA** | catalog 特性 `vfx` + Lua plan（`vfx_copy`→`vfx_sim`→`vfx_draw` 写 `vfx_out`；`tonemap_vfx`/FSR 色链）；TAA 顺序/无残影实测；自定义图兼容 | 内建图与自定义图测试绿；TAA/bloom/water/FSR 组合 B50 实测通过；`just regress-vfx` 两锚通过 |
| **P3 时间轴运行时 + 玩法/编辑器** | 效果实例/锚点/事件/暂停倍速跳过取消、展示时间连续采样（含 alpha 口径）、`play_script` 绑定、格子编辑器预览命令、`light_flash` 点光事件 | 无设备单测时间轴/marker/时间缩放/跨帧率求值一致（同一秒出同一采样值）；真机演示：格子编辑器选施法者与目标格，触发火球 1.2s / 冰锥 1.0s，暂停/×2/跳过/取消行为符合；`hit` 时刻同步结算 |
| **P4 后续原语** | ribbon/拖尾、闪电/光束、更多程序化网格、透明排序/半分辨率（按实测需要） | 各原语独立验收；不破坏 P0–P3 判据 |

## 8. 已知风险 / 待实测

- **TAA/后效顺序**：已实测（B50）通过；同帧 TAA 抖动相位会让粒子区与 `aa=off` 有逐像素残差（能量/面积/
  质心/包围盒对齐 0.1% 内、无滞后混合），属亚像素抖动预期；若观感需要再评估 velocity MRT。
- **8060S 填充率/带宽**：**尚未复测**（现有全部真机读数来自 B50）；大面片加色与噪声循环可能先撞带宽；
  以两机读数决定是否加半分辨率/简化材质档。
- **FSR 时域 × 粒子**：粒子在色输入里但无 motion vector，实测能量比 off 高约 3.4%（纯空间 0.13%），
  暂登记为观感风险；若可见拖影再评估 velocity MRT。
- **透明排序**：alpha 烟首版不排序；若明显遮挡错误再补按深度/发射器排序或 OIT，不预先上复杂度。
- **噪声重复实现**：程序化材质需要噪声模块；优先复用现有 `procedural_noise.slang` 口径，避免第二套噪声真相源（实现前核对 shader import 边界）。
- **GPU 模拟跨厂商**：不作为 gameplay 确定性依据；逻辑 marker/伤害结算在 CPU；截图回归按语义/区域与容差，不逐像素跨卡对齐。
- **Blender 导出子集**：约束/驱动器/几何节点等不支持项必须导出报错；作者只用空物体关键帧 + marker；
  固定 30fps 逐帧线性化对快弧不够（需误差自适应加密 + 旋转四元数 slerp），导出器实现时必须带该口径。
- **引擎级固定步→渲染 alpha 插值尚未落地**：VFX 展示时间先按连续秒/展示时钟自持；全局铺开时接同源 alpha，别形成两套时钟。
- **锚点局限**：首版无骨骼 socket，法术起点按实体原点+yaw；需要逐骨骼挂点/多段飞行时另立子阶段。

## 9. P0 实施口径（2026-12-23 开工）

- **运行时描述 = 导出产物**：引擎 `vfx_descriptor` 只吃 `export/<id>.kdx.lua`（必须含 `duration`、
  `markers`、每个 emitter 的 `track`）；作者那份不含 `track` 的 `<id>.kdx.lua` 只交给
  `export_vfx.py` / `validate_vfx.py`，不进运行时装载器。
- **材质预设缺省**（`blend` / `soft` 省略时按此表，`.kdx.lua` 显式值可覆盖）：

  | material | blend | soft |
  |---|---|---|
  | `spark` / `fire_core` / `ember` | `add` | `false` |
  | `smoke` / `frost_mist` | `alpha` | `true` |
  | `ice_crystal` | `alpha` | `false` |

- **首版曲线插值只有线性**（`overLife` 归一化 `t∈[0,1]`；效果时间曲线 `t∈[0,duration]`）；
  旋转用四元数最短弧 slerp（`yaw_deg` 走最短路径增量）；一次性效果时间夹取、`loop` 回卷。
- **夹具**：作者交付物在 NAS `goldensun_assets/vfx/`；导出产物落 NAS `vfx/export/<id>.kdx.lua`，
  并在 Knodax 仓内留一份副本 `tests/fixtures/vfx/<id>.kdx.lua` 供 `tests/test_vfx_descriptor.cppm`
  按源树路径加载（真产物，不另手写"长得一样"的假夹具）。
- **参考实现登记（只读事实/算法/默认值，不抄表达）**：Effekseer，
  `/home/robin/mounts/gm7000/program/Effekseer`，commit `b570008`（2026-10-30），根 `LICENSE` = MIT
  （`LICENSE_RUNTIME_DIRECTX` / `LICENSE_RUNTIME_VULKAN` / `LICENSE_TOOL` 另册，未读，不碰对应目录）。
  可读：粒子生成分布、更新公式、默认参数、GPU 粒子缓冲/计算/渲染形态、已知缺陷；不可抄：代码文本/
  注释/文件分解/结构体位布局/它自己的 bug。GPU 粒子参考入口
  `Dev/Cpp/EffekseerRendererCommon/EffekseerRendererCommon/EffekseerRenderer.GpuParticles.*` 与
  `Dev/Cpp/Effekseer/Effekseer/Parameter/Effekseer.GpuParticlesParameter.*`。
  任何进入实现的参考值必须在偏差表记录出处与「架构约束 / scope cut」分类。

## 10. 实施进展与验收读数（2026-12-23）

### 已完成（P0–P2；全部真机读数来自 B50 / gentoo-9950x）

- **P0 数据层 + 工具**：引擎 `kdx/base/vfx/vfx_descriptor*.cppm`（六个分区：values/curves/emitters/document/sample + 接口）
  严格解析 `export/<id>.kdx.lua`（含 duration/markers/track），曲线/轨迹采样与 `animation.cppm` 同口径；
  NAS `vfx/export_vfx.py`、`vfx/validate_vfx.py`（`--selftest` 56/56）已真跑导出两样板，产物落
  `vfx/export/` 与仓内真夹具 `tests/fixtures/vfx/`。单测 `tests/test_vfx_descriptor.cppm`：16 cases / 718 assertions
  （含真夹具装载）；7 条 harness 变异 + 主 agent 独立变异均验红。`loadVfxDescriptorFile` 做 id 与文件名基名对账。
- **P1 GPU 后端**：
  - 契约 `kdx/shaders/vfx_particles.slang` + `vfx_particles_schema.lua` → 生成
    `kdx/generated/vfx_particles_types_generated.cppm`（`VfxParticle` 64B / `VfxSpawnCommand` 80B /
    `VfxEmitterGpu` 96B / `VfxLutKey` 20B / `VfxDrawPush` 120B；state 位域 generation/material/shape/alive，
    `flags` bit0=soft、bit1=alphaBlend）；五个入口 shader `vfx_spawn.comp` / `vfx_simulate.comp` /
    `vfx_draw.task` / `vfx_draw.mesh` / `vfx_draw.frag`（全程序化材质、纯 GPU 生成初态/模拟/剔除/发射几何）。
  - CPU 侧 `kdx/base/vfx/vfx_runtime.cppm`（+ `:timeline` / `:impl` / `:events`）：rate 闭式积分 + 小数余数、burst 用 `ceil` 差分跨点、
    oneshot 回收/loop 回卷、实例固定槽区间 + 环形游标、emitter 持久槽 + generation 递增、between/caster/target
    锚点合成（减渲染原点）、overLife 3×16 LUT 烘焙；`tests/test_vfx_runtime.cppm` 13 cases / 1895 assertions，
    8 条变异验红。
  - GPU 侧 `kdx/gfx/backends/vfx_particle_pool.cppm` + `vkresources_vfx.cppm`（4 张持久 VMA buffer：粒子 2,097,152B /
    spawn 20,480B / emitter 24,576B / LUT 245,760B；staging 环 + pre barrier + copy）；`kdx/frame/passes/vfx_sim_body.cppm`
    （bodyOwned：上传 → spawn → barrier → simulate → barrier）与 `kdx/frame/passes/vfx_draw_body.cppm`
    （task+mesh+frag `RenderPipeline`，`GraphicsPassTargets` 的 `vfx_out` colorWrite，16 粒子/task 组，
    `drawMeshTasksEXT` 直派、4096 组上限拆分；预乘 `ONE/ONE_MINUS_SRC_ALPHA` + frag 对 add 输出 alpha=0）。
  - 装配 `kdx/app/render_features/main_vfx.cppm`：以图事实（有 `vfx_sim` pass）门控；门关零分配/零槽/零条目/零帧槽（附件数 61 基线：
    出厂 smoke 门关与不设门逐位一致）。`preRenderList` 帧槽（renderlist 之前，点光同帧；见 P3 收尾）推进时间轴；OffGraphSync 新门 `vfx` + 4 条边
    （`vfx_upload_to_sim` / `vfx_particles_prior_to_sim` / `vfx_spawn_to_simulate` / `vfx_particles_to_draw`），
    hazard/附件账本与测试同步。QA 触发（P1 临时探针）`KDX_VFX_PROBE=<id>`（门关不读 env；未知 id 响亮报错）。
  - QA 配置 `qa/configs/vfx_demo/`（`vfx.enabled=true`、deterministic 60Hz、固定机位、暗背景、真产物
    `data/vfx/{fireball,ice_spike}.kdx.lua`、README 记帧表/锚点/跑法）。B50 截图读数（vs 空场景差分）：
    fireball f12=1394px / f27=9615px / **f36(命中)=11479px=1.246%**（bbox (616,300)-(1009,396)）；
    ice f21(喷发)=15105px=1.639% / f30(碎裂)=7036px / f36=22510px；图像已人工看图确认无黑/爆亮/穿帮。
    `--sync` hazard 0；VVL errors=0。GpuProfiler（ice f30 32 帧）：`vfx_sim` GPU mean 0.029ms、
    `vfx_draw` GPU mean 0.031ms、`vfx_copy` 0.038ms，CPU 同段 0.016/0.015ms。
- **P2 渲染图 + TAA**：
  - 前置：`LuaPlanProvider` 多 feature；graphics pass `colorWrite` 图属目标 + `GraphicsPassTargets` /
    `buildGraphicsPassTargets`；`StateKit` 加 `vfx_draw`（depthTest 开/depthWrite 关/colorBlend 开/cull none）。
  - `kdx/data/plans/vfx_plan.lua`（唯一 plan owner）：`vfx_copy`(blit) → `vfx_sim`(compute bodyOwned) →
    `vfx_draw`(graphics) 全锚在 `swapchain_color_consumer()` 前并 redirect 其色输入；catalog `vfx`
    after `{aa.taa, aa.fsr, ssr, ao_apply, water}` / before `{bloom}`；`runtime.vfx.enabled` 门（默认 false，严格解析）；
    `kdx/scene/render_graph/vfx_graph_contracts.cppm` + `kdx/base/vfx/vfx_pool_contract.cppm`（容量/字节单一来源）；
    `tests/test_vfx_plan.cppm` 8 cases（内建图/自定义 Lua 图/拒绝面/次序/门映射/buffer 契约/water+vfx 多 provider/aa=taa·fsr 组合装配）。
  - 真机验证（B50）：TAA 下执行序 `taa → vfx_copy → vfx_sim → vfx_draw → tonemap → taa_commit`、描述符条目
    `tonemap_vfx`、TAA 无滞后混合（粒子能量比 0.999–1.001、无残影）；bloom 组合见粒子辉光（+16% 亮度）、
    `tonemap_bloom` 优先级正确；water/bloom+water 组合正常；FSR 空间/时域组合编译/出图/`--sync` 通过，
    `graphFsrColorInput` 的 vfx 档已进 128 组合单测。回归锚 `just regress-vfx`（火球 f36 `88b30d84…`、
    冰锥 f21 `aec11db6…`，各 2/2 同哈希）与 P1 基线逐位一致；既有 `just regress floor --start-frame 64`
    通过（读得 `673f122f…`，与 `configs/runtime.lua` 旧锚不同，未追因）。
  - 已知缺口/风险：**8060S 尚未复测**；FSR 时域无粒子 velocity 可能轻微累积（能量比 off +3.4%，纯空间 +0.13%）；
    task 组级剔除未做全局预算剔除；透明排序未做；`softDistance` 的 GPU 契约 schema 已有该字段
    （`kdx/shaders/vfx_particles_schema.lua`），但 sidecar 键与 CPU 可调路径未接，CPU 仍写具名常量
    `kSoftDistanceMeters`（`kdx/base/vfx/vfx_runtime_impl.cppm`）；
    `vfx_draw` 的 `vfx_out` 链路依赖 `wireVfxChain` 烘焙消费者描述符变体（不要再只 redirect 图边）。

### P3 落地记录（2026-12-26；代码与无设备单测已完成）

**P3-a 时间轴运行时硬化（已落，纯 CPU 单测）**

- `VfxEvent.at` 由 `parseEvents` 按同名 marker 填秒（`vfx_descriptor_document.cppm`；`test_vfx_descriptor`
  加 `flash.at`/`hit.at` 断言）。
- `VfxRuntime`（P3-b 起随 kdxbase 依赖移入 `kdx/base/vfx/vfx_runtime.cppm` + `:timeline` / `:impl` / `:events`）：
  `setPaused` / `setTimeScale`（runtime 级；有效展示 dt = `paused ? 0 : dt × scale`，非法倍速拒绝不夹取）、
  `skip`（oneshot 补发未跨越 marker/light 事件后立即回收；loop = stop 不发事件）、`drainEvents`
  （marker 跨越 + `light_flash`，取走即清空；marker 位置 release=caster / hit/end=target；闪光位置 = 锚点 +
  yaw 旋转 offset，between 沿 `u=at/duration` 插值 + 前向 yaw 帧 offset）、`instanceDescriptor`。
- 判据 `tests/test_vfx_runtime.cppm`：新增暂停/恢复总发射不变、2× 与 1× 同效果时间采样一致、release/hit/end
  各一次、skip 补发 hit 不重复/不复活、stop/clear 零事件、yaw/between 闪光位置闭式、loop 每周期重复；
  变异红线 M6–M11 写进文件头。

**P3-b `play_script` 绑定（已落，stub 同步）**

- `assembleVfx` 门开时把 `shared_ptr<VfxRuntime>` + `VfxFlashLights` 放进 registry ctx（门关不带键）。
- 7 条 typed FFI（参数只用标量/字符串；实现住 `play_script_vfx_ffi.cppm`，共享类型住 `play_script_context.cppm`）：
  `play_vfx(id, caster_x, caster_y, caster_z, caster_yaw, target_x, target_y, target_z, target_yaw)`、
  `vfx_duration(handle)`、`vfx_marker(handle, name)`（release/hit/end）、`vfx_cancel(handle)`、
  `vfx_skip(handle)`、`vfx_set_paused(bool)`、`vfx_set_time_scale(scale)`。锚点由脚本用现有
  `hero_position`/`cell_center` 计算后显式传入（表不跨界；玩法锚点选择留在 Lua）。
- `tools/play_script_api.hpp` + `tools/lua/play_demo_api.lua` 已重生成（`just lua-stub`）。
- 事件消费：`main_vfx` 的 preRenderList 帧槽是单一 `drainEvents` 取走方，把 marker / light_flash 转成中性
  `GameEventQueue`（`vfx.release` / `vfx.hit` / `vfx.end` / `vfx.light_flash`，带位置）；无队列只清空不累积。
- 判据 `tests/test_play_script.cppm`：真宿主跑临时 Lua 调 7 条 FFI（锚点换算 → skip 补发 hit 世界位置对账、
  坏 id 点名日志/坏句柄/坏 marker/非法倍速拒绝、cancel、暂停/倍速）；契约表更新为 30 条 extern。

**P3-c `light_flash` 点光通道（已落，数据面单测）**

- `scene_context.cppm` 加 `kVfxMaxFlashLights = 8` + `VfxFlashLight` / `VfxFlashLights` +
  `vfxFlashLightIntensity` / `addVfxFlashLight`（超容量丢弃并记 `dropped`）/ `advanceVfxFlashLights`
  （按展示 dt 递减、到期移除；dt=0 冻结）。
- `main_vfx` 帧槽把 `lightFlash` 事件加成活动项并按 `output().dtSeconds`（已含暂停/倍速）衰减，超容量
  warn 点名；`render_list_impl::fillLightData` 把活动闪光作为额外点光追加在场景灯之后（前向/DI 分家同场景点光；
  强度乘 `remaining/duration`；ctx 无键 = 逐位不变；不进 ECS `Light`/`simHash`/参数页/点光阴影选灯）。
- 容量：`main_scene_world::ensureForwardLightStorage` 在 `runtime.vfx.enabled` 时加 `kVfxMaxFlashLights`
  余量（DI/点光可见度按同一容量分配；门关不预留）。
- 判据 `tests/test_render_list_light.cppm`：闪光灯数据面（容量/衰减/到期/暂停/超限记账）+ `fillLightData`
  追加灯字段/相对原点位置/幂等空表/DI 分家/无场景灯分支。

**P3-d 编辑器协议预览命令（已落，协议与纯值控制器单测）**

- `editor_protocol.cppm` 新增命令 `PreviewVfx` / `StopVfxPreview` + 载荷
  （`vfxEffectId` + `vfxCasterCell`/`vfxTargetCell`）+ `submitPreviewVfx` / `submitStopVfxPreview`
  （空 effectId 当场拒；队列满当场拒）。
- `vfx_preview.cppm`（kdxgame 纯值控制器）：两格 → 格心 x/z + 该层表面 y 锚点（caster yaw 指向 target）；
  `VfxPreviewSession` 持独立预览句柄（停旧起新、stop 清空、null runtime 安全、错误原样点名）。
- app 驱动接线：`CellMapUiDriver` 命令体 preview/stop（ctx 无 runtime = 拒绝点名；失败回执带 effect 名与
  错误串）；试玩/退场/析构自动清预览；不写 doc/不进撤销栈/不存档。
- 判据 `tests/test_editor_protocol.cppm`（命令名/入队载荷/裸提交拒绝/队列满拒绝）+
  `tests/test_vfx_preview.cppm`（锚点闭式、越界/空 id/坏 id 点名、起/替换/停与 fireball hit 世界位置对账）。

**P3 收尾（2026-12-30，B50 / gentoo-9950x 实测）**

- **帧序修复（P3-c 点光同帧可见）**：原 `main_vfx` 的帧槽挂在 `renderListSystem` / `fillLightData`
  之后推进 VfxRuntime ⟹ fireball `hit`@f36 的 `light_flash` 在 f36 renderlist 里读不到，只能从 f37
  起进灯表。帧槽改挂 `preRenderList`（`taa` 之后、`renderlist` 之前；`RenderOrigin` 由 `projection`
  产出，VfxRuntime 不依赖 FrameDrawList），避免点光晚一帧；`kdx/base/input/frame_hooks.cppm` /
  `frame/ecs_impl.cppm` / `app/main_vfx.cppm` / `tests/test_frame_hooks.cppm` 同步改名并补顺序不等式
  （`projection < preRenderList < renderlist`，变异红线 Ⓖ = 挪到 renderlist 之后 → 判据红）。
- **B50 点光 A/B（命中帧）**：fireball 描述符 `intensity` 8.0→0.0 的另一份配置为 off 臂；f35 两臂
  同哈希 `be720ed3d61e`（SAME），**f36 起 DIFF**（on `a06da595c398` vs off `74e87b0a82bb`，
  diff_pixels=403291、bbox=(0,318)-(1280,720)、max_channel_diff=179；f36 两臂 403k 像素差，投影
  闪光中心 (971,360)，r=60 内平均 RGB 增量 71.45、r=200 内 35.88），f37 仍 DIFF。`range=6.0` 的
  点光把地面整体照亮属预期（左半屏 x<640 平均增量 9.87）。落盘（持久证据目录
  `~/program/kdx-artifacts/2026-12-30_vfx_p3_wrapup/`）：A/B 汇总文本、六张截图（on/off × f35/36/37）
  与单次运行日志。
- **测试/回归读数**：`just test` 2598 cases / 427051 assertions（两轮一致，新增 1 条 `projection <
  preRenderList` 断言）；`just regress-vfx`（B50）火球 f36 新锚 `a06da595c398`（有意 A/B：f36 多了
  本帧闪光，非退化）、冰锥 f21 `0e6778158b72`，各 2/2 逐位稳定、errors=0；`just gates` 六步
  （build / test / tools-check / checks --strict / rtgi-gate-on / velocity-check）全绿（退出码 0）。
- **TAA+bloom 观感复核（B50）**：`qa/configs/vfx_demo` 临时副本置 `aa="taa"`、`bloom.enabled=true`
  跑 fireball f36：smoke PASS（errors=0，attachments=30，纯白 0.000% / 纯黑 0.000%，p50=52.7 /
  p95=134.9）；看图粒子命中爆发与点光照亮参考盒/地面正常，无黑屏/爆亮/穿帮。截图与日志同住持久证据目录。

**P3 未完待办（真机/跨机，不进无设备 `just test`）**

- 编辑器 wx 真机交互演示：选格触发 fireball 1.2 s / ice_spike 1.0 s + 暂停/×2/跳过/取消/`hit` 同步
  结算（本次**未做**，仅协议与纯值控制器单测）；`KDX_VFX_PROBE` 暂留作 QA 内部口与 `regress-vfx` 锚。
- 8060S（RDNA3.5 共享内存）复测与 `GpuProfiler` 读数落盘：本次**未测**（主机 `strixhalo-gentoo`
  无法解析/不可达）；透明排序/半分辨率按实测决定（P4）。

## 11. 指针

- 架构与分层：`docs/架构.md`；渲染图特性：skill `kdx-render-feature`；Lua 数据/宿主：skill `kdx-lua-pilot`；
  测试纪律：skill `kdx-test-discipline`；DCC 导出先例：NAS `goldensun_assets/.opencode/skills/dcc-asset-export/SKILL.md`、
  `docs/资产元数据_plan.md`。
- 机器档案：`docs/机器档案/gentoo-9950x.md`（B50）、`docs/机器档案/strixhalo-gentoo.md`（8060S）。
- 作者资产目录：`/home/robin/mounts/robin-nas/raid5/goldensun_assets/vfx/`（本计划定义其约定，工具与样板资产由双方落地）。
