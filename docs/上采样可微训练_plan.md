# 上采样可微训练计划（GT 基础设施 + 反向入图 + TBPTT）

> **状态（2027-01-01）：阶段 0–4 已收口；阶段 5 未开工。**
> - 已完成：阶段 0 系统 slang/探针；阶段 1 GT 基础设施（GT 口径/序列格式/指标已收敛到
>   `docs/GT口径与序列格式_规范.md`）；阶段 2 参数注册表 + 全链梯度体检 + 固定梯度表；
>   阶段 3A 前向 plan 迁 Lua、3B K=1 反向入图 + dParams + host 优化器闭环；阶段 4 多帧
>   窗口 loader/split、K=1 正式时域 loss、时间维 warp 转置 adjoint、离线 TBPTT K=2/K=4 +
>   状态缓存合同、离线序列训练器与首次自动调参闭环、候选回灌/留出 seq-metrics A/B/默认
>   不变审计（逐项落地与读数见下文各落地块及 `docs/近期实测数据.md §10–13`；候选表
>   `build/training_fixture_candidate/runs/train_main.lua` 只供验收，交付默认未改）。
> - **下一优先项 = `docs/数学视图_plan.md`**（Math View 阶段 1 声明层与阶段 2 敏感度/归因报告
>   已落地；阶段 3 P0–P3 已落地：债-240 图源统一 Lua plan（`plan base`/`plan stylized`/`plan render`
>   + 显式选路 + 每次 `assembleGraph` 重求值 + 运行期特效语义组合重编译 + 图级 `backprop` 单开关）
>   + builder 强类型升级 + mathOps 扩面 + rcas 单 pass MathRecipe 反向双轨试点；阶段 4 P4-A
>   已落地：pass5/6/7 recipe 声明/对账/双轨开关（默认手写臂逐位不变，读数 `docs/近期实测数据.md §16`）；
>   P4-B1 已落地：PyTorch 式端口/op 声明 + 反射执行元数据 + kdxscene 纯值编译器 + checker 41 锚
>   + 双轨图哈希逐位一致（读数 `docs/近期实测数据.md §17`）；P4-B2 已落地：通用反向节点体 +
>   自动 binding 槽/反射 push 写入 + Lua 收回/删旧手写路径，GPU 梯度夹具 `bitwise=True`（读数
>   `docs/近期实测数据.md §18`）；P4-C1 已落地：op 级 `adjointEntry` 登记 + `historyDetach`
>   显式边策略 + loss/reduction 声明保留（读数 `docs/近期实测数据.md §19`）；阶段 5 P5-1
>   已落地：GTAO 非可导纯数学 CPU↔shader 双源镜像锚入 mathOps/checker（读数
>   `docs/近期实测数据.md §20`）；P5-2 已落地：SSGI 7 条 nonDiff 双源 op（读数 §21）；下一 =
>   阶段 5 后续消费者，见 `docs/数学视图_plan.md` 阶段 4/5）。
> - **未做事项、规范去向与重开条件 → 本文 §8**（历史 adjoint 候选 2/3、生产图按需状态缓存 +
>   host 窗口循环、训练/推断分离、目标游戏真实场景闭环、fp16 部署/QAT、C++ 数据类型与维护性、
>   帧内迭代细化、阶段 5/CNN/权重扩展等）。
>
> 目标一句话：让自家上采样（以及后续 frame generation）的参数**自动跑出来**——先造出可信的
> 训练 GT 与动态序列，再把反向 pass 接进渲染图、参数/梯度缓冲与 TBPTT 接上，先打通「能训」
> 的最小闭环，再做第一次自动调参。**第一步 = GT 基础设施，尽量复用现有捕获/参考/指标设施。**
>
> 相关：`docs/FSR纳入自身_规范.md`（前身已结案收敛：自家 8 pass 实现、可微函数地基、oracle 判据、§8 移交项）、
> `docs/还债总账.md` 债-102（GT/方法学）与债-103（FSR 自动调参）、`docs/架构.md` §5（渲染图=计算图）、
> `docs/FSR输入契约.md`（上采样输入口径）、`docs/确定性_讨论稿.md`（帧时间/固定步/暂停单步）、
> `docs/rtgi_gt_参考路径追踪.md`（离线参考先例）、`docs/denoiser_replay_plan.md`（replay 先例）、
> `docs/骨骼动画_plan.md`、`docs/粒子特效_plan.md`、`docs/技术概念.md`。
>
> ⚠ 本文所有 `§N` 指**本文**；指 FSR 规范必须写全名 `docs/FSR纳入自身_规范.md §N`。

---

## 0. 为什么做、为什么是现在

1. **FSR 阶段 1–5 基本完工**：自家 8 pass 接管默认 `aa.fsr`（阶段 3 验收通过）；阶段 4（TAA 拆分）
   无限期延期；阶段 5 已交付 5 旋钮 `fsr.tunables = { ... }` 表 + 热重载 + `/state.fsr.tunables`。
   `docs/FSR纳入自身_规范.md §8` 明确把「反向 pass 入图/跨帧 BPTT/参数梯度缓冲」「参数存储分层」
   挂为后续项——本计划承接。
2. **用户 2026-12-31 裁决**：这些常量不想手工配置，最终要**自动跑出来**，而且参数远不止这 5 个；
   Lua table 只是先兜住标量参数集的可序列化入口（几十～几百个标量/超参），**CNN 权重/大张量走
   二进制权重文件 + GPU 参数/梯度缓冲，不进 `runtime.lua`**。
3. **现在的「预烘焙参考」不是训练 GT**：`build/fsr_oracle_fp32`、截图锚回答的是「移植是否像
   vendor」的对拍参考；训练要的是**质量 GT**（同一帧状态的高质量参考渲染）。静态资产可预烘焙，
   动起来必须有动态 GT 设施。
4. **可微前向已有地基，但还不是训练通路**：8 个 pass 的连续数学有 `[Differentiable]`，dev-only
   `just upscale-grad-check` 36/36 + 反向入口 SPIR-V + 正反锚；反向 pass 未入图、没有参数/梯度
   缓冲、没有优化器、没有 TBPTT 窗口；非可导点全部 `no_diff` 固定住（先固定梯度试跑）。

---

## 1. 目标与非目标

### 1.1 目标

- **GT 基础设施（第一步）**：
  - 定义并实现可信的训练 GT：同一渲染器/同一 shading/同一后处理、**高空间采样**、线性 HDR、
    按输出像素足迹下采样；静态/动态统一为 `GT(t) = R_ref(S(t))`。
  - 动态场景的状态轨迹/同状态捕获与配对序列：存 upscaler 实际消费的输入 + 每帧 GT（含 warmup
    帧与窗口元数据），可复现、可校验、不入 git。
  - 图像/时域指标工具（复用 `imgqa`，加子命令而非临时 Python）与数据集校验工具；正反锚。
- **参数与固定梯度口径**：参数注册表（现有 5 旋钮 + 后续编译期常量/内联数值统一进参数缓冲，
  不逐个暴露成手配键）；全链参数梯度体检；8 个 pass 的非可导点先按**前向逐位不变 + 固定反向
  代理**（stop-grad / STE / 次梯度）试跑，不先换激活函数。
- **反向入图 + 参数梯度缓冲**：梯度附件/资源契约、反向 pass 图节点与角色、前向/反向执行顺序与
  屏障、`dParams` 梯度缓冲（确定性归约）、loss pass、参数/权重序列化（标量表 ↔ Lua table，
  张量 → 二进制 sidecar）。
- **TBPTT 与首个闭环**：K=1（history detach）先通 → K=4/8 截断 BPTT（burn-in、窗口边界
  detach、gradient checkpointing）；优化器与训练循环；在 GT 序列上完成**第一次自动调参闭环**
  （标量参数），产出候选参数表并给出留出集读数。
- **Slang 工具链**：之后优先用系统 `slangc`（Gentoo 更新勤）；CMake 保留 FetchContent 回退；
  系统 slang 的 `bwd_diff` bug 探针常驻。

### 1.2 非目标

- **不做跨游戏/跨引擎泛化模型**（用户 2026-12-31 定调）：我们要的是**一套或几套小参数/
  小模型，适配 Knodax 产出的单个游戏**——不像 DLSS/XeSS/FSR4 要服务不能预设的通用引擎与
  海量游戏。**bistro 只是证明 GT/序列/训练这条路线可行的样例，不是正式训练目标**；正式
  训练数据来自目标游戏自己的场景/机位（以后按具体游戏定），留出少量机位/运动防过拟合。
  因此不做通用训练平台/大规模场景覆盖体系；目标是在目标游戏上 loss 能收敛、画质与时域
  稳定性变好，产出候选参数表/小权重供该游戏验收。
- **不做调参结论/大扫参本身**：本计划交付「可信 GT + 能训 + 首次闭环」，不承诺某个画质目标或
  超参最优；大规模扫描/留出集研究仍归债-103 的独立任务。
- **不做 CNN/神经升频架构**：先打通现有 8 pass 标量参数/启发式参数；CNN 权重走独立后续计划
  （分层已定：Lua 只装标量/超参，张量走二进制 + GPU 缓冲）。
- **不实现 frame generation 算法**：GT/序列格式、可微图与参数缓冲按「FG 也能复用」设计，但 FG
  训练不在本期验收内。
- **不改交付默认**：训练只产出候选参数表/权重文件；默认 `fsr.tunables` 与交付画面**不自动改**，
  翻默认必须单独 A/B + 用户验收（按 `docs/渲染共享底座_plan.md` 顶部验收口径）。
- **不重开阶段 4（TAA 拆分）**：延续无限期延期；不重建全局 AA tier。
- **不把 GT/序列/权重大文件入库**：入库的是生成脚本、场景/运动配置、种子、格式 schema、小样例
  指纹与哈希；数据落 `build/gt_dataset/` 或外部路径。
- **不把 Gumbel-Softmax / REINFORCE 当默认工具**：当前 FSR 是确定性网络，没有随机离散潜变量；
  真正需要的是次梯度/STE/stop-grad/光滑代理（退火）/TBPTT。只有以后真加入可学习离散选择或
  随机潜变量（如 FG 多峰未来帧/离散核选择）才另立题。

---

## 2. 现状事实基线（2026-12-31 已核）

| 事实 | 位置 / 依据 |
|---|---|
| 自家 8 pass 默认接管，可微函数已标 `[Differentiable]`；dev-only 梯度对拍 36/36、反向入口 SPIR-V 编译过、正反锚 2/2 | `kdx/shaders/upscale_*.slang`；`tools/fsr_own_grad/`；`tools/upscale_grad_check.py`；`docs/FSR纳入自身_规范.md §3.3` |
| 5 旋钮 `fsr.tunables` 表 + 热重载 + `/state.fsr.tunables` 已入库；默认=移植基线逐位 | commit `e5f61b49` → `3cabb7b8`；`kdx/base/runtime_config*.cppm`、`kdx/frame/debug_rpc_capabilities.cppm`、`kdx/rpc_schema.lua` |
| 当前「预烘焙参考」是**对拍参考**（vendor fp32 非 LUT 参考表 `build/fsr_oracle_fp32`、截图锚），不是训练质量 GT；`tools/fsr_own_oracle/` 是 dev-only 合成场景 GPU 夹具（`contract_probe`/`spatial_*`/`temporal_smoke`/`temporal_multi`，`fsr-oracle-v1` + `KDXRAW01`），可做**单元级/小序列梯度与 TBPTT 测试**，不是真实场景 GT | `tools/fsr_own_oracle/main.cppm`；`tools/fsr_own_gpu_check.py`；`docs/FSR纳入自身_规范.md §5` |
| 捕获面已有：`/readback`（同帧多附件 raw + manifest，`KDXRAW01` 格式，白名单 `kRawReadbackOptionalAttachments` 已含 `velocity`/`scene_hdr`（rgba16_sfloat 线性 HDR）等 17 枚）、`/shot`（任意附件名但只出 8-bit PNG）、`/shotburst`（帧序列连拍 1..1024，只出 PNG）、`frame_capture` `requestRawAttachments`/`raw_image.cppm`（`KDXRAW01` 头 64B）、`tools/smoke.py` `capture_exact_frame`、`tools/regress.py` `capture`/`capture_raw_arm`（每臂多进程各一帧）、`tools/rpc_endpoints_live.py`；`tools/qa_scenes.py` 程序化 QA 场景 | `kdx/base/raw_image.cppm`；`kdx/frame/frame_capture.cppm`；`kdx/rpc_schema.lua`；`tools/smoke.py`；`tools/regress.py` |
| 捕获面缺口：`/readback` 白名单**不含**上采样关键输入 `depth`、色链头 `ao_applied`/`ssr_applied` 与自家 23 枚 history 附件；无**单进程连续 N 帧 raw 浮点序列**（`/readback` 单帧锚，`/shotburst` 只 PNG）；扩白名单要同步 `raw_image.cppm` + `rawReadbackPngMapping` + `frame_capture_impl` static_assert 三处；FSR 实际输入解析 = `graphFsrInputs`（color 链头 + velocity + depth）+ `upscaleOwnAttachmentDescs()` 23 枚 | `kdx/base/raw_image.cppm`；`kdx/scene/render_graph_facts.cppm`；`kdx/scene/render_graph_upscale_own.cppm`；`kdx/frame/frame_capture_impl.cppm` |
| 时间/确定性：`FrameTime` 单一入口 T0、固定步+固定调度 T1/T1a、`sim_clock` 暂停/单步 T1b、`sim_hash`、`sim_schedule` 与 `/sim/control` 已落地；`T2b` 渲染插值、`T3` snapshot/restore/重放**未开工**；`dtSeconds` 来自 `FrameTime`，FSR `frameTimeDelta` 是唯一进画面的墙钟例外（训练/采集必须用固定 dt）；`sim_hash` 不含相机位姿（相机/动画用帧驱动纯函数：`animation.frame_driven`、`frame_yaw`/`frame_dolly`/`frame_dolly_amplitude`/`period`，同帧号同姿态）；物理有 `stepFixed` 但**无 seed 参数**；VFX 有 `VfxSpawnCommand.seed` | `docs/确定性_讨论稿.md` §2 T0–T2a；`kdx/base/frame_time.cppm`、`sim_clock.cppm`、`sim_hash.cppm`、`sim_schedule.cppm`；`configs/runtime.lua`、`configs/camera.lua` |
| 债-102 已确立：静态场景参照 = **TAA 关 + 抖动开**连拍 N 帧逐像素浮点均值（抖动样本均值 = 收敛极限），已有 `temporal-motion` 的 M0 组；单帧无抖动参考 `R` 不是 GT；可微代理的最优解要拿硬版本复核 | `docs/还债总账.md` 债-102 |
| 债-103 红线：**loss 必须带时域项**（只有单帧 GT loss 时，全局最优是锁死历史不更新 = ghosting 极端形态）；护栏 = 留出集（调参场景 ≠ 验收场景）；clip 换光滑激活在 FSR 上合法、在 TAA 上非法 | `docs/还债总账.md` 债-103 |
| 离线参考先例：`docs/rtgi_gt_参考路径追踪.md`（GT 是离线参考、判据在辐照度域、不发明指标）；`docs/denoiser_replay_plan.md`（replay 合同） | 同左 |
| **系统 slang 实测（2026-12-31 复核）**：`/usr/bin/slangc` = **2026.22.1**（Gentoo），仓库 CMake 目前 pin `2026.16` 走 FetchContent。三模块最小复现（`tools/upstream/slang_bwd_diff_repro/`）：**2026.16 复现**（direct=4 / indirect=0），**2026.22.1 已不复现**（direct=indirect=4）；最小条件 = inner 在模块 A、outer 在模块 B 调 inner、入口 C 同时直接/间接 `bwd_diff`，且直接调用在前（单文件/两模块外层或间接在前均不复现）。现有「本地薄包装规避」两版均 36/36 梯度对拍 PASS、反向入口 SPIR-V 编译过（170924 B）、反锚 2/2 DETECTED。详情与英文 issue 草稿见 `docs/上游投递_Slang_bwd_diff.md`。系统 slang `-target cpp` 输出会内嵌 prelude 且 `SLANG_PRELUDE_STD` 为空，g++16 下需在 dev 工具里归一成 `#include <slang-cpp-prelude.h>`（仅探针工具问题，不进生产构建） | `docs/上游投递_Slang_bwd_diff.md`；`tools/upstream/slang_bwd_diff_repro/`；`cmake/SlangFetch.cmake` |
| 已有可训练参数唯一入口 `UpscaleTunables`（`sharpness` + 5 旋钮 + `enableSharpening`，默认钉 vendor 基线；头注已写「未来训练/微调唯一入口」）；**无任何梯度缓冲/反向 pass/优化器/训练循环**（`kdx` 侧 grep 零命中；只有 dev-only `tools/fsr_own_grad/`） | `kdx/base/upscale_types.cppm`；`kdx/base/upscale_params.cppm`；`docs/FSR纳入自身_规范.md §3.3` |
| 现有动态能力：骨骼动画（Fox.glb 蒙皮已接，`animation.frame_driven` 可复现）、粒子 P0–P3 已验收（`KDX_VFX_PROBE`、`VfxSpawnCommand.seed`）、物理固定步 `stepFixed`（无 seed）；动态 GT 先做**相机运动 + 脚本化物运动/骨骼动画**，物理/粒子后续覆盖（不阻塞第一步） | `docs/骨骼动画_plan.md`、`docs/粒子特效_plan.md`、`docs/物理模块化_plan.md`、`kdx/scene/physics_scene_impl.cppm` |

---

## 3. 关键口径与裁决（来自用户 2026-12-31 + 本计划）

### 3.1 训练 GT 定义（静态/动态统一）

- **目标量**：`GT(t) = R_ref(S(t))`——对**同一场景状态** `S(t)` 用同一渲染器、同一套 shading/
  后处理/效果，只把**空间采样**拉满，在线性 HDR 里按输出像素足迹（area/box）下采样到上采样
  输出分辨率的结果。静态预烘焙 = `S(t)` 恒定的特例。
- **采样方式（二选一在阶段 1 实测后定，优先复用）**：
  - **首选复用**：`aa=off` + 抖动开，在同一冻结状态 `S(t)` 下渲染 N 帧子像素抖动样本，逐像素在
    线性 HDR 做浮点均值（债-102 已确立的「抖动样本均值 = 收敛极限」；不复用 TAA/FSR/任何时域
    滤波/神经降噪）；N 取 16/32/64 可配，收敛判据 `N` vs `2N` 残差 ≤ 预算。
  - 备选：`N×N` SSAA 高分辨率参考再面积下采样（等价但要多分辨率 RT；`render_scale` 是创建期量）。
- **正确性护栏**：
  - 参考渲染**不带实时 jitter 相位**（实时 jitter 是输入采样相位，不是目标；参考用固定/分层
    样本覆盖整个像素足迹）；若引擎本身有运动模糊，参考用同参数带同样的运动模糊。
  - 不引入不同渲染器/域差（不要拿 path tracer 当 raster 引擎的 GT；除非明确训练目标就是
    path-traced 输入）。
  - **不拿 vendor/FSR 输出当质量 GT**（那是对拍参考/teacher，会蒸馏 FSR 的瑕疵）。
  - GT 的残余采样噪声：N 足够大或方差加权；GT 结果落盘 float（RGBA16F/32F）不先 tonemap。
  - 训练 loss 在线性 HDR（tonemap 前）算；感知指标在 tonemap 后另算。
  - ✅ 已裁决（2026-12-31 阶段 1A profile 实测，用户拍板取 **A**）：参考侧**关时域去噪尾**、
    保留同一 GI 积分域（`rtgi.denoise_shape=false` + `rtgi.denoise_split_tail=false`，旧
    à-trous 空间尾 + upsample 仍在、逐帧 state-only），并 `rtgi.restir_history=0`（每帧只看
    当前状态；实测 `history=8` 在本 GT jitter 口径下与 0 噪声/收敛读数几乎无差且概念上不是
    state-only）。K 的推荐 = **K=2..4**（控制变量实测：640×360 N=32 单帧对均值噪声
    K1 0.0380 → K2 0.0207 → K4 0.0190 → K8 0.0183；N16-32 残差 0.00594 → 0.00249 →
    0.00211 → 0.00197；K2 已拿掉大部分噪声，K4 接近平台，K8 收益 <4%；工具 harness 里
    readback 0.141–0.145 s/帧无显著成本分辨力）。`restir_spatial` 对噪声/收敛无可测改善
    （0.01816 vs 0.01829），不纳入参考 profile。`tools/gt_static_ref.py` 默认先保留
    `delivery_1a`（现有 1A 行为逐位不变），GT 参考档用 `--rtgi-profile`/逐键覆写显式指定，
    manifest/readings 记录请求值 + 引擎日志回声 + 图形态核对。**用户 2026-12-31 接受：
    GT 参考档取 `state_only_k4`（K=4、时域去噪尾关、history=0、spatial=false）；GT 出图固定
    在 RTX 5090 机器上跑**（GT 采集不吃实时性，K/采样可以放开）。读数 →
    `docs/近期实测数据.md §7`、`build/gt_dataset/static_ref/profile_sweep/`。
- **动态一致性**：每帧 GT 与输入必须是**同一状态 `S(t)`**（相机/物体/动画/物理/粒子一致）；
  `dtSeconds` 固定（非墙钟）；状态可复现（确定性回放或逐帧状态快照/同状态双渲染）；状态不一致
  必须被校验工具发现（反锚）。

### 3.2 损失与判据口径

- 训练目标 = 逐帧 GT 偏差（L1/L2/SSIM 等）+ **时域项**（用 GT/速度场 warp 的帧间差、flicker、
  ghosting/disocclusion 区域误差）；**时域项是红线不是可选**（债-103：单帧 loss 的全局最优 =
  锁死历史 ghosting）。自监督 temporal consistency 只能当正则（平凡解是静止/糊），不能替代 GT。
- **留出集**：按场景/序列划，训练场景 ≠ 验收场景；评价时同时看静态/动态/时域指标与现有
  `just regress`/`smoke`；不拿训练帧报喜。
- GT 数据/序列/权重不入 git；工具自检要有正反锚（identity=0 误差、已知模糊/位移必被检出、
  错帧配对必被检出、冻结历史 ghosting 必被时域指标检出）。

### 3.3 参数存储分层（用户 2026-12-31 备忘）

- `fsr.tunables` Lua 表：只装**标量启发式参数/超参**（几十～几百个；可序列化回配置表，训练
  脚本可读写）。
- **CNN 权重/大张量**：二进制权重 sidecar + GPU 参数缓冲/梯度缓冲；不进 `runtime.lua`；加载器按
  tensor 清单读；训练导出/加载有哈希与版本。
- 所有可训练参数必须是数据/CB/参数缓冲而非编译期字面量（`docs/FSR纳入自身_规范.md §3.3`）；
  但**不逐个暴露成手配键**——参数注册表是唯一清单，配置只暴露一小撮运行期旋钮。

### 3.4 可微策略（用户 2026-12-31：8 个 no_diff pass 先固定梯度试试看）

- **先固定梯度**：8 个 pass 的非可导点保持**前向逐位不变**，反向用固定代理：
  - 折点（`min`/`max`/`clamp`/`saturate`/`abs`/`normalize`/所走分支/折线）→ 次梯度/所走分支；
  - 整数索引（`floor`/`int2`/texel offsets/mip）→ stop-grad（索引不依赖参数时精确）；
  - 硬谓词/门（`sign` 同号、`round(...)>1`、`if` 阈值、mip 选择）→ stop-grad；
  - 量化/舍入/fp16/位技巧近似 → stop-grad/STE（当前 fp32 训练/fp16 部署已绕开大部分）。
