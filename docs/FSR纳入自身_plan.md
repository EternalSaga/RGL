# FSR 纳入自身与可替换上采样/TAA 节点计划

> **状态：开工中（2026-12-30 立；阶段 1–2 已完成，阶段 3 待开工）**
> 目标一句话：把现役 vendor FSR3.1.4 收成图内可替换的**上采样节点**（自家实现与黑盒实现共用契约），
> 逐 pass 移植为自家 Slang，作为重启 **债-103**（FSR 内部启发式调参）的前置；并把时域解析（TAA）
> 从"上采样实现内部细节"拆成独立可替换角色，用更好的时域实现替换效果一般的自研 TAA。
>
> 相关：`docs/FSR输入契约.md`（输入口径与实测，全部保留）、`docs/phase14_plan.md`（FSR 接线与
> 时域线换轨历史）、`docs/compute_调研.md`（图外 compute 分类与纳图边界）、`docs/还债总账.md`
> **债-103**（调参研究项目的目标/红线/家底）、`docs/渲染图重构_长程计划.md`（plan-only 边界）。
> 型式先例：`docs/ssgi_gtao_plan.md`、`docs/raster_di_plan.md`。

---

## 0. 为什么做、为什么是现在

1. **FSR 3.1 已冻结**：权威出处 = FidelityFX SDK **1.1.4**（commit `c6efa6b`）的 upscaler 3.1.4；
   上游 2.x 删了 Vulkan 后端并要求签名 DLL，3.1 没有后续维护。继续挂在 vendor 黑盒上，
   每改一个常量要 `just fsr-blobs`（2560 次 glslang ≈ 27s）+ `just fsr-check` SHA1 护栏。
2. **债-103 的前置卡在"不能调"**：运行期旋钮只有 CB 尾部 5 个，且当前代码对
   `FFX_FSR3UPSCALER_CONFIGURE_UPSCALE_KEY_*` **零解析**；要调的编译期常量必须改 vendor 源码
   重新生成排列。只有变成自身 shader，才能把常量搬运行期并快速做 A/B。
3. **复用面不止 FSR**：上采样节点将来要能挂 DLSS 之类的黑盒实现；时域解析（TAA）也该是
   可替换角色而不是锁在某个上采样器里。当前 `aa` 三态把一个槽位焊成 `off/taa/fsr`
   二选一，正是这次要拆开的边界。
4. **图侧机制已齐**：`RgPassKind::compute` + `ComputeRegistry`/bodyOwned、`storageImageWrite`、
   图属 RT 的 `storageImage=true`/多 mip/`history`/自定义描述符均已落地（Hi-Z / SSGI / RTGI /
   水面的先例）。把 FSR 收进图不再是 2026-10 的"图没有 compute 档"时代。

---

## 1. 目标与非目标

### 1.1 目标

- **可替换上采样节点（`upscale` 角色）**：图侧只认节点契约（输入/输出/能力/次序），实现可以由
  - 图内多个自家 pass 组成（阶段 3 的 `upscale.fsr_own`），或
  - 一个不透明的黑盒节点（阶段 1 的 `upscale.fsr_vendor`；将来 `upscale.dlss` 同类）
  提供。换实现只换目录里的实现描述与节点体，不换消费者（tonemap / 后处理链）与图编辑面。
- **黑盒也遵守图的布局/屏障契约**：图属附件（输入三图 + 输出 `upscale_out`）的布局转换与屏障
  全由图计划发；黑盒内部自有私有图/历史与内部同步仍归模块，但不得手工改图属附件布局、不得
  依赖启动期烘死的采样槽。
- **把 FSR 算法纳入自身**：以现役 vendor 路径为逐 pass oracle，把 8 个 dispatch（prepare_inputs /
  luma_pyramid / shading_change_pyramid / shading_change / prepare_reactivity / luma_instability /
  accumulate(+sharpen) / RCAS）与 clear/reset 移植成自家 Slang + 图内 pass；默认值、输入口径、
  历史语义先逐位/逐 pass 对齐，再删 vendor 依赖（`third_party/fsr` target、blob 生成、
  vendor 契约探针迁移）。
- **TAA 从 FSR 拆出**：定义与上采样同族的**时域解析（`temporal_aa`）角色**；把 FSR 的时域
  部分（重投影/历史累积/反应性/亮度不稳定判据）与空间重建（EASU/Lanczos/RCAS）解耦，产出
  一个可替换的 TAA 实现，用于替换目前效果一般的自研 `taa.frag.slang`。**允许同一实现
  （FSR/DLSS）原子地同时承担"时域 + 上采样"，但两个带时域职责的节点不允许串联**
  （结构性拒绝双重时域滤波，不是运行期 warn）。
- **重启债-103 的入口就绪**：5 个运行期旋钮接进配置与 `/state`，把待调编译期常量搬到 CB 尾部；
  先对账后调参，不把调参混进移植阶段。

