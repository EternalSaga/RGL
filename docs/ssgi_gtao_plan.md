# SSGI + GTAO 计划（屏幕空间 GI/AO 路线）

> **状态：阶段 1–5 全部完成（2026-12-29）；`di.raster + Hi-Z + GTAO + SSGI` 已在 8060S
> 1080p 闭环（`gpu.frame mean 12.632 ms`，PASS ≤16.67 ms）。**
> **前置已全部落地**：旧 SSAO / `ao.mode` 双通道链已彻底清理（现行 AO 槽是单生产者槽：
> `ao.rtao` / `ao.gtao` 互斥二选一）；
> `docs/渲染共享底座_plan.md` 中的 `MaterialLobes` 单点派生、`TemporalReprojection` 阶段 A/B
> （纯数学模块 + `history_events.cppm` 单源 reset）、统一场景辐亮度场（漫反射 SH9 体场 +
> 自发光 SH9 场 + 镜面 radiance probes v4 + 磁盘持久化缓存 v5/baker v6）**均已落地**，
> 本计划可直接消费，不再重复规划。
> **新增配套计划**：8060S 实测表明 ReSTIR DI 独占 ~14 ms，单换 SSGI+GTAO 仍摸不到 60 FPS；
> 统一直接光契约与光栅直接光路线（`di.raster`，含静态/动态点光分离与近场散射协作）已另立
> `docs/raster_di_plan.md`，与本计划的 `gi` / `ao` 槽正交协作。
> 型式先例：`docs/rtao_plan.md`（通道形状 + 验收机位 + 读数）、`docs/rtgi_plan.md`（长程分刀）。
> 🔴 **当前 Knodax 没有全局特效分级/tier 体系**：特效是各自独立的特性门/图 plan；本文「低档」
> 只是「SSGI+GTAO 路线」的口语说法，不是要新增一个运行时 tier 枚举（§6）。

## 0. 一句话

给「资产太复杂不想付 BVH/RTGI 成本」的场景一条**纯屏幕空间**的 GI + AO 路线：
**SSGI 接管 GI 漫反射项，GTAO 接管 AO 通道**；另一条仍是 **ReSTIR RTGI + RTAO**，两者共享同一套
附件契约与施加点，但**不是**两套并行的配置真相源，也不是全局档位。低档**无视透明/透射**
（不把它当作可命中面或遮挡体，§4.7）。

## 1. 目标与非目标

### 1.1 目标

- **成本与资产/BVH 复杂度解耦。** ReSTIR RTGI 的成本随几何量、实例数、材质数、TLAS/BLAS
  重建与命中的内存足迹增长（射线要遍历真实 BVH）；SSGI + GTAO 的成本只随**屏幕像素数**与
  射线步数增长，换一个 10× 资产的场景，低价档的每帧预算基本不动。
- **自身不额外依赖 TLAS / ray query，但不放开无 RT 门。** 本路线不把 TLAS/BVH 查询放进逐帧
  GI/AO 路径，成本随屏幕而不是资产/BVH 复杂度涨；但它只服务**低端 RT 设备**（已过 RT 硬前置、
  想省逐帧 RTGI/RTAO 射线成本）——无 RT 设备（也不会带 mesh shader）仍启动失败，不是无 RT
  降级档（§6 / §9）。
- **与 RTGI 路线共享契约**：GTAO 复用 R8 `ao` 附件与 `ao.strength` 的施加口径；SSGI 写的是 GI 漫反射
  那一个量。GI/AO 生产者替换只换生产者，不换消费者。
- **确定性**：采样由像素哈希 + 固定种子驱动，不吃墙钟；同配置同帧号可复现（逐位锚或统计判据
  的前提）。
- **时域依赖不绑 TAA**：SSGI 要的是可重投影设施（velocity / 上一帧矩阵 / 历史失效与 reset），
  不是 `aa = "taa"` 这个 pass；`aa = "off"` 也能跑 SSGI 自己的时域累积（见 §4.6）。
- **重投影契约收敛**：TAA / ReSTIR / 降噪尾 / SSGI 共用同一份重投影与历史有效性数学，
  不新长第四份；但各自的历史载荷与策略不合并。
- **室内外统一的环境辐亮度场**：载入场景时用 RT 烘一份场景辐亮度场（漫反射 SH9 探针 + 镜面
  radiance probes）；skybox 只作光追 miss 的边界辐亮度与相机背景，不再直接充当全部 IBL
  （§2.3）。成本是载入期一次性烘焙，逐帧不走 TLAS；以 `gentoo-9950x` 上能找到的最弱 RT 设备
  为烘焙预算基线。**烘焙结果必须按场景/静态状态指纹持久缓存**（§2.3.4）：换场景、重载、切回
  旧场景直接命中缓存，不重复烘焙。

### 1.2 非目标

- **不追求与 RTGI 等价。** SSGI 看不到屏幕外、看不到背面；透明/透射按 §4.7 直接无视。
  它的定位是「便宜且稳定的不透明近似」，不是「RTGI 的替代品」。
- **不把 SSGI 强行接进现有 RTGI 降噪尾。** 不把 SSGI 伪装成 ReSTIR 的 `rtgi_fixed` /
  `rtgi_diffuse_full` 信号域，也不把两种历史载荷合成一个缓存；只分享通用零件（见 §4.6）。
- **不做万能时域 pass。** 不把颜色、reservoir、降噪方差、SSGI 辐照度塞进同一个历史缓冲/同一条
  shader 分支；收敛契约，不收敛状态。
- **不复活 `ao.mode` 双通道。** 不允许再出现「SSAO / RTAO / GTAO 三选一」的枚举配置；AO 的
  **施加点**由单一 GI/AO 生产者接线决定（SSGI+GTAO 路线用 GTAO、RTGI 路线用 RTAO，都乘
  GI 间接漫反射），不新增第二个施加点。
- **不建全局 tier 体系。** 不把 SSR / 水面 / 阴影 / TAA 等既有独立特性重新打包成「低档包」，
  也不新增引擎级 tier 枚举；SSGI / GTAO 只作为 GI / AO 语义槽的新实现/plan 接入（§6）。
- **低档无视透明/透射**（用户已裁，§4.7）：不承诺透明段 GI/AO 正确性，不把透明/透射纳入
  SSGI/GTAO 的命中、遮挡或回落。
- **不重做镜面/SSR/水面的求解算法，但统一辐亮度源**：镜面 IBL、SSR 减法基线、水面反射、
  SSGI miss fallback 仍保留各自通道/算法，但环境辐亮度来源从 skybox-only 改为同一份载入烘焙的
  **场景辐亮度场**（§2.3）；SSR 减法仍只减同一字段算出的 `iblSpec`，相消关系不变。
- **不重做 GI 的高频细节**：探针分辨率、SH9 表示损失、ReSTIR 的时域复用都不在本计划。
- **不把屏幕 IBL 漫反射加回来**：统一场景辐亮度场只作为 GI 天空/探针/环境回落输入，绝不重新
  打开已删的屏幕 IBL 漫反射消费路径（双计）；源 skybox 的 `irradianceSH` 只留作烘焙 miss 边界
  与探针覆盖外/未烘时的显式兜底。

## 2. 与现有流水线的关系

### 2.1 两档一张图

| | 现状（RTGI 路线） | 本计划（SSGI+GTAO 路线） |
|---|---|---|
| GI 漫反射 | ReSTIR RTGI（探针网格 / 表面探针 / ReSTIR 生产段 + 去噪尾） | **SSGI**（屏幕空间射线 + 命中着色 + 时域/空间滤波） |
| AO | **RTAO**（2 条余弦短射线追 TLAS，写 R8 `ao`） | **GTAO**（horizon-based，深度+法线，写同一张 R8 `ao`） |
| AO 施加点 | GI 间接漫反射 × `lerp(1, ao, ao.strength)` | **同一口径**（同一个消费者，只换生产者） |
| 透明/透射 | 现有透明 forward 路径 | **无视透明**（不参与 SSGI/GTAO，§4.7） |
| 环境辐亮度 | skybox env cubemap + `irradianceSH` | **载入期 RT 烘焙的统一场景辐亮度场**（室内外同一来源，§2.3） |
| IBL 镜面 / SSR / 水面 | skybox env 预滤波 + SSR 减法 | 同一算法，但读统一场景辐亮度场；skybox 只作 miss 边界/背景 |
| 依赖 | TLAS + ray query | 逐帧不新增 TLAS/ray query；**载入期一次性 RT 烘焙**；设备仍需 RT 硬前置（低端 RT 设备） |