- **不先换激活函数/不先做光滑代理**；先做**参数级全链梯度体检**：对每个候选参数用有限差分 vs
  `bwd_diff`（或手写 adjoint）验证梯度是否非零、是否落饱和区/硬门。只有证明某参数必须穿过
  硬门学习时才提出光滑代理 + 退火方案，且按 A1→B **显式降档**记预算与理由（不静默改前向）。
- **自动微分不是硬依赖，允许手写反向（用户 2026-12-31 补充）**：Slang `bwd_diff` 只是局部
  导数生成器；跨 pass 的纹理/缓冲区邻接、history adjoint、参数梯度归约本来就要手写图级反向
  pass。遇到 `bwd_diff` bug/限制（如 2026.16 的跨模块 direct+indirect 共用 bug；2026.22.1
  已不复现）不阻塞
  ——可直接手写该 pass 的 adjoint Slang（前向仍单一来源；stop-grad/STE/次梯度显式写清）。
  手写代价 = 前向↔反向可能漂移，护栏 = 阶段 2/3 全链有限差分/解析梯度体检 + 正反锚（有牙，
  漂移必红）。混合策略：图/资源/非可导点手写，简单连续局部数学可继续 `bwd_diff`（薄包装规避）；
  每个 pass 用哪种在该 pass 的 adjoint 说明里记录；上游 bug 投递仍做，但不作为计划阻塞项。
- **Gumbel-Softmax / 蒙特卡洛梯度**：暂时不需要。只有未来加入可学习离散选择（per-pixel 核/
  分支/mip/LUT 选择）或随机潜变量时才考虑 Gumbel-Softmax/直通 Gumbel/RELAX/REINFORCE；确定
  性硬选择用 softmax+退火或 STE 即可。

### 3.5 TBPTT 口径（主 agent 暂定；用户授权「你看着办」）

- 时域历史（accumulation/low-res/luma history/lock）= 空间型 RNN hidden state；8 pass = cell；
  参数跨帧共享。
- **窗口**：先 K=1（history detach，只训单帧）打通反向入图；再 **TBPTT**：warmup burn-in（no-grad，
  让历史进入推理分布）→ 窗口 K 帧（先 2–4，后 8）求梯度 → 窗口边界 **detach state**（forward
  值照传、只断梯度）；参数梯度跨帧累加后窗口结束更新。
- **内存**：激活太贵用 **gradient checkpointing**（每帧/每 pass 存输入，反向重算 forward）、
  空间 crop+halo 或降训练分辨率、混合精度激活；先量再优化。
- **稳定**：梯度裁剪、grad norm 监控、课程（短窗口→长窗口）；训练/推理状态分布一致（burn-in）；
  暂不做隐式微分/解析无限时域（有数据依赖门时 TBPTT 是标准答案）。

### 3.6 Slang 工具链（用户 2026-12-31）

- **之后优先使用系统 `slangc`**：CMake 先找系统 `slangc`（版本写入 configure 日志/构建信息），
  找不到或显式开关才回退 FetchContent pin；保留 `SLANGC_DIR` 覆盖。
- **遇到新 bug 再考虑 cmake 回退**：回退开关/环境变量保留；系统 slang 更新导致失败时先记录
  最小复现，再决定修还是回退。
- **已知 bug 版本口径**（2026-12-31 复核）：2026.16 复现，2026.22.1 已不复现（三模块最小
  复现 `tools/upstream/slang_bwd_diff_repro/`）；仓库 pin 仍是 2026.16，所以保留「本地薄包装」
  规避（imported 模块的 `[Differentiable]` 函数不作为顶层 `bwd_diff` 目标，只做嵌套被调用方）；
  切换 pin 后按复现脚本与 `just upscale-grad-check` 去掉包装验证再移除（重开/移除条件见
  `docs/上游投递_Slang_bwd_diff.md`），不要凭版本号假设已修。
- 系统 slang `-target cpp` 的 prelude 兼容问题只在 dev 探针工具里归一化，不污染生产构建。

### 3.7 交付与默认纪律

- 采集/训练/反向通路全部 dev-only 或训练模式：默认交付路径不调度反向节点、不改变 `fsr.tunables`
  缺省值；`just gates` 及既有 oracle/smoke/regress 约束保持绿。
- 任何改前向语义/默认的候选，单独 A/B + 预算 + 用户验收（按「更正确不是不变」口径）。

### 3.8 GT 与训练的分层（用户 2026-12-31 确认）

- **GT = dev-only 工具 + 数据格式，不是子系统**：数据/序列/权重不入 git、不进成品；采集走
  默认关闭的调试抓取面（`/readback` 等）与 `tools/` 脚本，指标走 `imgqa` 子命令；不登记
  `subsystems.lua`、不接 `main:subsystems`。
- **训练 = 可插拔子系统**（用户 2026-12-31 确认）：运行期训练能力（反向 pass 调度/参数注册表/
  梯度缓冲/优化器与训练模式生命周期等）按子系统形态组织，由 `subsystems.lua` 声明才装配，
  未声明 = 零挂载/零帧钩子；交付默认不声明。阶段 3 反向图契约落地时按现有子系统清单/
  `main:subsystems`/零挂载约束接线（实施前仍按 `kdx-decide` 给完整上下文确认）。

### 3.9 参考论文口径旁证（2026-12-31 读《参考资料》）

- **参考 GT 必须是 state-only 的高采样参考，不带时域滤波**：DLSS2 讲座用 32spp 1080p Reference；
  SVGF 用 2048spp 路径追踪参考；`temporal_losses_stop_accumulation_2026` 对 QRISP 用
  supersampled 1080p 参考、对 Arm jittered Bistro 用 16spp 参考。时域累积/去噪属于被评估的
  滤波器（SVGF/ReBLUR 自身），不放进参考 ⟹ 支持上节「RTGI realtime 时域去噪尾」取 **A**（参考
  侧关时域去噪、保留同一 GI 积分域）；输入侧仍按推理时的 RTGI 管线抓（OIDN §5.4 教训：输入
  特征分布要匹配推理分布，目标用干净参考）。
- **时域 loss 的注册口径**：`temporal_losses_stop_accumulation_2026` eq.3
  `L = Σ‖ŷ_t − y_t‖² + λ_T Σ‖Δŷ_t − Δy_t‖₁`、`Δx_t = x_t − R_t[x_{t−1}]`，输出与参考
  **共用同一 un-jittered 运动场**；带抖动速度场会抬高 copy cost、掩盖 frozen history。本仓
  现有 `velocity.frag` 已输出基空间（un-jittered）速度，1B 数据集须存「un-jittered MV +
  独立 jitter 相位」，别把 jitter 混进时域 loss 的 warp；λ_T 先小（论文 λ_T=0.05，大权重
  会冻结历史）；静态段测试须保持 jitter 活跃并同时报 accuracy + sample uptake，别只报
  tPSNR/STD（两者都奖励冻结）。
- **采集流程先例**：XeSS Dataset Toolkit 冻结时间戳、暂停动画/动态效果，抓 jitter 偏移、
  低分辨率 jittered HDR 色、深度、运动向量、可选参数，处理工具重建 GT；并强调训练集要覆盖
  挑战性视觉。⟹ 支持 1B「固定/暂停状态逐帧抓 jitter 样本」方案（候选③）有先例，且低分辨率
  输入特征要与推理一致。
- **数据集组织**：OIDN §5.3/§5.4 用 noisy/参考成对数据、同图可有多 spp/多 seed 版本、每特征
  单独文件、train/valid 分开；输入/参考/辅助特征同目录版本对应。⟹ 1B 的 manifest 里每帧
  显式记录 jitter 相位、unjittered MV、特征文件与哈希，训练/验证按场景/序列隔离。

### 3.10 训练图形态：Lua 图计划 + C++ 可微原语（用户 2026-12-31 确认）

**裁决**：训练子系统的图拓扑用 Lua plan 写（对象 builder，同 `water_plan.lua` 形态），
C++/Slang 侧提供**可微原语**；前向与反向天然拆成两段/两个 plan owner；把原来自家上采样
C++ 前向 plan 的生产 owner 迁到 Lua，给前向图一个单一归属。设计借 autodiff 框架的通用
分层（op 契约 = forward/backward 配对、taken grads、stop-grad/detach、确定性归约；优化器
独立于图），但不造通用自动微分框架。

- **Lua 管什么**：只产图值（附件事务/边/插入/清值/store/拒绝）与训练编排形状；前向段与
  loss+reverse 段各一个 owner。不碰 Vulkan/资源生命周期/命令/barrier，不碰张量/数学，不跑
  跨帧循环；plan 只在装载/重建图时执行一次，不逐帧执行。
- **C++/Slang 管什么（可微原语）**：forward/adjoint compute body + Slang 实现（前向 8 pass
  留用；反向逐 pass 手写邻接/STE/stop-grad/参数梯度写，局部连续数学优先复用 `bwd_diff` +
  薄包装并逐 pass 记录选择）；参数/梯度缓冲布局与反射生成物；**原语契约表**（读写资源、
  taken grads、stop-grad/STE、确定性归约槽位、loss 标量、history detach 边界）与**反向完备性
  校验**（被消费的可微输出必须有 adjoint，可训练参数必须落到 `dParams`）——前向/反向数学不
  抄两份，图级连接由 Lua/原语契约单源约束。
- **前向单源（红线）**：交付 `aa.fsr` 前向 8 pass 的生产 plan owner 迁到 Lua（C++ `planUpscaleOwn`
  只留测试 oracle，生产静态表移除同 id）；训练特性只追加 loss+reverse 段，**不复刻一份前向**；
  交付图结构上不含反向节点；训练未声明零挂载/零帧钩子。
- **前向/反向分离的边界**：先做**同一帧图内两段/两个 plan owner**，不拆成两次 graph 执行
  （跨图屏障/资源生命周期账本无先例，且“屏障/布局全由图计划发”是红线）。TBPTT 跨帧循环、
  GT 上传、优化器/日志仍住训练子系统 C++；Lua plan 可用图状态参数拼每次执行的形状，但不做帧
  循环。history detach：K=1 在图边/plan 层不建 history adjoint 边，前向 ping-pong 照旧。
- **需要补的基建**：`RgAttachmentKind::buffer` 图发 buffer barrier 扩展（复用/扩
  `RgBufferBarrierPlan`）；buffer 清零动作进 clear/reset 表；确定性归约原语（块固定槽位部分
  和→二段固定顺序，无浮点原子加）；Lua graph API 扩面（buffer 附件、训练/原语名、前向 plan
  迁移所需的附件属性/usage + 预留 1×1 等）并跑 `just lua-graph-api` 提交生成物；交付加载前向
  Lua plan 的 provider（加载失败拒启动**不回落 C++**，provider 生命周期 shared_ptr 随 seed
  保活）。
- **参数缓冲口径**：`UpscaleTrainableParams`（首期 6 项，scalar layout 反射单源）存 GPU 实际
  消费值；`sharpness` 保持主机 `exp2` 单源（反向走链式法则，不把 exp2 搬进 shader 以免末位
  漂移）；`enableSharpening` 仍是宿主硬门；其余常量继续 push，不一次搬 77 项。交付由
  `fsr.tunables` 活值写同值初始化 → 前向逐位不变；训练由优化器写，训练中热重载不静默覆盖
  参数（显式重置才写）；候选参数另落文件，绝不自动改 `runtime.lua`/交付默认。
- **阶段 3 优化器**：先 host 一步（小 host-visible 缓冲/fence 读回，SGD/Adam 可替换策略）；
  GPU 优化器 pass 推迟到张量/吞吐需要时。
- **渲染图历史文档退场（已完成，2026-12-31）**：三份历史文档已定稿删除（原文留 git：
  `git:docs/Lua渲染图_提议`、`git:docs/Lua渲染管线_水面试点`、`git:docs/渲染图重构_长程计划`）；
  承重规则已迁 skill `kdx-render-feature` §0.4（不变量）/§1.6（Lua plan、shader 单一真相源与
  四层边界）与 `docs/还债总账.md`（债-238/239/240/241），`docs/技术概念.md` 索引与全仓引用已
  更新，`tools/checks/config.py` 的 `RETIRED_DOC_NAMES` 已登记退役名。
---

## 4. 阶段拆分与验收

> 每刀独立可验证/commit；阶段结束停下汇报。预计先做阶段 0 + 阶段 1；阶段 3 的
> 反向图契约属架构级设计，实施前按 `kdx-decide` 给完整上下文请用户确认，不擅自拍板落地。

### 阶段 0：系统 Slang 优先 + bug 探针（小刀；2026-12-31 已完成验收）

1. `cmake/SlangFetch.cmake`：优先 `find_program(slangc)`（PATH，记录 `slangc -version`）；支持
   `KDX_SLANG_SYSTEM=OFF`（或等价开关）强制 FetchContent 回退；保留 `SLANGC_DIR` 覆盖；构建日志
   打印编译器路径/版本。更新 `docs/构建.md` 的 Slang 说明。
2. 新增 dev-only bug 探针（`tools/` + 接进 `just upscale-grad-check` 或单独工具）：
   - 复现「直接 + 间接 `bwd_diff` 共用 imported 模块函数」的最小案例；
   - 断言：在 2026.16 上裸直接调用必报 BUG_PRESENT、薄包装路径 PASS（有牙）；在 2026.22.1+
     上探针报 FIXED 并提醒可移除薄包装（不把「上游修了」当失败）；
   - 系统 slang 的 `-target cpp` prelude 归一化在探针脚本内处理。
   - 已入库版本：`tools/upstream/slang_bwd_diff_repro/`（三模块最小样例 + 薄包装阳性对照
     + `--expect-bug` / `--expect-fixed` 驱动）；投递草案见 `docs/上游投递_Slang_bwd_diff.md`。
3. 用系统 slang 重跑：`just config`/`just build`/`just gates`；`just upscale-grad-check` 36/36 +
   反向入口 SPIR-V + 反锚 2/2；`just fsr-own-oracle-gpu` 等不受影响（shader 数值/SPIR-V 变了吗？
   若有生成物/指纹变化按回归口径处理并记录）。

**验收**：系统 slang 下全门禁绿；grad-check 36/36；bug 探针常驻并报告实测状态；回退路径可
显式触发。

### 阶段 1：GT 基础设施（第一步，重点；尽量复用）

#### 1A 静态参考 GT（复用债-102/`aa=off`+jitter/M0 与既有抓取）

- 明确参考口径（§3.1）：同渲染器/同 shading/效果、输出分辨率（`render_scale=1.0` 档）、
  `aa=off` + 抖动开、固定冻结状态连续 N 帧子像素样本 → 线性 HDR 浮点均值；N 可配（16/32/64），
  `N` vs `2N` 收敛读数落盘。
- 复用现有抓取：`/readback` 同帧多附件 raw（`KDXRAW01`；`scene_hdr` = rgba16_sfloat 线性
  HDR；`/shot` 只 8-bit PNG 不可用）；`frame_capture` `requestRawAttachments`；
  `tools/smoke.py`/`tools/regress.py` 的锚/回包自证；确认能拿到 **tonemap 前线性 HDR** 与输出
  分辨率。已知缺口：`/readback` 白名单没有 depth/色链头/upscale 历史，且无单进程连续多帧
  raw（`/shotburst` 只 PNG）⟹ 在 dev-only 采集路径补（扩白名单需三处同步；或只读专用 raw
  通路），不动交付默认。
- 工具/脚本（stdlib-only Python 编排 + C++ `imgqa` 子命令）：参考序列生成、逐像素浮点均值、
  收敛读数、确定性（同 seed/配置两跑逐字节或容差内）、缺帧/错尺寸 fail-fast。
- 验收：静态场景静态机位 GT 生成；正锚（N 增大残差下降/收敛；identity 复制=0 误差）；反锚
  （少样本/关抖动/混 TAA 会被检出或读数变差）；两跑一致；不改变默认路径/回归锚。
- RTGI 参考 profile（本刀）：工具新增 `--rtgi-profile`（`delivery_1a` / `state_only_k1/k2/k4/k8`
  / 带 spatial / `reuse_k*_h8` 对照）与逐键覆写（`--restir-candidates/--restir-history/
  --restir-spatial/--denoise-shape/--denoise-split-tail`），只覆写 staging `runtime.lua`
  的 rtgi 七键；`split_tail=true ∧ denoise_shape=false` 在工具侧先拒（引擎侧 `requiresFeatures`
  实测也会拒启动）、图里出现预期外去噪/时域 pass 或日志回声与请求不符都 fail-fast；manifest
  记录请求值/日志回声/耗时/原始文件体积。正反锚进 `gt_static_ref.py selftest`（→ `just
  tools-check`）。（推荐 profile 与依据已写入 §3.1。）

#### 1B 动态状态与配对序列（相机/物体运动先行）

- **同状态捕获方案（先实测再定，优先复用）**：
  - 复用 T1 固定步 + T1b `/sim/control` 暂停/单步 + `sim_hash` + 帧驱动纯函数运动源
    （`animation.frame_driven`、`frame_yaw`/`frame_dolly`/`frame_dolly_amplitude`/`period`，
    同帧号同姿态，天然跨进程可复现）；`render_scale` 是创建期量、T3 snapshot/restore 未开工
    ⟹ 候选：① 同进程 dev 参考模式（对同一状态同时/串行渲染 LR 输入 + 高采样参考），
    ② 双进程/双配置按记录的状态轨迹（同帧号/固定步/状态哈希；相机位姿不进 `sim_hash` 需
    一并记）对齐，③ 先只用冻结状态逐帧推进脚本轨迹。实施前做 1 个小实验确认最小改动与状态
    一致性（记录 `sim_hash` + 相机位姿/变换/Z）。
- **动态采集**：脚本化相机运动（平移/旋转/缩放，先复用 `camera.lua` 帧号纯函数）+ 物体运动
  （平移/旋转/骨骼动画 `animation.frame_driven`）先覆盖；物理/粒子后补（物理 `stepFixed` 无
  seed；VFX 有 seed）；每帧固定 `dtSeconds`（**不能读墙钟**；FSR `frameTimeDelta` 是唯一进画面
  墙钟例外，采集模式必须固定 dt 或修它），jitter 相位按既有 Halton/帧号，warmup 帧 W（8–16）
  与训练窗口 T 连续录制；单进程连续多帧 raw 浮点捕获需补 dev-only 通路（见 1A 缺口）。
- **机位来源（不要求用户人工采集）**：先复用仓库已有 bistro/场景机位与画面锚
  （`configs/scenes/*.lua`、`qa/configs/`、`docs/画面基线.md` 的既有机位/锚点）作种子，再在
  种子上用帧号纯函数做程序化运动（yaw/orbit/dolly/推拉）；随机轨迹固定 seed；用户以前采集过
  的 bistro 点位可作种子/验收集，不重复人工采点；人工只在自动轨迹未覆盖的特定失败类型上
  定向补点。
- **覆盖清单**：不同 `render_scale`（1.0/0.75/0.5）、不同速度/方向、disocclusion 新露出、
  薄特征/高频边缘、高光/HDR 亮暗对比、透明/粒子（后续）、静止+运动混合；留出场景/序列。
- **配对序列落盘（不入 git）**：`build/gt_dataset/<seq>/`：
  - `manifest.json`：schema 版本、场景/运动脚本/seed、tick/dt/帧范围（warmup+window）、
    render/upscale 分辨率、`render_scale`、jitter 序列、格式、文件 sha256、状态 hash；
  - `frames/<idx>/inputs/`：upscaler 实际消费输入（按 `docs/FSR输入契约.md`：色链头 pre-upscale
    线性 HDR、深度、速度场、曝光/帧时、jitter、reactive/相关中间量等，能由现有管线直接抓到的
    都存原始浮点/raw）；
  - `frames/<idx>/gt/`：参考 GT（线性 HDR float）；
  - `README`/tools：加载器与 schema 校验（sha/尺寸/帧连续性/warmup 长度/状态一致性检查）。
- 验收：至少静态 + 相机运动 + 物体运动序列（含 warmup 与多帧窗口）可生成与加载；同 seed 两跑
  状态/哈希一致（或按容差说明）；错帧/状态不一致反锚被检出；数据集生成脚本/配置入库、数据
  目录不入库；默认路径无变化。

- 1B 落地（2026-12-31）：选中「双进程按状态轨迹对齐 + 冻结状态逐帧抓 jitter」——LR 进程
  `aa=fsr` + deterministic + dev-only `fsr.fixed_frame_time_ms` 定值（默认 0 = 墙钟逐位不变），
  `/readback frames=W+T` 连拍；GT 进程 `aa=off` + `taa.jitter_only_period` + `rtgi=state_only_k4`，
  `/sim/control paused` 按 LR stepIndex 单步推进并冻结帧驱动相机（`cameraSystem` 3 参重载只在
  暂停 0 步帧冻结；2 参旧路径逐位不变），每状态连拍 N 帧取线性 HDR 均值。输入面白名单扩
  `depth`（主 D32、`d32_sfloat` 容器）与 `ao_applied`（FSR 色链头），`velocity` 用现有基空间
  un-jittered 速度；manifest 增相机位姿/ViewProjection/exposure/fixed frameTimeDelta/逐帧 sha256。
  工具 `tools/gt_dynamic_seq.py`（generate/validate/selftest，5 预设：static / camera yaw /
  camera dolly / 刚体物体 / Fox 骨骼动画 + render_scale=0.75 多分辨率）；状态 hash =
  stepIndex+simHash+相机位姿+曝光+near/far，LR/GT 逐位相等才落盘；验证覆盖缺帧/错尺寸/非有限/
  状态不一致/错配对/关抖动/混时域/错误 profile。数据落 `build/gt_dataset/` 不入 git。

#### 1C 指标与校验工具（复用 `imgqa`，不写临时 Python 指标）

- `imgqa` 新子命令（按 `kdx-diag`，C++ + OpenCV；注册走 `cli_table_*.cpp` + `cli.h`/`cli.cpp`，
  判据登记 `tools/imgqa/data/judgments.lua`）：序列级**读数（report-only）**——逐帧 MAE/L1/
  L2/maxAbs/ULP（线性 HDR 与 tonemap 后可选，明确域）、时域项（用 GT/速度 warp 的帧间差/
  flicker、disocclusion 区域误差、ghosting 读数）、区域热图/JSON 摘要；确定性、可重复。
  ⚠ 沿用 `imgqa` 反模式口径：PSNR/SSIM 不作为交付画质判据（`tools/imgqa/judge.cpp` 已登记），
  训练/验证读数与交付判据分开写。
- 正反锚：identity=0；已知模糊/位移/亮度偏移必检出；冻结历史/错帧配对必被时域项检出；
  `imgqa selftest` 补反锚；测过判据有牙。
- 验收：指标工具与测试入库；`just gates`/`tools-check` 绿（`just tools-check` 含 `imgqa
  selftest`）；读数格式与计划流水账对接。

