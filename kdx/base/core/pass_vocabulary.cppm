module;
export module pass_vocabulary;

import kdxstd;

// 渲染图字符串词表（**叶子模块**）——2026-10-02 从 state_kit / render_graph /
// frame_draw_list 各处的字面量里抽出（`RgPassDesc::state` 与 `RgPassDesc::draws`
// 两个字符串字段的全部合法值）。⚠ compute pass 档第一刀起，`state` 字段多了一档
// **不进 StateKit 绑定**的独立词表 `kComputePassStates`（文件下半，分表理由写在那里）。
//
// ## 为什么抽成叶子模块
//
// 这两张词表原本散成五处：StateKit::stateFor 的 if 链、执行器校验里的
// `kKnownStates{6}` 字面量、render_graph 的 `kFullscreenPassStates`、
// frame_draw_list 的 isKnownDrawSource、两份 render_graph.lua 的头注释。**加一个
// 状态要改五处**，而这条债不是理论风险——批 11.3-1d 加 `izb_mask` 时只改了
// stateFor 一处，其余四处全部落后（执行器词表没写理由地不含它、单测状态表用例
// 少一名、两份 Lua 头注释与 AGENTS 的"九段"口径双双变谎言行），当时还在
// git:docs/archive/hfts_izb_plan.md 留了"落地时同步更新口径，勿忘"的实现期待办。
//
// 本模块是纯 constexpr 数据（名字 + 类别，**零 Vulkan 类型**），故可以住在
// kdxbase 并被四层任意方向的消费者拿到（同 gbuffer_contract 的先例）。
//
// ## 三条红线（改动本表前先读）
//
// 1. **各档校验不可并成一张扁平表**：执行器按 `pass.kind` 分区校验 state——
//    drawMesh 认 scope=meshPass、drawLight 认 scope=fullscreenPass、graphics 认
//    scope=graphicsPass。并集校验会让 `kind=drawLight, state="opaque"` 通过图校验，
//    而 drawLight 分支随后按 state 名去 registry 取预建全屏条目 → 放行 = 晚得多的
//    崩溃或静默不画。
// 2. **`internal` 档 = 不走图的模块私有状态**：下一批收口第 2 刀起 `izb_mask` 已进图
//    （kind=graphics，scope 改为 graphicsPass），本档当前**零条目**。它作为机制保留：
//    「这个状态名被模块直接 stateFor、不是图上 pass」的结论仍需要一处数据表达，
//    不是靠词表少一条来隐含。加回条目时两档图校验都不认它。
// 3. **本表与实现侧必须同名同数**：StateKit 用 `stateNamesCoverAll` 做
//    static_assert（加名字忘了实现 = 编译不过）。段名侧的"表 ↔ segmentSpan 的
//    if 链"无法编译期绑，由 tests/test_render_graph.cppm 钉住。