两条路线**只换生产者**：`ao` 附件名、`ao.strength` 语义、GI 漫反射的消费点（`light.frag` /
`transparent.frag` 的 `rtgiDiffuse` 同口径）都不动；IBL/SSR/水面的辐亮度源统一到同一份烘焙场。

### 2.2 逐光照项分工（表）

| 光照项 | 现状（RTGI 路线） | 本计划（SSGI+GTAO 路线） | 备注 |
|---|---|---|---|
| 直接光 | `di.restir` 或 `di.raster`（见 `docs/raster_di_plan.md`） | 正交可选（冲 60 FPS 推荐配 `di.raster`） | 与 GI/AO 槽正交；**不用 SSGI 吞掉 DI** |
| GI 间接漫反射 | RTGI | **SSGI**（读含直接光的 `scene_hdr`，完成近场 1-bounce 散射） | SSGI 打空/出屏/天空 miss 回落查已落地的统一场景辐亮度场（§2.3） |
| AO | RTAO | **GTAO** | 都写 `ao`，都乘 GI 间接漫反射 |
| IBL 镜面 | 已切至统一场景辐亮度场镜面 probes（v4） | 同左 | 室内不再漏天空、不再把天空反射进封闭房间 |
| SSR | 可选（`ssr.enabled`，减法基线读同一场景场） | 同左 | 与 GI 正交 |
| 水面反射 | 已切至统一场景辐亮度场 + SSR | 同左 | 与镜面同一来源 |
| 天空背景 | skybox env（`light.frag` 合成） | 同左 | skybox 只做相机背景 + 烘焙 miss 边界 + 覆盖外回落 |
| 透明/透射 | 现有路径 | GI/AO **无视透明**（§4.7）；直接光按 `di` 槽契约（`docs/raster_di_plan.md`） | 低档不纳入 GI/AO 判据 |

### 2.3 统一场景辐亮度场（载入期 RT 烘焙，室内外统一）

**问题**：当前所有 IBL（镜面预滤波 cubemap、`irradianceSH`、水面反射、SSR 减法基线、SSGI
fallback 若沿用全局 SH）都直接来自 skybox。封闭室内里，墙外天空不可见，但着色器不知道：
室内被天空照亮、镜面反射出天空；现有 `rtgi_hit_lighting` 还会在命中面上加未遮挡的
`irradianceSH(hitNrm)`，单靠现有 `rtgi_probe_grid` 也仍会漏天光。**需要把室内外统一成同一份
场景辐亮度场，skybox 降级为 miss 边界辐亮度。**

#### 2.3.1 统一定义

```text
L_scene(P, ω) = trace(staticTLAS_snapshot, P, ω)
              命中 → 命中面着色（静态灯 + 已烘场景环境，多轮迭代）
              miss → skybox HDR 沿 ω 的辐亮度（唯一用途 = 边界条件）
```

- 探针射线在封闭室内打墙/地板/天花板，在窗/门洞/室外打天空——**不需要 indoor/outdoor 开关**，
  几何与静态 TLAS 自然统一。
- 烘焙输入：载入时确定的静态 TLAS、静态灯数组、场景/风格当前生效的 sky HDR。
- 静态冻结边界：启动烘焙冻结静态几何与静态灯；动态物体/运行时灯变化不在本次烘焙覆盖内，
  需要显式定义重烘触发或缓存指纹（见 §2.3.4 / §9 风险），不能静默用过期室内光。

#### 2.3.2 两层烘焙产物（共享同一次载入烘焙）

1. **漫反射 SH9 探针场（diffuse）**：复用/升级现有 `rtgi_probe_grid` 的 SH9 探针体积
   （三线性/探针插值）。🔴 命中面着色不能再用未遮挡全局天空 SH；要读场景场/带可见性，
   并做至少 2–3 轮迭代（多弹射），否则封闭室内只靠直接光会偏暗、只靠天空会漏光。
2. **镜面 radiance probes（specular）**：粗探针网格（或房间/簇级探针）烘小 cubemap /
   octahedral radiance atlas，带 roughness/GGX 预滤波 mip；按探针插值查表（覆盖外回退 skybox
   env 并出声）。分辨率/探针密度可调，先满足载入预算再谈锐度。

**同一份场，所有消费者统一接线**：

- SSGI miss fallback：按接收点 `P,N` 查场景探针场（§2.3.3）；
- `shadeAmbient` 的 IBL 镜面；
- SSR trace 的 `iblSpec` 减法基线（必须与 IBL 同一份，否则减法不相消）；
- 水面反射的 env/radiance 源；
- `restir_init` / `rtgi_hit_lighting` 的次级命中环境项（不再是无遮挡全局 `irradianceSH`）；
- 相机可见天空背景仍读 skybox env（不是 GI/IBL）。
- **skybox env 的唯一用途** = 相机背景 + 烘焙时 miss 射线边界 + 探针覆盖外/未烘时的显式兜底。

#### 2.3.3 SSGI 的天空 / 出屏 miss fallback

SSGI 射线打空/出屏/打天空统一按「miss」处理：**查 §2.3.2 的场景探针场在接收点 `P,N` 的
辐照度/辐亮度**，不再查全局 sky `irradianceSH`：

- 若 SSGI 数据域是辐照度：miss 回落 `E_field(P,N)`；若是余弦采样平均辐亮度：`E_field(P,N)/π`
  ——只选一个域，不重复乘除 π；
- 保留 miss 原因分桶（屏幕外 / max-distance / 深度天空）便于归因，即使回落值同源；
- 室内 → 探针场是房间自身照明；室外 → 探针场贴近天空；`V9` 不双计（场里天空只经烘焙算一次）；
- 探针场覆盖外/未烘成功才显式回落旧 skybox `irradianceSH` 并出声（不能静默漏/黑）。

#### 2.3.4 成本、预算与资产兜底

- **逐帧零新增 RT**：烘焙只在载入/静态状态变化时跑一次；SSGI/GTAO/specular IBL 逐帧都是查表/滤波，
  不扫 BVH。这样低端 RT 设备只付一次性启动成本，不付 RTGI/RTAO 的逐帧 BVH 成本。
- **烘焙预算基线 = `gentoo-9950x` 上能找到的最弱 RT 设备**（按机器档案单卡隔离跑，不拿 5090
  读数当预算）。「多两秒」是待测目标、不是预设结论：SH9 扩散场 + 镜面 radiance probes
  （探针数 × 6 面 × 分辨率 × rays/prefilter）可能更重，必须实测载入墙钟/显存。
- **必须缓存（承重契约，不是可选优化）**：场景切走再切回、同一场景重载、相同静态状态再次
  进入，都必须直接读烘焙缓存，**不再跑烘焙**。每个可烘焙场景按指纹落盘缓存（不是仅进程内内存）：
  - **缓存键**至少覆盖：场景/资产几何指纹（静态 TLAS 输入）、静态灯数组（位置/颜色/强度/
    范围/类型）、sky HDR/style 来源指纹、烘焙参数（探针 res/镜头分辨率/射线数/迭代轮数/格式）
    与 baker 版本；
  - **命中**：冷启动首次烘一次并原子落盘；之后同键加载直接 feeder 到 GPU，日志回显缓存命中/
    加载耗时/键；不重新 dispatch 烘焙 ray query；
  - **失效**：任一键分量变化 = miss = 重烘并点名变了哪一项，不静默复用旧缓存；缓存缺失/损坏 =
    重烘并出声（可观测计数），不得静默用天空场顶替；
  - **换场景**：多场景共享同一缓存根；切回旧场景按该场景键命中，不因「换场景」重新烘焙。