### 1.2 非目标

- **不在本计划做调参研究本身**：GT 参照（债-102）、含时域项的 loss、留出集与扫描流程仍是
  债-103 的独立工作；本计划只交付"能调、可测、可替换"的前置。
- **不重建全局 tier / 不合并抗锯齿配置语义**：不新增全局档位枚举；`aa` 键在阶段 4 定案前
  保持兼容（`fsr` 档仍走节点，`taa` 档仍走旧 TAA），不在一开始就破坏现有配置与截图锚。
- **不承诺 TAA 拆分一定取代旧 TAA**：阶段 4 是带裁决点的探索（见 §4.4）；若同分辨率时域
  形态实测不如 legacy TAA，保留旧实现并记录重开条件，不为拆而拆。
- **不移植现役不走的分支**：FSR 的 `debug_view`、`generate_reactive`（不参与 upscaler
  调度的辅助 pipeline）、帧生成（vendor 树本就不含）、非现役排列先记 scope cut。
- **不把 DLSS 或其他黑盒实现现在实现**：只把契约/目录位留好，并有"两个测试实现可互换"的
  结构证明。
- **不恢复 `externalConsumers` / 图外工作项那套旧机制**：阶段 1 就把 FSR 从图外挂点迁走；
  图外 compute 最终只剩 TLAS refit/copy。

---

## 2. 现状事实基线（2026-12-30 已核）

| 事实 | 位置 / 依据 |
|---|---|
| `aa.fsr` 是目录 `RgExecutionMode::external`，无图内 pass；靠 `externalConsumers`（深浅+色布局）、`offGraphWork kWorkFsrUpscale`、`Renderer::fsrTonemapPassPre`（手转 velocity/护栏/输出 barrier/heap 重绑）、`ensureFsrSampleSlot` 烘 tonemap 条目 | `kdx/scene/render_graph_features_catalog.cppm`；`kdx/frame/vkrenderer_offgraph.cppm`；`kdx/app/main_scene.cppm` |
| `graphFsrInputs` / `graphFsrColorInput` 是图事实查询面，色输入优先级链 `bloom_out > vfx_out > water_out > ao_applied > taa_out > ssr_applied > scene_hdr` | `kdx/scene/render_graph_facts.cppm` |
| `FsrUpscaler` 私有输出图自建（说"RT 缓存没有 STORAGE"是旧论据，现图属 RT 已支持 `storageImage=true`） | `kdx/gfx/fsr_upscaler_impl.cppm`；`kdx/scene/render_graph_model.cppm` |
| 图属 RT 默认跟随**渲染 extent**或静态/scale；FSR 输出是**上屏 extent**，`render_scale != 1` 时需要"跟随上屏 extent"的新档 | `kdx/scene/render_graph_model.cppm::resolvedRtExtent`；`kdx/frame/vkrenderer_offgraph.cppm::ensureOffscreenAttachments` |
| 图已支持 compute bodyOwned / `storageImageWrite` / `history` / 多 mip / 自定义 usage+描述符 | 现役 IZB/EVSSM/SSGI/Hi-Z/水面的 plan 与 RT spec |
| 现役 FSR 配置：HDR 开、无 AUTO_EXPOSURE、无 JITTER_CANCELLATION、非 inverted/非 infinite；sharpen 开（`kFsrSharpness = 0.2`）；`temporal`/`jitter` 默认 true；实测排列在 Vulkan 上恒最低配（wave 32/32、`useLut=false`、`fp16=false`——vendor 能力探测按扩展名查已核心化扩展被过滤，阶段 2 三设备 manifest 同证） | `kdx/gfx/fsr_upscaler_impl.cppm`；`kdx/base/runtime_config.cppm`；vendor `ffx_fsr3upscaler.cpp:410-423`；`third_party/fsr/smoke/fsr_smoke.cpp:671-689`；`docs/FSR纳入自身_plan.md` §4.2 |
| oracle 已有：`docs/FSR输入契约.md` 四条实测口径 + `just fsr-smoke` 契约探针；纯空间档每帧 `reset`（`fsr.temporal=false`）是帧号纯函数、可逐位对拍；三张 shared 图可回读 | `docs/FSR输入契约.md`；`third_party/fsr/smoke/fsr_smoke.cpp` |
| vendor 代码许可 = 每个源文件头的 AMD Copyright (C) 2024 + MIT 式许可授权（无独立 LICENSE 文件）⟹ 派生 shader/代码必须保留版权与许可声明；收尾不把 vendor 名/前缀当自身 API 名 | `third_party/fsr/vendor/` 各源文件头；skill `kdx-copy-homework` §0 |
| `just` 入口：`fsr-blobs` / `fsr-check` / `fsr-smoke`；交付门禁 `just gates`；截图回归 `just regress` / `just smoke` | `Justfile` / `just/*.just` |