- **1C 落地（2026-12-31）**：
  - 子命令 `imgqa seq-metrics --seq DIR [--pred DIR] [--mask DIR] [--json PATH] [--per-frame]
    [--sky-threshold 0.9999] [--max-sky-fraction 1.0]`（CLI 契约 `tools/imgqa/cli_table_seq.cpp`；
    纯度量层 `tools/imgqa/seq_metrics.h/.cpp`，manifest/容器 IO 与 fail-fast
    `tools/imgqa/seq_metrics_io.h/.cpp`，仪器/JSON `tools/imgqa/seq_metrics_cmd.cpp`，
    自检 `tools/imgqa/selftest_seq.cpp`）。**dev-only report-only**：只出读数、不判交付画质
    （PSNR/SSIM 不作判据，定义登记 `tools/imgqa/data/judgments.lua` 的
    `seq-metrics-report-only`）。
  - 输入 = `gt-dynamic-seq-v1` 数据集；`--pred DIR` 接阶段 2/3 训练输出帧目录
    （`frame_<idx:04d>.bin` 或 `<idx:04d>.bin`，KDXRAW01 rgba16/rgba32，尺寸 = 输出分辨率）；
    省略 `--pred` = identity 自洽模式（pred = GT，空间误差恰 0、仍出时域/覆盖读数）。
    `--mask DIR` 可选逐帧 r8_unorm 掩膜（非零 = 有效）。
  - 口径（明确域/分母）：全部误差在**线性 HDR（tonemap 前）RGB 域**，alpha 不计，分母 =
    有效像素 × 3 通道；空间读数 `mae` = mean|Δ|、`l1PerPixel` = mean(Σ_c|Δ|)（= 3·mae）、
    `l2` = sqrt(mean Δ²)、`maxAbs` = max|Δ|、`ulpMax` 只在 pred/GT 同标量浮点格式时定义
    （异号/±0 另计 `ulpSignMismatch`，否则 JSON 为 null）。时域项（参考论文 eq.3）用**当前帧
    un-jittered 基空间速度**（velocity `.xy = prev−cur`、`.z` 有效位；render 分辨率自动缩放到
    输出网格）把上一帧双线性 warp 到当前帧：`warpL1` = mean|Δpred−Δgt|（时域 loss 项），
    `updateRatio` = predChange/gtChange（冻结历史≈0、正确更新≈1），`frozenGhostShare` =
    |Δpred|<0.25|Δgt| 像素的 GT 变化能量占比（冻结历史→1），`flickerExcessL1` =
    mean max(0,|Δpred|−|Δgt|)（过更新/闪烁）；`disoccShare`/`disoccMae` = 速度无效或 warp 源点
    出帧区域（只用几何/速度有效性，不用亮度阈值）。JSON schema = `imgqa-seq-metrics-v1`，
    逐帧 + `summary.all` + `summary.window`；同输入两跑 JSON 逐位相同。
  - 天空/几何覆盖（report-only，主依据 = 已入库输入 `depth` d32_sfloat，不新增抓取面）：
    按引擎 far-depth 约定 `depth >= 0.9999` = 天空（`kdx/shaders/velocity.frag.slang` 用
    `depth < 0.9999` 判非天空，多枚 shader 的 `kFarDepth = 0.9999` 同源；`contact_shadow_ss`
    注明 0.9999 而非 ==1.0），逐帧出 `skyPixels/geometryPixels/skyFraction/geometryFraction`，
    汇总出 mean/max/minGeometry 与 `flaggedFrames`；阈值 `--sky-threshold` 可传。
    **筛选策略**：默认 `--max-sky-fraction 1.0` 只点名全天空帧（合理天空背景不误伤，实测
    bistro_static 65.7% 天空不被点名）；盲移动机位覆盖不足的序列用
    `python3 tools/gt_dynamic_seq.py validate <seq> --max-sky-fraction 0.95`（可选，
    默认校验不变、不误报）或 `imgqa seq-metrics --max-sky-fraction 0.95 --json ...` 标出并按帧/
    按序列剔除；覆盖不足时 loss mask 排除天空像素留阶段 2/4（1C 只报告）。
  - 正反锚：`imgqa selftest` 增 `testSeqMetrics`（43 条）：identity 空间误差/ULP 恰 0；
    ±0.1 亮度偏移闭式 0.1；模糊 r=2 > r=1、1px 位移必检出；+0 vs −0 与格式不同 ULP 口径；
    冻结历史（updateRatio=0/frozenGhostShare=1）vs 错帧 ghosting（warpL1>0 而 frozen=0）可区分；
    速度 prev−cur 方向正确时运动条带 warpL1=0；disocclusion 速度无效/出界；全天空帧必被点名、
    65% 天空不误伤、阈值可传；仪器层缺 depth/GT/预测帧、错尺寸、非有限 fail-fast。
    真实序列读数落盘 `build/gt_dataset/seq_metrics_report/`，汇总 →
    `docs/近期实测数据.md` §8。

#### 1D 阶段 1 收口

- 一份「GT 口径 + 序列格式 + 指标定义」短文（可先并入本计划，按 `kdx-doc-placement` 决定
  是否另立文档）；样例序列指纹/小样例用于自检；一次完整静态+动态 GT 生成
  读数（N 收敛、数据量、耗时、状态一致性、正反锚）落盘/汇报。
- 不在本阶段做训练/反向入图；阶段 1 结束停下汇报，再进阶段 2/3。

- **1D 落地（2026-12-31，阶段 1 收口）**：
  - **口径/格式/指标独立规范**：`docs/GT口径与序列格式_规范.md`（GT 定义/参考 profile
    `state_only_k4`、静态参考与动态配对采集、`gt-dynamic-seq-v1` 目录/KDXRAW01/字段/
    stateHash/固定帧锚、校验与 depth 覆盖筛选、`imgqa seq-metrics` 指标定义、1D 样例数据集
    指纹与重开条件）；`docs/技术概念.md` 已加索引。本计划 1A–1C 流水账保留作批次记录，
    现行口径以规范为准。
  - **几何覆盖（不扩场景/预设）**：`tools/gt_dynamic_seq.py` 的既有 5 预设/测试不动；按用户
    澄清（正式训练用 bistro 两场景、避免过度工程），只用 `--scene-profile` 覆写既有
    `bistro_camera` 实测既有几何近景场景：`bistro_exterior_wetground`（画面基线一）天空
    0.0%、`bistro_interior`（画面基线二）2.5%（minGeom 97.4%），对照原 `bistro_exterior`
    宽景 65.7–68.2%；物体/骨骼运动沿用既有 `fox_skeletal`（45.1% 天空可接受，不另造低机位）。
  - **样例数据集**（`build/gt_dataset/`，不入 git；摘要 `build/gt_dataset/1d_summary.json`）：
    静态参考复用 1A `static_ref/profile_sweep/state_only_k4_n32_640`（GT sha
    `af0e6934f333dd4d…`，N16-32 残差 0.002114）；动态样例 W8/T4 N=16 320×180（各
    30,416,640 B / 约 31M）：`bistro_wetground_camera` 78.9 s、
    `bistro_interior_camera` 60.2 s、`fox_skeletal`（1B 既有，1D 复跑逐位同）30.5 s；
    `validate --coverage --max-sky-fraction 0.30`（bistro 两条）与 `0.50`（fox）rc=0、
    反锚 `bistro_camera --max-sky-fraction 0.30` rc=1、`imgqa seq-metrics` identity 全 rc=0
    且两跑 JSON `cmp` 逐位同；既有 `fox_skeletal`/`fox_object` 两跑逐位一致。读数 →
    `docs/近期实测数据.md §9`。
  - 验证：`just gates` 六步绿、`just tools-check` 绿、`just checks --strict` 绿。

### 阶段 2：参数注册表 + 全链梯度体检 + 固定梯度落地

1. **参数注册表（单源）**：现有 5 旋钮 + 候选编译期常量/内联数值（此前已列：`kDisocclusion*`、
   `kThinFeature*`、`kAccumulationQuantizeScale`、`kMotionDivergence*`、`kLumaInstability*`、
   `kRgbToLumaWeights`、`kReconstructedDepth*`、`kShadingChangeSamplePow`、accumulate/reactivity
   内联数值等）统一登记：名称、分组/pass、默认值、合法域、存储位置（CB/参数缓冲）、可导分类
   （光滑/折点/硬门/量化/索引/位技巧）、是否首期训练。**不逐个加配置键**。
2. **全链梯度体检（dev-only）**：把 `tools/fsr_own_grad` 从「孤立纯函数代表」扩到**8 pass 全链
   / 代表性输入**：对每个首期参数做 `bwd_diff` 解析梯度 vs 有限差分（选代表像素/帧，避开/
   专门覆盖折点），报告每个参数是否非零、经过哪些门/饱和区、期望分类。正反锚：改前向式/去掉
   一刀梯度必红；零梯度参数显式列出（不是静默）。
3. **固定梯度落地与表**：8 pass 每个 `no_diff` 点逐条落表（位置、前向保持、反向代理、
   理由、是否参数必经）；补/修 shader 标注与注释使与表一致；前向零改动；无 A1→B 降档。
4. 若体检发现某个必要参数梯度恒 0：先尝试连续参数化/换等价的平滑路径表达（不改前向语义），
   仍不行才提「光滑代理 + 退火 + A1→B 预算」的独立决策，不静默改前向。

**验收**：全链梯度体检表（正反锚）；5 旋钮（及首期参数）解析 vs 差分通过；8 pass 非可导点
表完整；默认前向/现有 oracle 逐位不变。
- **阶段 2 落地（2026-12-31）**：
  - **参数注册表（单源）**：`kdx/base/upscale_param_registry.cppm`（接口）+
    `kdx/base/upscale_param_registry_impl.cppm`（表/查询，kdxbase 零设备），**77 项**：5 旋钮
    + sharpness + enableSharpening + `upscale_common.slang` 全部具名常量 + accumulate/reactivity
    内联数值 + 局部索引/阈值。每项含名称/组(pass)/存储(当前 push/rcasConfig/dispatch/shader 常量)/
    可导分类(光滑/折点/硬门/量化/索引/位技巧/常量)/是否首期训练/合法域/默认值/源码锚与公式；
    5 旋钮默认直接引用 `FsrTuning{}`/`UpscaleTunables{}`，shader 常量由单测逐条做源码锚+公式
    数值对账。**不新增 `fsr.tunables` 键**；单测 = `tests/test_upscale_param_registry.cppm`
    （5 用例 / 7303 断言，含域/唯一性/源码对账/完整性/正反例；变异红线见文件头）。
  - **全链梯度体检（dev-only）**：`tools/fsr_own_grad/upscale_grad_probe.slang::probeFullChain`
    覆盖 8 pass 数学链（代表性双像素 + 两帧累积；准备/luma/明暗/反应性/亮度不稳定/累积/RCAS
    全部接入），`tools/upscale_grad_check.py` 编排（`just upscale-grad-check` rc=0）：6 参数
    （5 旋钮 + sharpness）解析梯度 vs 独立 f64 参考中心差分全部 PASS，最大误差 6.93e-9
    （vel -2.619425e-03 vs -2.619424e-03；react -4.149782e-03 vs -4.149781e-03；
    shading -3.847606e-03 vs -3.847603e-03；added +9.440936e-03 vs +9.440932e-03；
    minDisocc +2.622966e-03 vs +2.622967e-03；sharp -1.565974e-02 vs -1.565975e-02；
    primal 0.0661519468 vs 0.0661519621），全部非零、`zeroGradientParams=[]`；
    `nonDifferentiableParams` 显式列 `enableSharpening`（宿主硬门）与固定点/存储 STE 范围。
    新增反锚：全链前向篡改（accumulate 0.5→0.6）必红、去掉 velocityFactor 一刀梯度必红；
    原 36 例 + 坏梯度/篡改反锚 + bug 探针保持。报告落 `build/fsr_own_grad/gradient_report.json`。
  - **固定梯度表**：`docs/FSR纳入自身_规范.md §3.4`（8 pass 非可导点逐条：位置/前向保持/
    代理/理由/参数必经）；各 shader 头注补一段固定反向代理口径并与表一致。前向表达式与操作数序
    逐位保持（只改注释；另把 accumulate initPassData 的内联 `100.0` 换成同值
    `kAccumulationQuantizeScale` 清重复源）；无 A1→B 降档。`just reflect` 后仅
    `kdx/generated/reflection_manifest.txt` 哈希更新，生成码位级不变。
    独立前向证据：`just fsr-own-oracle-gpu` rc=0（3 设备 × 5 场景 A1/A0 全 PASS + 两跑确定性 +
    反向锚 17/17）。

### 阶段 3：Lua 图计划 + C++ 可微原语 + 反向入图/参数梯度缓冲（K=1 先通）

> 架构级契约已由用户 2026-12-31 确认（§3.10）：Lua 图计划 + C++ 可微原语；前向/反向分段，
> 前向 plan 迁 Lua 给单一归属。分两刀，各自可验证/commit。

#### 3A：自家上采样前向 plan 迁 Lua（交付行为不变）

1. **生产 owner 迁 Lua**：`planUpscaleOwn` 的 8 pass/23 附件/tonemap redirect 形状迁到 Lua plan
   （同 `kdx/data/plans/water_plan.lua` 形态，对象 builder + 生成 `rg.*` 常量；文件名 3A 落地时定）；catalog 仍由
   C++ 登记 `providesPasses`/`providesAttachments`；生产静态表移除 `aa.fsr → planUpscaleOwn`，
   C++ plan 只留测试 oracle（一个特性只能有一个 owner）。幂等/互斥/锚点拒绝面在 Lua plan 保持
   与 C++ oracle 同码。
2. **Lua graph API 扩面**：核对 8 pass 用到的全部附件属性/usage/预留 1×1/reserved 描述在对象
   builder 是否已可达；缺的按 `tools/lua_graph_plan_api.hpp` + 手写 builder 补，跑
   `just lua-graph-api` 提交生成物；`just lua-graph-api-check` 绿，数据档无裸字符串。
3. **provider 装载**：`LuaPlanProvider` 加 upscale plan loader（或通用按 feature 装载），挂到
   `RgGraphAssemblyContext::planProvider` 且 shared_ptr 随 seed 保活；门开但脚本装载失败 =
   拒启动，不回落 C++（同 water 规矩）。
4. **验收**：Lua 与 C++ oracle 落图摘要/形状逐项相同（附件 23/pass 8/边/清值/store/顺序）；
   `aa=fsr` 默认前向逐位不变（`just fsr-own-oracle-gpu`、smoke/截图锚、`just gates` 六步）；
   交付图不含训练/反向节点。
5. **文档退场（✅ 已完成，2026-12-31 后续刀）**：按 §3.10 三份历史文档已定稿删除——
   `git:docs/Lua渲染图_提议`、`git:docs/Lua渲染管线_水面试点`、`git:docs/渲染图重构_长程计划`；
   承重规则已迁 skill `kdx-render-feature` §0.4/§1.6 与 `docs/还债总账.md` 债-238–241；
   `docs/技术概念.md` 索引与全部仓内引用已更新，`just checks --strict` 绿。

- **3A 落地（2026-12-31，前向 owner 迁 Lua；文档退场随后续刀已完成）**：
  - **生产 owner**：新增 `kdx/data/plans/upscale_own_plan.lua`（对象 builder + 生成 `rg.*`
    常量，顶层只定义函数 + return，零副作用），是 `aa.fsr` 前向的唯一生产 owner；8 pass /
    23 附件 / tonemap redirect / ping-pong readWrite / load-store / 幂等与拒绝面与 C++ oracle
    `planUpscaleOwn` 逐字段同形。`render_graph_feature_compiler_plans.cppm` 生产静态表移除
    `aa.fsr → planUpscaleOwn`；`planUpscaleOwn` 只保留测试 oracle（不在生产表可达）。catalog
    `aa.fsr` 的 provides 不变。
  - **Lua API 扩面**：`tools/lua_graph_plan_api.hpp` 给 `AttachmentBuilder` 补
    `extent(w,h)` / `extent_base(RgAttachmentExtentBase)` / `mip_levels(n)` /
    `storage_mip_chain(transfer_dst)`（storage|sampled[+transferDst] + per-mip storage/全 mip
    sampled 描述符链）；新增 `RgAttachmentExtentBase` Scalar 与 prelude `rg.extentBase`。
    `just lua-graph-api` 重生成 bindings / stub / meta（词表无漂）；手写 `state.Method` 行 0。
    附件 builder 方法体按职责拆到 `lua_graph_plan_builder:attachment` 实现分区
    （`kdx/scene/lua_graph_plan_builder_attachment.cppm`，主接口保留类声明 ⟹ 公开面与 import
    闭包不涨；触发 = 3A 补属性后主接口越过 500 代码行护栏）。
  - **provider 接线**：`main_graph.cppm::loadPlanProvider` 在 `runtime.aa == fsr` 时以
    `aa.fsr` 装载 `data/plans/upscale_own_plan.lua`（与 water/vfx 同 provider，多 host）；
    `assembleGraph` 经 `RgGraphAssemblyContext::planProvider`（shared_ptr 随 seed 保活）。
    门开但脚本装载失败 = 抛启动错误，不回落 C++。`cmake/KdxRuntimeAssets.cmake` 的
    `LUA_PLAN_SOURCES` 加该文件（拷到 `build/kdx/data/plans/`）。
  - **测试**：新增 `tests/test_upscale_plan_lua.cppm`（真生产脚本经真 `LuaPlanProvider` 与
    C++ oracle 在真 deferred+velocity 图上 op 逐字段/摘要/diff/编译零警告等价；23 附件规格与
    SPD 9 枚描述符链、8 pass 顺序与读写边、ping-pong readWrite、load/store、tonemap redirect；
    幂等/互斥/缺 tonemap/色输入/depth/velocity 同码拒绝；静态表移除 + 坏 provider 不回落；
    catalog provides 23/8 与真装配；交付图无训练/反向节点；反锚变异 3 例：改错 usage / 改错锚 /
    删 rcas 节点必判不等）。既有测试夹具补 oracle / 真脚本（assembly、order、vfx、water），
    `test_render_graph_feature_compiler.cppm` 的两条旧静态表断言改成测试 provider 挂
    `planUpscaleOwn` oracle（保留既有 WIP 注释）。
  - **读数 / 命令**：
    - `just lua-graph-api-check` rc=0（逐字节一致 + 注解 + 数据档 lint 0 违规）。
    - `just fsr-own-oracle-gpu` rc=0（3 设备 × 5 场景 A1/A0 全 PASS + 两跑确定性 + 反向锚
      17/17）。
    - `just smoke --aa fsr` PASS errors=0 warnings=3（画面纯黑 0.075%）；截图锚（1280×720）
      `aa_fsr_spatial` md5 `5e6e3c4b30d3c0bcb3764b328184b3ad`、`aa_fsr_spatial_075`
      `ac3dd5f9a9abfdd581dccded2b634c7f`、`aa_fsr_ssr` `0ee7deb4d807e1a531cad48977fc36d0`
      与改前逐位相同（`aa_fsr_temporal` 时域档不保证跨进程逐位）。
    - `just test` rc=0（2638 例 / 445477 断言，两轮一致）；`just gates` 六步中 build /
      test / tools-check / rtgi-gate-on / velocity-check rc=0（`checks --strict` 当时因并发 WIP
      的 `docs/还债总账.md` 反引号指针红；已改为普通文本并复跑 rc=0）。
  - **文档退场（2026-12-31 后续刀，已完成）**：三份历史文档已定稿删除（原文
    `git:docs/Lua渲染图_提议` / `git:docs/Lua渲染管线_水面试点` / `git:docs/渲染图重构_长程计划`）；
    承重规则 → skill `kdx-render-feature` §0.4/§1.6 与 `docs/还债总账.md` 债-238–241；
    退役名已登记 `tools/checks/config.py` 的 `RETIRED_DOC_NAMES`。

#### 3B：训练子系统 + 可微原语 + K=1 闭环

1. **训练子系统与图特性双闸**：新增可插拔子系统 `training`（`supportedSubsystems` +
   `main:subsystems` 分发 + dev-only `configs/subsystems.lua` 声明；未声明零注册/零缓冲/零帧
   钩子）；能力位 + catalog 训练特性，Lua plan 仅训练模式追加 loss+reverse 段，复用 `aa.fsr`
   同一份前向段；交付图 golden 守住无反向节点。
2. **参数缓冲单源**：新增 Slang 契约 `UpscaleTrainableParams`（首期 6 项；scalar layout；生成
   C++/shader 绑定/偏移；注册表 storage 迁参数缓冲）存 GPU 实际消费值；`sharpness` 主机 `exp2`
   单源 + 链式法则；`enableSharpening` 宿主硬门；对应 pass 改读参数缓冲，其余常量仍 push；交付
   同值初始化 → 前向逐位不变；写者互斥（交付 `fsr.tunables` 活值写；训练优化器写，训练中热重载
   不静默覆盖）。
3. **可微原语与反向图**：loss pass（读前向输出 + 训练期上传的 `gt-dynamic-seq-v1` GT 附件 →
   `dL/dout` 邻接 + loss 标量/部分和）；每可微 pass 的手写图级 adjoint（资源邻接、STE/stop-grad、
   参数梯度写；局部连续数学优先 `bwd_diff` + 薄包装，逐 pass 记录选择）；原语契约表 + 反向
   完备性校验。图顺序 forward → loss → reverse。
4. **资源/屏障/确定性**：参数/`dParams`/归约缓冲走 `RgAttachmentKind::buffer` + 注册表尺寸 +
   图发 buffer barrier（扩 `RgBufferBarrierPlan`）；邻接/梯度图像走图属 offscreen image；buffer
   清零 action 进 clear/reset 表；确定性归约 = 块固定槽位部分和 → 二段固定顺序（无浮点原子加）。
5. **K=1 闭环**：history detach（图边/plan 层不建 history adjoint 边，断言梯度不回传）；host
   优化器一步（小 host-visible 缓冲/fence 读回，SGD/Adam 可替换）；反向梯度与有限差分/CPU 探针
   在 GPU 夹具对拍；候选参数另落文件，不改 `runtime.lua`/交付默认。

**验收**：反向 pass 真在图上跑（不是图外夹具）；参数梯度正反锚 + 反向完备性校验；K=1 单步
训练可复现（两跑同梯度/同 loss 在容差内）；单帧过拟合/一个训练步 loss 下降；交付默认前向逐位
不变；`just gates`/`upscale-grad-check`/`fsr-own-oracle-gpu`/smoke 回归绿。

- **3B-1 落地（2026-12-31，参数缓冲单源 + 前向读迁移 + 图 buffer 屏障基础；不含 loss/反向/
  训练子系统生命周期）**：
  - **契约/生成物**：`kdx/shaders/upscale_params.slang` 新增 `UpscaleTrainableParams`（scalar
    layout 36B = 5×float + `uint rcasConfig[4]`）；`upscale_trainable_params_schema.lua` 经
    `just reflect` 生成 `upscale_trainable_params_types_generated.cppm`（逐字段 `offsetof`
    static_assert，不手抄 offset）。GPU 缓冲存实际消费值：5 旋钮 + 主机 `upscaleRcasConfig`
    的 rcasConfig（`sharpness` 保持主机 exp2 单源，反向走链式法则）；`enableSharpening` 仍宿主
    硬门不进缓冲；其余 71 项常量不动。`upscale_param_registry` storage 迁
    `trainableParamBuffer`、源码锚迁新契约（首期 6 项/域不变、不新增 `fsr.tunables` 键）。
  - **前向读取替换**：`prepare_reactivity` / `accumulate_sharpen` / `rcas` 三个 pass 经
    `[[vk::binding(N)]] StructuredBuffer<UpscaleTrainableParams> g_trainableParams` 从参数缓冲
    读 5 旋钮/rcasConfig；对应 push 字段移除（`UpscalePrepareReactivityPush` 76→60B、
    `UpscaleAccumulateSharpenPush` 104→96B；`rcas` 无 push constant，从 compute-push 名单
    移出，生成物 57 枚）；其余 push 字段保留。`kdx/base/upscale_trainable_params.cppm` 提供
    主机打包/字节数/逐位比较（`UpscaleTunables`/`UpscaleFrame` 同源单测）。
  - **资源/屏障**：参数缓冲 `RgAttachmentKind::buffer`（图资源 `upscale_param_buffer`，
    resident；owner 运行时经 `registerBufferAttachment` 供给生成契约 `sizeof`，host-visible +
    STORAGE 槽 + `registerBufferHandle`）；Lua 前向 plan / C++ oracle / catalog provides 同步
    24 附件 + 3 条 storageRead 边；图在首个读者（`prepare_reactivity`）前产一条
    `RgBufferBarrierPlan`（hostWrite→computeRead，经现有外部 buffer 屏障注入），节点体不私下
    发屏障。装配层 barrier 派生拆到 `render_graph_assembly_buffers.cppm`（`:buffers` 分区）。
  - **写者口径**：本刀唯一写者 = `UpscaleOwnRuntime::syncTrainableParams`（帧边界 `fsr.tunables`
    活值同值写，逐位未变零操作；非法热重载档解析期被拒 → 旧值保留）；训练优化器写者下一刀，
    训练中热重载不静默覆盖先落注释/契约。
  - **验证**：`just reflect` 生成物入库；`just lua-graph-api-check` rc=0；`just fsr-own-oracle-gpu`
    rc=0（3 设备 × 5 场景 A1/A0 全 PASS + 两跑确定性 + 反向锚 17/17）；`just upscale-grad-check`
    rc=0（36/36 + chain 6/6）；`just smoke --aa fsr` PASS（errors=0 warnings=3，纯黑 0.075%）；
    截图锚（1280×720）`aa_fsr_spatial` md5 `5e6e3c4b30d3c0bcb3764b328184b3ad`、
    `aa_fsr_spatial_075` `ac3dd5f9a9abfdd581dccded2b634c7f`、`aa_fsr_ssr`
    `0ee7deb4d807e1a531cad48977fc36d0` 逐位不变；单测更新参数注册表/映射/热重载/绑定/边/
    barrier 正反锚（含参数缓冲无 storageRead 读者拒绝对照）。