- **先降档参数，不要先兜底**：超预算先降探针密度/radiance 分辨率/射线数/迭代轮数，再靠
  上述缓存把重复载入成本摊到首次烘一次。
- 🔴 **资产兜底是最后手段、不推荐、不作默认**：只有实测在最弱 RT 设备上确实烘不起且经明确
  裁决后，才允许资产自带预烘环境/手工探针作为兜底，并必须显式标记来源与出声告警；不得用
  资产兜底替代统一场，更不能默认退回 skybox-only。

#### 2.3.5 透明 / 透射段

已裁 = 低档**无视透明**（只取不透明 G-buffer/不透明成片；不参与 SSGI/GTAO 命中、遮挡与回落，
也不立低档透明判据，§4.7）；烘焙只对静态几何/不透明表面负责。

### 2.4 SSGI / SSR / IBL 的合成次序（与现有 RTGI 路线同形）

**已裁：SSGI 与 SSR 的共存直接沿用当前 RTGI ↔ SSR 的次序与光瓣归属，不另立一套。**

当前 RTGI 路线的实际形态：

1. 几何/阴影/G-buffer → **RTGI 生产段**（插在 light 前，读 G-buffer/材质，不读成片色）；
2. **light pass** 产 `scene_hdr` = 直接光 + IBL 镜面基线 + GI 漫反射（RTGI 输出）；
3. **SSR trace** 读 `scene_hdr`（不透明成片，看到的是已含 GI 漫反射的受光面），在命中处只减
   `iblSpec`（与 IBL 同一个 `shadeAmbient` 镜面式），**从不减 GI 漫反射**；
4. 透明段（低档忽略）→ SSR apply（只叠镜面修正）→ 后续 TAA/水面/tonemap。

SSGI 路线“只换 GI 生产者”，次序骨架相同，只有生产时点不同（SSGI 需要读受光后的不透明色图，
不能像 RTGI 那样插在 light 前）：

1. light pass 在 SSGI 档不输出 GI 漫反射，只出**不透明直接光 + IBL 镜面基线**；
2. **SSGI 生产/合成**插在 light 之后、**SSR trace 与透明段之前**：读上一步不透明受光色图作
   命中辐射，算 GI 漫反射 × `diffuseBase` × GTAO，把 GI 漫反射合进同一张不透明色图（只改
   漫反射项，不碰镜面）；
3. **SSR trace** 读合成后的不透明色图（因此反射源同样看到 GI 漫反射照亮的表面），仍只减
   `iblSpec`、只做镜面替换；**SSR apply** 留在透明段之后、后续后处理之前的原位置；
4. SSR 关 = IBL 镜面基线保留；SSR 开 = 只替换 `specBase`/clearcoat/sheen 镜面光瓣，对
   SSGI 漫反射零影响；透明段仍不参与（§4.7）。

**光瓣分账 + 固定次序一起成立**：

- `diffuseBase` 只归 GI（RTGI/SSGI），SSGI 合成不写 `specBase`；`specBase`/clearcoat/sheen
  只归 IBL+SSR，SSR 不读/不减 `diffuseBase`；
- GI 漫反射在 **SSR trace 之前**已合入不透明色图（与 RTGI 路线同形），所以 SSR 反射源语义
  一致，不需要「SSGI+SSR 特殊模式」或互斥门；
- 两个直方图判据（V21）：SSR 开/关不改变 SSGI 漫反射输出；SSGI 开/关不改变 SSR 的
  `iblSpec` 减法量/镜面替换量。

## 3. GTAO 设计要点

GTAO（ground-truth AO）是 horizon-based 的屏幕空间 AO：从深度重建位置、从 G-buffer 取法线，
沿若干方向在深度缓冲上找「地平线角」，对可见半球积分。

- **输入**：depth（重建 view/world 位置）+ gbuffer_normal（或从深度求导的法线，二者取一，
  以质量读数定）。**不需要 color**。
- **horizon-based**：每个方向采样一段深度切片，找最大仰角（horizon），按 cos 加权积分；
  对比 VVO / HBAO 的差异只影响采样分布，不影响契约。
- **半分辨率 vs 全分辨率**：
  - 半分辨率 = 成本 ÷4、边缘处会漏细接触；全分辨率 = 直接对 `ao` 附件，成本高。
  - **倾向：半分辨率 + 边缘感知升采样**（与 SSGI 共用一套联合双边升采样，§4）。
  - 判据不是「看起来差不多」，是 G-buffer 直读的分区读数（接触区更暗、平坦区 ≈ 1）。
- **降噪/滤波**：AO 本身是低频量，一个小的边缘感知空间滤波（法线/深度权重）通常够；不引入
  时域就避免了 TAA 依赖。若日后要时域，必须复用已有的重投影设施。
- **与 TAA / FSR 的次序**：AO 必须在 **TAA resolve 之前**（它是被抗锯齿的空间量），且写的是
  `light` 之前的 `ao` 附件；FSR 的 jitter 与 AO 采样无关（AO 不吃帧号）。
- **无 SSAO 历史包袱**：旧 SSAO 的 `ao.frag` / `ao_apply` / 双通道锚全部退役（当前一刀），
  GTAO 是**新写**的一条通道，不继承 `ao.mode`、不继承 SSAO 的四枚档锚。
- **契约**：写同一张 R8 `ao`（`/readback` 名单不变），`ao.strength = 0` 仍是唯一关法
  （shader 早退写 1.0、消费者乘 1），`ao.strength` 的 `lerp` 仍由消费者做。

## 4. SSGI 设计要点

屏幕空间 GI（SSGI）= 在屏幕空间追一段射线，命中处取该像素的辐射（color），按命中面的 albedo /
法线做能量交接，再经时域与空间滤波成一张低频间接漫反射图。

### 4.1 输入

| 输入 | 用途 |
|---|---|
| scene color（HDR，**透明混合之前**的不透明光照结果） | 命中点的入射辐射；低档无视透明，命中色不取透明层 |
| G-buffer albedo | 命中点漫反射 albedo / 能量交接（只含不透明几何） |
| G-buffer normal + roughness | 命中面朝向、镜面拆分（只取漫反射部分） |
| depth | 重建位置、射线步进、背面剔除（只含不透明几何） |
| motion vectors（已有） | 时域重投影 |
| §2.3 载入烘焙的统一场景辐亮度场（漫反射 SH9 探针） | miss / 出屏 / 打天空回落（按接收点 P,N 查表，不再用全局天空 SH） |

### 4.2 射线步进与共享 Hi-Z 前置

- **共享 Hi-Z 深度金字塔（新增前置）**：当前仓内主深度 `depth` 恒为单 mip（`mipLevels = 1`），
  SSR/水面走全分辨率 2.5D DDA，**尚无 Hi-Z**。本计划在 `geometry` 后前置引入一份共享 Hi-Z
  深度金字塔（D32 / R32F 降采样 mip 链），同时服务 **GTAO**、**SSGI 射线步进**与
  `docs/raster_di_plan.md` 的**屏幕空间接触阴影**（三方共享，一鱼三吃；未来 SSR 也可迁移）。
- **半分辨率**起步（成本 ÷4，低频 GI 天然适合），全分辨率作为对照臂。
- **层次深度（Hi-Z）步进**：先用深度 mip 粗步进，再在命中层细化；退化情形（无 Hi-Z）用固定步长。
- 步数/最大距离按**场景半径比例**定（沿用本仓现有的尺度纪律：判定 = 场景半径比例时世界 ×100 不动）。
- **背面 / 厚度**：命中判据要有厚度容差（防止穿墙），背面按法线点积拒收。
- **采样方向与可选 Screen-Space ReSTIR**：余弦加权半球，方向数 K 由配置定；后续可独立评估在
  SSGI 内部引入 **Screen-Space ReSTIR**（时空复用屏幕空间射线）进一步压低半分辨率噪声，但**仅服务
  GI 漫反射，绝不用于替代直接光（DI）**（已裁，见 `docs/raster_di_plan.md` §4）。