---

## 3. 可替换节点契约（阶段 1 就实现，后阶段只加实现）

### 3.1 两个角色，一个接口族

- **`upscale`（上采样角色）**：读最终 HDR 后处理链头色（`ao_applied`/`water_out`/`bloom_out` 等按现有
  链头优先级）、`depth`、`velocity` 与相机/曝光/抖动标量，写**上屏分辨率**输出附件
  `upscale_out`；消费者 tonemap 读 `upscale_out`（无实现时直读链头，行为与现 `aa=off` 逐位不变）。
- **`temporal_aa`（时域解析/TAA 角色）**：不改变分辨率，读渲染分辨率色 + `depth` + `velocity`，
  写渲染色输出；供 `aa=taa` 档替换或并列为实现。
- **能力描述**（节点契约的一部分，plan 期用于互斥/依赖推导）：
  - `ownsTemporalHistory`（FSR/DLSS = true；纯空间放大 = false）
  - `needsVelocity` / `needsDepth` / `needsJitter` / `needsExposure`
  - `changesResolution`（输出 extent = 上屏 extent vs 渲染 extent）
  - `historyResetOn`（首次 / resize / 机位跳切，复用 `HistoryEvents`/`invalidatesTemporalHistory`）
  - `implementationKind`：`ownedPasses`（图内多 pass）或 `opaqueNode`（单 pass 黑盒，内部私有）
- **组合规则（结构化）**：
  - 至多一个 `ownsTemporalHistory=true` 的节点；
  - `upscale` 为时域实现时，`temporal_aa` 槽必须为 none（反之亦然）；纯空间 upscale 可以在
    `temporal_aa` 之后；
  - 规则在特性解析/图 plan 期拒绝并点名两个实现，不写成运行期 warn 或静默挑一个。
- **不依赖实现名**：plan 只产出契约语义（读哪张链头、写 `upscale_out`、tonemap 输入重定向），
  目录里的 `upscale.fsr_own` / `upscale.fsr_vendor` / 未来 `upscale.dlss` 只提供实现体与能力位；
  阶段 1 用单测证明"同一份图拓扑可换两个实现（含一个假实现）而消费者不变"。

### 3.2 黑盒与自家实现共同遵守的边界（plan-only 红线的形态）

- 图属附件（色/depth/velocity/`upscale_out`）的布局与屏障**只由图计划发**；模块不得在节点体内
  对它们发布局 barrier；输入布局 = `fsrInputLayout()`（SRO），输出 = `GENERAL`（storageImageWrite），
  两者成对定义，不再需要 `fsrTonemapPassPre` 的手工 tracker 护栏。
- 黑盒单 pass 允许在节点体内录自己的私有命令、私有图、内部同步（vendor 的 clear/内部 barrier）；
  允许走 classic descriptor set 绑定，但**节点体返回后必须重绑 descriptor heap**（现状
  `bindDescriptorHeaps(cmd)` 的纪律保留，落在节点体/执行器约定的统一出口）。
- 输出槽/描述符由 RT 缓存出（图属 RT sampled 槽），**不再有启动期烘死槽 + 模块自写描述符**
  的零拷贝特例；`upscale_out` 在图编辑里是普通附件。
- `FsrUpscaler` 只作为黑盒实现的内部对象；resize 重建/reset/jitter 生命周期仍在模块服务里
  （帧首执行，不算图外调度工作项）；图里只有节点、没有 `kWorkFsrUpscale` 申报。

---

## 4. 阶段拆分与验收

### 4.1 阶段 1：可替换契约 + vendor 黑盒节点（级别 1，临时接入面）

**做什么**

1. 定义 `upscale` 角色/能力描述与目录实现位：`upscale.none`、`upscale.fsr_vendor`（external 档
   退役，改 graphPass，`executionMode` 不再 external）；图 plan `planUpscale`（或 `planFsr`）
   按链头策略选色输入、读 `depth`/`velocity`，写 `upscale_out`，把 tonemap 的色输入重定向到
   `upscale_out`；顺序排在 `ao_apply`/water/vfx/bloom 之后、tonemap 之前（沿用现有目录 `after` 与
   `checkAdoptionOrder`）。
2. 附件与 extent：`upscale_out` 声明为图属 RT（`offscreen` + `storageImage=true` + 上屏格式），
   补 **跟随上屏 extent** 的图属 RT 尺寸档（仅 `render_scale != 1` 暴露；`resolvedRtExtent`
   以及 `ensureOffscreenAttachments`/能力观测 `/state` 同源）；RT 缓存出 sampled 槽替换
   `ensureFsrSampleSlot`，`FsrUpscaler` 改为写外部传入的 `upscale_out` 图。
