# GT 口径与序列格式规范（阶段 1 收口）

> **它是什么**：上采样可微训练（`docs/上采样可微训练_规范.md`）GT/序列/指标口径的现行真相源：
> 训练 GT 的定义/参考 profile、静态参考与动态配对序列的落盘格式（`gt-dynamic-seq-v1`）、
> 状态哈希/抖动/覆盖口径、`imgqa seq-metrics` 指标定义与样例数据集。
> **它不是什么**：不是训练/反向图/优化器规范（阶段 2+ 未开工）；不是交付默认配置——GT 采集
> 与序列全部 **dev-only**，数据目录落 `build/gt_dataset/` **不入 git**，不改变 `configs/` 与
> 交付画面。口径来由与批次读数 → `docs/上采样可微训练_规范.md §3.1/§3.9`、
> `docs/近期实测数据.md §7/§8/§9`；实现入口 → `tools/gt_static_ref.py`、
> `tools/gt_dynamic_seq.py`、`tools/imgqa/seq_metrics*`。

## 1. 训练 GT 定义与参考渲染口径

### 1.1 定义

- **目标量**：`GT(t) = R_ref(S(t))`。对**同一场景状态** `S(t)` 用**同一渲染器、同一套
  shading/后处理/效果**，只把空间采样拉到高采样，并在**线性 HDR（tonemap 前）**域按输出像素
  足迹取平均（抖动样本均值 = 采样收敛极限）。静态参考 = `S(t)` 恒定的特例。
- **域固定**：所有 GT 存 float（`RGBA32F` 均值）且不先 tonemap；训练 loss 在线性 HDR 域算，
  感知指标在 tonemap 后另算。参考渲染**不带实时 jitter 相位进入目标**（jitter 是输入采样相位；
  参考用覆盖整个像素足迹的固定/分层样本，逐帧均值把采样相位平均掉）。
- **禁止**：不拿 vendor/FSR 输出当质量 GT（那是对拍参考/teacher）；不引入不同渲染器/域
  （path tracer 不是本计划 GT）；不混入 TAA/FSR/任何时域去噪尾；不接受 NaN/Inf。
- **参考 RTGI profile（用户 2026-12-31 裁决，实测见 `docs/近期实测数据.md §7`）**：
  **`state_only_k4`**——`rtgi.restir_candidates=4`、`rtgi.restir_history=0`、
  `rtgi.restir_spatial=false`、`rtgi.restir_spatial_samples=2`、
  `rtgi.restir_spatial_radius=32.0`、`rtgi.denoise_shape=false`、
  `rtgi.denoise_split_tail=false`（关时域去噪形状尾、保留同一 GI 积分域；旧 à-trous 空间尾
  与 upsample 仍在）。`denoise_shape=false ∧ denoise_split_tail=true` 在工具侧与引擎侧
  `requiresFeatures` 都会拒；manifest 记录请求值 + 引擎日志回声 + 图形态核对。

### 1.2 静态参考 GT（`tools/gt_static_ref.py`）

- 口径：`aa=off` + dev-only `taa.jitter_only_period = P`（默认 64，`P ≥ N` 不重复相位）连拍
  N 帧逐像素线性 HDR 均值；固定机位、`render_scale=1.0`、输出分辨率。
- 落盘（`build/gt_dataset/static_ref/<name>/`，不入 git）：
  `gt_scene_hdr.bin`（KDXRAW01 `rgba32_sfloat` 均值）、`readings.json`（N vs 2N 收敛读数 +
  逐帧统计 + sha256/耗时/体积）、`manifest.json`（schema `gt-static-ref-v1`；reference/rtgi
  profile 请求值+日志回声/帧号/尺寸/engine errors）、`raw/`（引擎原始落盘）、`engine.log`。
- 采样收敛：`N vs 2N` 残差作预算读数（样例 `state_only_k4` 640×360：N16-32 0.002114、
  N32-64 0.001490；单帧-均值噪声 0.01901）。
- fail-fast：缺帧/帧号不连续/相机或渲染原点变化/错尺寸/非有限/采样无差异（关抖动）/图里
  混 TAA 或 FSR 附件/错误 profile/日志回声不符。

