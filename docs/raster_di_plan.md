# 光栅直接光计划（统一直接光契约与 `di.raster` 路线）

> **状态：阶段 0–4 全部完成（2026-12-29）；8060S 1080p 纯光栅实测 12.03 ms（PASS ≤16.67 ms）。**
> 本计划与 `docs/ssgi_gtao_plan.md`（Hi-Z + GTAO + SSGI）正交配套：
> `ssgi_gtao_plan.md` 负责把 GI 与 AO 从逐帧 RT 迁出，本计划负责补齐**统一直接光契约**并新增
> **`di.raster`（现代光栅直接光）**生产者，在保证静态/动态点光源分离与透明物件正确性的前提下，
> 与 SSGI 及已落地的统一场景辐亮度场协作，支撑低端 RT 设备（如 Radeon 8060S）的 1080p 60 FPS 目标。
> 硬件背景与实测账 → `docs/8060s_1080p_60fps_plan.md` §11.3；GI/AO/Hi-Z → `docs/ssgi_gtao_plan.md`。

## 0. 一句话与动机

在 8060S（1080p `bistro-inner`，总帧 35.74 ms）上，RTGI 占 ~13.1 ms、RTAO 占 2.14 ms，
**ReSTIR DI 独占 ~14.0 ms**。只把 GI/AO 换成 SSGI+GTAO 整帧仍停在 ~24 ms（~42 FPS），摸不到 60 FPS
（16.67 ms）。本计划补齐仓内缺失的**统一直接光契约**，引入与 `di.restir` 互斥的正交语义槽实现
**`di.raster`**，通过**静态/动态点光源分离阴影**、**Tiled 剔除**、**球形区域光近场柔化**与
**SSGI / 统一场景辐亮度场三层协作**，把直接光成本压到低毫秒级，同时保留透明物件与动态光源的正确照明。

## 1. 目标与非目标

### 1.1 目标

- **统一直接光契约（SSOT）**：收口当前传统光栅 `shadeLights` 与 `ReSTIR DI` 之间的 6 处契约撕裂
  （光源路由、透明段缺失、`MaterialLobes` 光瓣覆盖、衰减/半径公式、阴影语义、GI 次级命中灯数组）。
- **新增 `di` 单生产者语义槽**：`di.restir`（现有 ReSTIR DI，高画质 RT 路线）与 `di.raster`
  （光栅直接光路线）互斥单选，与 `gi`（RTGI vs SSGI）、`ao`（RTAO vs GTAO）三槽正交，**不建全局 tier 枚举**。
- **静态与动态点光源显式分离（不搞一刀切）**：
  - 静态点光（含 `emissive_fixture_lights` 导出的静态灯具）走载入期阴影烘焙 + 持久化缓存，运行期每帧零立方体光栅开销；
  - 动态点光（移动/开关/VFX 闪光等）走独立的动态阴影预算槽（带逐面视锥剔除）+ 屏幕空间接触阴影，实时响应、不读过期静态缓存。
- **透明物件直接光不退化**：`di.raster` 不清空前向灯数组，透明段（`transparent.frag`）继续消费同一份光源清单、
  同一份 `MaterialLobes` 派生与解析阴影图集（CSM + 静态/动态点光阴影图集），不依赖不透明 G-buffer 屏幕空间阴影。
- **与 GI / 统一场景辐亮度场物理协作，零双计**：利用现有 `GpuLight.params.z`（灯具 RMS 半径）做球形区域光近场柔化，
  再由紧随 `light` pass 之后的 SSGI 读取含全部直接光的 `scene_hdr` 完成中频 1-bounce 近场散射，miss 回落已落地的
  统一场景辐亮度场（漫反射 SH9 + 自发光 SH9）。

### 1.2 非目标

- **不用纯屏幕空间 SSGI 吞掉 DI（已裁，见 §4）**：屏幕外灯具盲区、极小立体角方差与全分辨率镜面高光决定 DI 不能退化为纯屏幕空间采样。
- **不在 `di.raster` 里硬造第二套假 GI / 假散射**：不加无物理依据的环境补光或 wrap-all hack；近场柔化严格走球形区域光积分，1-bounce 散射严格归 SSGI。
- **不建全局 tier 体系**：不把 `di.raster` + `ssgi` + `gtao` 硬绑成一个引擎级档位枚举；组合配置只作外部 profile 数据。
- **不放开无 RT 设备启动门**：与 `docs/ssgi_gtao_plan.md` §6 一致，本路线服务低端 RT 设备（省逐帧 RT 成本），无 RT 设备仍启动失败。
- **本计划不强绑聚光灯（spotlight）实现**：在契约数据结构上预留扩展位，但不把新光源类型混进首批验收。