3. 节点体：新增 `FsrPassBody`（`ComputePassBody`，bodyOwned），`record` 调
   `recordFrame`；参数解析/色输入/抖动/reset 逻辑从 `fsrTonemapPassPre` 迁入；调用后重绑 heap；
   保留 `fsrPreFrame` 的 resize 重建职责。
4. 退役特例：删 `externalConsumers`（当前唯一用户 = `aa.fsr`）、`kWorkFsrUpscale` 图外工作项与
   门位规则、`fsrTonemapPassPre` 与 `transitionAndTrack`/`layoutDrift`/输出 barrier 手工段、
   `ensureFsrSampleSlot` 与 `graphFsrInputs`/`graphFsrColorInput` 的消费者特例（链头选择搬到
   plan；若 `graphFsrColorInput` 仍被测试/查询面使用则保留纯查询、不再参与布局）。
5. 对拍：以 `aa.fsr` 默认（时域+抖动）与 `fsr.temporal=false` 纯空间档对照改造前基准。

**验收（全部硬判据）**

- 门关：`aa=off` 与 `aa=taa` 固定配置截图逐位不变（沿用现有红线锚）。
- `fsr.temporal=false` 纯空间档：固定场景/帧号与改造前输出逐位相同（旧实现删除前的参照）；
  时域+抖动档：`just smoke --aa fsr` errors=0、VVL 零报错、`/state fsr` 申报/生效字段不变。
- `--ssr --aa fsr`、`ao` 开关的 AO 净变暗量级比 ≈ 1.0（沿用 `docs/FSR输入契约.md` §4.6 判据）。
- `render_scale != 1` 下 `upscale_out` extent、tonemap 采样与 resize 重建正确（新增单测 + 冒烟）。
- 换实现结构测试：同一图拓扑下切换两个实现描述/假节点体，消费者（tonemap 输入/后处理链）不变。
- `just gates` 全绿；`just fsr-smoke` 在本阶段仍跑 vendor 探针（阶段 3 再迁）。
- 图外 compute 申报只剩 `rtgi_tlas_refit`（`compute_调研.md` 的现状摘要同步更新）。

**阶段 1 实做记录（2026-12-30）**

- 完成：`aa.fsr` 改为 graphPass，落 `upscale` bodyOwned compute 节点 + 图属 `upscale_out`
  （新增 `RgAttachmentExtentBase`，`upscale_out` 跟随上屏 extent）；`upscale_out` 采样槽改由
  `upscaleOutAttachmentDesc` 单源工厂 + `rtSpecFor` 启动期 ensure，`FsrUpscaler` 改吃外部输出图、
  不再持有输出图/采样槽/描述符；`FsrPassBody` 持有 `FsrUpscaler`，录后立即重绑 descriptor heap；
  resize 重建经 `ComputePassBody::preFrame` 通用帧首钩子在原位保留；`externalConsumers` 机制、
  `kWorkFsrUpscale` 图外工作项、`Renderer::fsrTonemapPassPre`/`transitionAndTrack`/`initFsr`/
  `ensureFsrSampleSlot` 全部退役，图外申报只剩 `rtgi_tlas_refit`。
- 契约：新增 `RgNodeRole` / `RgNodeImplementationKind` / `RgNodeCapabilities`；`aa.fsr` 标
  `upscale` 角色 + `ownsTemporalHistory` 等能力，`aa.taa` 标 `temporalAa`；compileFeatures 对
  ≥2 个 active `ownsTemporalHistory` 返回结构化 `orderConflict`。
- 偏差（主 agent 裁决）：阶段 1 **保留实现 id `aa.fsr`**（catalog 校验要求 choice 与实现同属
  一个 `implementationSlot`，改名留到阶段 4 拆 `aa` 语义槽时做），故未新增 `upscale.none` /
  `upscale.fsr_vendor` 目录条目与独立假实现目录位；结构互换由测试内合成 catalog + provider 证明。
  另 `fsrUpscaler` 能力键并入 `device.shader16Supported()`：无 fp16 设备上 `aa=fsr` 由结构化
  `capabilityMissing` 拒启动，不再走旧的运行期静默降级（旧降级路径与新节点体不可构造冲突）。
- 验收读数：`just test` 2599 用例 / 429060 断言全过且两轮一致；`just fsr-smoke` PASS（VVL 1 已知
  destroy 提示）；smoke 矩阵（`aa=off/taa/fsr` 纯空间与默认时域+抖动、`--ssr`、`--render-scale 0.75`、
  `--sync`）errors=0，截图与改造前逐位一致；`--render-scale 0.75` `/state` 报
  `render=960x540 / upscale_out=1280x720`；`just gates` 待本文件修完 style 后全绿。