### 4.3 命中着色与能量交接

- 命中点辐射 × 命中面 albedo（近似一次弹射），再乘本像素的 `albedo/π`（出射）。
- 只取**漫反射**部分：镜面由 IBL/SSR 负责，别在 SSGI 里重复算镜面（那是另一种双计）。
- **命中天空 / 打空 / 出屏 = miss**：统一回落查 §2.3 的统一场景辐亮度场（接收点 `P,N`），
  不再直接读全局 sky `irradianceSH`；覆盖外/未烘才显式回退旧天空 SH 并出声。
- **命中透明/透射 = 无视**（透明几何不进 G-buffer/命中集，低档不计算透明段 GI，§4.7）。

### 4.4 时域 + 空间滤波

- **时域重投影**：按 §4.6 的共享 `TemporalReprojection` 契约（单一数学来源），不自己另写一份
  previous-view-proj / jitter / 原点 rebase / 深度法线匹配。配自己的历史缓冲和置信度/AABB
  clamp；不能直接复用 TAA 的**颜色**历史缓冲或 ReSTIR 的 reservoir 历史。
- **空间滤波**：早期用 SSGI 自己的轻量 à-trous / 联合双边（权重=法线/深度/亮度）；通用
  à-trous kernel 可在抽成共享函数后复用，但**不直接调用**现有 `rtgi_denoise_*` 整条尾（见 §4.6）。
- **联合双边上采样**：半分辨率 → 全分辨率，权重 = 深度 + 法线，避免边缘渗色。
- **确定性**：每像素低差异序列（像素哈希 + 帧号纯函数 / 固定种子），**禁止墙钟**。

### 4.5 输出

- 写 GI 漫反射项（与 RTGI 同一个消费者面），不新开附件名；合成位置/次序按 §2.4（light 后、
  SSR trace 前，只写不透明色图的漫反射项）。
- miss 原因（屏幕外 / max-distance / 天空）与「查了探针场 vs 覆盖外回退天空」标记进 alpha 或
  旁路图，供 QA 分桶；不让回退静默混入。

### 4.6 与 TAA / 现有降噪尾的分工（时域重投影收敛）

**结论：SSGI 不硬绑 TAA，不硬接现有 RTGI 降噪尾；先把「时域重投影」收敛成共享契约，再让
SSGI 用自己的历史载荷接进来。**

#### 4.6.1 不直接套现有降噪器

现有 `rtgi_denoise_*` 尾是围绕 ReSTIR RTGI 的采样器长出来的：

- 信号域绑定 ReSTIR 的 `weightSum` / variance / demodulated diffuse radiance，附件与语义
  （`rtgi_fixed` / `rtgi_fixed2` / `rtgi_diffuse_full`）都是 RTGI 专用；
- 参数/阈值/截图锚是为 RTGI 的噪声结构与 BVH 光线形态标定的。

SSGI 的噪声结构不同（屏幕空间 march 的命中/打空/出屏回落/步长阶梯），硬塞进去会制造两套信号
语义的条件分支（第二个真相源），并让调 RTGI 的阈值顺手把 SSGI 带崩、反之亦然。

**边界：**

- 早期 SSGI 有自己明确的 pass、中间契约与历史载荷，不复用 `rtgi_denoise_*` 的整条尾；
- 可复用的只有**通用零件**：共享重投影契约（§4.6.2）、variance / à-trous 边缘权重的通用实现、
  联合双边上采样、历史 generation/reset 语义；
- 等 SSGI 信号域稳定后再评估通用滤波/上采样代码合并，但仍是独立契约/独立状态，不合并历史。

#### 4.6.2 `TemporalReprojection` 共享契约

当前仓里已经有多份时域重投影/历史逻辑：`taa.frag`（jitter 相位、baseUv、AABB clamp、
feedback）、`restir_temporal.comp.slang`（reservoir 复用、深度法线匹配、置信度）、
`rtgi_di_temporal.comp.slang`（DI 单候选重投影 + previous TLAS）、
`rtgi_denoise_temporal.comp.slang`（降噪尾历史累积），以及 pack / DI / velocity 各处重复的
`prevViewProj` 变换。再加 SSGI 就会长第五份，previous-view-proj / render origin rebase /
jitter 相位 / 跳切与 resize reset 必然逐份漂。

抽一个 `.slang` 共享契约（名字示意 `TemporalReprojection`）：

- **输入**：当前世界点/深度/法线（或视深）、motion / prevViewProj、上一帧内容位移
  `contentShiftPrev`（实际用哪一项由消费者决定）、需要时传入的上一帧表面历史；
- **输出**（纯几何/数学事实）：`prevClip` / `prevUv`（上一帧渲染网格）、`prevUvBase`
  （减过 `contentShiftPrev` 的基空间坐标，仅需要者取用）、`prevViewDepth = prevClip.w`、
  `depthRefUsable = prevClip.w > 0`、`prevUvInFrame`、以及上一帧表面算出的**原始差量**
  `worldPointDelta` / `viewDepthRel` / `normalDot`；
- **单一来源**：`mulM(prevViewProj, mulM(motion, float4(P,1)))` 的运算次序与 y 翻转、
  `sceneViewDepth` 测度、`contentShiftPx` 口径、原点 rebase 平移、`depthRefUsable` 事实；
- **不放进契约的东西（各自保留）**：深度/法线/材质**阈值**、历史有效性/置信度/年龄、
  采样网格与量化（TAA CR 4×4 + baseUv、ReSTIR 半分辨率 `floor` 左代表纹素、denoise 样本点
  `denoiseHalfSampleUv`/`denoiseHalfTexelAt`）、motion 来源（解析 `prevViewProj` vs `velocity`
  图 + `mvZ`）、历史载荷、reset 策略、滤波与 clamp；
- **共享测试**：同一合成点/矩阵输入下所有消费者的 `prevClip` / `prevUv` / `prevViewDepth` /
  `depthRefUsable` / 原始差量逐位一致；各消费者自己的阈值判定仍由各自策略单测钉住。

各消费者只保留自己的**策略与历史载荷**，不合并：

| 消费者 | 历史载荷 | 自己的策略 |
|---|---|---|
| TAA | 颜色（含 resolved 相位） | color AABB/clamp、feedback、跳切信任门 |
| ReSTIR temporal | reservoir + 样本元数据（方向/天空标志/age/pdf…） | 样本复用、target/pdf、visibility |
| `rtgi_denoise_temporal` | demod radiance / moments / variance | à-trous 时序累积、variance 与窗口 |
| SSGI | 本帧/历史 diffuse GI radiance + variance + 回落标记 | 自己的累积窗口、spatial 滤波与 fallback 权重 |

**不造「万能时域 pass」**：四者输出到不同信号域、更新频率与失效形态不同，塞进一个 shader/缓冲会
让失效形态与归因全混。收敛的是「怎么重投影、怎么判历史有效、怎么 reset」，不是「历史里存什么、
怎么滤」。

#### 4.6.3 TAA 依赖的准确形状

SSGI 低档要压噪声几乎一定需要时域累积，但它依赖的是 §4.6.2 的可重投影设施，**不是**
`aa = "taa"`：

- `deriveVelocityField` 改成由**多个消费者**共同推导：`aa = "fsr"`、`rtgi.denoise_shape`（现状）
  以及未来的 SSGI 消费者；`aa = "off"` 而 SSGI 开时 velocity/重投影设施照样开启；
- TAA 关掉只是没有时域抗锯齿，SSGI 的 GI 累积照常跑；边缘/噪声观感单独定档，可推荐 TAA/FSR，
  但不做结构性依赖；
- 反过来说，SSGI 开也不要求先开 TAA 的一半；若某档没有时域累积（例如未来 `aa=off` 且显式
  关 SSGI 时域），那就必须退到更高的空间采样/纯空间滤波，并把它当单独的质量档写明。

