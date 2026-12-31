# FSR 纳入自身与可替换上采样/TAA 节点计划

> **状态：已结案（2026-12-31）。阶段 1–3 验收通过（自家 8 pass 默认接管 `aa.fsr`；阶段 3 用户
> 肉眼签收，时域 B 档差异随验收签收）；阶段 4 无限期延期（用户 2026-12-31：自家 TAA 与 FSR
> 对比无区别，TAA 保留作尺子兜底不删）；阶段 5 已交付 5 旋钮 `fsr.tunables` 表 + 热重载 +
> `/state.fsr.tunables`。原「编译期常量逐个搬 CB/暴露手配键」经用户 2026-12-31 裁决取消，改为
> 参数表/训练自动调出，移交 `docs/上采样可微训练_plan.md`。A–M 已入库 + 小步 L fp16 部署排列
> 对拍已测；vendor 树保留不删；后续项（fp16 生产接线/反向入图/GT/训练）见 §7。本计划不再新增
> 实施待办；重开条件见 §7。**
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
  历史语义先逐位/逐 pass 对齐。**vendor 树不删（用户 2026-12-30 裁决：之后 frame generation
  还要用它）**：阶段 3 只切换默认实现并清理自家 upscale 对 vendor 的依赖，`third_party/fsr`
  target/blob 生成/`fsr-blobs`/`fsr-check`/P15 缝保留，供 frame generation 与对照复用。
- **可微/可导上采样 Slang，反向传播最终入图（2026-12-30 用户补充）**：**最终目的 = 无论
  upscale 还是 frame generation，全部参数都通过训练微调**；可微渲染图（前向+反向节点体系）
  是训练基础设施。因此移植出的 Slang 连续数学写成可微（`[Differentiable]`）函数并提供可编译
  反向入口，**梯度 pass 最终必须进渲染图**（不能永久留在图外/离线工具）；所有可训练参数须
  是数据/CB/参数缓冲而非编译期字面量。阶段 3 先交付前向图内 8 pass + 可微函数与离线梯度验收；
  反向 pass 入图（梯度附件/资源契约、反向节点、参数梯度缓冲与回写、执行顺序与屏障）属明确
  后续项，详见 §4.3「可微/反向通路」。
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
| 现役 FSR 配置：HDR 开、无 AUTO_EXPOSURE、无 JITTER_CANCELLATION、非 inverted/非 infinite；sharpen 开（`kFsrSharpness = 0.2`）；`temporal`/`jitter` 默认 true；**实际排列（2026-12-30 阶段 3 更正；阶段 2 记录有 bug，见 §4.2）**：三设备均 `shaderFloat16=true` → `_16bit` 排列；AMD 9950X 核显 subgroup 32/64 → `useLut=true`（重投影 Lanczos2 查表），NVIDIA 32/32、Intel 16/32 → 非 LUT（sin 闭式） | `kdx/gfx/fsr_upscaler_impl.cppm`；`kdx/base/runtime_config.cppm`；vendor `ffx_fsr3upscaler.cpp:455-515`；`third_party/fsr/vendor/src/backends/vk/ffx_vk.cpp:2092-2160`；`docs/FSR纳入自身_plan.md` §4.2 |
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
  只写一份（`smoke/fsr_oracle.cpp` + `oracle_format.h` + `oracle_manifest.h`）。**vendor 树保留
  （2026-12-30 用户裁决：frame generation 后续复用）⟹ P15 观测缝保留在 oracle 变体里**，交付库
  仍零钩子符号；将来若退役 vendor 再按 `PATCHES.md` P15 一次性清理，交付代码不留 oracle 名字。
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
- **本机三设备排列表（2026-12-30 阶段 3 更正；阶段 2 原记录错误）**：AMD Ryzen 9 9950X
  （RADV `RAPHAEL_MENDOCINO`）、NVIDIA GeForce RTX 5090、Intel Arc Pro B50（BMG G21）。
  **原记录错误根因**：oracle 的 `probeCaps` 在 `ffxFsr3UpscalerContextCreate` 之前调用，此时
  vendor `BackendContext_VK` 还没执行 `CreateBackendContextVK`（扩展表尚未枚举，`numDeviceExtensions=0`）
  ⟹ 三设备都被记成 `wave=32/32、useLut=false、fp16=false`。真实情况（`vulkaninfo` + 厂商代码
  + manifest `LANCZOS_LUT` 绑定差异互证）：三设备物理扩展表都含 `VK_EXT_subgroup_size_control`
  与 `VK_KHR_shader_float16_int8` 且 `shaderFloat16=true`；vendor `GetDeviceCapabilitiesVK` 在
  context 创建后读到的是：
  - AMD：subgroup 32/64 → `useLut=true`；fp16 → `_16bit` 排列（且 `LANCZOS_LUT` 出现在
    `accumulate_sharpen` srv 绑定）；
  - NVIDIA：32/32 → `useLut=false`；fp16 → `_16bit` 排列；
  - Intel：16/32 → `useLut=false`；fp16 → `_16bit` 排列。
  共同点 = `hdr=true, lowResMotionVectors=true, jitterCancellation=false, depthInverted=false,
  depthInfinite=false, sharpen=true, rawContextFlags=257, maxShaderModel=0`。**注**：`FFX_HALF=1`
  只把部分路径降 fp16，主体 `FfxFloat32` 仍 fp32，RCAS 恒 fp32。**小步 L 对账更正**：运行期
  实际只有 `accumulate_sharpen` 的 `ReprojectHistoryColor/HistorySample16` 真用 half；SPD 的
  half 分支在 GLSL 实例化里是空存根且访问器忽略 is16bit，`luma_instability` 同（详见小步 L）。
  阶段 3 须修 oracle caps 快照时机并重采元数据。
- **验收读数**：`just fsr-oracle` rc=0（3 设备 × 4 场景共 12 组 run1↔run2 经 `imgqa fsr-oracle`
  全 PASS；反向锚成立：A1 改 1 字节 FAIL、A0 改 `clearValueBits` FAIL、B 缺预算 FAIL 并点名
  「未声明预算」、B 显式零预算且数据相同 PASS、A0 policy 两跑 PASS、B policy 两跑文件本身确定性
  PASS 但比较器按设计 FAIL）；`just build` 后 `nm -C` 交付库零 oracle 符号；`just gates` 六步全绿；
  `just fsr-smoke` PASS（VVL 1 已知 destroy 提示）；`just test` 2601 用例 / 430027 断言两轮一致；
  `imgqa selftest` 1861/1861/1861（新增 `checkOracleAll` 14 条断言）。