- 已知残留：`upscale.none` / `fsr_vendor` / `fsr_own` 目录拆分与假实现目录位留阶段 4；vendor
  无 fp16 设备实机未验；阶段 1 未做 `tools/mutation` 变异工装（只做正反锚与基准对拍）。

### 4.2 阶段 2：逐 pass oracle 对拍钩子（只为移植服务，不进交付路径）

**做什么**

- 在 vendor 黑盒实现内加**开发期**导出：固定输入下来自 `FsrUpscaler` 的 8 个 dispatch 前后内部图
  与输出图的回读 dump（`KDX_FSR_DUMP`/测试夹具，不默认开）；或先做一遍 2A 式的临时按 job 拆分
  （工作区临时补丁，不进主干也行）。
- 固化三套 oracle 场景：`just fsr-smoke` 的契约探针输入（喂常量 MV/depth/jitter）、固定纯空间
  场景帧号（静态+运动机位各一）、固定时域档（只作 smoke/图像级，不作逐位判据）。
- 记录每个内部图的格式/尺寸/数量（含 3 张 shared、SPD mip、1×1 atomic/frame info、
  accumulation/luma/luma_history 的 ping-pong 语义）。

**验收**

- 同一 dump 配置两次运行内部图逐位一致（纯空间档）；dump 开关关时交付路径零差异。
- oracle 产物与脚本位置写进本计划（不新建第二套判据目录）；后续阶段每个 pass 都能对同一张图对拍。

**阶段 2 实做记录（2026-12-30）**

- **两档判据模型（按 `(pass × 资源 × 判据)` 分档，落进 manifest）**：A0 = 结构/离散逐位
  （资源格式/尺寸/mip/别名/ping-pong、dispatch 维度与顺序、6 类 clear/discard/reset 值与语义、
  `frameIndex`/`resourceFrameIndex` 相位、LUT/默认/1×1 常量、输入 SHA）；A1 = 同表达式浮点逐位
  （同设备/同 permutation/同输入/同运算顺序 raw 逐字节，纯空间每帧 reset 档作硬判据，
  `nonBitExact=true` 时只报 INFO）；B = 容差档（`maxAbs`/`maxUlp`/`diffPixelRatio` 三项预算 +
  可选 `energyRatio`/`centroidPx`；预算缺失/非法直接 FAIL，A1→B 降档必须带
  `downgradedFrom=A1` 与非空 `downgradeReason`）。阶段 2 的 manifest 为 B 档写 `"budget": null`，
  具体预算留阶段 3 移植前填写。
- **钩子分层与交付零钩子**：vendor 只加 `RGL-PATCH(P15)` 极薄观测缝
  （`third_party/fsr/vendor/include/FidelityFX/host/ffx_rgl_oracle.h` + 两个 host `.cpp`，
  8 种事件 PASS_BEGIN/END、ACTION、BINDINGS、FRAME_CONSTANTS、RESOURCE、JOB_BEGIN/END；
  未碰 `gpu/**` 与 shaders，无需重生成 blobs；影响面/删除清单记 `third_party/fsr/PATCHES.md`
  P15）；全部在 `#ifdef FFX_RGL_FSR_DUMP` 下，只在 `EXCLUDE_FROM_ALL` 的
  `ffx_fsr3upscaler_vk_oracle` 目标编译，交付库 `ffx_fsr3upscaler_vk` 不编这段（`nm` 零钩子符号）。
  我们这边 dev-only concept/policy 在 `third_party/fsr/smoke/oracle_policy.h`：`UpscaleOracle`
  concept + `ExactStructuralOracle`(A0)/`ExactFloatOracle`(A1)/`TolerantOracle`(B) 三个 policy，
  `NoOracle` 故意不满足 concept（`if constexpr` 零钩子门，`static_assert` 钉死）；raw 采集/落盘
  只写一份（`smoke/fsr_oracle.cpp` + `oracle_format.h` + `oracle_manifest.h`）。阶段 3 删 vendor
  时按 `PATCHES.md` P15 一次性清理，交付代码不留 oracle 名字。
- **夹具与场景**：新 `fsr_oracle`（`EXCLUDE_FROM_ALL`，独立于 `fsr_smoke`），四场景 =
  `contract_probe`（常量 MV/depth/jitter）/ `spatial_static` / `spatial_moving`（纯空间每帧 reset、
  固定帧号与抖动）/ `temporal_smoke`（`nonBitExact=true`，仅图像级）。dump 覆盖 8 个 pass 前后与
  clear/discard 后的全部内部图、三张 shared 图与输出（纯空间 53 枚附件、时域 39 枚）；容器沿用
  `KDXRAW01` 同格式（`third_party/fsr` 不链 kdx，注释写明与 `kdx/base/raw_image.cppm` 对照），
  manifest 含 23 个资源描述、15 个动作（时域 8）、pass 绑定与 CB 标量位快照。