#### 4.6.4 逐位边界与迁移顺序（已裁）

调研现有实现后的事实：五类消费者的重投影**数学可收敛，策略不能收敛**：

| 消费者 | motion / 矩阵来源 | 历史坐标/采样口径 | disocclusion / 策略 |
|---|---|---|---|
| TAA（`taa.frag`） | `prevViewProj`（**抖动后**）+ `readTaaMotion`；再减 `contentShiftPrev` 得 `prevUvBase` | base 空间；CR 4×4；`baseUv` 偏移；`historyTex` 存 resolved 颜色+诊断 alpha | 颜色 AABB/clamp、出画/相机背后、feedback、memory/diag 臂；**不用**深度/法线阈值 |
| ReSTIR GI temporal（`restir_temporal.comp.slang`） | 同一 `prevViewProj`（抖动后）+ `readTaaMotion`；不减 contentShift | 半分辨率 `int2(prevUv*halfSize)`（左侧代表纹素，**floor**） | 上一帧表面 G-buffer/材质历史：世界点容差 `samePointTol`、法线/视深阈值、材质相似、reservoir age/window；不做颜色 AABB |
| ReSTIR DI temporal（`rtgi_di_temporal.comp.slang`） | 同一 `prevViewProj` + `readTaaMotion`；单候选 `prevPos` | 全分辨率 `prevPos` 像素 | 上一帧表面历史（world/normal/viewDepth）+ **previous TLAS** 可见性；DI 自己的 surface 阈值 |
| 降噪尾（`rtgi_denoise_temporal.comp.slang`） | `velocity` 图的 UV 位移 + `rtgi_denoise_pack` 用 `prevViewProj` 算的 `mvZ` | 半分辨率**样本点** `denoiseHalfSampleUv`/`denoiseHalfTexelAt` | 深度相对差、历史法向快照（normal dot 阈值）、historyLen/confidence；默认臂与 splitTail 臂不同路径 |
| SSGI（新） | 用共享 `TemporalReprojection` 连续坐标（自己的 motion/velocity 供给） | 新数据，选 `rtgi_signal_grid` 的半分辨率网格口径；无须匹配旧历史 | 自己的阈值/窗口/fallback 权重；可接共享 reset 事件 |

**迁移铁律（逐位边界）**：

- **阶段 A（逐位保锚，必须零像素变化）**：只抽**纯数学**共享 helper：
  `prevClip = mulM(prevViewProj, mulM(motion, float4(P,1)))`、`prevViewDepth = prevClip.w`、
  y 翻转 `prevUv`、基空间 `prevUvBase = prevUv - contentShiftPrev * texel`、
  `sceneViewDepth` 测度、`prevUv` 越界/`w>0` 原始事实。**不改**运算次序/矩阵乘顺序/
  `mulM` 结合顺序，不把 `floor` 换 `round`，不改采样核/采样点、阈值、jitter 处理、
  历史载荷、reset/置信度策略、clamp/sampler。验收 = 现有 TAA / ReSTIR / denoise / velocity
  的截图锚与逐位用例全部零漂移；任何一像素变化都说明这是行为改动，退回阶段 C 而不是硬塞进 A。
- **阶段 B（允许重锚，单独 A/B）**：统一 **reset 事件/generation 来源**（首帧、resize、相机
  跳切、渲染原点 rebase、历史换代）与可能重复的 rebase 平移/CPU `restir_window` 位移计算，
  让所有消费者在同一事件同帧失效；这会改去遮挡/鬼影帧，必须单刀 A/B，记录旧/新锚与读数并
  重立，不得与阶段 A 混做。
- **阶段 C（后续可选，按消费者逐项 A/B，不阻塞 SSGI）**：采样网格/量化统一（如半分辨率块
  中心 vs 左代表样本点）、velocity 图 vs 解析 motion 统一、深度/法线/材质阈值统一、jitter
  是否减 contentShift 统一。每一项都要独立证据与重锚，不能借「收敛」顺手改画质。
- **SSGI 新消费者**：从一开始吃阶段 A 的连续坐标 helper + 自己的历史载荷/阈值/策略；reset
  公共事件走阶段 B 的来源；不需要先改 TAA/ReSTIR/denoise 的任何旧策略。CPU 侧
  `restir_window.cppm::reprojectionDisplacementPx` 用 `prevProjUnjittered * prevView` 是预算
  窗口近似，不在像素路径，和 shader 的抖动后 `prevViewProj` **不是同一条公式**——阶段 B 要
  决定合并还是显式分名，不能在阶段 A 硬拉齐。

### 4.7 透明 / 透射边界（已裁：低档无视透明）

**用户裁决：低档下无视透明。** 具体契约：

- SSGI/GTAO 的 G-buffer 输入、遮挡/命中集合、命中颜色与回落只取**不透明几何/透明混合前的不透明
  光照结果**；不把透明/透射表面当作可命中面、遮挡体或独立层。
- 透明/透射段不在 SSGI+GTAO 路线的质量范围：不为其单开 GI/AO 分支、不立低档透明正确性判据；
  透明段维持既有 forward/透射路径。
- 若透明像素经由现有共享绑定读到无透明数据（例如底层不透明像素的近似），视为已知边界，
  不承诺、不为它加特例或额外 pass。
- 验收/归因只覆盖不透明几何（V5 的退化边界把透明/透射排除，V12 只验 `diffuseBase` 分账，
  不验透射 GI 质量）。

## 5. 材质分账与推荐资产规范

> 这一节是 SSGI/GTAO「只乘该乘的那一项」的前提：先把材质参数、光瓣权重与资产写法定成**单一
> 真相**，估计器只消费派生权重。未来方案，不写死具体键名。

### 5.1 分层单一真相

| 层 | 是什么 | 谁写 |
|---|---|---|
| ① authored canonical 参数 | 标准 PBR：`albedo` / `metallic` / `roughness` / `normal` / `emissive`、`ior` / `transmission` / `clearcoat` / `sheen` | 资产/材质文档（sidecar、glTF 导入） |
| ② 显式 `surface model` | 极少数**非 BRDF** 的语义：`opaque_pbr` / `transmissive_pbr` / `vegetation` / `unlit_emissive` / `water_body` | 资产显式声明（不许按名字猜） |
| ③ 可选 `wet_film` overlay | 水膜覆盖参数（厚度 / 吸收 / IOR / 粗糙度调制） | 资产显式声明 |
| ④ **派生** `MaterialLobes` | 从 ①②③ 算出的光瓣权重/掩码 | 引擎（运行时唯一推导点） |

- 🔴 **不允许**再手写「高光金属 / 低光金属 / 湿面」这类自然语义标签，**不允许**按材质名猜
  （`*_metal` / `*_glass` / `*_water`），也不复活 `ao.mode` 式的配置枚举。
- `surface model` 是**语义声明**，不是第二个 BRDF 真相源：它只回答「这层表面属于哪类非 BRDF
  行为」，数值仍全部来自 ①。

### 5.2 `MaterialLobes`：派生，不是第二真相源

`MaterialLobes` 的分量 = `diffuseBase` / `specBase` / `clearcoat` / `sheen` / `transmission` /
`wetFilm`（权重或掩码）。**所有估计器消费同一份派生结果**：

| 光瓣/项 | 派生来源（示意） | 谁乘它 | 边界 |
|---|---|---|---|
| `diffuseBase` | `albedo × (1 − metallic) × (1 − transmission)` | RTGI / SSGI **只乘它**；GTAO / RTAO **只压它** | 镜子/金属 ≈ 0 ⟹ SSGI/GTAO 不应有漫反射贡献 |
| `specBase` | `F0(metallic, ior)` + `roughness` 分支 | IBL 镜面 / SSR **只乘对应镜面光瓣** | SSGI/GTAO 不碰 |
| `clearcoat` | `clearcoat` 参数 | IBL/SSR 的清漆光瓣 | 不进漫反射 |
| `sheen` | `sheen` 参数 | 布料高光 | 不进漫反射 |
| `transmission` | `transmission` + `ior` | 透射/折射通路 | 低档无视透明/透射（§4.7），不参与 SSGI/GTAO |
| `wetFilm` | `wet_film` overlay | G-buffer 调制（albedo/roughness/normal） | 派生后仍回 canonical，不新增材质类 |

