module;
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
//
// 常量/公式派生自 FidelityFX SDK v1.1.4（commit c6efa6b）的 FSR3-upscaler
// host 侧常量准备、资源表与 clear 值定义（第三方位点 = third_party/fsr/vendor）。
// 派生部分保留原始许可与版权声明：
//
// Copyright (C) 2024 Advanced Micro Devices, Inc.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.
export module upscale_types;

import kdxstd;
import runtime_config;  // FsrTuning：sharpness + 五枚运行期旋钮的默认值唯一真相源（UpscaleTunables 引用它）
export import upscale_optimizer_contract;  // 阶段 4b：TrainingOptimizerKind/trainingOptimizerKindName 中性契约（UpscaleOptimizerState 字段类型）

// upscale_types —— 自家上采样（阶段 3 `upscale.fsr_own`）的**纯值类型层**（kdxbase，零设备）。
//
// ## 为什么独立于计算与数据表（判据 = 输入输出类型，不是文件余量）
//
// 这里只放枚举与 POD 契约：资源角色/绑定 id、pass id、clear 动作类、常量/SPD/RCAS 镜像、
// 资源/pass/动作表条目。`upscale_params` 吃它吐数值（常量生产 + 状态机），
// `upscale_tables` 吃它吐静态资源/pass/动作表。三份失效形态不同轴：类型错 = 编译器直接红，
// 算术错 = golden 位模式红，表错 = A0 结构面对拍红。
//
// ## 数值契约（A0 结构面对拍）
//
// `UpscaleBinding` 的枚举**数值** = 阶段 2 `fsr-oracle-v1` manifest 的 `identifierId`；
// `UpscaleSurfaceFormat` 数值 = manifest 的 `ffxFormat`；`UpscaleResourceUsage` /
// `UpscaleResourceFlags` 位值 = manifest 的 `usage`/`flags`。这些数值是 A0 结构面对拍的
// 字段契约（不是运行期 API 名），字符串名与对外展示归 dev-only dump 夹具。