- **量具与入口**：`tools/imgqa` 新子命令 `fsr-oracle`
  （`cli_table_oracle.cpp` + `oracle_diff.h`/`oracle_diff.cpp`/`oracle_diff_metric.cpp` +
  `selftest_oracle.cpp`），前置不可比抛 rc=3、判据 FAIL 回 rc=1；`tools/fsr_oracle_check.py` +
  `just fsr-oracle` 做采集/三档复核/SHA 校验/反向锚（不进 `just gates`，因要真设备）。
  产物位置：`build/fsr_oracle/devices.json` + `<device>/<scenario>/run{1,2}/manifest.json` +
  `raw_*.bin`（不入库）；辅助复核 `build/fsr_oracle_aux/{policy_a0,policy_b,selftest}`。
- **本机三设备排列表（实测）**：AMD Ryzen 9 9950X（RADV `RAPHAEL_MENDOCINO`）、
  NVIDIA GeForce RTX 5090、Intel Arc Pro B50（BMG G21）；三设备均 `wave=32/32`、
  `useLut=false`、`fp16=false`，共同 permutation = `hdr=true, lowResMotionVectors=true,
  jitterCancellation=false, depthInverted=false, depthInfinite=false, sharpen=true,
  rawContextFlags=257, maxShaderModel=0`。原因 = vendor `GetDeviceCapabilitiesVK` 只在
  `vkEnumerateDeviceExtensionProperties` 表里按扩展名识别 subgroup/fp16，而现代 Vulkan instance
  下这些扩展已核心化被过滤（`fsr_smoke.cpp:671-689` 既有实测记录），⟹ 本配置运行时恒落最低排列。
- **验收读数**：`just fsr-oracle` rc=0（3 设备 × 4 场景共 12 组 run1↔run2 经 `imgqa fsr-oracle`
  全 PASS；反向锚成立：A1 改 1 字节 FAIL、A0 改 `clearValueBits` FAIL、B 缺预算 FAIL 并点名
  「未声明预算」、B 显式零预算且数据相同 PASS、A0 policy 两跑 PASS、B policy 两跑文件本身确定性
  PASS 但比较器按设计 FAIL）；`just build` 后 `nm -C` 交付库零 oracle 符号；`just gates` 六步全绿；
  `just fsr-smoke` PASS（VVL 1 已知 destroy 提示）；`just test` 2601 用例 / 430027 断言两轮一致；
  `imgqa selftest` 1861/1861/1861（新增 `checkOracleAll` 14 条断言）。
- **残留与更正**：① 阶段 2 实测证实本配置下 LUT/fp16 排列表当前运行时不可达（三设备均
  `useLut=false/fp16=false`），阶段 3 的 oracle 硬判据以最低排列为准；LUT/fp16 排列列 scope cut
  （接回触发条件 = 修 vendor 能力探测或换能暴露扩展的 instance/驱动，再用 `just fsr-oracle` 采
  对应清单）。② 时域场景实测两跑也逐位一致，但 manifest 标 `nonBitExact=true`，按设计不作硬门槛。
  ③ 交付路径未改 kdx shared 图 usage（夹具自建 shared 图在 oracle 变体带 `TRANSFER_SRC`）。

### 4.3 阶段 3：自家 Slang 逐 pass 移植（`upscale.fsr_own`）

**做什么**

1. 把 8 个 dispatch + clear/reset 移植为自家 Slang shader + 图内 pass（建议 shader 命名
   `upscale_*.comp.slang`，表/默认值活在一个数据模块里，不把常量散进 shader 字面量）：
   - prepare_inputs（depth/MV dilation、jitter/exposure 常数准备）
   - luma_pyramid / shading_change_pyramid / shading_change / prepare_reactivity /
     luma_instability
   - accumulate / accumulate_sharpen（含时域累积与 RCAS）
   - clear/reset 路径（首帧 / history 失效）
2. 内部资源按阶段 0 契约入图：需要跨 pass 依赖的成图属 RT（含 history/多 mip）；ping-pong
   按现役图范式用 history + 帧末 commit（或补最小 parity 语义，二者择一并在实施时记录裁决）；
   内部常量 LUT/默认 1×1 可留模块侧私有。默认值/精确到 bit 的口径以 `docs/FSR输入契约.md` 与
   vendor 默认值为真相源（sharpness 0.2、enableSharpening true、preExposure clamp、
   motionVectorScale (1,1)、jitter = contentShiftPx 等）。