- **残留与更正**：① ~~阶段 2 实测三设备均最低排列、LUT/fp16 不可达~~ **已推翻（2026-12-30 阶段 3
  更正）**：根因 = oracle `probeCaps` 调用时机早于 `CreateBackendContextVK`，记录的 permutation
  元数据全错；实际三设备都跑 `_16bit` 排列、AMD 跑 LUT（`useLut=true`）、NVIDIA/Intel 非 LUT。
  阶段 3 第一小步 = 修 `probeCaps`（放 context 创建之后）/重采 manifest 真元数据；另按用户裁决
  加 dev-only 能力覆盖采「fp32 非 LUT」参考表供自家 fp32 解析实现做 A1 逐 pass 对拍。
  ② 时域场景实测两跑也逐位一致，但 manifest 标 `nonBitExact=true`，按设计不作硬门槛。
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
   **2026-12-30 用户裁决 = 给图模型补最小 parity 语义**（8 个图 pass 节点保持，pass 支持按帧
   相位两套绑定/两条 barrier 计划；不用双变体空转孪生、不用 history+commit）；内部常量 LUT/
   默认 1×1 可留模块侧私有。默认值/精确到 bit 的口径以 `docs/FSR输入契约.md` 与 vendor 默认值
   为真相源（sharpness 0.2、enableSharpening true、preExposure clamp、motionVectorScale (1,1)、
   jitter = contentShiftPx 等）。
3. 先接现役 permutation：HDR + 低分辨率 MV + 无 jitter cancellation + 标准深度 + sharpen。
   **2026-12-30 用户裁决 = 阶段 3 自家实现用 fp32 + 解析闭式（面向训练，可微友好）**：逐 pass
   对拍用 dev-only 能力覆盖采「vendor fp32 非 LUT」参考做 A1；与 vendor 实际设备输出
   （三设备 fp16、AMD LUT）的差异按 B 档显式预算记录并单独签收（LUT 是更粗的查表近似、fp16 是
   局部降精度，换成 fp32 解析属已知替换）。**最后对拍后再另做自家 fp32 vs 自家 fp16 对拍：
   fp32 用于训练，fp16 用于部署**（本阶段先不实现 fp16 部署排列，留后续）。
4. 逐 pass 对齐 oracle：每接一个 pass 就与阶段 2 dump 对拍；全部接完后静态档与 vendor 最终输出
   对齐。若 shader 编译重排导致最终输出不能逐位，必须记录逐像素最大差/差异形态与原因，**不许
   直接把判据改成"看起来像"**。
5. 切换默认实现：全部验收过了后自家 upscale 接管 `aa.fsr`（目录/id 拆分留阶段 4），
   **不删 `third_party/fsr`**（用户 2026-12-30 裁决：frame generation 后续还要用 vendor FSR）：
   vendor target/blob 生成器/`just fsr-blobs`/`fsr-check`/`just fsr-oracle`/P15 缝全部保留作
   frame generation 复用与对照；契约探针迁/补为自家 shader 的测试（`just fsr-smoke` 判据一条
   不少；vendor `fsr-smoke` 可并存作对照）；派生文件保留 AMD 版权许可声明，不把 vendor API
   前缀当自家公开 API 名。
6. Scope cut 明确写出：非现役排列（HDR off / display-res MV / jitter cancellation / depth
   inverted/infinite / auto exposure / 240fps debug view）、generate_reactive、帧生成不移植；
   每条给接回触发条件。**fp16 部署排列不属永久 scope cut**——按用户 2026-12-30 裁决留在本阶段
   对拍后做「自家 fp32 vs 自家 fp16」对拍（fp32 训练 / fp16 部署）；LUT 查表路径可后续按需接回
   （接回触发 = 需要与 AMD LUT 路径逐位或性能对照）。

**验收**

- 逐 pass oracle 通过；纯空间固定场景最终输出与 vendor 逐位相同（或按上述记录形式收敛并
  单独签收）；默认时域+抖动档 smoke errors=0、VVL 零报错。
- `aa=off`/`aa=taa` 逐位不变；AO 施加点/AO 净变暗比值、SSR 组合、`render_scale`、resize 全套
  沿用阶段 1 判据；`just gates` 全绿；`just regress` 静态/时域臂按既有标定口径通过。
- 自家默认 upscale 路径不依赖 vendor shader/pass；`third_party/fsr` 按 2026-12-30 裁决**保留**
  （frame generation 复用 + 对照），不要求从交付构建移除；`just fsr-smoke` 契约探针（自家实现
  口径）全部由自家实现执行且仍能变异验红（改名/改声明/改一个口径会使对应探针 FAIL）。

**可微/反向通路（2026-12-30 用户补充，阶段 3 目标口径与后续记账）**

- **最终目的（用户 2026-12-30 明确）**：不是只为调 5 个旋钮，而是**无论 upscale 还是 frame
  generation，全部参数都通过训练微调**。可微渲染图（前向+反向节点体系）是训练基础设施；本
  计划的移植、TAA 拆分、旋钮/常量数据化都服务于这个目的。推论：① 所有可训练参数（现有 5 个
  旋钮、编译期常量、表/LUT、权重）必须是数据/CB/参数缓冲而非编译期字面量，命名与布局按
  「参数组」组织以便挂梯度缓冲；② 梯度不仅要能对输入/历史求，也要能对**全部参数**求；
  ③ 跨帧历史（accumulation/luma history/ping-pong）意味着训练口径需考虑时序展开窗口/截断
  （BPTT 口径后续定），反向图必须能表达跨帧梯度依赖；④ frame generation 同样走可微路线。
- **本阶段目标 = 全面的可微/可导 upscaler Slang**。阶段 3 的 8 个自家 pass 的连续数学均以
  Slang `[Differentiable]` 函数书写（已验证本仓 pin 的 Slang 2026.16 在本仓 `SLANG_FLAGS` 下
  能把 `[Differentiable]` + `bwd_diff` 的 compute shader 编成 SPIR-V）；非可微点（折点/量化/
  sign/round/原子等）逐个显式标注处理口径（保留前向表达或光滑/直通代理；后者按 A1→B 显式
  降档并记预算与理由）。
- **前向数值策略（默认）**：尽量保 A1——本就是平滑函数的（多项式、exp、pow、sin）原式不改，
  只加可微性；确实不可导且不能保前向的才换光滑代理，按 A1→B 显式降档并填写预算与理由
  （§4.2 三档规则不变）。前向两档 oracle 不覆盖梯度：梯度另用有限差分/解析对照验，不占
  A0/A1/B 档。
- **反向传播最终必须入图（用户明确裁决）**：本仓渲染图目标是前向+反向可微节点体系，所以
  梯度/反向 pass 不得长期停留在图外或离线夹具。阶段 3 的顺序 = 先交付「前向 8 pass 进图 +
  可微函数 + 可编译反向入口（dev-only/离线）」并用有限差分/解析对账梯度；**反向入图单列为
  后续项**（不塞进阶段 3 验收，避免与移植混批）：待办 = 梯度附件/梯度资源契约、反向 pass 图
  节点与角色、参数梯度缓冲与回写/优化器入口、图调度中前向/反向执行顺序与屏障、跨帧历史反向
  窗口、可微节点的目录/能力位。阶段 4/5 不得把它从账上抹掉；阶段 5 旋钮之后按独立任务/计划
  接上（打通可微梯度通路后 `docs/还债总账.md` 债-102 前半按原文失效）。

**阶段 3 实施记录（小步推进，2026-12-30 起）**