- `water_body` 走**独立 pass**（水面 v0），不参与 SSGI/GTAO 的漫反射分账。
- **镜面遮蔽另立 specular AO**（`specBase × specularAO`），**不进 GTAO**：GTAO 是漫反射遮蔽。

### 5.3 推荐资产规范（写数值，不写名字）

| 材质类 | 推荐参数 | 备注 |
|---|---|---|
| 镜子 | `metallic = 1`，`roughness ≈ 0.02–0.04` | **不建议 0**：无滤波宽度，IBL/SSR 采样退化、时域下更闪 |
| 金属 | `metallic = 1`，`roughness` 如实区分 | 粗糙金属就写大，不靠「高光/低光金属」命名 |
| 电介质 | `metallic = 0`，`F0 ≈ 0.04`（`ior ≈ 1.5`） | |
| 玻璃 | `metallic = 0`，`ior ≈ 1.5`，`transmission = 1` | `surface model = transmissive_pbr` |
| 水面 | `water` 对象/模型 + `water_body` | 不靠材质名猜水 |
| 湿膜 | `wet_film` overlay（区分 IOR / 粗糙度 / 吸收） | 不靠名字猜水或油 |
| 植被 | `surface model = vegetation` | 双面/透光语义显式 |
| 发光 | `surface model = unlit_emissive` + `emissive` | 不进 GI 漫反射 |

- **导入器/编辑器**可以按数值给**推荐/警告**（如 `metallic ≈ 1` 且 `roughness < 0.06` → 提示
  「镜面金属」；`roughness = 0` → 警告），但**仅作诊断/提示**，不写进运行时真相源。
- **运行时永远从 canonical 参数重新派生**光瓣权重（一个推导点），避免双源矛盾。

### 5.4 与 SSGI / GTAO 的接线判据

- SSGI 的命中着色只取命中面的 `diffuseBase`；出射也只乘本像素的 `diffuseBase`。
- GTAO 写 `ao` 附件，消费者只在 `diffuseBase` 上施加；`diffuseBase ≈ 0` 的像素不应有 AO 引起
  的可见差。
- 镜面 AO 是另一条通路，不与 GTAO 混；水面/湿膜各自走自己的 pass / G-buffer 调制。

## 6. 特性接线与能力门（没有全局 tier）

> 未来方案，**不写死具体键名**。原则先行。

- **现状事实：Knodax 没有全局特效分级**。当前特效都是独立特性门/图 plan（`aa` 三态、
  `ssr.enabled`、`water.enabled`、`rtgi.realtime`、阴影模式等），没有统一的“低/中/高档”实体。
  因此本计划**不发明 tier 枚举、不打包「低档特性集合」**；「低档」只是使用场景的称呼。
- **三个正交单生产者语义槽**：SSGI/GTAO 作为现有语义槽的新实现/plan 接入，与直接光槽正交：
  - **GI 生产者（`gi`）**：RTGI（baked/realtime）与 SSGI 互斥，同一时刻只有一个 GI 漫反射生产者；
  - **AO 生产者（`ao`）**：RTAO 与 GTAO 互斥，同一时刻只有一个 AO 生产者（旧 `ao.mode` 枚举已彻底清理，
    不复活；走现有 intent/plan/能力解析的单选与冲突拒绝）；
  - **DI 生产者（`di`）**：`di.restir` 与 `di.raster` 互斥（详见 `docs/raster_di_plan.md`），
    与 GI/AO 槽完全解耦——SSGI+GTAO 既可先配 `di.restir` 独立验收，也可配 `di.raster` 跑全光栅低成本路线。
- **其它特性保持独立**：SSR、水面、TAA/FSR、阴影/点光阴影、后处理不因选 SSGI/GTAO 自动改档或
  被塞进同一个开关。部署/QA 若要给组合起名，那只是配置 profile 的数据，不是引擎 tier 真相源。
- **材质分账不是配置枚举**：光瓣权重永远由 canonical 材质参数派生（§5）；不要为材质类再开
  `material.mode` 式的键（那会重演 `ao.mode`）。
- **设备门不变（用户已裁）**：
  - RT 仍是硬前置（`rtgiSupported` 失败 = 启动硬失败）；**无 RT 设备依旧失败**——没有 RT 的
    设备不会有 mesh shader，本仓不把它放进支持矩阵，也不做无 RT 降级档。
  - SSGI/GTAO 只服务**低端 RT 设备**（或资产/BVH 复杂到 RTGI 逐帧成本不划算的 RT 设备）：
    GI/AO 自身的逐帧路径不消费 TLAS/ray query，但设备创建期的 RT/mesh 前置与其它 RT 特性
    （接触阴影 `rt`、点光阴影 RT 档等）照旧，不因本路线放开。
- **默认值唯一真相源**在 C++ 对应特性/intent 的成员初始化器，`configs/*.lua` 只写显式覆盖
  （沿用本仓「配置不抄 fallback 常量」的纪律）。

## 7. 分阶段工作分解

按依赖序，每刀自带判据；先做能独立否证的那一刀。

### 已完成前置（已在代码落地，本计划直接消费）

- **材质分账派生层（§5）**：`kdx/shaders/material_lobes.slang` + `kdx/base/core/material_lobes.cppm` 唯一派生点已落地（V10–V14 已承接）。
- **`TemporalReprojection` 共享契约阶段 A/B（§4.6）**：`kdx/shaders/temporal_reprojection.slang`（7 个 shader 消费者）与 `kdx/base/core/history_events.cppm` 单源 reset 已落地（V15/V23/V24 已承接）；`VelocityConsumer::Ssgi` 枚举已在 `runtime_config.cppm` 预留，待步骤 4 接线。
- **统一场景辐亮度场 + 持久化缓存（§2.3）**：漫反射 SH9 体场（`rtgi_volume_field.slang`）、自发光 SH9 场（`rtgi_emissive_probe.comp.slang`）、镜面 radiance probes（`specular_field.slang`，header v4）与磁盘缓存（`rtgi_bake.cppm`，format v5 / baker v6）均已落地并接入 IBL / SSR / 水面 / 次级命中（V19/V20/V22 已承接）。

### 已完成阶段（阶段 1–5，2026-12-29 落地）