- **3B-2a 落地（2026-12-31，可插拔训练子系统 + `upscale.train` 双闸 + 占位 loss/dL/Gt/归约
  最小原语；不含反向 adjoint/dParams/优化器/K=1 训练步）**：
  - **训练子系统（dev-only，默认零挂载）**：`subsystem_manifest` 登记 `training`
    （requiresConfig=true，配置入口 `training.lua`）；出厂 `configs/subsystems.lua` **不声明**
    ⟹ 零注册/零缓冲/零帧钩子/零特性。`configs/training.lua` 模板 `enabled=false`；
    `runtime_config:training` 分区严格解析 `{enabled, dataset, frame_index, loss}`（未知键/
    类型错/`enabled=true` 缺 dataset/非 l2 = `ConfigLoadFailed`，不新增 `fsr.tunables` 键）。
    `subsystemTrainingActive` = 声明 ∧ enabled；`main:scene_world` 把 ctx 放进 registry、
    能力键 `RgCapabilityKey::upscaleTraining` 与 `builtinIntent(..., trainingActive)` 共用这条判据；
    `wireSubsystemsAfterRenderer` 仅在激活时回显一次。
  - **双闸图特性 `upscale.train`**：catalog 申报 `after/requiresFeatures={aa.fsr}` +
    `requiresCapabilities={fsrUpscaler, upscaleTraining}` + provides 3 pass（`training_gt_upload`
    / `training_loss` / `training_loss_reduce`）/6 附件（4 图：`training_gt`、`training_dloss`、
    `training_loss_partial` 输出分辨率 rgba32_sfloat，`training_loss_readout` 1×1 镜像；
    2 buffer：`training_gt_buffer` resident、`training_loss_scalar` 16B）。交付 `aa=fsr` 图
    （训练未激活）不含任何训练节点/资源；训练激活而能力缺 = `capabilityMissing`，aa != fsr =
    `missingFeature`（结构化拒绝）。无 Lua provider 时静态表返回 `legacyNotPlanned` 响亮拒绝。
  - **Lua plan owner**：`kdx/data/plans/upscale_train_plan.lua`（对象 builder；幂等、不复制前向
    8 pass、缺前向/`upscale_out`/tonemap 结构化拒绝）；三条 pass 依次插在 `tonemap` 前 =
    前向 `upscale_rcas` 之后：`training_gt_upload`（8×8，imageExtent = `training_gt`，buffer→GT）
    → `training_loss`（16×16，imageExtent = `training_dloss`，读 `upscale_out`+GT，写 dL 与
    `training_loss_partial[gx,gy]` 固定槽位）→ `training_loss_reduce`（1×1 bodyOwned，固定顺序
    二段归约写 `training_loss_scalar` buffer + `training_loss_readout` 1×1 镜像）。
    GT 宿主上传 `training_gt_buffer` 的 hostWrite→computeRead 屏障由图计划派生
    （`planTrainingGtBufferBarrier`，锚点 = `training_gt_upload`），不由节点体私下发。
  - **占位 loss（可替换原语，与正式 loss 隔离）**：线性 HDR **RGB** L2（alpha 忽略）：
    `L = Σ_{p,RGB}(out−gt)² / (3WH)`、`dL/dout = 2(out−gt)/(3WH)`（alpha=0）；块部分和/标量
    无 float 原子、固定树形/固定顺序两段归约；无 clear（每帧全量覆写被归约槽位）。shader 头
    注释保留天空掩膜/时域项/正式 loss 替换挂点。GT 由 `training_dataset`（kdxbase，manifest +
    KDXRAW01 `rgba32_sfloat`）读取，尺寸/格式/非有限 fail-fast；节点体
    `registerTrainingBodies`（`training_pass` 接口 + `:impl` 实现分区）在声明与激活下才
    分配 GT 缓冲/scalar 缓冲/4 图槽/3 shader object。
  - **readback/观测**：raw `/readback` 白名单追加 `upscale_out`/`training_gt`/`training_dloss`/
    `training_loss_readout`（19→23，`kFloatRadianceLog` 档；`frame_capture_impl` 编译期名/格式
    对账）；`training_dataset` 单测 + `test_training_config/graph` 正反锚。
  - **配置/命令与读数（实测）**：
    - 配置：dev 目录在 `subsystems.lua` 显式加 `{ name = "training", config = "training.lua" }`
      且 `training.lua` 写 `enabled = true, dataset = "<gt-dynamic-seq-v1 目录>", frame_index = 0,
      loss = "l2"`；出厂 `configs/subsystems.lua` 保持不声明。
    - 命令：`just config` rc=0 → `just reflect` rc=0（含 `training_contract_types_generated` 与
      3 枚 push 结构）→ `just lua-graph-api` / `--check` rc=0 → `just build` rc=0 → `just test`
      rc=0（2654 例 / 446561 断言，两轮一致；含 `test_training_config`、`test_training_dataset`、
      `test_training_graph`、`test_raw_image`、`test_subsystem_manifest` 及
      `test_compute_bindings`/`test_compute_push_layout` 更新后的 57 shader / 60 push 锚）。
    - GPU 夹具：`python3 tools/training_loss_check.py --selftest` rc=0（阳性 2 + 反锚 3：
      错 GT/dL 符号翻转/状态缺 loss pass）；`python3 tools/training_loss_check.py` rc=0（headless
      320×180，`aa=fsr`，帧 9）：GPU loss `0.231164783239...` vs CPU `0.231164793947...`
      （abs diff `1.07e-8`，sumSq diff `2.96e-3` / relative ~7.4e-8）；dL/dout 全分量
      max abs diff `1.61e-12`、0 超容差分量；两跑 `training_loss_readout`/`training_dloss`/
      `training_gt`/`upscale_out` SHA256 逐字节一致（`dloss_max_abs_diff=0`），
      `training_gt` 与合成 GT 逐位一致；`/state` 能力段确认 3 条训练 pass + 6 训练附件。
      落盘读数 `build/training_fixture/readings.json`、`engine_run1.log`/`engine_run2.log`、
      逐帧 `run{1,2}/manifest.json` + `tr_*.bin`（不入 git）。
    - 回归锚（实测）：`just gates` 六步全绿 rc=0（build / test / tools-check /
      checks --strict / rtgi-gate-on / velocity-check）；`just smoke --aa fsr` PASS
      errors=0 warnings=3；`aa_fsr_spatial` md5 `5e6e3c4b30d3c0bcb3764b328184b3ad`、
      `aa_fsr_spatial_075` `ac3dd5f9a9abfdd581dccded2b634c7f`、`aa_fsr_ssr`
      `0ee7deb4d807e1a531cad48977fc36d0` 与 3B-1 逐位相同；`just fsr-own-oracle-gpu` rc=0
      （3 设备 × 5 场景 A1/A0 全 PASS + 两跑确定性 + 反向锚 17/17）。出厂
      `configs/subsystems.lua` 未声明 `training`（`git diff` 空、文件内无该条目）。
  - **残余/下一刀**：反向 adjoint pass / 邻接与 `dParams` 梯度缓冲 / 参数缓冲清零 reset 表 /
    优化器与 K=1 训练步 / TBPTT 窗口；本刀只交付 loss 段与可替换占位 L2/dL/dout 原语；GT 缓存
    缓冲现为映射 host-visible（每帧图发 hostWrite→read 屏障），正式训练优化器写者接入时再按
    训练步同步口径收紧；`training_loss_partial` 当前占输出分辨率（固定槽位未压缩，4K 下未来
    可改 ceil(W/16)×ceil(H/16) 小图）。

- **3B-2b-1 落地（2026-12-31，dParams 契约/缓冲/镜像 + rcas adjoint 原语 + raw FD 夹具；
  非 rcas 7 pass 反向 / 优化器 / TBPTT / 完备性校验下一刀；raw FD 4 阶中心差分对拍已通过）**：
  - **梯度契约/缓冲单源**：`upscale_params.slang` 新增 `UpscaleTrainableParamGrads`（scalar
    layout 36B：5 旋钮梯度 + `rcasConfigGrad[4]`；与 `UpscaleTrainableParams` 逐字段对齐），
    `upscale_trainable_params_schema.lua` → `just reflect` 生成 C++ struct + 逐字段 offsetof
    static_assert（不手抄）。`kdx/base/upscale_trainable_params.cppm` 增 bytes / 逐位比较
    （覆盖全部 9 字段含 `rcasConfigGrad[3]`）/ 3×1 读出往返 / GPU 消费值→语义梯度换算
    （`sharpness = rcasConfigGrad[0] * 2*ln2*s`，`s` 取参数缓冲真实消费位）；`test_upscale_params`
    增单测（含 9 字段逐项变异）。
  - **训练图资源/形状**：新增图属 image `training_rcas_dinput`（全分辨率邻接）、
    `training_dparams_partial`（块固定槽位）、`training_dparams_readout`（3×1 镜像）；buffer
    `training_dparams`（36B，非 resident；写者 `training_dparams_reduce`，图内无读者，宿主
    读回在帧完成后/夹具读 3×1 镜像，不发图 buffer barrier）；两个新 compute pass 进
    catalog/pass_vocabulary/lua plan/catalog provides（provides = 5 pass/10 附件）。
    `upscale_train_plan.lua` 在 loss 段后依次追加：`training_gt_upload` → `training_loss` →
    `training_loss_reduce` → `training_rcas_adjoint`（16×16，sizeFrom=`training_rcas_dinput`）→
    `training_dparams_reduce`（1×1 bodyOwned）→ `tonemap`；交付 `aa=fsr` 图仍零训练节点/资源。
  - **rcas adjoint（图内 compute）**：`upscale_math_rcas.slang` 新增 `[Differentiable]`
    `upscaleApproxReciprocalDeriv`：前向逐位等于 `upscaleApproximateReciprocalMedium`（表达式/
    操作数序相同，straight-through 只加 `(value-v)*d=0` 项）；反向 = **对实际前向近似倒数函数
    的确定性中心差分导数** `d=(approx(v+h)-approx(v-h))/(2h)`（`h=abs(v)*1e-4`，v=0 取 1e-6，
    不跨零/不除零/避免 NaN/Inf），替换 `upscaleRcasNoiseFactor` / `upscaleRcasResolve` 两处
    `no_diff`；`docs/FSR纳入自身_规范.md §3.4` 两行同步。`training_rcas_adjoint.comp.slang`
    用薄包装 `trainingRcasFilter` + `bwd_diff`（本机 slang 2026.22.1；保留薄包装规避 pin
    2026.16 bug），从 `training_dloss` 种子按输入像素 gather 5 个输出位置（无 float 原子），
    cfg 梯度中心位置累加一次；16×16 块固定树归约写 partial 3 槽位。前向 rcas 输入按
    `UpscaleOwnRuntime` 与训练段共享的 `UpscaleFrameParityState` 选 `internal_upscaled_1/2`
    相位槽（双相位各烘一 shader object）；读 `upscale_default_exposure` 与
    `upscale_param_buffer`；`training_dparams_reduce.comp.slang` 固定顺序归约 → buffer + 3×1
    镜像。`/readback` 白名单只追加 `training_dparams_readout`（23→24，三处同步 + 测试）；不读
    `internal_upscaled_1/2`。`fsr.tunables` 增 `sharpness`（默认 0.2 不变；`FsrTuning`/解析/
    键表/`/state`/rpc schema 同步），前向逐位不变。`tools/upscale_grad_check.py` 独立参考同步改
    为实际近似倒数函数的中心差分导数（基点线性化），`just upscale-grad-check` 仍全过。
  - **真 GPU 夹具/读数（raw GPU loss 4 阶中心差分为主判据）**：
    `tools/training_rcas_grad_check.py`（stdlib-only；`--selftest` 阳性 1 + 反锚 4：dL 符号翻/
    零梯度/删 adjoint pass/链式因子错，rc=0）。320×180 headless `aa=fsr` + training；sharpness
    0.0/0.1/0.15/0.2/0.25/0.3/0.4（staging `runtime.lua` 直写 `fsr.tunables.sharpness`）；读
    GPU loss 与 `training_dparams_readout`：base loss `0.2311647832`、s0 `0.2311627418`、
    s1 `0.2311641276`、s3 `0.2311969399`、s4 `0.2313001603`；base
    `rcasConfigGrad[0] = 0.0002302083`；主机链式 `dL/dsharpness = 0.0001052758` vs **raw GPU
    loss 4 阶中心差分（5 点 h=0.1）** `0.0001042336`：abs diff `1.04e-6`、rel `0.99%`
    （limit `2.21e-6`，rel_tol 2% + abs_tol 1e-7）→ PASS；`diagnostic3pt±0.05` =
    `0.0001302361`（diff `2.50e-5` / rel 19.2%，量化+曲率残差，如实记录不参与主判据，解释了
    升 4 阶+大 h 的量化排查）。非 rcas 字段全 0；base/base2 两跑全部附件 SHA256 逐位一致。
    读数 `build/training_fixture_rcas_grad/readings.json`（`rawFDCheck.pass=true`）。
  - **验证**：`just reflect` / `just lua-graph-api-check` rc=0；`just gates` 六步 rc=0（test
    2655 例 / 446697 断言两轮一致）；`just fsr-own-oracle-gpu` rc=0（15 组 A1/A0 全 PASS +
    两跑确定性 + 反向锚 17/17，证明 `upscaleApproxReciprocalDeriv` 前向逐位不变）；
    `just upscale-grad-check` rc=0（36/36 + chain 6/6：Python 参考同步为实际近似倒数函数中心
    差分导数）；`just smoke --aa fsr` rc=0（errors=0 warnings=3，纯黑 0.075%）；三张 1280×720
    截图锚逐位不变：`aa_fsr_spatial` `5e6e3c4b30d3c0bcb3764b328184b3ad`、`aa_fsr_spatial_075`
    `ac3dd5f9a9abfdd581dccded2b634c7f`、`aa_fsr_ssr` `0ee7deb4d807e1a531cad48977fc36d0`；
    `python3 tools/training_loss_check.py` rc=0；`training_rcas_grad_check.py --selftest` rc=0；
    真跑 rc=0。
  - **残余/下一刀**：其余 7 pass 反向 + 消费 `training_rcas_dinput`、K=1 优化器/TBPTT、反向
    完备性校验、`training_dparams` 宿主读回/优化器写者同步口径。夹具主判据用 4 阶 5 点
    （h=0.1）规避 rgba16 输出量化 + 曲率；3 点 ±0.05 残差 rel 19.2% 作为量化排查诊断保留在
    readings（不参与判据）。

- **3B-2b-2a 落地（2026-12-31，pass 7 `upscale_accumulate_sharpen.comp.slang` 纯算术下沉
  到可 import 的 `upscale_math_accumulate.slang`，前向逐位不变；不含 pass7 adjoint/图新节点）**：
  - **下沉函数（全标 `[Differentiable]`，前向表达式/操作数序与操作数类型逐位保留）**：
    `computeKernelBiasWeight`（含 `min(1-discoc*0.5, min(1-shading, saturate(fHistoryWeight*5)))`）
    / `computeKernelBias`（`computeMaxKernelWeight` + min 边界 + lerp）、
    `accumulateUpsampledSample`（Lanczos 权重累加色/权重）、
    `computeUpsampledBoxSampleWeight`（`exp(kRectificationCurveBias*dot)*onScreen`）、
    `normalizeInitialUpsampleSample`（首样本 tonemap 往返）、
    `finalizeUpsampledColorAndWeight`（盒方差 + 权重保护门 + 归一化/平均权重/clamp + 首样本分支）、
    `applyReprojectedHistoryColor`（deltaPreExposure/exposure + YCoCg + fLock）、
    `computeHrUv` / `computeLrUvJittered` / `computeReprojectedHrUv`（initPassData UV 纯算术）、
    `computeAccumulationQuantizeGate`（`no_diff(round(acc*kAccumulationQuantizeScale))>1` stop-grad）、
    `unexposeHistoryColor`（除曝光 + `max(0)`）；既有 `lanczos2Resample` /
    `computeMaxKernelWeight` / `computeBaseAccumulationWeight` / `updateLockStatus` /
    `upscalePrepareColor` / `rectifyHistory` / `accumulateColorAndWeight` 保持。
  - **仍留绑定层（stop-grad/常数，未搬）**：纹理 reading（`Load`/`SampleLevel`/`loadHistory`/
    `loadInputColor`/`getMotionVector` 整数截断/`clampCoord`）、`historySample` 采样壳（含
    frac/clamp/`no_diff(floor)`，fp16 `historySampleFp16` 同）、`computeUpsampledColorAndWeight`
    的 floor/整数偏移/`flipRow`/`flipCol`/`isInitialSample` 谓词/`ClampLoad`/`IsOnScreen`、
    `initPassData` 的 `IsUvInside`/`==0` 门、`accumulateKernel` 分支与写回 internalUpscaledColor
    rgba16 / newLocks r8（存储量化 STE）；下一刀手写 pass7 adjoint 时这些点按 §3.4 固定代理。
  - **可微探针**：`tools/fsr_own_grad/upscale_grad_entry.comp.slang` 加新下沉函数薄包装 +
    `gdKernelBiasChain`（velocityFactor→fHistoryWeight→kernelBias/Lanczos→upsample 累加/finalize
    →accumulateColorAndWeight→输出）经 `bwd_diff` 编出 SPIR-V（216964 B，sha
    `c9021dc23f7d3326`）；`upscale_grad_probe.slang` 加 `probeKernelBiasChain` / 导出
    `upscale_probe_36`，`tools/upscale_grad_check.py` 独立 f64 参考 + 非零/有限锚：
    case 36 primal_err 3.804e-09 / max_grad_abs 6.594e-08，6 梯度全有限、
    velocityFactor_grad = `-9.040784e-03`、非零 4/6（disocclusion/shadingChange 走 history
    支路为 0 属预期）；`just upscale-grad-check` rc=0（37/37 + chain 6/6 + 反锚①-④ +
    bug 探针 PASS）。
  - **前向零改证据**：`just fsr-own-oracle-gpu` rc=0（3 设备 × 5 场景 15 组 A1/A0 全 PASS +
    两跑确定性 + 反向锚 17/17；accumulate_sharpen 层 39/39 逐字节相等）；
    `just smoke --aa fsr` PASS errors=0 warnings=3（纯黑 0.075%）；三张 1280×720 截图锚逐位不变：
    `aa_fsr_spatial` `5e6e3c4b30d3c0bcb3764b328184b3ad`、`aa_fsr_spatial_075`
    `ac3dd5f9a9abfdd581dccded2b634c7f`、`aa_fsr_ssr` `0ee7deb4d807e1a531cad48977fc36d0`。
  - **契约/门禁**：参数注册表 3 条 kernelBias 内联数值源码锚迁
    `upscale_math_accumulate.slang`（`computeKernelBias`/`computeKernelBiasWeight`）；
    `just reflect` 更新 `reflection_manifest.txt`（哈希变、生成码不变）；`just gates` 六步 rc=0；
    `just lua-graph-api-check` rc=0；`docs/FSR纳入自身_规范.md §3.4` pass7 行号/函数名同步。
  - **残余/下一刀**：pass7 手写 adjoint（读取层/坐标/门 stop-grad + 上述纯数学段前向单源复用，
    梯度写 dParams/邻接资源），其余 6 pass 反向与优化器/TBPTT 仍按 3B/阶段 4；fp16 部署分支
    （`KDX_UPSCALE_FP16` half 重采样/historySampleFp16）不在 fp32 训练可微路径内。