## 2. 现状契约撕裂与统一直接光契约

### 2.1 当前代码已核实的 6 处契约不统一

1. **光源路由不对称**：`rtgi_di=true` 时 `render_list_impl.cppm::fillLightData` 把点光从前向数组置零、只送 `g_diLights`，定向光留在前向数组；任何只读前向数组的消费者都会丢失全部点光。
2. **透明段不消费 DI**：`transparent.frag.slang` 无 `rtgi_di_out` 消费面，`rtgi_di=true` 时透明/透射表面丢失全部点光直接光；BLEND 分支还固定 `usePointVisibility=false`。
3. **BRDF / `MaterialLobes` 覆盖不一致**：前向 `shadeLights` 消费完整 `MaterialLobes`（含 `clearcoat` / `sheen` / 植被 `shadeLightVeg`），而 `rtgi_di_*` 的 `RestirGiMaterial` 只有 Lambert + 单 GGX，点光在 `rtgi_di=true` 下丢失扩展光瓣。
4. **阴影语义分裂**：前向点光走独立 `point_shadow` pass（8-bit 量化 SSBO、支持透射衰减、起点法线抬升 1mm）；DI 走 `rtgi_di_final` 内联浮点可见性（`FORCE_OPAQUE | ACCEPT_FIRST_HIT`、无透射衰减、无法线抬升）。
5. **EVSSM 非 RT 路径不可直接扩多灯**：现有 `point_shadows="evssm"` 硬上限 8 盏（默认 4 盏），超出回退 RT 射线；且每帧对每灯 6 面**无视锥剔除全场景重画**（`render_list_point_shadow.cppm:159`），无法支撑多灯 60 FPS。
6. **GI 次级命中灯源不一致**：`rtgi_restir_impl.cppm:255` 在 DI 开时把 `restir_init` binding 24 改绑 `diLightSlot`，而 DI 数组定向光槽为零灯，导致次级命中逐灯循环漏掉定向太阳。

### 2.2 统一直接光契约（目标形态）

- **单一光源真相源**：所有直接光生产者共享同一套 `GpuLight` 布局（`kdx/shaders/lights.slang`）、同一套衰减/区域光模型（`point_light_model.slang`）与显式移动性标记（`LightMobility::Static / Dynamic`）。
- **单一材质光瓣消费**：`di.raster` 与 `di.restir` 都消费 `kdx/shaders/material_lobes.slang::deriveMaterialLobes` 产出的 `MaterialLobes`，不在 `di.raster` 中另写 BRDF 副本。
- **渲染图单生产者语义槽 `di`**：
  - `di.restir`：高画质 RT 直接光路线（4 pass compute + `rtgi_di_out` 叠加），定向光仍走 CSM；
  - `di.raster`：光栅直接光路线（Tiled 剔除 + 分离的静态/动态点光阴影 + Hi-Z 屏幕空间接触阴影 + `light` pass 统一解析着色，不产 `rtgi_di_out`，不清零前向灯数组）。
- **与 `gi` / `ao` / `ssr` 正交**：
  - 无论 `di` 选 `di.restir` 还是 `di.raster`，`light` pass 输出的不透明 `scene_hdr` 都包含完整的「直接光 + IBL 镜面基线 + 自发光」（RTGI 路线同时合入 GI；SSGI 路线在 `light` 后、SSR trace 前合入 SSGI 漫反射，见 `docs/ssgi_gtao_plan.md` §2.4）。
  - AO（RTAO 或 GTAO）仍**只乘 GI 间接漫反射**，绝不乘直接光。

## 3. `di.raster` 架构设计

### 3.1 光源组织与 Tiled / Clustered 剔除

- 现有 `pbr.slang::shadeLights` 为全屏 `O(pixels × lightCount)` 循环。
- `di.raster` 引入轻量 **Tiled（屏幕分块 16×16 或 32×32，带深度 min/max 边界）光源剔除 compute pass**（可复用共享 Hi-Z 的对应 mip 取 tile 深度范围，免去额外深度归约 pass）：
  - 定向光单独走头区/全局列表，不占 tile 槽；
  - 静态点光与动态点光按包围球剔除进每 tile 的紧凑索引列表；
  - `light` pass 只遍历本 tile 命中的点光，彻底解耦帧时间与场景总灯数。