### 1.3 动态配对序列（`tools/gt_dynamic_seq.py`）

- **同状态双进程**：LR 进程 `aa=fsr` + `sim.mode=deterministic` + dev-only
  `fsr.fixed_frame_time_ms` 定值，连拍 warmup+window 连续帧；GT 进程 `aa=off` +
  `taa.jitter_only_period` + `rtgi=<state_only_k4>`，`/sim/control paused` 后按 LR 的
  stepIndex 单步推进到状态 `S(t)`，冻结状态下连拍 N 帧抖动样本取线性 HDR 均值。
- 每帧核对 LR 与 GT 的 `stateHash` 逐位相等（不含 jitter 相位）；不一致 fail-fast。
- 相机/动画运动源必须是**帧号/stepIndex 纯函数**（`camera.lua frame_yaw/frame_dolly*`、
  `animation.frame_driven`、`entities[].motion`），不得读墙钟；`dtSeconds = 1/fixed_hz`。
- 固定绝对帧锚（跨两跑同采样帧号）：每个状态 N 帧样本钉在
  `anchor = max(start_frame, first_step) + 64 + idx*(N+32)`，保证 jitter 相位与逐帧随机种子
  同网格；锚点被越过即 fail-fast。

## 2. 序列格式：`gt-dynamic-seq-v1`

### 2.1 目录

```
build/gt_dataset/<seq>/             # 数据目录不入 git
  manifest.json                     # 唯一机器可读清单（schema = gt-dynamic-seq-v1）
  frames/<idx>/
    inputs/color.bin                # ao_applied（FSR 色输入链头，rgba16_sfloat）
    inputs/scene_hdr.bin            # scene_hdr（线性 HDR，rgba16_sfloat）
    inputs/depth.bin                # depth（D32_SFLOAT 原字节，d32_sfloat）
    inputs/velocity.bin             # velocity（rgba16_sfloat；基空间 un-jittered）
    gt/gt_scene_hdr.bin             # N 帧抖动样本逐像素线性 HDR 均值（rgba32_sfloat）
  capture_manifests/                # 引擎原始 /readback manifest 副本（逐帧审计）
  engine_lr.log / engine_gt.log     # 引擎 stdout+stderr（[error] 行计入 fail-fast）
  README.md                         # 生成工具写的格式/校验说明
```

所有 `.bin` 容器 = **KDXRAW01**（64B 头 + 原始 payload：magic `KDXRAW01`、width/height/
bytesPerPixel/formatTag(n<24)/payloadBytes/reserved=0；top-down 行紧密；定义单源
`kdx/base/core/raw_image.cppm`）。

| 文件 | 附件来源 | 容器格式 / 语义 |
|---|---|---|
| `inputs/color.bin` | `ao_applied` | `rgba16_sfloat`；FSR 实际消费的色链头（线性 HDR pre-upscale） |
| `inputs/scene_hdr.bin` | `scene_hdr` | `rgba16_sfloat`；tonemap 前线性 HDR |
| `inputs/depth.bin` | `depth` | `d32_sfloat`（原始 4B/px）；主深度 D32 |
| `inputs/velocity.bin` | `velocity` | `rgba16_sfloat`；`.xy` = prev−cur **渲染像素**、`.z` 有效位、`.w` 蒙皮 prepass；**基空间 un-jittered** |
| `gt/gt_scene_hdr.bin` | GT 均值 | `rgba32_sfloat`；N 样本线性 HDR 均值（输出分辨率） |

输入尺寸 = LR render 分辨率（`resolution.render`；`render_scale` 可为 0.75 等），GT 尺寸 =
输出/upscale 分辨率（`resolution.output`；GT 参考恒 `render_scale=1.0`）。

### 2.2 `manifest.json` 字段（schema `gt-dynamic-seq-v1`）

- 顶层：`schema`、`name`、`created_utc`、`hostname`、`git_commit`、`preset`、`description`、
  `seed`、`scene_profile`、`config_base`、`engine_logs`、`engine_errors`。
- `motion`：`camera` / `scene` / `animation` 覆写项（Lua 字面量字符串）、`expect`
  （`static`/`camera`/`object`，生成后按期望核对运动存在性）；`scene_profile` 记实际场景档
  （含 `--scene-profile` 覆写）。