1. **共享 Hi-Z 深度金字塔（已完成）** — `hi_z_init.comp.slang` + `hi_z_downsample.comp.slang` 与多-mip 渲染图 barrier；`hi_z` GPU pass 实测 5090 0.014 ms / B50 0.055 ms；合成深度单测 + 零 VVL。
2. **GTAO 接入 `ao` 单生产者槽（已完成）** — `gtao_trace.comp.slang`（半分辨率 Hi-Z）+ `gtao_upsample.frag.slang`（联合双边）写同一张 R8 `ao`，`ao.gtao` 与 `ao.rtao` 互斥单选。GPU pass 实测（ms，5090 / B50）：`gtao_trace` 0.001 / 0.182、`gtao_upsample` 0.062 / 0.194；V1–V4、V7、V8 已承接。
3. **SSGI trace + 合成 + 统一场 fallback + 次序接线（已完成）** — `ssgi_trace.comp.slang` 半分辨率 Hi-Z 步进 + 统一场景辐亮度场 fallback；`ssgi_apply.frag.slang` 在 `light` 后、`ssr_trace` 前把 GI 漫反射合入不透明色图（只乘 `diffuseBase`）。`ssgi_trace` 实测 5090 0.073 ms / B50 0.734 ms；V9、V18、V21 已承接。
4. **SSGI 时域重投影 + 空间滤波 + `VelocityConsumer::Ssgi`（已完成）** — `ssgi_temporal.comp.slang`（共享 `TemporalReprojection` + `history_events` reset、3×3 variance box clamp、`alpha = max(1/newLen, 1/16)` 累积）、`ssgi_spatial.comp.slang`（5×5 step=2 à-trous 联合双边）、`deriveVelocityField` 接通 `gi_producer = "ssgi"` 消费者（`aa = "off"` 也自动拉起 velocity）。GPU 实测（ms，5090 / B50）：`ssgi_temporal` 0.020 / 0.060、`ssgi_spatial` 0.037 / 0.070、`ssgi_apply` 0.033 / 0.231、`ssgi_commit` 亦有输出。V16：`aa="off"` + `di.raster+ssgi+gtao` `--sync` 冒烟 `errors=0` / `hazard 0`；V7：`start_frame=64` 两次独立进程 sha256 逐字节一致（`daa4bb65…`）；f64 vs f65 静止帧间 SSIM 0.999955、全图均值 Δ −0.00%；跨卡 5090 vs B50 SSIM 0.996406、均值 Δ +0.10%。全低档 `gpu.frame`（不挂 `--sync`）：5090 1.081 ms（1000/gpu.frame ≈ 925 FPS）/ B50 11.714 ms（≈ 85.4 FPS），两卡 profiler 均零逐帧 RT pass。
5. **组合验收 + 与 `di.raster` 联调（已完成，2026-12-29）** — `gi` / `ao` 单生产者槽接线与冲突拒绝已落地；`configs/playground.lua` 新增纯光栅 `raster_ext` / `raster_int` profile（`di.raster + SSGI + GTAO + point_shadows=evssm`，显式覆盖四枚选路字段，不建全局 tier）。8060S 1920×1080 headless（`raster_int`，`--start-frame 300`，`profiler=60`）：初版 `gpu.frame mean 12.028 ms / p95 12.888 ms`；2026-12-29 修 SSGI 双计/步进与 GTAO 平面归一后重测 `gpu.frame mean 12.632 ms / p95 13.436 ms`（`ssgi_trace 3.214 / transparent 3.074 / geometry 3.365 / light 2.107 / point_shadow 0.694 / gtao_trace 0.603 / ssgi_apply 0.469 ms`），达 ≤16.67 ms（60 FPS）；`--sync` `errors=0 / hazard 0`；第 64 帧锚 `raster_ext 8b11549e4aac347c` / `raster_int b8f5f2c3201781cf` 两次冷跑逐位一致。判据 D9–D12 见 `docs/raster_di_plan.md` §6，读数 → `docs/近期实测数据.md` §5/§5.1。
6. **画质修复（2026-12-29 收尾）** — GTAO 改用全分辨率深度重建样本、地平线角不在搜索阶段提前夹到 ±90°（平坦地面 AO 0.75→0.99）、半径系数 0.0025→0.02（室内约 4→35cm，48px 封顶）；SSGI 粗层 minDepth 只用于空格早退，候选下到全分辨率判厚度并拒背面，厚度下限 0.30m（`ssgi_math::ssgiThickness`）、步数 20；灯具点光走 DI 时从体场回落扣掉独立自发光场 `E_emissive` 去双计，缓存命中同步重装独立自发光场保证冷热一致。

## 8. 验收判据

| # | 判据 | 口径 |
|---|---|---|
| V1 | **零 VVL** | 两档开档冒烟 errors=0 warnings=0 |
| V2 | **平坦区 AO ≈ 1** | R8 附件直读：开阔地面字节 255（恒等式，不是相似度） |
| V3 | **接触区更暗** | 同一机位 RTAO vs GTAO 分区均值都 < 1，且差异有界 |
| V4 | **`ao.strength = 0` 逐位旁路** | AO 附件全 255、成片与不开 AO 逐位相同 |
| V5 | **已知退化边界** | 屏幕外 / 背面：与 RTGI 的差必须能被分桶解释，不许「看起来差不多」；透明/透射按 §4.7 排除，不立判据 |
| V6 | **性能随资产复杂度** | 小场景 → bistro → 村庄：SSGI+GTAO 的帧时间近似平；RTGI 随资产涨（同机同会话，绑机器） |
| V7 | **确定性** | 同配置两次独立进程同图（固定帧号）；不吃墙钟 |
| V8 | **测试覆盖** | GTAO 纯函数单测（合成深度场）、SSGI 步进单测（解析深度）、回落分支的阳性锚 |
| V9 | **不双计** | 统一场景场里天空只算一次：SSGI miss（查场）+ 屏幕 IBL 漫反射不得同时进成片（对比关闭 SSGI 的总能量）；skybox 只作相机背景/烘焙边界 |
| V10 | **光瓣权重单源** | 同一材质参数在 RTGI/SSGI/IBL/SSR/GTAO 读到的 `diffuseBase` / `specBase` 逐位相同（只派生一次，不许各估计器各算一份） |
| V11 | **镜子/粗糙金属不越界** | `metallic = 1` 的材质上 SSGI/GTAO 的漫反射贡献 ≈ 0（GTAO 不该动镜子；粗糙金属只该有镜面变化） |
| V12 | **电介质/玻璃** | 电介质（`metallic = 0`）`diffuseBase` 正常、SSGI/GTAO 正常作用；玻璃（`transmission = 1`）`diffuseBase ≈ 0`，透射只走独立通路 |
| V13 | **水面/湿膜分账** | `water_body` 独立 pass 不被 SSGI/GTAO 重复消费；`wet_film` 只经 G-buffer 调制回 canonical 参数，不新增材质类 |
| V14 | **镜面 AO 不混入** | 镜面遮蔽只出现在 specular 项（`specBase × specularAO`），GTAO 的 `ao` 附件里不得混进镜面项 |
| V15 | **重投影数学单源** | 同一合成点/矩阵输入下，TAA / ReSTIR GI / ReSTIR DI / 降噪尾 / SSGI 走 `TemporalReprojection` 得到的 `prevClip` / `prevUv` / `prevViewDepth` / `depthRefUsable` 及原始差量逐位一致；不要求不同消费者的阈值、采样网格、置信度/年龄、reset 策略一致 |
| V16 | **不硬绑 TAA** | `aa = "off"` + SSGI 开：velocity/重投影设施自动开启，SSGI 时域累积照常运行、历史在 resize/跳切/材质切换时正确 reset；不因 `aa=off` 黑图或静默关 SSGI |
| V17 | **不与现有降噪尾混源** | SSGI 开关/调参不改变既有 RTGI 降噪尾的输出与语义；SSGI 不依赖 `rtgi_fixed` / `rtgi_diffuse_full` 历史域；两者只共享 §4.6 的通用数学/零件 |
| V18 | **低档无视透明/透射** | SSGI/GTAO 输入、命中、遮挡、回落只含不透明几何/透明混合前颜色；透明/透射不入命中集/遮挡集，低档不为其立 GI/AO 判据 |
| V19 | **室内外环境统一** | 封闭室内（无天空可见）的 SSGI fallback / IBL 镜面 / 水面反射不出现 skybox 屋顶漏光或反射天空；室外同一场景的天空/反射正常；探针覆盖外回退有声、可分桶 |
| V20 | **载入烘焙预算实测** | `gentoo-9950x` 最弱 RT 设备上实测冷烘墙钟/显存并落盘（含探针密度/分辨率/迭代/缓存配置）；「多两秒」是待测目标不是假设；只有实测烘不起且明确裁决才允许资产预烘兜底（不推荐、不默认） |
| V21 | **SSGI/SSR 次序与光瓣隔离** | SSGI 合成在 light 后、SSR trace 前；SSR 只替换镜面光瓣、`iblSpec` 减法不碰 `diffuseBase`；SSR 开/关不改变 SSGI 漫反射输出，SSGI 开/关不改变 SSR 减法量/镜面替换量；与 RTGI 路线的合成次序同形 |
| V22 | **烘焙缓存命中与失效** | 同场景+同静态状态二次载入/切回旧场景不跑烘焙（命中缓存、日志/计数可见）；缓存键覆盖几何+静态灯+sky/style+烘焙参数+baker 版本；任一键变化/缺失/损坏才重烘并点名原因，不静默复用过期场或退回 skybox |
| V23 | **重投影迁移阶段 A 零漂移** | 抽出共享 `TemporalReprojection` 数学 helper 后，TAA / ReSTIR GI / ReSTIR DI / 降噪尾的现有截图锚与逐位用例全部逐位不变；运算次序/mulM 结合序/量化 `floor`; 采样核/点/阈值/jitter/reset 策略无一改（任一像素变化即归阶段 B/C 并重锚） |
| V24 | **重投影阶段 B reset 单源** | 首帧 / resize / 相机跳切 / 原点 rebase / 历史换代事件由同一来源产生，所有消费者同帧失效（合成事件单测 + 录屏/读数）；重锚改动逐条记录旧/新锚与 A/B 读数，不与阶段 A 混刀 |