- 透明段（`transparent.frag`）可复用同一 tile 列表（按像素所在 tile 索引，不做不透明深度 max 裁剪或按透明像素自身深度过滤），避免多灯场景下透明 pass 退回全灯循环。

### 3.2 静态点光与动态点光分离（核心设计）

**硬原则：不搞一刀切。** 光源在数据契约上显式区分 `Static` 与 `Dynamic`（不按名字或强度猜）：

| 维度 | 静态点光（`LightMobility::Static`） | 动态点光（`LightMobility::Dynamic`） |
|---|---|---|
| 典型来源 | 场景静态灯、`emissive_fixture_lights` 导出的静态自发光灯具 | 移动光源、可开关/调色灯、VFX 瞬时闪光 |
| 阴影几何输入 | 仅静态不透明几何（与统一场景辐亮度场同源静态集） | 静态 + 动态投影几何 |
| 阴影生成时机 | **载入期一次性烘焙**静态立方体阴影图集 + **磁盘持久化缓存** | **运行期逐帧/分帧更新**（仅对视野内且在预算内的动态灯） |
| 运行期光栅开销 | **0 ms / 帧**（只读缓存图集） | 受控预算内（**必须带逐面视锥剔除** + 距离/重要度排序） |
| 动态物体遮挡补齐 | 不透明近场由 **Hi-Z 屏幕空间接触阴影**补齐；透明物体读静态阴影图集 | 阴影图集天然包含动态物体；近场同样可叠 Hi-Z 接触阴影 |
| 缓存失效语义 | 复用与统一场景辐亮度场同源的指纹（静态几何 + 静态灯参数 + 烘焙参数 + baker 版本），变化即重烘并出声 | 无跨载入缓存，实时生效，严禁误读静态缓存 |

具体约束：
1. **静态点光阴影图集（Static Point Shadow Atlas）**：
   - 采用紧凑立方体/八面体深度（或 EVSSM 矩）图集，分辨率按灯重要度/范围分档（如 128²–256²/面），覆盖场景内静态点光（如 `bistro-inner` 的 17 盏灯具全覆盖，不再被旧 4/8 盏硬上限卡死）。
   - 烘焙阶段跳过灯具自身 `ownerSlot`（沿用 `GpuLight.params.w` 契约），并复用持久化缓存框架（冷启动烘一次、热重载/换场景直接命中）。
   - **静态灯发生运行时改动（如编辑器拖动或脚本开关）时**：必须通过显式事件降级为动态槽或触发局部重烘，严禁静默显示过期阴影。
2. **动态点光阴影槽（Dynamic Point Shadow Pool）**：
   - 必须先修补现有 `render_list_point_shadow.cppm` 的无剔除缺陷：对每个动态灯的 6 个面做**逐面视锥 + 包围球距离剔除**，仅提交真正落在该面视锥且在灯半径内的网格。
   - 按 `luminance × range² / dist²` 排序分配有限动态阴影槽（预算可配，例如默认 2–4 盏实时阴影灯）；
   - 超出动态阴影预算的动态灯：**明确降级策略为「无立方体阴影图 + 不透明面走 Hi-Z 屏幕空间接触阴影」**，并记录可观测溢出计数，**不得静默回退到逐帧 RT 射线**（若需混合 RT 阴影，必须走显式 `hybrid` 策略而非隐式兜底）。
3. **Hi-Z 屏幕空间近场接触阴影（不透明专用）**：
   - 复用 `docs/ssgi_gtao_plan.md` 新增的**共享 Hi-Z 深度金字塔**。
   - 对定向光替代/升级现有固定 16 步 `contact_shadow_ss.frag.slang`；
   - 对点光：按每像素贡献度取 Top-K（如 K=1..2）主灯做短距 Hi-Z 步进，专门补齐：①静态点光图集分辨率有限造成的近场漏光、②动态物体在静态灯下的近场接触影、③超预算动态灯的近场遮挡。

### 3.3 透明物件直接光契约