- **切片 1 骨架（常量/数据 + dev-only dump，已完成，未接线）**：新 `kdx/base/upscale_types.cppm` /
  `upscale_params.cppm`（+ `_impl`）/ `upscale_tables.cppm`：vendor 标量/SPD/RCAS/LUT/dispatch/
  相位公式、23 资源表、8 pass 绑定表、15 条 clear/discard/reset 动作表；黄金单测
  `tests/test_upscale_params.cppm` 对 stage 2 manifest 逐位（后随小步 A 切到 fp32 非 LUT 参考）；
  dev-only `tools/fsr_own_dump/` 产出同 schema manifest/raw（占位内容 `tier=UNVERIFIED`，不伪造
  A1/B）；`imgqa fsr-oracle --structure-only` 对 A0 结构面 + 反向锚。生产默认仍走 vendor `aa.fsr`。
- **小步 A：oracle 元数据 bug 修复 + fp32 非 LUT 参考表（已完成）**：`fsr_oracle.cpp` 的 caps
  快照移到 `ffxFsr3UpscalerContextCreate` 之后（并加 `useLut ↔ LANCZOS_LUT` 绑定一致性自检）；
  P15 加 dev-only `ffxRglOracleSetCapabilityOverride`（仅 oracle 变体编译，交付库零符号）+
  `--caps fp32-nonlut`；`just fsr-oracle` 重采得真实排列（AMD LUT+fp16，NVIDIA/Intel 非 LUT+fp16）；
  新 `just fsr-oracle-fp32` 采三设备 fp32 非 LUT 参考表到 `build/fsr_oracle_fp32/`（12 组
  run1↔run2 PASS）；自家 `upscale_tables` 的 `accumulate_sharpen` 改非 LUT 7 绑定，A0 对拍基准
  切到 fp32 非 LUT 参考表（三份全 PASS + 反向锚 5/5）。**2026-12-30 小步 G 重采**：dev-only
  `fsr_oracle.cpp` 在帧循环前归一化清 0 单 mip aliasable 内部资源（`FFX_GPU_JOB_DISCARD` 在
  Vulkan 后端 no-op，Intel `spatial_static` 未写区域曾带入驱动旧内存 `0x80`）；`just
  fsr-oracle-fp32` 重采参考表，Intel 仅 `NewLocks` 与下游 `accumulate_sharpen/InternalUpscaled2`
  sha 变、结构节全等。观察：默认 fp16/LUT vs fp32 非 LUT 参考
  在三个纯空间单帧场景 0/53 附件有字节差、`temporal_smoke` 各 3/39 附件有差（后续 B 档预算锚点）。
- **小步 B：图模型最小 parity 语义（已完成）**：`RgUsage::storageImageReadWrite`（eGeneral /
  AllGraphics|ComputeShader / ShaderRead|ShaderWrite；`isReadUsage`/`isWriteUsage` 均真；仅
  compute/graphics 输出侧，inputs 不放开；Lua 词表 13/13）；`planBarrier` 的 sameLayoutRead
  限定双方 `!isWriteUsage`（连续 readwrite 必产 barrier）；新增
  `tests/test_render_graph_readwrite_usage.cppm`（7 用例/71 断言 + 6 条变异验证）。8 个逻辑
  pass 保持，不引入 parity 字段/双变体空转/帧末 commit。下一步：自家 8 pass 图内骨架接线 +
  占位 shader，再进前 4 pass 数学。
- **小步 C：自家 8 pass 图内骨架 + 占位 Slang shader（已完成，未接线生产）**：新
  `kdx/shaders/upscale_params.slang`（8 个 push 常量结构 ≤128B）+ 8 个
  `upscale_*.comp.slang`（按 `upscale_tables` fp32 非 LUT 绑定槽位/名字/线程组钉死；占位 kernel
  被 DCE 成极简 SPV，绑定/常量契约以源码+反射生成物定稿）；`compute_bindings_generated` /
  `compute_push_types_generated` / `compute_access.json` / `reflection_manifest` 入库。
  `kdx/scene/render_graph_feature_compiler_plans_upscale_own.cppm`：`planUpscaleOwn` 声明 23 附件
  （8 枚 history=4 对 ping-pong 槽；6 个 aliasable 暂按独立附件；SPD_MIPS 静态 8 mip 链；上屏
  分辨率附件走 swapchain extent）+ 8 个 bodyOwned compute pass（3 组 ping-pong 用
  `storageImageReadWrite` union 覆盖双相位；LUMA/RCAS 相位 union 覆盖；clear/discard/reset 裁决
  = 由节点体 owning pass dispatch 前发 clear 命令，discard 无 GPU 命令），离线测试
  `tests/test_upscale_own_graph.cppm` 5 组（plan 形状/barrier/shader 契约/幂等与拒绝面+3 条反向
  锚/现役 `planUpscale` 回归）；同步 `upscale_tables` 3 个 pass 线程组修正、新增
  `r16_snorm`/`r16_sfloat` 格式及三处挂号、`kdxglm` 补 `uvec4`。测试 2619 例 / 431653 断言两轮
  一致；`reflect`/`build`/`checks --strict`/`gates`/`fsr-smoke` 全绿。生产默认仍 vendor `aa.fsr`；
  8 个节点体/真实数学/清除录制/dev 开关留下一步。
- **小步 D：自家 8 节点体 + clear/reset 录制 + dev 开关（已完成）**：新
  `kdx/frame/upscale_own*.cppm`（运行时状态机/槽表与绑定解析/16 个奇偶 shader object/8 节点体
  登记/清命令与自屏障）、`kdx/base/upscale_actions.cppm`（15 动作→逐 pass 清值决策纯逻辑）、
  `kdx/scene/render_graph_upscale_own.cppm`（23 附件共享规格工厂）；`KDX_FSR_OWN=1` 临时 dev
  开关选 `planUpscaleOwn` + 自家节点体（注释写自有接管默认后移除；vendor 保留不删）。**clear
  承载更正**：accumulation_1/2 的首帧/reset 清从 `prepare_inputs` 移到 `prepare_reactivity` 前
  （图 barrier 首次把这两槽带到 GENERAL 是在该 pass，提前清会被旧布局 barrier 作废）；其余同
  C 裁决。整数格式 clear 走 uint32 位模式；GENERAL 布局直接 clear + transfer→compute 自屏障。
  实跑（RTX 5090 headless，VVL 开）：`KDX_FSR_OWN=1` 下 `--aa fsr --sync --frames 6` 同步
  hazard 0 条/errors=0；`--aa fsr --fsr-temporal --frames 6 --gbuf 0` PASS（占位 shader 不写
  `upscale_out` ⟹ 纯 `--aa fsr` 画面全黑属预期）；默认路径（无开关）`just smoke`/`just
  fsr-smoke` 逐字不变。测试 2624 例 / 432192 断言两轮一致；`gates` 六步全绿。