3. 先接现役 permutation：HDR + 低分辨率 MV + 无 jitter cancellation + 标准深度 + sharpen。
   阶段 2 实测更正：本配置在 Vulkan 上恒选不到 LUT/fp16 排列（vendor `GetDeviceCapabilitiesVK`
   在现代 instance 下按扩展名探测已核心化扩展恒落最低配，`fsr_smoke.cpp:671-689`；三设备
   manifest 也均 `useLut=false/fp16=false`）⟹ 阶段 3 的 oracle 硬判据 = 该最低排列；原设想的
   「STRIX 走 LUT / NVIDIA 走非 LUT」被实测否证，LUT/fp16 排列列 scope cut（接回触发条件 =
   改 vendor 能力探测或换能暴露扩展的 instance/驱动，再用 `just fsr-oracle` 采表）。
4. 逐 pass 对齐 oracle：每接一个 pass 就与阶段 2 dump 对拍；全部接完后静态档与 vendor 最终输出
   对齐。若 shader 编译重排导致最终输出不能逐位，必须记录逐像素最大差/差异形态与原因，**不许
   直接把判据改成"看起来像"**。
5. 切换目录 `upscale.fsr_own`，保留 `upscale.fsr_vendor` 到全部验收过了再删；随后删
   `third_party/fsr` target、blob 生成器、`just fsr-blobs`/`fsr-check`，把契约探针迁为自家 shader
   的测试（`just fsr-smoke` 入口可保留/更名但判据一条不少），grep 清理交付路径 vendor 符号/前缀
   （派生文件保留 AMD 版权许可声明，不保留 vendor API 命名）。
6. Scope cut 明确写出：非现役排列（HDR off / display-res MV / jitter cancellation / depth
   inverted/infinite / auto exposure / 240fps debug view）、generate_reactive、帧生成不移植；
   每条给接回触发条件。

**验收**

- 逐 pass oracle 通过；纯空间固定场景最终输出与 vendor 逐位相同（或按上述记录形式收敛并
  单独签收）；默认时域+抖动档 smoke errors=0、VVL 零报错。
- `aa=off`/`aa=taa` 逐位不变；AO 施加点/AO 净变暗比值、SSR 组合、`render_scale`、resize 全套
  沿用阶段 1 判据；`just gates` 全绿；`just regress` 静态/时域臂按既有标定口径通过。
- `third_party/fsr` 不再进入交付构建；`just fsr-smoke` 契约探针全部由自家实现执行且仍能
  变异验红（改名/改声明/改一个口径会使对应探针 FAIL）。

### 4.4 阶段 4：TAA 从 FSR 拆出（探索 + 裁决）

**做什么**

1. 契约：`temporal_aa` 角色按 §3.1 定义（同分辨率、own temporal history、needs velocity/depth）；
   在目录里与 `aa.taa` 并存，`aa` 配置键的阶段 4 迁移方案在此阶段末裁决（先保证旧键行为不变）。
2. 算法拆分：把自家 upscaler 的时域部分与空间重建分开——先验证能否用**同分辨率（downscale
   factor = 1）的时域累积/重投影/反应性/亮度不稳定** + 同分辨率空间 resolve 构成 TAA；**直接拿
   1:1 的 FSR upscaler 路径交差不算数**（`phase14_plan.md` 已实测 1:1 不是 FSR 设计点、边缘能量
   不如不接）。若原 accumulate 的时空耦合无法无损拆开，就在自家 shader 里加 temporal-only
   resolve 变体，复用同一套输入/历史/失效数学，不另造第四套重投影。
3. 判据：用 `phase14_plan.md` §14.9 的判据迁移口径做 A/B（旧 TAA 阈值是 EMA 闭式，不能直接套
   到非 EMA 时域滤波上）；至少包含静止抖动稳定、运动中闭嘴/不糊、鬼影/脱离，以及在现役
   `aa=taa` 配置下的截图对照。
4. 结构护栏：时域 upscale（`ownsTemporalHistory=true`）与 `temporal_aa` 同开 = plan 期拒绝；
   纯空间 upscale 在 `temporal_aa` 之后是合法组合；补单测覆盖正反两半。
5. 裁决点：若新型 TAA 在判据上优于旧 `taa.frag.slang`，切为 `aa=taa` 的新实现（旧实现保留到
   切换验收后，或留作可选实现）；若不优于，保留旧实现、记录失败读数与重开条件，不硬推。

**验收**

- 新增实现与旧 TAA 的 A/B 读数入 `docs/近期实测数据.md`（不改旧锚）；配置无关的
  `aa=off`/`aa=fsr_own` 路径逐位不变；双重时域组合有拒绝用例；`just gates` 全绿。

### 4.5 阶段 5：运行期旋钮 + 重启债-103

**做什么**

- 把 vendor 遗留的 5 个 configure key 语义落成自家 run-time CB 字段：
  `fVelocityFactor`、`fReactivenessScale`、`fShadingChangeScale`、
  `fAccumulationAddedPerFrame`、`fMinDisocclusionAccumulation`；接进 runtime.lua 嵌套块
  （`aa`/`fsr` 或新 `upscale` 块，键名阶段 4 一并定）、启动解析 fail-fast、`/state` 可读，
  默认值严格等于移植基线（不改默认，不先调参）。