- `di.raster` 模式下，前向灯数组与 tile 列表完整保留全部静态/动态点光和定向光。
- `transparent.frag.slang`（含 `transmissive_pbr` 与 alpha-blend）：
  - 统一消费同一份 `MaterialLobes`、球形区域光模型、CSM 定向阴影、以及静态/动态点光阴影图集；
  - **不消费**基于不透明 G-buffer 的 Hi-Z 屏幕空间接触阴影（避免透明表面被自身背后的不透明深度错误自遮挡）；
  - 同步在统一直接光契约阶段决定 `di.restir` 下透明段的点光补齐口径（至少不再因前向数组清零而静默全黑）。

### 3.4 定向光

- 保持现有 4 级联 CSM（PCF / PCSS / EVSSM 变体）+ 空跑零 draw 裁剪（`light_predicates::hasEffectiveDirectionalLightOf` 已落地）+ Hi-Z 版 `contact_shadow_ss`（不透明）。

### 3.5 与 GI / 统一场景辐亮度场的近场散射协作（三层物理分工）

不发明无物理依据的假散射，用三层严格守恒的分工解决「直接光柔和过渡 + 向邻近散射 + 不双计」：

1. **层 1 — 区域灯具近场柔化（`di.raster` 内）**：
   - `emissive_fixture_lights` 导出灯具时已经把灯具几何的 `RMS spread` 写进了 `GpuLight.params.z`（`radius`）。
   - 在 `di.raster` 中，对 `radius > 0` 的点光采用**球形区域光（Sphere Area Light）**：
     - 镜面项：代表点法（Karis / Most-Representative-Point）+ 粗糙度能量归一化，消除大灯具反射成针尖高光的失真；
     - 漫反射项：球面立体角 / 地平线夹角柔化积分，当表面靠近灯球时自动在切线角附近形成物理柔和过渡（不再是硬截断的 `max(N·L, 0)`）。
2. **层 2 — 中频近场 1-bounce 散射（SSGI 协作）**：
   - `di.raster` 在 `light` pass 将全部定向光 + 静态/动态点光 + 自发光写入不透明 `scene_hdr`；
   - 紧随其后的 **SSGI** 读取该 `scene_hdr` 进行 Hi-Z 屏幕空间步进，将受光面与灯具的高亮直接光自然散射（1-bounce color bleeding）到邻近不透明表面（包括背向灯具的侧面），**天然实现直接光向附近表面的散射，且零双计**。
3. **层 3 — 低频远场 / 屏幕外 / 多弹射兜底（统一场景辐亮度场）**：
   - SSGI 射线出屏/打空/打天时，查已落地的**统一场景辐亮度场**（漫反射 SH9 体场 + 自发光 SH9 场）。
   - 严格沿用现有 `reservedGi0.y` 防双计契约：当静态自发光灯具已导出为直接光点光时，抑制体场中对应直达自发光的重复叠加，只保留多弹射间接能量。

## 4. 为什么不用纯屏幕空间 SSGI 吞掉 DI（已裁记录）

调研中评估过「不另做光栅直接光，直接增强 SSGI、让 GI 即 DI 走屏幕空间 ReSTIR」的方案，经第一性原理检视后**明确淘汰**：

1. **屏幕外灯具盲区（室内场景致命）**：室内吊灯/吸顶灯大部分位于视锥外或遮挡体背面。纯屏幕空间射线无法命中屏幕外光源，低头或转身时直接光会瞬间塌缩为低频 SH9 探针场，导致投影消失与剧烈闪烁——GI 退化到 SH9 可接受，DI 退化到 SH9 不可接受。
2. **极小立体角采样方差**：灯具在屏幕空间通常仅占数个像素，半分辨率余弦射线命中率极低，必须引入解析灯重要性采样（NEE），本质上仍需回到解析 DI + 可见性评估。
3. **与 `MaterialLobes` 光瓣分账冲突**：SSGI 是半分辨率低频漫反射估计器（只乘 `diffuseBase`），无法承担全分辨率的直接光镜面高光（`specBase` / `clearcoat` / `sheen`）。

> **保留项**：SSGI 自身内部仍可独立评估 **Screen-Space ReSTIR**（时空复用屏幕空间射线）来降低半分辨率 GI 噪声，但它只服务 GI 漫反射，不替代 DI。

## 5. 分阶段工作分解

按依赖序，每刀独立可验收；与 `docs/ssgi_gtao_plan.md` 共享 Hi-Z 前置，其余部分可并行推进：

### 已完成阶段（阶段 0–4，2026-12-29 落地）

