# AO 通道（RTAO / GTAO 单生产者槽）

> 本文记 AO 通道的形态、施加点、验收机位、读数与已知残余。文件名沿用 `rtao_plan.md`（引用稳定），
> 内容已扩到 RTAO / GTAO 两档。GTAO/SSGI 的设计与 V1–V24 判据 → `docs/ssgi_gtao_plan.md`；
> 实现细节以源码文件头为准（`rtao.frag.slang` / `gtao_trace.comp.slang`）。

## 0. 当前状态（2026-12-29）

- 🔴 **AO 只有一个槽位、两个互斥生产者**，由创建期键 `ao_producer`（`configs/runtime.lua` 顶层）选：
  - `"ray"`（默认）= `ao.rtao`：逐帧对启动期 TLAS 发短射线，pass state / 条目名 = `rtao`；
  - `"gtao"` = `ao.gtao`：屏幕空间 GTAO，半分辨率 `gtao_trace` compute + `gtao_upsample` 联合双边升采样；
  - 非法值 = 配置期 fail-fast；改键 = 重启（创建期量）。
- **SSAO 通道已彻底删除**：`ao.mode` 键、`AoMode`、`ao.frag`、选路与相关单测都不在树上。
  不存在第二套"双通道"配置面，也没有 `off` 档。
- 两档**出口同一张 R8 `ao` 附件**，施加点同一处 = **GI 间接漫反射**（`light.frag` 与
  `transparent.frag` 同口径）；`/readback` 名单不变。
- `ao.strength = 0`（scene.lua / 资产 sidecar）是唯一关法，且逐位：AO pass 早退写 1.0，
  消费者做 `lerp(1, ao, strength)`（强度不烘进贴图）。
- 互斥解析 = catalog 的单生产者槽 `ao`（`alternatives = {ao.rtao, ao.gtao}`，
  `defaultAlternative = ao.rtao`）；GTAO 档的数学、图形状、槽互斥与配置解析 → `tests/test_gtao.cppm`。

## 1. 形态

| 层 | `ao.rtao`（默认） | `ao.gtao` |
|---|---|---|
| 选路 | `ao_producer = "ray"` | `ao_producer = "gtao"` |
| 图身份 | `ao` pass 被 `replacePassIdentity` 改成 `rtao` | `ao` pass 被改成 `gtao_upsample`，前方插一条 `gtao_trace` |
| 实现 | `rtao.frag.slang`，2 射线/像素，二值命中 | `gtao_trace.comp.slang`（半分辨率地平线积分）+ `gtao_upsample.frag.slang` |
| 输入 | depth + `gbuffer_normal` + 启动期 TLAS | depth + `gbuffer_normal` + 共享 Hi-Z 金字塔 |
| 前置 | `rayTracing` + `accelerationStructure` 能力；TLAS residency | `hi_z` feature（`builtinIntent` 自动拉起）；缺 hi_z / 法线 = 结构化拒绝 |
| 噪声 | 3 档可见度，无去噪、无时域（像素哈希确定性） | 半分辨率 + 联合双边上采样，无时域 |
| 成本随什么涨 | 像素数 × TLAS 遍历（随资产/BVH 复杂度） | 像素数（与资产复杂度解耦） |

不变量（改任何一档都不许动）：

- **一个槽位一个值**：`ao.rtao` 与 `ao.gtao` 不可能同时生效；申报值与生效值不分离。
- **没有 `off` 档**：`ao.strength = 0` 是唯一关法，且是逐位旁路；再加 `off` = 给同一语义开第二个真相源。
- **出口附件名恒为 `ao`**：`/readback`、`taa` / `ao_apply` 装饰、`light` / `tonemap` 的输入都按这个名字
  静态绑定，换名只增加一层间接。
- **AO 施加在时域之前**：施加点由 `taa.frag` / `ao_apply.frag`（FSR 档）/ `tonemap.frag` 三选一，
  由实际图形态决定，绝不双施（`ao_apply.frag.slang` 文件头）。

## 2. 施加点

- `light.frag`：AO 只乘 **GI 间接漫反射**那一项。IBL 现在只剩环境镜面（漫反射整项移除，
  否则与 GI 的天空双计，债-172 裁决），所以 AO 与 SSAO 时代的"乘 IBL 漫反射"不是同一件事。
- `transparent.frag`：同一条式、同一个 `ao` 附件（不是 transparent 自己的可见度）。
- 直接光不过 AO：阴影贴图负责直接光遮蔽；AO 不够补接触阴影，那是 `contact_shadow` 的活
  （`docs/contact_shadow_plan.md` §2）。

