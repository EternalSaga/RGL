export module render_graph:contracts;

import rlstd;

// render_graph 的**契约常量分区**（:contracts）——2026-11-10 自 render_graph.cppm 拆出。
//
// ## 缝 = 职责边界：纯名字/格式/缩放/ pass-state 名（无类型依赖的 constexpr 数据）
//
// 本分区只装「单一真相源」的**附件名 / 格式词 / 缩放系数 / pass 与 state 名**这一类 constexpr
// 常量——它们的失效形态只有一种：**名字漂一处 = 「图说写 A、描述符指 B」那类静默错**（画面照动、
// compile 照过、VVL 照静默）。这与主接口里那些**吃 RgGraphDesc / 吐编译产物**的图编译器逻辑
// （失效形态 = 布局链推错 / barrier 计划错 / 校验放过坏输入）不同轴，与 :usage / :compute /
// :decorate 那几次按职责拆同一条判据。
//
// 触发点 = render_graph.cppm 主接口实测 485/500 代码行贴线，连续三刀（decorate_rtgi_nrd /
// 去噪尾 / restir 第 3 段）都要往这里加契约常量——按职责拆，不压行数不找空位。
//
// ## 为什么是**接口分区 + 主接口 export import**（与 :usage/:compute 的差别）
//
// :usage/:compute 只被兄弟分区消费、主接口不 re-export（公开面零增长）。本分区不同：这里的名字
// **本来就是 render_graph 的公开 API**（装饰器 / 节点体 / 执行器 / 测试全经 `import render_graph`
// 拿它们）⟹ 主接口 `export import :contracts;` 把名字重新导出，消费方零改动。先例 =
// rtgi_bake:mask（主接口 `export import :mask`，分区**不** import 主接口以断环）。
//
// ## 只 import rlstd（不 import render_graph，不断环）
//
// 本分区所有常量只依赖 std::string_view / std::array / 整型，**不引用主接口里定义的任何 struct
// 或函数**（RgHistoryCommit / RtgiAtrousStage / restirCommits / isComputePassState 等一律不碰）——
// 那些与类型强耦合的常量刻意**留在主接口**（见 render_graph.cppm 里 RgHistoryCommit 一族、
// kRtgiAtrousStages）。正因本分区不吃主接口，才能被主接口 `export import` 而不产生环。
//
// ## 搬移无损
//
// 逐字搬移（非注释行多重集差 0）：TAA / commit / rtgi / restir / nrd / ddgi / ssr / shadow 各族的
// inline constexpr 名字、格式、缩放、pass/state 名，以及它们自带的 static_assert 与文档注释。