- `timing`：`warmup`、`window`、`total_frames`、`fixed_hz`、`dtSeconds`、`frameTimeDeltaMs`
  （定值，不等于墙钟即 fail-fast）、`sim_mode="deterministic"`。
- `resolution`：`output`/`upscale`/`render`/`render_scale`/`gt_render_scale`/`gt_render`。
- `frame_range`：`lr_frame_numbers`、`first_step_index`、`last_step_index`、`start_frame`。
- `jitter`：
  - `gt`：`kind=taa.jitter_only_period (Halton(2,3) ±0.5px)`、`attachment=scene_hdr`、
    `period`、`samples_per_state`、`min_adjacent_mae`（抖动存在性地板）；
  - `lr`：`kind=fsr_jitter`、`period`、`frameIdOffset=-1`。
- `rtgi`：`gt` = `profile/requested/actual_from_log/graph_checked/log_profile_checked`；
  `lr` = `profile=delivery_default`（输入侧按推理交付 RTGI 管线抓）+ 图事实。
- `formats`、`state_hash`、`graph`（LR/GT 的 pass/附件 active 快照 + fsr 段）、`readings`
  （velocity 首末帧统计、timing、total_bytes）、`frames[]`。
- `frames[]` 逐帧：`idx`、`phase`（`warmup`/`window`）、`stepIndex`、`simHash`、`stateHash`、
  `state`、`inputs{name,file,attachment,format,width,height,bytes,sha256}`、
  `lr{frame,jitterPx,contentShiftPx,jitterPhase,jitterPeriod,exposure,frameTimeDeltaMs,
  renderOrigin,viewProjection,manifestCopy}`、
  `gt{file,format,width,height,sha256,frameNumbers,jitterPx,samples,adjacentMae,
  meanAbsAdjacent,maxAbsAdjacent,sampleStates,manifestCopyDir}`。

### 2.3 状态哈希（`stateHash`）

`sha256(canonical_json({stepIndex, simHash, camera{mode,position,target,up,yawDegrees,
pitchDegrees,fovDegrees}, exposure, near, far}))`（键排序、分隔符 `,`/`:`）。
`simHash` 覆盖物体变换/灯/自旋/动画相位；相机位姿/曝光/投影 near/far 补它明确不含的部分；
**jitter 相位与分辨率矩阵不进状态哈希**（采样/渲染参数不是场景状态）。每帧 GT 的 N 个
`sampleStates` 必须与该帧 LR 的 `stateHash` 逐位相等且同状态内一致（冻结期漂移即 fail-fast）。

### 2.4 校验与覆盖筛选

- `python3 tools/gt_dynamic_seq.py validate <seq>`：缺帧/帧号或 stepIndex 不连续/错尺寸/
  非有限/状态哈希不一致（错帧配对）/GT 同状态漂移/LR 或 GT jitter 关闭或重复/混入 TAA-FSR
  时域 pass 或附件/错误 RTGI profile/日志回声不符/非固定 `frameTimeDeltaMs`/附件格式不符/
  哈希不符 → 非零退出并点名。
- 覆盖率（**report-only**，不新增抓取面，主依据 = 入库输入 `depth`）：`depth >= 0.9999` =
  天空（引擎 far-depth 约定，多 shader 同源）；`imgqa seq-metrics` 出逐帧
  `skyPixels/geometryPixels/skyFraction/geometryFraction` 与汇总
  `meanSkyFraction/maxSkyFraction/minGeometryFraction/flaggedFrames`。
- `validate <seq> --coverage` 附加读数；`validate <seq> --max-sky-fraction T` 可选筛选：
  任一帧 `skyFraction >= T` 即 fail-fast。**默认不启用/`T=1.0` 只点名全天空帧，不误伤合理
  天空背景**；几何覆盖优先的采集验证用合理档（1D bistro 近景样例 `0.30`、fox 样例 `0.50`；
  默认校验不变）。
  覆盖不足时 loss mask 排除天空像素属后续训练（阶段 2/4），本规范只报告。

### 2.5 预设与几何覆盖（`tools/gt_dynamic_seq.py::PRESETS`）