- **小步 E：自家 GPU oracle 夹具 + pass 1 `upscale_prepare_inputs`（已完成）**：
  · 夹具 `tools/fsr_own_oracle/`（dev-only、`EXCLUDE_FROM_ALL`，不链 vendor）：用自家 8 个 SPV +
    `upscale_types/params/tables/actions` 的常量/清值/相位/push 跑 8 pass，输入/场景/参数与 vendor
    oracle 同字节，按 `fsr-oracle-v1` 同 schema 写 manifest + KDXRAW01 raw（`run1`/`run2` 逐字节
    自检）；未实现内容层标 `UNVERIFIED`。
  · 量具扩展：`imgqa fsr-oracle` 遇 `UNVERIFIED` 显式 `SKIP` 且不计 PASS；没有已验证层整体 FAIL；
    既有 A0/A1/B 判据不变；`imgqa selftest` 新增 3 条 UNVERIFIED 反向断言（1866）。
  · 编排 `just fsr-own-oracle-gpu`（`tools/fsr_own_gpu_check.py`，stdlib-only）：采集 + 两跑逐字节
    + 对 `build/fsr_oracle_fp32` 同设备/同场景 imgqa 对拍 + 反向锚（A1 改 1 字节 FAIL、A0
    clear-state 改 1 字节 FAIL、全 UNVERIFIED 整体 FAIL、单个 UNVERIFIED 改字节仍 SKIP）。
  · `upscale_prepare_inputs.comp.slang` 按 vendor `PrepareInputs` 当前排列移植（`upscale_common.slang`
    共享纯数学/具名常量，AMD 版权许可声明保留；9 邻域深度极值、低分辨率 MV dilation、米制钳位 +
    4K 速度阈值 + 原子 min 位模式回写重建前帧最近深度、最远深度、当前亮度）；连续数学按可加
    `[Differentiable]` 拆分，本步不写可微注解/反向入口。
  · 对拍读数（3 设备 × 3 场景 = 9 组，`just fsr-own-oracle-gpu` rc=0）：`prepare_inputs` 5 枚 A1
    全部 `cells=0 ulp=0 abs=0` **逐位相等**；24 枚 clear-state A0 逐字节相等；其余 7 pass 内容
    21 枚 SKIP（UNVERIFIED）；夹具 VVL 0/0、两跑逐字节一致；反向锚 4/4。引擎 `KDX_FSR_OWN=1`
    `--aa fsr --fsr-temporal --frames 6 --gbuf 0` PASS、`--sync --frames 6 --gbuf 0` hazard 0；
    默认路径 `just smoke`/`just fsr-smoke` 不变；`just gates` 六步全绿（2624 例/432192 断言两轮
    一致）。`just fsr-own-oracle`（零设备 A0）与 `just fsr-oracle`（vendor，A1/B 判据未改）rc=0。
- **小步 F：`luma_pyramid` + `shading_change_pyramid`（已完成）**：
  · `upscale_common.slang` 补 SPD 归约/自动曝光/ffx_spd 位域重映射（对 0..255 全等）；
    `upscale_luma_pyramid.comp.slang` 移植 vendor `luma_pyramid.h` + `spd/ffx_spd.h`
    （FFX_HALF=0 非 LDS 路径：`QuadReadAcross*` 归约 + groupshared 中间量、全局 atomicAdd 旧值
    判定末组继续 mip6..11、`SpdStore` 写 farthestDepthMip1/mip5/末 mip `frameInfo`）；
    `upscale_shading_change_pyramid.comp.slang` 移植 `shading_change_pyramid.h`（SortSet 比较
    交换网络、最小比例差、上下帧 luma 双线性 + 重投影、SPD mip0..5 写）。`spdMip5`/`spdAtomicCount`
    用 `globallycoherent`；push/binding 契约未变（生成物仅 manifest SHA 变）。
  · 夹具 tier 按 vendor policy 诚实分档：`luma_pyramid` 的 `SpdAtomicCounter`/`FrameInfo`/
    `SpdMips` 与 `shading_change_pyramid` 全部为离散/A0 资源（另 `FarthestDepthMip1` 为 A1）；
    反向锚增至 6/6。
  · 对拍（3 设备 × 3 场景 = 9 组，`just fsr-own-oracle-gpu` rc=0）：新增层全逐位
    `cells=0 ulp=0 abs=0`，`verified=43 skipped=10`，夹具 VVL 0/0、两跑逐字节一致。
  · **观察（后续需补多帧参考）**：现有 3 个参考场景都是首帧 reset（`previousFrameRenderSize=0`
    ⟹ `IsUvInside(NaN)=false` ⟹ `ComputeDiff=0`），故 `shading_change_pyramid` 参考内容全零，
    本次只验证零路径；非零路径（多帧/非 reset）需后续用 `temporal_smoke` 两帧参考或补多帧场景
    纳入 A1。`gates` 六步全绿（2624 例/432192 断言两轮一致），`fsr-smoke`/`fsr-own-oracle`/
    `fsr-oracle`/默认 smoke/`KDX_FSR_OWN=1` temporal & sync headless 全部保持 PASS。
- **小步 G：多帧场景 + `shading_change` / `prepare_reactivity` / `luma_instability`（已完成）**：
  · 三 pass 按 vendor 源（`shading_change.h` / `prepare_reactivity.h` / `luma_instability.h`）移植
    fp32 解析数学：`shading_change` 半分辨率 SPD mip0..2 取最大并缩放；`prepare_reactivity` 9 个
    函数全量（disocclusion/深度与速度阈值/反应性掩膜膨胀/薄特征 9 邻域 4 拒绝掩膜/累积量化门/
    shadingChange 采样 + NewLocks 写高分辨率坐标）；`luma_instability` 重投影/4 通道掩膜/累积
    门/4 帧历史相似度与移位。共享数学/常量补进 `upscale_common.slang`；`upscale_params.slang`
    的 `UpscalePrepareReactivityPush` 增 `int2 upscaleSize`（76B），生成物已 `reflect` 更新。
  · 骨架最小补齐（sampler 绑定契约）：3 个 pass 需要 linear clamp sampler；引擎节点体领取
    `sampler.upscaleOwnClamp`（Linear/Linear/Linear + CLAMP_TO_EDGE、anisotropy=false、
    maxLod=LOD_CLAMP_NONE），绑定解析跳过 sampler 行并单列 `buildSamplerEntries`，`makeMappedCompute`
    走 resource+sampler 混合重载；夹具同参建 sampler。`upscale_actions` 导出
    `upscaleActionTriggeredForFrame`（清值决策/manifest 同源）。
  · 夹具新增 2 帧 `temporal_smoke`（同 vendor `InputMode::Temporal`：frame0 reset、frame1 非 reset、
    同 jitter、dump frame1 奇相位）；`run1↔run2` 逐字节，夹具 VVL 0/0。因参考 manifest 标
    `nonBitExact=true`，不改 `imgqa fsr-oracle` 语义（A1 只报 INFO），在
    `tools/fsr_own_gpu_check.py` 另做**严格逐字节诊断**并加反向锚：三设备 35/35 已验证层逐字节
    相等；`shading_change_pyramid` 非零路径已闭环（F 的观察消解）。
  · 对拍：`just fsr-own-oracle-gpu` rc=0（3 设备 × 4 场景 = 12 组 imgqa PASS + temporal 严格
    35/35×3 + 反向锚 10/10）。空间 9 组新增层全 A1 逐位（`shading_change` 1、`prepare_reactivity`
    3、`luma_instability` 2），`verified=49 skipped=4`（剩 accumulate_sharpen/rcas/final 占位）。
  · 参考基线修复（dev-only `third_party/fsr/smoke/fsr_oracle.cpp`，vendor 交付库/头未动）：
    `FFX_GPU_JOB_DISCARD` 在 Vulkan 后端是 no-op，Intel `spatial_static` 的 `NewLocks` 未写区域
    带入驱动旧内存 `0x80`；夹具在帧循环前把单 mip aliasable 内部资源归一化清 0 并恢复布局，
    重采 `build/fsr_oracle_fp32`（Intel 仅 `NewLocks` 与下游 `accumulate_sharpen/InternalUpscaled2`
    sha 变，结构节全等）。
  · **残留观察**：`luma_instability` 的 `accumulation > 0.9` 内层分支在 2 帧 `temporal_smoke`
    上未触发（`DilatedReactiveMasks` alpha 最大 85/255），非零历史相似度分支只做了源码移植 +
    零路径逐位验证；后续需 ≥4 帧多帧参考场景做非零逐位验证（不属永久 scope cut）。
  · `gates` 六步全绿（2624 例 / 432233 断言两轮一致），`fsr-smoke`/`fsr-own-oracle`/`fsr-oracle`/
    默认 smoke/`KDX_FSR_OWN=1` temporal & sync headless 全 PASS。