namespace RGL {

/**
 * 内建图给**深度附件**起的名字（债-129 S1a 收口：此前 FSR 的两处深度输入查名各写一份
 * `"depth"` 字面量，而其余附件名全吃本文件的 constexpr 常量）。
 *
 * ⚠ **与 `RgAttachmentKind::depth` 不是一件事**：kind 回答「这一档附件的语义」，本常量回答
 * 「内建图把那张深度附件叫什么」。内建图里两者同名，但**手写 Lua 图可以让 kind=depth 的附件
 * 叫别的名字** ⟹ 按名查（FSR 读哪张深度）与按 kind 查（IZB 的 mask 锚点）是**两条不同轴**的
 * 判据，本模块两个都提供且刻意不合并——合并会在自定义图上悄悄改变 FSR 的可用性。
 */
export inline constexpr std::string_view kDepthName = "depth";

/**
 * Phase 8 批次 ①：HDR 累加链附件契约（单一真相源）——内建 deferred 图的颜色目标
 * scene_hdr（rgba16_sfloat offscreen RT），tonemap pass 采样后写 swapchain。
 * 消费方 = render_graph_builtin 图描述 + Resources::ensureSceneHdrSlot（启动期建
 * RT + 采样堆槽）+ addTonemapEntry（烘焙 binding 4）。
 */
export inline constexpr std::string_view kSceneHdrName = "scene_hdr";
export inline constexpr std::string_view kSceneHdrFormat = "rgba16_sfloat";

/**
 * Phase 11 批 11.4：SSAO 附件契约（单一真相源）——ao 遮蔽量 RT（r8_unorm offscreen），
 * ao pass（state="ao"）写、tonemap pass 采样施加。消费方 = 内建 deferred 图描述 +
 * ensureAoSlot（启动期建 RT + 采样堆槽）+ addTonemapEntry（烘焙 binding 6）。
 */
export inline constexpr std::string_view kAoName = "ao";
export inline constexpr std::string_view kAoFormat = "r8_unorm";

/**
 * 债-178 **接触阴影**附件契约（单一真相源，2026-11-07）——`contact_shadow` 可见度 RT
 * （r8_unorm offscreen，1 = 亮 / 0 = 被遮挡）由 `contact_shadow` pass（state = 同名）写、
 * `light` pass 采样后乘到**直接光**的阴影因子上。
 *
 * 消费方 = `decorateContactShadowPass`（图声明）+ `ensureContactShadowSlot`（启动期建 RT +
 * 采样堆槽）+ `addContactShadowEntry`（烘 binding 4/5/6）+ `addLightEntry`（烘 binding 17/18）。
 *
 * 格式**刻意复用 `kAoFormat`（r8_unorm）而不是新开一档**：新开格式要在
 * `render_graph_formats` 词表 + `frame_capture` 的 `captureBpp` + 截图落盘模块的通道转换器
 * **三处**同时挂号，漏掉后两处**不崩不报错**（理由逐字 → `kVelocityFormat` 那条）。
 * 可见度是 [0,1] 的低动态量，R8 的 1/255 台阶比它要治的那条 7 mm 亮缝细得多，精度足够。
 *
 * 🔴 与 `kAoName` **不是同一张附件**（这是本刀与「AO 第三条通道」的分界）：AO 那张乘在
 * IBL 漫反射 / GI 间接漫反射上，本张乘在直接光上，两条施加点不同项 ⟹ 共用一张图 = 其中
 * 一项被另一项的语义污染（债-184 的形态，理由全文 → `pass_vocabulary::kRtaoState`）。
 */
export inline constexpr std::string_view kContactShadowName = "contact_shadow";
export inline constexpr std::string_view kContactShadowFormat = "r8_unorm";
export inline constexpr std::string_view kContactShadowPassName = "contact_shadow";

/**
 * 批 12.6 TAA：时域历史链两附件契约（单一真相源）。
 *  - `kTaaOutName` = 本帧 TAA 结果（taa pass 写、tonemap 采）；
 *  - `kTaaHistName` = **跨帧历史**（history=true：taa pass 首手读它拿上一帧结果，
 *    帧末 `taa_commit`(kind=blit) 把 taa_out 整幅拷回它）。
 * 两者同格式（与 scene_hdr 同为 rgba16_sfloat——TAA 在 tonemap 之前的线性 HDR 域）。
 * 消费方 = decorateTaaPass（图声明）+ ensureTaaSlots（启动期建 RT + 采样堆槽）+
 * addTaaEntry / addTonemapEntry（烘 binding）。
 */
export inline constexpr std::string_view kTaaOutName = "taa_out";
export inline constexpr std::string_view kTaaHistName = "taa_hist";
export inline constexpr std::string_view kTaaFormat = "rgba16_sfloat";
/** TAA pass 名与 commit pass 名（图内唯一；装饰器与消费方共用，避免字面量漂移）。 */
export inline constexpr std::string_view kTaaPassName = "taa";
export inline constexpr std::string_view kTaaCommitPassName = "taa_commit";

/**
 * Phase 14 批 14.4：逐像素速度场附件契约（单一真相源）。
 *
 * `velocity` RT（state="velocity" 的全屏 pass 写）装的是「本像素表面点在上一帧的像素位移」，
 * 口径 = **渲染分辨率像素 · prev − cur · y 向下**（`.xy` = 速度、`.z` = 有效标志、`.w` 弃用）。
 * 消费方 = 批 14.5 的 FSR upscaler（`motionVectors` 硬要求）+ 诊断回读。
 *
 * **格式刻意复用 `kTaaFormat`（rgba16_sfloat）而不是新开 rg16_sfloat**：新格式要在
 * `render_graph_formats` 词表 + `frame_capture` 的 `captureBpp` + 截图落盘模块的通道转换器
 * **三处**同时挂号，而漏掉后两处**不崩不报错**（staging 按错字节数算 → 捕获尾部是上一次
 * 残留，见 `frame_capture_impl.cppm` 头注释的 ⚠）。多花的 3.7 MB@720p 买掉这一整类风险。
 * 精度足够：FP16 是**相对**精度，速度量级 1–300 px 时 ulp ≈ 0.001–0.15 px。
 */
export inline constexpr std::string_view kVelocityName = "velocity";
export inline constexpr std::string_view kVelocityFormat = "rgba16_sfloat";
export inline constexpr std::string_view kVelocityPassName = "velocity";

/**
 * Phase 14 批 14.5 第三批：**AO 施加专用 pass** 的附件契约（单一真相源）。
 *
 * `ao_applied` RT 装的是「本帧成片 × AO 可见度」= **时域滤波器的输入**。它的存在把
 * 「AO 必须乘在时域之前」这条批 13.6 的不变量与「谁做时域滤波」**解耦**——此前 AO 乘法
 * 长在 taa.frag 里，换成 FSR 当时域滤波器就会退回 13.6 修掉的形态（AO 落回 tonemap =
 * 时域之后 = 噪声零平均，实测占残余 shimmer 62%）。推导全文 →
 * `shaders/ao_apply.frag.slang` 头注释与 `phase14_plan.md` §1.15。
 *
 * 格式沿用 rgba16_sfloat（同 scene_hdr / taa_out：tonemap 之前的线性 HDR），
 * 理由与精度口径同 `kVelocityFormat` 那条（新开格式要三处同时挂号）。
 */
export inline constexpr std::string_view kAoAppliedName = "ao_applied";
export inline constexpr std::string_view kAoAppliedFormat = "rgba16_sfloat";
export inline constexpr std::string_view kAoApplyPassName = "ao_apply";

/**
 * Phase 15 批 15.1 前半：**SSR（屏幕空间反射）pass** 的附件契约（单一真相源）。
 *
 * 批 15.3 子步 B 起 SSR = **两 pass 两附件**：
 *  - `ssr_trace`（**半分辨率**，premultiplied 反射贡献 `rgb = weight·(F·reflected − iblSpec)`、
 *    `a = weight`）由 trace pass（state="ssr_trace"）写；
 *  - `ssr_applied`（渲染分辨率，= 成片 + 粗糙度感知模糊后的反射）由 apply pass（state="ssr"）
 *    写，消费者链（tonemap / taa / ao_apply / FSR）零改动。
 * 拆分的论证与 premultiplied 契约 → `shaders/ssr_trace.frag.slang` 文件头。
 *
 * 格式**必须**与 `kSceneHdrFormat` 同为 rgba16_sfloat：apply 的直通早退路径要把 scene_hdr 的
 * Load 原值逐位写进 ssr_applied（「SSR 未作用 = 逐位相同」影响域判据的前提），格式不同连
 * 「拷贝都逐位」都不成立（新开格式还要在 render_graph_formats 词表 + frame_capture 的
 * captureBpp + 截图落盘模块的通道转换器三处挂号，理由同 `kVelocityFormat`）。
 *
 * 消费方 = decorateSsrPass（图声明）+ ensureSsrTraceSlot / ensureSsrAppliedSlot（启动期建
 * RT + 采样堆槽）+ addSsrTraceEntry / addSsrApplyEntry / assembleHdrAoChain 色输入优先级链
 *（烘 binding）。
 */
export inline constexpr std::string_view kSsrAppliedName = "ssr_applied";
export inline constexpr std::string_view kSsrAppliedFormat = "rgba16_sfloat";
/**
 * 实时 RTGI 链第一刀（吞吐 spike）的 `rtgi_trace` 附件契约（单一真相源）。
 *
 * 数据产品 = **半分辨率、逐像素的入射辐亮度 L**（`docs/rtgi_realtime_plan.md` §0.2/§2）：
 * rgb = L、a = 有效样本标志（1 = 有表面样本，0 = 天空）。消费者 = light / transparent 的 GI 项
 * （`rtgi.slang::rtgiIrradiance` 的实时分支，**π 的唯一乘处**就在那一行）。
 *
 * 🔴 四个常量的消费方**必须都从这里取**，不许装饰器 / 装配 / 模块各写一份字面量：
 *  - 装饰器 `decorateRtgiTracePass`（图声明：附件名 / 格式 / extentScale / storageImage）；
 *  - 模块 `RtgiRealtime`（启动期 `rtCache.ensure(kRtgiSignalName, halfExtent, ...)` +
 *    `storageSlot(kRtgiSignalName)` + 注册 `ComputeRegistry` 的 state 名）；
 *  - 执行器逐帧 `ensureOffscreenAttachments`（吃的是编译产物透传的位，不是这里）。
 *  名字/格式漂一处 = 「图说写 A、描述符指 B」那类静默错（先例逐字见 `kSsrTraceName` 那条）。
 *
 * **缩放刻意与 `kSsrTraceScale` 同值但独立成常量**：两者今天都是 0.5，但它们是两条契约——
 * 实时 GI 的分辨率将来会单独降档（§5「降级：四分之一分辨率」），共用一个常量会让那次调参
 * 顺手改掉 SSR 的画质。同 `kVelocityFormat` 复用 `kTaaFormat` 那条的判据方向（那里是**省**
 * 三处挂号，这里是**不共享**一条会分叉的决策）。
 *
 * 格式 rgba16_sfloat：新开格式要在 `render_graph_formats` 词表 + frame_capture 的 captureBpp
 * + 截图落盘模块的通道转换器三处同时挂号（理由逐字 → `kVelocityFormat`），而 E 是线性 HDR 量、
 * FP16 的**相对**精度对它正合适。
 */
export inline constexpr std::string_view kRtgiSignalName = "rtgi_signal";
export inline constexpr std::string_view kRtgiSignalFormat = "rgba16_sfloat";
export inline constexpr float kRtgiSignalScale = 0.5f;
/**
 * 信号网格 → 渲染网格的**整数倍**（`rtgi_upsample` 的 push 吃它，对接生产侧的
 * `gpix = rtgiSignalFullPix(tid)`；shader 侧的对偶常量 = `rtgi_signal_grid.slang`）。
 * 与 `kRtgiSignalScale` 是同一个事实的两种写法，故由它**派生**（下面那条 assert 钉"派生得干净"）。
 */
export inline constexpr uint32_t kRtgiSignalDownscale =
	static_cast<uint32_t>(1.0f / kRtgiSignalScale + 0.5f);
/**
 * 「信号档必须是渲染档的**精确整数**分之一」这条链级前提（constexpr 版；判据本体见函数注释）。
 * 为什么需要它（2026-11-16 分辨率实验刀）：全链的格↔格换算吃的是一个**整数**倍数
 * （`rtgi_signal_grid.slang::kRtgiSignalDownscale`、`rtgi_upsample` push 的 `downscale`、
 * `scaleRtExtent` 的 floor），而 `kRtgiSignalScale` 是 float —— 写个 0.6f 进来，
 * `static_cast<uint32_t>(1/0.6 + 0.5f) = 2` 会**静默**把 0.6 读成 0.5：RT 按 0.6 建、
 * shader 按 2 换算 ⟹ 尾列读到错的表面，没有一处会红。这条 assert 把那种写法变成编译错误。
 */
export constexpr bool isExactIntegerSignalTier(float scale, uint32_t downscale) {
	return downscale >= 1u && scale > 0.0f && scale <= 1.0f
		&& 1.0f / scale == static_cast<float>(downscale);
}
static_assert(isExactIntegerSignalTier(kRtgiSignalScale, kRtgiSignalDownscale),
	"kRtgiSignalScale 必须是 1/N（N 为正整数）：否则 kRtgiSignalDownscale 的取整会静默换档，"
	"RT 尺寸与 shader 的格↔格换算分叉（理由全文见上一段）");
static_assert(kRtgiSignalDownscale == 2u || kRtgiSignalDownscale == 1u
		|| kRtgiSignalDownscale == 4u,
	"信号档只实测过 2（出厂半分辨率）/ 1（满渲染网格，2026-11-16 实验档）/ 4（§5 的降级档），"
	"写别的值 = 链上其余 13 处换算没被测过，先补判据再改档");
/** `rtgi_trace` 的 pass / state 名（state 名同时是 `ComputeRegistry` 的条目名，词表 =
 *  `pass_vocabulary::kComputePassStates`；与附件名分开是两个轴：一个附件可以被多个 pass 写）。 */
export inline constexpr std::string_view kRtgiTracePassName = "rtgi_trace";
/**
 * 实时 RTGI 链**时域累积**（docs/rtgi_realtime_plan.md §6 刀 4 前半）的三附件 + 两 pass 契约
 * （单一真相源，消费方与 `kRtgiSignal*` 那族完全同列：装饰器 / 节点体 / 执行器逐帧装配）。
 *
 * ## 三个附件各自是什么（全部半分辨率，缩放复用 `kRtgiSignalScale`）
 *
 *  - `rtgi_signal`（已有）= trace 的**本帧** L，只有 temporal 读它，消费者不再读；
 *  - `rtgi_accum` = 时域累积后的 L，`a` = **历史长度**（0 = 无历史）。去噪第一刀起它是
 *    **à-trous 的一阶矩输入**（binding 52 已两次换代、现指 `rtgi_diffuse_full`，见下面两族常量）；
 *    规格 = `storageImage=true` + 一个全图 SAMPLED_IMAGE 项（与 `rtgi_signal` 同型：temporal
 *    以 eGeneral 写它、à-trous 与 commit blit 以 SRO / Tsrc 读它）；
 *  - `rtgi_hist` = 上一帧 `rtgi_accum` 的拷贝，`history=true`、**不** `storageImage`（它只被
 *    采样、只被 blit 写）。
 *
 * ## 为什么是「提交 blit」而不是乒乓两张 accum（§7 第 4 条定案，逐字照 TAA 的形态）
 *
 * 图的 `history` 规则要求历史附件**本帧至少被一个 pass 写**（`render_graph_impl` 的⑤：否则
 * 永远读未初始化图）。乒乓（A 读 B、B 读 A）会让"本帧只读的那一块"没有写者 ⟹ **编不过**，
 * 除非把两张都声明成 history 并各写一次——那是拿图的校验规则去凑实现，不是省一次拷贝。
 * 提交形态（`taa_out` + `taa_hist` + `taa_commit` 的先例在 `decorateTaaPass`）多一条 1:1
 * 半分辨率 blit，代价明确、可归因，将来量出它贵再按 §7 第 4 条换乒乓。
 *
 * 格式与缩放**不新开常量**：`rgba16_sfloat` + `kRtgiSignalScale` 与 `rtgi_signal` 逐字同值，
 * 因为 accum 就是"同一数据产品的时域版"，而 hist 是 accum 的拷贝——blit 两端格式必须同类，
 * 分辨率必须 1:1（`recordBlitPass` 支持不同尺寸，但那是缩放拷贝，语义就不是提交了）。
 */
export inline constexpr std::string_view kRtgiAccumName = "rtgi_accum";
export inline constexpr std::string_view kRtgiHistName = "rtgi_hist";
/** `rtgi_temporal` 的 pass / state 名（state 名 = `ComputeRegistry` 条目名，词表 =
 *  `pass_vocabulary::kComputePassStates`）。 */
export inline constexpr std::string_view kRtgiTemporalPassName = "rtgi_temporal";
/**
 * `rtgi_commit` 的 pass 名（帧末 `rtgi_accum` → `rtgi_hist` 的整幅拷贝，`RgPassKind::blit`）。
 * 🔴 **没有 state 名**：blit 档不查任何词表（`validatePass` 的 blit 分支只核对
 * blitSource/blitTarget 已解析），而 `decorateTaaPass` 的 `kTaaCommitPassName` 同样只当 pass 名用。
 */
export inline constexpr std::string_view kRtgiCommitPassName = "rtgi_commit";
/**
 * 实时 RTGI 链**去噪第一刀**（docs/rtgi_realtime_plan.md §6 刀 5 前半）的二阶矩附件契约
 * （单一真相源，消费方与 `kRtgiAccumName` 那族完全同列：装饰器 / 节点体 / 执行器逐帧装配）。
 *
 *  - `rtgi_accum2` = 与 `rtgi_accum` **同一个 α** 递推的逐像素二阶矩 E[L²]（rgb；a = 0 无消费者），
 *    `storageImage=true`（temporal 写、à-trous 采样读、commit2 blit 读）；
 *  - `rtgi_hist2` = 上一帧 accum2 的拷贝，`history=true`、**不** `storageImage`（写者是帧末
 *    `rtgi_commit2` blit）——形态逐字照 `rtgi_hist`，两图同生同死、共用同一个 `historyValid`。
 *
 * 🔴 **格式为什么新开 `rgba32_sfloat` 而不复用 `kRtgiSignalFormat`（rgba16f）**：二阶矩存的是
 * **L²**——bistro 天空均值 L ~400 ⟹ L² ~1.6e5 **超出 fp16 上限 65504**，存进 rgba16f 会被静默
 * 夹到 65504，方差 `m2 − m1²` 在高亮区被系统性低估（症状 = 天空/亮面边缘过度平滑，且**没有任何
 * 读数会响**——正是 AGENTS 项目哲学点名的"看起来已完工"形态）。一阶矩（L 本身）fp16 够用，
 * accum/hist 不动。rgba32_sfloat 的三处挂号（格式词表 / frame_capture captureBpp / 截图落盘模块
 * 通道转换）**已在**（gbuffer_position 就是它），零新增。
 * ⚠ hist2 与 accum2 同格式是 blit 的硬约束（两端格式必须同类，同 `rtgi_hist` 那条理由）。
 */
export inline constexpr std::string_view kRtgiAccum2Name = "rtgi_accum2";
export inline constexpr std::string_view kRtgiHist2Name = "rtgi_hist2";
export inline constexpr std::string_view kRtgiMomentFormat = "rgba32_sfloat";
/**
 * 实时 RTGI 链**探针先验**（history-fix，docs/rtgi_realtime_plan.md §6 刀 6 的后半）的两张附件 +
 * 一条 pass 契约（单一真相源）。
 *
 *  - `rtgi_fixed` / `rtgi_fixed2` = `rtgi_history_fix` 的输出（半分辨率；一阶矩 rgba16f、
 *    二阶矩 rgba32f，与 accum/accum2 同格式同缩放，`storageImage=true`、**不** history）；
 *  - `rtgi_history_fix` = 一条 compute pass：读 `rtgi_accum`/`rtgi_accum2` + depth/normal +
 *    世界空间探针场（9 张 SH9 3D 图），对**历史置信度低**的像素用探针场 E 换算出 L 做初值，
 *    其余像素原样拷贝；写 fixed/fixed2。
 *
 * ## 为什么是独立 pass，而不是塞进 temporal（SRP）
 *
 * 时域滤波器只管"屏幕空间、L"；探针场是"世界空间、E"。塞进 temporal 会让它同时依赖
 * 探针场的绑定面与 E→L 单位换算，失效形态无法归因（"拖影"到底来自时域公式还是先验？）。
 * 独立 pass 的边界就是**唯一**做 E→L 的地方（`rtgi_units::toRadiance`），temporal 仍然只写 L。
 *
 * ## 历史提交改从 fixed 拷（先验才会被后续帧替换）
 *
 * 帧末 `rtgi_commit`/`rtgi_commit2` 的源从 accum/accum2 换成 fixed/fixed2：先验值进入历史，
 * 下一帧 temporal 按 `a`（历史长度）与当前样本混合，几帧内被实时样本替换掉。
 * `rtgi_accum`/`rtgi_accum2` 从此退为**链内部**数据（只有 history_fix 读）。
 *
 * ⚠ **不是"静态逐位不变"**（实测修正）：静态臂预热后仍有约 6.6% 像素 `len` 低（jitter 下深度
 * 遮挡校验拒掉边缘像素），先验在这些像素上生效，对 GT 1.9844 vs 1.9838 LSB（无可测影响）。
 * 门**关**的四枚锚仍逐位不变（整条链不在图里）。
 */
export inline constexpr std::string_view kRtgiFixedName = "rtgi_fixed";
export inline constexpr std::string_view kRtgiFixed2Name = "rtgi_fixed2";
export inline constexpr std::string_view kRtgiHistoryFixPassName = "rtgi_history_fix";
/**
 * `rtgi_commit2` 的 pass 名（帧末 `rtgi_accum2` → `rtgi_hist2` 的整幅拷贝，`RgPassKind::blit`，
 * 与 `rtgi_commit` 并列放图尾）。blit 档无 state 名（同 `kRtgiCommitPassName` 那条）。
 * 🔴 它同时是 `rtgi_hist2` 的 history 规则**唯一写者**——删掉它 = compile 期「history 从未被写」
 * 硬拒（阳性锚点 = tests/test_render_graph.cppm 同名用例，逐字照 `rtgi_commit` 那条）。
 */
export inline constexpr std::string_view kRtgiCommit2PassName = "rtgi_commit2";
/**
 * 实时 RTGI 链**去噪第一刀**（docs/rtgi_realtime_plan.md §6 刀 5 后半）的 à-trous 附件 +
 * pass/state 契约（单一真相源，消费方与上面两族完全同列）。
 *
 * ## 三张图 = 一条 A→B→C 串（全部半分辨率、rgba16_sfloat、storageImage）
 *
 *  - `rtgi_atrous_a` = 第 1 轮输出 / 第 2 轮输入；
 *  - `rtgi_atrous_b` = 第 2 轮输出 / 第 3 轮输入；
 *  - `rtgi_diffuse` = 第 3 轮输出，**半分辨率链的末端**（全分辨率上采样那一刀起它退回链内部：
 *    只有 `rtgi_upsample` 读它；消费者 binding 52 指上采样后的 `rtgi_diffuse_full`——"稳定名"的
 *    位置随消费者需要向上挪了一格，而加轮次/换滤波形态仍只改装饰器内部接线）。
 *
 * 格式与缩放**不新开常量**：rgba16_sfloat + `kRtgiSignalScale` 与 signal/accum 逐字同值同理由
 * （同一数据产品的空间滤波版，仍是 L、仍半分辨率）。à-trous 是**纯逐帧**（不读跨帧历史）
 * ⟹ 三张图都不 `history`、帧末无 commit；A/B 的"乒乓"由图序（写者先于读者）天然成立，
 * 不需要第二对 accum/hist 那种提交拷贝（那条纪律的唯一主人是图的 history 规则，这里没进它）。
 *
 * `rtgi_diffuse_full_fallback` = binding 52 的**门关 fallback**（1×1，存在理由与两条变异结论逐字同
 * 上一代 `rtgi_accum_fallback`：mapping 必须存在、内容门关不被观测；上采样刀起归属
 * `ensureRtgiDiffuseFullSlot` 的关档分支）。
 *
 * 三条 pass/state 名：state 名 = `ComputeRegistry` 条目名（词表 = pass_vocabulary::
 * kComputePassStates，三条各自登记的理由写在那张表的注释里）。
 */
export inline constexpr std::string_view kRtgiAtrousAName = "rtgi_atrous_a";
export inline constexpr std::string_view kRtgiAtrousBName = "rtgi_atrous_b";
export inline constexpr std::string_view kRtgiDiffuseName = "rtgi_diffuse";
export inline constexpr std::string_view kRtgiDiffuseFullFallbackName = "rtgi_diffuse_full_fallback";
export inline constexpr std::string_view kRtgiAtrous0PassName = "rtgi_atrous0";
export inline constexpr std::string_view kRtgiAtrous1PassName = "rtgi_atrous1";
export inline constexpr std::string_view kRtgiAtrous2PassName = "rtgi_atrous2";
// ── P2a 第 2 步：specular 那一路的**四条** pass（门 `rtgi.nrd_split_tail`，与上面三枚同 SPV）──
// 🔴 **只有 state/pass 名是分开的，shader 不是**：`rtgi_atrous{0,1,2}_spec` 用的还是
// `rtgi_atrous.comp.spv`、`rtgi_nrd_temporal_spec` 用的还是 `rtgi_nrd_temporal.comp.spv`，
// 差别只在节点体领的那批 `_spec` 附件槽。名字必须各登记一份的理由 = `ComputeRegistry` 按
// `pass.state` **查唯一条目**（两条图 pass 指同一个条目 = 第二条查不到、或两条共用一份 push），
// 与上面 rtgi_atrous0/1/2「三条各自登记（不并成一条 state）」同一条判据。
// ⚠ 这四个名字**只在门开时**在图里（门关 = 既不插 pass 也不注册节点体），所以词表里有它们、
//   出厂档没人查（逐字同 `rtgi_nrd_*` 那六枚的处置）。
export inline constexpr std::string_view kRtgiAtrous0SpecPassName = "rtgi_atrous0_spec";
export inline constexpr std::string_view kRtgiAtrous1SpecPassName = "rtgi_atrous1_spec";
export inline constexpr std::string_view kRtgiAtrous2SpecPassName = "rtgi_atrous2_spec";
export inline constexpr std::string_view kRtgiNrdTemporalSpecPassName = "rtgi_nrd_temporal_spec";
/**
 * P4a 能力组（2026-11-19，门 `rtgi.denoise.wet_spec_filter`）的 pass 名：spec 那一路的
 * **湿面加权空间后置滤波**（`rtgi_wet_spec_filter.comp.slang`，一份专属 SPV）。
 *
 * 🔴 它**不是** à-trous 的第 4 轮，也不占 `kRtgiAtrousStagesSpec` 那张表：那张表的
 *   `static_assert` 要求两路轮数与逐轮 step 逐字相同（对撞读数里不许掺进"核不一样"）。
 *   一条只对一条路、且只对一部分像素生效的滤波 ⟹ 形态只能是能力组：自己的 pass、自己的附件、
 *   自己的门。设计全文 → `docs/denoiser_replay_plan.md` §5.5。
 * ⚠ 与上面四枚同一条处置：只在合取 `splitTail && wetSpecFilter` 为真的那一档在图里。
 */
export inline constexpr std::string_view kRtgiWetSpecFilterPassName = "rtgi_wet_spec_filter";
/**
 * 实时 RTGI 链**全分辨率联合双边上采样**（docs/rtgi_realtime_plan.md §6 刀 7）的附件 + pass 契约
 * （单一真相源，消费方与上面三族完全同列）。
 *
 *  - `rtgi_diffuse_full` = 全分辨率 L（`rgba16_sfloat`、`storageImage=true`，**不带 extentScale**
 *    ⟹ 跟随渲染网格 = 全分辨率）。写者 = `rtgi_upsample`（读半分辨率 `rtgi_diffuse` + depth +
 *    normal），读者 = light / transparent（binding 52 从本刀起指它）。
 *  - `rtgi_upsample` 的 state 名 = `ComputeRegistry` 条目名（词表 = pass_vocabulary::
 *    kComputePassStates）。`rtgi_diffuse` 从此退为**链内部**数据（只有 upsample 读它）——
 *    "稳定名"的位置向上挪了一格：加轮次/换滤波只改 à-trous 接线，换上采样形态只改本 pass
 *    与这条常量，消费者与烘槽零改动。
 *
 * 🔴 **为什么消费者不能继续采半分辨率 `rtgi_diffuse`**：半 texel 覆盖 2×2 全像素，双线性不过问
 * 深度/法向 ⟹ 几何边缘把前景/背景 GI 混在一起；而且 trace 把值存在块**左上**像素上，消费者的
 * 纹理中心公式与它差 0.5 个全像素（`rtgi.slang` 里那条已知残余）。本 pass 同时消掉这两条。
 * 格式与半分辨率版同值：数据仍是 L，fp16 的相对精度对它正合适（理由 → `kRtgiSignalFormat`）。
 */
export inline constexpr std::string_view kRtgiDiffuseFullName = "rtgi_diffuse_full";
export inline constexpr std::string_view kRtgiUpsamplePassName = "rtgi_upsample";

// ── NRD 形状去噪尾（门 `rtgi.nrd_shape`）的十一张附件 + 三条 pass + 三条 commit 契约（单一真相源）──
//
// 消费方与上面几族完全同列：装饰器 `decorateRtgiTracePass`（图声明）、节点体 `RtgiNrdPack` /
// `RtgiNrdTemporal` / `RtgiNrdUnpack`（启动期 ensure + 烘槽）、执行器逐帧
// `ensureOffscreenAttachments`（吃编译产物透传的位）。名字漂一处 = 「图说写 A、描述符指 B」
// 那类静默错。
//
// ## 夹住的是哪一段（第二刀起：pack 出四张、temporal 有时域状态）
//
//   `restir_resolve` → **`rtgi_nrd_pack`** → **`rtgi_nrd_temporal`** → `rtgi_atrous0/1/2` →
//   **`rtgi_nrd_unpack`** → `rtgi_upsample` → … → 帧末**三条** blit：`rtgi_nrd_commit`
//   （**à-trous 第 0 轮输出**→hist，递归那一刀改的正是这个源）、`rtgi_nrd_commit2`
//   （accum2→hist2，**未滤波**那条不动）、`rtgi_nrd_commit_len`（len→hist_len，第六刀）
//
//  - `rtgi_nrd_radiance` = pack 的入射 L（`.rgb` 与 `rtgi_fixed` 逐位同、`.w` 是**假 hitDist**）；
//    `rtgi_nrd_guides0/1` / `rtgi_nrd_motion` = pack 的另外三张（viewZ+roughness+confidence+valid /
//    世界法向 / UV 位移）。四张的唯一读者 = `rtgi_nrd_temporal`。
//  - `rtgi_nrd_accum` = temporal 的输出（`.rgb` 累积 L、`.a` 本帧 viewZ），唯一读者 = à-trous
//    三轮的 `g_m1`（三轮都读它，与门关读 `rtgi_fixed` 是同一个位置换了一张图）。
//  - `rtgi_nrd_hist` = temporal 的**颜色历史**（`history=true`、`storageImage=false`，写者是帧末那条
//    blit）。🔴 **它的内容自递归那一刀（2026-11-15）起 = 上一帧 à-trous 第 0 轮的输出**，不再 =
//    上一帧的 accum（`docs/denoiser_mechanism_spec.md` §2：空间滤波的结果要进历史）。
//    ⚠ 名字里那个「hist」从来只说"NRD 尾的历史"，不说"accum 的副本"——今天仍然不是副本，
//    而是**另一张图的跨帧存档**；`.a` 通道 = 本帧 viewZ（由第 0 轮从 accum 透传过来），
//    temporal 的深度判据吃的就是它，别在 à-trous 那侧把它写回常数 1.0。
//  - `rtgi_nrd_diffuse` = unpack 的输出（与 accum 同规格）：把第 3 轮的 `rtgi_diffuse` 逐字节抄一份，
//    唯一读者 = `rtgi_upsample` 的 `g_diffuse`。
//
// 🔴 **门关时这些附件与 pass/commit 都不在图里**（装饰器既不落附件也不插 pass）⟹ 出厂四枚逐位锚
// 的不变是**构造性**的：附件不在图里就没有那次 RT 分配、没有那枚堆槽、没有那条 barrier
// （不是"落了但旁路"，理由逐字同 `kRtgiSignalNeeName` 那族末尾）。
//
// 🔴 **pack 的 radiance 仍是恒等形状，temporal 已不是恒等**：pack 写进 `.w` 的 `0.5` 是**假
// hitDist**（占位），guides 里的 confidence 是**假 1.0**、motion 是**假 0**；仓内没有 NRD SDK，
// 也没有 R10G10B10A2 法向 / YCoCg radiance / `NRD_MaterialFactors` demodulation 那三件事。
// 通道与公式的单一来源 = `shaders/rtgi_nrd_shape.slang`，别据这几张图给「已支持 NRD」下结论。
//
// ## 为什么格式/缩放**不新开常量**（复用 `kRtgiSignalFormat` / `kRtgiSignalScale`）
//
// pack 的四张输出、temporal 的 accum/hist、unpack 的 diffuse 全都住在**同一个 texel 网格**上
// （temporal 逐 texel 读 pack 的四张、à-trous 逐 texel 读 accum、commit 是 1:1 blit）：缩放不同 =
// 「同一个像素」这个前提直接不成立，格式不同 = 两端精度不同、拷贝本身就在改值。与
// `kRtgiSignalNeeName` 那族同一条判据方向（同生同死的两个 texel 网格共用常量才是正确的表达）。
// ⚠ **本判据的适用范围 = 「同一张图的两端」，不是「同一条尾」**。nrd 尾今天有**两个格式族**：
//   九张 signal 档（rgba16f：pack 的四张 + accum + diffuse + hist + 第六刀的 len 与 hist_len）与
//   两张 moment 档（rgba32f：accum2 + hist2，见下面 `kRtgiNrdAccum2Name` 那一段）。缩放仍然十一张
//   同一个 `kRtgiSignalScale`——「同一个 texel 网格」这条对十一张**全部**成立，被格式分开的只是精度档。
//   所以申报附件时**不许**把十一张塞进一个循环共用一枚格式常量。第三刀第一版九张确实同格式，
//   一个循环是对的；本刀把两张矩挪进 moment 档之后，「一个循环」会把两种格式**藏**成一种，
//   表因此改成 `(名字, 格式)` 成对（格式写进数据，不靠循环体记）。
//   ⚠ 第六刀的 len 走 signal **不是**"顺手跟大多数"：它存的是 1..12 的整数计数（M2 改过上限、
//     M2b 收回 12），fp16 精确到 2048
//   以内的全部整数 ⟹ 与 moment 档逐位同，而少一半内存带宽。判据写在 `kRtgiNrdLenName` 声明处。
export inline constexpr std::string_view kRtgiNrdRadianceName = "rtgi_nrd_radiance";
export inline constexpr std::string_view kRtgiNrdDiffuseName = "rtgi_nrd_diffuse";
// ── 第二刀（RELAX-like temporal）新增的五张 ────────────────────────────────────────────────
// 前四张是 `rtgi_nrd_pack` 的**另外三张输出 + radiance**（同一趟 dispatch 写，少接一张的失效
// 形态与 restir 那族逐字相同：那条通道指到别的图的 storage 槽，画面照动、compile 照过、VVL 照
// 静默）。通道语义的单一来源 = `shaders/rtgi_nrd_pack.comp.slang` 文件头那张真/假表，本处只登记
// 名字。`rtgi_nrd_accum` = temporal 的输出（`.rgb` 累积 L、`.a` 本帧 viewZ），à-trous 的 `g_m1`
// 从这一刀起读它；`rtgi_nrd_hist` = temporal 的**颜色历史**（`history=true` + `storageImage=false`，
// 写者是帧末 `rtgi_nrd_commit` 那条 blit，逐字照 `kRtgiHistName` 那条纪律）。🔴 **写进它的内容自
// 递归那一刀（2026-11-15）起 = 上一帧 à-trous 第 0 轮的输出**（"哪一轮"的单一真相源 =
// `render_graph.cppm::kRtgiNrdRecursionRound`），`.a` 仍是本帧 viewZ（第 0 轮从 accum 透传），
// 全文 → `docs/denoiser_mechanism_spec.md` §2 与 `rtgi_atrous.comp.slang` 的「递归历史」那节。
export inline constexpr std::string_view kRtgiNrdGuides0Name = "rtgi_nrd_guides0";
export inline constexpr std::string_view kRtgiNrdGuides1Name = "rtgi_nrd_guides1";
export inline constexpr std::string_view kRtgiNrdMotionName = "rtgi_nrd_motion";
export inline constexpr std::string_view kRtgiNrdAccumName = "rtgi_nrd_accum";
export inline constexpr std::string_view kRtgiNrdHistName = "rtgi_nrd_hist";
// ── 第三刀（累积二阶矩）新增的两张 ──────────────────────────────────────────────────────────
// `rtgi_nrd_accum2` = temporal 的**第二条**输出（`.rgb` = 累积过的 L²+var、`.a` = 0，通道约定
// 沿用 `rtgi_fixed2`），à-trous 的 `g_m2` 从这一刀起读它；`rtgi_nrd_hist2` = 它的跨帧历史
// （`history=true` + `storageImage=false`，写者是帧末 `rtgi_nrd_commit2`）。
// 存在理由 = 一条实测读数：第二刀只累积 m1，用户机位 64 帧 burst 的低频 W8 0.726→0.260（变好）
// 而白墙逐像素 p99 0.789→**1.598**（变差）——à-trous 的 `var = max(0, m2 − m1²)` 里 m1 是时域
// 平滑过的、m2 是瞬时的，两条矩不同口径。全文 → `shaders/rtgi_nrd_temporal.comp.slang` 文件头。
// 🔴 **格式 = `kRtgiMomentFormat`（rgba32_sfloat），与它的源 `rtgi_fixed2` 同一档**，是这两张
// 唯一的格式口径；nrd 尾其余六张仍是 `kRtgiSignalFormat`（rgba16_sfloat）。为什么必须跟着源走：
// 本图存的是 **L² + var**，而 fp16 的上限是 65504 ⟹ 天空 L~400 时 L² ≈ 1.6e5 **装不下、直接 inf**
// （`docs/nrd_shape_plan.md` §1 早记过「RELAX 内部 FP16 二阶矩，HDR 天空 L~400 有溢出风险」）。
// ⚠ 这一条**改过两次**，写清楚免得第三个人再改回去：第三刀第一版按 rgba16f 存（当时的理由是
//   「与 nrd 尾其余各张同格式」），复测 p99 前被裁决改回 rgba32f——因为那样一来 p99 的差里同时
//   掺着「m2 是否累积」与「fp16 是否溢出」两件事，读数无法归因。**要省那半档显存，改的是这里的
//   格式而不是 shader，但改之前先回答「L² 装得下吗」。**
// 连带效果（不是顺手改的，是这条格式的推论）：à-trous 的 `g_m2` 两档（门关 `rtgi_fixed2` /
// 门开 `rtgi_nrd_accum2`）现在**同格式**，节点体因此只需一个 `ensureRtgiNrdMomentSlot` 按名领槽，
// 原来那个 `m2IsMomentFormat` 分叉参数整个消失（→ `rtgi_realtime_denoise.cppm`）。
export inline constexpr std::string_view kRtgiNrdAccum2Name = "rtgi_nrd_accum2";
export inline constexpr std::string_view kRtgiNrdHist2Name = "rtgi_nrd_hist2";
// ── 第六刀（逐像素历史帧数计数）新增的两张（M2 之后：慢历史那一条，alpha=1/A；上限 M2b=12）──
// `rtgi_nrd_len` = temporal 的**第三条**输出（`.r` = 本帧的历史长度 n、`.gba` = 0），
// `rtgi_nrd_hist_len` = 它的跨帧历史（`history=true` + `storageImage=false`，写者是帧末
// `rtgi_nrd_commit_len`）。两者**没有任何图外消费者**：唯一读者是下一帧的 temporal 自己。
// 🔴 **格式 = `kRtgiSignalFormat`（rgba16_sfloat），不是 moment 档**：这张图存的是 1..12 的整数
// 计数，而 fp16 能精确表示 2048 以内的全部整数 ⟹ n 逐个精确，不需要 rgba32f 那半档显存。
// 它与 commit 的「源/目的同格式」判据因此天然成立（两侧都是 signal）。
export inline constexpr std::string_view kRtgiNrdLenName = "rtgi_nrd_len";
export inline constexpr std::string_view kRtgiNrdHistLenName = "rtgi_nrd_hist_len";
// ── M2（2026-11-15 全机制批次：双速历史）新增的两张 ──────────────────────────────────────
// `rtgi_nrd_fast` = temporal 的**第四条**输出（`.rgb` = 快历史颜色 C_f、`.a` = 它的帧数 A_f），
// `rtgi_nrd_hist_fast` = 它的跨帧历史（`history=true` + `storageImage=false`，写者是帧末
// `rtgi_nrd_commit_fast`）。与 len 那两张同一条性质：**没有任何图外消费者**，唯一读者是下一帧
// 的 temporal 自己。
// 存在理由 = `docs/denoiser_mechanism_spec.md` §4.1 M2 的"慢历史向快历史裁剪"：界必须来自
// **另一条**时域估计（短帽子），所以它需要一条与慢历史**互不共用**的跨帧存档。给慢历史加
// 第二组通道不行（`.a` 已经是 viewZ，那是 M1 的跨环契约），复用 accum2 更不行（那是 L²）。
// 🔴 **格式 = `kRtgiSignalFormat`（rgba16_sfloat）**，与它自己那张输出同档，理由有两条，
//    都不是"顺手跟大多数"：
//   ① `.rgb` 存的是**入射 L 本身**（一条短窗线性累积的 L，与 accum 同一个量、同一个精度档）；
//   ② `.a` 存的是 1..6 的整数帧数，fp16 精确表示 2048 以内的全部整数 ⟹ 与 moment 档逐位同
//      而省一半带宽（`kRtgiNrdLenName` 那一条的同一条判据）。
// 🔴 **`.a` 不是 viewZ**：这一格塞的是帧数，所以"历史图 `.a` = viewZ"那条 M1 契约**不**跨到
//    这张图上来（那张图既不由 à-trous 写、也没有任何深度判据读它）。两侧不许互换的机器判据 =
//    `tests/test_compute_bindings.cppm` 的 11/12 两条 + `tests/test_restir_gi.cppm` 的 M2 锚 ④。
export inline constexpr std::string_view kRtgiNrdFastName = "rtgi_nrd_fast";
export inline constexpr std::string_view kRtgiNrdHistFastName = "rtgi_nrd_hist_fast";
// ── 真命中距离附件（P1，2026-11-17）──────────────────────────────────────────────────────
// `rtgi_hitdist` = `restir_resolve` 的**第三条**输出：被选中样本到接收面的**原始世界距离**（米），
// `.x` 存值、`.gba` = 0。唯一读者 = `rtgi_nrd_pack`（它归一化后进 `rtgi_nrd_radiance.w`）。
// 为什么存米而不存归一化值：见 `restir_resolve.comp.slang` 文件头那条「跨消费者口径」。
// 🔴 **只在去噪尾存在时申报**（判点 = `restir && nrdShape`，与尾其余附件同一条合取）：它由 ReSTIR
//   臂的 resolve 写，所以生产段换臂不影响它「在不在」，但对照臂（`restir=false`）根本没有 resolve
//   这一条 pass ⟹ 无从申报；门关档多申报一张 = 逐位锚当场红（机器判据 = 那条门控用例的
//   「两档附件差值恰好等于这张表」断言，见 `:decorate_rtgi_nrd` 头注释第 ② 条）。
// 存在理由与 miss 哨兵 = `docs/nrd_shape_plan.md` §6.1.0.21。
export inline constexpr std::string_view kRtgiHitDistName = "rtgi_hitdist";
// ── 逐样本方差的独立落点（P2a，2026-11-18 第 1 步落地、第 2 步改载荷并改名）────────────────
// `rtgi_fixed_variance` = `restir_resolve` 的**第四条**输出：`(var·weightSum², 0)` =
// **纯方差**（`.a` = 0），不是二阶矩。第 1 步这格叫 `rtgi_fixed_variance`、装的是
// `O² + var·weightSum²`（与门关档的 `rtgi_fixed2` 同一行算式）；第 2 步接上读者时发现那个载荷
// 在分通道档**根本不成立**，改载荷 + 改名的理由就是下面第 2 条。
//
// 1️⃣ **存在理由只有一个**：分通道档（`rtgi.nrd_split_tail`）要把 `g_out`/`g_out2` 让给两路
//   demod radiance（diffuse / specular），而"本格有多不确定"这个量不能被顶掉——à-trous 的
//   `var = max(0, m2 − m1²)` 三条输入边必须**同进同退**（顶掉 m2 的现场在本仓是白墙，逐像素
//   p99 0.789→1.598，读数在 `render_graph_decorate_rtgi.cppm` 的 `RtgiDenoiseTailNames`
//   头注释）。这是 `docs/denoiser_replay_plan.md` §4「P2 不能只把 `g_out2` 换成 specular」的落地。
// 2️⃣ 🔴 **为什么载荷是方差、不是二阶矩**（第 2 步的实测推论，不是设计偏好）：à-trous 只认
//   `var = max(0, m2 − m1²)`，而分通道档的 `m1` 是**demod** 信号（不含 albedo/F0），二阶矩若仍
//   按**调制后**的 `O` 算，减出来的不是方差而是 `(O² − demod²)` = 调制本身那个乘子的平方 —— 金属面
//   与暗漫反射面上它是一个巨大的正偏项，σ_l 当场失真（症状 = 该糊的地方糊、该锐的地方锐，
//   而**没有任何一条既有判据会红**）。改成存"纯方差"之后，两条路各自在 temporal 里拼
//   `m2 = m1² + var`（同一个 shader 的一个分支），两条路的 σ_l 拿到的就是同一份方差 ——
//   这正是 §4 说的"共享 variance"能成立的唯一形态。
// 3️⃣ 门关档（`splitTail=0`）这张图**根本不存在**：那条路的二阶矩仍在 `rtgi_fixed2` 里，
//   与 `m1 = O` 同域，`var = m2 − m1²` 成立 ⟹ 出厂/自研尾出厂档逐位不变。
//
// 🔴 **存在理由只有一个**：分通道档（`rtgi.nrd_split_tail`）要把 `g_out`/`g_out2` 让给两路
//   demod radiance（diffuse / specular），而矩不能被顶掉——à-trous 的 `var = max(0, m2 − m1²)`
//   三条输入边必须**同进同退**（顶掉 m2 的现场在本仓是白墙，逐像素 p99 0.789→1.598，
//   读数在 `render_graph_decorate_rtgi.cppm` 的 `RtgiDenoiseTailNames` 头注释）。
//   这是 `docs/denoiser_replay_plan.md` §4「P2 不能只把 `g_out2` 换成 specular」那条的落地。
// 🔴 **只在分通道档申报**（判点 = `restir && nrdShape && !nrdExternal && nrd_split_tail`，唯一
//   实现点 `render_graph.cppm::rtgiFixedVarianceName`）：门关档多申报一张 = 逐位锚当场红，
//   反向判据 = `tests/test_render_graph.cppm` 的「两档附件差值恰好等于这张表」+ 门关档点名
//   「这张图不在」。
// 🔴 格式 `kRtgiMomentFormat`（rgba32_sfloat）而**不是** signal 档：天空的 `L²≈1.6e5` 装不进
//   fp16 上限 65504（第四刀把两张矩改回 rgba32f 的同一条理由 → `kRtgiNrdAccum2Name` 声明处）。
export inline constexpr std::string_view kRtgiFixedVarianceName = "rtgi_fixed_variance";
// ── P2b 第 1 步（2026-11-18 逐路方差）：spec 那一路的方差落点 ──────────────────────────────
// `rtgi_fixed_variance_spec` = `restir_resolve` 的**第五条**输出：`(varSpec, 0)` =
// **spec 交付域**的方差（`.a` = 0），与 `rtgi_fixed_variance` 同格式同缩放、同一条门。
//
// 1️⃣ **存在理由 = 上一条 2️⃣ 那个"两路同一份方差"是个近似，而它在 spec 那一路不成立**：
//   `var` 是**组合出射** `O` 的方差，而 spec 那一路交出去的是 `specularO / max(F0, 0.01)`
//   （= `rtgi_fixed2` 在本档装的量），除 `F0` 把信号与它的噪声一起放大 1/F0 倍。共享同一份
//   `varO` 就等于宣称"spec 的交付没有比 `O` 更不确定"，实测差三个数量级：阳性锚两格的
//   spec 交付极值 1242（W 半分辨率）/292（SP），同两格的 `share_spec ≈ 1.000` ——
//   出射几乎全是 spec，于是 σ_l 被 `1/F0`（本例 ×25）压低到不敢混邻居。
//   换算式（一条式子、分子 = 本路交付本身）→ `restir_resolve.comp.slang` 的 `g_out3`/`g_out4` 写点。
// 2️⃣ 为什么**不**复用 `rtgi_fixed_variance` 的两个通道：见那张图声明处上面「两张而不是一张」
//   那条 —— 打包把"哪两个通道是哪一路"变成跨 resolve/temporal/commit 三处的隐性契约。
// 3️⃣ 门关档（`splitTail = 0`）这张图**根本不存在**，与上一条同一判点、同一个折好的合取；
//   反向判据 = `tests/test_render_graph.cppm` 的门控用例（两档附件差值恰好等于那张表 +
//   门关档点名"这两张都不在"）。
export inline constexpr std::string_view kRtgiFixedVarianceSpecName = "rtgi_fixed_variance_spec";
// ── P2a 第 2 步（2026-11-18）：specular 那一路的**六张**同网格图 + à-trous 的两张中间图 ──────
// 分通道档（门 `rtgi.nrd_split_tail`）把 `g_out`/`g_out2` 让给两路 demod 之后，自研尾要**跑两遍**
// 才叫"两路都进了滤波器"：diffuse 那一路走的是既有的 `rtgi_nrd_radiance` → `rtgi_nrd_temporal` →
// à-trous 三轮 → `rtgi_diffuse`；specular 那一路走的是下面这一族同名加 `_spec` 的图，末端
// `rtgi_diffuse_spec` 由 `rtgi_nrd_unpack` 与 `rtgi_diffuse` 一起乘回材质。
// 🔴 **两条链共用一份 SPV**（`rtgi_nrd_pack` / `rtgi_nrd_temporal` / `rtgi_atrous` 各一份 shader，
//   两路只是**接的附件不同**）：复制第二份 shader = 同一个滤波器两份数值定义，两路的差里会掺进
//   "两份代码不同"这一项，而那正是 P2a 对撞要消掉的东西（`docs/denoiser_replay_plan.md` §4
//   接线要点）。名字的单一来源 = `render_graph.cppm::rtgiNrdSignalNames(bool specPath)`。
// 🔴 **这一族里四张是临时的**：`len_spec` / `fast_spec` 与两张 à-trous 中间图只服务本档的
//   specular 那一路，出厂/门关/外部三档根本不申报（申报条件 = `!external && splitTail`，
//   唯一实现点 `kRtgiNrdSplitTailRows`）。
// 🔴 本档**有四张 `_spec` 历史**（P2b，2026-11-18）：`kRtgiNrdHistSpecNames` 那族 + 四条帧末
//   commit。spec 那一路的 temporal 与 diffuse 那一路同形态（`push.historyValid` 由同一个
//   `frameIndex / histSameImage / cameraOk` 判式给），差别只在读的是自己那四张。
//   P2a 那一刀刻意只做"两路都进空间滤波器"（不同时拆历史），拆出来之后 spec 缺时域的代价
//   被量成一条上界 → 那四张声明处。代价与形态 → `RtgiNrdTemporal` 构造参数 `withHistory` 那条。
export inline constexpr std::string_view kRtgiNrdRadianceSpecName = "rtgi_nrd_radiance_spec";
export inline constexpr std::string_view kRtgiNrdAccumSpecName = "rtgi_nrd_accum_spec";
export inline constexpr std::string_view kRtgiNrdAccum2SpecName = "rtgi_nrd_accum2_spec";
export inline constexpr std::string_view kRtgiNrdLenSpecName = "rtgi_nrd_len_spec";
export inline constexpr std::string_view kRtgiNrdFastSpecName = "rtgi_nrd_fast_spec";
export inline constexpr std::string_view kRtgiAtrousASpecName = "rtgi_atrous_a_spec";
export inline constexpr std::string_view kRtgiAtrousBSpecName = "rtgi_atrous_b_spec";
/// specular 那一路 à-trous 末轮的输出 = `rtgi_nrd_unpack` 的 `g_specular`（**不**再是未滤波的
/// `rtgi_fixed2`；`rtgi_fixed2` 在本档的读者只剩 pack）。
/// 🔴 P4a 起这一格**只在能力组关时**是 unpack 的输入；开时 unpack 读 `rtgi_diffuse_spec_wet`
///   （见下面那条）。选哪张**只准**走 `render_graph.cppm::rtgiNrdSpecFilteredName(wetSpecFilter)`
///   一处（图侧输入边与节点体领槽吃同一个返回值）——本常量本身不当判点用。
export inline constexpr std::string_view kRtgiDiffuseSpecName = "rtgi_diffuse_spec";
// ── P4a 能力组（2026-11-19，合取 `splitTail && wet_spec_filter`）新增的两张 ──────────────────
// 申报条件唯一实现点 = `:decorate_rtgi_nrd` 的 `kRtgiNrdWetSpecRows`（只在合取为真时 append），
// 存在判点 = `render_graph.cppm::rtgiWetWeightName(wet)` / `rtgiNrdSpecFilteredName(wet)`。
/// pack 写的**湿面权重**（`.x` ∈ [0,1]，其余三格 0）。写者 = `rtgi_nrd_pack`（binding 14，
/// 只在 `push.wetSpecFilter` 为真时写），读者 = `rtgi_wet_spec_filter`（binding 1）。
/// ⚠ 今天**没有别的读者**：它是这条能力组的内部件，不进 debug 读回白名单（评测直接读
///   两张 spec 输出的差，见 `/home/robin/program/p4/p4a/`）。
export inline constexpr std::string_view kRtgiWetWeightName = "rtgi_wet_weight";
/// 湿面后置滤波的输出 = 能力组开时 `rtgi_nrd_unpack` 的 `g_specular`。
/// 🔴 与 `rtgi_diffuse_spec` 同规格（`kRtgiSignalFormat` + 半分辨率），差别只在"有没有被再压一次"；
///   两路对撞时它是开档、`rtgi_diffuse_spec` 是关档，**同一帧两张都在**（关档时它不申报）。
export inline constexpr std::string_view kRtgiDiffuseSpecWetName = "rtgi_diffuse_spec_wet";
// ── P2b 第 2 步（2026-11-18）：specular 那一路的**四张**跨帧历史 ─────────────────────────────
// 上面那句"本档没有 `_spec` 历史"到此为止（那是 P2a 的最简形态：spec 那一路只做空间滤波）。
// 加它的理由不是一个"看着不太好"的读数，是一条**上界**：纯空间滤波能给的压比封顶 69×，而
// 阳性锚两格要从 1242 / 292 压到 NRD 量级需要 217× / 1322× ⟹ 缺的那一档只能来自时域累积
// （N0 对照臂同一格交付 5.712 / 0.221，正是"有历史"那条链给出的量级）。
// 四张与 diffuse 那四张**同型同格式**（hist=signal、hist2=moment、hist_len/hist_fast=signal），
// 因为读它们的仍是**同一份 SPV**（`rtgi_nrd_temporal.comp.slang`，按 push 位分支），
// 两路差别的唯一落点 = 接的附件名不同（`render_graph.cppm::rtgiNrdHistNames(specPath)`）。
// 🔴 与 diffuse 那四张**不共用图**：共用 = 两条链互相覆盖历史，症状是"spec 的颜色历史里装的是
//   diffuse"，不报错，只在动起来之后出现拖影方向不对。
// ⚠ 本档内这四张**必须同生同死**：`RtgiNrdTemporal::record` 的换代判据是四枚 generation 一起判
//   （任一变 = `historyValid = 0`），漏一张的现场不是崩，而是那一枚恒 0 ⟹ spec 那一路永远
//   "无历史"，画面照动、compile 照过、VVL 照静默。唯一响亮的形态是反过来那种：
//   `withHistory=true` 而历史无人写 ⟹ compile 期那条「history 本帧没写者」硬拒。
export inline constexpr std::string_view kRtgiNrdHistSpecName = "rtgi_nrd_hist_spec";
export inline constexpr std::string_view kRtgiNrdHist2SpecName = "rtgi_nrd_hist2_spec";
export inline constexpr std::string_view kRtgiNrdHistLenSpecName = "rtgi_nrd_hist_len_spec";
export inline constexpr std::string_view kRtgiNrdHistFastSpecName = "rtgi_nrd_hist_fast_spec";
/**
 * specular 那一路的**四张**历史名单（`kRtgiNrdHistNames` 的同型第二份，**顺序逐字对齐**）。
 *
 * 🔴 同序是承重的：节点体 `RtgiNrdTemporal` 用同一套下标领采样槽、记 generation，而它只按
 *   `specPath` 选**哪张表**（不各写一份顺序）。判据两侧各一条：图侧 = `:decorate_rtgi_nrd` 里
 *   那条「history 行与本表同数同序」的 static_assert，节点体侧 = 那张按名逐个比的循环。
 */
export inline constexpr std::array<std::string_view, 4> kRtgiNrdHistSpecNames{{
	kRtgiNrdHistSpecName, kRtgiNrdHist2SpecName, kRtgiNrdHistLenSpecName,
	kRtgiNrdHistFastSpecName}};
// ── 真 NRD（`rtgi.nrd_external`）的 ABI 输入/输出六张 ─────────────────────────────────────
// adapter 把自研 resolve 的两路出射 radiance（diffuse / specular）转成 NRD 的 ABI：
// viewZ / normal+roughness / 两路 YCoCg radiance；external unpack 把两路 NRD 输出解回线性、
// 乘回 albedo / F0 再合并成本仓的单一出射 radiance。viewZ 走 signal 档、normal+roughness 走
// R10G10B10A2，四张 radiance 走 signal 档。
export inline constexpr std::string_view kRtgiNrdViewZName = "rtgi_nrd_viewz";
export inline constexpr std::string_view kRtgiNrdNormalRoughnessName = "rtgi_nrd_normalrough";
export inline constexpr std::string_view kRtgiNrdYCoCgName = "rtgi_nrd_ycocg";
export inline constexpr std::string_view kRtgiNrdSpecularYCoCgName = "rtgi_nrd_spec_ycocg";
export inline constexpr std::string_view kRtgiNrdExternalOutName = "rtgi_nrd_out";
export inline constexpr std::string_view kRtgiNrdSpecularOutName = "rtgi_nrd_spec_out";
/** R10G10B10A2_UNORM（NRD `IN_NORMAL_ROUGHNESS` 的打包格式；Vulkan 侧位型 = A2B10G10R10）。 */
export inline constexpr std::string_view kRtgiNrdNormalRoughnessFormat = "r10g10b10a2_unorm";
/**
 * pack 的**四张输出**名单（接线 = 数据，先例 = `kRestirReservoirNames`）：装饰器按它给 pack 挂
 * 四条 storageImageWrite 输出边，节点体 `RtgiNrdPack` 按它 ensure 四枚存储槽、
 * `RtgiNrdTemporal` 按它 ensure 四枚采样槽——**三方同一份**，顺序就是通道顺序。
 *
 * 🔴 少一项的现场不是崩溃，是「装饰器说 pack 写四张、节点体只烘三张 mapping」：那条通道指到
 * 隔壁那张图的 storage 槽，画面照动、compile 照过、VVL 照静默，只有 guides 的一个字段是错的
 * （restir 那三张 reservoir 实测过同型形态，那次也是收成一张表 + 一个循环）。
 */
export inline constexpr std::array<std::string_view, 4> kRtgiNrdPackOutputNames{{
	kRtgiNrdRadianceName, kRtgiNrdGuides0Name, kRtgiNrdGuides1Name, kRtgiNrdMotionName}};
/**
 * temporal 的**四条输出**名单（第三刀起两条矩、第六刀起加一枚历史计数、M2 起再加一条快历史：
 * accum、accum2、len、fast）。与 `kRtgiNrdPackOutputNames` 同一条判据：装饰器按它挂四条
 * storageImageWrite 输出边、节点体按它 ensure 四枚存储槽，**同一份**。
 *
 * 🔴 四条**必须一起接**：shader 里两条矩共用同一个 `if (mvOk && depthOk && normalOk)` 块，
 * 两条帧数计数也在同一个块里更新，四条输出每个有效 texel 都写。漏一条的现场分两种：附件表
 * 少一行 = 编译期按「写一张没申报的附件」当场拒（响亮）；而**节点体那侧烘错槽**（`g_outFast`
 * 指到 accum 的 storage 槽）不响亮——画面照动、compile 照过、VVL 照静默，只有快历史那条支线
 * 变成了"每帧重写 accum"。所以两侧都按这张表取名。
 * ⚠ 顺序 = shader 的 binding 序（5/8/10/12 那四条写侧），节点体的 `outSlots[i]` 按它取。
 */
export inline constexpr std::array<std::string_view, 4> kRtgiNrdTemporalOutputNames{{
	kRtgiNrdAccumName, kRtgiNrdAccum2Name, kRtgiNrdLenName, kRtgiNrdFastName}};
/**
 * NRD 尾的**四张跨帧历史**名单（accum 的、accum2 的、len 的、fast 的）。两个消费方、同一条
 * 判据：装饰器按它申报四张 `history=true` 附件，节点体按它领四枚采样槽 + 记四枚 generation。
 *
 * 🔴 四张必须**同新旧**：shader 侧两条矩共用一个 `if` 块、两条帧数也在同一个块里读 ⟹ 一张历史新
 *   一张历史旧 = 让 m1 / m2 / A_s / A_f 来自不同帧，正是本尾要修的那个口径不一致的反向版本。
 *   所以 `RtgiNrdTemporal::record` 的换代判据是**四枚 generation 一起判**（任一变就算
 *   `historyValid = 0`；M2 之前是三枚），而这张表就是那条判据的名单本体
 *   （先例 = `kRestirAllHistNames`）。M2 的快历史"与现有三张同生同死"这条**就是**靠把它
 *   加进这张表实现的——不是靠注释，是靠那条按名逐个比的循环与那条 static_assert。
 */
export inline constexpr std::array<std::string_view, 4> kRtgiNrdHistNames{{
	kRtgiNrdHistName, kRtgiNrdHist2Name, kRtgiNrdHistLenName, kRtgiNrdHistFastName}};
/** `rtgi_nrd_pack` / `rtgi_nrd_temporal` / `rtgi_nrd_unpack` 的 pass / state 名（state 名 =
 *  `ComputeRegistry` 条目名，词表 = `pass_vocabulary::kComputePassStates`；三条各自登记、不并成
 *  一条的理由在那张表注释里）。`rtgi_nrd_commit` 是 **blit** 档，不进词表（逐字同 `rtgi_commit`）。 */
export inline constexpr std::string_view kRtgiNrdPackPassName = "rtgi_nrd_pack";
export inline constexpr std::string_view kRtgiNrdTemporalPassName = "rtgi_nrd_temporal";
export inline constexpr std::string_view kRtgiNrdUnpackPassName = "rtgi_nrd_unpack";
/** 真 NRD ABI 适配器（门 `rtgi.nrd_external`）：pack 四张 → viewZ / normalrough / YCoCg。 */
export inline constexpr std::string_view kRtgiNrdAdapterPassName = "rtgi_nrd_adapter";
/** 真 NRD 本体（门 `rtgi.nrd_external`）：一条图 pass 内部发 NRD 的多条 dispatch。 */
export inline constexpr std::string_view kRtgiNrdExternalPassName = "rtgi_nrd_external";
/** 真 NRD 输出解码（门 `rtgi.nrd_external`）：YCoCg → 线性，写 `rtgi_nrd_diffuse`。 */
export inline constexpr std::string_view kRtgiNrdExternalUnpackPassName = "rtgi_nrd_external_unpack";
/** 帧末把 **à-trous 第 0 轮的输出**（`rtgiNrdRecursionOutName`）提交进 `rtgi_nrd_hist` 的那条 blit
 *  （形态逐字照 `kRtgiCommitPassName`）。🔴 源自递归那一刀（2026-11-15）起不再是 `rtgi_nrd_accum`：
 *  下一帧 temporal 的颜色历史要读"已经过一轮空间滤波的那一份"（→ `kRtgiNrdHistName` 那一段）。 */
export inline constexpr std::string_view kRtgiNrdCommitPassName = "rtgi_nrd_commit";
/** 帧末把 `rtgi_nrd_accum2` 提交进 `rtgi_nrd_hist2` 的那条 blit（第三刀；逐字照 `kRtgiCommit2PassName`
 *  与上面那条 `rtgi_nrd_commit` 的形态）。两条 commit 各自独立：源/目的不同、换代判据**共用**
 *  （任一代变都算 historyValid=0，见 `RtgiNrdTemporal::record`）。 */
export inline constexpr std::string_view kRtgiNrdCommit2PassName = "rtgi_nrd_commit2";
/** 帧末把 `rtgi_nrd_len` 提交进 `rtgi_nrd_hist_len` 的那条 blit（第六刀；形态逐字照上面两条）。
 *  M2 起是**四条** commit 里的第三条：各条独立（源/目的不同），而换代判据**共用**（任一代变都算
 *  historyValid=0，见 `RtgiNrdTemporal::record`）——M2 起是**四枚** generation 一起判。 */
export inline constexpr std::string_view kRtgiNrdCommitLenPassName = "rtgi_nrd_commit_len";
/** 帧末把 `rtgi_nrd_fast` 提交进 `rtgi_nrd_hist_fast` 的那条 blit（M2 双速历史；形态逐字照上面
 *  三条）。它存在的唯一理由 = 快历史是一条**独立**的跨帧支线（界不能来自本帧、也不能与慢历史
 *  共用一张存档），所以它必须有自己的一条 1:1 提交；两端同 signal 档 ⟹ 那条「每条 commit 源与
 *  目的同格式」的 static_assert 自动覆盖它。 */
export inline constexpr std::string_view kRtgiNrdCommitFastPassName = "rtgi_nrd_commit_fast";
/**
 * specular 那一路的**四条**帧末历史提交（P2b，2026-11-18；门 `rtgi.nrd_split_tail`）。
 *
 * 形态逐字照上面四条（`RgPassKind::blit`、两端同格式同半分辨率 ⟹ 1:1 拷贝、**不进** pass 词表），
 * 只把源/目的换成 `_spec` 那一张：`rtgi_atrous_a_spec → hist_spec`、`accum2_spec → hist2_spec`、
 * `len_spec → hist_len_spec`、`fast_spec → hist_fast_spec`（第一条的源同样是"递归那一轮"的输出，
 * 轮次仍只准从 `kRtgiNrdRecursionRound` 取，两路同一个值）。
 * 🔴 四条与 diffuse 那四条**互不共用**：共用一条 commit 意味着两个目的端里有一个没人写，
 *   而"history=true 本帧没写者"这条 compile 期校验恰好只拦得住一半形态（另一半是写错目的端，
 *   不响）。表 = `:decorate_rtgi_nrd` 的 `kRtgiNrdCommitsSpec`，配对由 `RgHistoryCommit` 三元组表达。
 */
export inline constexpr std::string_view kRtgiNrdCommitSpecPassName = "rtgi_nrd_commit_spec";
export inline constexpr std::string_view kRtgiNrdCommit2SpecPassName = "rtgi_nrd_commit2_spec";
export inline constexpr std::string_view kRtgiNrdCommitLenSpecPassName = "rtgi_nrd_commit_len_spec";
export inline constexpr std::string_view kRtgiNrdCommitFastSpecPassName = "rtgi_nrd_commit_fast_spec";

// ── 天空亮格显式采样（门 `rtgi.sky_nee`）的一张附件 + 一条 pass 契约（单一真相源）─────────────
//
// 消费方与上面几族完全同列：装饰器 `decorateRtgiTracePass`（图声明）、节点体 `RtgiSkyNee`
// （启动期 ensure + 烘槽）、执行器逐帧 `ensureOffscreenAttachments`（吃编译产物透传的位）。
// 名字漂一处 = 「图说写 A、描述符指 B」那类静默错。
//
// ## 它是什么
//
//  - `rtgi_signal_nee` = **trace 的本帧 L + A 格天空的显式贡献**（半分辨率、rgba16_sfloat、
//    `storageImage=true`、纯逐帧不 history）。写者 = `rtgi_skynee`，唯一读者 = `rtgi_temporal`。
//  - `rtgi_skynee` = 插在 `rtgi_trace` 之后、`rtgi_temporal` 之前的一条 compute pass：读
//    `rtgi_signal` + depth + gbuffer_normal + TLAS，对启动期挑出的那一格天空发一根确定性阴影射线。
//
// ## 🔴 门**关**时这张附件与这条 pass 都不存在（出厂锚逐位不变的前提）
//
// 门关 = 装饰器既不落附件也不插 pass ⟹ `rtgi_temporal` 的 `g_signal` 输入边仍指 `rtgi_signal`
// （装饰器按 `skyNee` 参数选附件名，节点体构造时选对应槽）。这不是"建了但旁路"——附件不在图里
// 就没有那次 RT 分配、没有那枚堆槽、没有那条 barrier，四枚出厂锚逐位不变才是**构造性**的。
//
// ## 为什么格式/缩放**不新开常量**（复用 `kRtgiSignalFormat` / `kRtgiSignalScale`）
//
// 它与 `rtgi_signal` 是同一个数据产品的「+A 格」版本：同半分辨率（temporal 与它逐 texel 对应，
// 缩放不同 = 重投影口径整体偏一格）、同 rgba16_sfloat（存的仍是 L，fp16 的相对精度对它正合适）。
// 与 `kRtgiAccumName` 那族「同值但刻意不共用一个常量」的判据**相反**，所以这里要说清差别：那条
// 防的是「将来 GI 单独降分辨率时顺手改掉 SSR 画质」，而 signal 与 signal_nee 的分辨率**必须**同生
// 同死（它们是同一条链上相邻两个 texel 网格），共用常量才是正确的表达。
//
// ## 为什么是一条独立 pass 而不是塞进 trace
//
// trace 的 SPV 一个字不动 ⟹ 门开的读数与门关的锚之间唯一的差别就是「多了一条 pass 加了一项」，
// 波纹的归因才干净。塞进 trace 要改它的浮点序（`L +=` 的位置变了），那条出厂实时档锚
// `a7f66306a94ffb6e…` 就会漂——而它是**门开态**的锚，漂了就再没有东西能证明「8 spp 那条路径
// 本身没被动过」。先例 = `light.frag` 的 IZB_CONSUME（运行时分支挡不住 slang 浮点重排）。

export inline constexpr std::string_view kRtgiSignalNeeName = "rtgi_signal_nee";
/** `rtgi_skynee` 的 pass / state 名（state 名 = `ComputeRegistry` 条目名，词表 =
 *  `pass_vocabulary::kComputePassStates`）。 */
export inline constexpr std::string_view kRtgiSkyNeePassName = "rtgi_skynee";

// ── ReSTIR GI 第 1 段（门 `rtgi.restir`）的附件 + pass 契约（单一真相源）────────────────────
//
// 消费方与上面 `kRtgi*` 那族完全同列：装饰器 `decorateRtgiTracePass`（图声明）、节点体
// `RtgiRestirInit` / `RtgiRestirResolve`（启动期 ensure + 烘槽）、执行器逐帧
// `ensureOffscreenAttachments`（吃编译产物透传的位）。名字漂一处 = 「图说写 A、描述符指 B」
// 那类静默错。
//
// ## 形态：两条 compute pass **替换**掉生产段那三条，去噪尾原样复用
//
//   `restir_init` → `restir_resolve` → `rtgi_atrous0/1/2` → `rtgi_upsample`
//
// `restir_resolve` 写的就是既有的 `rtgi_fixed` / `rtgi_fixed2`，à-trous 认的「m1 是 L、m2 是
// 它的二阶矩」那条口径一个字没改 ⟹ 三轮 à-trous、上采样、消费者 binding 52 零改动。
//
// ## 三张 reservoir 图 = 一个 reservoir 的 12 个 float
//
// 🔴 **通道布局的唯一真相源在 `shaders/restir_gi.slang`**（两条 pass 都 import 它），这里的常量
// 只管名字与格式，不复述通道号 —— 复述就是第二个真相源。
//
// 🔴 **格式必须是 `kRtgiMomentFormat`（rgba32_sfloat），不是 `kRtgiSignalFormat`（rgba16f）**：
// `weightSum` 存的是 `1/pdf`（pdf = cosθ 未归一化 ⟹ 切向候选能让它冲到 1e7），而 Finalize 之后
// 它是"逆 PDF 意义上的权重"，量级跨好几个数量级；fp16 的 65504 上限会**静默夹住**它，症状是
// "少数像素的 GI 突然变成常数"，既不崩也不 VVL 响。与 `kRtgiAccum2Name` 那条「二阶矩存 L² 超
// fp16 会被静默夹住」是同一条判据的 reservoir 版。
//
// 🔴 **为什么是 storage image 而不是 structured buffer**：`render_graph_compute.cppm` 的
// `precheckComputeOutputs` 要求图内每条 compute pass 至少写一张 image（"buffer-only production
// is off-graph work"，`ddgi_relocate` 正因只写 buffer 而进不了图）。完整理由与三张图的对应关系
// 逐字写在 `restir_gi.slang` 的「存储契约」段，这里不重述。
//
// 🔴 **门开时不再申报** `rtgi_signal` / `rtgi_accum` / `rtgi_accum2` / `rtgi_hist` / `rtgi_hist2`
// 与两条 `rtgi_commit*` blit：它们的写者（trace / temporal）与读者（temporal / history_fix）
// 都被替换掉了，留着 = 白分配五张半分辨率图 + 每帧两条无人读的 blit。
export inline constexpr std::string_view kRestirReservoir0Name = "restir_reservoir0";
export inline constexpr std::string_view kRestirReservoir1Name = "restir_reservoir1";
export inline constexpr std::string_view kRestirReservoir2Name = "restir_reservoir2";
/// 三张 reservoir 图的名字表（下标 = 图号，与 `restir_gi.slang` 的 `restirGiPackPoint /
/// PackFacing / PackIncidence` 同序）。
/// 装饰器申报附件、节点体领槽两处消费同一份 —— 少一张 = 节点体烘出 0 号槽，而 VVL 未必当场报。
export inline constexpr std::array<std::string_view, 3> kRestirReservoirNames{
    kRestirReservoir0Name, kRestirReservoir1Name, kRestirReservoir2Name};
/**
 * 候选集的**样本方差**（第 4 张半分辨率 RGBA32F，`.x` = 方差的亮度，`.yzw` 留 0）。
 *
 * 🔴 **它不是 reservoir 的一部分，所以刻意不进 `kRestirReservoirNames`**：那张表是"一个
 * reservoir 的三张图"，消费者按 `restirGiPackPoint / PackFacing / PackIncidence` 的下标寻址；
 * 方差描述的是"这一批候选"
 * 而不是"被选中那一个样本"，混进那张表会让第 2 段读 reservoir 时多读一张与 reservoir
 * 无关的图。口径与"为什么不塞进三张图的空闲通道"→ `restir_gi.slang` 的「候选集的样本方差」段。
 *
 * 为什么必须是第 4 张图而不是 `restir_resolve` 自己算：方差要 K 个候选，而 resolve 只读得到
 * reservoir（= 被选中的那一个样本）—— 一个样本没有散布。
 */
export inline constexpr std::string_view kRestirVarianceName = "restir_variance";
/// 两条 pass / state 名（state 名 = `ComputeRegistry` 条目名，词表 = pass_vocabulary::
/// kComputePassStates；两条各自登记的理由写在那张表的注释里）。
export inline constexpr std::string_view kRestirInitPassName = "restir_init";
export inline constexpr std::string_view kRestirResolvePassName = "restir_resolve";

// ── ReSTIR GI 第 2 段（temporal resampling）的八张图 + 一条 pass + 四条提交 blit ──────────
//
// 🔴 **为什么 temporal 的输出不能直接写进 init 那四张图**（看着能省四张图，实际省不掉）：
// 帧末要把"本帧的 reservoir"提交成下一帧的历史，而 init 的图**每帧都被 init 重写**——
// 提交进 hist 的必须是 temporal 的结果，若 temporal 就地覆盖 init 的图，那条 blit 的源与
// 目的就成了同一张图（Vulkan 禁止 self-copy），而"改成让 init 写另一组"只是把冲突挪一格。
// 四张 temporal + 四张 hist 是这条链的最短路径（对照：现有链的 accum/hist + accum2/hist2
// 也是同样的两两成对，先例 = `kRtgiAccumName` 那族常量）。
//
// 🔴 **为什么 hist 是 `history = true` 而 temporal 不是**：hist 在本帧的**第一次**接触是
// `restir_temporal` 的**读**（读的是上一帧留下的内容），需要读前置豁免 + 帧首 barrier 把
// src 提到 AllCommands/MemoryWrite；而 temporal 的四张图是本帧刚写的普通逐帧附件。
// 语义原文 → `RgAttachmentDesc::history` 声明处。
//
// ⚠ `history = true` 附带一条编译期校验：**帧内必须至少有一个 pass 写它**（`render_graph_impl`
//   的⑤）。满足它的就是下面那四条帧末 commit blit ⟹ 四张 hist 与四条 blit 与四张 temporal
//   **同生同死**，任何一处少一条 = compile 当场拒（引用未知附件）或历史永远读不到新内容。
export inline constexpr std::string_view kRestirTemporal0Name = "restir_temporal0";
export inline constexpr std::string_view kRestirTemporal1Name = "restir_temporal1";
export inline constexpr std::string_view kRestirTemporal2Name = "restir_temporal2";
/// temporal 的元数据图（与 init 的 `restir_variance` **同字段契约**：`.x` 方差亮度、`.y` 恒 0、
/// `.z` skyFlag）。字段契约的唯一真相源 → `restir_gi.slang` 的「元数据图字段契约」段。
/// ⚠ `.y` 在方案 B′ 之后不再装 q̂（radiance 存裸 L，跨帧 q 元数据失去读者）。
export inline constexpr std::string_view kRestirTemporalMetaName = "restir_temporal_meta";
// ── 第 3 段：**同帧空间重采样**的四张输出（temporal → spatial → resolve 的中间那一段）──────
//
// 存在理由（为什么这一段的方差不能交给 temporal 的窗长去换）→ `restir_spatial.comp.slang`
// 文件头。规格与 temporal 那批**逐字相同**（同格式、同半分辨率、storage 档、**无 history**）：
// spatial 自己没有跨帧状态，也不新增 commit blit；但门开时既有的四条 `restir_commit*`
// 改从这四张提交（`kRestirCommitsSpatial`），下一帧 temporal 读的是上一帧最终的 spatial
// 输出——标准 ST-ReSTIR 的跨帧累积（规格 §6.1：「提交源必须是本帧最终的那一份」）。
export inline constexpr std::string_view kRestirSpatial0Name = "restir_spatial0";
export inline constexpr std::string_view kRestirSpatial1Name = "restir_spatial1";
export inline constexpr std::string_view kRestirSpatial2Name = "restir_spatial2";
/// spatial 的元数据图（字段契约同 `restir_gi.slang` 的元数据段：`.x` 方差透传 / `.y` 恒 0 / `.z` skyFlag）。
export inline constexpr std::string_view kRestirSpatialMetaName = "restir_spatial_meta";
/// spatial 的四张输出图（与 `kRestirInitImageNames` / `kRestirTemporalImageNames` **同形**：
/// 0/1/2 = reservoir，3 = 元数据）。🔴 装饰器申报附件、节点体领槽、resolve 的输入边三处
/// 消费同一份 —— 少一张的失效形态与 temporal 那批同一条（那条通道指到别的图的 storage 槽）。
export inline constexpr std::array<std::string_view, 4> kRestirSpatialImageNames{
    kRestirSpatial0Name, kRestirSpatial1Name, kRestirSpatial2Name, kRestirSpatialMetaName};

/// 跨帧历史的两张同名对：reservoir 三张 + 元数据一张，写者 = 帧末四条 commit blit。
export inline constexpr std::string_view kRestirHist0Name = "restir_hist0";
export inline constexpr std::string_view kRestirHist1Name = "restir_hist1";
export inline constexpr std::string_view kRestirHist2Name = "restir_hist2";
export inline constexpr std::string_view kRestirHistMetaName = "restir_hist_meta";

/// init 的四张输出图 = 三张 reservoir + 一张元数据（`.x` 方差 / `.y` 恒 0 / `.z` skyFlag）。
///
/// 🔴 它**住在图模块**而不是节点体的匿名 namespace（第 1 段住过那里），理由不是洁癖：
/// 装饰器申报附件、节点体领槽、**单元测试**三处都要按名遍历这四张图，而节点体是
/// `rtgi_restir:impl` 的实现分区 ⟹ 测试够不着，只能把四个名字再抄一遍 —— 那正是
/// 「加一张图只改一边」的第二个真相源。升到这里之后，三处吃同一份。
/// 与 `kRestirTemporalImageNames` **同形**（同下标含义：0/1/2 = reservoir，3 = 元数据）。
export inline constexpr std::array<std::string_view, 4> kRestirInitImageNames{
    kRestirReservoir0Name, kRestirReservoir1Name, kRestirReservoir2Name, kRestirVarianceName};

/// temporal 的四张输出图（下标 = 图号；第 4 张是元数据，与 `kRestirInitImageNames` 同形）。
/// 🔴 装饰器申报附件、节点体领槽、commit blit 三处消费同一份 —— 少一张的失效形态是
/// 「那条通道指到别的图的 storage 槽」，画面照动、compile 照过、VVL 照静默。
export inline constexpr std::array<std::string_view, 4> kRestirTemporalImageNames{
    kRestirTemporal0Name, kRestirTemporal1Name, kRestirTemporal2Name, kRestirTemporalMetaName};

/// 历史的四张图（与 `kRestirTemporalImageNames` **逐位对齐**：commit blit 按下标配对，
/// 一旦错位，症状是"normal 通道被当 position 读"这类不报错的垃圾，而不是崩溃）。
export inline constexpr std::array<std::string_view, 4> kRestirHistImageNames{
    kRestirHist0Name, kRestirHist1Name, kRestirHist2Name, kRestirHistMetaName};
static_assert(kRestirTemporalImageNames.size() == kRestirHistImageNames.size(),
    "temporal 与 hist 必须逐位配对（commit blit 按下标配对）");

// ── 第 2.5 段：**上一帧 primary 接收面**（让表面匹配真的能拒掉错误历史）──────────────────
//
// 存在理由与实测读数 → `restir_temporal.comp.slang` 文件头（第 2 段没有它 ⟹ 接受率 100%、
// M 钉上限、切机位后也不拒，瞬态 18.0 vs 现有 EMA 链 4.16）。通道契约 → `restir_gi.slang`
// 的「primary 接收面的三张图」段。
//
// 形态与 reservoir 那批**逐字同型**：init 写三张当前图（storage 档）+ 三张 history 图
// （`history = true`、`storageImage = false`，写者是帧末三条 blit）。
export inline constexpr std::string_view kRestirSurface0Name = "restir_surface0";
export inline constexpr std::string_view kRestirSurface1Name = "restir_surface1";
export inline constexpr std::string_view kRestirSurface2Name = "restir_surface2";
export inline constexpr std::string_view kRestirSurfaceHist0Name = "restir_surface_hist0";
export inline constexpr std::string_view kRestirSurfaceHist1Name = "restir_surface_hist1";
export inline constexpr std::string_view kRestirSurfaceHist2Name = "restir_surface_hist2";

/// init 的第 5/6/7 张输出（当前帧 primary 接收面）。🔴 **不在** `kRestirInitImageNames` 里：
/// 那张表是"一个 reservoir 的四张面"，消费者按 `restirGiPackPoint / PackFacing /
/// PackIncidence` + 元数据的下标寻址；
/// 接收面是**另一个概念**（primary 的法向 vs reservoir 里那个 secondary 样本的法向同名不同物）。
export inline constexpr std::array<std::string_view, 3> kRestirSurfaceImageNames{
    kRestirSurface0Name, kRestirSurface1Name, kRestirSurface2Name};
/// 接收面的三张历史图（与 `kRestirSurfaceImageNames` 逐位配对）。
export inline constexpr std::array<std::string_view, 3> kRestirSurfaceHistImageNames{
    kRestirSurfaceHist0Name, kRestirSurfaceHist1Name, kRestirSurfaceHist2Name};

/// 第 2 段新增的 compute pass / state 名。
/** ReSTIR DI Stage 4b：final shading 直出图（full-res RGBA16F；本刀无消费者）。 */
export inline constexpr std::string_view kRtgiDiOutName = "rtgi_di_out";
/**
 * ReSTIR DI 的 reservoir 附件格式 = **`rgba32_uint`**（不是 `kRtgiMomentFormat` 的 rgba32f）。
 *
 * 🔴 为什么必须是整数格式：reservoir 的两张图里装的是 **位型**（两张各 4 个 32 位通道：
 * 第一张 = `asuint(weightSum)` / `asuint(targetPdf)` / `lightIndex` / `uvPacked`，
 * 第二张 = 可见性 3×8 位 / `M` / 两路 int16 距离 / `age`；通道表唯一来源 =
 * `rtgi_di_reservoir.slang` 文件头与规格 §2.4）。跨帧历史靠帧末
 * `vkCmdBlitImage` 提交，而浮点图的 blit **不承诺**位保持（NaN/负零/denormal 是否被规范化
 * 没有契约）⟹ 位型必须住在整数图里，blit 才是逐位拷贝。这就是规格 §9 第 14 行「3 个结构化
 * 缓冲轮转」那条性质在纹理侧的等价物。
 *
 * ⚠ 只给 DI reservoir 用：GI / NRD 的 moment 附件仍用 `kRtgiMomentFormat`（rgba32f），
 * 不要合并——那会把它们的采样语义一起改成整数。
 */
export inline constexpr std::string_view kRtgiDiReservoirFormat = "rgba32_uint";

/** ReSTIR DI 的 reservoir（RGBA32_UINT 编码）：res0 = (asuint(weightSum), asuint(targetPdf),
 *  lightIndex, uvPacked)；res1 = (可见性 3×8, M, 两路 int16 距离, age)。`weightSum` 是
 *  **finalized**（inverse PDF），在 leaf 内部 `asfloat` 解读；两张图的通道语义唯一来源 =
 *  `rtgi_di_reservoir.slang` 文件头（= 规格 §2.4）。**没有有效位**：有效性解码后现算。
 *
 *  🔴 Stage 4c-2 是**五对**（initial / temporal / spatial / shade 写回 / 上一帧历史），不是
 *  规格 §6.2 默认形态的 3 缓冲下标轮转：本仓的跨帧历史走渲染图的 `history = true` 附件 +
 *  帧末 commit blit，两种形态表达的是同一件事（理由 → `docs/restir_di_plan.md` Stage 4a）。 */
export inline constexpr std::string_view kRtgiDiRes0Name = "rtgi_di_res0";
export inline constexpr std::string_view kRtgiDiRes1Name = "rtgi_di_res1";
/** temporal 的输出（spatial 的输入）。与 `rtgi_di_res0/1` 分开是**避免读写同一张图**：
 *  同一条 pass 里读 cur、写 cur 会形成图上的同附件读写环（且 history 语义说不清）。 */
export inline constexpr std::string_view kRtgiDiTmpRes0Name = "rtgi_di_tmp_res0";
export inline constexpr std::string_view kRtgiDiTmpRes1Name = "rtgi_di_tmp_res1";
/** spatial 的输出（final shading 的输入；Stage 4b）。同样与输入分开，理由同上。 */
export inline constexpr std::string_view kRtgiDiSpatialRes0Name = "rtgi_di_spatial_res0";
export inline constexpr std::string_view kRtgiDiSpatialRes1Name = "rtgi_di_spatial_res1";
/** final 的**写回**（Stage 4c-2）：可见性/距离/年龄更新后的 reservoir。帧末 commit 的源 →
 *  `rtgi_di_hist_res0/1`（下一帧 temporal 读它，可见性因此跨帧携带）。与 spatial 分开是
 *  因为 final 要写回而不改写自己的输入。 */
export inline constexpr std::string_view kRtgiDiShadeRes0Name = "rtgi_di_shade_res0";
export inline constexpr std::string_view kRtgiDiShadeRes1Name = "rtgi_di_shade_res1";
/** 上一帧 reservoir（`history = true`，写者 = 帧末 `rtgi_di_commit_res*` blit）。 */
export inline constexpr std::string_view kRtgiDiHistRes0Name = "rtgi_di_hist_res0";
export inline constexpr std::string_view kRtgiDiHistRes1Name = "rtgi_di_hist_res1";
/** ReSTIR DI 的本帧表面历史（full-res RGBA16F，Stage 4c-1 契约）：
 *  surf0 = (P.xyz, valid)；surf1 = (N.xyz, viewDepth)。temporal 的重投影遮挡校验 + bias
 *  correction 的"上一帧面"求值原料。🔴 有效性只看 surf0.w。 */
export inline constexpr std::string_view kRtgiDiSurf0Name = "rtgi_di_surf0";
export inline constexpr std::string_view kRtgiDiSurf1Name = "rtgi_di_surf1";
/** 上一帧表面历史（`history = true`，写者 = 帧末 `rtgi_di_commit_surf*` blit）。 */
export inline constexpr std::string_view kRtgiDiSurfHist0Name = "rtgi_di_surf_hist0";
export inline constexpr std::string_view kRtgiDiSurfHist1Name = "rtgi_di_surf_hist1";
/** ReSTIR DI 的四条 pass 名 / compute 注册表 state 名（图序 = initial → temporal → spatial → final）。 */
export inline constexpr std::string_view kRtgiDiInitialPassName = "rtgi_di_initial";
export inline constexpr std::string_view kRtgiDiTemporalPassName = "rtgi_di_temporal";
export inline constexpr std::string_view kRtgiDiSpatialPassName = "rtgi_di_spatial";
export inline constexpr std::string_view kRtgiDiFinalPassName = "rtgi_di_final";

export inline constexpr std::string_view kRestirTemporalPassName = "restir_temporal";
/// 第 3 段新增的 compute pass / state 名（插在 temporal 与 resolve 之间）。
export inline constexpr std::string_view kRestirSpatialPassName = "restir_spatial";

/// reservoir 三张图的缩放：复用 `kRtgiSignalScale` —— 与它们替换的 trace 同档，
/// 且 à-trous 的输入 `rtgi_fixed` 就是信号网格，换档会连带改上采样的 downscale 口径。
/// 🔴 「同档」由**定义**保证（右边就是那个常量），所以这里不再抄一遍档位数值：本刀之前写的
///   `static_assert(kRestirScale == 0.5f)` 对定义是一句同义反复，它真正钉的是"出厂档位"，
///   而那件事归 `tests/test_restir_gi.cppm` 的两侧字面量对账管（改档时那里必须一起改，
///   否则红）。留一个数值 assert 在这里的效果 = 每次换档都要来删它。
export inline constexpr float kRestirScale = kRtgiSignalScale;
static_assert(isExactIntegerSignalTier(kRestirScale, kRtgiSignalDownscale),
	"restir 三张图与 rtgi_signal 共用同一个整数倍换算（档位非 1/N ⟹ 上面的派生会静默换档）");

// ── DDGI（docs/ddgi_plan.md §3/§4，M1-B）的附件 + pass 契约（单一真相源）──────────────────
//
// 与上面 `kRtgi*` 那族完全同列的消费方：装饰器 `decorateDdgiPasses`（图声明）、节点体
// `DdgiTrace`/`DdgiBlendIrradiance`/`DdgiBlendDistance`（启动期 ensure + 烘槽）、
// 执行器逐帧 `ensureOffscreenAttachments`（吃编译产物透传的位）。名字漂一处 =
// 「图说写 A、描述符指 B」那类静默错。
//
// 🔴 **尺寸不在这里**：五张图的 extent 由 `rtgi.grid`（AABB/res）经 `ddgi_volume.cppm` 的
// `makeDdgiVolumeDesc` 推出（出厂 16×8×16 ⟹ 射线数据 64×2048、辐照度 128×1024、距离 256×2048），
// 是**运行期配置**而不是编译期常量。装饰器与节点体都从同一个 `DdgiVolumeDesc` 现取
// （`ddgiRayDataTexels` / `irradianceAtlas` / `distanceAtlas`），所以尺寸不可能两处各算一份。
// 格式与缩放才是本族常量的职责（缩放不适用：DDGI 的图集与世界网格分辨率无关）。

/// 射线数据（trace 写、两条 blend 读）。🔴 为什么是图像而不是 `StructuredBuffer`：
/// 渲染图对图内 compute pass 的预检要求「至少写一张图」（`precheckComputeOutputs`），
/// 逐条理由与字节数不变的说明 → `ddgi_volume.cppm::ddgiRayDataTexels`。
/// 格式必须是 32 位浮点：miss 哨兵 1e27 与背面命中的负 hitT 都要装得下（fp16 上限 65504）。
export inline constexpr std::string_view kDdgiRayDataName = "ddgi_ray_data";
export inline constexpr std::string_view kDdgiRayDataFormat = "rgba32_sfloat";
/// 辐照度图集（blend_irradiance 写、light/transparent 采 binding 53）。RGBA16F **线性**
/// ——docs/ddgi_plan.md §1 差异表：不做 gamma(5) 编码（本仓直接存线性值），省掉两个补偿常数。
export inline constexpr std::string_view kDdgiIrradianceName = "ddgi_irradiance";
export inline constexpr std::string_view kDdgiIrradianceFormat = "rgba16_sfloat";
/// 距离图集（blend_distance 写、light/transparent 采 binding 54）。RG16F：R = mean、G = mean²，
/// **存原始矩**（不存 mean/2，本仓口径；采样侧也就不乘 2）。
export inline constexpr std::string_view kDdgiDistanceName = "ddgi_distance";
/// 🔴 `rg16_sfloat` 是本刀**新开**的格式，挂号三处逐条过：
///  ① `render_graph_formats` 词表（本名 → `vk::Format::eR16G16Sfloat`）；
///  ② `frame_capture` 的 `captureBpp`：走 default 分支 = 4B/像素，与 RG16F 实际字节数**相同**，
///     不需要新分支（那条规则的红线是「漏 1B 分支会把 staging 按 4B 算多」，这里不多不少）；
///  ③ 截图落盘的通道转换器：`/readback` 按名点到的附件才走它，本图不在默认名单里，
///     被显式点名时按 4B/通道的通用路径处理。
export inline constexpr std::string_view kDdgiDistanceFormat = "rg16_sfloat";
/// 两条历史附件（hysteresis 读上一帧）。为什么不用 UAV 自读、以及本机的
/// `GENERAL_READ` 实测读数 → `ddgi_blend_irradiance.comp.slang` 文件头那条 🔴。
/// 形态逐字照 `rtgi_hist`/`rtgi_hist2`：`history=true` + 不给 storage 档（写者是帧末 blit）。
export inline constexpr std::string_view kDdgiIrradianceHistName = "ddgi_irradiance_hist";
export inline constexpr std::string_view kDdgiDistanceHistName = "ddgi_distance_hist";
/// 三条 compute pass 的 pass/state 名（state 名 = `ComputeRegistry` 条目名，词表 =
/// `pass_vocabulary::kComputePassStates`）。
export inline constexpr std::string_view kDdgiTracePassName = "ddgi_trace";
export inline constexpr std::string_view kDdgiBlendIrradiancePassName = "ddgi_blend_irradiance";
export inline constexpr std::string_view kDdgiBlendDistancePassName = "ddgi_blend_distance";
/// 两条帧末提交 blit（irradiance→hist、distance→hist2）。blit 档无 state 名（同
/// `kRtgiCommitPassName` 那条），放图末的理由也逐字相同：本帧所有对图集的读都先于提交。
export inline constexpr std::string_view kDdgiCommitIrradiancePassName = "ddgi_commit_irradiance";
export inline constexpr std::string_view kDdgiCommitDistancePassName = "ddgi_commit_distance";
/// 门关（`gi_source = "sh9"`）时 binding 53/54 的 1×1 占位图名。恒绑定纪律与
/// `kRtgiDiffuseFullFallbackName` 同一条：SPV 恒声明 ⟹ mapping 恒要合法描述符，
/// 而门位 0 一次采样都不发（占位图不参与任何像素）。
export inline constexpr std::string_view kDdgiIrradianceFallbackName = "ddgi_irradiance_fallback";
export inline constexpr std::string_view kDdgiDistanceFallbackName = "ddgi_distance_fallback";

/** apply pass 名（**沿用 15.1 的 "ssr"**——消费者链 / 日志 / smoke 判据吃的名字零改动；
 *  批 2 起判据锚的是能力段附件名 ssr_applied 与 pass 名，不再是启动日志文案）与 state 名同源。 */
export inline constexpr std::string_view kSsrPassName = "ssr";
/** trace pass 的附件 / pass 名 / 格式 / 缩放（批 15.3 子步 B；缩放口径 → scaleRtExtent）。 */
export inline constexpr std::string_view kSsrTraceName = "ssr_trace";
export inline constexpr std::string_view kSsrTracePassName = "ssr_trace";
export inline constexpr std::string_view kSsrTraceFormat = "rgba16_sfloat";
export inline constexpr float kSsrTraceScale = 0.5f;

/**
 * 阴影深度图附件契约（单一真相源，Phase 11 批 11.2 基建）——shadow pass 写的
 * depthOffscreen RT。消费方 = decorateShadowPass（图声明）+ 执行器 RT 装配 +
 * 后续阴影采样侧（批 11.2 剩余部分）。
 */
export inline constexpr std::string_view kShadowMapName = "shadow_map";
export inline constexpr std::string_view kShadowMapFormat = "d32_sfloat";

/**
 * 阴影图**图集整幅**（边长）——固定不随级联数变，分块边长 = 整幅/列数。
 *
 * 定义在本模块（而非 scene_data）是为了让 render_graph 这个**纯意图模块**不拉 vk_resources（场景数据布局无需
 * 知道阴影图多大），也让它与 kShadowMapName / kShadowMapFormat 住成同一组契约。
 * 2048 = 单级时的整幅（= 最高分辨率）；加级联后每块变细（见 shadowAtlasColumns）。
 */
export inline constexpr uint32_t kShadowMapSize = 2048;
}  // namespace RGL