- 按债-103 前置①把想调的编译期常量搬进 CB 尾部（运行期改一帧生效，不再 27s 重生成）。
- 记录旋钮解析/默认/`/state` 单测；债-103 的 GT/时域 loss/留出集研究自身照旧走其独立任务，
  本计划不夹带调参结论。

**验收**

- `/state` 能读出 5 个旋钮的申报值 = 生效值；缺键/默认与移植前逐位一致；`just gates` 全绿；
  债-103 行里补"前置①已就绪"指针。

---

## 5. 风险、红线与 scope cut

- **许可证**：vendor 是文件头 MIT 式授权；派生 shader/代码保留 AMD 版权+许可声明，并在
  `docs/FSR输入契约.md` 或本计划记录来源 commit；删除 vendor target 后确保没有厂商名/前缀
  作为我们的公开 API 名（`kdx-copy-homework` 收尾自检）。
- **时域历史/ping-pong/reset**：最易与原实现差一帧/差一个资源。oracle 主判据只用纯空间
  `reset` 逐位；时域档走契约探针+图像级回归（`frameTimeDelta` 墙钟导致其本来不逐位，债-88/196
  已有同形记录）。
- **输出 extent**：`upscale_out` 是上屏分辨率，`render_scale != 1` 必须走新 extent 档；别用
  "默认 render_scale=1 所以没事"糊过去。
- **布局/屏障**：图属附件只由图发；黑盒内部私有资源可自有同步，但输出→tonemap 的执行依赖必须
  由图屏障覆盖（旧手工 barrier 删除后由 `upscale_out` 的 storageImageWrite→tonemap sampleRead 边
  自然产生，验收要确认 VVL 与像素都对）。
- **descriptor heap**：vendor/黑盒 classic bind 会切回旧模式；节点体返回后统一重绑，不能只在
  下一次 mesh draw 前补救（后续还有 imgui 等 pass）。
- **ao_apply / 链头**：色输入必须是链头（含 `ao_applied`/water/vfx/bloom），FSR 在它们之后、
  tonemap 之前；AO 在时域之前这条不变量不能因拆节点破坏。
- **排列与设备差异**：阶段 2 实测三设备（AMD RADV、NVIDIA、Intel）在当前 Vulkan instance 下
  都是同一最低排列（非 LUT、非 fp16）；oracle 按设备各采一份 A1 逐位基线，跨设备不假设逐位相同。
  LUT/fp16 排列当前不可达（scope cut，接回触发条件见 §4.2 残留），不要再按「STRIX 走 LUT」设判据。
- **scope cut 一览**（有接回触发条件，不写成架构约束）：非现役 FSR 排列、debug_view、
  generate_reactive、帧生成、DLSS 具体实现、全量 GT/调参扫描。

---

## 6. 工作量估算（按 2026-12-29 实测吞吐校准）

> 基准：2026-12-29 一天落库约 8 个完整功能阶段（Hi-Z / GTAO / SSGI / DI 0–3 / SSGI4，约
> +13.9k 行含测试文档）。以下按该节奏折合并留门禁/回归缓冲。

| 阶段 | 估算 | 备注 |
|---|---|---|
| 阶段 1：可替换契约 + vendor 黑盒节点（级别 1） | 0.5 天内 | 图侧机制已齐，主要是契约/plan/附件/extent/退役特例/测试改引用 |
| 阶段 2：逐 pass oracle 钩子 | 0.5 天 | 开发期 dump + 固定场景；可临时用 2A 拆分替代 |
| 阶段 3：自家 Slang 逐 pass 移植 + 清 vendor | 1.5–3 天 | 现役 8 pass + clear，逐 pass 对拍；ping-pong 是主要不确定性 |
| 阶段 4：TAA 从 FSR 拆出（探索+裁决） | 1–2 天 | 含 A/B 判据与失败退出路径 |
| 阶段 5：运行期旋钮 + 债-103 入口 | 0.5 天 | 只接可调入口，不做调参研究 |
| **合计** | **约 4–6 天** | 核心"纳入自身"（阶段 1–3 + 5）约 3–4.5 天；TAA 拆分另计 1–2 天 |

---

## 7. 完成形态与重开条件

- 本计划属**架构级重构**：阶段 1–5 收口后不删文档，改名 `<主题>_规范.md` 并收敛为"可替换
  上采样/TAA 节点契约 + 图边界 + oracle/验收规范"，流水账移走或删除（按 `kdx-doc-placement`
  §计划文档生命周期）。
- 收口时台账必记**重开时机**：出现新上采样实现（DLSS/其他黑盒）需要接目录；债-103 调参需要
  新增运行期常量；TAA 拆分未采用时，一旦新时域判据或新算法出现可重开阶段 4。
