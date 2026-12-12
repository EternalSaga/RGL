export module scene_param_mirror;

import rlstd;
import param_value;       // RgParamValue（同在 rlbase，无反向依赖）
import scene_context;     // SceneEnv（hot 镜像的一半）
import runtime_config;    // SsrTuning / WaterTuning（hot 镜像的另一半）

// hot 参数 → 运行时镜像的**唯一映射表**（S5 最后一刀）。
//
// ## 为什么独立成模块（拆的判据 = 输入输出类型 + 失效形态）
// 输入只有 (node, param, RgParamValue)，输出只有三枚 ctx 结构体的字段；不碰 service、
// 队列、图、RPC。失效形态 = 「改了参数但画面没动」（漏映射 / 写错字段），与 service 的
// 「换错版本、漏 ticket」完全不同轴。零设备 ⟹ rlbase（与 scene_param_defaults 相邻但职责
// 不同：那枚管出厂默认值，本枚管运行期写入落点）。
// 🔴 未知 hot 参数直接抛异常：目录新增一条 hot 参数而这里没加 = 启动期/测试红，不许静默 no-op。

namespace RGL {

namespace {

/** 一条 hot 参数的镜像落点（与 SceneEnv/SsrTuning 字段名同名）。 */
enum class Target : uint8_t {
	taaFeedback,
	taaJitterScale,
	taaBaseSpace,
	taaReprojection,
	aoStrength,
	maxDistanceRadii,
	thicknessPx,
	biasPx,
	blurScale,
	waterLevel,
	waterWaveScale,
	waterWaveSpeed,
	waterNormalStrength,
	waterRefraction,
	waterAbsorptionDistance,
	waterF0,
	waterDepthScale,
	waterFoamDepth,
	waterFoamStrength,
	count,
};

/** 映射表的一行：(节点, 参数) → 目标字段 + 读取哪枚 RgParamValue 成员。 */
struct HotMapping {
	std::string_view node;
	std::string_view param;
	Target target;
	bool boolean;
};

constexpr HotMapping kHotMappings[] = {
	{"aa", "temporal.feedback", Target::taaFeedback, false},
	{"aa", "temporal.jitter_scale", Target::taaJitterScale, false},
	{"aa", "temporal.base_space", Target::taaBaseSpace, true},
	{"aa", "temporal.reprojection", Target::taaReprojection, true},
	{"ao", "strength", Target::aoStrength, false},
	{"ssr", "max_distance_radii", Target::maxDistanceRadii, false},
	{"ssr", "thickness_px", Target::thicknessPx, false},
	{"ssr", "bias_px", Target::biasPx, false},
	{"ssr", "blur_scale", Target::blurScale, false},
	{"water", "level", Target::waterLevel, false},
	{"water", "waveScale", Target::waterWaveScale, false},
	{"water", "waveSpeed", Target::waterWaveSpeed, false},
	{"water", "normalStrength", Target::waterNormalStrength, false},
	{"water", "refraction", Target::waterRefraction, false},
	{"water", "absorptionDistance", Target::waterAbsorptionDistance, false},
	{"water", "f0", Target::waterF0, false},
	{"water", "depthScale", Target::waterDepthScale, false},
	{"water", "foamDepth", Target::waterFoamDepth, false},
	{"water", "foamStrength", Target::waterFoamStrength, false},
};

/** 按 (node, param) 查映射；未命中 = 目录新增了 hot 参数而本表没跟上。 */
const HotMapping* findMapping(std::string_view node, std::string_view param) {
	for (const auto& entry : kHotMappings)
		if (entry.node == node && entry.param == param)
			return &entry;
	return nullptr;
}

}  // namespace

/** 目录里的这条 hot 参数是否有运行期镜像落点（测试用它做目录全覆盖对账）。 */
export [[nodiscard]] bool isHotParamMapped(std::string_view node, std::string_view param) {
	return findMapping(node, param) != nullptr;
}

/**
 * 把一条 hot 参数写进运行时镜像。调用方必须只对 `effect == hot` 的参数调用。
 * @throws std::logic_error 映射表里没有这条参数（响亮的启动期/测试红，绝不静默忽略）
 */
export void applyHotParam(std::string_view node, const RgParamValue& value,
	SceneEnv& env, SsrTuning& tuning, WaterTuning& water) {
	const HotMapping* mapping = findMapping(node, value.name);
	if (!mapping)
		throw std::logic_error("hot 参数没有运行时镜像映射: " + std::string{node} + "."
			+ std::string{value.name});
	const float number = static_cast<float>(value.number);
	switch (mapping->target) {
	case Target::taaFeedback:    env.taaFeedback = number; return;
	case Target::taaJitterScale: env.taaJitterScale = number; return;
	case Target::taaBaseSpace:   env.taaBaseSpace = value.boolean; return;
	case Target::taaReprojection:env.taaReprojection = value.boolean; return;
	case Target::aoStrength:     env.aoStrength = number; return;
	case Target::maxDistanceRadii: tuning.maxDistanceRadii = number; return;
	case Target::thicknessPx:    tuning.thicknessPx = number; return;
	case Target::biasPx:         tuning.biasPx = number; return;
	case Target::blurScale:      tuning.blurScale = number; return;
	case Target::waterLevel:     water.level = number; return;
	case Target::waterWaveScale: water.waveScale = number; return;
	case Target::waterWaveSpeed: water.waveSpeed = number; return;
	case Target::waterNormalStrength: water.normalStrength = number; return;
	case Target::waterRefraction: water.refraction = number; return;
	case Target::waterAbsorptionDistance: water.absorptionDistance = number; return;
	case Target::waterF0:        water.f0 = number; return;
	case Target::waterDepthScale: water.depthScale = number; return;
	case Target::waterFoamDepth: water.foamDepth = number; return;
	case Target::waterFoamStrength: water.foamStrength = number; return;
	case Target::count: break;
	}
	throw std::logic_error("hot 参数映射表的 target 未接上: " + std::string{node} + "."
		+ std::string{value.name});
}

}  // namespace RGL