- **既有 5 预设保持不动**：`bistro_static` / `bistro_camera` / `bistro_camera_dolly` /
  `fox_object` / `fox_skeletal`（**bistro 只是证明路线可行的样例，不是正式训练目标**；
  正式训练数据来自 Knodax 产出的目标游戏自己的场景/机位，覆盖体系不做复杂化）。
- 几何覆盖更好的 bistro 既有场景**直接用 `--scene-profile` 覆写既有预设**，不新增场景档/预设：
  - 外景近景：`--preset bistro_camera --scene-profile bistro_exterior_wetground`
    （画面基线一 `wetground` 机位 + `frame_yaw=0.00349066`）；
  - 室内：`--preset bistro_camera --scene-profile bistro_interior`
    （画面基线二吧台机位 + `frame_yaw=0.00349066`）；
  - 生成命令模板：
    `python3 tools/gt_dynamic_seq.py generate --preset bistro_camera --scene-profile <name>
    --name <seq> --warmup 8 --window 4 --n-gt 16 --size 320x180`
    （默认输出 `build/gt_dataset/<name>/`，数据不入 git；`scene_profile`/`motion.camera` 记入
    manifest）。
- 覆盖筛选只用 §2.4 的 `validate --coverage` / `--max-sky-fraction <档>`，默认不变（不误伤
  合理天空背景）；既有 `fox_skeletal` 天空 45.1% 作为物体/骨骼运动样例可用，不另造低机位场景。

### 2.6 训练数据加载器契约与 `gt-split-v1`（阶段 4 切片 1）

> 实现在 `kdx/base/upscale_training/training_dataset.cppm`（实现分区 `training_dataset:impl`）与
> `kdx/base/upscale_training/training_split.cppm`（实现分区 `training_split:impl`），kdxbase 纯 CPU 零设备。
> **不改** `gt-dynamic-seq-v1` schema：训练/留出划分住外置列表文件。本刀只做数据侧，不接
> `TrainingConfig`/训练循环。

- **GT 窗口** `loadTrainingGtWindow(datasetDir, startFrame, count)`：manifest 只读/解析一次；
  `count ≥ 1`、`startFrame < frames.size()`、`startFrame + count ≤ frames.size()`（64 位判断，防
  uint32 回绕）；窗口内所有帧 GT 尺寸必须一致（不一致点名帧序号与尺寸）；每帧字段/容器/格式/
  尺寸/非有限校验与 `loadTrainingGtFrame` 共用同一套 helper 与错误语义；错误一律
  `ConfigLoadFailed` 并点名 startFrame/count/frames/路径。
- **输入帧** `loadTrainingInputFrame(datasetDir, frameIndex)`：`inputs.{color,scene_hdr,depth,
  velocity}` 必须是对象且 `file`/`format`/`width`/`height` 齐全；`file` 必须是数据集内相对路径
  （不得绝对、不得含 `..`）；`format` 期望 `color/scene_hdr/velocity = rgba16_sfloat`（解码成
  RGBA float，channels=4）、`depth = d32_sfloat`（channels=1）；容器 KDXRAW01 头合法且
  格式/尺寸/bytesPerPixel 与 manifest 一致；manifest 若声明 `bytes` 必须等于文件实际字节数；
  四张输入尺寸一致；解码后所有值有限（NaN/Inf 拒）；**不做 sha256 校验**（与 GT 加载器一致）。
  错误点名 frame + 输入名 + 原因。
- **half↔float 单一来源**：`kdx/base/core/raw_image.cppm` 的 `rawHalfToFloat` / `rawFloatToHalf`
  （IEEE binary16：次正规/±0/±Inf/NaN/溢出；`upscale_params` 的 rcasConfig 打包与
  `training_dataset` 输入解码共用）；`capture_sink:pixel` 的私有副本因 import 闭包贴着基线
  暂留，位级对拍在 `tests/test_training_dataset.cppm`（全 65536 位模式）。