## 3. 验收机位（用户 2026-11-06 给，广告牌）

fps 姿态写进 staged `camera.lua`（不用 `/camera` RPC，避开债-182）：

```text
mode = "fps"
position = { -0.146574, 0.053057, -0.062466 }
target   = {  0.118943, -0.093300, -0.023909 }
fovDegrees = 45.0000
```

预期：广告牌下方的接触区变暗；无遮挡平坦区接近 1；牌面/边缘不渗色。GTAO 档的屏幕外/背面
缺失属已知边界（`docs/ssgi_gtao_plan.md` V5/V18），不按"看起来差不多"判。

## 4. 读数

**RTAO 附件分区**（2026-11-06，8060S/RADV，`ao` 附件直读；机位 = §3）：

| 分区 | RTAO |
|---|---|
| 接触带（地面） | 0.7266 |
| 开阔地面 | 0.9704 |
| 立面板非接触区 | 0.8800 |

接触区更暗、开阔区接近 1、立面板不额外渗色（与当时 SSAO 列的对照读数已随通道退役，
见 `git:docs/rtao_plan.md` 2026-11-06 版）。

**成本**（绑机器，勿跨机比较）：

- RTAO：8060S 1080p `bistro-inner` 早停快路径 + 2 射线后 **2.11 ms**（此前 4 射线 3.83 ms，
  `imgqa ssim` 0.999966）；B50 1080p **2.7 ms**。读数与 A/B 原文 →
  `docs/8060s_1080p_60fps_plan.md` §11.1、`docs/b50_1080p_60fps_plan.md` Phase D。
- GTAO：`gtao_trace` + `gtao_upsample` 分段成本（5090 / B50 分列）→ `docs/ssgi_gtao_plan.md` §7 阶段 2。

## 5. 已知残余

- **透明段的 AO 取自不透明深度**：`transparent.frag` 乘同一个 `ao` 值，而该值是在同一像素用只含
  不透明几何的深度算出来的，不是透明表面自身位置的遮蔽。相邻空间近似可接受，但背面/悬空玻璃
  会偏亮或偏暗；未做专项判据。两档同此边界。
- **RTAO 与 GI 的低频遮蔽双计**：GI 的 miss 射线已含带遮挡的天空，再乘接触 AO 会把低频部分
  算两次。AO 补的是探针网格分辨不出的高频接触尺度，靠 `ao.strength` 收敛；`docs/rtgi_plan.md`
  §4.3 的 `keep`（GI 可信处按 confidence 绕过、只留短程接触 AO）**尚未实现**，当前口径 = `keep = 0`
  （AO 乘全部 GI 间接漫反射），且**没有对 GT 的 A/B 读数**。
- **RTAO 只有 3 档可见度**：2 射线二值命中（性能批次 4→2），无去噪、无时域；这是通道的已知代价，
  不是 bug。要更细台阶 = 把 `kRayCount` 调回 4，代价约翻倍。
- **GTAO 的屏幕空间边界**：屏幕外/背面/透明后的几何不参与遮挡；半分辨率 trace + 双边升采样
  会漏细接触。分桶与判据 → `docs/ssgi_gtao_plan.md` V5/V18，不在此重复。
- **尺度系数只在本场景/机位扫过**：RTAO 的 `tMax` / 自交抬升是 `SceneBounds.radius` 的比例
  （不是米数，交付场景不在真实米制下），GTAO 的 radius/falloff 同理。换场景先复测，
  不许照抄系数。
- **GTAO 的组合验收未闭环**：阶段 1–4 已落地，`di.raster + gi.ssgi + ao.gtao` 的 8060S 1080p
  60 FPS 闭环仍是 `docs/ssgi_gtao_plan.md` §7 阶段 5 / `docs/raster_di_plan.md` §6。
- **两档都是创建期选择**：改 `ao_producer` 要重启；`ao.rtao` 的 catalog `switchCost = device`。

## 6. 与旧形态的关系（历史，勿复活）

2026-11-06 的"RTAO 变体"曾把两条通道做成同一枚 `ao` pass 的两个 SPV，实测出债-184：出厂 GI 路径上
AO 对成片零贡献（`ao.strength` 0↔1 两张截图逐位相同）。根因是两条通道的施加点本来就不同却共用
pass 身份。此后 `ao.mode` 双通道形态与 SSAO 一起退役；现行形态是**单生产者槽**（ray / gtao），
pass 身份、管线条目、SPV、施加点四者同生同死。旧键 `rtao.enabled` / `ao.in_lighting` / `ao.mode`
直接删除，没有双读兼容。