- **小步 H：`accumulate_sharpen` + `rcas`（已完成，8 pass 全链齐）**：
  · `upscale_common.slang` 补 YCoCg/Tonemap/InverseTonemap、Lanczos2 参考 sin 闭式与多项式近似、
    上采样权重、去振铃盒 RectificationBox、quad 重映射/近似倒数与具名常量（Lanczos 平均权重
    0.74/16、lock 阈值、bias、RCAS_LIMIT 等），连续数学在注释里标出哪些纯函数可加
    `[Differentiable]`。
  · `upscale_accumulate_sharpen.comp.slang` 按 `accumulate.h/upsample.h/reproject.h/sample.h` 当前
    排列完整移植（历史重投影 Lanczos2 + deringing、锁状态更新/衰减/预测出屏杀锁、基础累积权重、
    3×3 上采样与指数权重去振铃盒、HistoryRectify、HDR YCoCg 混合、写 internal upscaled/清 newLocks）；
    新增 sampler binding 9 `g_linearClampSampler`（srv7+uav2+sampler1）。
  · `upscale_rcas.comp.slang` 按 `rcas.h` + `fsr1/ffx_fsr1.h` fp32 `FsrRcasF`（DENOISE=1）移植
    （64×1×1、十字 3×3、噪声检测、ring min/max 限幅、lobe[-0.1875,0]、曝光归一、quad 重映射）；
    `rcasConfig` 来自 `upscale_params::upscaleRcasConfig(0.2)` 单源。
  · 夹具 tier：8 pass 内容 + `final/shared.upscaling_output` 全部按参考 manifest 标 A1/A0
    （`skippedCount==0`，UNVERIFIED 语义/反向锚在副本上保留验证）。
  · 对拍：`just fsr-own-oracle-gpu` rc=0（3 设备 × 4 场景 = 12 组 PASS）。空间 9 组
    `verified=53 skipped=0` 全日逐位；`temporal_smoke` 3 设备 `verified=39 skipped=0` 且 dev 严格
    逐字节诊断 **39/39 逐字节相等 diffCount=0**；反向锚 14/14。夹具两跑逐字节、VVL 0/0。
  · 端到端：`KDX_FSR_OWN=1` headless（RTX 5090，VVL 开）普通 `--aa fsr --frames 6` 不再黑
    （p50=49.3 p95=226.0），temporal/sync PASS（sync hazard 0）；`KDX_FSR_OWN=1 just shot --aa fsr
    --start-frame 6` 与默认 vendor 路径同命令 PNG sha256 相同（纯空间单帧端到端逐字节）。
    `gates` 六步全绿（2624 例 / 432244 断言两轮一致），`fsr-smoke`/`fsr-own-oracle`/`fsr-oracle`/
    默认 smoke 不变。
  · 残留：`luma_instability` 内层 `accumulation > 0.9` 分支仍待 ≥4 帧参考验证；引擎 `KDX_FSR_OWN=1`
    时域全链未单独做截图逐像素对比（只 smoke/VVL/hazard）；可微层/默认接管/fp16 部署后续。
- **小步 I：可微层（已完成）**：
  · 8 pass 的连续纯数学按 Slang `[Differentiable]` 标注，拆成 5 个可 import 叶子模块
    `upscale_math_{shading_change,instability,reactivity,accumulate,rcas}.slang`（入口 `.comp.slang`
    不可 import）；`upscale_common.slang` 补 `[Differentiable]` 与 `UpscaleRectificationBox :
    IDifferentiable`；前向表达式逐字保留，**未采用任何 A1→B 光滑代理/降档**。每个 pass 的
    non-diff 点（原子、整数/位运算、`round/floor/sign`、纹理采样/绑定层、锁/阈值门、RCAS 近似
    倒数 `no_diff` 等）在头注逐个显式标口径（保留前向表达/视为分段常数或 stop-grad）。
  · Slang 限制与等价写法：`[Differentiable]` 循环须 `[MaxIters(N)]`；`floor/round/asfloat/asuint`
    不可导 ⟹ 留在绑定层或 `no_diff`；`int/bool` 不满足 `IDifferentiable` ⟹ 结构体合成
    Differential 过滤；全局资源/push 读不可导 ⟹ 纯函数改显式标量入参；
    **Slang 2026.16 bug（实测）**：跨 imported 模块链（inner 在模块 A、outer 在 B 调 inner、
    入口 C 同模块先直接 `bwd_diff(inner)` 再经 `bwd_diff(outer)` 间接链到它）时，间接链导数
    丢失为 0（2026.22.1 已不复现；最小复现 `tools/upstream/slang_bwd_diff_repro/`）⟹ dev 探针
    用本地薄包装 + 每 case 独立导出函数规避；后续反向入图接线需再验或立债。
  · dev-only 反向入口编译门：`just upscale-grad-check` 用本仓 `SLANG_FLAGS` 单源把
    `tools/fsr_own_grad/upscale_grad_entry.comp.slang`（8 pass 代表函数 `bwd_diff` 链）编译为
    `build/fsr_own_grad/upscale_grad_entry.comp.spv`（rc=0）；36 个 per-case `__extern_cpp` 探针
    用 `slangc -target cpp` 编共享库跑解析梯度。
  · 梯度对拍（f64 参考 + 中心差分，不进前向 A0/A1/B）：**36/36 PASS**（覆盖 8 pass 全部数学族；
    最大梯度相对误差 `1.148e-5`，primal 最大相对 `3.368e-5`）；反锚 2/2（坏梯度 `seed×1.5` 检出、
    函数篡改 `RGBToLuma×1.01` 重编检出）。报告 `build/fsr_own_grad/gradient_report.json`。
  · 前向零退化：`just fsr-own-oracle-gpu` 12 组 PASS、temporal 39/39×3 逐字节、反向锚 14/14；
    `fsr-own-oracle`/`fsr-oracle`/`fsr-smoke`/6 臂 headless 全 PASS；`gates` 六步全绿（2624 例 /
    432244 断言两轮一致）。7 枚前向 SPV 因拆函数/参数提升变化但 A0/A1 输出逐位无漂移
    （`shading_change_pyramid` SPV 逐字节同旧）。
  · 后续项（不得失踪）：参数梯度接线（现有 5 旋钮/常量走 push 与命名常量；建议新增
    `UpscaleTrainableParams` 参数缓冲按 pass 参数组布局，纯函数已显式吃标量，反向 `bwd_diff`
    输出 `dParams` 累加梯度缓冲）· 跨帧 BPTT 窗口 · 反向 pass 入图/屏障/可微能力位。