- **3B-2b-2b 落地（2026-12-31，pass 7 `training_accum_adjoint` 图内 replay + `velocityFactor`
  直接梯度；K=1 history detach；不含低分辨率输入转置/pass6/5 反向/优化器/TBPTT）**：
  - **pass7 replay 与梯度口径**：新增 dev-only 图内 compute `training_accum_adjoint`
    （16×16，imageExtent = `training_accum_partial`，排在 `training_rcas_adjoint` 之后、
    `training_dparams_reduce` 之前）。每 HR 像素读 `training_rcas_dinput` 的 **RGB 种子**
    （alpha 忽略）+ 前向 pass7 输入（`dilated_reactive_masks` / `dilated_motion_vectors` /
    `farthest_depth_mip1` / `intermediate_fp16x1` / 链头色输入 / 上帧
    `internal_upscaled_1/2` 相位历史 / `upscale_param_buffer`；链头色输入从图事实
    `graphFsrInputs` 解析、Lua plan 从 `color_input(upscale_prepare_inputs)` 前向边解析，
    **不硬编码 `ao_applied`**，缺则 Lua `missingRole` / 节点体构造期结构化拒绝）；曝光走
    `upscale_default_exposure` 槽（同 rcas adjoint 先例）。`newLocks` 不进 replay：它只进
    `data.fLock`（输出 alpha/下帧状态），`fLockContributionThisFrame` 在加新锁前算出、RGB
    输出不消费（注释+形状/数值守门）。
    绑定层（纹理读/整数坐标/floor/谓词/`historySample` 壳/存储 STE）按 §3.4 手写，连续数学
    只调 `upscale_math_accumulate.slang`；`buildReplayInputs` 非可微壳层先算与 vf 无关的常数
    输入（含 3×3 样本/盒、盒方差与 `rectifyHistory`——二者在 0 处导数无界，实测 NaN 来源），
    `[Differentiable] trainingAccumReplay(px, velocityFactor)` 只把 `velocityFactor` 作唯一
    可微输入、`bwd_diff` 薄包装（pin 2026.16 约束）以种子 `dot` 回传局部
    `dL/dvelocityFactor`；`upscale_math_accumulate.slang` 拆出 `finalizeUpsampledColorAndWeightAfterBox`
    （前向表达式/操作数序不变，原 `finalizeUpsampledColorAndWeight` 先算盒方差再调尾段）。
    历史/上帧状态按 **K=1 detach**：`historySample` 不接梯度、不建 history adjoint 边（形状
    测试 + raw FD 守门）。另发现并修 rcas adjoint 潜在 NaN：`upscaleRcasRingLobe` 峰值限幅除法
    在环色全等/全零像素处反向分母 0 产生 NaN（前向由 `max` 语义仍有限），`training_rcas_adjoint`
    对非有限局部导数 `finiteOrZero` 归 0（只影响 non-finite；rcas cfg 梯度读数不变）。
  - **partial/reduce 方案**：`training_accum_adjoint` 用 16×16 组内 groupshared 固定树形归约
    （无 float 原子）写新图属附件 `training_accum_partial`（rgba32_sfloat 输出分辨率；每块固定
    槽位 `(bx,by)` 存 `float4(sum,0,0,0)`，同时作 dispatch sizeFrom 锚；**不写全分辨率邻接图**，
    低分辨率输入转置留下一刀）。`training_dparams_reduce` 扩为读 `training_dparams_partial` +
    `training_accum_partial`：固定顺序先累 rcas 块再累 accum 块、最后相加写
    `training_dparams`（36B）+ `training_dparams_readout` 3×1 镜像；velocityFactor 来自 accum
    partial，rcasConfigGrad[0] 来自 rcas adjoint，其它字段 0（两块 partial 分开单写者，无同图
    多写者歧义）。图/契约单源登记：新 pass state `training_accum_adjoint`（`pass_vocabulary`
    kComputePassStates 47→48）+ 新附件 `training_accum_partial`（catalog provides 5 pass/10
    附件→6 pass/11 附件；8 图+3 buffer）；`upscale_train_plan.lua` 顺序
    upload→loss→loss_reduce→rcas_adjoint→accum_adjoint→dparams_reduce；交付 `aa=fsr` 图仍零
    训练节点/资源（`test_training_graph` 顺序/边/拒绝/反锚覆盖新 pass+删 accum adjoint 反锚+链头
    色输入图事实边断言）；`UpscaleFrameParityState` 增 `UpscaleConstants` 常量快照（写者 =
    前向 buildFrame，供 pass7 adjoint push 标量子集 `TrainingAccumAdjointPush` 68B 单源）。
    结构：`training_pass` 按生命周期拆出接口分区 `training_pass:runtime`（构造期装配 vs 逐帧
    录制；触发 = 加 pass7 adjoint 后原 impl 494→越过 500 代码行护栏），`main:fsr_node` 拆出
    `main:fsr_node_ensure`（ensure 槽职责）并由装配层用 `training_dataset` 唯一入口加载 GT
    （`registerTrainingBodies` 增 GT 像素入参），两者 import 闭包回 ≤60（`training_pass_impl`
    61→60、`main_fsr_node` 60 保持）。
  - **真 GPU 夹具/读数（raw loss 4 阶中心差分主判据）**：新增 stdlib-only
    `tools/training_accum_grad_check.py`（`--selftest` 阳性 1 + 反锚 6：dL 符号翻/零梯度/删
    accum adjoint/漏 `training_accum_partial`/固定顺序归约漏一块 partial/归约块逆序，rc=0）。
    320×180 headless `aa=fsr` + training + `fsr.temporal=true` + 帧驱动相机 `frame_yaw=0.0002`
    （4K 速度落线性区）+ `fixed_frame_time_ms` 去墙钟，`/readback start_frame=2`（帧 1 是 reset
    帧、pass5 accumulation 清零 ⟹ 帧 1 输出与 velocityFactor 无关；帧 2 首个 vf 生效帧且历史
    来自帧 1 ⟹ raw FD 即局部 K=1 导数），staging `runtime.lua` 直写
    `fsr.tunables = { velocity_factor = ... }`（0.3/0.4/0.5/0.6/0.7，h=0.1）。读 GPU loss 与
    `training_dparams_readout.velocityFactor`：base loss `0.237740755`，base
    `velocityFactorGrad = 0.000381376`（v0/v1/v3/v4 = 0.000276996/0.000322295/0.000458234/
    0.000526789）；**raw GPU loss 4 阶中心差分（5 点 h=0.1）** = `0.000391503`：abs diff
    `1.01e-5`、rel `2.59%`（limit `2.06e-5`，rel_tol 5% + abs_tol 1e-6；残差来源 =
    upscale_out rgba16 量化 + rcas 近似倒数代理 ~1% + 小信号，符号/量级一致，不硬调）；非
    velocity 旋钮梯度/rcas 尾 3 字段全 0；base/base2 两跑全部附件 SHA256 逐位一致。读数
    `build/training_fixture_accum_grad/readings.json`。
  - **验证**：`just reflect` / `just lua-graph-api-check` rc=0；`just gates` 六步 rc=0
    （build/test/tools-check/checks --strict/rtgi-gate-on/velocity-check；test 2656 例 /
    446807 断言两轮一致；compute bindings 59→60、push structs 62→63 锚更新）；`just
    upscale-grad-check` rc=0（37/37 + chain 6/6）；`just fsr-own-oracle-gpu` rc=0（3 设备 ×
    5 场景 15 组 A1/A0 全 PASS + 两跑确定性 + 反向锚 17/17，证明 pass7 前向逐位不变）；
    `just smoke --aa fsr` rc=0（errors=0 warnings=3，纯黑 0.075%）；三张 1280×720 截图锚逐位
    不变：`aa_fsr_spatial` `5e6e3c4b30d3c0bcb3764b328184b3ad`、`aa_fsr_spatial_075`
    `ac3dd5f9a9abfdd581dccded2b634c7f`、`aa_fsr_ssr` `0ee7deb4d807e1a531cad48977fc36d0`；
    `python3 tools/training_rcas_grad_check.py` rc=0（rcas 解析/raw FD 读数不变：rel 0.99%）、
    `training_loss_check.py` rc=0、`training_accum_grad_check.py --selftest` rc=0 与真跑 rc=0。
    `docs/FSR纳入自身_规范.md §3.4` pass7 math 行号（`finalizeUpsampledColorAndWeightAfterBox`
    拆分后 + rcas 奇点 `finiteOrZero` 口径）同步。构建期 `shader-dep-check` 仍打印两条既有
    R8 预警（`upscale_accumulate_sharpen`/`upscale_math_accumulate` 的 `KDX_UPSCALE_FP16`
    `#ifdef` 不在其基线；非阻断、非本刀引入，未改基线）。
  - **残余/下一刀**：pass7 低分辨率输入转置 adjoint（把 `training_accum_partial`/dinput 沿
    3×3 上采样与坐标反传到低分辨率输入）+ pass6/5 反向；其它 pass 反向、优化器/K=1 训练步、
    TBPTT、反向完备性校验与 `training_dparams` 宿主读回/优化器写者同步口径仍按 3B/阶段 4。
    `training_accum_partial` 现占输出分辨率（只写块槽位），未来压缩小图；夹具 `velocity_factor`
    对小信号/量化残差已如实记录（2.59%），无时域项/正式 loss 仍按阶段 4。

- **3B-2b-2c 落地（2026-12-31，pass7 低分辨率输入邻接（HR 局部梯度 + LR 确定性 gather 转置）
  + pass5 4 旋钮参数梯度重放 + 三段固定顺序归约；不含 pass6 adjoint（下一刀 2d））**：
  - **pass7 adjoint 扩面（`training_accum_adjoint`）**：`trainingAccumReplay` 可微输入扩为
    `velocityFactor` + 采样后的 `mask.rgba`（4 通道）+ `luma`（float）；壳层按前向同 UV/纹理
    `SampleLevel` 采样（UV 单源 `computePass7Uvs`，mask 用 `fLrUv_HwSampler`、luma 用未抖动
    `lumaInstabilityUvHw`）。`rectifyHistory` 与 `updateLockStatus` 移进可微链（二者依赖
    mask/luma）；`pow(reactiveMask,0.5)` 走共享 `rectifyReactiveFactor`：前向值逐位
    = `pow(x,0.5)`，反向固定代理 = x=0 折点 stop-grad 0、x>0 自然导数 `0.5/sqrt(x)`（无 NaN）；
    `isInitialSample`（`mask.a` 量化后 ==0）仍壳层常数 stop-grad、`fAccumulation` 仍走共享
    `computeAccumulationQuantizeGate`（`no_diff(round)` 门 stop-grad）；盒方差仍留壳层
    （与 mask/luma 无关）；K=1 history detach 不变；局部梯度出口 `finiteOrZero`。新增图属附件
    `training_accum_dmask_local`（rgba32_sfloat 输出分辨率，4 通道 dL/d sampled mask）与
    `training_accum_dluma_local`（r32_sfloat 输出分辨率，dL/d sampled luma）；原
    `training_accum_partial` velocity 部分和槽位口径/数值不变（既有 accum 夹具 velocity 读数
    逐位保持）。
  - **LR gather 转置（新 `training_accum_lr_adjoint`，8×8，sizeFrom=`training_accum_dmask`）**：
    每 LR 纹素 q 独立、**固定遍历顺序**（p 按 y 后 x 升序）枚举可能把 q 纳入前向硬件双线性
    footprint 的 HR 像素 p。窗口边界推导：令 r=renderSize、M=maxRenderSize、U=upscaleSize、
    s=r/U、shift=jitterOffset（mask）或 0（luma），前向采样坐标是 p 的单调仿射
    `t(p)=clamp((p+0.5)*s+shift,0.5,r-0.5)*(r/M)-0.5`；q 落入 footprint ⟺ t∈[q-1,q+1]；
    解 `clampedLo=(q-0.5)*M/r`、`clampedHi=(q+1.5)*M/r`：clampedLo≤0.5 则无下界、
    clampedLo>r-0.5 空窗、否则 p≥(clampedLo-shift)/s-0.5；上界对偶；左右各 1 HR 像素保守
    margin 再钳到 `[0,U-1]`，取 mask/luma 两窗并集；多余 p 权重为 0（不累加）。权重用共享
    `computeHrUv` / `computeLrUvJittered` / `upscaleClampUv` /
    `upscaleBilinearWeightsFromFrac`（与 pass5/7 同式）算 2×2 权重，corner 用
    `upscaleClampLoad` clamp-to-edge 后合并命中 q 的非零权重；无浮点原子、两跑逐位确定。
    `--selftest` 用 CPU 模型暴力验证窗口覆盖（含 maxRender 偏移/jitter/非整数比）+ 伴随恒等
    `<g_hr, B x_lr> = <T g_hr, x_lr>`，以及「窗口缩小必漏像素」反锚。输出
    `training_accum_dmask`（render 网格 rgba32_sfloat，供 pass5 adjoint seed）与
    `training_accum_dluma`（render 网格 r32_sfloat，本刀无消费者，2d pass6 用）；push 从
    `UpscaleFrameParityState::constants` 单源（40B）。
  - **pass5 参数梯度重放（新 `training_reactivity_adjoint`，16×16，sizeFrom=
    `training_reactivity_partial`）**：数学单源抽取：`upscaleReactiveShadingChange`
    （`max(dilateRaw*reactivenessScale, saturate(rawShadingChange*shadingChangeScale))`；
    `reactivenessScale>=0` 时 `max_i(raw_i*s)==max_i(raw_i)*s` 逐位相等，前向 pass5 改调；
    oracle 验证）+ `upscaleDisocclusionNeighborhood` / `upscaleDisocclusionAccumulate`
    （pass5 `computeDisocclusions` 改调；4 邻域深度读取留壳层，前向表达式/操作数序不变，
    disocclusion 参数无关、训练侧作常数消费）；`upscaleUpdateAccumulationPure` 复用。seed =
    `training_accum_dmask[q]`（4 通道：mask.r/g/b/a；存储 rgba8 量化 STE），薄包装
    `bwd_diff` 一次得 4 个参数局部梯度；输出向量 `(0, disocclusion, shadingChange,
    accumulation)`（r/g 参数无关常数已注明）。disocclusion 用前向**未量化值**（不读量化后
    mask.b）经共享两段重放；rawShadingChange 用共享 UV + 未乘 scale 采样；rawReactive 为
    3×3 raw max；prevAccumSample 用前向 pass5 同相位 accumulation srv（偶 `_1`/奇 `_2`，
    双相位 shader object）+ `IsUvInside` 门 stop-grad + saturate；`g_inputReactiveMask` 绑
    external `upscale_default_reactivity_mask` 槽（1×1 清 0，不画图边）。块内 groupshared
    固定树归约（无原子）写 `training_reactivity_partial[(bx,by)] = float4(reactivenessScale,
    shadingChangeScale, accumulationAddedPerFrame, minDisocclusionAccumulation)` 块部分和
    （render 网格 rgba32_sfloat）。
  - **三段固定顺序归约（`training_dparams_reduce` 扩）**：push 增 `renderWidth/renderHeight`
    （16B）；固定顺序 rcas 全块 → accum 全块 → reactivity 全块；`velocityFactor = rcas 部分和
    + accum 部分和`（既有顺序/值不变）；`reactivenessScale/shadingChangeScale/
    accumulationAddedPerFrame/minDisocclusionAccumulation` 来自 reactivity 部分和；
    `rcasConfigGrad` 来自 rcas；无 float 原子、两跑逐位确定。图/单源登记：新 state 2 条
    （`kComputePassStates` 48→50）；合同 `render_graph_contracts` / `render_graph_training`
    新增 2 pass 名 + 5 附件（13 图像 + 3 buffer = 16）、catalog provides 6 pass/11 附件→
    8 pass/16 附件；Lua plan 顺序 upload→loss→loss_reduce→rcas_adjoint→accum_adjoint→
    accum_lr_adjoint→reactivity_adjoint→dparams_reduce；训练运行时 ensure 13 图、11 个 shader
    object（新增 accum LR 1 + reactivity 双相位 2）与新前向槽（default reactivity、pass5
    输入、accumulation 相位）；`training_pass_impl` 的 `record` 按 stage 拆私有 helper
    （保 120 行/复杂度 15 护栏）；`KdxReflection` 名单 + `just reflect` 生成物（compute
    bindings 60→62、push structs 63→65）。Pushes：`TrainingAccumLrAdjointPush` 40B /
    `TrainingReactivityAdjointPush` 60B / `TrainingDparamsReducePush` 16B（`test_compute_push_layout`
    逐偏移钉住）。
  - **结构性零梯度（如实记录/断言，不硬造非零）**：
    · `reactivenessScale`：`g_inputReactiveMask` 是 `upscale_default_reactivity_mask`（1×1
      r8_unorm 清 0）⟹ `0*scale=0`，解析梯度恒 0；raw loss 两档（0.5/1.5）逐位相等、raw FD=0。
    · `accumulationAddedPerFrame`：只进 `upscaleUpdateAccumulationPure(...).y`（写回
      `accumulationUav` 下一帧状态），mask.a 是 `.x`（不含 +added）⟹ K=1 history detach 下
      当帧解析梯度恒 0（夹具全部 run 解析梯度均为 0）。**重要前提**：raw forward loss 在帧 2
      经帧 1 存下的 `updated.y` 有跨帧历史依赖（2 点 h=0.1 实测帧 2 raw FD `-4.9397e-5` 非 0）；
      帧 1（首帧 reset、accumulation 清零）两档 loss 逐位相等、raw FD 精确 0。readings 同时
      记录两者，区分「反向 detach」与「前向历史」（K>1/TBPTT 才会把 added 的跨帧贡献接回）。
    · `minDisocclusionAccumulation`：只经 `lerp(A1, min(minDisOcc,A1), disocclusion)`，仅
      disocclusion>0 的像素有梯度；本夹具运动激发 disocclusion>0：解析 `-7.0009e-5`；
      h=0.1 FD `-7.8504e-5`（abs `8.50e-6`、rel `10.8%`）与 h=0.2 FD `-7.7430e-5`
      （abs `7.42e-6`、rel `9.6%`）两档同号同量级，容差收紧到 12%（旧 15%）；h=0.05 诊断
      FD `-9.0574e-5`、rel `22.7%` 更差（记录为量化噪声证据，不参与判据）。残差来源 =
      `updateAccumulation` 量化门 stop-grad + mask.a rgba8 截断/量化令 loss 分段常数
      （局部 loss 斜率呈 kink；图输出 rgba16 与 mask rgba8 量化误差共同限制 raw FD 精度）。
    · `shadingChangeScale`（本刀主非零目标）：**三独立 base + 同 base 两档 h** 的 4 阶
      中心差分对拍（320×180、render_scale=0.5、frame_yaw=0.005）：base=1 h=0.5 解析
      `-2.7319445e-6` vs FD `-2.7169784e-6`（rel `0.55%`）；base=2 h=1.0 解析
      `-2.5003151e-6` vs FD `-2.4773180e-6`（rel `0.93%`）；base=3 h=0.5 解析
      `-3.4433672e-6` vs FD `-3.450e-6`（rel `0.18%`）；主判据容差收紧到 **1.5%**
      （旧 5%）。同 base=2 的 h=0.5 诊断档 FD `-2.4264057e-6`、rel `3.05%`（同号同量级，
      容差 5%；量化噪声误差随 1/h 放大，故小 h 档仅作诊断）。残差来源 = upscale_out rgba16
      量化 + pass5 mask rgba8 量化（readings 另存输出 rgba16 逐像素差统计作量化证据：
      shade2→shade3 有 8118/57600 像素变动、均值 6.20e-4、最大 6.15e-2；minDis base→+0.1
      有 490/57600 像素变动、均值 2.49e-3、最大 1.29e-1）。
      `frame_yaw=0.005`（0.002–0.003 时 shading 信号贴近量化底噪、FD 不确定；0.005 单调且
      未饱和；分辨率提高不改善 FD 残差，已实测 640×360 噪声同量级）。
  - **真 GPU 夹具/读数**：新增 stdlib-only `tools/training_lowres_grad_check.py`（`--selftest`
    阳性 4 + 反锚 8：差分符号翻/零梯度/删 `training_accum_lr_adjoint` 或
    `training_reactivity_adjoint`/漏 `training_reactivity_partial`/三段固定顺序归约漏块或
    逆序/seed 通道错位/LR 窗口缩小反锚）。真跑：输出 320×180 + `render_scale=0.5`（render
    160×90 真 2x）+ `aa=fsr` + `training` + `temporal=true` + `jitter=true` +
    `fixed_frame_time_ms` + 帧驱动 `frame_yaw=0.005`；`/readback start_frame=2`；`/state`
    8 训练 pass + 16 训练附件；`shade_1`/`shade_1_dup` 全部回读附件 SHA256 逐位一致；
    读数（含各 stencil、minDis 两档/诊断、输出 rgba16 量化证据）落盘
    `build/training_fixture_lowres_grad/readings.json`。既有夹具
    `training_accum_grad_check.py` / `training_rcas_grad_check.py` / `training_loss_check.py`
    的 pass/附件期望更新到 8/16，其他字段断言改为结构性零（reactivenessScale/
    accumulationAddedPerFrame 精确 0；shading/minDis 允许非零但有限），主判据读数保持。
  - **验证**：`just reflect` / `just lua-graph-api-check` rc=0；`just gates` 六步 rc=0
    （build / test / tools-check / checks --strict / rtgi-gate-on / velocity-check）；
    `just upscale-grad-check` rc=0（37/37 + chain 6/6 + 反锚①-④，kernelBiasChain ok）；
    `just fsr-own-oracle-gpu` rc=0（3 设备 × 5 场景 15 组 A1/A0 全 PASS + 两跑确定性 +
    反向锚 17/17；accumulate_sharpen 层 39/39 逐字节相等 ⟹ 前向逐位不变）；
    `just smoke --aa fsr` rc=0（errors=0 warnings=3，纯黑 0.075%）；三张 1280×720 截图锚
    逐位不变：`aa_fsr_spatial` `5e6e3c4b30d3c0bcb3764b328184b3ad`、`aa_fsr_spatial_075`
    `ac3dd5f9a9abfdd581dccded2b634c7f`、`aa_fsr_ssr` `0ee7deb4d807e1a531cad48977fc36d0`；
    `training_lowres_grad_check.py --selftest` rc=0 与真跑 rc=0（三独立 base 的
    shadingChangeScale 4 阶 stencil 均 ≤1.5%：base1 h0.5 rel0.55%、base2 h1.0 rel0.93%、
    base3 h0.5 rel0.18%；base2 h0.5 诊断档 rel3.05%（≤5%）；minDisocclusion h0.1/h0.2
    rel10.8%/9.6%（≤12%，同号同量级；h0.05 诊断 rel22.7% 记录为量化噪声证据）；结构性零/
    两跑 `shade_1`/`shade_1_dup` 全附件 SHA256 逐位一致；读数含各 stencil/minDis/输出
    rgba16 量化证据）→ `build/training_fixture_lowres_grad/readings.json`；既有夹具
    `training_loss_check.py` rc=0（loss `0.231164783` 不变）、`training_accum_grad_check.py`
    rc=0（base loss `0.237740755`、velocity 解析 `0.000381375547` vs raw FD `0.000391503175`
    rel `2.59%`，与旧读数逐位一致）、`training_rcas_grad_check.py` rc=0（base loss
    `0.231164783`、rcasConfigGrad[0] `0.000230208287`、sharpness 解析 `0.000105275767` vs
    raw FD `0.000104233623` rel `1.0%`，与旧读数逐位一致）。
  - **残余/下一刀**：pass 6 adjoint（消费 `training_accum_dluma` 并接回 pass5/6 luma 链）以及
    pass6 gate 开夹具（**修正（3B-2b-2d）：门是 stop-grad 前向状态，不需要 K>1/TBPTT**——
    `accumulation_added_per_frame=1.0` + 帧锚（第 5 帧起 `history.w != 0`）即可门开；K 只影响
    跨帧梯度 detach）；其余 4 个前向 pass 反向、优化器/K=1 训练步、TBPTT、反向完备性校验与
    `training_dparams` 宿主读回/优化器写者同步口径仍按 3B/阶段 4。非光滑量化门对
    minDisocclusion raw FD 的残差已如实记账，不换光滑代理。

