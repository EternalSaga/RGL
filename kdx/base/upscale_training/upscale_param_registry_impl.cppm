module;
// This file is part of the Knodax upscaler contract (阶段 3 自家上采样实现).
// upscale_param_registry 的实现分区（`upscale_param_registry:impl`）：登记表数据本体
// + 查表/域判定；接口 BMI 只留类型与声明。
export module upscale_param_registry:impl;

import kdxstd;
import pass_vocabulary;
import upscale_param_registry;
import upscale_types;

namespace Knodax {
namespace {

using G = UpscaleParamGroup;
using S = UpscaleParamStorage;
using D = UpscaleParamDiffClass;

/** 构造 1 分量登记项（默认值/合法域/源码锚/公式）。 */
constexpr UpscaleParamSpec p1(std::string_view name, G g, S s, D d, bool train,
	double v, double lo, double hi, std::string_view file, std::string_view anchor,
	std::string_view formula, std::string_view detail) {
	return UpscaleParamSpec{name, g, s, d, train, 1u, {v, 0.0, 0.0}, lo, hi, file,
		anchor, formula, detail};
}

/** 构造 3 分量登记项（向量默认值）。 */
constexpr UpscaleParamSpec p3(std::string_view name, G g, S s, D d, double x, double y,
	double z, double lo, double hi, std::string_view file, std::string_view anchor,
	std::string_view formula, std::string_view detail) {
	return UpscaleParamSpec{name, g, s, d, false, 3u, {x, y, z}, lo, hi, file, anchor,
		formula, detail};
}

/** 构造 2 分量登记项（向量默认值）。 */
constexpr UpscaleParamSpec p2(std::string_view name, G g, S s, D d, double x, double y,
	double lo, double hi, std::string_view file, std::string_view anchor,
	std::string_view formula, std::string_view detail) {
	return UpscaleParamSpec{name, g, s, d, false, 2u, {x, y, 0.0}, lo, hi, file, anchor,
		formula, detail};
}

constexpr std::string_view kCommon = "kdx/shaders/upscale_common.slang";
constexpr std::string_view kAccumMath = "kdx/shaders/upscale_math_accumulate.slang";
constexpr std::string_view kPrepIn = "kdx/shaders/upscale_prepare_inputs.comp.slang";
constexpr std::string_view kLumaPyr = "kdx/shaders/upscale_luma_pyramid.comp.slang";
constexpr std::string_view kShadPyr = "kdx/shaders/upscale_shading_change_pyramid.comp.slang";
constexpr std::string_view kPrepReact = "kdx/shaders/upscale_prepare_reactivity.comp.slang";
constexpr std::string_view kAccumComp = "kdx/shaders/upscale_accumulate_sharpen.comp.slang";
constexpr std::string_view kTypes = "kdx/base/upscale_training/upscale_types.cppm";
constexpr std::string_view kParams = "kdx/shaders/upscale_params.slang";

constexpr UpscaleTunables kDef{};

// 5 旋钮 + sharpness + enableSharpening（首期训练 = 5 旋钮 + sharpness）。
// 阶段 3B-1：首期 6 项已迁 GPU 参数缓冲（`UpscaleTrainableParams`，字段/偏移由反射生成）；
// 默认值仍引用 `UpscaleTunables`/`FsrTuning`（不另抄数）；`enableSharpening` 仍是宿主硬门。
constexpr std::array<UpscaleParamSpec, 7> kTunables{{
	p1("velocity_factor", G::accumulateSharpen, S::trainableParamBuffer, D::smooth, true,
		static_cast<double>(kDef.velocityFactor), 0.0, 1.0, kParams,
		"float velocityFactor;", "",
		"FsrTuning.velocityFactor → UpscaleTrainableParams.velocityFactor（GPU 参数缓冲；"
		"accumulate_sharpen 读 g_trainableParams[0]）"),
	p1("reactiveness_scale", G::prepareReactivity, S::trainableParamBuffer, D::smooth, true,
		static_cast<double>(kDef.reactivenessScale), 0.0,
		std::numeric_limits<double>::infinity(), kParams,
		"float reactivenessScale;", "",
		"FsrTuning.reactivenessScale → UpscaleTrainableParams.reactivenessScale"
		"（GPU 参数缓冲；prepare_reactivity 读）"),
	p1("shading_change_scale", G::prepareReactivity, S::trainableParamBuffer, D::smooth, true,
		static_cast<double>(kDef.shadingChangeScale), 0.0,
		std::numeric_limits<double>::infinity(), kParams,
		"float shadingChangeScale;", "",
		"FsrTuning.shadingChangeScale → UpscaleTrainableParams.shadingChangeScale"
		"（GPU 参数缓冲；prepare_reactivity 读）"),
	p1("accumulation_added_per_frame", G::prepareReactivity, S::trainableParamBuffer,
		D::smooth, true, static_cast<double>(kDef.accumulationAddedPerFrame), 0.0, 1.0,
		kParams, "float accumulationAddedPerFrame;", "",
		"FsrTuning.accumulationAddedPerFrame → UpscaleTrainableParams."
		"accumulationAddedPerFrame（GPU 参数缓冲；prepare_reactivity 读）"),
	p1("min_disocclusion_accumulation", G::prepareReactivity, S::trainableParamBuffer,
		D::smooth, true, static_cast<double>(kDef.minDisocclusionAccumulation), -1.0, 1.0,
		kParams, "float minDisocclusionAccumulation;", "",
		"FsrTuning.minDisocclusionAccumulation → UpscaleTrainableParams."
		"minDisocclusionAccumulation（GPU 参数缓冲；prepare_reactivity 读）"),
	p1("sharpness", G::rcas, S::trainableParamBuffer, D::smooth, true,
		static_cast<double>(kDef.sharpness), 0.0, 1.0, kParams, "uint rcasConfig[4];", "",
		"UpscaleTunables.sharpness → 主机 upscaleRcasConfig（exp2 单源）→ "
		"UpscaleTrainableParams.rcasConfig[0..3]（GPU 参数缓冲；rcas 读 rcasConfig[0]）；"
		"反向走链式法则 d(rcasConfig)/d(sharpness) 留在主机，不把 exp2 搬进 shader"),
	p1("enableSharpening", G::rcas, S::hostDispatch, D::hardGate, false,
		kDef.enableSharpening ? 1.0 : 0.0, 0.0, 1.0, kTypes,
		"bool enableSharpening = true;", "",
		"UpscaleTunables.enableSharpening → buildPassDispatches（RCAS 组数 0/1；宿主硬门，"
		"不进参数缓冲）"),
}};

// 阶段 3B-2b-3：首期 6 参数的反向完备性声明（集合与 kTunables 的 firstPhaseTrainable
// 一一对应）。前向消费 pass = 图事实（`upscale_param_buffer` storageRead 读者 = prepare_reactivity
// / accumulate_sharpen / rcas）；adjointPasses 只列**直接写该参数梯度**的 pass，上游 seed 链
// 另列 adjointSeedPasses（pass5 4 旋钮 seed = pass7 LR 转置 + pass6 adjoint 的 dmask 合流）。
// gradFieldIndex = `training_dparams_readout` 语义字段槽（0..5）：velocity=0..minDisocc=4，
// sharpness=5（readout[5] = rcasConfigGrad[0]，经主机链式法则换算 dL/dsharpness）；
// rcasConfigGrad[1..3]（readout[6..8]）与 readout[9..11] padding 无首期参数映射。
// enableSharpening 是 hostDispatch/hardGate、不产生 dParams 梯度，不在本表。
constexpr std::array<UpscaleBackwardCompletenessSpec, 6> kBackward{{
	{"velocity_factor", {kUpscaleAccumulateSharpenState}, {kTrainingAccumAdjointState},
		{kTrainingRcasAdjointState}, 0u, UpscaleStructuralZeroKind::none, ""},
	{"reactiveness_scale", {kUpscalePrepareReactivityState}, {kTrainingReactivityAdjointState},
		{kTrainingAccumLrAdjointState, kTrainingInstabilityAdjointState}, 1u,
		UpscaleStructuralZeroKind::defaultZeroInput,
		"默认反应性遮罩 = upscale_default_reactivity_mask（1×1 r8_unorm 清 0）⟹ 0*scale=0，解析梯度恒 0"},
	{"shading_change_scale", {kUpscalePrepareReactivityState}, {kTrainingReactivityAdjointState},
		{kTrainingAccumLrAdjointState, kTrainingInstabilityAdjointState}, 2u,
		UpscaleStructuralZeroKind::none, ""},
	{"accumulation_added_per_frame", {kUpscalePrepareReactivityState},
		{kTrainingReactivityAdjointState},
		{kTrainingAccumLrAdjointState, kTrainingInstabilityAdjointState}, 3u,
		UpscaleStructuralZeroKind::k1NextFrameOnly,
		"只写下一帧状态 accumulation.y；mask.a 不含 +added ⟹ K=1 history detach 当帧解析梯度恒 0"},
	{"min_disocclusion_accumulation", {kUpscalePrepareReactivityState},
		{kTrainingReactivityAdjointState},
		{kTrainingAccumLrAdjointState, kTrainingInstabilityAdjointState}, 4u,
		UpscaleStructuralZeroKind::none,
		"条件零：仅 disocclusion>0 像素经 lerp(A1,min(minDisOcc,A1),disocclusion) 有梯度（夹具运动激发）"},
	{"sharpness", {kUpscaleRcasState}, {kTrainingRcasAdjointState}, {kTrainingLossState}, 5u,
		UpscaleStructuralZeroKind::none,
		"readout[5] = rcasConfigGrad[0]；语义 dL/dsharpness 经主机链式法则 * 2*ln2*s（rcasConfigGrad[1..3]/readout[9..11] 恒 0）"},
}};

// 共享编译期常量（shader static const；未来候选参数缓冲）。
constexpr std::array<UpscaleParamSpec, 34> kCommonSpecs{{
	p1("kUpscalerFp16Min", G::shared, S::shaderConstant, D::kink, false, 6.10e-05, 0.0,
		1.0, kCommon, "kUpscalerFp16Min = 6.10e-05;", "6.10e-05", "shader static const（候选缓冲）"),
	p1("kUpscalerFp16Max", G::shared, S::shaderConstant, D::kink, false, 65504.0, 1.0,
		1e9, kCommon, "kUpscalerFp16Max = 65504.0;", "65504.0", "shader static const（候选缓冲）"),
	p1("kUpscalerEpsilon", G::shared, S::shaderConstant, D::kink, false, 6.10e-05, 0.0,
		1.0, kCommon, "kUpscalerEpsilon = kUpscalerFp16Min;", "kUpscalerFp16Min",
		"shader static const（别名）"),
	p1("kUpscalerFp32Min", G::shared, S::shaderConstant, D::hardGate, false,
		1.175494351e-38, 0.0, 1.0, kCommon, "kUpscalerFp32Min = 1.175494351e-38;",
		"1.175494351e-38", "shader static const（候选缓冲）"),
	p1("kUpscalerFp32Max", G::shared, S::shaderConstant, D::hardGate, false,
		3.402823466e+38, 0.0, std::numeric_limits<double>::infinity(), kCommon,
		"kUpscalerFp32Max = 3.402823466e+38;", "3.402823466e+38", "shader static const"),
	p1("kReconstructedDepthBilinearWeightThreshold", G::shared, S::shaderConstant,
		D::hardGate, false, 6.10e-04, 0.0, 1.0, kCommon,
		"kReconstructedDepthBilinearWeightThreshold = kUpscalerEpsilon * 10.0;",
		"kUpscalerEpsilon * 10.0", "shader static const（候选缓冲）"),
	p1("kResetAutoExposureAverageSmoothing", G::lumaPyramid, S::shaderConstant,
		D::hardGate, false, 1e4, 0.0, std::numeric_limits<double>::infinity(), kCommon,
		"kResetAutoExposureAverageSmoothing = 1e4;", "1e4", "shader static const"),
	p1("kAutoExposureIsoSpeed", G::lumaPyramid, S::shaderConstant, D::smooth, false,
		100.0, 0.0, std::numeric_limits<double>::infinity(), kCommon,
		"kAutoExposureIsoSpeed = 100.0;", "100.0", "shader static const"),
	p1("kAutoExposureConstantK", G::lumaPyramid, S::shaderConstant, D::smooth, false,
		12.5, 0.0, std::numeric_limits<double>::infinity(), kCommon,
		"kAutoExposureConstantK = 12.5;", "12.5", "shader static const"),
	p1("kAutoExposureQ", G::lumaPyramid, S::shaderConstant, D::smooth, false, 0.65, 0.0,
		1.0, kCommon, "kAutoExposureQ = 0.65;", "0.65", "shader static const"),
	p1("kAutoExposureLmaxNumerator", G::lumaPyramid, S::shaderConstant, D::smooth, false,
		78.0, 0.0, std::numeric_limits<double>::infinity(), kCommon,
		"kAutoExposureLmaxNumerator = 78.0;", "78.0", "shader static const"),
	p1("kFrameInfoExposure", G::lumaPyramid, S::shaderConstant, D::index, false, 0.0, 0.0,
		3.0, kCommon, "kFrameInfoExposure = 0;", "0", "shader static const（通道索引）"),
	p1("kFrameInfoLogLuma", G::lumaPyramid, S::shaderConstant, D::index, false, 1.0, 0.0,
		3.0, kCommon, "kFrameInfoLogLuma = 1;", "1", "shader static const（通道索引）"),
	p1("kFrameInfoSceneAverageLuma", G::lumaPyramid, S::shaderConstant, D::index, false,
		2.0, 0.0, 3.0, kCommon, "kFrameInfoSceneAverageLuma = 2;", "2",
		"shader static const（通道索引）"),
	p1("kShadingChangeSetSize", G::shadingChangePyramid, S::shaderConstant, D::index,
		false, 5.0, 1.0, 16.0, kCommon, "kShadingChangeSetSize = 5;", "5",
		"shader static const（集合长度）"),
	p1("kShadingChangeSamplePow", G::shadingChangePyramid, S::shaderConstant, D::smooth,
		false, 1.0, 0.1, 4.0, kCommon, "kShadingChangeSamplePow = 1.0 / 1.0;", "1.0 / 1.0",
		"shader static const（候选缓冲）"),
	p1("kShadingChangeMipStart", G::shadingChange, S::shaderConstant, D::index, false,
		0.0, 0.0, 3.0, kCommon, "kShadingChangeMipStart = 0;", "0",
		"shader static const（mip 起点）"),
	p1("kShadingChangeMipLevelsToUse", G::shadingChange, S::shaderConstant, D::index,
		false, 3.0, 1.0, 3.0, kCommon, "kShadingChangeMipLevelsToUse = 3;", "3",
		"shader static const（mip 数）"),
	p1("kReactiveChannel", G::shared, S::shaderConstant, D::index, false, 0.0, 0.0, 3.0,
		kCommon, "kReactiveChannel = 0;", "0", "shader static const（通道索引）"),
	p1("kDisocclusionChannel", G::shared, S::shaderConstant, D::index, false, 1.0, 0.0,
		3.0, kCommon, "kDisocclusionChannel = 1;", "1", "shader static const（通道索引）"),
	p1("kScShadingChangeChannel", G::shared, S::shaderConstant, D::index, false, 2.0, 0.0,
		3.0, kCommon, "kScShadingChangeChannel = 2;", "2", "shader static const（通道索引）"),
	p1("kAccumulationChannel", G::shared, S::shaderConstant, D::index, false, 3.0, 0.0,
		3.0, kCommon, "kAccumulationChannel = 3;", "3", "shader static const（通道索引）"),
	p1("kDisocclusionDepthSeparationKsep", G::prepareReactivity, S::shaderConstant,
		D::smooth, false, 1.37e-05, 0.0, 1.0, kCommon,
		"kDisocclusionDepthSeparationKsep = 1.37e-05;", "1.37e-05", "shader static const"),
	p1("kThinFeatureLumaSimilarityThreshold", G::prepareReactivity, S::shaderConstant,
		D::hardGate, false, 0.9, 0.0, 1.0, kCommon,
		"kThinFeatureLumaSimilarityThreshold = 0.9;", "0.9", "shader static const"),
	p1("kThinFeatureLockMinStrength", G::prepareReactivity, S::shaderConstant, D::hardGate,
		false, 0.01, 0.0, 1.0, kCommon, "kThinFeatureLockMinStrength = 1.0 / 100.0;",
		"1.0 / 100.0", "shader static const"),
	p1("kAccumulationQuantizeScale", G::prepareReactivity, S::shaderConstant, D::quantize,
		false, 100.0, 1.0, 1000.0, kCommon, "kAccumulationQuantizeScale = 100.0;", "100.0",
		"shader static const（math_reactivity 与 accumulate initPassData 共用）"),
	p1("kMotionDivergenceVelocitySaturation", G::prepareReactivity, S::shaderConstant,
		D::kink, false, 10.0, 0.0, std::numeric_limits<double>::infinity(), kCommon,
		"kMotionDivergenceVelocitySaturation = 10.0;", "10.0", "shader static const"),
	p1("kLumaInstabilityVelocitySaturation", G::lumaInstability, S::shaderConstant,
		D::kink, false, 20.0, 0.0, std::numeric_limits<double>::infinity(), kCommon,
		"kLumaInstabilityVelocitySaturation = 20.0;", "20.0", "shader static const"),
	p1("kLumaInstabilityAccumulationThreshold", G::lumaInstability, S::shaderConstant,
		D::hardGate, false, 0.9, 0.0, 1.0, kCommon,
		"kLumaInstabilityAccumulationThreshold = 0.9;", "0.9", "shader static const"),
	p2("kMotionVectorTo4KScale", G::shared, S::shaderConstant, D::smooth, 3840.0, 2160.0,
		0.0, 100000.0, kCommon, "kMotionVectorTo4KScale = float2(3840.0, 2160.0);",
		"float2(3840.0, 2160.0)", "shader static const（2 分量）"),
	p3("kRgbToLumaWeights", G::shared, S::shaderConstant, D::smooth, 0.2126, 0.7152,
		0.0722, 0.0, 1.0, kCommon,
		"kRgbToLumaWeights = float3(0.2126, 0.7152, 0.0722);",
		"float3(0.2126, 0.7152, 0.0722)", "shader static const（3 分量）"),
	p1("kReconstructedDepthMvMinPx", G::prepareInputs, S::shaderConstant, D::smooth,
		false, 0.25, 0.0, 4.0, kCommon, "kReconstructedDepthMvMinPx = 0.25;", "0.25",
		"shader static const"),
	p1("kReconstructedDepthMvMaxPx", G::prepareInputs, S::shaderConstant, D::smooth,
		false, 0.75, 0.0, 4.0, kCommon, "kReconstructedDepthMvMaxPx = 0.75;", "0.75",
		"shader static const"),
	p1("kReconstructedDepthMvDepthScaleMeters", G::prepareInputs, S::shaderConstant,
		D::kink, false, 100.0, 1.0, std::numeric_limits<double>::infinity(), kCommon,
		"kReconstructedDepthMvDepthScaleMeters = 100.0;", "100.0", "shader static const"),
}};

// 累积/锐化共享数学常量和内联数值（accumulate_sharpen 及其 math 模块）。
constexpr std::array<UpscaleParamSpec, 20> kAccumSpecs{{
	p1("kUpscalerTonemapEpsilon", G::accumulateSharpen, S::shaderConstant, D::kink, false,
		6.10e-05, 0.0, 1.0, kCommon, "kUpscalerTonemapEpsilon = 6.10e-05;", "6.10e-05",
		"shader static const"),
	p1("kUpsampleLanczosWeightScale", G::accumulateSharpen, S::shaderConstant, D::smooth,
		false, 0.0625, 0.0, 1.0, kCommon,
		"kUpsampleLanczosWeightScale = 1.0 / 16.0;", "1.0 / 16.0", "shader static const"),
	p1("kAverageLanczosWeightPerFrame", G::accumulateSharpen, S::shaderConstant, D::smooth,
		false, 0.04625, 0.0, 1.0, kCommon,
		"kAverageLanczosWeightPerFrame = 0.74 * kUpsampleLanczosWeightScale;",
		"0.74 * kUpsampleLanczosWeightScale", "shader static const"),
	p1("kMaxKernelWeight", G::accumulateSharpen, S::shaderConstant, D::kink, false, 1.99,
		1.0, 4.0, kCommon, "kMaxKernelWeight = 1.99;", "1.99", "shader static const"),
	p1("kLowVelocityAccumulation", G::accumulateSharpen, S::shaderConstant, D::smooth,
		false, 0.15, 0.0, 1.0, kCommon, "kLowVelocityAccumulation = 0.15;", "0.15",
		"shader static const"),
	p1("kLockThreshold", G::accumulateSharpen, S::shaderConstant, D::kink, false, 1.0, 0.0,
		4.0, kCommon, "kLockThreshold = 1.0;", "1.0", "shader static const"),
	p1("kLockMax", G::accumulateSharpen, S::shaderConstant, D::kink, false, 2.0, 0.0, 4.0,
		kCommon, "kLockMax = 2.0;", "2.0", "shader static const"),
	p1("kRectificationCurveBias", G::accumulateSharpen, S::shaderConstant, D::smooth,
		false, -2.3, -10.0, 10.0, kCommon, "kRectificationCurveBias = -2.3;", "-2.3",
		"shader static const"),
	p1("kRectificationBoxVecMin", G::accumulateSharpen, S::shaderConstant, D::kink, false,
		1.193e-7, 0.0, 1.0, kCommon, "kRectificationBoxVecMin = 1.193e-7;", "1.193e-7",
		"shader static const"),
	p1("kLanczos2Pi", G::accumulateSharpen, S::shaderConstant, D::smooth, false,
		3.141592653589793, 3.0, 3.5, kCommon, "kLanczos2Pi = 3.141592653589793;",
		"3.141592653589793", "shader static const"),
	p1("kRcasLimit", G::rcas, S::shaderConstant, D::kink, false, 0.1875, 0.0, 0.25, kCommon,
		"kRcasLimit = 0.25 - (1.0 / 16.0);", "0.25 - (1.0 / 16.0)", "shader static const"),
	p1("accumulate.kernelBiasMinScale", G::accumulateSharpen, S::shaderConstant, D::smooth,
		false, 0.3, 0.0, 1.0, kAccumMath, "((1.0 + kernelBiasMax) * 0.3)", "0.3",
		"内联数值（computeKernelBias）"),
	p1("accumulate.kernelBiasDisocclusionScale", G::accumulateSharpen, S::shaderConstant,
		D::smooth, false, 0.5, 0.0, 1.0, kAccumMath, "params.fDisocclusion * 0.5", "0.5",
		"内联数值（computeKernelBiasWeight）"),
	p1("accumulate.kernelBiasHistoryScale", G::accumulateSharpen, S::shaderConstant,
		D::kink, false, 5.0, 0.0, 100.0, kAccumMath,
		"saturate(data.fHistoryWeight * 5.0)", "5.0", "内联数值（computeKernelBiasWeight）"),
	p1("accumulate.boxVecXScale", G::accumulateSharpen, S::shaderConstant, D::smooth,
		false, 1.7, 0.0, 10.0, kAccumMath, "float3(1.7, 1.0, 1.0)", "1.7",
		"内联数值（rectifyHistory）"),
	p1("accumulate.rectifyBoxScaleMax", G::accumulateSharpen, S::shaderConstant,
		D::smooth, false, 3.0, 0.0, 10.0, kAccumMath, "lerp(3.0, 1.0, boxScaleT)", "3.0",
		"内联数值（rectifyHistory）"),
	p1("accumulate.rectifyVelocityScaleMeters", G::accumulateSharpen, S::shaderConstant,
		D::kink, false, 20.0, 1.0, std::numeric_limits<double>::infinity(), kAccumMath,
		"saturate(params.f4KVelocity / 20.0)", "20.0", "内联数值（rectifyHistory）"),
	p1("accumulate.rectifyFarthestBias", G::accumulateSharpen, S::shaderConstant,
		D::kink, false, 0.75, 0.0, 1.0, kAccumMath,
		"saturate(0.75 - params.fFarthestDepthInMeters / 20.0)", "0.75",
		"内联数值（rectifyHistory）"),
	p1("accumulate.rectifyFarthestScaleMeters", G::accumulateSharpen, S::shaderConstant,
		D::kink, false, 20.0, 1.0, std::numeric_limits<double>::infinity(), kAccumMath,
		"params.fFarthestDepthInMeters / 20.0", "20.0", "内联数值（rectifyHistory）"),
	p1("accumulate.lockLifetimeScale", G::accumulateSharpen, S::shaderConstant, D::smooth,
		false, 0.1, 0.0, 1.0, kAccumMath, "(0.1 / jitterPhaseCount)", "0.1",
		"内联数值（updateLockStatus）"),
}};

// 其余 pass 的局部常量（index/阈值）与 reactivity 常量。
constexpr std::array<UpscaleParamSpec, 16> kLocalSpecs{{
	p1("luma_pyramid.logLumaSlot", G::lumaPyramid, S::shaderConstant, D::index, false, 0.0,
		0.0, 3.0, kLumaPyr, "kLumaLogLuma = 0;", "0", "shader static const（通道索引）"),
	p1("luma_pyramid.lumaSlot", G::lumaPyramid, S::shaderConstant, D::index, false, 1.0,
		0.0, 3.0, kLumaPyr, "kLumaLuma = 1;", "1", "shader static const（通道索引）"),
	p1("luma_pyramid.depthInMetersSlot", G::lumaPyramid, S::shaderConstant, D::index,
		false, 2.0, 0.0, 3.0, kLumaPyr, "kLumaDepthInMeters = 2;", "2",
		"shader static const（通道索引）"),
	p1("shading_change_pyramid.differenceSlot", G::shadingChangePyramid, S::shaderConstant,
		D::index, false, 0.0, 0.0, 3.0, kShadPyr, "kShadingDifference = 0;", "0",
		"shader static const（通道索引）"),
	p1("shading_change_pyramid.signSumSlot", G::shadingChangePyramid, S::shaderConstant,
		D::index, false, 1.0, 0.0, 3.0, kShadPyr, "kShadingSignSum = 1;", "1",
		"shader static const（通道索引）"),
	p1("shading_change_pyramid.mip0IndicatorSlot", G::shadingChangePyramid,
		S::shaderConstant, D::index, false, 2.0, 0.0, 3.0, kShadPyr,
		"kShadingMip0Indicator = 2;", "2", "shader static const（通道索引）"),
	p1("prepare.inputs.sampleOffsetCount", G::prepareInputs, S::shaderConstant, D::index,
		false, 9.0, 1.0, 9.0, kPrepIn, "const int2 sampleOffsets[9]", "9",
		"内联数组长度（9 邻域）"),
	p1("prepare.inputs.bilinearTapCount", G::prepareInputs, S::shaderConstant, D::index,
		false, 4.0, 1.0, 4.0, kPrepIn, "for (int i = 0; i < 4; ++i)", "4",
		"内联循环上界（4 tap）"),
	p1("reactivity.disocclusionTapCount", G::prepareReactivity, S::shaderConstant,
		D::index, false, 4.0, 1.0, 4.0, kPrepReact, "[MaxIters(4)]", "4",
		"内联循环上界（bilinear 4 tap）"),
	p1("reactivity.reactiveDilateRadius", G::prepareReactivity, S::shaderConstant,
		D::index, false, 1.0, 0.0, 2.0, kPrepReact,
		"for (int x = -1; x <= 1; ++x)", "1",
		"内联半径（3×3 max）"),
	p1("reactivity.thinFeatureSampleCount", G::prepareReactivity, S::shaderConstant,
		D::index, false, 9.0, 1.0, 9.0, kPrepReact, "const int sampleCount = 9;", "9",
		"内联常量（细特征 9 邻域）"),
	p1("reactivity.thinFeatureRejectMask0", G::prepareReactivity, S::shaderConstant,
		D::index, false, 23.0, 0.0, 511.0, kPrepReact, "0x17u", "0x17",
		"内联位掩码（细特征拒绝掩膜，与 0 比较用 bit）"),
	p1("reactivity.thinFeatureRejectMask1", G::prepareReactivity, S::shaderConstant,
		D::index, false, 45.0, 0.0, 511.0, kPrepReact, "0x2Du", "0x2D",
		"内联位掩码（细特征拒绝掩膜）"),
	p1("reactivity.thinFeatureRejectMask2", G::prepareReactivity, S::shaderConstant,
		D::index, false, 209.0, 0.0, 511.0, kPrepReact, "0xD1u", "0xD1",
		"内联位掩码（细特征拒绝掩膜）"),
	p1("reactivity.thinFeatureRejectMask3", G::prepareReactivity, S::shaderConstant,
		D::index, false, 417.0, 0.0, 511.0, kPrepReact, "0x1A1u", "0x1A1",
		"内联位掩码（细特征拒绝掩膜）"),
	p1("accumulate.historySampleTapRadius", G::accumulateSharpen, S::shaderConstant,
		D::index, false, 2.0, 1.0, 2.0, kAccumComp, "clampCoord(px, int2(2, 2), textureSize)", "2",
		"内联坐标（4×4 历史采样邻域）"),
}};

constexpr std::array<UpscaleParamSpec, 77> kAll = [] {
	std::array<UpscaleParamSpec, 77> out{};
	std::size_t i = 0;
	auto append = [&](const auto& table) {
		for (const auto& e : table) {
			if (i < out.size())
				out[i++] = e;
		}
	};
	append(kTunables);
	append(kCommonSpecs);
	append(kAccumSpecs);
	append(kLocalSpecs);
	return out;
}();

}  // namespace

std::span<const UpscaleParamSpec> upscaleParamSpecs() {
	return kAll;
}

const UpscaleParamSpec* findUpscaleParam(std::string_view name) {
	for (const auto& spec : kAll) {
		if (spec.name == name)
			return &spec;
	}
	return nullptr;
}

std::span<const UpscaleBackwardCompletenessSpec> upscaleBackwardCompletenessSpecs() {
	return kBackward;
}

const UpscaleBackwardCompletenessSpec* findUpscaleBackwardCompleteness(std::string_view name) {
	for (const auto& spec : kBackward) {
		if (spec.name == name)
			return &spec;
	}
	return nullptr;
}

bool upscaleParamInDomain(const UpscaleParamSpec& spec, double value) {
	if (!std::isfinite(value))
		return false;
	return value >= spec.domainMin && value <= spec.domainMax;
}

}  // namespace Knodax