- **小步 J：自家接管默认 `aa.fsr`（已完成；时域 B 差异待签收）**：删 `KDX_FSR_OWN` 临时开关与
  `upscaleOwnDevEnabled()`；catalog/provides 固定为自家 8 pass + 23 附件（`providesAttachments`
  取 `upscaleOwnAttachmentDescs()` 单源），`aa.fsr` plan 无条件 `planUpscaleOwn`，默认登记自家
  8 节点体；`planUpscale`/`FsrPassBody`/vendor 模块保留作对照（vendor 树不删）。相关单测更新
  为自家拓扑断言（2624 例 / 434980 断言两轮一致）。默认 headless（RTX 5090，VVL 开）：
  `--aa fsr` 普通/temporal/`--fsr-temporal --fsr-jitter`/`--render-scale 0.75`/`--ssr` 全 PASS
  errors=0，`--sync` hazard 0；普通档截图与切换前 sha256 相同（`60f1f3cb…`），0.75/ssr 截图与
  旧基线逐字节一致。`just gates` 六步全绿；`fsr-smoke`/`fsr-own-oracle-gpu`（12 组 + temporal
  39/39×3 + 反向锚 14/14）/`fsr-own-oracle`/`fsr-oracle`/`upscale-grad-check` 全 rc=0。
  · **`just regress` A/B（自家默认 vs HEAD vendor 默认，`--start-frame 64 --runs 3`）**：
    `--aa off` 逐位相同（`7ff715b4…`）；`--aa taa --clip 13` 逐位相同（`68057f0f…`）；
    `--aa fsr` 静态逐位相同（`67ad7deb…`）；`--aa fsr --fsr-temporal --fsr-jitter` 判据红：
    A/B 各 3/3 同哈希，但 53830 像素差（5.84%，53649 个仅 1 LSB、最大 15 LSB，平均每通道
    |Δ|=0.297 LSB），SSIM=0.9999017661 < 0.99999 < 地板 1.0。原因 = 自家 fp32 解析闭式 vs
    vendor 本机 NVIDIA fp16 非 LUT 排列的局部精度差（符合 §4.3 预先裁决的已知替换）。未改
    `tools/regress.py` 阈值/基线；**B 档显式预算与单独签收待用户确认**（复现命令 =
    `just regress ab --aa fsr --fsr-temporal --fsr-jitter --start-frame 64 --runs 3`）。
  · 残留：契约探针已由小步 K 迁自家口径；fp16 部署排列与 fp32 vs 自家 fp16 对拍；
    `luma_instability` ≥4 帧内层分支；反向入图/训练参数缓冲。
- **小步 K：契约探针迁自家口径（已完成）**：新增 dev-only `tools/fsr_own_contract/`（独立
  Vulkan 脚手架、不链 vendor、EXCLUDE_FROM_ALL）+ `tools/fsr_own_contract_check.py`
  （stdlib-only；两跑确定性/期望与测试输入反锚/VVL 注入/缺失 SPV/4 例 shader 变异验红/生产 SPV+源
  SHA 前后不变）。4 条契约映射：速度场 `stored = input×scale/renderSize`（3 条）、深度最近方向
  （4 条，回读 `dilatedDepth`）、真实 `VK_FORMAT_D32_SFLOAT+DEPTH aspect`（4 条，同期望）、
  jitter 语义走自家实际消费路径（`luma_instability` 输出 `lumaHistory` 当前/上一帧采样，
  5 条；因自家现役排列按 `docs/FSR输入契约.md §3` 不开 jitter cancellation，这是文档化的
  排列差异而非缺口）。`just fsr-smoke` 改跑自家探针：4 条契约全 OK + VVL 0/0（白名单空）+
  两跑逐字节一致 + 反锚/变异 13/13；`just fsr-smoke-vendor` 保留 vendor 对照 PASS（VVL 1
  known destroy / 0 unexpected）。三设备手跑 PASS（AMD/NVIDIA/Intel）。`gates` 六步全绿
  （2624 例/434980 断言两轮一致），`fsr-own-oracle-gpu`/`fsr-own-oracle`/`fsr-oracle`/
  `upscale-grad-check`/默认 headless（普通/temporal/sync）全部 rc=0。
- **小步 M：7 帧 `temporal_multi` 场景（已完成，G 的 luma_instability 残留闭环）**：vendor
  `fsr_oracle.cpp` 与自家 `fsr_own_oracle` 同源新增 `temporal_multi`（7 帧、dump frame6 偶相位、
  非 reset、`InputMode::Temporal` 同字节输入、`nonBitExact=true`）；`just fsr-oracle-fp32` 采三
  设备参考（旧 4 场景 manifest/raw 逐字节不变；`just fsr-oracle` 15 组 + 反向锚保持）。
  覆盖读数：frame6 `DilatedReactiveMasks.alpha > 0.9` 像素 56567/57600（`temporal_smoke` 对照 0），
  `luma_instability/IntermediateFp16x1` 非零 22668–22673 元素，`LumaHistory2` 四槽均非零
  （`temporal_smoke` 全零）。`just fsr-own-oracle-gpu` 15 组（3 设备 × 5 场景）PASS；
  `temporal_multi` 三设备严格逐字节 39/39 全匹配（含 luma_instability 非零层），反向锚 17/17。
  变异验红（dev-only 临时重编，生产源/SPV 不变）：`accumulation > 0.9` 门改 `>2.0` →
  `temporal_multi` 严格诊断 diffCount=5、`temporal_smoke` diffCount=0；相似度分支 `if(false)`
  → diffCount=4、`temporal_smoke` diffCount=0，证明新参考对两处分支敏感且旧 2 帧参考确实覆盖
  不到。`gates` 六步全绿（2624 例/434980 断言两轮一致），其余探针/grad/默认 headless 全 rc=0。