- **3B-2b-2d 落地（2027-01-01，pass 6 `upscale_luma_instability` 图内 adjoint：消费
  `training_accum_dluma`、确定性 gather 转置产 `training_instability_dmask` 并入 pass5 seed；
  新 `training_math_transpose.slang` 共享转置窗口/权重；门开 + factor=1 夹具；不含优化器）**：
  - **梯度口径与数学单源**：新增 dev-only 图内 compute `training_instability_adjoint`
    （8×8×1，sizeFrom = `training_instability_dmask`，排在 `training_accum_lr_adjoint` 后、
    `training_reactivity_adjoint` 前）。前向 pass6 的加权因子
    `factor * velocityWeight * (1-disocc)(1-reactive)(1-shading)` 中 `factor`（离散 0/1，
    `computeLumaInstabilityFactor` 重放）、`velocityWeight`、`accumulation > 0.9` 门均为
    stop-grad 常数（mask.a 只进该门 ⟹ ∂out/∂accum ≡ 0）；仅 ∂/∂(采样后 mask r/g/b) 非零；
    出屏/门闭/factor=0 ⟹ 局部梯度 ≡ 0。局部导数由薄包装
    `trainingInstabilityWeightedReplay`（`saturate` 在包装内，与 pass7 同口径）调共享
    `[Differentiable]` `upscaleLumaInstabilityWeightedFactor` 经 `bwd_diff` 求；
    `computeLumaInstabilityFactor` / UV/采样与 pass6 同式、同相位（偶 `_1`/奇 `_2`，双相位
    shader object 2 枚）。**render→render gather 转置**：每 render 纹素 q 独立、p 按 y→x 升序
    枚举（`axisWindow` 以 upscale=render 调用 + `bilinearWeightToTexel`），窗口/权重与 pass7
    LR 转置共享新叶子 `training_math_transpose.slang`（`axisWindow` / `bilinearWeightToTexel`
    从 `training_accum_lr_adjoint.comp.slang` 抽出，前向/权重公式不变）；无 float 原子、两跑
    逐位确定。输出 `g_dmask`（`training_instability_dmask`，render 网格 rgba32_sfloat，全量
    覆写无 clear）。本 pass 不消费任何 `UpscaleTrainableParams`（**不画参数缓冲边**，不产
    dparams partial）。
  - **图/契约/运行时**：新附件 `training_instability_dmask` 追加到
    `trainingImageAttachmentDescs()` **末尾 index 13**（既有 0..12 位置不动；13→14 图附件）；
    `training_reactivity_adjoint` 加 binding 10 `g_instabilityDmask`，seed =
    **pass7 `training_accum_dmask` + pass6 `training_instability_dmask` 固定顺序相加**；
    `training_dparams_reduce` 不改（仍 rcas→accum→reactivity 三段）。新 pass state 进
    `pass_vocabulary` kComputePassStates 50→51、catalog provides 8 pass/16 附件→9 pass/17
    附件（14 图 + 3 buffer）、`upscale_train_plan.lua` 9 pass 顺序与边（pass6 adjoint 边：
    `training_accum_dluma` + `upscale_dilated_reactive_masks` + `upscale_dilated_motion_vectors`
    + `upscale_luma_1/2` + `upscale_luma_history_1/2` 双相位；exposure 为 external 槽不画边；
    不画参数缓冲边）。运行时 images 13→14、新槽 lumaHistory/currentLuma 相位各 2 枚
    （偶 `_1`/奇 `_2`）、新 shader object 2 枚（13 个 shader object）；`training_pass_impl`
    Stage 枚举 + `recordInstabilityAdjoint` + 登记判据（9 条同批落图）；新 push
    `TrainingInstabilityAdjointPush` 52B（`KdxReflection.cmake` 两名单 +
    `kdx/CMakeLists.txt` `kdx_shader` DEP 含 `training_math_transpose`）；`just reflect` 生成物
    compute bindings 62→63、push structs 65→66（`test_compute_bindings` /
    `test_compute_push_layout` 同步）；`training_math_transpose.slang` 使
    `training_accum_lr_adjoint` DEP 多一条。`/readback` dev-only 白名单 24→25 追加
    `training_instability_dmask`（`raw_image.cppm` + `frame_capture_impl.cppm` 编译期
    名字/格式对账 + `test_raw_image` 同步；走 `kFloatRadianceLog` 档）。
  - **结构性零梯度/边界（如实记录）**：dmask accumulation 通道恒 0（正锚 141636 像素里
    ch.a 全 0）；出屏/门闭/factor=0 局部梯度 0；transpose 的 margin 保守窗口自带覆盖
    selftest（CPU 伴随恒等）。pass6 门为前向 stop-grad 状态 ⟹ 门开无需 TBPTT（K=1 + 帧锚
    即可）：`accumulation_added_per_frame=1.0` 使 mask.a 帧 2 起 =1 > 0.9；history 最早槽在
    第 5 帧才非零（连续 4 个门开帧），故 factor=1 最早帧 5。**raw FD 的残差来源** = K=1
    history detach 下前几帧（2–4）mask 经 pass7 `internal_upscaled` 历史带入帧 5 的前向耦合
    + mask.b rgba8 量化 + updateAccumulation 量化门 stop-grad + upscale_out rgba16 量化。
  - **真 GPU 夹具/读数**：新增 stdlib-only `tools/training_instability_grad_check.py`
    （`--selftest` 阳性 4 + 反锚 8：render→render 窗口覆盖/伴随恒等、缩窗漏像素、seed 合并
    漏 pass7/漏 pass6 分量、差分符号/零梯度、删新 pass/漏新附件/漏 reactivity 边均红）。
    真跑：1280×720 输出 + `render_scale=0.5`（render 640×360）+ `aa=fsr` + training +
    `temporal=true` + `jitter=true` + `sim.lua mode="deterministic"`（realtime 档 stepIndex
    按墙钟漂 ⟹ 两跑画面不同，实测 upscale_out 43k 分量漂移）+ 场景 `bistro_interior` +
    `frame_yaw=0.005`（步长给 pass7 足够 4K 速度把 historyWeight 压到 0.15、kernelBias/
    boxScale 对 shading 去敏）+ `accumulation_added_per_frame=1.0` + 锚帧 5；`/state` 9 训练
    pass + 17 训练附件。读数：
    · 负锚：added=1.0 帧 1（mask.a=0 门闭）与帧 2（门开但 history.w=0 ⟹ factor=0）
      `training_instability_dmask` 全 0；默认 added=1/3 帧 2（mask.a=1/3<0.9）全 0；
    · 正锚（帧 5）：dmask 非零像素 **141636/230400（61.5%）**，逐通道
      `[141636, 141636, 141636, 0]`，maxAbs `2.76580e-04`、sumAbs `5.20701e-03`、
      L2 `8.51418e-04`（非有限 0）；
    · raw FD 对拍（`shading_change_scale`，锚帧 5，4 阶 5 点，容差 rel 10% + abs 1e-7）：
      base=0.2 h=0.1（点 0/0.1/0.2/0.3/0.4）解析 `7.35398789e-05` vs rawFD
      `7.04824924e-05`（diff `3.057e-06`、**rel 4.34%**，limit `7.454e-06`）；
      base=0.4 h=0.2（点 0/0.2/0.4/0.6/0.8）解析 `7.30956381e-05` vs rawFD
      `6.86633090e-05`（diff `4.432e-06`、**rel 6.46%**，limit `7.410e-06`）；两档同号同量级；
    · 两跑确定性（`open_frames1_5` 帧 5 vs `shade_0.2` 单帧）6 枚回读附件
      （`upscale_out` / `training_gt` / `training_dloss` / `training_loss_readout` /
      `training_dparams_readout` / `training_instability_dmask`）SHA256 逐位一致；读数落盘
      `build/training_fixture_instability_grad/readings.json`。
  - **离线探针**：`tools/fsr_own_grad/upscale_grad_entry.comp.slang` 加
    `gdInstabilityAdjointChain`（raw mask → saturate → `upscaleLumaInstabilityWeightedFactor`）
    的 `bwd_diff` 编译路径；`upscale_grad_probe.slang` 加 `probeInstabilityAdjointChain` /
    `upscale_probe_37` 导出与独立 f64 参考（case 37：primal_err `7.112e-09`、max_grad_abs
    `1.672e-07`；mask r/g/b 梯度 `-8.917e-02/-7.926e-02/-1.019e-01`、mask.a 梯度 0）。
  - **验证**：`just reflect` / `just lua-graph-api-check` rc=0；`just gates` 六步 rc=0
    （build / test 2661 例 / 447060 断言两轮一致 / tools-check / checks --strict /
    rtgi-gate-on / velocity-check；构建期 `shader-dep-check` 仍打印两条既有 R8 预警
    `upscale_accumulate_sharpen`/`upscale_math_accumulate` 的 `KDX_UPSCALE_FP16` `#ifdef`，
    非阻断、非本刀引入，未改基线）；`just upscale-grad-check` rc=0（38/38 + chain 6/6 +
    反锚①-④，`instabilityAdjointChain=ok`）；`just fsr-own-oracle-gpu` rc=0（3 设备 × 5 场景
    15 组 A1/A0 全 PASS + 两跑确定性 + 反向锚 17/17；`temporal_multi` verified=39/39 ⟹ 前向
    逐位不变）；`just smoke --aa fsr` rc=0（errors=0 warnings=3，纯黑 0.075%）；三张 1280×720
    截图锚逐位不变：`aa_fsr_spatial` `5e6e3c4b30d3c0bcb3764b328184b3ad`、`aa_fsr_spatial_075`
    `ac3dd5f9a9abfdd581dccded2b634c7f`、`aa_fsr_ssr` `0ee7deb4d807e1a531cad48977fc36d0`；
    既有四夹具 real run 全部 rc=0 且主读数逐位保持（loss `0.231164783`、rcas rel 1.0%、
    accum base `0.237740755` velocity 解析 `0.000381375547` vs rawFD `0.000391503` rel 2.59%、
    lowres shading 三 base rel 0.55%/0.93%/0.18%、minDis h0.1/h0.2 rel 10.8%/9.6%、
    SELFTEST 全绿）；新夹具 `--selftest` rc=0 + 真跑 rc=0；
    `docs/FSR纳入自身_规范.md §3.4` pass6 反向口径同步。
  - **残余/下一刀**：3B 反向完备性校验（被消费的可微输出必须有 adjoint）、K=1 优化器/
    训练步、TBPTT 窗口；raw FD 的跨帧前向历史耦合残差（4.3%/6.5%）按 K=1 history detach
    如实记账，不换光滑代理；其余 4 个前向 pass 反向与阶段 4/5 项不变。

- **3B-2b-3 落地（2027-01-01，反向完备性校验：参数注册表相邻声明表 + 纯函数校验正反锚 +
  图事实对账；不含优化器，下一刀 3B-2b-4 K=1 优化器闭环）**：
  - **单一来源声明表**：`kdx/base/upscale_param_registry.cppm` 新增
    `UpscaleBackwardCompletenessSpec`（结构：`name` 引用 `UpscaleParamSpec::name` /
    `forwardPasses` / `adjointPasses` / `adjointSeedPasses`（上游 seed 链，不直接写参数梯度）/
    `gradFieldIndex`（`training_dparams_readout` 语义字段槽 0..5）/ `structuralZero`
    （`UpscaleStructuralZeroKind` = `none` / `defaultZeroInput` / `k1NextFrameOnly`）/ `reason`），
    表本体 `kBackward` 6 条住 `upscale_param_registry_impl.cppm`（kdxbase 零设备；pass 名直接引用
    `pass_vocabulary` 常量）。**只登记首期 6 项**（非首期 71 项不在表、主表 77 行不动 ⟹ 零逐行
    补字段、无错位风险）；不复制默认值/合法域（仍引用 `UpscaleTunables{}`/`FsrTuning`）。
    `enableSharpening` 是 hostDispatch/hardGate、不产生 dParams 梯度、无完备性声明；
    `rcasConfigGrad[1..3]`（readout 6..8）与 readout[9..11] padding 恒 0（无首期参数映射）。
  - **首期 6 参数反向完备性矩阵**（前向消费 / 反向贡献 adjoint / seed 链上游 / readout 槽 /
    结构性零与既有夹具锚）：

    | 首期参数 | 前向消费 pass | 反向贡献 adjoint（seed 链上游） | readout 槽 | 结构性零口径（夹具/说明） |
    |---|---|---|---|---|
    | `velocity_factor` | `upscale_accumulate_sharpen` | `training_accum_adjoint`（`training_rcas_adjoint`） | 0 = `velocityFactor` | none（accum 夹具 base `0.000381376` vs raw FD rel 2.59%） |
    | `reactiveness_scale` | `upscale_prepare_reactivity` | `training_reactivity_adjoint`（`training_accum_lr_adjoint` + `training_instability_adjoint` dmask 合流） | 1 = `reactivenessScale` | `defaultZeroInput`（1×1 `upscale_default_reactivity_mask` 清 0 ⟹ 0*scale=0；raw FD 0） |
    | `shading_change_scale` | `upscale_prepare_reactivity` | `training_reactivity_adjoint`（同上 seed 合流） | 2 = `shadingChangeScale` | none（lowres 夹具三 base rel 0.55%/0.93%/0.18%；instability 夹具 rel 4.34%/6.46%） |
    | `accumulation_added_per_frame` | `upscale_prepare_reactivity` | `training_reactivity_adjoint`（同上 seed 合流） | 3 = `accumulationAddedPerFrame` | `k1NextFrameOnly`（只写下一帧 `accumulation.y`；K=1 detach 当帧解析梯度恒 0） |
    | `min_disocclusion_accumulation` | `upscale_prepare_reactivity` | `training_reactivity_adjoint`（同上 seed 合流） | 4 = `minDisocclusionAccumulation` | none（条件零：仅 disocclusion>0 有梯度；lowres 夹具 h=0.1/0.2 rel 10.8%/9.6%） |
    | `sharpness` | `upscale_rcas`（经主机 exp2→`rcasConfig[0]`） | `training_rcas_adjoint`（`training_loss` 的 `training_dloss`） | 5 = `rcasConfigGrad[0]`（语义 `dL/ds = *2*ln2*s` 在主机） | none（rcas 夹具解析 `0.000105276` vs raw FD rel 1.0%） |

  - **图事实层校验（`tests/test_training_graph.cppm`）**：新增 `trainingCompletenessMismatch`
    （与逐 pass 形状 `trainingShapeMismatch` 分开：职责边界 = 跨 pass 完备性/声明对账）。
    判据：① 参数缓冲 `storageRead` 读者集合恰 = 前向 3 个消费 pass
    {`upscale_prepare_reactivity`, `upscale_accumulate_sharpen`, `upscale_rcas`} ∪ 反向 3 个
    adjoint {`training_rcas_adjoint`, `training_accum_adjoint`, `training_reactivity_adjoint`}；
    与注册表 `forwardPasses`/`adjointPasses` 并集逐项对账；`training_instability_adjoint` /
    `training_accum_lr_adjoint` / `training_loss*` / `training_gt_upload` / `training_dparams_reduce`
    不读参数缓冲。② **pass1–4 常数停边**：`upscale_prepare_inputs` / `upscale_luma_pyramid` /
    `upscale_shading_change_pyramid` / `upscale_shading_change`（+ `upscale_luma_instability`）
    无参数缓冲边；训练反向 pass 输出 ⊆ `training_*` 附件。③ **K=1 history detach 声明**：
    `upscale_internal_upscaled_1/2`、`upscale_luma_history_1/2`、`upscale_accumulation_1/2`、
    `upscale_new_locks` 共 7 枚在训练图里只被前向写（阳性前提：前向写者存在）、训练 pass 只能
    `sampleRead`（无输出写/无 `storageImageReadWrite`/无反向写者）。④ **可微输出全有消费路径**：
    非终端训练输出必须有读者（终端 = `training_dparams` / `training_dparams_readout` /
    `training_loss_scalar` / `training_loss_readout` 4 枚 host 读回）；显式链 =
    `upscale_out`→`training_loss`；pass7 `internal_upscaled` 两相→`training_rcas_adjoint`(seed) +
    `training_accum_adjoint`(replay 常数)；LR 链 `training_accum_dmask/dluma`→
    `training_accum_lr_adjoint`→`training_instability_adjoint`→`training_reactivity_adjoint`；
    `training_accum_dmask` + `training_instability_dmask` 双 seed 合流；三块 partial 都进
    `training_dparams_reduce` → buffer + 3×1 readout。⑤ **dParams 字段可达**：每个首期参数声明
    的 adjoint 必须产出一块 `training_dparams_reduce` 读的 partial；`gradFieldIndex` ∈ 0..5。
  - **纯函数校验 + 正反锚**：`tests/test_upscale_param_registry.cppm` 新增
    `backwardCompletenessIssue(specs, backward)`（独立期望矩阵 + 集合双向一致/命名域/槽位连续/
    gradFieldIndex 唯一覆盖 0..5/结构零 reason/前缀检查）；阳性真表必绿（该用例 66 断言）；
    反锚变异：删声明/删参数、漏 adjoint pass、重复 gradFieldIndex、结构零缺 reason、把结构零抹成
    none、非首期参数标 firstPhase、前向/seed 链错名、槽位有洞均判红；另用 distinct 标记值验证
    `gradFieldIndex` ↔ `upscaleTrainableParamGradsToReadout` 语义槽（含 readout[9..11] padding 0、
    `rcasConfigGrad[1..3]` 无首期映射）。图反锚 11–17：纯值 desc 变异（pass1 加参数边 / 训练 pass
    写 history / history 引用改非 sampleRead / 删 rcas adjoint / 删 pass5 instability_dmask 边）
    与真生产 Lua 变异（前向 pass4 加参数边 / 训练 pass 加 history 写边）均判红；阳性基线必绿。
    真注册表数据变异自检：`reactiveness_scale` 的 `structuralZero` 改 `none` → 该用例 6 断言红，
    还原后复绿。
  - **验证**（逐条取退出码）：`just build` rc=0（style/doc-check 0 警告）；`cmake --build build
    --target kdx_tests` rc=0；两个过滤用例 rc=0（注册表用例 66 断言 / 图用例 409 断言）；
    `just gates` 六步 rc=0（逐条取退出码：build / test 2662 例 / 447180 断言两轮一致 /
    tools-check / checks --strict / rtgi-gate-on / velocity-check）；`just lua-graph-api-check`
    rc=0（未改 Lua API/脚本）；`just checks --strict` rc=0。仅动注册表/测试/文档 ⟹ 未重跑四套
    GPU 夹具/oracle/smoke（前向/图/shader/C++ 运行期零改动、交付默认路径不变）。
  - **残余/下一刀**：3B-2b-4 K=1 优化器闭环（`training_dparams` 宿主读回/优化器写者同步口径、
    训练中热重载不静默覆盖、host SGD/Adam 一步、单帧过拟合 loss 下降 + 两跑同梯度/同 loss）；
    TBPTT 窗口、时域项/正式 loss、其余 4 个前向 pass 反向与阶段 4/5 项不变；结构性零
    （`reactiveness_scale` / `accumulation_added_per_frame`）不硬造非零，后续若换默认输入/TBPTT
    再接回。

- **3B-2b-4 落地（2027-01-01，K=1 host 优化器闭环：dev-only 优化器配置 + 帧边界读回/步进/写候选文件 +
  写者互斥热重载不覆盖 + 单步 loss 下降真 GPU 夹具；GPU 优化器 pass 未做；3B K=1 闭环收口）**：
  - **配置键/解析（dev-only，默认关闭零影响）**：`TrainingConfig` 新增 `optimizer`（`none|sgd|adam`，
    缺省 `none`）、`learning_rate`（有限且 ∈ `[0,1e6]`；optimizer 非 none 时必填且 `> 0`）、
    `steps`（uint 缺省 `0` = 不限；正数 = 总步数上限，达上限后停止更新/不再改缓冲/不再写候选文件）、
    `candidate_path`（optimizer 非 none 时必填非空，且文件名不得为 `runtime.lua`；绝不自动改配置/交付
    默认）。optimizer 非 none 还要求 `enabled=true` 且存在训练 loss/反向段（缺 upscale.train 图特性 =
    装配期拒绝）。严格 fail-fast 点名键（`runtime_config_training.cppm`；未知键白名单扩 4 键）；不新增
    `fsr.tunables` 键、不扩 `/state`/RPC schema/readback 白名单。模板 `configs/training.lua` 给注释
    示例与默认（`optimizer = "none"`, `steps = 0`）。
  - **写者接管/同步（单源）**：`main:fsr_node` 装配期按 `TrainingConfig` 创建共享
    `UpscaleOptimizerState`（形态同 `UpscaleFrameParityState`：同一 shared_ptr 交给自家上采样运行时与
    训练运行时；训练运行时构造期挂 `training_dparams` 映射指针 + `VmaBuffer::invalidate` 回调；自家
    上采样运行时装参数缓冲映射指针/字节数）。`upscaleOwnOptimizerOwnsParams` 判据**同时门控**
    `syncTunablesFromLive` 与 `preFrame` 的 `FsrTunablesLive`→`tunables` 覆盖（训练中改 `runtime.lua`
    `fsr.tunables` 不静默覆盖优化器参数；需显式重置/关优化器重启；`/state fsr.tunables` 仍申报活值，
    不等价于优化器缓冲参数，候选文件才是优化器输出）；`optimizer=none` 时走原路径逐位不变。步骤顺序 =
    构造期 `fsr.tunables`/默认值初始化 tunables → 交优化器接管；帧边界在 `buildFrameIfNeeded`（每帧一次，
    本帧常量生产前）调用 `upscaleOwnOptimizerStep`：首帧只置 pending（无前序 GPU 梯度，不步进）→
    后续帧 `waitIdle` → invalidate `training_dparams` 映射 → 读 36B 梯度 + 当前参数缓冲 36B →
    `upscaleTrainableParamSemanticGrads`（sharpness 链式因子取缓冲真实消费位）→ 策略步进 → 写
    `rt.tunables` → 随后的 `syncTunablesFromLive` 经既有 `syncTrainableParams`（唯一写入公式：memcmp 脏判
    → waitIdle → memcpy → flush）写 GPU 参数缓冲并同步 `ctx.tunables` → `file_io::writeTextAtomic` 原子
    写候选参数文件（6 个语义参数 snake_case + 策略/步数/学习率注释头）；`steps` 达上限后零等待/零写入/
    零文件 IO。
  - **策略/域/确定性（纯逻辑层 `kdx/base/upscale_optimizer.cppm`，零设备可单测）**：SGD `θ'=clamp(θ−lr·g)`；
    Adam（可替换策略）host m/v + β1=0.9/β2=0.999/ε=1e-8 + step 计数，β^t 用递推（避免 libm pow 跨语言
    末位歧义）；更新算式在 double 域分句写（避免 `-ffp-contract` FMA 影响跨语言逐位复算）、收窄 float 后
    按 `UpscaleParamSpec::domainMin/domainMax`（注册表唯一来源，不手抄）clamp；非有限梯度按 0 计、clamp
    后仍非有限保留旧值；结构性零梯度（静态 `temporal=false` 配置下 5 旋钮解析梯度恒 0）不动对应参数位。
  - **代码结构（按职责拆，不压行数）**：新 `kdx/base/upscale_optimizer.cppm`（纯策略步进 + 候选文本单源，
    import 闭包 7）；新 `kdx/frame/upscale_own_optimizer.cppm`（`upscale_own:optimizer` 分区：设备等待/
    invalidate/落盘编排，import 闭包 60/60）；语义梯度读回 `upscaleOwnReadSemanticGrads` 定义在 `upscale_own:setup`
    （复用其已 import 的 `upscale_trainable_params`，`upload`/`training_pass` 闭包不涨）；`upscale_types`
    增共享状态；`training_pass:impl` 的 pass 计数抽 `countTrainingPasses` 保认知复杂度 ≤15；
    `tests/test_upscale_optimizer.cppm`（6 用例 / 207 断言，SGD/Adam 硬编码位对拍/域 clamp/结构零/非有限/
    steps/候选文本；M1–M8 变异红线）+ `tests/test_training_config.cppm` 扩合法基线/默认值与 M6–M12 变异
    （optimizer 枚举/lr 必填>0/有限域/steps/candidate_path 空或 runtime.lua/optimizer 需 enabled）。
  - **真 GPU 夹具/读数（`tools/training_optimizer_check.py`，stdlib-only）**：`--selftest` rc=0（阳性 5 +
    反锚 7：梯度符号翻/漏 sharpness 链式/域不 clamp/坏候选文件/写者接管失效/两跑不确定/loss 不降）；
    真跑 rc=0：320×180 `aa=fsr` + training + `temporal=false`/`jitter=false` + `sim.mode=deterministic` +
    `rtgi.realtime=false`/`denoise_shape=false`/`denoise_split_tail=false`（后者只为让帧内容逐帧逐位相同：
    实测默认 RTGI 收敛下 frame1 loss 0.2455 vs frame7 0.2312；关后 6 帧 loss/读回 sha 全同）。base
    （optimizer=none）loss `0.21052062511444092`、`rcasConfigGrad[0]=0.0006374885560944676`（语义
    sharpness 梯度 `0.000291527715`；5 旋钮梯度全 0 → 结构零不动）；**SGD** lr=500 steps=1：loss
    `0.21049359440803528`（降 `2.703070640563965e-05`），候选 `sharpness=0.054236143827438354` 与「base
    读回语义梯度 + 默认参数」按 SGD 公式 f32 位模式逐项一致（5 旋钮不变），候选 sha `bf0bce39d7e6db4f…`，
    运行中热改 `runtime.lua fsr.tunables.sharpness=0.9` 后 loss/候选字节/mtime/`upscale_out` 全逐位不变、
    `/state sharpness=0.899999976`（live 已改但优化器接管）；`sgd_dup` 两跑候选逐字节一致 + 3 枚回读附件
    SHA256 逐位一致；**Adam** lr=0.1 steps=1：loss `0.21050114929676056`（降 `1.9475817680358887e-05`），
    候选 `sharpness=0.1000034287571907` 位对拍一致、sha `d90bff7c1c6a1856…`（与 SGD 不同 = 策略可替换）、
    `runtime.lua` 前/后 SHA256 相同（引擎不改配置）；**门关热重载对照**：optimizer=none 热改 0.9 后 loss
    `0.21202896535396576` == 启动即 0.9 参考 `0.21202896535396576` 且异于 base。读数/日志落
    `build/training_fixture_optimizer/`（不入 git）。
  - **验证**（逐条取退出码）：`just reflect` rc=0（无生成物 diff）；`just lua-graph-api-check` rc=0；
    `just gates` 六步 rc=0（build / test 2668 例 / 447435 断言两轮一致 / tools-check / checks --strict /
    rtgi-gate-on / velocity-check）；`just fsr-own-oracle-gpu` rc=0（15 组 A1/A0 全 PASS + 两跑确定性 +
    反向锚 17/17）；`just upscale-grad-check` rc=0（38/38 + chain 6/6 + 反锚①-④ + bug 探针）；`just smoke
    --aa fsr` rc=0（errors=0 warnings=3，纯黑 0.075%）；三张 1280×720 截图锚逐位不变：`aa_fsr_spatial`
    `5e6e3c4b30d3c0bcb3764b328184b3ad`、`aa_fsr_spatial_075` `ac3dd5f9a9abfdd581dccded2b634c7f`、
    `aa_fsr_ssr` `0ee7deb4d807e1a531cad48977fc36d0`；既有五夹具 `--selftest` 全 rc=0；真跑
    `training_loss_check.py` rc=0（loss `0.231164783` 不变）、`training_rcas_grad_check.py` rc=0（解析
    `0.000105275767` vs rawFD `0.000104233623` rel 1.0% 不变）、`training_accum_grad_check.py` rc=0（base
    `0.237740755`、velocity 解析 `0.000381375547` vs rawFD `0.000391503175` rel 2.59% 不变）；
    `just checks --strict` rc=0（style/doc 0 警告；新单元 import 闭包 ≤60）。
  - **残余/下一刀**：阶段 4 TBPTT（K=4/8、窗口边界 detach、history 梯度缓冲/checkpointing）、正式 loss
    的时域项（红线）、训练循环/数据加载与留出集、首次自动调参闭环；GPU 优化器 pass 仍推迟；候选参数
    暂不提供自动回灌/加载器（按用户验收后手工/脚本回灌 `fsr.tunables`）；`/state` 不申报优化器缓冲参数
    （优化器输出 = 候选文件 + 画面 loss 读数）。