namespace Knodax {

/**
 * 自家上采样内部/共享资源的**绑定角色**（数值 = fsr-oracle-v1 的 `identifierId`）。
 *
 * 其中一部分是**逻辑别名**（`accumulation`/`internalUpscaledColor`/`lumaHistory`/
 * `currentLuma`/`previousLuma`/`rcasInput`/`farthestDepth`/`lumaInstability`/
 * `spdMipsLevel*`）：每帧按 ping-pong 相位或 mip 级解析到物理资源。
 */
export enum class UpscaleBinding : int32_t {
	inputOpaqueOnly = 1,
	inputColor = 2,
	inputMotionVectors = 3,
	inputDepth = 4,
	inputExposure = 5,
	inputReactiveMask = 6,
	inputTransparencyAndCompositionMask = 7,
	reconstructedPrevNearestDepth = 8,
	dilatedMotionVectors = 9,
	dilatedDepth = 10,
	internalUpscaledColor = 11,
	accumulation = 12,
	newLocks = 13,
	lumaHistory = 14,
	debugOutput = 15,
	lanczosLut = 16,
	spdAtomicCount = 17,
	upscaledOutput = 18,
	rcasInput = 19,
	accumulation1 = 20,
	accumulation2 = 21,
	internalUpscaledColor1 = 22,
	internalUpscaledColor2 = 23,
	defaultReactivityMask = 24,
	defaultTransparencyAndComposition = 25,
	dilatedReactiveMasks = 26,
	spdMips = 27,
	spdMipsLevel0 = 27,
	spdMipsLevel1 = 28,
	spdMipsLevel2 = 29,
	spdMipsLevel3 = 30,
	spdMipsLevel4 = 31,
	spdMipsLevel5 = 32,
	defaultExposure = 33,
	frameInfo = 34,
	autoreactive = 35,
	lumaHistory1 = 37,
	lumaHistory2 = 38,
	luma1 = 40,
	luma2 = 41,
	shadingChange = 42,
	farthestDepth = 43,
	farthestDepthMip1 = 44,
	currentLuma = 45,
	previousLuma = 46,
	lumaInstability = 48,
	intermediateFp16x1 = 49,
};

/** 自家上采样的 8 个 dispatch（枚举值 = 表内顺序，非 manifest `passEnum`）。 */
export enum class UpscalePass : uint8_t {
	prepareInputs = 0,
	lumaPyramid = 1,
	shadingChangePyramid = 2,
	shadingChange = 3,
	prepareReactivity = 4,
	lumaInstability = 5,
	accumulateSharpen = 6,
	rcas = 7,
};

/// 自家上采样的 8 个 pass 数量（dispatch 表/表循环的长度锚）。
export inline constexpr uint32_t kUpscalePassCount = 8u;

/**
 * 阶段 3B-1：可训练参数缓冲在 shader 侧的 binding 变量名（`StructuredBuffer<
 * UpscaleTrainableParams>`，单源；shader 的 `[[vk::binding(N)]]` 与本常量同名）。
 */
export inline constexpr std::string_view kUpscaleTrainableParamsBindingName = "g_trainableParams";

/**
 * 某 pass 是否消费可训练参数缓冲（阶段 3B-1：3 个消费 pass = prepare_reactivity /
 * accumulate_sharpen / rcas；其余 5 pass 不声明该 binding，也不画 storageRead 边）。
 * 穷尽 switch 无 default：新增 pass 或改绑定面时编译期逼着回答。
 * @param pass 8 pass 之一
 * @return true = 该 pass 的 shader 读 `g_trainableParams` 且图里声明 storageRead 边
 */
export constexpr bool upscalePassReadsTrainableParams(UpscalePass pass) {
	switch (pass) {
		case UpscalePass::prepareInputs:
		case UpscalePass::lumaPyramid:
		case UpscalePass::shadingChangePyramid:
		case UpscalePass::shadingChange:
		case UpscalePass::lumaInstability: return false;
		case UpscalePass::prepareReactivity:
		case UpscalePass::accumulateSharpen:
		case UpscalePass::rcas: return true;
	}
	return false;  // 不可达（穷尽），消 -Wreturn-type
}

/** 六类 clear/discard/reset 动作（枚举值 = manifest `class` 数值）。 */
export enum class UpscaleActionClass : int32_t {
	firstExecutionClear = 0,
	resetClear = 1,
	clearReconstructedDepth = 2,
	clearSpdAtomic = 3,
	discardAliasable = 4,
	clearSpdMips = 5,
};

/** 资源 extent 的解析规则（相对上下文 maxRender/maxUpscale 或固定尺寸）。 */
export enum class UpscaleExtentRule : uint8_t { maxRender = 0, maxRenderHalf, maxUpscale, fixed };

/** A0 manifest `ffxFormat` 数值契约（只列自家上采样实际用到的格式）。 */
export enum class UpscaleSurfaceFormat : int32_t {
	rgba32Sfloat = 3,
	rgba16Sfloat = 4,
	rg32Sfloat = 6,
	r32Uint = 8,
	rgba8Unorm = 10,
	rg16Sfloat = 18,
	r16Sfloat = 21,
	r16Snorm = 24,
	r8Unorm = 25,
	r32Sfloat = 28,
};

/** A0 manifest `usage` 位契约（数值 = vendor `FfxResourceUsage` 位）。 */
export enum class UpscaleResourceUsage : uint32_t {
	readOnly = 0,
	renderTarget = 1u << 0,
	uav = 1u << 1,
	depthTarget = 1u << 2,
	indirect = 1u << 3,
	arrayView = 1u << 4,
	stencilTarget = 1u << 5,
	dccRenderTarget = 1u << 15,
};

/** A0 manifest `flags` 位契约（数值 = vendor `FfxResourceFlags` 位）。 */
export enum class UpscaleResourceFlags : uint32_t { none = 0, aliasable = 1u << 0 };

/** 上下文置换位（数值 = vendor `FFX_FSR3UPSCALER_ENABLE_*` 位）。 */
export enum class UpscaleContextFlag : uint32_t {
	none = 0,
	highDynamicRange = 1u << 0,
	displayResolutionMotionVectors = 1u << 1,
	motionVectorJitterCancellation = 1u << 2,
	depthInverted = 1u << 3,
	depthInfinite = 1u << 4,
	autoExposure = 1u << 5,
	dynamicResolution = 1u << 6,
	texture1dUsage = 1u << 7,
	debugChecking = 1u << 8,
};

/** 二维 extent 的纯值形态（kdxbase 不 import vk::Extent2D）。 */
export struct UpscaleExtent {
	uint32_t width = 0;   ///< 宽（texel）
	uint32_t height = 0;  ///< 高（texel）
};

/**
 * 可训练数值参数组（**未来训练/微调的唯一入口**；切片 4 起挂梯度/反向 pass）。
 *
 * 与「几何/离散常量」（尺寸、mip、dispatch、相位、资源格式）严格分组：本结构只装
 * 运行期可被训练/扫描的连续数值与行为开关；离散常量恒住 `upscale_tables` / 规则函数，
 * 不参与梯度。所有字段默认值按 vendor 基线逐位钉死（黄金值 = 阶段 2 manifest）。
 *
 * 后续切片把更多编译期常量（各 pass 阈值、近似多项式系数、LUT 缩放等）搬进本结构
 * 或同族命名参数 buffer；shader 侧不写数值字面量，只读参数 buffer / push 的同源生成物。
 */
export struct UpscaleTunables {
	float sharpness = FsrTuning{}.sharpness;  ///< RCAS 锐度（默认单一来源 = FsrTuning）
	/// 下方五枚的默认值引用 `FsrTuning{}`（`runtime_config.cppm`）= 单一真相源；
	/// 改一处两边同时变，不会出现配置默认与引擎默认两个数。
	float velocityFactor = FsrTuning{}.velocityFactor;  ///< 速度场权重（vendor 默认 1.0）
	float reactivenessScale = FsrTuning{}.reactivenessScale;  ///< 反应性缩放（vendor 默认 1.0）
	float shadingChangeScale = FsrTuning{}.shadingChangeScale;  ///< 明暗变化缩放（vendor 默认 1.0）
	float accumulationAddedPerFrame = FsrTuning{}.accumulationAddedPerFrame;  ///< 每帧累积增量（vendor 默认 1/3）
	float minDisocclusionAccumulation = FsrTuning{}.minDisocclusionAccumulation;  ///< 遮挡下限（vendor 默认 -1/3）
	bool enableSharpening = true;  ///< 是否跑 accumulate_sharpen + RCAS（vendor 默认 true）
};

/**
 * 把 `RuntimeConfig` 的 `FsrTuning` 落到 `UpscaleTunables`（`sharpness` + 五枚运行期旋钮；其余字段保持默认）。
 * 单一映射点：装配期初值与热重载每帧同步都走它，调用点不再散写五个字段赋值。
 * @param t 配置/活值侧的五枚旋钮
 * @return 以 `UpscaleTunables{}` 为底的参数组（enableSharpening 保持默认）
 */
export inline UpscaleTunables upscaleTunablesFromFsrTuning(const FsrTuning& t) {
	UpscaleTunables out{};
	out.sharpness = t.sharpness;
	out.velocityFactor = t.velocityFactor;
	out.reactivenessScale = t.reactivenessScale;
	out.shadingChangeScale = t.shadingChangeScale;
	out.accumulationAddedPerFrame = t.accumulationAddedPerFrame;
	out.minDisocclusionAccumulation = t.minDisocclusionAccumulation;
	return out;
}

/**
 * 热重载每帧同步：把 `FsrTuning` 的 `sharpness` + 五枚写进已有 `UpscaleTunables`（保留其余字段）。
 * @param out 目标参数组（`UpscaleOwnRuntime::tunables` / `ctx.tunables`）
 * @param t   活值载体里的当前档
 */
export inline void applyFsrTuningToUpscaleTunables(UpscaleTunables& out, const FsrTuning& t) {
	out.sharpness = t.sharpness;
	out.velocityFactor = t.velocityFactor;
	out.reactivenessScale = t.reactivenessScale;
	out.shadingChangeScale = t.shadingChangeScale;
	out.accumulationAddedPerFrame = t.accumulationAddedPerFrame;
	out.minDisocclusionAccumulation = t.minDisocclusionAccumulation;
}

/**
 * 一帧 dispatch 的标量输入（字段 = manifest `dispatchBits` 的 18 项）。
 *
 * 默认值 = 阶段 2 空间静态场景的喂法（sharpness 0.2 = AMD 样例默认，见
 * `docs/FSR输入契约.md` §4.5）。
 */
export struct UpscaleDispatchDesc {
	float jitterOffset[2]{0.0f, 0.0f};  ///< 内容位移（渲染像素；非投影注入量）
	float motionVectorScale[2]{1.0f, 1.0f};  ///< 速度场分子的倍率（像素输入填 (1,1)）
	float frameTimeDelta = 16.6f;       ///< 帧间隔（毫秒；vendor 钳到 [0,1] 秒）
	float preExposure = 1.0f;           ///< 曝光（>0）
	float cameraNear = 0.1f;            ///< 投影实际 near
	float cameraFar = 1000.0f;          ///< 投影实际 far
	float cameraFovAngleVertical = 1.0f;  ///< 垂直 fov（弧度）
	float viewSpaceToMetersFactor = 0.0f;  ///< <=0 回落 1.0
	UpscaleExtent renderSize{};         ///< 渲染分辨率
	UpscaleExtent upscaleSize{};        ///< 上屏分辨率
	uint32_t flags = 0u;                ///< dispatch 级 flags（只认 debug view 位）
	bool reset = true;                  ///< 时域重置（首帧/跳切/重建）
	// 可训练/待调数值参数不在这里（它们住 UpscaleTunables，单一来源、按参数组传）。
};

/**
 * 每帧常量块（布局/字段序逐位对齐 vendor `Fsr3UpscalerConstants`，148 字节）。
 *
 * 消费方 = 后续切片的 CB 上传与 golden 位模式对拍；本切片不接 shader 数学。
 */
export struct UpscaleConstants {
	int32_t renderSize[2]{0, 0};
	int32_t previousFrameRenderSize[2]{0, 0};
	int32_t upscaleSize[2]{0, 0};
	int32_t previousFrameUpscaleSize[2]{0, 0};
	int32_t maxRenderSize[2]{0, 0};
	int32_t maxUpscaleSize[2]{0, 0};
	float deviceToViewDepth[4]{0.0f, 0.0f, 0.0f, 0.0f};
	float jitterOffset[2]{0.0f, 0.0f};
	float previousFrameJitterOffset[2]{0.0f, 0.0f};
	float motionVectorScale[2]{0.0f, 0.0f};
	float downscaleFactor[2]{0.0f, 0.0f};
	float motionVectorJitterCancellation[2]{0.0f, 0.0f};
	float tanHalfFOV = 0.0f;
	float jitterPhaseCount = 0.0f;
	float deltaTime = 0.0f;
	float deltaPreExposure = 1.0f;
	float viewSpaceToMetersFactor = 1.0f;
	float frameIndex = 0.0f;
	float velocityFactor = 1.0f;
	float reactivenessScale = 1.0f;
	float shadingChangeScale = 1.0f;
	float accumulationAddedPerFrame = 1.0f / 3.0f;
	float minDisocclusionAccumulation = -1.0f / 3.0f;
};
static_assert(sizeof(UpscaleConstants) == 148,
	"UpscaleConstants 布局必须与 vendor Fsr3UpscalerConstants 逐字节一致（148B）");

/** SPD 次级常量（24 字节，布局逐位对齐 vendor `Fsr3UpscalerSpdConstants`）。 */
export struct UpscaleSpdConstants {
	uint32_t mips = 0u;
	uint32_t numworkGroups = 0u;
	uint32_t workGroupOffset[2]{0u, 0u};
	uint32_t renderSize[2]{0u, 0u};
};
static_assert(sizeof(UpscaleSpdConstants) == 24, "UpscaleSpdConstants 必须 24 字节");

/** RCAS 次级常量（16 字节，布局逐位对齐 vendor `Fsr3UpscalerRcasConstants`）。 */
export struct UpscaleRcasConstants {
	uint32_t rcasConfig[4]{0u, 0u, 0u, 0u};
};
static_assert(sizeof(UpscaleRcasConstants) == 16, "UpscaleRcasConstants 必须 16 字节");

/**
 * 一帧的三组 ping-pong 相位槽（数值 = `UpscaleBinding`；`-1` = 无该角色）。
 *
 * 与 vendor 逐位同语义：`isOddFrame = resourceFrameIndex & 1` 选 srv/uav。
 */
export struct UpscaleParitySlots {
	int32_t accumulationSrv = 0;
	int32_t accumulationUav = 0;
	int32_t internalUpscaledSrv = 0;
	int32_t internalUpscaledUav = 0;
	int32_t lumaHistorySrv = 0;
	int32_t lumaHistoryUav = 0;
	int32_t currentLumaSrv = 0;
	int32_t currentLumaUav = 0;
	int32_t previousLumaSrv = 0;
	int32_t previousLumaUav = -1;
	int32_t intermediateFp16x1Srv = 0;
	int32_t intermediateFp16x1Uav = 0;
};

/**
 * 阶段 3B-2b-1/3B-2b-2b：当前帧上采样的 ping-pong 相位 + 常量快照（跨模块共享的单一真相源）。
 *
 * 写者 = 自家上采样运行时（`upscaleBuildFrame` 后有本帧 `UpscaleFrame::isOddFrame` 与
 * `UpscaleFrame::constants`）；读者 = 训练反向段：
 *   · `training_rcas_adjoint` 必须读前向 rcas 实际输入的那一相 `internal_upscaled_1/2`；
 *   · `training_accum_adjoint` 还要用前向 pass 7 的同一组 push 标量复算
 *     （renderSize / upscaleSize / previousFrameUpscaleSize / maxRenderSize / jitterOffset /
 *     downscaleFactor / deltaPreExposure / frameIndex / jitterPhaseCount）——不重推 frameId、
 *     不抄第二份帧常量，直接取 `UpscaleFrame::constants` 快照（单源 = `upscaleBuildFrame`）。
 * 同一渲染线程帧内顺序录制（prepare_inputs 先于训练段），不需要锁；相位/常量共享比训练侧
 * 重推 `frameId & 1` / extent 重建更硬。
 */
export struct UpscaleFrameParityState {
	bool isOddFrame = false;  ///< true = 奇相位（当前帧 internalUpscaled UAV = _1）
	/// 阶段 4 切片 2：本帧是否上采样运行时首帧（`!dispatchedOnce` 在本帧 build 之前取值）。
	/// 训练时域项用它作「首帧跳过」唯一判据（不依赖 `constants.frameIndex`——fsr temporal
	/// 关时每帧 reset 会把 frameIndex 归 0，不能区分首帧与后续帧）；首帧 prev-out history
	/// 尚无任何已提交前帧，时域项必须 term=0 / 梯度=0 且不读未初始化内容。
	bool isFirstFrame = true;
	UpscaleConstants constants{};  ///< 本帧前向常量快照（训练 pass7 adjoint 复算用）
};

/** host 优化器覆盖的语义参数数量（首期 6：5 旋钮 + sharpness）。 */
export inline constexpr uint32_t kUpscaleOptimizerParamCount = 6u;

/** 语义参数/梯度的固定顺序（与 `upscale_param_registry` 首期 6 项顺序一致）。 */
export enum class UpscaleOptimizerParamIndex : uint32_t {
	velocityFactor = 0,
	reactivenessScale = 1,
	shadingChangeScale = 2,
	accumulationAddedPerFrame = 3,
	minDisocclusionAccumulation = 4,
	sharpness = 5,
};

/** 6 个语义参数的注册表键名（配置 snake_case；与 `UpscaleTunables` 字段顺序一致）。 */
export inline constexpr std::array<std::string_view, kUpscaleOptimizerParamCount>
	kUpscaleOptimizerParamNames{"velocity_factor", "reactiveness_scale",
		"shading_change_scale", "accumulation_added_per_frame",
		"min_disocclusion_accumulation", "sharpness"};

/** 6 个语义标量的固定序数组（下标 = `UpscaleOptimizerParamIndex`）。 */
export using UpscaleOptimizerParamValues = std::array<float, kUpscaleOptimizerParamCount>;

/**
 * 阶段 3B-2b-4：host 优化器对 `training_dparams` 读回的缓存失效回调签名（训练运行时
 * 构造期挂上，`VmaBuffer::invalidate` 的薄转发；kdxbase 不 import Vulkan/VMA）。
 * @param context 调用方私有上下文（训练运行时传 `VmaBuffer*`）
 * @return true = 失效成功（一致内存由 VMA 短路）
 */
export using UpscaleOptimizerInvalidateFn = bool (*)(void*);

/**
 * 阶段 3B-2b-4：K=1 host 优化器共享上下文（dev-only；`main:fsr_node` 装配期创建，同一
 * shared_ptr 交给自家上采样运行时（帧边界读梯度→步进→写参数缓冲/候选文件）与训练运行时
 * （构造期挂 `training_dparams` 映射指针 + invalidate 回调））。
 *
 * 形态同 `UpscaleFrameParityState`（跨 forward/reverse 住的共享状态）；`none`/nullptr =
 * 优化器关（交付路径零等待/零分配/零文件 IO）。纯数学步进住 `upscale_optimizer`（kdxbase，
 * 零设备可单测），本结构只持值与绑定点，不写 GPU 调用。
 */
export struct UpscaleOptimizerState {
	TrainingOptimizerKind kind = TrainingOptimizerKind::none;  ///< 策略（none/sgd/adam）
	float learningRate = 0.0f;  ///< 学习率（配置解析期已验有限且合法域）
	uint32_t maxSteps = 0u;     ///< 总步数上限（0 = 不限）
	uint32_t stepCount = 0u;    ///< 已执行步数（Adam 的 t = stepCount，1 起）
	std::array<double, 6> adamM{};  ///< Adam 一阶矩（6 参数固定序：velocity..sharpness）
	std::array<double, 6> adamV{};  ///< Adam 二阶矩（同上）
	double adamBeta1Pow = 1.0;   ///< β1^t 递推（避免 libm pow 跨语言末位歧义）
	double adamBeta2Pow = 1.0;   ///< β2^t 递推（同上）
	bool havePendingGradient = false;  ///< false = 尚无前序完成帧（首帧不前进一步）
	void* dparamsMapped = nullptr;  ///< `training_dparams` 映射指针（训练运行时挂上）
	uint64_t dparamsBytes = 0u;     ///< 梯度缓冲字节数（训练运行时挂上）
	UpscaleOptimizerInvalidateFn invalidateDparams = nullptr;  ///< host 读前失效回调
	void* invalidateContext = nullptr;  ///< 回调上下文（`VmaBuffer*`）
	void* paramsMapped = nullptr;  ///< 当前 GPU 参数缓冲映射指针（自家上采样运行时装填）
	uint64_t paramsBytes = 0u;     ///< 参数缓冲字节数（自家上采样运行时装填）
	std::string candidatePath;  ///< 候选参数文本文件输出路径
};

/** 单个 pass 的 dispatch 组数。 */
export struct UpscalePassDispatch {
	uint32_t x = 0u;  ///< 组数 x
	uint32_t y = 0u;  ///< 组数 y
	uint32_t z = 1u;  ///< 组数 z
};

/** 一帧常量生产结果（`upscaleBuildFrame` 输出）。 */
export struct UpscaleFrame {
	UpscaleConstants constants{};      ///< 标量常量块
	UpscaleSpdConstants spd{};         ///< SPD 次级常量
	UpscaleRcasConstants rcas{};       ///< RCAS 次级常量
	UpscaleTunables tunables{};        ///< 本帧参数组快照（dump/CB/训练接缝）
	bool resetAccumulation = false;    ///< = dispatch.reset || firstExecution
	bool isOddFrame = false;           ///< = (resourceFrameIndex & 1) != 0
	uint32_t resourceFrameIndex = 0u;  ///< 本帧使用的相位号（0..15）
	UpscaleParitySlots parity{};       ///< 本帧 srv/uav 相位绑定
	std::array<UpscalePassDispatch, kUpscalePassCount> dispatch{};  ///< 8 个 pass 的组数
};

/** 资源表条目（A0 manifest `resources` 一行的数值面；字符串名归 dev-only dump 夹具）。 */
export struct UpscaleResourceSpec {
	UpscaleBinding binding = UpscaleBinding::inputColor;  ///< 物理资源标识
	UpscaleExtentRule extentRule = UpscaleExtentRule::maxRender;  ///< extent 解析规则
	uint32_t fixedWidth = 0u;    ///< extentRule=fixed 时宽
	uint32_t fixedHeight = 0u;   ///< extentRule=fixed 时高
	const char* formatTag = "";  ///< manifest `format` 标签
	UpscaleSurfaceFormat surfaceFormat = UpscaleSurfaceFormat::r8Unorm;  ///< ffxFormat 数值
	uint32_t mipCount = 1u;      ///< 固定 mip 数；0 = 按 extent 推完整链
	uint32_t usageBits = 0u;     ///< manifest `usage` 位
	uint32_t flagsBits = 0u;     ///< manifest `flags` 位
	bool aliasable = false;      ///< flags 含 aliasable
	bool history = false;        ///< 跨帧历史资源
	bool shared = false;         ///< 共享资源（manifest shared.* 行）
};

/** pass 绑定表条目（slot 序 = 数组序）。 */
export struct UpscalePassSpec {
	UpscalePass pass = UpscalePass::prepareInputs;  ///< pass id
	uint32_t ordinal = 0u;        ///< manifest `ordinal`
	uint32_t passEnum = 0u;       ///< manifest `passEnum`
	uint32_t threadGroupX = 8u;   ///< 工作组宽
	uint32_t threadGroupY = 8u;   ///< 工作组高
	uint32_t threadGroupZ = 1u;   ///< 工作组深
	std::span<const UpscaleBinding> srv;  ///< SRV 绑定序（slot = 下标）
	std::span<const UpscaleBinding> uav;  ///< UAV 绑定序（slot = 下标）
	/// 图里 pass.state 名（= ComputeRegistry 条目名；单源 = pass_vocabulary）。
	std::string_view stateName;
	/// 该 pass 的 shader 源文件名（`generated_shaders/` 前缀与 `.spv` 后缀由节点体补）。
	std::string_view shaderFile;
};

/** clear/discard/reset 动作表条目。 */
export struct UpscaleActionSpec {
	UpscaleActionClass actionClass = UpscaleActionClass::firstExecutionClear;  ///< 动作类
	UpscaleBinding target = UpscaleBinding::inputColor;  ///< 目标资源（`accumulation` = srv 侧相位）
	bool discarded = false;       ///< discard 类 = true
	float clearValue[4]{0.0f, 0.0f, 0.0f, 0.0f};  ///< 清值（非 inverted 档；depth 清值见函数）
};

}  // namespace Knodax