- **小步 L：自家 fp16 部署排列 + fp32↔fp16 对拍（已完成，dev-only 排列）**：
  · **vendor `_16bit` 对账更正**：运行期实际只有 `accumulate_sharpen` 的
    `ReprojectHistoryColor/HistorySample16` 走 half（half4 历史采样 + half Lanczos2/deringing）；
    `luma_pyramid`/`shading_change_pyramid` 的 SPD half 分支在 GLSL 实例化里是空存根且访问器
    忽略 is16bit，`luma_instability` 同、RCAS 恒 fp32；实测 vendor fp32 非 LUT vs 实际排列在
    contract/spatial 53 附件逐字节同，仅时域 accumulate/rcas/final 3 枚不同。
  · 自家映射：`upscale_math_accumulate.slang` + `upscale_accumulate_sharpen.comp.slang` 加
    `#ifdef KDX_UPSCALE_FP16` 的 `HistorySample16` 等价 half 路径（权重闭式仍 fp32 算后窄化
    half，四抽头乘加/除逐次 half 舍入；fp16 变体该函数去掉 `[Differentiable]`，fp32 训练/梯度
    路径不变）；其余 7 枚 fp16 SPV 与 fp32 逐字节相同（SPIR-V 证据：
    `accumulate_sharpen` 含 Float16/OpTypeFloat 16/249 half op）。
  · 装配：dev-only 脚本 `just fsr-own-fp16-check`（`tools/fsr_own_fp16_check.py`）把 8 枚
    `-DKDX_UPSCALE_FP16` SPV 编到 `build/fsr_oracle_fp16_shaders/`（不污染生产生成物/manifest），
    oracle 夹具 `--precision fp16` 跑 3 设备 × 5 场景。**未接入生产 `kdx_shader` 配方/运行时
    选择**（引擎默认仍 fp32；部署接线留后续明确项）。
  · fp32↔fp16 对拍读数（711 附件）：frame0 的 3 场景 53 附件全逐字节相同；时域 2 场景各差
    accumulate/rcas/final 3 枚（共 18/711）。final 输出：`temporal_smoke` maxAbs
    0.00146–0.00171 / maxULP 9–10 / SSIM 0.99998869–0.99998909；`temporal_multi` maxAbs
    0.00415–0.00513 / maxULP 23–24 / SSIM 0.99986718–0.99987075；nonFinite=0、半精度钳位 0、
    无黑帧；三设备 × 5 场景 fp16 两跑逐字节一致。**建议部署替换预算**（未落阈值）：
    SSIM ≥ 0.9998、maxAbs ≤ 0.005126953125、maxULP ≤ 24、nonFinite = 0。
  · **附证**：自家 fp16 非 LUT 与 vendor 实际 fp16 非 LUT 参考对照，NVIDIA/Intel 5 场景
    **0 差异逐字节一致**；AMD 仅时域 2 场景各 3 枚（LUT vs sin 闭式预期替换）。
  · 验收：fp32 8 枚生产 SPV SHA 改前改后相同（零漂移）；`fsr-own-oracle-gpu` 15 组 + 严格
    逐字节 + 反向锚 17/17、`fsr-own-oracle`/`fsr-oracle`/`upscale-grad-check`/`fsr-smoke`/
    `fsr-smoke-vendor`/默认 headless 全 rc=0；`gates` 六步全绿（2624 例/434980 断言两轮一致）。
    报告 `build/fsr_oracle_own_fp16_aux/report.md` / `summary.json` / `spirv_evidence.json`。
  · 残留：fp16 部署排列未接生产构建/配置选择；若未来要做更激进的 SPD half，需另定排列与对拍。
- **阶段 3 最终验收（2026-12-31 用户）**：用户按 `configs/runtime.lua` 出厂配置（`aa="fsr"` +
  `render_scale=0.75`）与 `qa/configs/bistro_{out,inner}` 肉眼检查后确认「有意思，确认有效，是我
  印象中那个 FSR」；**阶段 3 验收通过**。J 的时域 B 档 A/B 差异（SSIM 0.9999018、53830 像素
  ≤15 LSB）随本次肉眼验收签收；`tools/regress.py` 阈值/基线未改。阶段 4 无限期延期（见 §4.4）；
  用户对比自家 TAA 与 FSR 后判定「一样糊、一样远处微小闪烁」，自家 TAA 作为尺子保留兜底。

### 4.4 阶段 4：TAA 从 FSR 拆出（探索 + 裁决）

> **状态（2026-12-31 用户裁决）：无限期延期，不执行。** 理由：用户实测对比自家 TAA 与自家
> FSR 画面「没区别，一样的糊，一样的远处微小闪烁」；自家 TAA 是很好的尺子，保留作兜底、不删。
> 重开触发 = 出现新的时域判据或新算法且值得替换时（见 §7）。以下为原探索草案，保留不改。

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
- ~~按债-103 前置①把想调的编译期常量搬进 CB 尾部（运行期改一帧生效，不再 27s 重生成）~~
  → 用户 2026-12-31 裁决不做逐个手配键：改为参数注册表/参数缓冲 + 训练自动调出，移交
  `docs/上采样可微训练_plan.md` 阶段 2/3。
- 记录旋钮解析/默认/`/state` 单测；债-103 的 GT/时域 loss/留出集研究自身照旧走其独立任务，
  本计划不夹带调参结论。

**验收**

- `/state` 能读出 5 个旋钮的申报值 = 生效值；缺键/默认与移植前逐位一致；`just gates` 全绿；
  债-103 行里补"前置①已就绪"指针。

**实施记录（2026-12-31）**

- **第一步：5 旋钮接入 `fsr` 块 + `/state`（已完成）**：阶段 4 延期 ⟹ 不另造新块，沿用现有
  `runtime.lua` `fsr = { temporal, jitter, tunables = { ... } }`：**单个可选 `tunables` 表**收 5 个
  snake_case 字段（用户 2026-12-31 裁决：这些不是给人手配的配置项，最终参数远多于 5 个且要
  自动调出来；Lua 表可序列化/反序列化，先用表兜住标量参数集，不再往 runtime.lua 堆平铺键）：

  | 键（`fsr.tunables.*`） | `/state.fsr.tunables` 字段 | 默认 | 解析期合法域（越域拒，不钳） |
  |---|---|---|---|
  | `velocity_factor` | `velocityFactor` | `1.0` | `[0, 1]` |
  | `reactiveness_scale` | `reactivenessScale` | `1.0` | `>= 0` |
  | `shading_change_scale` | `shadingChangeScale` | `1.0` | `>= 0` |
  | `accumulation_added_per_frame` | `accumulationAddedPerFrame` | `1/3` | `[0, 1]` |
  | `min_disocclusion_accumulation` | `minDisocclusionAccumulation` | `-1/3` | `[-1, 1]` |

  单源：`RuntimeConfig::FsrTuning`（默认值唯一真相源）→ `UpscaleTunables` 引用其默认值；
  `FsrTunablesLive`（`registry.ctx()` 唯一 shared_ptr）每帧/热重载同步到 `UpscaleOwnRuntime`，
  再经 `upscaleBuildFrame` → `UpscaleConstants` → 8 pass push。解析在 `runtime_config_failfast`
  严格 fail-fast：缺表/空表/缺字段 = 默认；`fsr` 非表/未知键（含平铺旧 5 键，点名搬迁到
  `fsr.tunables`）/`fsr.tunables` 非表/未知字段/坏类型/NaN/Inf/溢出/越域点名键拒启动；键表
  `runtime_config_keys` 用 `fsr.tunables` + 5 条 `fsr.tunables.<key>` 两层路径表达，未知键 lint
  可抓表内拼错与平铺旧键。**热重载支持**（与 `rtgi.denoise` 六枚同走 `ConfigReloadHook` 帧边界，
  非法档保留旧值）。`/state.fsr.tunables`（`stateFsrTunables`）恒在（含 `usable=false`），读同一
  shared_ptr；`rpc_schema.lua` + `generated/rpc_schema.{json,md}` 已单源更新（未改 docs/）。