### 阶段 4：TBPTT + 序列训练循环 + 首次自动调参闭环

> **阶段 4 前置调研与用户拍板（2027-01-01；已开工）**：
> - **已核实事实**：
>   - `gt-dynamic-seq-v1` 每帧实测已存低分辨率输入（`inputs/{color,scene_hdr,depth,velocity}.bin`，
>     velocity 为基空间 un-jittered MV）+ `gt/gt_scene_hdr.bin`；manifest 有 `jitterPhase/stateHash`，
>     但没有上一帧 upscale 输出、没有独立全分辨率 MV、没有训练/验证 split 字段；
>     `training_dataset` 目前只加载单帧 GT（`frame_index`）。
>   - 图执行模型 = 单帧静态图、每帧录制一次（`Renderer::drawFrame`）；
>     Lua plan 只产静态图不做帧循环；无跨帧 barrier/资源生命周期账本先例；
>     内核无 rewind/snapshot（`/sim/control` 只 forward 步进，T3 snapshot/restore 未开工）；
>     离线多帧先例 = `tools/fsr_own_oracle/main.cppm`（直接 dispatch、合成输入、不走图）。
>   - 现有历史态是 ping-pong 图像（`internal_upscaled_1/2`、`luma_history_1/2`、`accumulation_1/2`），
>     图执行器不交换图像，相位由节点体按 `isOddFrame` 选；单帧同图只能做 K=1 history detach；
>     TBPTT 的 loss_t 对 t−1 历史/参数的梯度必须**窗口末延迟反序传播**（forward-time 单遍只能
>     K=1 或 RTRL/前向模式，不是计划的 reverse-mode TBPTT）。
>   - 时域状态盘点：TAA/RTGI 去噪尾/ReSTIR GI·DI/SSGI/水面/自家上采样均为**图附件 `history=true`
>     + 帧末 commit blit 写者**同一形态；重投影几何已收口 `kdx/shaders/temporal_reprojection.slang`
>     （8 消费者 import），reset/失效事件已收口 `history_events` + `taa_jitter`；仍重复的是
>     disocclusion 判定/邻域 clamp/history 采样网格/velocity 采样缩放（非 TBPTT 本刀范围）。
>     无 K 槽多帧 history 先例（ReSTIR 窗长=单 reservoir 权重累积）；`historyDetach` 在
>     `docs/数学视图_plan.md` 已定为显式边策略；现有转置数学只有空间维，没有时间维 adjoint。
>   - `history=true` 只改 barrier/编译语义（首手读上一帧、豁免读前置、至少一写者），执行器不交换
>     图像；`resident` 仅 buffer/AS，**无图像级图外持久资源先例**；RT 缓存按名复用、失配才重建
>     且槽号不换；训练附件末尾追加不移动既有槽位。
>   - 正式时域 loss 现状：`training_loss.comp.slang` 仍为线性 HDR RGB L2 占位（头注留挂点）；
>     时域项论文 eq.3 需要当前/上一帧输出与 GT、共用 un-jittered MV warp；`imgqa seq-metrics`
>     已有 warpL1/flicker/frozenGhost 纯函数可复用为口径/独立对照；训练图当前无 prev-out history
>     附件、无 prev GT、无 velocity/depth 训练槽。
>   - 现有 host 优化器每帧一步（`upscale_own:optimizer`）、无窗口梯度累加/grad norm 日志/
>     训练循环/checkpoint；候选参数只落文本文件不自动回灌。
>   - 量级（粗算未实测）：1280×720 下 7 枚 history/状态约 32MB/帧（640×360 约 8MB/帧），
>     激活 checkpoint 每帧约 20–60MB，K=8 达数百 MB；目前无显存预算门禁。
> - **用户 2027-01-01 拍板（方向）**：
>   - **图仍单帧静态 + host 驱动窗口循环**（图不需要懂跨帧；拓扑不同的 forward/reverse 段编
>     静态 plan，不靠每帧重编译，记录/提交按需多次）；
>   - **给图加按需启用的状态缓存**：沿用现有 `history` 附件形态（history 槽 + 检查点激活槽 +
>     `dhistory` 邻接状态），只在训练能力声明时启用/分配，交付 `aa=fsr` 零挂载；不新造第四套
>     时域重投影/状态机制；
>   - **补 pass1–4 与 7 枚 history 边的时间维 adjoint**（现网 K=1 detach 的数学缺口，非缓存
>     白拿）；loss 口径推荐空间 L2 + 时域 L1 warp（`λ_T=0.05`，K=1 prev-out detach）、留出集
>     保持 `gt-dynamic-seq-v1` schema + 外置 split 列表、候选仍不自动回灌，按此推进。
> - **实施切片（按序，低风险先行）**：
>   1. ✅ 已落地（2027-01-01）多帧数据窗口加载器 + 外置 split/留出校验：
>      `kdx/base/training_dataset.cppm`（`loadTrainingGtWindow`/`loadTrainingInputFrame`，解析住
>      `:impl`，half→float 吃 `raw_image::rawHalfToFloat` 单源）+ `kdx/base/training_split.cppm`
>      （`gt-split-v1` 外置列表，归一化去重 + train/validation 重叠隔离）；判据
>      `tests/test_training_dataset.cppm`（M1–M14）与 `tests/test_training_split.cppm`（M1–M11）；
>      契约 → `docs/GT口径与序列格式_规范.md` §2.6。不接 `TrainingConfig`/主循环（后续切片）。
>   2. ✅ 已落地（2027-01-01）正式 loss 的 K=1 时域项：`TrainingConfig` 增 `loss="l2"|"l2_temporal"`
>      与 `temporal_weight`（缺省 0.05、有限 ∈[0,1e6]、l2 时出现即拒；不新增 `fsr.tunables` 键）；
>      `training_math_temporal.slang` + `training_loss_temporal.comp.slang` +
>      `training_temporal_dloss.comp.slang`（空间 L2 + 时域 L1 warp、`N_valid` 有效像素归一、
>      prev-out detach、首帧跳过经 `UpscaleFrameParityState::isFirstFrame`）；训练图
>      l2_temporal 形态末尾追加 `training_prev_out`（history）/`training_prev_gt`/
>      `training_velocity`/`training_temporal_diff` 与 2 枚上传 buffer + 4 条 pass
>      （13 pass/23 附件；l2 仍 9/17 零挂载）；数据经 `training_dataset` 唯一入口
>      （`loadTrainingGtWindow(frame_index-1,2)` + `loadTrainingInputFrame`）；夹具
>      `tools/training_temporal_loss_check.py`（`--selftest` 19 项 + 真 GPU identity/冻结/错帧/
>      λ 缩放与退化/全 invalid/运动/0.75 缩放/两跑逐位 + raw FD 与 dParams λ 线性：λ FD
>      `0.216667056` vs 解析 `0.216666667` rel 1.8e-6、sharpness dParams 斜率 `0.000276514`）；
>      契约/反锚 `tests/test_training_graph.cppm`（M8：l2 零挂载、prev-out 无 adjoint 边、
>      prev GT/velocity 仅 loss 读）；读数 → `build/training_fixture_temporal/readings.json` /
>      `docs/近期实测数据.md §10`。
>   3a. ✅ 已落地（2027-01-01）时间维 warp 转置 adjoint（K>1 TBPTT 的 prev-out 历史 seed 原语）：
>      `training_math_temporal.slang` 增定点拆分/缩放/有效计数纯函数（确定性整数商/余数两字
>      `TrainingAccumCell` 原子加，加法交换结合 ⟹ 调度顺序无关；量程/精度/非有限守卫推导见
>      头注）+ `training_contract.slang` 加 `TrainingAccumCell`（24B）+ 三枚图内 compute
>      （`training_temporal_prev_out_clear` bodyOwned 清零 → `training_temporal_prev_out_adjoint`
>      scatter 反投 → `training_temporal_prev_out_finalize` 定标输出；公式
>      `dL/dprev_out[p] = −Σ_q w_{q→p} sign(Δp−Δg) λ_T/(3N_valid)`，负号来自
>      `Δp = out − warp(prev)`）；训练图 l2_temporal 形态末尾追加
>      `training_prev_out_dgrad`（输出分辨率 rgba32_sfloat，alpha 0）+
>      `training_prev_out_dgrad_accum`（GPU-only 定点累加 buffer），三 pass 插在
>      `training_temporal_dloss` 后、反向前（16 pass/25 附件；l2 仍 9/17 零挂载；原槽号不动）。
>      **K=1 detach 不变**：dgrad 只作 K>1 历史 seed、K=1 无任何消费者、不进 dParams/优化器
>      （图事实反锚）；读回白名单 28→29（`training_prev_out_dgrad`）；夹具
>      `tools/training_temporal_warp_adjoint_check.py`（`--selftest` 29 项：阳性/反锚/FD；
>      真 GPU 7 场景 + 两跑 SHA 逐位：GPU vs CPU f64 精确转置 max abs `6.94e-12` /
>      max rel `6.1e-5`（render075，余场景 ≤`3.6e-14`/`9.9e-8`），identity/λ=0/全 invalid
>      全 0，N_valid 与 CPU 逐个相同；读数 → `build/training_fixture_warp_adjoint/readings.json`）；
>      契约/反锚 `tests/test_training_graph.cppm`（M8 扩：dgrad 无 K=1 消费者/不写 dParams、
>      l2 出现新 pass/buffer 必红、accum 三段外部 buffer 屏障）。架构常量：P3b-BUF 图计划
>      buffer 屏障白名单 `isGraphPlanSyncedBuffer`（`reconcileAttachmentSyncEdges` 豁免 +
>      装配账本要求编译产物真有屏障）。
>   3b. ✅ 已落地（2027-01-01）dev-only **离线 TBPTT K=2/K=4 执行器 + K 槽状态缓存合同**
>      （`tools/fsr_own_oracle --tbptt`；`tbptt.cppm`/`tbptt_gpu.cppm`，前向复用拆出的
>      `forward.cppm` + 共用 `gpu.cppm`；共享生产/训练 SPV 与 `compute_bindings_generated`，
>      不抄第二份 Vulkan 锅炉/绑定号；dev 辅助 `tbptt_seed_add.comp.slang` 由夹具用
>      `#COMMON` flags 编 SPV；不改生产图/host 主循环）。**窗口数学（候选 1）**：窗口 loss =
>      Σ_t L_t（l2_temporal：空间 L2 + 时域 L1 warp，λ_T=0.05）；帧 t 的 loss 产
>      `dL_t/dout_t` 与切片 3a `dL_t/dprev_out_{t-1}`；反向 seed_t = dloss_t + dgrad_{t+1}
>      （固定相加），反向链复用现网 rcas→accum→accum_lr→instability→reactivity→
>      dparams_reduce；dParams 按帧升序固定累加，不每帧更新参数；窗口首帧 prev_out dgrad
>      丢弃（窗口边界 detach，不越窗）；burn-in 帧只推前向不算 loss/反向。**K 槽状态缓存
>      合同（后续生产图“按需状态缓存”草案）**：按窗口帧存 9 枚前向 history 状态快照
>      （`internal_upscaled_1/2`、`luma_history_1/2`、`accumulation_1/2`、`luma_1/2`、
>      `new_locks`）+ 1 枚 rgba16 输出快照（承担 `training_prev_out` 历史语义）；反向时恢复
>      该帧快照并重放 8 pass 得到 `training_*_adjoint` 读取的全部前向激活/中间附件
>      （loss/dloss/dgrad 由缓存 out + 数据集输入/GT/velocity 重算，不另存 2 枚 RGBA32/帧；
>      若改存每帧 +32 B/输出像素）；恢复只覆盖 9 枚 history 状态，其余由重放+清值动作重建。
>      状态缓存恢复语义可用 `--verify-replay` 回读重放 out 与原快照逐位比对（实测全 true；
>      `wrong-state-slot`/`no-restore` 变异必红）。夹具 `tools/training_tbptt_check.py`
>      （`--selftest` 11 组；真 GPU：K=2/K=4 × burnin 0/1 raw FD 正锚、identity=0、
>      no-dgrad/sign-flip/self-frame/next-frame/half-dloss/leak-prewindow 反锚、wrong-slot/no-restore
>      缓存变异、两跑 `result_sha`/dump 逐字节、640×360/1280×720 实测显存；读数 →
>      `build/training_fixture_tbptt/readings.json` / `docs/近期实测数据.md §11`）。
>      关键读数：K=2 B=0 解析 `-1.193772e-4` vs 4 阶 5 点 FD `-1.186370e-4` rel `0.62%`
>      （容差 2% 同既有 rcas 夹具）；K=1 detach 冒充 rel `35.2%` 必红（跨帧边占解析
>      `35.7%`）；K=2 B=1 边界冻结 FD rel `0.41%`，不冻结（full FD）差 `16.8%`，
>      leak-prewindow rel `17.4%`（vs frozen）且与 full FD rel `0.37%`；K=4 B=0 rel `0.26%`；
>      两跑逐位一致；VVL 0 error；前向 oracle 回归 `just fsr-own-oracle-gpu` 15 组 PASS。
>      内存（render=upscale 1:1，按 `VkMemoryRequirements.allocationSize` 实测求和）：
>      640×360 每帧缓存 `11.20 MiB`（K=2 `22.41`/K=4 `44.81`）；1280×720 每帧 `44.06 MiB`
>      （K=2 `88.13`/K=4 `176.25`）。**下一步生产拓扑意义**：把该 slot 快照/重放合同接进
>      训练子系统的 host 窗口循环（单帧静态图多次执行 + 按需状态槽/恢复，不改交付
>      `aa=fsr`）；non-sharpness 旋钮改变前向 history 状态，其 FD 还需后续补 pass1–4/
>      history adjoint（候选 2/3），本刀只验证候选 1 + 状态缓存契约。
>   3. 按需训练状态缓存（K 槽 history/checkpoint/dhistory）+ dev-only 离线执行器验证 K=2/4
>      TBPTT 数学（burn-in no-grad/窗口 detach/跨帧累加/FD 对拍/内存量测）→ 再定生产 host 循环
>      如何调多次图执行；（离线合同与 K=2/K=4 验证已由 3b 落地；本条剩生产图按需状态缓存
>      接入 + host 多次图执行拓扑）；
>   4. ✅ 已落地（2027-01-01）dev-only **离线序列训练循环 + 首次自动调参闭环**：
>      `tools/fsr_own_oracle --train`（`train.cppm`）复用 `tbptt.cppm` 新导出的
>      `TbpttSession`（设备/前向/训练资源/状态槽/管线建一次、窗口循环复用；窗口执行核心
>      抽出 `runBpttWindowCore`，`--tbptt` 与 `--train` 同一份前向/loss/反向/状态缓存，
>      `--tbptt` 既有读数逐位未变）；`training_dataset` 增 `trainingDatasetFrameCount`
>      （manifest 帧数，供窗口采样越界 fail-fast，测试 M15）。**数据/留出**：`--data-root`
>      + 外置 `gt-split-v1`；split 重叠/重复/未知键由 loader 拒，split 项缺目录/坏 manifest
>      或数据根存在未登记序列目录 = fail-fast；训练只读 train 序列、验证只读 validation
>      序列；窗口采样式 `s + B + K <= frameCount`（`--start-frame`/`--stride` 默认 K/
>      `--window` 默认 2 支持 K=1 dev 对照/K=4、`--burnin` 默认 0 只推前向），每窗口独立
>      片段（段首 reset、会话每窗口清到干净初态、跨窗不携带 history；与切片 3b 候选 1
>      口径一致），无合法窗口 fail-fast。**损失红线**：`--loss l2` 或 `--temporal-weight 0`
>      正式训练直接拒（只有显式 `--allow-nonformal-loss` dev diagnostic 放行且结果
>      `formal=false`）。**优化器/训练调度**：首期 6 语义标量（默认 `UpscaleTunables{}` 或
>      `--init-param key=value` 注册表域校验），窗口末一步复用 kdxbase `upscale_optimizer`
>      （SGD/Adam/域 clamp/Adam m,v,β^t/非有限守卫/步数上限不写第二份公式）；6 维语义梯度
>      L2 范数 + `--grad-clip`（记录裁剪前后范数/缩放）+ `--min-grad-norm` 提前停；`--steps`
>      为总步数目标（跨续跑累计、上限 100000、优先于 `--epochs`），固定顺序 = train 列表
>      序→窗口升序循环。**验证/留出**：固定 validation 窗口列表顺序、`computeGradients=false`
>      只前向+loss、不更新参数/优化器、不用于 early-stop 选择；每 epoch 末/结束报读数；
>      初始/最终 train 全量评估同法。**checkpoint/候选**：行式纯文本
>      `knodax-training-checkpoint v1`（optimizer/lr/step_count/adam m,v,β^t/config/6 参数，
>      `%.17g` 往返；续跑窗口游标由 step_count 推出，`--steps` 总目标 ⟹ 分段续跑 final
>      参数/候选/checkpoint/后续步记录/最终验证与单跑逐字节一致）；候选 Lua 表唯一实现
>      `upscaleTrainingCandidateText` + `file_io::writeTextAtomic`（拒绝 `runtime.lua`、不
>      落 git/不自动回灌）。夹具 `tools/training_sequence_check.py`（`--selftest` 25 组；
>      真 GPU：自包含 train/val 两序列 + split；SGD 4 步 train 全量 `0.0013100017 →
>      0.0013097087` 降 `2.93e-7`、sharpness `0.2 → 0.20107409`（`shading_change_scale`
>      `-6.38e-6`、`min_disocclusion_accumulation` `+5.07e-7` 如实记录，结构零
>      `velocity_factor`/`reactiveness_scale`/`accumulation_added_per_frame` 逐位不动）；
>      Adam 2 步 `0.0013100017 → 0.0013094756` 且每步与独立 Python 参考逐位对拍；验证
>      `0.0011651352 → 0.0011648581`，初始首窗与独立 `--tbptt` 复算逐位同
>      `0.0006172452121973038`；改 validation 数据只改验证读数、训练步/参数/候选/checkpoint
>      逐字节不变；两独立进程 `run_sha=4599cbbf…`/候选 `ec73f65a…`/checkpoint 逐字节一致；
>      续跑等价通过；反锚 `--loss l2`/λ=0 拒（diagnostic 放行 `formal=false`）、split 重叠/
>      未知/未登记序列/窗口越界/坏帧/candidate runtime.lua/不可写目录拒、`--ablate no-dgrad`
>      相对正常 K=2 sharpness 梯度 rel `35.67%` 必红（参数步进不同）、伪造验证读数抄训练集
>      被独立复算判红；K=1 对照（`temporal_active` 全 false、loss `6.93e-5`）与 K=4
>      （`temporal_active=[F,T,T,T]`、grad norm `3.93e-4`）与 K=2 B=1（burn-in 1，窗口帧
>      2、`temporal_active=[T,T]`、grad norm `2.21e-4`）读数；梯度裁剪 post norm
>      `9.999999e-6`；会话总分配 `34,430,832 B`、4 步+评估约 `0.45–0.47 s`（320×180，RTX 5090）；
>      读数 → `build/training_fixture_sequence/readings.json` / `docs/近期实测数据.md §12`）。
>      `just gates` 六步 rc=0；`training_tbptt_check.py` 真跑回归（K=2 B=0 解析
>      `-1.193772e-4` 等读数逐位同 §11）；`just fsr-own-oracle-gpu` 15 组 + 反向锚 17/17。
>      **残留**：pass1–4/history adjoint 仍未做（非 sharpness 旋钮当前只拿到当帧链/候选 1
>      prev_out 边可见的梯度，结构性零按现场记录）；验证集目前只做留出序列 loss 读数、
>      未接 `just regress`/smoke A/B 与感知/伪影判据；K=4 为可选读数非正式主档。
>   5. 补 pass1–4/history adjoint（序列训练循环/留出/日志/checkpoint/候选已由切片 4 落地）。

1. **TBPTT**：warmup burn-in（no-grad）+ 窗口 K=4/8；窗口边界 detach history（forward 状态
   照传）；history 梯度缓冲 ping-pong（adjoint state）；gradient checkpointing（按需每帧/pass
   重算）或先小分辨率/裁剪验证内存；参数梯度跨帧累积+窗口后优化器更新；梯度裁剪/grad norm
   日志；短窗口梯度 vs 有限差分对拍（K=2/4）。
2. **训练循环/数据**：读 `manifest` 序列加载器；序列窗口采样；训练/验证留出；loss = 逐帧 GT
   偏差 + 时域项（warp/flicker/ghost 权重可配，硬红线：无时域项不跑正式训练）；空间 crop+halo
   或整帧（先量）；种子/配置/版本入日志与 checkpoint；导出候选参数表（`fsr.tunables` 格式）。
3. **首次自动调参闭环**：以现有 5 旋钮（或体检后确认有梯度的首期标量）为起点，在 GT 静态+动态
   序列上训练，在留出序列 + 现有 `just regress`/`smoke` 上做 A/B；记录训练/留出读数与伪影
   （ghosting/flicker/disocclusion）；**默认不自动改**，产出候选表供用户验收/决定是否翻默认。
   若指标被度量骗（如时域项缺失导致 ghosting）必须能被留出/反锚抓住。
4. 读数记录到 `docs/近期实测数据.md` 或计划流水账（按仓规）；不达标/负结果也如实记录。

