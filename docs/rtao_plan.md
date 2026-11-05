# RTAO（ray-traced AO）最小刀

> **状态**：`现行（进行中）`（2026-11-06 立）。上游：`docs/rtgi_realtime_plan.md`（TLAS/ray query
> 与实时链的现状）、`docs/还债总账.md` 债-178（接触阴影 peter-panning 的对照）。
>
> 本文只记**这一刀的形状、验收机位与当前状态**；实现细节以源码文件头为准。

## 0. 当前状态

- 已交给本地 worker **后台实现**（session `ses_e538965f4ffeW3hoVHR0yc38Zt`）；门默认关、不提交、
  不改 docs（源码注释可改）。
- 主 agent 尚未验收；**完成通知后**按 §3 逐条验，再决定提交与文档收口。
- 这一刀**不翻任何默认**；门关四枚截图锚必须逐位不变。

## 1. 目标形态（最小、保消费者）

`ao` 是内建 deferred 图的全屏 `drawLight` / `state="ao"` pass，写 R8 `ao` 附件；消费者 =
`light.frag` 的 `aoTexLight`（`ao.in_lighting`）与 `ao_apply`。RTAO **不新增图 pass、不改附件
格式、不改消费者**：

- 新门 `rtao.enabled`（`configs/runtime.lua`，默认 **false**）。
- 门关 = 现有 SSAO SPV / 条目，逐位不变。
- 门开 = 同一个 `ao` pass 选 **RTAO fragment shader 变体**（`addAoEntry` 按门选 SPV），仍写
  同一 R8 `ao`；`ao.strength` / `in_lighting` 语义不变。
- 门开**蕴含** `rtgi.enabled`（要启动期那枚 TLAS）；不满足 = 启动期硬失败并点名缺哪一枚。
- 射线：G-buffer 重建 P/N（`scene.slang::worldFromDepth` / `octDecode` 单一来源），余弦半球
  固定条数（不引入随机设备，按像素/帧号低差异），世界空间短 `tMax`（接触 AO），
  `AO = 1 - hits/rays`。
- TLAS 槽从 `RtgiBake::traceSlots()->tlas` 借（与 `rtgi_trace` 同源，不另建）；动态 refit 门
  `rtgi.dynamic_tlas` 开时自然吃到当帧 TLAS。
- 不做：接触阴影（要动直接光/CSM/阴影偏置，见债-178，另开）；不把 RTAO 并进 GI 链；不动
  `ao` 附件规格。

## 2. 验收机位（用户 2026-11-06 给，广告牌）

`camera.cppm` 的 `[camera_saved]`，fps 姿态，写进 staged `camera.lua`（**不用 `/camera` RPC**，
避开债-182）：

```text
mode = "fps"
position = { -0.146574, 0.053057, -0.062466 }
target   = {  0.118943, -0.093300, -0.023909 }
fovDegrees = 45.0000
```

**预期**：RTAO 开时，**广告牌下方**（牌面与地面/支撑之间的接触区）应该比 SSAO **稍微暗一点**，
且不应整幅压暗、不应在无遮挡平坦区出现 AO < 1。

## 3. 验收（完成通知后由主 agent 执行）

- `just build` / `just test` / `just gates` 全绿；`just checks --strict` 0 警告。
- **门关**：四枚截图锚各连跑两次逐位不变
  `224096bdd848b3cf` / `d9a9a65a18127305` / `a6244747a919ca85` / `3688f666d9b37aab`。
- **门开**（`rtgi.enabled=true, rtao.enabled=true`）：headless 冒烟零 VVL/error；用 §2 机位
  同机位 A/B（SSAO 臂 vs RTAO 臂）：
  - 广告牌下方接触区更暗、更干净；无遮挡平坦区 AO ≈ 1；
  - 用现有 AO 量具（`imgqa ao-noise` / `ao-gt` / `ao-residual` 等）报噪声/残差，**只报数**；
  - 成本样本（CPU/GPU p50），**不设绝对 ms 阈值**（用户口径：按目标帧率判）。
- **变异**：射线数置 0 → AO 恒 1（接触区明显变亮，读数/图应指出）；法向解码不用 `octDecode`
  → 边缘噪声/方向错；门关 → SSAO 逐位不变。
- 断言/读数不依赖新感知指标；区域判据来自几何（广告牌下方的接触区），不是手挑像素。

## 4. 已知风险 / 下一刀

- R8 `ao` 仍由**全屏 fragment** 写：RTAO 变体必须在同一 pass/state 上选路，不能改成 compute
  storage（会让 `ao` 附件规格与启动期 ensure 漂移）。
- RTAO 的 TLAS 绑定与 `RtgiBake` 生命周期：RTAO 条目必须**先于烘焙析构**（同 `RtgiRealtime`
  红线），或在配置上要求 `rtgi.enabled` 常驻。
- 若 worker 未完成/失败：按 §3 的机位与判据继续；不要改默认、不要用 `/camera`。
- 后续可选：接触阴影（债-178）单独开；RTAO 半分辨率 + 联合双边（若全分辨率 4 ray 的噪声/成本
  不够）；RTAO 与 GI 的 TLAS refit 同步（当前依赖 `rtgi.dynamic_tlas`）。