- 读数：默认（无 `tunables` 表）与移植前逐位一致（`fsr-own-oracle-gpu` 15 组 + 严格逐字节 +
  反向锚 17/17、`fsr-own-oracle`/`fsr-oracle`/`upscale-grad-check`/`fsr-smoke`/`fsr-smoke-vendor`/
  默认 headless 全 rc=0）；`/state` 缺表默认 `1/1/1/0.33333334/-0.33333334` 与显式表回显正确；
  显式旋钮改值使 headless 截图 SHA 变化（生效）；热改表 `/state` 与日志回显同步变化，非法
  热重载保留旧值。配置恢复后 `just gates` 六步全绿（2626 例 / 435155 断言两轮一致）。
- **残留/后续（已随结案移交，不再作为本计划待办）**：① 工厂/QA `runtime.lua` 不写 `tunables`
  表（缺表=默认）；`tools/smoke.py --set` 暂不支持多行嵌套表（按既有 `patch_lua` 单行值替换），
  需要时由训练脚本直接写配置或另接工具；② 编译期常量不再逐个搬 CB/暴露手配键，改为参数注册表/
  参数缓冲 + 训练自动调出（`docs/上采样可微训练_plan.md` 阶段 2/3）；③ CNN/大权重不进 Lua 表
  ——几百个标量启发式参数用 table 足够，神经网络权重另走二进制权重文件 + GPU 参数/梯度缓冲。

---

## 5. 风险、红线与 scope cut

- **许可证**：vendor 是文件头 MIT 式授权；派生 shader/代码保留 AMD 版权+许可声明，并在
  `docs/FSR输入契约.md` 或本计划记录来源 commit；vendor 树保留（frame generation 复用），
  仍确保没有厂商名/前缀作为我们的公开 API 名（`kdx-copy-homework` 收尾自检）。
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
- **排列与设备差异（2026-12-30 更正）**：阶段 2 的「三设备同最低排列」记录有 bug；实际三设备
  均走 `_16bit` 排列（fp16 局部），AMD 走 LUT、NVIDIA/Intel 走非 LUT（细节见 §4.2）。阶段 3 自家
  实现按用户裁决用 fp32 + 解析闭式（训练口径）：逐 pass A1 对拍用 dev-only 能力覆盖采的
  「vendor fp32 非 LUT」参考；对 vendor 实际设备输出（fp16/LUT）按 B 档预算记录并签收。**fp32 训练 /
  fp16 部署**：自家 fp32 vs 自家 fp16 对拍已完成（小步 L）；fp16 生产接线留作后续项（§7）。
- **scope cut 一览**（有接回触发条件，不写成架构约束）：非现役 FSR 排列、debug_view、
  generate_reactive、帧生成、DLSS 具体实现、全量 GT/调参扫描。
- **反向传播入图不是 scope cut**：阶段 3 只把梯度验收放在离线（前向两档之外），反向 pass
  入图是**明确后续项**（§4.3「可微/反向通路」），不得随 scope cut 一起被永久搁置。

---

## 6. 工作量估算（按 2026-12-29 实测吞吐校准）

> 基准：2026-12-29 一天落库约 8 个完整功能阶段（Hi-Z / GTAO / SSGI / DI 0–3 / SSGI4，约
> +13.9k 行含测试文档）。以下按该节奏折合并留门禁/回归缓冲。

| 阶段 | 估算 | 备注 |
|---|---|---|
| 阶段 1：可替换契约 + vendor 黑盒节点（级别 1） | 0.5 天内 | 图侧机制已齐，主要是契约/plan/附件/extent/退役特例/测试改引用 |
| 阶段 2：逐 pass oracle 钩子 | 0.5 天 | 开发期 dump + 固定场景；可临时用 2A 拆分替代 |
| 阶段 3：自家 Slang 逐 pass 移植（vendor 保留） | 1.5–3 天 | 现役 8 pass + clear，逐 pass 对拍；ping-pong 是主要不确定性；含 `[Differentiable]` 可微函数与离线梯度验收，**反向 pass 入图另列后续项**（§4.3）；**不删 `third_party/fsr`**（frame generation 复用） |
| 阶段 4：TAA 从 FSR 拆出（探索+裁决） | ~~1–2 天~~ **无限期延期** | 2026-12-31 用户裁决：自家 TAA 与 FSR 观感无区别，TAA 保留作尺子兜底（§4.4） |
| 阶段 5：运行期旋钮 + 债-103 入口 | 0.5 天 | 只接可调入口，不做调参研究 |
| **合计** | **约 4–6 天** | 核心"纳入自身"（阶段 1–3 + 5）约 3–4.5 天；TAA 拆分另计 1–2 天 |

---

## 7. 结案与重开条件

- **结案（2026-12-31）**：阶段 1–3 + 5 已交付并验收；阶段 4 无限期延期（§4.4）；编译期常量
  逐个搬 CB/手配键一步按用户裁决取消（归新计划参数注册表/参数缓冲）。本计划后续不再新增待办，
  历史实施记录（§4.3/§4.5）保留作契约与读数依据；**活跃实施计划 = `docs/上采样可微训练_plan.md`**
  （训练 GT 基础设施、系统 slang 优先、固定梯度策略、反向入图/参数梯度缓冲、TBPTT 与首次自动
  调参闭环）。
- **已移交后续项（不得失踪，归 `docs/上采样可微训练_plan.md`）**：① 训练 GT 基础设施；② 参数
  注册表 + 全链梯度体检 + 固定梯度；③ 反向 pass 入图/参数梯度缓冲/跨帧 TBPTT；④ 首次自动调参
  闭环；⑤ 参数存储分层（用户 2026-12-31 备忘：Lua `fsr.tunables` 表只装几十到几百个标量启发式
  参数/超参；CNN 权重或大规模张量走二进制权重文件 + GPU 参数/梯度缓冲，绝不放 `runtime.lua`）；
  ⑥ 系统 slang 优先与 bug 探针/薄包装移除；⑦ 阶段 4 TAA 拆分（无限期延期，重开条件同 §4.4）。
- **仍在本计划口径内、未闭环的小项（不阻塞，按需另起）**：fp16 部署排列接生产构建/运行时选择
  （当前 dev-only `just fsr-own-fp16-check`，建议预算 SSIM ≥ 0.9998 / maxAbs ≤ 0.005126953125 /
  maxULP ≤ 24 / nonFinite = 0）；更激进 SPD half 排列（若未来要）；`tools/smoke.py --set` 多行
  嵌套表支持；工厂/QA `runtime.lua` 是否写入 `tunables` 默认键（缺表=默认）。
- **重开时机**：出现新上采样实现（DLSS/其他黑盒）需要接目录；训练/债-103 需要新增运行期参数或
  改节点契约；出现新时域判据/新算法想重启 TAA 拆分；**vendor FSR 树保留**（2026-12-30 裁决）供
  后续 frame generation 复用，若其出现新用途/缺陷再按需处理。后续若需把本文收敛成规范/更名，
  按 `kdx-doc-placement` 计划文档生命周期另起一步（现阶段保留原名与历史记录）。
