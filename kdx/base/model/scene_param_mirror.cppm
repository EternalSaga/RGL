export module scene_param_mirror;

import kdxstd;
import param_value;       // RgParamValue（同在 kdxbase，无反向依赖）
import scene_context;     // SceneEnv（hot 镜像的一半）
import runtime_config;    // SsrTuning / WaterTuning（hot 镜像的另一半）

// hot 参数 → 运行时镜像的**唯一映射表**（S5 最后一刀）。
//
// ## 为什么独立成模块（拆的判据 = 输入输出类型 + 失效形态）
// 输入只有 (node, param, RgParamValue)，输出只有三枚 ctx 结构体的字段；不碰 service、
// 队列、图、RPC。失效形态 = 「改了参数但画面没动」（漏映射 / 写错字段），与 service 的
// 「换错版本、漏 ticket」完全不同轴。零设备 ⟹ kdxbase（与 scene_param_defaults 相邻但职责
// 不同：那枚管出厂默认值，本枚管运行期写入落点）。
// 🔴 未知 hot 参数直接抛异常：目录新增一条 hot 参数而这里没加 = 启动期/测试红，不许静默 no-op。

namespace Knodax {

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
	bool material;  ///< 改这一枚是否改变材质/水面外观（== 材质修订号 bump 的判据）
};

constexpr HotMapping kHotMappings[] = {
	{"aa", "temporal.feedback", Target::taaFeedback, false, false},
	{"aa", "temporal.jitter_scale", Target::taaJitterScale, false, false},
	{"aa", "temporal.base_space", Target::taaBaseSpace, true, false},
	{"aa", "temporal.reprojection", Target::taaReprojection, true, false},
	{"ao", "strength", Target::aoStrength, false, false},
	{"ssr", "max_distance_radii", Target::maxDistanceRadii, false, false},
	{"ssr", "thickness_px", Target::thicknessPx, false, false},
	{"ssr", "bias_px", Target::biasPx, false, false},
	{"ssr", "blur_scale", Target::blurScale, false, false},
	{"water", "level", Target::waterLevel, false, true},
	{"water", "waveScale", Target::waterWaveScale, false, true},
	{"water", "waveSpeed", Target::waterWaveSpeed, false, true},
	{"water", "normalStrength", Target::waterNormalStrength, false, true},
	{"water", "refraction", Target::waterRefraction, false, true},
	{"water", "absorptionDistance", Target::waterAbsorptionDistance, false, true},
	{"water", "f0", Target::waterF0, false, true},
	{"water", "depthScale", Target::waterDepthScale, false, true},
	{"water", "foamDepth", Target::waterFoamDepth, false, true},
	{"water", "foamStrength", Target::waterFoamStrength, false, true},
};

/** 按 (node, param) 查映射；未命中 = 目录新增了 hot 参数而本表没跟上。 */
const HotMapping* findMapping(std::string_view node, std::string_view param) {
	for (const auto& entry : kHotMappings)
		if (entry.node == node && entry.param == param)
			return &entry;
	return nullptr;
}

/** 写入字段并回「值是否真的变了」（同值重复 apply 不触发材质换代）。 */
template <typename T, typename U>
bool assignIfChanged(T& field, const U& next) {
	if (field == next)
		return false;
	field = next;
	return true;
}

}  // namespace

/** 目录里的这条 hot 参数是否有运行期镜像落点（测试用它做目录全覆盖对账）。 */
export [[nodiscard]] bool isHotParamMapped(std::string_view node, std::string_view param) {
	return findMapping(node, param) != nullptr;
}

/**
 * 把一条 hot 参数写进运行时镜像。调用方必须只对 `effect == hot` 的参数调用。
 * 值真的变化且该参数属于材质/水面外观时，经 `materialEpoch`（可空）推进材质修订号；
 * 同值重复 apply 不推进（只在值实际变化时 bump）。
 * @param node          参数节点名（"aa"/"ao"/"ssr"/"water"）
 * @param value         参数值（名字 + 数值/布尔）
 * @param env           SceneEnv 镜像（aa/ao 落点）
 * @param tuning        SsrTuning 镜像（ssr 落点）
 * @param water         WaterTuning 镜像（水面材质外观落点）
 * @param materialEpoch 可空材质修订号 ctx 指针；非空且 material 参数值变化时 bump
 * @return true = 字段值真的发生了变化（false = 同值 no-op）
 * @throws std::logic_error 映射表里没有这条参数（响亮的启动期/测试红，绝不静默忽略）
 */
export bool applyHotParam(std::string_view node, const RgParamValue& value,
	SceneEnv& env, SsrTuning& tuning, WaterTuning& water,
	MaterialEpoch* materialEpoch = nullptr) {
	const HotMapping* mapping = findMapping(node, value.name);
	if (!mapping)
		throw std::logic_error("hot 参数没有运行时镜像映射: " + std::string{node} + "."
			+ std::string{value.name});
	const float number = static_cast<float>(value.number);
	bool changed = false;
	switch (mapping->target) {
	case Target::taaFeedback:    changed = assignIfChanged(env.taaFeedback, number); break;
	case Target::taaJitterScale: changed = assignIfChanged(env.taaJitterScale, number); break;
	case Target::taaBaseSpace:   changed = assignIfChanged(env.taaBaseSpace, value.boolean); break;
	case Target::taaReprojection:changed = assignIfChanged(env.taaReprojection, value.boolean); break;
	case Target::aoStrength:     changed = assignIfChanged(env.aoStrength, number); break;
	case Target::maxDistanceRadii: changed = assignIfChanged(tuning.maxDistanceRadii, number); break;
	case Target::thicknessPx:    changed = assignIfChanged(tuning.thicknessPx, number); break;
	case Target::biasPx:         changed = assignIfChanged(tuning.biasPx, number); break;
	case Target::blurScale:      changed = assignIfChanged(tuning.blurScale, number); break;
	case Target::waterLevel:     changed = assignIfChanged(water.level, number); break;
	case Target::waterWaveScale: changed = assignIfChanged(water.waveScale, number); break;
	case Target::waterWaveSpeed: changed = assignIfChanged(water.waveSpeed, number); break;
	case Target::waterNormalStrength: changed = assignIfChanged(water.normalStrength, number); break;
	case Target::waterRefraction: changed = assignIfChanged(water.refraction, number); break;
	case Target::waterAbsorptionDistance: changed = assignIfChanged(water.absorptionDistance, number); break;
	case Target::waterF0:        changed = assignIfChanged(water.f0, number); break;
	case Target::waterDepthScale: changed = assignIfChanged(water.depthScale, number); break;
	case Target::waterFoamDepth: changed = assignIfChanged(water.foamDepth, number); break;
	case Target::waterFoamStrength: changed = assignIfChanged(water.foamStrength, number); break;
	case Target::count:
		throw std::logic_error("hot 参数映射表的 target 未接上: " + std::string{node} + "."
			+ std::string{value.name});
	}
	if (changed && mapping->material)
		bumpMaterialEpoch(materialEpoch);
	return changed;
}

}  // namespace Knodax