> **阶段 4 收口（2027-01-01；默认不改，候选表供用户验收）**：
> - **落地**：
>   - 离线执行器加 dev-only 序列导出 `--eval-dump <dir>`（`train.cppm` + `tbptt.cppm`
>     导出 `runTbpttSessionSequenceDump`）：对每个 validation 序列做**连续前向**（帧 0 reset、
>     后续帧携 history，不是每窗 reset 的窗口片段），逐帧写
>     `<dir>/<seqKey>/frame_%04u.bin`（KDXRAW01 `rgba16_sfloat` 输出分辨率 = `imgqa
>     seq-metrics --pred` 单源口径；文件 SHA/顺序进结果 JSON + `run_sha`；拒绝路径文件名
>     `runtime.lua`）；`--eval-only` 配 `--checkpoint-in`（候选）或不带（默认）导出 A/B 两臂。
>   - `TbpttGpu` 训练描述符池按窗口重置（`resetPool`；dispatch 逐次 `queueWaitIdle` ⟹ 无在飞
>     引用）：修训练步数多时 `vkAllocateDescriptorSets(tbptt)` 池耗尽（1024-set 池每 dispatch
>     分配且从不回收，超过约 20 步即失败）；不改变结果——`training_sequence_check` 4 步
>     `run_sha` 仍为 §12 记录的 `4599cbbf…`，32 步长训练前 16 步记录与 16 步单跑逐位相同
>     （`readings.json` `long_train_pool_reset`）。
>   - 新夹具 `tools/training_candidate_check.py`（stdlib-only，`--selftest` 46 组正反锚 +
>     真 GPU 全流程）：自包含含 seq-metrics manifest 字段的 train/val 序列（GT = 基线前向
>     `out + 0.05·(gt_base − out)`）、SGD lr=1.0 `--steps 16`（4 epoch）、候选 Lua 表 +
>     checkpoint、默认/候选 `--eval-dump` + `imgqa seq-metrics`、指标反锚、staging 引擎
>     `fsr.tunables` 回灌；读数 → `build/training_fixture_candidate/readings.json` +
>     `logs/*.log`。
> - **训练/留出读数**（320×180，RTX 5090）：
>   - train 全量窗口均值 loss `0.001310001673 → 0.001308840776`（降 `1.1609e-6`）；validation
>     留出 `0.001165135162 → 0.001164025307`（降 `1.1099e-6`）；16 步梯度范数
>     `1.2676e-4 … 3.1752e-4`（健康非零）。
>   - 参数：`sharpness 0.2 → 0.20429133`（`+4.2913e-3`）、`shading_change_scale
>     1.0 → 0.99997443`（`−2.5570e-5`）、`min_disocclusion_accumulation
>     -0.33333334 → -0.33333132`（`+2.0266e-6`）；`velocity_factor` /
>     `reactiveness_scale` / `accumulation_added_per_frame` 全步梯度 0、逐位不动（结构性零）。
>   - 确定性：两独立进程 `run_sha=9ede8527…` 相同；候选 SHA256 `5cef27fd…` / checkpoint
>     `7a3e7d0e…` 逐字节一致；导出帧默认两跑/候选（Lua 表 `--init-param` 注入 vs
>     `--checkpoint-in` 注入）逐位一致；导出默认 6 帧 SHA 与独立 `--tbptt --window 6
>     --dump-dir` 的 `out_i.bin` 逐字节相同（真 GPU 同一前向，不是第二套实现/CPU 抄）；
>     `seq-metrics` 同输入两跑 JSON 逐字节一致。
>   - 耗时/显存：训练 16 步 + 初/终评估 `1.06 s`（step `0.587 s` / eval `0.408 s`）；
>     会话总分配 `34,430,832 B`（同 §12）。
> - **留出序列 A/B（`imgqa seq-metrics`，`summary.window`；默认 vs 候选）**：

| 指标 | 默认 | 候选 | 变化 |
|---|---:|---:|---:|
| `mae` | `0.006461031` | `0.006454551` | `−6.479e-6` |
| `l2` | `0.007914634` | `0.007906142` | `−8.492e-6` |
| `warpL1` | `0.009739479` | `0.009732444` | `−7.035e-6` |
| `flickerExcessL1` | `0.008033035` | `0.008032176` | `−8.589e-7` |
| `frozenGhostShare` | `3.3610e-6` | `3.0652e-6` | `−2.958e-7` |
| `updateRatio` | `1.048138` | `1.048175` | `+3.753e-5`（非误差量，如实记录） |
| `disoccShare` | `0.0105278` | `0.0105278` | 不变（几何决定） |
| `disoccMae` | `0.00592560` | `0.00592475` | `−8.534e-7` |

>   留出 loss 下降、空间/时域误差指标全部不退化（`updateRatio` 距 1 略增 `3.75e-5`，分母
>   `gtChange` 固定而候选 `predChange` 略增——非误差指标，如实记）；
>   **指标真实性反锚**：identity（self 与 pred 拷贝两路）`mae/l2/warpL1/flickerExcessL1/
>   frozenGhostShare=0`、`updateRatio=1.0`；冻结历史（恒定首帧）`frozenGhostShare=0.3435`、
>   `updateRatio=0.3425` 必被抓 ghosting；错帧（交换 2/3 帧）`mae=0.05066`（默认 7.8×）、
>   `warpL1=0.11415`（默认 11.7×）显著变化；全零 pred（`mae=0.3999`、`frozenGhostShare=1.0`、
>   `updateRatio=0`）被不退化判据拒；候选未生效（导出与默认逐位同）被"候选确实被消费"判据拒；
>   空目录 / 缺帧（idx=5）/ 尺寸 160×90 均 `imgqa seq-metrics` rc=3 fail-fast 并点名；
>   `disoccShare` 三臂逐位同（几何不变量）。
> - **候选回灌 `fsr.tunables`（引擎真跑，staging 配置副本）**：候选 6 键写入 staging
>   `runtime.lua` 的 `fsr.tunables`（严格 `UpscaleParamSpec` 域校验，**不 clamp**；域外写
>   staging 反锚 = 引擎 rc=255 启动拒绝并点名 `fsr.tunables.sharpness 必须 ∈ [0, 1]（读到
>   1.5）`）。`aa=fsr` + 纯空间（`temporal=false`/`jitter=false`）+ 确定性 sim：
>   - `/state.fsr.tunables`：默认 = `FsrTuning{}`（`sharpness 0.20000000298` / `1/1/1/1/3/
>     -1/3`）；候选 = 6 字段逐位等于候选表（`sharpness 0.20429132879`、
>     `shadingChangeScale 0.99997442961`、`minDisocclusionAccumulation -0.33333131671` …）。
>   - 行为变化：默认 vs 候选 `upscale_out` 回读 SHA 不同（`ca01a7e7…` vs `3d1fe7c4…`），
>     最大绝对差 `0.0009765625`（f16 1 步）；`/shot` 截图 PNG 逐位不同
>     （md5 `fe1b5e83…` vs `f9891cca…`）；默认/候选各两独立进程回读与截图逐位一致。
>   - 越权/非法红线：`--candidate-out configs/runtime.lua`、`--eval-dump configs/runtime.lua`、
>     `--init-param sharpness=1.5`、`--init-param sharpness=nan` 均 rc=2 拒并点名；引擎不改写
>     staging `runtime.lua`；仓库 `configs/runtime.lua` SHA256 全程未变
>     （`f3f91ff4140d838d…`）。
> - **默认不变审计**：`just smoke --aa fsr` PASS（errors=0 warnings=3，纯黑 0.075%）；三张
>   1280×720 截图锚逐位不变：`aa_fsr_spatial` `5e6e3c4b30d3c0bcb3764b328184b3ad`、
>   `aa_fsr_spatial_075` `ac3dd5f9a9abfdd581dccded2b634c7f`、`aa_fsr_ssr`
>   `0ee7deb4d807e1a531cad48977fc36d0`；`configs/runtime.lua` 未写 `tunables`、候选表不自动
>   加载（`--eval-dump`/候选落盘均只在显式路径）。
> - **验收逐条自评**：① TBPTT 梯度对拍通过（`training_tbptt_check.py` 真跑回归：K=2 B=0
>   `-1.193772e-4`/FD rel `0.62%` 等读数逐位同 §11）；② 训练/留出 loss 下降且时域指标不
>   退化（上表；`updateRatio` 微增如实记）；③ 候选参数表可回灌 `fsr.tunables` 并验证行为
>   变化/默认不变（上节）；④ 全门禁绿（`just gates` 六步 rc=0，日志
>   `build/training_fixture_candidate/logs/gates_*.log`；`imgqa selftest` rc=0；读数 →
>   `docs/近期实测数据.md §13`）；⑤ 阶段结束停下汇报。
> - **残留/下一步**：① 候选 2/3（pass1–4 与 7 枚 history 边的时间维 adjoint）未做 ⟹
>   `velocity_factor`/`reactiveness_scale`/`accumulation_added_per_frame` 当前结构性零梯度
>   （全步 0、参数逐位不动），只有 `sharpness`/`shading_change_scale`/
>   `min_disocclusion_accumulation` 拿到梯度；② 生产图按需状态缓存 / host 窗口循环未接
>   （仍单帧静态图 + 离线 `TbpttSession`）；③ 验证指标只报合成留出序列，未接 `just
>   regress`/smoke 画质 A/B 与感知判据（`seq-metrics` 是 report-only）；④ K=4 仍为可选
>   读数非正式主档；⑤ 收益量级小（sharpness `+0.0043`，留出 `mae −0.10%`）⟹ **不建议
>   现在翻交付默认**，候选表留 `build/training_fixture_candidate/runs/train_main.lua` 供
>   用户验收决定。

**验收**：TBPTT 梯度对拍通过；训练/留出 loss 下降且时域指标不退化（或给出失败归因）；候选
参数表可回灌 `fsr.tunables` 并验证行为变化/默认不变；全门禁绿；阶段结束停下汇报。

### 阶段 5：扩展（后续项，先记账不塞进本期验收）

- 编译期常量/内联数值大规模搬参数缓冲（参数注册表扩展；不逐个暴露配置键）；只在体检证据
  支持时做光滑代理（A1→B 预算显式）；fp16 生产部署接线/QAT（STE 量化）；frame generation
  复用同一 GT/序列/反向图/参数缓冲；CNN 权重二进制 + 张量参数/梯度缓冲/加载器；系统 slang
  bug 修复后移除薄包装；`tools/smoke.py --set` 嵌套表支持（若需要）。

---

## 5. 风险、红线与 scope cut

- **GT 正确性风险**：域不一致（不同渲染器/去噪/后处理）、jitter/相位混入目标、tonemap 前
  下采样、运动模糊不匹配、错状态配对、采样噪声被学成纹理。护栏：§3.1 口径 + 收敛读数 +
  状态一致性校验 + 正反锚。
- **度量欺骗**：单帧 loss 最优 = 冻结历史 ghosting（债-103）；自监督平凡解；只看训练场景。
  护栏 = 时域项 + 留出场景 + 已知伪影反锚 + 用户/肉眼验收。
- **默认/回归**：训练基础设施不得进交付默认；前向默认逐位不变；任何前向语义/默认改动走
  单独 A/B、A1→B 预算与用户验收。
- **图架构边界**：反向节点/梯度资源是图的一部分（不能长期图外）；屏障/布局只由图发；训练
  模式与交付模式结构隔离；参数/梯度布局单源（反射/生成物），不抄偏移量。
- **梯度正确性/确定性**：Slang `bwd_diff` bug 在仓库 pin 的 2026.16 仍存在（薄包装规避 + 探针；
  系统 2026.22.1 已不复现；也可手写 adjoint 绕开）；手写反向的前向↔反向漂移靠全链梯度体检
  兜底；控制流/折点/FD 在折点附近误差；梯度
  归约确定性；K 窗口边界 detach 的实现必须可断言（测试梯度不回传出窗口）。
- **Slang 版本漂移**：系统 slang 随 Gentoo 更新；记录版本、随时可回退 FetchContent；回归发现
  新 bug 先最小复现再决策。
- **数据规模/许可证**：GT/序列大文件不入 git；资产/场景用于训练数据的授权检查；生成脚本/
  配置/种子/哈希入库；留出集隔离。
- **性能/内存**：全分辨率多帧激活/反向可能爆显存；checkpointing/裁剪/小分辨率先行，先量后
  优化；训练不等于交付性能。
- **scope cut（有接回条件）**：本期不做 CNN/神经升频权重、不做 frame generation 训练、不做
  更大规模参数扫描、不做物理/粒子全量动态覆盖（先相机/物体运动，后续按需要接回）；Gumbel-
  Softmax/RELAX/REINFORCE 仅在出现随机离散潜变量时重开。

---

## 6. 工作量估算（按 2026-12 实测吞吐校准，粗估）

| 阶段 | 估算 | 备注 |
|---|---|---|
| 阶段 0：系统 slang 优先 + bug 探针 | 0.5 天 | CMake/构建/探针/回归；系统 2026.22.1 实测已过 grad-check |
| 阶段 1：GT 基础设施（1A 静态参考 / 1B 动态序列 / 1C 指标） | 1.5–2.5 天 | 复用 `aa=off`+jitter、frame_capture、`/shot`/regress、imgqa；动态状态配对是主要不确定性 |
| 阶段 2：参数注册表 + 全链梯度体检 + 固定梯度 | 0.5–1 天 | 不改前向；体检工具扩展 |
| 阶段 3：反向入图 + 参数梯度缓冲（K=1） | 1.5–2.5 天 | 图/资源/屏障/确定性归约是主要工作量；先确认架构契约 |
| 阶段 4：TBPTT + 训练循环 + 首次自动调参闭环 | 1.5–2.5 天 | checkpointing/内存与梯度对拍是主要不确定性 |
| **合计** | **约 5–8 天** | 先做阶段 0+1，阶段 3 前停下对齐架构 |

---

## 7. 完成形态与重开条件

- 本计划收口后不删：收敛为 `<主题>_规范.md` 或并入对应规范（按 `kdx-doc-placement` 生命周期），
  保留 GT 口径/序列格式/可微边界/参数分层/训练与交付隔离的现行真相源；流水账移走或删除。
- 收口时台账必记**重开时机**：新训练目标（CNN/神经升频、frame generation、感知/perceptual
  loss、path-traced GT）；新可学习离散选择/随机潜变量（才考虑 Gumbel-Softmax/RELAX/REINFORCE）；
  fp16/QAT 生产部署；新的确定性回放/snapshot 能力落地（可简化动态 GT 采集）；系统 slang bug
  修复或版本破坏；`docs/还债总账.md` 债-102 前半（「可微/解析梯度通路打通后作废」）与债-103
  的进展指针同步更新。
- 明确不得失踪的后续项：阶段 5 清单；GT 数据/权重版本与磁盘生命周期；`docs/FSR纳入自身_规范.md §8`
  里尚未做的 fp16 生产接线、更激进 SPD half 等仍由原计划/后续账跟踪。

---

## 8. 收尾：已完成 → 规范去向、未做事项（按优先级）

> 2027-01-01 记录；本计划仍保留作阶段 5/后续重开参考，**下一活跃计划 = `docs/数学视图_plan.md`**。

### 8.1 已完成并沉淀为规范/真相源

| 已完成事项 | 规范/真相源 |
|---|---|
| GT 口径 `GT(t)=R_ref(S(t))`、线性 HDR、输出像素足迹、`gt-dynamic-seq-v1`、stateHash/jitter/覆盖、`imgqa seq-metrics` | `docs/GT口径与序列格式_规范.md` |
| 训练数据窗口/输入帧加载器（`training_dataset`）、外置 `gt-split-v1` 留出列表与归一化/隔离规则、离线导出 pred 目录约定 | `docs/GT口径与序列格式_规范.md §2.6/§3` |
| 自家上采样 8 pass/可替换节点契约、参数存储分层（`fsr.tunables` 标量 vs 权重 sidecar）、固定梯度表、dev-only host 优化器、`loss="l2" / "l2_temporal"` 与 λ_T、时间维 warp 转置 adjoint、K 槽状态缓存合同 | `docs/FSR纳入自身_规范.md §3.3/§3.4/§4` |
| 可微渲染器用途（归因/性价比/死路审计/时间信用拆账/帧内迭代细化观察/时间 adjoint 跨子系统迁移） | `docs/可微渲染器用途_先遣调研.md` |
| 训练/验证/反锚读数与日志（阶段 4） | `docs/近期实测数据.md §10–13`；夹具读数 `build/training_fixture_*/readings.json`（不入 git） |
| dev-only 离线夹具入口（不参与交付） | `just upscale-grad-check`、`just fsr-own-oracle-gpu`、`just sensitivity-check`、`tools/training_{loss,rcas_grad,accum_grad,lowres_grad,instability_grad,optimizer,temporal_loss,temporal_warp_adjoint,tbptt,sequence,candidate,sensitivity}_check.py` |

### 8.2 未做事项（按优先级；每条都要可验收，不静默降级）

1. **P0 — 数学视图（下一项，最优先；`docs/数学视图_plan.md`）**：阶段 0 基线冻结 → 阶段 1
   Math View 声明层（C++ 数据类型单一来源 `MathValueSpec`/`BoundaryOpSpec`/`MathOpSpec`，
   固定梯度 manifest + 源码锚对账，Slang 自由函数反射先 spike、失败退回 C++ 声明表 +
   sourceAnchor + 编译门）→ 阶段 2 敏感度报告 MVP（先吃现有 `training_*` 梯度产物）**均已落地**
   （`docs/近期实测数据.md §14`）→ **阶段 3 P0–P3 已落地**（2027-01-01：债-240 图源统一 Lua
   plan + 显式选路 + 每次 `assembleGraph` 重求值 + 运行期特效语义组合/图重编译 + 图级 `backprop`
   单开关 + builder 强类型升级 + mathOps 扩面 + rcas 单 pass MathRecipe 反向双轨试点，读数
   `docs/近期实测数据.md §15`）→ **阶段 4 P4-A 已落地**（2027-01-01：pass5/6/7 recipe 声明/
   对账/双轨开关，默认手写臂逐位不变，读数 `docs/近期实测数据.md §16`）→ **P4-B1 已落地**
   （PyTorch 式端口/op 声明 + 反射执行元数据 + kdxscene 纯值编译器 + checker 41 锚 + 双轨图
   哈希逐位一致，读数 `docs/近期实测数据.md §17`）→ **P4-B2 已落地**（通用反向节点体 +
   自动 binding 槽/反射 push 写入 + Lua 收回/删旧手写路径，GPU 梯度夹具 `bitwise=True`，读数
   `docs/近期实测数据.md §18`）→ **P4-C1 已落地**（op 级 `adjointEntry` 登记 + `historyDetach`
   显式边策略 + loss/reduction 声明保留，读数 `docs/近期实测数据.md §19`）→ **阶段 5 P5-1
   已落地**（GTAO 非可导纯数学 CPU↔shader 双源镜像锚入 mathOps/checker，读数
   `docs/近期实测数据.md §20`）→ **P5-2 已落地**（SSGI 7 条 nonDiff 双源 op，读数 §21；
   下一 = 阶段 5 后续消费者，详见 `docs/数学视图_plan.md` 阶段 4/5）。
   **C++ 提供数据类型/
   声明是这条线的维护性主线**：让参数、边界、梯度代理、结构性零都从 C++ 声明/生成物消费，少抄表/
   少手写字符串。
2. **P1 — TBPTT 完整时间 adjoint（候选 2/3 + pass1–4）**：当前只接 temporal loss 的 prev_out
   warp 边（候选 1）；未接 `accumulation`（p5 prevAccumSample，解锁
   `accumulationAddedPerFrame`）、`internal_upscaled`（p7 4×4 Lanczos2+重投影，速度因子主路径）、
   `luma_history`（p6 置换/相似度）、pass1–4 的常数停边与反投；未做前
   `velocity_factor`/`reactiveness_scale`/`accumulation_added_per_frame` 结构性零梯度。
   随做随更新反向完备性声明/图事实对账/反锚，并修定点计数 `n=round(readout.w)` 在 >2^24
   像素时的计数通道限制。
3. **P1 — 生产图按需状态缓存 + host 窗口循环**：离线合同已定（9 枚 history 状态/帧 +
   1 枚 out 槽、K 槽快照/恢复/重放、窗口边界 detach、burn-in no-grad），但尚未搬进生产训练图/
   训练子系统；需把 K 槽缓存（按需启用、交付零挂载）、host 多步执行/窗口末延迟反向/窗口末
   优化器步进接上，并保持「图单帧静态 + 无跨帧屏障账本」的既有边界。现网训练图仍 K=1 单帧。
4. **P1 — 训练/推断分离与部署边界**：目前训练能力在 `training` 子系统声明/`aa.fsr` 双闸/
   `tools` 离线执行器中 dev-only；仍需一次显式审计/固化：交付运行时/交付图不挂训练 pass、
   梯度缓冲、状态缓存、数据 loader 或优化器；训练侧导出格式（标量 `fsr.tunables` Lua 表 +
   将来张量二进制 sidecar + 版本/哈希/加载器）与推理侧加载路径分开；训练/推断共享的只有
   参数缓冲与数学原语，不把训练调度/序列窗口/checkpoint 带进交付包。
5. **P1 — 目标游戏真实场景首次自动调参**：目前只用合成/样例序列（320×180）验证通路，
   收益很小（3/6 旋钮有梯度、sharpness `+0.0043`、留出 `mae −0.10%`），候选表**不翻默认**；
   下一步用目标游戏自己的场景/机位采集 `gt-dynamic-seq-v1` 序列与留出机位/运动，跑完整
   训练/留出 `seq-metrics` + `just regress`/smoke A/B + 伪影观察，再由用户验收是否翻默认。
6. **P2 — fp16 部署接线 / 量化（QAT/STE）**：当前 fp16 仅 dev-only kernel/对拍
   （`just fsr-own-fp16-check`），未接生产构建/运行时选择；训练仍是 fp32 master，未做 STE/QAT、
   per-channel/per-tile scale、权重导出/加载与设备能力/shape 选路（DNN/INT8/FP8/cooperative
   matrix 路线见 `docs/DNN加速与量化_调研.md`，只调研未改代码）；部署精度预算与 A1→B 降档
   须单独立账。
7. **P2 — GPU 优化器 / 帧内迭代细化**：host 优化器（waitIdle+读回+CPU 步进）只够 dev 单步验证；
   GPU 优化器 pass 推迟；「帧内 4–6 次梯度细化提升单帧画质」是 `可微渲染器用途` 记录候选方向，
   需 GPU-resident 更新、无 GT 目标的空间保真/反冻结先验与帧预算/画质门禁，现阶段不立项。
8. **P2 — 阶段 5 扩展清单（保留）**：编译期常量/内联数值大规模搬参数缓冲（参数注册表扩展，
   不逐个暴露配置键）；有体检证据才做光滑代理（A1→B 预算显式）；frame generation 复用
   GT/序列/反向图/参数缓冲；CNN 权重二进制 sidecar + 张量参数/梯度缓冲/加载器；系统 slang
   修复后移除薄包装；`tools/smoke.py --set` 嵌套表支持。
9. **P2 — 小项技术债**：`/readback` 白名单随训练附件增至 29 枚（训练夹具调试用）；离线执行器
   逐窗构建 descriptor/pipeline 的耗时成本（`resetPool` 已修池耗尽）；验证指标只报合成留出
   序列（未接感知/回归画质判据）；K=4 仍为可选读数；`tools/check_shader_deps.py` R8
   既有 upscale shader `#ifdef` 基线陈旧（非阻断）。

### 8.3 重开时机

- 动工 `docs/数学视图_plan.md`（已在队列首位）；候选 2/3/历史 adjoint 或生产状态缓存/host 窗口
  接线立项；目标游戏真实场景序列采集与训练；fp16/QAT/DNN 部署；CNN 权重/张量参数缓冲；
  frame generation 训练复用；感知/perceptual loss 或 path-traced GT；新的确定性回放/snapshot
  能力落地（简化动态 GT 采集）；系统 slang bug 修复或版本破坏（薄包装移除）。
- 本计划收口后的常态：阶段 0–4 结论/契约已进对应规范与本文 §8.1；新增计划/任务文档只在
  8.2 清单内推进并按 `kdx-doc-placement` 把稳定契约收敛进规范。