0. **统一直接光契约与 `di` 语义槽（已完成）** — `GpuLight`/场景光源显式 `LightMobility::Static / Dynamic`；渲染图目录新增 `di` 单生产者槽（`di_producer = "raster" | "restir"` 互斥），收口前向灯数组、透明段、`MaterialLobes` 消费与 `restir_init` 定向光一致性；D1–D3 已承接。
1. **Tiled 光源剔除 + 球形区域光模型（已完成）** — `di_tile_cull.comp.slang`（16×16 tile）与 `point_light_model.slang` 的 `radius > 0` 球形区域光（`radius == 0` 逐位退化）；`di_tile_cull` GPU 实测 5090 0.001 ms / B50 0.002 ms；D4、D5 已承接。
2. **静态点光阴影图集载入烘焙与持久化缓存（已完成）** — `static_point_shadow_bake` 八面体图集（`bistro_inner` 17 灯 × 256×256，2176 KB）：冷烘 33.90 ms、热命中 0.54 ms（日志 `baked 17 lights … in 33.90 ms` / `cache hit (17 lights, 256x256, 0.54 ms)`）；缓存键含静态几何 + 静态灯列表 + 图集参数 + baker 版本，损坏/键变重烘并出声；D6 已承接。
3. **动态点光阴影槽（逐面视锥剔除）+ Hi-Z 屏幕空间接触阴影（已完成）** — `render_list_point_shadow` 逐面视锥剔除 + 动态阴影预算，不透明面接共享 Hi-Z 接触阴影（定向光 + Top-2 点光），透明段走解析阴影图集；D7、D8 已承接。全低档（`di.raster + gi.ssgi + ao.gtao`，`point_shadows=off`）实测零逐帧 RT pass：`gpu.frame`（不挂 `--sync`）5090 1.081 ms / B50 11.714 ms（1000/gpu.frame ≈ 85.4 FPS），透明段仍是最大单项（5090 0.419 ms / B50 6.509 ms）。
4. **全链路闭环验收 + 8060S 1080p 实测（已完成，2026-12-29）**
   - 新增 `configs/playground.lua` 的 `raster_ext` / `raster_int` profile（显式 `di_producer="raster"` / `gi_producer="ssgi"` / `ao_producer="gtao"` / `point_shadows="evssm"`；`playground_config` 支持这四个覆盖字段并在启动期逐字段应用、重算 `velocityField`）。
   - 点光阴影口径：`di.raster` 下静态点光始终走启动期烘焙八面体图集（`bistro_interior` 17 灯全覆盖，运行期 0 ms；`point_shadows=off` 时也生效）；`point_shadows="evssm"` 只启用动态点光 EVSSM 槽（纯 `evssm` 档对不在图集的灯返回 1.0，不隐式触发 RT 射线）。
   - **8060S（`strixhalo-gentoo`）1920×1080 headless 单实例**（`raster_int` profile，`--start-frame 300`，`diagnostics:profiler=60`，不挂 `--sync`）：初版 `gpu.frame mean 12.028 ms / p95 12.888 / max 13.278`；2026-12-29 修 SSGI 双计/步进与 GTAO 平面归一后重测 `gpu.frame mean 12.632 ms / p95 13.436 / max 13.515`、CPU `drawFrame 12.937 ms / fenceWait 6.715 ms`；逐 pass GPU 均值 `ssgi_trace 3.214 / transparent 3.074 / geometry 3.365 / light 2.107 / point_shadow 0.694 / gtao_trace 0.603 / ssgi_apply 0.469` ms。低于 16.67 ms（60 FPS）目标。读数细账 → `docs/近期实测数据.md` §5/§5.1。
   - 验收旁证：`--sync` 冒烟 `errors=0 / hazard 0`；第 64 帧锚 `raster_ext = 8b11549e4aac347c` / `raster_int = b8f5f2c3201781cf`（2026-12-29 画质修复后重锚；旧 `4595e83e3df790d4` / `dcd901f884cf738e`），同构建 `KDX_RTGI_CACHE=0` 冷跑两次逐字节一致；`just rtgi-gate-on` 纳入四条基线（纯光栅用负向判据确认无 ReSTIR GI/DI、无 RTAO）。

## 6. 验收判据