namespace Knodax {

/**
 * `pass.state` 状态名的归属类别——决定它被哪条图校验承认为合法（见文件头红线 1）。
 * `internal` 档的存在本身是结论不是兜底：它把"这个状态不走图"写进数据，
 * 而不是靠执行器词表少一条来隐含表达。
 */
export enum class RgStateScope : uint8_t {
	meshPass = 0,    ///< drawMesh pass 的合法 state（执行 FrameDrawList 段）
	fullscreenPass,  ///< drawLight pass 的合法 state（固定全屏条目，state 名 = 条目名）
	internal,        ///< 不走图：模块直接 stateFor（红线 2；当前零条目）
	graphicsPass,    ///< graphics pass 的合法 state（= GraphicsRegistry 条目名，动态状态仍走 StateKit）
};

/** pass.state 词表条目：状态名 + 归属类别。 */
export struct RgStateName {
	std::string_view name;
	RgStateScope scope = RgStateScope::internal;
};

/**
 * pass.state 全量状态名词表（**单一真相源**，22 条）——键集合 = StateKit::stateFor
 * 能解析的名字集合（static_assert 绑定）；按 scope 派生出图校验用的两个子集。
 *
 * 加一个状态 = 本表加一行 + StateKit 加成员与实现（漏实现编译不过）；
 * Lua 配置侧与文档不再各自抄名单（写错的启动报错会列出合法值）。
 * （"skybox" 条目已随 forward 绘制机制删除，2026-10-18 图变体收敛刀②.2。）
 */
export inline constexpr std::array<RgStateName, 22> kAllPassStates{{
	{"opaque", RgStateScope::meshPass},
	{"transparent", RgStateScope::meshPass},
	{"picking", RgStateScope::meshPass},       // 批 10.5：id pass 重放 opaque 段
	{"highlight", RgStateScope::meshPass},     // 批 10.7：高亮 pass 按 objectSlot 集合过滤重放
	{"shadow", RgStateScope::meshPass},        // 批 11.2：depth-only 阴影 pass
	{"light", RgStateScope::fullscreenPass},
	{"ao", RgStateScope::fullscreenPass},      // 批 11.4：SSAO 全屏终图
	{"rtao", RgStateScope::fullscreenPass},    // 2026-11-06：RTAO 通道（`ao` 的互斥替身，见 kRtaoState）
	{"gtao_upsample", RgStateScope::fullscreenPass},  // docs/ssgi_gtao_plan.md 阶段 2：GTAO 全分辨率联合双边上采样（`ao` 的另一条互斥替身，见 kGtaoUpsampleState）
	// docs/ssgi_gtao_plan.md 阶段 3（批 3A）：SSGI 全分辨率联合双边上采样 + 预乘加色合入
	// scene_hdr（`gi.ssgi` 的第二条 pass，见 kSsgiApplyState）。
	{"ssgi_apply", RgStateScope::fullscreenPass},
	// 2026-11-07 债-178：接触阴影（沿太阳方向的一条短 RT 射线，乘在**直接光**的阴影因子上）。
	// 与两条 AO 通道**不互斥**：三条各写一张附件、各乘一个光照项（分工表 → docs/rtgi_plan.md §4.3）。
	{"contact_shadow", RgStateScope::fullscreenPass},
	// 2026-11-21 前向点光硬阴影：只乘点光分支（contact_shadow 只乘定向光，两者互不覆盖）。
	{"point_shadow", RgStateScope::fullscreenPass},
	{"velocity", RgStateScope::fullscreenPass},  // 批 14.4：逐像素速度场（FSR 输入，与 ao 同形）
	// D 批（债-35 ②）：蒙皮速度 prepass（drawMesh 段重放，复用 scene depth 做 EQUAL 可见性测试，
	// 不写深度）——**不是** fullscreenPass：它按 objectSkin 过滤 draw、走 mesh 管线。
	{"velocity_skinned", RgStateScope::meshPass},
	{"taa", RgStateScope::fullscreenPass},      // 批 12.6：时域滤波全屏 pass（与 ao 同形）
	{"ao_apply", RgStateScope::fullscreenPass},  // 批 14.5：AO 施加点独立 pass（与 ao/taa 同形）
	{"ssr_trace", RgStateScope::fullscreenPass},  // 批 15.3B：SSR march 本体（半分辨率，与 ao/taa 同形）
	{"ssr", RgStateScope::fullscreenPass},  // 批 15.1：屏幕空间反射 pass（与 ao/taa 同形；deferred-only。15.3B 起 = apply）
	{"tonemap", RgStateScope::fullscreenPass},
	// 下一批收口第 2 刀：IZB mask 从图外硬编码录制收进图内 graphics pass（红线 2 的
	// `internal` 结论随之作废，别照抄旧说法）。动态状态仍由 StateKit 提供（保守光栅等）。
	{"izb_mask", RgStateScope::graphicsPass},
	// 下一批收口第 3 刀：点光 EVSSM 的 face 深度图集 pass（graphics 档，节点体自己开合
	// render pass 并逐面 tile 录制）。状态值与 "shadow" 同源（depth-only、双面、斜率偏置），
	// 由 StateKit 构造期拷贝；名字进本表是为了让执行器按 kind 校验 graphics pass 的 state。
	{"point_evssm_face", RgStateScope::graphicsPass},
	// VFX 粒子绘制（P2 图形侧）：graphics 档自定义节点（task+mesh 管线的先例 = shadow_meshlet）。
	// 状态值 = 测深开、不写深、开混合、不剔面（理由 → StateKit 构造器里 vfxDrawState 那一段）。
	{"vfx_draw", RgStateScope::graphicsPass},
}};

// 派生工具（非导出实现细节）。两点注意：
// · 模板参数不用 `std::size_t N`——kdxstd 不带 std::size_t（项目惯例 uint32_t 计数）；
// · 子集长度必须是**模板实参**（namesInScope<Scope>()）：数组长度要常量表达式，
//   函数形参不算（实测报 "non-type template argument is not a constant expression"）。
namespace detail {

/** 某类别的条目数（派生子集的长度）。 */
consteval uint32_t countScope(RgStateScope scope) {
	uint32_t n = 0;
	for (const auto& e : kAllPassStates)
		if (e.scope == scope)
			++n;
	return n;
}

/** 取某类别的状态名子集（顺序 = kAllPassStates 声明序）。 */
template <RgStateScope Scope>
consteval auto namesInScope() {
	std::array<std::string_view, countScope(Scope)> out{};
	for (uint32_t i = 0, j = 0; i < kAllPassStates.size(); ++i)
		if (kAllPassStates[i].scope == Scope)
			out[j++] = kAllPassStates[i].name;
	return out;
}

}  // namespace detail

/**
 * deferred 光照 pass 的 state 名（fullscreenPass 档里唯一带"图事实语义"的一个：
 * 「图里有没有 deferred 光照 pass」= 有没有 `drawLight` + 本名，见
 * render_graph::graphHasDeferredLight）。IZB / EVSSM / G-buffer 直读三类消费方判据
 * 都读它，故从字面量升为具名常量（比较侧用它，构造侧仍写字面量以便阅读）。
 */
export inline constexpr std::string_view kDeferredLightState = "light";

/**
 * tonemap pass 的 state 名（批 14.5）。与 `kDeferredLightState` 同因：FSR 的图外
 * sandwich 要认「这是不是 tonemap pass」，而它此前只以字面量存在于词表与各 Lua。
 * 比较侧用本常量，构造侧仍写字面量以便阅读。
 */
export inline constexpr std::string_view kTonemapState = "tonemap";

/// 水面 v0 的 compute state 名（= ComputeRegistry 条目名 = 图里 pass.state）。与
/// `kComputePassStates` 的 `"water"` 逐字同源；消费者 = planWater / WaterPass 注册点。
export inline constexpr std::string_view kWaterState = "water";

/// 可替换上采样节点（阶段 1 vendor `aa.fsr` 对照路径）的 compute state 名
/// （= ComputeRegistry 条目名 = 图里 pass.state = planUpscale 插入的 pass 名）。
/// 阶段 3 起默认 `aa.fsr` 走自家 8 pass（见下）；本条与 FsrPassBody 保留作对照。
export inline constexpr std::string_view kUpscaleState = "upscale";

/**
 * 阶段 3B-2a/3B-2b-1/3B-2b-2b dev-only 训练图特性的 6 条图内 compute state 名
 * （= ComputeRegistry 条目名 = pass.state = `training_*.comp.slang` stem）；只在
 * `upscale.train` 生效时在图里。
 */
export inline constexpr std::string_view kTrainingGtUploadState = "training_gt_upload";
/** @see kTrainingGtUploadState（loss 段：读 upscale_out + GT，写 dL 与块部分和） */
export inline constexpr std::string_view kTrainingLossState = "training_loss";
/** @see kTrainingGtUploadState（loss 段：固定顺序二段归约 → 标量/readout） */
export inline constexpr std::string_view kTrainingLossReduceState = "training_loss_reduce";
/** @see kTrainingGtUploadState（3B-2b-1 反向段：rcas adjoint，写全分辨率邻接与 dParams 块部分和） */
export inline constexpr std::string_view kTrainingRcasAdjointState = "training_rcas_adjoint";
/** @see kTrainingGtUploadState（3B-2b-2b/2c 反向段：pass7 adjoint replay，写 velocity 块部分和 + 低分辨率局部梯度） */
export inline constexpr std::string_view kTrainingAccumAdjointState = "training_accum_adjoint";
/** @see kTrainingGtUploadState（3B-2b-2c 反向段：pass7 低分辨率输入确定性 gather 转置） */
export inline constexpr std::string_view kTrainingAccumLrAdjointState = "training_accum_lr_adjoint";
/** @see kTrainingGtUploadState（3B-2b-2c 反向段：pass5 4 旋钮参数梯度重放） */
export inline constexpr std::string_view kTrainingReactivityAdjointState
	= "training_reactivity_adjoint";
/** @see kTrainingGtUploadState（3B-2b-2d 反向段：pass6 图内 adjoint，写 mask 邻接贡献） */
export inline constexpr std::string_view kTrainingInstabilityAdjointState
	= "training_instability_adjoint";
/** @see kTrainingGtUploadState（3B-2b-1/2b-2b/2c 反向段：固定顺序归约三块 partial → 梯度缓冲/镜像） */
export inline constexpr std::string_view kTrainingDparamsReduceState = "training_dparams_reduce";
/** @see kTrainingGtUploadState（阶段 4 切片 2：上一帧 GT 上传 buffer→training_prev_gt） */
export inline constexpr std::string_view kTrainingPrevGtUploadState = "training_prev_gt_upload";
/** @see kTrainingGtUploadState（阶段 4 切片 2：velocity 上传 buffer→training_velocity） */
export inline constexpr std::string_view kTrainingVelocityUploadState = "training_velocity_upload";
/** @see kTrainingGtUploadState（阶段 4 切片 2：时域梯度 dL/dout，消费 temporal_diff + N_valid） */
export inline constexpr std::string_view kTrainingTemporalDlossState = "training_temporal_dloss";
/** @see kTrainingGtUploadState（阶段 4 切片 3a：时间维 warp 转置定点累加缓冲清零） */
export inline constexpr std::string_view kTrainingTemporalPrevOutClearState
	= "training_temporal_prev_out_clear";
/** @see kTrainingGtUploadState（阶段 4 切片 3a：时间维 warp 转置 scatter，整数定点原子加） */
export inline constexpr std::string_view kTrainingTemporalPrevOutAdjointState
	= "training_temporal_prev_out_adjoint";
/** @see kTrainingGtUploadState（阶段 4 切片 3a：时间维 warp 转置定标输出 dL/d prev_out） */
export inline constexpr std::string_view kTrainingTemporalPrevOutFinalizeState
	= "training_temporal_prev_out_finalize";

/**
 * 自家上采样实现（阶段 3 `upscale.fsr_own`）8 个图内 compute pass 的 state 名
 * （= ComputeRegistry 条目名 = 图里 pass.state = 对应 `upscale_*.comp.slang` 的 stem）。
 *
 * 与黑盒 `kUpscaleState`（单节点实现）**分槽**：`upscale.fsr_own` 是图内多 pass 实现
 * （ownedPasses），8 条各自登记、不并成一条 state（「图里有 pass 而表里无条目 = 执行器
 * 构造期 throw 点名 state」这条核对按名查，并名就绕过了它；先例 = bloom 四枚 / à-trous
 * 三条）。顺序 = vendor 调度序（prepare_inputs → luma_pyramid → shading_change_pyramid →
 * shading_change → prepare_reactivity → luma_instability → accumulate_sharpen → rcas）。
 */
export inline constexpr std::string_view kUpscalePrepareInputsState = "upscale_prepare_inputs";
/** @see kUpscalePrepareInputsState（阶段 3 自家 pass 2/8：luma 金字塔） */
export inline constexpr std::string_view kUpscaleLumaPyramidState = "upscale_luma_pyramid";
/** @see kUpscalePrepareInputsState（阶段 3 自家 pass 3/8：明暗变化金字塔） */
export inline constexpr std::string_view kUpscaleShadingChangePyramidState
	= "upscale_shading_change_pyramid";
/** @see kUpscalePrepareInputsState（阶段 3 自家 pass 4/8：明暗变化聚合） */
export inline constexpr std::string_view kUpscaleShadingChangeState = "upscale_shading_change";
/** @see kUpscalePrepareInputsState（阶段 3 自家 pass 5/8：反应性/遮挡/新锁） */
export inline constexpr std::string_view kUpscalePrepareReactivityState
	= "upscale_prepare_reactivity";
/** @see kUpscalePrepareInputsState（阶段 3 自家 pass 6/8：亮度不稳定判据） */
export inline constexpr std::string_view kUpscaleLumaInstabilityState
	= "upscale_luma_instability";
/** @see kUpscalePrepareInputsState（阶段 3 自家 pass 7/8：时域累积 + 锐化时域项） */
export inline constexpr std::string_view kUpscaleAccumulateSharpenState
	= "upscale_accumulate_sharpen";
/** @see kUpscalePrepareInputsState（阶段 3 自家 pass 8/8：RCAS 锐化） */
export inline constexpr std::string_view kUpscaleRcasState = "upscale_rcas";

/// 标准透射颜色副本 pass 的 compute state 名（P2b，= ComputeRegistry 条目名 = 图里
/// pass.state = 契约常量 `kTransmissionCopyPassName` 同一字符串）。消费者 =
/// planMaterialTransmission / TransmissionCopyPass 注册点。
export inline constexpr std::string_view kTransmissionCopyState = "transmission_copy";

/// A3d-1 材质标定 debug 视图 compute pass 的 state 名（= ComputeRegistry 条目名 = 图里
/// pass.state = 契约常量 `kMaterialDebugPassName` 同一字符串）。消费者 =
/// planMaterialDebug / MaterialDebugPass 注册点。
export inline constexpr std::string_view kMaterialDebugState = "material_debug";

/// HDR bloom 后处理链的四条 compute state 名（P2-H3/G1，= ComputeRegistry 条目名 =
/// 图里 pass.state = planBloom 插入的 pass 名）。四枚各自登记（不并成一条 state 四条
/// pass）：与 kWaterState 同一条判据——「图里有 pass 而表里无条目」这条核对按名查，
/// 并名就绕过了它。消费者 = planBloom / BloomPass 注册点（bloom_pass.cppm）。
export inline constexpr std::string_view kBloomPrefilterState = "bloom_prefilter";
export inline constexpr std::string_view kBloomBlurHState = "bloom_blur_h";
export inline constexpr std::string_view kBloomBlurVState = "bloom_blur_v";
export inline constexpr std::string_view kBloomApplyState = "bloom_apply";

/**
 * VFX 两条图内 pass 的 state 名（P2 图形侧，docs/粒子特效_plan.md §5）。
 *
 * `kVfxSimState` = 粒子模拟 compute pass（`kComputePassStates` 档，ComputeRegistry 条目名）；
 * `kVfxDrawState` = 粒子绘制 graphics pass（`kAllPassStates` 的 graphicsPass 档，
 * GraphicsRegistry 条目名 + StateKit 动态状态名）。两枚各自与图里 pass.state 逐字同源：
 * 图里有 pass 而注册表/词表无条目 = 执行器构造期 throw 点名 state。
 *
 * `vfx_copy`（blit）没有 state：blit 档不查 state 词表（同 water_commit），它的 pass 名
 * 住 `render_graph:contracts` 的 `kVfxCopyPassName`。
 */
export inline constexpr std::string_view kVfxSimState = "vfx_sim";
/** @see kVfxSimState（粒子绘制 graphics pass） */
export inline constexpr std::string_view kVfxDrawState = "vfx_draw";

/**
 * EVSSM 矩链的 compute state 名（下一批渲染图收口第 1 刀，= ComputeRegistry 条目名 =
 * 图里 pass.state = planShadowEvssm 插入的 pass 名）。
 *
 * 同一字符串也是**图附件名**（`kEvssmMomentsAttachment`）：矩图是图属 offscreen RT
 * （多 mip + 自定义 usage/描述符），图声明规格、产布局链与 barrier；资源本体（RT 缓存
 * key）也用这同一个常量（`evssm_shadow` 的 `kEvssmMomentsName` 是它的别名）。两处共享
 * 一枚常量而不是各写一份字面量。
 */
export inline constexpr std::string_view kEvssmMomentsState = "evssm_moments";
/// EVSSM 矩图在图里的附件名（= `kEvssmMomentsState`；见上条注释）。
export inline constexpr std::string_view kEvssmMomentsAttachment = "evssm_moments";

/**
 * 共享 Hi-Z 深度金字塔 compute pass 的 state 名（批 1C，= ComputeRegistry 条目名 = 图里
 * pass.state = planHiZ 插入的 pass 名）。与 `kEvssmMomentsState` 同族：图拥有 pass 位置与
 * 多 mip 附件，节点体拥有 shader/push/dispatch 与模块自己的同步。
 */
export inline constexpr std::string_view kHiZState = "hi_z";

/**
 * 光栅直接光 Tiled 光源剔除 compute pass 的 state 名（《光栅直接光计划》阶段 1 批 1B-1，
 * = ComputeRegistry 条目名 = 图里 pass.state = planDiRaster 插入的 pass 名）。与
 * `kHiZState` 同族：图拥有 pass 位置与 `di_tile_lights` buffer 边，节点体拥有
 * shader/push/dispatch 与模块自己的同步。
 */
export inline constexpr std::string_view kDiTileCullState = "di_tile_cull";
/// EVSSM 矩链级数（含 mip0；= 探针口径 11.6c。消费端 maxMipLevel = 本值−1，scene data
/// shadowEvssm.w 由 render_list 从本常量导出——禁双源写死 7）。
export inline constexpr uint32_t kEvssmMipLevels = 8;

/**
 * 点光 EVSSM 的两枚图附件名（下一批渲染图收口第 3 刀）：深度图集是图属 depthOffscreen、
 * 矩图是图属多 mip offscreen（图声明规格/布局/barrier，模块启动期按同规格 ensure 拿槽）。
 *
 * 同一枚常量同时是 **RT 缓存 key**（`point_evssm_shadow` 的 `ensure` 用它）与图附件名：
 * 名字一旦分家，图边指 A 而缓存里是 B，没有任何机器判据会红。与 `kEvssmMomentsAttachment`
 * 同一条纪律，不写字面量。
 *
 * `point_evssm_depth` = D32 立方体面深度图集（face graphics pass 写、矩链 compute 读）；
 * `point_evssm_moments` = RGBA16F 多 mip 矩图（矩链写、point_shadow/rtgi_di_final 采）。
 */
export inline constexpr std::string_view kPointEvssmDepthAttachment = "point_evssm_depth";
/** @see kPointEvssmDepthAttachment（点光矩图） */
export inline constexpr std::string_view kPointEvssmMomentsAttachment = "point_evssm_moments";

/**
 * 点光 EVSSM 两条图内 pass 的 state 名（下一批收口第 3 刀）。
 *
 * `kPointEvssmFaceState` = face 深度图集的 graphics pass（`GraphicsRegistry` 条目名，
 * 同时是 StateKit 状态名）；`kPointEvssmMomentsState` = 矩链的 compute pass
 * （`ComputeRegistry` 条目名，与附件名同字符串，同 `kEvssmMomentsState` 的先例）。
 */
export inline constexpr std::string_view kPointEvssmFaceState = "point_evssm_face";
/** @see kPointEvssmFaceState（矩链 compute pass） */
export inline constexpr std::string_view kPointEvssmMomentsState = "point_evssm_moments";

/**
 * IZB create/prime 计算段的 state 名（下一批渲染图收口第 2 刀，= `ComputeRegistry` 条目名 =
 * 图里 pass.state = planShadowIzb 插入的 compute pass 名）。与 `kEvssmMomentsState` 同族：
 * 图拥有 pass 位置与 head/nodes 附件，节点体拥有 shader/push/dispatch 与模块自己的同步。
 */
export inline constexpr std::string_view kIzbCreateState = "izb_create";

/**
 * IZB mask graphics pass 的 state 名（下一批渲染图收口第 2 刀，= `GraphicsRegistry` 条目名 =
 * 图里 pass.state）。它同时是 StateKit 状态名（保守光栅/无深度等动态状态），所以它住在
 * `kAllPassStates` 的 graphicsPass 档而不是 compute 那种独立表里。
 */
export inline constexpr std::string_view kIzbMaskState = "izb_mask";

/**
 * IZB 三枚 buffer 附件名（下一批收口第 2 刀；与 `kMeshletCullItemsAttachment` 同一条理由：
 * 特性目录（kdxscene）、plan（kdxscene）与模块注册（kdxframe/kdxgfx）三方都要吃这些名字，
 * 而目录不能 import kdxgfx ⟹ 名字住本叶子模块。`izb_shadow` 原样再导出给尺寸公式的消费者。
 * `kIzbMaskAttachment` 与 `kIzbMaskState` 刻意同字符串：一个是图附件名、一个是 pass.state
 * （注册表条目名），职责不同但拼写必须同源。
 */
export inline constexpr std::string_view kIzbHeadAttachment = "izb_head";
/** @see kIzbHeadAttachment（nodes 链节点 buffer） */
export inline constexpr std::string_view kIzbNodesAttachment = "izb_nodes";
/** @see kIzbHeadAttachment（mask 位图 buffer） */
export inline constexpr std::string_view kIzbMaskAttachment = "izb_mask";

/**
 * AO pass 的 state 名（base 图里的锚点；RTAO / GTAO 两档都替换它）。与 `kDeferredLightState` /
 * `kTonemapState` 同因升为具名常量：
 * 比较侧（`planRtao` 认「哪条 pass 是 AO」的锚点、selfCheck）要用它，而构造侧
 * （`render_graph_builtin` 的 aoPass）仍写字面量以便阅读。
 * ⚠ 它同时是 ShaderRegistry 的固定全屏**条目名**的来源：`ao.rtao` plan 会把
 * pass 的 name 与 state 一起改成 `kRtaoState`，本名字就不再出现在图上（附件名仍是 `kAoName`，
 * 那个不随通道变）。「砍旧退化链」后 AO 是单生产者槽（`ao.rtao` / `ao.gtao`），`kAoState`
 * 只作为两档 plan 的锚点。
 */
export inline constexpr std::string_view kAoState = "ao";

/**
 * RTAO 通道的 state 名（2026-11-06 引入；AO 单生产者槽的 ray 档）。
 *
 * ## 为什么是一枚**独立的 state**，而不是「`ao` pass 换烘一份 SPV」
 * 上一刀（`b7249fa`）就是后者，实测出债-184：两条通道的**施加点本来就不同**（SSAO 乘 IBL
 * 漫反射、RTAO 乘 GI 间接漫反射），共用一枚 pass 身份 ⟹ 装配层看不出"现在跑的是哪条"，
 * 而配置面（`ao.in_lighting` × `rtao.enabled`）能写出四种组合、其中两种是静默无效的。
 * 一枚枚举 + 一枚 state 之后：pass 身份、管线条目、SPV、施加点四者**同生同死**，
 * 「哪条通道在跑」在执行器查条目的那一步就写死了（查不到 = 构造期 throw 点名 state）。
 *
 * ## 为什么出口附件名**不变**（仍是 `kAoName` = "ao"）
 * `/readback` 名单、taa / ao_apply 装饰、tonemap 与 light 的输入都按附件名静态绑定，而同一
 * 时刻只有一条 AO 通道在跑 ⟹ 换附件名只增加一层间接（还要四处同步改装饰器），换不来任何性质。
 *
 * 与 `kAoState` 同因升为具名常量：比较侧 = `planRtao` 与单测，构造侧 = 它那条
 * `replacePassIdentity` op 写入的两格（name/state）。
 */
export inline constexpr std::string_view kRtaoState = "rtao";

/**
 * GTAO 两枚 state 名（docs/ssgi_gtao_plan.md 阶段 2）：`kGtaoTraceState` = 半分辨率 compute pass
 * （`kComputePassStates` 档 = ComputeRegistry 条目名）；`kGtaoUpsampleState` = 全分辨率全屏
 * pass（`kAllPassStates` 的 fullscreenPass 档 = ShaderRegistry 固定全屏条目名）。两者与
 * `ao.rtao` 互斥（`ao` 单生产者槽：同一时刻只有一条 AO 通道在图上，出口附件名仍是 `kAoName`）。
 */
export inline constexpr std::string_view kGtaoTraceState = "gtao_trace";
/** @see kGtaoTraceState（全分辨率联合双边上采样全屏 pass） */
export inline constexpr std::string_view kGtaoUpsampleState = "gtao_upsample";

/**
 * SSGI 两枚 state 名（docs/ssgi_gtao_plan.md 阶段 3，批 3A）：`kSsgiTraceState` = 半分辨率
 * compute pass（`kComputePassStates` 档 = ComputeRegistry 条目名）；`kSsgiApplyState` =
 * 全分辨率全屏 pass（`kAllPassStates` 的 fullscreenPass 档 = ShaderRegistry 固定全屏条目名，
 * 预乘加色合入 `scene_hdr`）。
 */
export inline constexpr std::string_view kSsgiTraceState = "ssgi_trace";
/** @see kSsgiTraceState（全分辨率联合双边上采样 + 预乘加色 apply 全屏 pass） */
export inline constexpr std::string_view kSsgiApplyState = "ssgi_apply";
/** SSGI 阶段 4（批 4B）：`kSsgiTemporalState` = 时域重投影/累积 compute pass，
 *  `kSsgiSpatialState` = à-trous 联合双边空间滤波 compute pass（均属 `kComputePassStates`）。 */
export inline constexpr std::string_view kSsgiTemporalState = "ssgi_temporal";
/** @see kSsgiTemporalState（空间滤波 compute pass） */
export inline constexpr std::string_view kSsgiSpatialState = "ssgi_spatial";

/**
 * 接触阴影 pass 的 state 名（2026-11-07 债-178）。与 `kAoState` / `kRtaoState` 同因升为具名常量：
 * 比较侧 = `planContactShadowSs` / `planContactShadowRt`（它们锚的是 `kDeferredLightState`，
 * 本名字出现在它们插入的那条 pass 上）与单测，构造侧 = 两枚 plan 写入的 name/state 两格。
 * ⚠ 它同时是 ShaderRegistry 的固定全屏**条目名**（词表注释：state 名 = 条目名）。
 * 🔴 **它不是第三条 AO 通道**：`ao`/`rtao` 写同一张 `ao` 附件、乘 IBL 漫反射或 GI，本条写自己的
 * `contact_shadow` 附件、乘**直接光**。三条同时在场是合法形态（施加点不同项，不双施）。
 */
export inline constexpr std::string_view kContactShadowState = "contact_shadow";

/**
 * 逐簇视锥剔除 compute pass 的 state 名（S4b-3b，纳图）。它同时是 `ComputeRegistry` 的条目名
 * （compute 档词表 `kComputePassStates`）与 meshlet cull 特性 id / pass 名——三处同名是`验证`
 * 「图里有 pass ↔ 注册表里有节点体」这条核对成立的前提，不写字面量。
 * ⚠ 与 `kWorkMeshletCull`（图外工作申报名）**刻意同字符串但不同职责**：后者已从图外申报面退役，
 * 仅作历史名字常量留在 `offgraph_contract`（S4b-3b）；本常量是图内 compute state。
 */
export inline constexpr std::string_view kMeshletCullState = "meshlet_cull";

/**
 * meshlet cull 的两张 buffer 在 `render_graph` 按名注册表里的附件名（S4b-3b，单一真相源）。
 *
 * 住在本叶子模块而不是 `meshlet_cull_service`：特性目录（`render_graph_features`）/ 计划分区
 * / 服务本体（kdxscene）三方都要吃这两个名字，而服务 import 设备层会让目录那侧跟着吃设备依赖。
 * 名字漂一处的失效形态 = 「图说写 A、描述符指 B」那类静默错（同 `render_graph:contracts` 的
 * 常量纪律），所以只在此处定义一次，服务侧 `export using` 原样再导出给旧消费者。
 */
export inline constexpr std::string_view kMeshletCullItemsAttachment = "meshletCullItems";
/** @see kMeshletCullItemsAttachment（逐簇可见标志 buffer 的注册名） */
export inline constexpr std::string_view kMeshletVisibleFlagsAttachment = "meshletVisibleFlags";

/**
 * 前向点光硬阴影 pass 的 state 名（2026-11-21）。与 `kContactShadowState` 同因升为具名常量：
 * 比较侧 = `planPointShadowRt`（它写这条 pass 的 name/state）与单测，构造侧 = 那枚 plan 写入的
 * 那两格。⚠ 它同时是 ShaderRegistry 的固定全屏**条目名**（词表注释：state 名 = 条目名）。
 * 🔴 **不乘定向光**（与 contact_shadow 那条互补）：施加点 = `pbr.slang::shadeLights` 的点光分支。
 */
export inline constexpr std::string_view kPointShadowState = "point_shadow";

/**
 * drawMesh pass 的合法 state 子集（派生自 kAllPassStates，scope = meshPass）——
 * 执行器 validateRenderGraphForExecutor 校验 drawMesh pass 的 state 用本表。
 */
export inline constexpr auto kMeshPassStates = detail::namesInScope<RgStateScope::meshPass>();

/**
 * drawLight pass 的合法 state 子集（派生自 kAllPassStates，scope = fullscreenPass）。
 * state 名同时是 ShaderRegistry 固定全屏条目名（"light" = deferred 逐灯 GGX，
 * "ao" = 屏幕空间环境光遮蔽，"tonemap" = HDR→LDR ACES）——执行器构造期按名取条目。
 */
export inline constexpr auto kFullscreenPassStates =
	detail::namesInScope<RgStateScope::fullscreenPass>();

/**
 * graphics pass（自定义图形节点）的合法 state 子集（派生自 kAllPassStates，scope =
 * graphicsPass）——执行器 validateRenderGraphForExecutor 校验 graphics pass 的 state 用本表；
 * 同一批名字也是 `GraphicsRegistry` 的条目名（图里有 pass ⟺ 注册表里必须有节点体）。
 */
export inline constexpr auto kGraphicsPassStates = detail::namesInScope<RgStateScope::graphicsPass>();

/**
 * 状态名是否被 StateKit 承认（全量集合，含 `internal` 档）——
 * = StateKit::stateFor 的键集合，**不是**图校验用的判据（图校验按档判）。
 * @param name pass.state 字符串
 * @return true = 词表内
 */
export constexpr bool isKnownStateName(std::string_view name) {
	for (const auto& e : kAllPassStates)
		if (e.name == name)
			return true;
	return false;
}

/**
 * drawMesh pass 的 state 合法性判据（scope = meshPass 档成员）。
 * @param name pass.state 字符串
 * @return true = 可作为 drawMesh pass 的状态名
 */
export constexpr bool isMeshPassState(std::string_view name) {
	for (const auto n : kMeshPassStates)
		if (n == name)
			return true;
	return false;
}

/**
 * drawLight pass 的 state 合法性判据（scope = fullscreenPass 档成员）。
 * @param name pass.state 字符串
 * @return true = 可作为 drawLight pass 的状态名（同时是 registry 固定条目名）
 */
export constexpr bool isFullscreenPassState(std::string_view name) {
	for (const auto n : kFullscreenPassStates)
		if (n == name)
			return true;
	return false;
}

/**
 * graphics pass 的 state 合法性判据（scope = graphicsPass 档成员）。
 * @param name pass.state 字符串
 * @return true = 可作为 graphics pass 的状态名（同时是 GraphicsRegistry 条目名）
 */
export constexpr bool isGraphicsPassState(std::string_view name) {
	for (const auto n : kGraphicsPassStates)
		if (n == name)
			return true;
	return false;
}

// ── compute pass 的 state 词表（渲染图 compute pass 档第一刀）─────────────────────────
//
// 🔴 **刻意不并进 kAllPassStates**：那张表被 StateKit 的 `stateNamesCoverAll` static_assert
// 绑成「词表 ↔ 实现侧同名同数」（文件头红线 3）——compute state 进去就逼着给 compute 造
// 一堆**无用的图形动态状态**（blend/深度开关对一条 dispatch 毫无意义）。compute 没有图形
// 动态状态，它的 state 名**不是** RenderState 名，而是 **ComputeRegistry 的条目名**
// （compute_registry.cppm）——两张表语义不同轴，合并才是错。
//
// `rtgi_atrous0/1/2` = 去噪第一刀（§6 刀 5 后半）的**三轮 à-trous 空间滤波**：一份 SPV、三条
// pass、三个注册表条目（step 1/2/4 与输入输出接线住在节点体的 round 参数里，不占 state 名）。
// 三条各自登记的理由 = 「图里有 pass 而表里无条目 = 执行器构造期 throw 点名 state」这条核对
// 按名查——并成一条 state 三条 pass 就绕过了它（重名 add 也会被拒，两条判据都靠"名 = pass"）。
//
// `rtgi_upsample` = 全分辨率联合双边上采样（§6 刀 7）：一条 pass 一个条目，消费者 binding 52
// 从本刀起指它写的 `rtgi_diffuse_full`。登记理由同上（按名查、缺条目 = 构造期 throw）。
//
// ── ReSTIR GI 生产段（门 `rtgi.realtime`）──
// `restir_init` / `restir_resolve` = 生产段的初始采样与 final shading：前者建初始 reservoir（K=4 候选 → Make/Combine/Finalize），后者做
// final shading 写既有的 fixed/fixed2。登记理由与上面逐字相同（按名查、缺条目 = 执行器构造期
// throw 点名 state）；同样**只在门开时**才在图里，门关时这两个名字不被任何人查。
// 🔴 两条各自登记（不并成一条 state）：与 à-trous 那三条同一条判据——「图里有 pass 而表里无
// 条目」这条核对按名查，两条 pass 共用一个名就绕过了它。
//
// ── ReSTIR GI 第 2 / 3 段（同一扇门 `rtgi.realtime`）各加一条 ──
// `restir_spatial` = 生产段第 3 段那条（同帧空间重采样：3×3 邻居 → 表面匹配 →
// Jacobian → target 现算 → Combine → basic bias correction）。它**没有跨帧状态**，
// 所以不新增 commit blit；也正因如此，它的存在与否不改变"历史从 temporal 提交"那条契约。
// `restir_temporal` = 生产段的第二条（标准 temporal resampling：重投影 → 圆盘候选表面匹配
// → Jacobian → target PDF 重加权 → 可见性 → Combine → basic bias correction）。登记理由逐字同
// 上面那两条；它同样**只在门开时**才在图里。
// ── denoise 形状去噪尾（门 `rtgi.denoise_shape`，蕴含 `rtgi.realtime`）三条 ──
// `rtgi_denoise_pack` = 三轮 à-trous **之前**那条入口 pass：读 `rtgi_fixed` + 三张全分辨率
// G-buffer，写**四张**半分辨率图（radiance / guides0 / guides1 / motion）。
// `rtgi_denoise_temporal`（第二刀新增）= 紧跟 pack 那条**时域累积**：读 pack 的四张 + `rtgi_denoise_hist`，
// 写 `rtgi_denoise_accum`（à-trous 的 `g_m1` 从本刀起读它）。它是本尾**唯一**有跨帧状态的一环，
// 帧末那条 `rtgi_denoise_commit` 是 **blit** 档，不进本表（逐字同 taa_commit）。
// `rtgi_denoise_unpack` = atrous2 之后把 rtgi_diffuse 逐字节抄成 rtgi_denoise_diffuse 的**出口** pass。
// 登记理由与上面 rtgi 那族逐字相同（按名查、缺条目 = 执行器构造期 throw 点名 state）；同样
// **只在门开时**才在图里，门关时这三个名字不被任何人查。
// 🔴 三条各自登记（不并成一条 state）：与 à-trous 那三条同一条判据。
// ⚠ 「恒等」今天只对 **unpack** 与 **pack 的 radiance .rgb** 成立（第一刀的验收判据是"不接滤波
// 时逐位不变"）；temporal 有跨帧状态，门开的画面与门关**不**逐位相同，它的判据是统计读数。
// 而「恒等」说的从来都是**数值**、不是"这条 pass 可以省"——它承载的是外部参考去噪的输入/输出**形状**，
// 语义单一来源 = `shaders/rtgi_denoise_shape.slang`；仓内没有厂商去噪 SDK，别把这三条读成"已接厂商去噪器"。
// ── ReSTIR DI Stage 4b（门 `rtgi.di`）四条 ──
// `rtgi_di_initial` = DI 的 initial sampling（读 G-buffer + TLAS + DI 灯 buffer，写 finalized
// reservoir + 本帧表面历史）；`rtgi_di_temporal` = 标准时域复用（读本帧/上一帧 reservoir +
// 上一帧表面历史，写 tmp）；`rtgi_di_spatial` = 同帧 1 邻居空间复用（读 tmp + 邻居的表面/
// 材质，写 spatial）；`rtgi_di_final` = 从 spatial reservoir 重建直出 + 一根 final visibility。
// 登记理由与上面逐字相同（按名查、缺条目 = 执行器构造期 throw）；只在门开时在图里，门关时
// 这四个名字不被任何人查。
// ── 逐簇视锥剔除（门 `meshlet.cull`，S4b-3b 纳图）一条 ──
// `meshlet_cull` 是**图首** buffer-only compute pass（dispatch=bodyOwned，组数由节点体按 nItems
// 决定）。登记理由与 RTGI 那族逐字相同：图里有 pass 而表里无条目 = 执行器构造期 throw 点名
// state；它只在 meshlet.cull 开且剔除服务有项时在图里，门关时这个名字不被任何人查。
// ── 水面 v0（门 `water.enabled`，用户 2026-12-09 拍板）一条 ──
// `water` = 屏幕空间 compute 水（读 scene_hdr + depth，写 water_out storage image）。登记理由与
// 上面逐字相同：图里有 pass 而表里无条目 = 执行器构造期 throw 点名 state；门关时这个名字不被
// 任何人查（水特性不进生效集 = 图里没有这条 pass）。
// ── 标准透射（P2b，特性 `material.transmission`，场景有 transmission>0 自动激活）一条 ──
// `transmission_copy` = 透明段之前的背景色副本（读 scene_hdr，写 transmission_color storage
// image）。登记理由同上；没有透射材质的场景里特性不生效 = 图里没有这条 pass。
// ── HDR bloom 后处理链（门 `bloom.enabled`，P2-H3/G1）四条 ──
// `bloom_prefilter` / `bloom_blur_h` / `bloom_blur_v` / `bloom_apply` = tonemap 前的 HDR 辉光链
// （prefilter 读 tonemap 当前色输入写 1/4 分辨率图 → 横/纵 Gaussian → apply 上采样加回并写全分辨率
// bloom_out）。登记理由与上面逐字相同：图里有 pass 而表里无条目 = 执行器构造期 throw 点名 state；
// 门关时这四个名字不被任何人查（bloom 特性不进生效集 = 图里没有这些 pass）。
// `evssm_moments` = 方向光 EVSSM 矩链的图内 compute pass（下一批收口第 1 刀），登记理由同上；
// 它只在 shadow.evssm 生效时在图里。
// `izb_create` = IZB 的 create/prime 段（下一批收口第 2 刀；mask 是 graphics 档，不在本表）。
// `point_evssm_moments` = 点光 EVSSM 矩链（下一批收口第 3 刀），只在 point_shadows 为
// evssm/hybrid 时在图里；face pass 是 graphics 档（`kPointEvssmFaceState`），不在本表。
// `vfx_sim` = VFX 粒子模拟（P2 图形侧，门 `vfx.enabled`）：图内 buffer-only compute pass，
// dispatch = bodyOwned（组数由节点体按活动实例定）。登记理由同上；门关时这个名字不被任何人查。
// `hi_z` = 共享 Hi-Z 深度金字塔的图内 compute pass（批 1C），登记理由同上；只在
// `hi_z` 特性生效时在图里，门关时这个名字不被任何人查。
// `gtao_trace` = GTAO 的半分辨率 trace compute pass（docs/ssgi_gtao_plan.md 阶段 2），只在
// `ao.gtao` 生效时在图里；登记理由同上（图里有 pass 而表里无条目 = 执行器构造期 throw）。
// `ssgi_trace` = SSGI 的半分辨率 trace compute pass（docs/ssgi_gtao_plan.md 阶段 3），只在
// `gi.ssgi` 生效时在图里；登记理由同上。
// `di_tile_cull` = 光栅直接光 Tiled 光源剔除 compute pass（docs/raster_di_plan.md 阶段 1
// 批 1B-1），只在 `di.raster` 生效时在图里；登记理由同上（图里有 pass 而表里无条目 =
// 执行器构造期 throw 点名 state）。
// 阶段 3 小步 C 加 `upscale_*` 八条 = 自家上采样（`upscale.fsr_own`）的 8 个图内 pass。
// 与黑盒 `upscale` 分名并存（两实现互斥，各自单测；不并成一条名 = 上面按名核对的同一理由）；
// 8 条逐条登记（bloom 四枚 / à-trous 三条同一条判据）。
export inline constexpr std::array<std::string_view, 57> kComputePassStates{{
	"rtgi_atrous0", "rtgi_atrous1", "rtgi_atrous2", "rtgi_upsample",
	"restir_init", "restir_temporal", "restir_spatial", "restir_resolve",
	"rtgi_denoise_pack", "rtgi_denoise_temporal", "rtgi_denoise_unpack",
	"rtgi_di_initial", "rtgi_di_temporal",
	"rtgi_di_spatial", "rtgi_di_final", "meshlet_cull", "water", "transmission_copy",
	"material_debug",
	"bloom_prefilter", "bloom_blur_h", "bloom_blur_v", "bloom_apply", "evssm_moments",
	"izb_create", "point_evssm_moments", "vfx_sim", "hi_z", "gtao_trace", "ssgi_trace",
	"di_tile_cull", "ssgi_temporal", "ssgi_spatial", "upscale",
	"upscale_prepare_inputs", "upscale_luma_pyramid", "upscale_shading_change_pyramid",
	"upscale_shading_change", "upscale_prepare_reactivity", "upscale_luma_instability",
	"upscale_accumulate_sharpen", "upscale_rcas",
	"training_gt_upload", "training_loss", "training_loss_reduce",
	"training_rcas_adjoint", "training_accum_adjoint", "training_accum_lr_adjoint",
	"training_instability_adjoint", "training_reactivity_adjoint",
	"training_dparams_reduce", "training_prev_gt_upload", "training_velocity_upload",
	"training_temporal_dloss", "training_temporal_prev_out_clear",
	"training_temporal_prev_out_adjoint", "training_temporal_prev_out_finalize"}};

/**
 * compute pass 的 state 合法性判据（scope = compute 档成员；与 mesh/fullscreen 两档**分表**，
 * 理由见上方注释块）。
 * @param name pass.state 字符串
 * @return true = 可作为 compute pass 的状态名（同时是 ComputeRegistry 条目名）
 */
export constexpr bool isComputePassState(std::string_view name) {
	for (const auto n : kComputePassStates)
		if (n == name)
			return true;
	return false;
}

// 具名常量与词表的绑定（改名时**编译不过**，而不是留下一个恒 false 的静默死判据）。
static_assert(isKnownStateName(kDeferredLightState)
		&& isFullscreenPassState(kDeferredLightState),
	"kDeferredLightState 必须是 kAllPassStates 里的 fullscreenPass 档状态名");
static_assert(isKnownStateName(kTonemapState) && isFullscreenPassState(kTonemapState),
	"kTonemapState 必须是 kAllPassStates 里的 fullscreenPass 档状态名");
// 两条 AO 通道的 state 名同样绑进词表（改名 = 编译不过；`kAoState` 此前只被比较侧吃，
// 没有这条绑定就允许「常量还在、词表里已经没这个名字」的静默死判据）。
static_assert(isKnownStateName(kAoState) && isFullscreenPassState(kAoState),
	"kAoState 必须是 kAllPassStates 里的 fullscreenPass 档状态名");
static_assert(isKnownStateName(kRtaoState) && isFullscreenPassState(kRtaoState),
	"kRtaoState 必须是 kAllPassStates 里的 fullscreenPass 档状态名");
static_assert(isKnownStateName(kGtaoUpsampleState) && isFullscreenPassState(kGtaoUpsampleState),
	"kGtaoUpsampleState 必须是 kAllPassStates 里的 fullscreenPass 档状态名");
static_assert(isComputePassState(kGtaoTraceState),
	"kGtaoTraceState 必须在 kComputePassStates 里（compute 档 state = ComputeRegistry 条目名）");
static_assert(isKnownStateName(kSsgiApplyState) && isFullscreenPassState(kSsgiApplyState),
	"kSsgiApplyState 必须是 kAllPassStates 里的 fullscreenPass 档状态名");
static_assert(isComputePassState(kSsgiTraceState),
	"kSsgiTraceState 必须在 kComputePassStates 里（compute 档 state = ComputeRegistry 条目名）");
static_assert(isComputePassState(kSsgiTemporalState) && isComputePassState(kSsgiSpatialState),
	"kSsgiTemporalState / kSsgiSpatialState 必须在 kComputePassStates 里（compute 档 state = ComputeRegistry 条目名）");
static_assert(isComputePassState(kDiTileCullState),
	"kDiTileCullState 必须在 kComputePassStates 里（compute 档 state = ComputeRegistry 条目名）");
// 接触阴影同一条绑定（债-178）：改名 = 编译不过，而不是留下恒假的死判据。
static_assert(isKnownStateName(kContactShadowState)
		&& isFullscreenPassState(kContactShadowState),
	"kContactShadowState 必须是 kAllPassStates 里的 fullscreenPass 档状态名");
// 前向点光硬阴影同一条绑定：改名 = 编译不过，而不是留下恒假的死判据。
// meshlet_cull 走 compute 档（不是 StateKit 那一档，理由见 kComputePassStates 头注释）。绑定
// 同名常量与词表：改名或删表条目 = 编译不过，而不是留下一个恒假的静默死判据。
static_assert(isComputePassState(kMeshletCullState),
	"kMeshletCullState 必须在 kComputePassStates 里（compute 档 state = ComputeRegistry 条目名）");
static_assert(isComputePassState(kTransmissionCopyState),
	"kTransmissionCopyState 必须在 kComputePassStates 里（compute 档 state = ComputeRegistry 条目名）");
static_assert(isComputePassState(kMaterialDebugState),
	"kMaterialDebugState 必须在 kComputePassStates 里（compute 档 state = ComputeRegistry 条目名）");
static_assert(isComputePassState(kBloomPrefilterState) && isComputePassState(kBloomBlurHState)
		&& isComputePassState(kBloomBlurVState) && isComputePassState(kBloomApplyState),
	"四条 bloom state 必须在 kComputePassStates 里（compute 档 state = ComputeRegistry 条目名）");
static_assert(isComputePassState(kEvssmMomentsState),
	"kEvssmMomentsState 必须在 kComputePassStates 里（compute 档 state = ComputeRegistry 条目名）");
static_assert(isComputePassState(kIzbCreateState),
	"kIzbCreateState 必须在 kComputePassStates 里（compute 档 state = ComputeRegistry 条目名）");
static_assert(isKnownStateName(kIzbMaskState) && isGraphicsPassState(kIzbMaskState),
	"kIzbMaskState 必须是 kAllPassStates 里的 graphicsPass 档状态名（动态状态仍走 StateKit）");
static_assert(isComputePassState(kPointEvssmMomentsState),
	"kPointEvssmMomentsState 必须在 kComputePassStates 里（compute 档 state = ComputeRegistry 条目名）");
static_assert(isKnownStateName(kPointEvssmFaceState) && isGraphicsPassState(kPointEvssmFaceState),
	"kPointEvssmFaceState 必须是 kAllPassStates 里的 graphicsPass 档状态名（动态状态仍走 StateKit）");
static_assert(isKnownStateName(kPointShadowState) && isFullscreenPassState(kPointShadowState),
	"kPointShadowState 必须是 kAllPassStates 里的 fullscreenPass 档状态名");
static_assert(isComputePassState(kVfxSimState),
	"kVfxSimState 必须在 kComputePassStates 里（compute 档 state = ComputeRegistry 条目名）");
static_assert(isComputePassState(kHiZState),
	"kHiZState 必须在 kComputePassStates 里（compute 档 state = ComputeRegistry 条目名）");
static_assert(isComputePassState(kUpscaleState),
	"kUpscaleState 必须在 kComputePassStates 里（compute 档 state = ComputeRegistry 条目名）");
static_assert(isComputePassState(kUpscalePrepareInputsState)
		&& isComputePassState(kUpscaleLumaPyramidState)
		&& isComputePassState(kUpscaleShadingChangePyramidState)
		&& isComputePassState(kUpscaleShadingChangeState)
		&& isComputePassState(kUpscalePrepareReactivityState)
		&& isComputePassState(kUpscaleLumaInstabilityState)
		&& isComputePassState(kUpscaleAccumulateSharpenState)
		&& isComputePassState(kUpscaleRcasState),
	"阶段 3 自家上采样 8 条 state 必须在 kComputePassStates 里（compute 档 state = "
	"ComputeRegistry 条目名；条目名与 upscale_*.comp.slang stem 同源）");
static_assert(isKnownStateName(kVfxDrawState) && isGraphicsPassState(kVfxDrawState),
	"kVfxDrawState 必须是 kAllPassStates 里的 graphicsPass 档状态名（动态状态仍走 StateKit）");
static_assert(isComputePassState(kTrainingGtUploadState)
		&& isComputePassState(kTrainingLossState)
		&& isComputePassState(kTrainingLossReduceState)
		&& isComputePassState(kTrainingRcasAdjointState)
		&& isComputePassState(kTrainingAccumAdjointState)
		&& isComputePassState(kTrainingAccumLrAdjointState)
		&& isComputePassState(kTrainingReactivityAdjointState)
		&& isComputePassState(kTrainingDparamsReduceState)
		&& isComputePassState(kTrainingPrevGtUploadState)
		&& isComputePassState(kTrainingVelocityUploadState)
		&& isComputePassState(kTrainingTemporalDlossState),
	"阶段 3B-2a/3B-2b-1/3B-2b-2b/3B-2b-2c 训练 8 条 state 必须在 kComputePassStates 里（compute 档 "
	"state = ComputeRegistry 条目名）");

// 同名同数校验（StateKit 用它做 static_assert）。三个函数各管一段，合成一条判据；
// 用 `export { }` 包一块是因为 doc 检查的"可跳过 template 引入行"只认行首
// `template`，而 `export template` 同一行写法会漏判。
export {

/**
 * 实现侧每个名字都在词表内（不判"是否覆盖全表"）。
 * @param entries 实现侧表（元素含 name 字段）
 * @return true = 无词表外的名字
 */
template <class Entries>
consteval bool allNamesKnown(const Entries& entries) {
	for (const auto& e : entries)
		if (!isKnownStateName(e.name))
			return false;  // 实现侧有词表没有的名字
	return true;
}

/**
 * 词表某个名字在实现侧**恰好登记一次**（缺 0 次 = 死名，重复 = 一个名字两份存储）。
 * @param entries 实现侧表（元素含 name 字段）
 * @param name 词表里的状态名
 * @return true = 命中恰一次
 */
template <class Entries>
consteval bool coveredOnce(const Entries& entries, std::string_view name) {
	uint32_t hits = 0;
	for (const auto& e : entries)
		if (e.name == name)
			++hits;
	return hits == 1;
}

/**
 * 实现侧表与本词表的**同名同数**校验（StateKit::kStateSlots 用它做 static_assert）：
 * entries 的 name 集合必须与 kAllPassStates 完全相同——缺名、多名、重复名都判不过。
 * 模板鸭子类型：元素只需有 `.name`（std::string_view）。
 * @param entries 实现侧表（元素含 name 字段，长度任意）
 * @return true = 两侧集合相等
 */
template <class Entries>
consteval bool stateNamesCoverAll(const Entries& entries) {
	if (entries.size() != kAllPassStates.size() || !allNamesKnown(entries))
		return false;
	for (const auto& s : kAllPassStates)
		if (!coveredOnce(entries, s.name))
			return false;  // 词表名缺实现，或实现侧重复登记
	return true;
}

}  // export

/** 绘制段名（`pass.draws`）的匹配方式——阴影段名带可变分块号，只能前缀匹配。 */
export enum class RgDrawSourceMatch : uint8_t {
	exact,  ///< 精确相等
	prefix, ///< 前缀匹配（"shadow" 承 "shadow" / "shadow2" / "shadow13"）
};

/** pass.draws 词表条目：段名 + 匹配方式。 */
export struct RgDrawSourcePattern {
	std::string_view name;
	RgDrawSourceMatch match = RgDrawSourceMatch::exact;
};

/**
 * pass.draws 绘制段名词表（**单一真相源**）——消费方 = isKnownDrawSource（图校验）
 * 与文档口径。阴影段名与 pass 名同口径（render_graph 契约的 shadowDrawSource）：级 0 = "shadow"，
 * 级 ≥1 = "shadow" + 分块号。
 * 分块号可变（kActiveShadowCascades 1→4），故用**前缀匹配**：写死字面量会在切
 * 级联时漏校验。
 *
 * ⚠️ 本表只回答"这个段名合法吗"；"段名 → 哪一段 draw 序列"是
 * frame_draw_list::segmentSpan 的 if 链（含兜底分支），两者不共享机制——漂移由
 * tests/test_render_graph.cppm 的覆盖用例拦（红线 3）。
 */
export inline constexpr std::array<RgDrawSourcePattern, 3> kAllDrawSources{{
	{"opaque", RgDrawSourceMatch::exact},
	{"transparent", RgDrawSourceMatch::exact},
	{"shadow", RgDrawSourceMatch::prefix},
}};  // "skybox" 段已随 forward 绘制机制删除（2026-10-18 刀②.2）

/**
 * 执行器可识别的 drawSource 段名判定（图校验入口，逐条按 match 方式比对）。
 *
 * 未知段名若不拦下来，segmentSpan 会走兜底分支返回 **transparent 段**
 * = 静默多画一遍透明体（无报错的错渲染），故这条判据必须在图校验里跑。
 * @param s pass.draws 字符串
 * @return true = 词表内（prefix 条目按前缀算命中）
 */
export constexpr bool isKnownDrawSource(std::string_view s) {
	for (const auto& p : kAllDrawSources) {
		if (p.match == RgDrawSourceMatch::prefix ? s.starts_with(p.name) : s == p.name)
			return true;
	}
	return false;
}

/**
 * 透明绘制段的段名（`pass.drawSource` 的词表成员 = FrameDrawList 的
 * `[transparentStart, end)` 那一段，renderListSystem 已按距离² 降序稳定排好）。
 * 与 `kDeferredLightState` / `kTonemapState` 同因升为具名常量：比较侧
 *（`graphDrawsTransparentSegment`）与构造侧（`deferredRenderGraphDesc`）都要吃它，
 * 字面量抄两处迟早漂。
 */
export inline constexpr std::string_view kTransparentDrawSource = "transparent";
// 与词表的绑定：改名 / 从表里删条目 ⟹ **编译不过**，而不是留下一个恒假的静默死判据
static_assert(isKnownDrawSource(kTransparentDrawSource),
	"kTransparentDrawSource 必须是 kAllDrawSources 里的段名（改名 = 词表与本常量一起改）");

}  // namespace Knodax