- **外置 split 列表 `gt-split-v1`**（`loadTrainingSplitList(path)`）：根键白名单**恰好**
  `schema`/`train`/`validation`（无其它可选键）；`schema` 精确 `gt-split-v1`；`train`/
  `validation` 均非空数组、元素非空字符串；同一列表内**归一化后**重复项拒；`train` 与
  `validation` 重叠拒（留出隔离硬判据）；项必须是相对路径（不得以 `/` 或 `\` 开头）且归一化后
  不得越出列表根（前导 `..` 拒）；不要求数据集目录存在。
- **归一化口径**（`trainingSplitNormalize`，装载与查询 `trainingSplitRole`/
  `trainingSplitContains` 共用同一份）：`\`→`/`；连续 `/` 折叠、尾 `/` 去掉；`.`/`./` 段丢弃；
  `..` 弹出前一段；不做文件系统解析、不做大小写折叠/Unicode 归一化。装载后列表元素存归一化
  值（保序）；查询键为绝对路径/空/越根一律不匹配。错误一律 `ConfigLoadFailed` 点名路径/项。
- **帧数量读取**（阶段 4 切片 4）：`trainingDatasetFrameCount(datasetDir)` 复用同一份
  manifest 校验（schema/frames/坏 JSON）返回 `frames` 长度（uint32 越界拒），供训练器窗口
  采样越界 fail-fast（不靠加载失败探测）。测试 `tests/test_training_dataset.cppm`（M15）。
- **离线训练器窗口/留出/候选口径**（阶段 4 切片 4，dev-only `fsr_own_oracle --train`，
  实现/细节单源 = `tools/fsr_own_oracle/train.cppm` 头注释；此处只钉数据侧口径，不重复
  split schema）：
  - 数据划分 = `--data-root` 下各 `gt-dynamic-seq-v1` 序列目录 + 外置 `gt-split-v1`；
    split 项必须是数据根下存在且 manifest 可读的合法序列（缺目录/坏 manifest/未登记序列
    目录 = fail-fast；train/validation 不相交由 split loader 强判）；训练只读 train 序列，
    验证只读 validation 序列；所有序列分辨率必须与会话一致；
  - 窗口采样：每序列段基址 `s` 满足 `s + burnin + window <= frameCount`，按 `--stride`
    （默认 `window`）递增，`--start-frame` 默认 0；窗口帧 = `s+burnin .. s+burnin+window-1`，
    burn-in 帧只推前向不计 loss/反向；每窗口独立片段（段首 reset、会话每窗口清回干净初态，
    跨窗不携带 history；需更早历史用 `--burnin ≥ 1`）；无合法窗口 fail-fast；
  - 损失：正式训练强制 `loss="l2_temporal"` 且 `λ_T>0`（`--loss l2` 或 λ=0 仅显式
    `--allow-nonformal-loss` dev diagnostic 放行且 `formal=false`）；验证/训练全量评估只走
    前向+loss（不更新参数/优化器、不用于 early-stop）；优化器/checkpoint/候选表见
    `train.cppm` 头注释（候选拒绝 `runtime.lua`、不落 git、不自动回灌）。
  - **离线导出（阶段 4 收口）**：`--train --eval-dump <dir>` 对每个 validation 序列做**连续
    前向**（帧 0 reset、后续帧携带 history；与「每窗独立片段」的训练窗口口径不同），逐帧
    写 `<dir>/<seqKey>/frame_%04u.bin`（KDXRAW01 `rgba16_sfloat`，输出分辨率，`idx` =
    manifest `frames` 下标；唯一出口 = `tbptt.cppm::runTbpttSessionSequenceDump`）；文件
    SHA/顺序进结果 JSON `eval_dump` 与 `run_sha`；`--eval-only` 用 `--checkpoint-in` 或
    `--init-param` 载入参数导出候选臂、不带则默认臂；拒绝路径文件名 `runtime.lua`。产出
    目录可直接喂 `imgqa seq-metrics --pred <dir>/<seqKey>`；默认臂导出帧与独立
    `--tbptt --window N --dump-dir` 的 `out_i.bin` 逐字节相同（同一 GPU 前向路径）。

## 3. 序列指标定义（`imgqa seq-metrics`）

- **定位**：dev-only **report-only**（只出读数、不判交付画质；PSNR/SSIM 不作交付判据，定义
  登记 `tools/imgqa/data/judgments.lua::seq-metrics-report-only`）。输入 = `gt-dynamic-seq-v1`
  目录；可选 `--pred DIR`（阶段 2/3 输出帧 `frame_<idx:04d>.bin`/`<idx:04d>.bin`，KDXRAW01
  rgba16/rgba32，输出分辨率）；省略 `--pred` = **identity 自洽模式**（pred = GT，空间误差恰 0，
  仍出时域/覆盖读数）；`--mask DIR` 可选逐帧 `r8_unorm`（非零 = 有效）。
- **域/分母（明确域）**：全部误差在**线性 HDR（tonemap 前）RGB 域**，alpha 不计，分母 =
  有效像素 × 3 通道。空间读数：
  - `mae` = mean|Δ|；`l1PerPixel` = mean(Σ_c|Δ|)（= 3·mae）；
  - `l2` = sqrt(mean Δ²)；`maxAbs` = max|Δ|；
  - `ulpMax` 只在 pred/GT 同标量浮点格式时定义（异号/±0 另计 `ulpSignMismatch`，否则 JSON
    `null`）。
- **时域项**（参考论文 eq.3 口径）：用**当前帧 un-jittered 基空间速度**（velocity `.xy =
  prev−cur` 渲染像素、`.z` 有效位；render→输出网格自动缩放）把上一帧双线性 warp 到当前帧：
  - `warpL1` = mean|Δpred − Δgt|（时域 loss 项）；
  - `updateRatio` = predChange/gtChange（冻结历史 ≈0、正确更新 ≈1）；
  - `frozenGhostShare` = |Δpred| < 0.25|Δgt| 像素的 GT 变化能量占比（冻结历史 → 1）；
  - `flickerExcessL1` = mean max(0, |Δpred| − |Δgt|)（过更新/闪烁）；
  - `disoccShare`/`disoccMae` = 速度无效或 warp 源点出帧区域（只用几何/速度有效性，不用
    亮度阈值）。
- **覆盖**：同 §2.4；`summary.all`（全帧）与 `summary.window`（去掉 warmup）；
  JSON schema = `imgqa-seq-metrics-v1`；同输入两跑 JSON 逐位相同；正反锚在
  `imgqa selftest`（identity、亮度偏移闭式、模糊/位移、ULP/±0、冻结历史 vs 错帧 ghosting、
  速度方向、disocc、全天空点名/65% 不误伤/阈值可传、仪器 fail-fast）。
- **训练时域项（阶段 4 切片 2）与 seq-metrics 同口径**：训练 `loss="l2_temporal"` 的时域 L1
  warp 复用同一口径（当前帧 un-jittered 基空间 velocity `.xy = prev−cur` render 像素、`.z`
  有效位；中心映射到 velocity 网格、双线性 `.xy`、最近邻有效位、乘 `outRes/velRes` 缩放、
  上一帧采样点 = 当前 + v；有效像素 = `.z>=0.5` 且 warp 点在帧内、按 `3·N_valid` 归一；
  首帧/无效历史跳过）。**速度采样/warp 数学单源 = `kdx/shaders/training_math_temporal.slang`**
  （与 `tools/imgqa/seq_metrics.cpp` 逐式同口径），损失/梯度公式单源 = 着色器头注
  `training_loss_temporal.comp.slang` / `training_temporal_dloss.comp.slang`；本规范不重复
  公式，只钉口径同源。夹具 = `tools/training_temporal_loss_check.py`（CPU 镜像 + 真 GPU
  锚点，含 `render_scale=0.75` 的 velocity 网格映射与整数/分数平移 warp）。
- **pred 目录口径（离线导出来源，阶段 4 收口）**：`--pred DIR` 逐帧找
  `frame_<idx:04d>.bin`（或 `<idx:04d>.bin`），`idx` = manifest `frames` 下标 / 顺序，容器
  KDXRAW01 `rgba16_sfloat`/`rgba32_sfloat` 输出分辨率；缺帧 / 尺寸不符 / 坏容器 /
  坏 manifest 一律 rc=3 fail-fast 并点名（顺序错帧不 fail-fast 但读数显著变化，见
  `tools/training_candidate_check.py` 反锚）。离线导出 = `fsr_own_oracle --train
  --eval-dump <dir>`（`<dir>/<seqKey>/frame_%04u.bin`，连续前向；见 §2.6）。
- 命令：`build/tools/imgqa/imgqa seq-metrics --seq <seq> [--pred <dir>] --json <out.json>`。

## 4. 阶段 1 样例数据集（1D，2026-12-31，gentoo-9950x / RTX 5090）

> 数据目录全部在 `build/gt_dataset/`（不入 git）；摘要落盘
> `build/gt_dataset/1d_summary.json`；读数明细 → `docs/近期实测数据.md §9`。

- **静态参考（复用 1A）**：`build/gt_dataset/static_ref/profile_sweep/state_only_k4_n32_640/`
  （640×360、N=32、`aa=off` + `jitter_only_period=64`、`state_only_k4`；GT sha256
  `af0e6934f333dd4d9a0fe907ad488d6119198b67dc08dc80b135ade98016014b`；总耗时 29.273 s、
  raw 228,321,440 B；N16-32 残差 0.002114）。
- **动态配对序列（W8/T4、N=16、320×180、render_scale=1.0、`state_only_k4`、12 帧）**：

| 序列 | 预设/场景（`--scene-profile`） | 运动 | 天空 mean/max（几何 min） | 耗时 s | 目录体积/bytes | manifest sha256（前16） |
|---|---|---|---|---:|---:|---|
| `bistro_wetground_camera` | `bistro_camera` / `bistro_exterior_wetground` | 相机 yaw | 0.0000 / 0.0000（1.0000） | 78.9 | 31M / 30,416,640 | `4dfc8bd591d36d76` |
| `bistro_interior_camera` | `bistro_camera` / `bistro_interior` | 相机 yaw | 0.0252 / 0.0258（0.9742） | 60.2 | 31M / 30,416,640 | `c1e6ef867728a745` |
| `fox_skeletal`（1B 既有，1D 复跑逐位同） | `fox_skeletal` / `anim_fox` | 骨骼动画 | 0.4506 / 0.4528（0.5472） | 30.5 | 31M / 30,416,640 | `9ab5f5c384fd5d1a` |

- 覆盖对照（1C 旧预设）：`bistro_static` 0.6572、`bistro_camera` 0.6821、`fox_object` 0.5282、
  `fox_skeletal` 0.4506 → 1D bistro 近景序列天空占比降到 0–2.6%（`fox_skeletal` 作为骨骼样例
  保留 45.1%，不再另造低机位场景）。
- 校验：两条 bistro 序列 `validate --coverage --max-sky-fraction 0.30` rc=0（`flagged=[]`）；
  `fox_skeletal` `validate --coverage --max-sky-fraction 0.50` rc=0；反锚
  `validate bistro_camera --max-sky-fraction 0.30` rc=1 并逐帧点名 0.6807–0.6836；
  `imgqa seq-metrics --seq <seq> --json ...` identity 全 rc=0（空间/ULP/warp/flicker 恰 0、
  updateRatio 1.0、frozenGhostShare 0），同输入两跑 JSON `cmp` 逐位相同。读数落盘
  `build/gt_dataset/seq_metrics_report/1d/`。
- 两跑一致：既有 `fox_skeletal` 与 1D 复跑 `fox_skeletal_check1d` 逐文件 sha256 全等（state/
  GT/color/scene_hdr/depth/velocity；`build/gt_dataset/consistency_fox_skeletal_1d.log`）；1B
  `fox_object` 两跑一致仍有效（`build/gt_dataset/consistency_fox_object.log`）。

## 5. 边界与重开

- 本规范随 schema/口径变更同步更新；**不改**时验证命令与样例路径即复现入口：
  `gt_static_ref.py`/`gt_dynamic_seq.py` 的 `selftest`（→ `just tools-check`）、
  `imgqa selftest`。
- 后续覆盖扩展（物理/VFX/粒子、不同 `render_scale`/速度、透明/薄特征、留出场景）在同一个
  `gt-dynamic-seq-v1` 上加预设/场景档，不破坏既有字段；需要新输入附件或状态语义时
  **升 schema 版本**并更新本文件与校验器正反锚。