| # | 判据 | 口径 |
|---|---|---|
| D1 | **零 VVL** | `di.raster` 与 `di.restir` 分别搭配 RTGI/SSGI 冒烟 `errors=0 warnings=0` |
| D2 | **槽位互斥与门关保锚** | `di.restir` 与 `di.raster` 单选互斥、冲突拒绝；切回 `di.restir` 时现有门禁锚无退化 |
| D3 | **光瓣覆盖一致** | 同一 `MaterialLobes`（含 `clearcoat`/`sheen`/`vegetation`）在 `di.raster` 定向光与点光下无光瓣缺失 |
| D4 | **Tiled 剔除正确性与扩展性** | Tiled 结果与全灯遍历在无阴影对照下逐像素误差在浮点容差内；多灯场景帧时间不随非可见灯数线性暴涨 |
| D5 | **球形区域光数学单测** | `radius == 0` 与原 `pointLightAttenuation` 逐位一致；`radius > 0` 能量有界、无 NaN/除零、单调连续 |
| D6 | **静态点光阴影零帧开销与缓存** | 运行期 profiler 中静态点光阴影光栅 pass 耗时 = 0 ms；二次载入命中缓存不重烘；键变/损坏重烘并出声 |
| D7 | **动态点光实时性与隔离** | 动态点光移动/开关每帧实时更新阴影、不污染静态缓存；超预算灯降级计数可读且不隐式触发 RT 射线 |
| D8 | **透明物件直接光正确性** | `bistro-inner` 玻璃/酒液等透明物件在 `di.raster` 下正确呈现点光高光与阴影图集遮挡，无屏幕空间错误自遮挡 |
| D9 | **无双计（DI + SSGI + 统一场）** | 静态灯具在 `di.raster` + SSGI 下总能量与参考解同量级（能量比有界），不与自发光 SH9 体场双计 |
| D10 | **近场散射协作可观测** | `di.raster` 照亮的漫反射强受光面旁，开 SSGI 相对关 SSGI 产生可量化的正向色溢/近场间接增量 |
| D11 | **确定性** | 同配置固定帧号两次独立进程同图，不吃墙钟 |
| D12 | **跨机开发与 8060S 性能实测** | 在 `gentoo-9950x`（B50 / 5090）完成功能、单测、画质 A/B 与门禁开发验收；最终在 `strixhalo-gentoo`（8060S）`bistro-inner` 1920×1080 headless 单实例实测落盘（同步记录时钟/功耗），验证 `di.raster + Hi-Z + GTAO + SSGI` 是否达到 ≤16.67 ms（60 FPS）目标。**2026-12-29 已验收：`gpu.frame mean 12.632 ms`（PASS）** |

## 7. 风险与待验证假设

- **待验证假设 1（性能预算）**：假设 `di.raster`（~1.5–2.0 ms）+ 光栅主干（~6.3 ms）+ Hi-Z（~0.4 ms）+ GTAO（~1.0 ms）+ SSGI（~3.0 ms）可在 8060S 1080p 压进 ≤16.67 ms；需按阶段 4 同机实测确认，若透明段（当前 2.43 ms）成为瓶颈需同步做透明 shader 瘦身。
- **待验证假设 2（静态图集显存与带宽）**：17+ 盏静态点光的立方体图集需控制分辨率与格式（如 R16_UNORM / D16 深度或紧凑八面体图集），避免在 8060S 共享内存上挤爆 32 MB Infinity Cache。
- **动态物体在静态灯下的中远场阴影**：静态图集不含动态物体，Hi-Z 接触阴影只能覆盖屏幕内近场；动态角色/道具在静态灯下的中远场长投影是已知边界，若后续业务需要，再评估为含动态物体的静态灯做轻量动态叠加层或标记为动态槽。
- **逐面视锥剔除对 CPU 录制的影响**：动态点光开启时，若动态灯数量过多仍会推高 draw 录制；必须严格执行动态阴影槽上限与包围球距离剔除。

## 8. 参考

- GI / AO / Hi-Z 屏幕空间路线 → `docs/ssgi_gtao_plan.md`
- 8060S 实测基线与性能账 → `docs/8060s_1080p_60fps_plan.md`
- 共享底座（`MaterialLobes` / `TemporalReprojection` / 统一场景辐亮度场）→ `docs/渲染共享底座_plan.md`
- 点光阴影与 EVSSM 历史记录 → `docs/点光阴影_plan.md`、`docs/evssm_plan.md`
- 架构分层与渲染图 → `docs/架构.md`