## 9. 风险与开放问题

**风险**

- **屏幕空间固有的信息缺失**：屏幕外 GI、背面反弹、透明段后的表面永远拿不到；低档只能接受并
  把边界写进判据，不能靠调参「看起来更好」。
- **能量不稳**：SSGI 的命中率随视角剧烈变化，出屏时大片回落会让画面随相机转动闪；要靠时域与
  fallback 混合平滑，且混合权重本身要可读数。
- **与 SSR 的双计**：已按 §2.4 用「光瓣归属 + GI 合成在 SSR trace 之前」裁决；残留风险 =
  实现时 SSGI 合成误写镜面项，或 SSR 减法误减 `diffuseBase`（由 V21 抓）。
- **TAA 依赖被误读**：SSGI 需要的是时域重投影设施而非 TAA pass；风险变成
  `aa = "off"` 的画质验收线要单独定，以及 `deriveVelocityField` 若漏掉 SSGI 消费者会变成
  「SSGI 开着却在 `aa=off` 下无时域」的静默降档（必须由 V16 钉住）。
- **统一场烘焙比「两秒」重**：SH9 漫反射探针 + 镜面 radiance probes（探针数 × 6 面 × 分辨率 ×
  rays/prefilter）在最弱 RT 设备上可能超出预算；必须按 V20 实测并按探针密度/分辨率/射线数/
  迭代/缓存收敛，不能拿 5090 的读数估。资产预烘兜底不推荐、只在实测烘不起且明确裁决后才用。
- **启动期烘焙冻结静态状态 / 缓存失效**：冻结静态几何与静态灯；动态物体/运行时灯开关会过期；
  缓存键必须含静态灯与 sky/style 等全部指纹，键变化/损坏必须重烘并点名/计数（V22）；不能静默
  使用过期室内光，也不能让缓存变成绕过烘焙的第二个真相源。
- **现有探针烘焙的室内漏光**：`rtgiHitRadiance` 当前给命中面加未遮挡全局 `irradianceSH(hitNrm)`；
  直接复用 `rtgi_probe_grid` 当室内场仍会漏天空，必须改命中着色读场景场/带可见性并做多轮
  迭代，否则 V19 红。
- **重投影收敛改口径**：阶段 A 必须逐位零漂移（V23）；阶段 B/C 改 reset/网格/阈值/motion 源时
  一改就会动既有逐位锚/调参，必须一刀一个消费者、单独 A/B 并归因，不能把行为变化混进阶段 A。
- **硬接现有降噪器的耦合风险**：若早期直接把 SSGI 塞进 `rtgi_denoise_*`，会同时污染
  ReSTIR 信号语义与两侧调参/锚；本计划明确禁止，共享只限通用零件（§4.6）。
- **被误当成无 RT 降级档**：SSGI/GTAO 只服务低端 **RT** 设备；无 RT 设备（也不会有 mesh shader）
  仍启动失败。若未来要支持无 RT，必须另行处理 mesh shader 与全部 RT 消费者，不在本计划内。
- **GTAO 的深度精度**：远处掠射角的地平线搜索对 depth 精度敏感，可能出现光晕；需要厚度/尺度参数。
- **性能陷阱**：半分辨率射线步进的成本容易被「步数 × K × 分支」吃掉；要按实测收敛，别抬采样。

**已裁（不再列为开放问题）**

- **镜面/漫反射分账**：§5 canonical 材质参数 + 显式 surface model + 派生 `MaterialLobes`；
  不靠自然语义或按名字猜。
- **TAA 依赖**：§4.6 共享 `TemporalReprojection` 契约，SSGI 不硬绑 TAA、不直接接现有 RTGI
  降噪尾；`aa=off` 下 velocity/重投影由 SSGI 消费者自动拉起（V15/V16/V17）。
- **透明/透射**：§4.7 低档无视透明（V18）。
- **无 RT 设备启动门**：不放开。无 RT 设备（也不会有 mesh shader）仍启动失败；SSGI+GTAO 只服务
  **低端 RT 设备**（已过 RT 硬前置，想省逐帧 RTGI/RTAO 成本），自身不消费 TLAS/ray query。
- **天空回落 / 室内外环境**：载入期用 RT 烘统一场景辐亮度场（漫反射 SH9 探针 + 镜面 radiance
  probes）；skybox 只作 miss 边界与相机背景；SSGI miss fallback 查场景场（接收点 P,N），不再
  查全局 sky `irradianceSH`；所有 IBL/SSR/水面/次级命中环境项消费同一份场。成本以
  `gentoo-9950x` 最弱 RT 设备实测为准；资产预烘仅最后兜底、不推荐、不默认（§2.3 / V19 / V20）。
- **烘焙缓存**：必须持久缓存（§2.3.4），换场景/重载命中缓存不重烘；键含几何+静态灯+sky/style+
  烘焙参数+baker 版本，键变/缺失/损坏才重烘并出声（V22）。
- **SSGI / SSR 次序与共存**：沿用当前 RTGI ↔ SSR 合成次序 + 光瓣分账（§2.4 / V21）：SSGI
  在 light 后、SSR trace 前把漫反射合入不透明色图；SSR 仍只替换镜面光瓣，`iblSpec` 减法只减
  镜面；无特殊互斥门。
- **重投影契约逐位边界**：§4.6.4 已裁——阶段 A/B 已在共享底座落地；阶段 C 采样网格/
  阈值/motion 来源统一逐项 A/B、不阻塞 SSGI；SSGI 从阶段 A 数学 + 阶段 B reset + 自有策略起步。
- **直接光（DI）与 SSGI 边界**：已裁——**不用纯屏幕空间 SSGI 吞掉 DI**（屏幕外灯具盲区、
  极小立体角方差与全分辨率镜面高光分账冲突）；直接光单列 `di` 语义槽并新增光栅路线 `di.raster`
  （含静态/动态点光分离、透明物件直接光、球形区域光柔化），由 SSGI 读含直接光的 `scene_hdr`
  自然完成近场 1-bounce 散射协作，详见 `docs/raster_di_plan.md`。

**开放问题**：暂无（本计划裁决面已清零；实施时按 §7 分阶段与 V 表验收）。

## 10. 参考

- 光栅直接光与统一直接光契约 → `docs/raster_di_plan.md`
- 8060S 性能实测与分项账 → `docs/8060s_1080p_60fps_plan.md`
- 渲染共享底座（已落地前置）→ `docs/渲染共享底座_plan.md`
- AO 通道形状与验收机位 → `docs/rtao_plan.md`
- RTGI 长程分刀、探针网格与实时链 → `docs/rtgi_plan.md`
- IBL 降额、AO 与 GI 的组合、GT 对岸 → `docs/rtgi_gt_参考路径追踪.md`（§3.1 / §3.2）
- ReSTIR 标准接法与偏差表 → `docs/restir_standard_adoption.md`
- 去噪尾与形状 → `git:docs/denoise_shape_plan.md`
- 材质参数与场景默认下沉 → `docs/场景配置下沉_plan.md`；材质接线 → `docs/材质接线收敛_plan.md`
- 架构分层与渲染图 → `docs/架构.md`
- 机器档案/三卡与最弱 RT 设备跑法 → `docs/机器档案/gentoo-9950x.md`、`docs/机器档案/README.md`
