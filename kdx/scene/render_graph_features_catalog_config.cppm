/**
 * render_graph_features:catalog_config —— 配置 → 图意图 + 节点参数 schema（S0 目录的配置映射分区）。
 *
 * ## 为什么是一条缝（判据 = 职责边界，不是文件余量）
 *
 * 本分区是三块里唯一**吃配置结构体**（RuntimeConfig / ShadowConfig）的部分：
 * `builtinIntent` 把配置枚举映射成语义档与正交特性，`addNodeParamSchemas` 把配置结构体的
 * 默认实例变成节点参数 schema 的默认值（不抄数字）。而留在 :catalog 的是纯目录数据
 * （语义槽 / 实现组 / 实现清单 / base 名字）。失效形态不同轴：这里错 = 配置到图的映射漂了
 * （参数默认值抄错、门映射错）；:catalog 错 = 目录申报漏/多、resolver 认不到实现。
 *
 * 触发点 = P2 图形侧给 :catalog 加 VFX 目录条目后实测 498/500 代码行，按职责把「配置映射 +
 * 参数 schema」整体搬出，不压行数不找空位（先例 = :catalog_names 的同类拆法）。
 * 搬移性质：函数体与注释逐字原样，唯一改动 = `addNodeParamSchemas` 加 export 前缀
 * （跨分区调用），以及 `WaterParamField` / `kWaterParamFields` 随两枚消费者一起搬走。
 */

module render_graph_features:catalog_config;

import render_graph_features;  // RgFeatureCatalog / RgGraphState / RgParamDesc / RgNodeParamSchema
import kdxstd;
import runtime_config;         // RuntimeConfig / AaMode（builtinIntent 的配置映射）
import shadow_config;          // ShadowConfig / ShadowMode / ContactShadowMode / PointShadowMode
import scene_param_defaults;   // aa / ao 节点参数默认值的唯一真相源（不抄数字）

namespace Knodax {

/**
 * water 参数表：schema 声明与 builtinIntent 种值共用同一份名字 + 成员指针。
 * 两处各抄一份名字 = 第二个真相源（schema 叫 foamDepth、种值时叫 foam_depth 也不会报错）。
 * 只收标量：RgParamType 没有 vec3，四个颜色数组仍只在 WaterTuning 里。
 */
struct WaterParamField {
	std::string_view name;      ///< 参数名（schema / 图状态 / Lua 共用）
	float WaterTuning::* member;///< WaterTuning 字段（默认值与当前值都从这里取）
	std::string_view unit;     ///< 单位（可空；只进 schema 文档面）
};

constexpr WaterParamField kWaterParamFields[] = {
	{"level", &WaterTuning::level, "m"},
	{"waveScale", &WaterTuning::waveScale, "rad/m"},
	{"waveSpeed", &WaterTuning::waveSpeed, "rad/s"},
	{"normalStrength", &WaterTuning::normalStrength, ""},
	{"refraction", &WaterTuning::refraction, ""},
	{"absorptionDistance", &WaterTuning::absorptionDistance, ""},
	{"f0", &WaterTuning::f0, ""},
	{"depthScale", &WaterTuning::depthScale, "m"},
	{"foamDepth", &WaterTuning::foamDepth, "m"},
	{"foamStrength", &WaterTuning::foamStrength, ""},
};

/**
 * S1b 节点参数 schema 第一版：只收有真实配置来源的节点。
 * 默认值从配置结构体的默认实例读（不抄数字：抄一次漂一次）；GI 有跨参数约束、
 * tonemap 没有 base-node 存储，两族等后续刀再做。
 */
void addNodeParamSchemas(RgFeatureCatalog& catalog) {
	const ShadowConfig shadowDefaults;
	const RuntimeConfig runtimeDefaults;
	const auto numeric = [](std::string name, RgParamType type, double min, double max,
			double value, bool bounded, std::string unit, RgParamEffect effect) {
		return RgParamDesc{.name = std::move(name), .type = type, .minValue = min,
			.maxValue = max, .defaultValue = value, .effect = effect,
			.unit = std::move(unit), .bounded = bounded};
	};
	const auto boolean = [](std::string name, bool value, RgParamEffect effect) {
		return RgParamDesc{.name = std::move(name), .type = RgParamType::boolean,
			.effect = effect, .defaultBoolean = value};
	};

	catalog.nodeParams.push_back(RgNodeParamSchema{.node = "shadow.quality",
		.slot = "shadow.quality",
		.params = {
			numeric("soft.sun_degrees", RgParamType::floating, 0.0, 5.0,
				shadowDefaults.pcss.sunDegrees, true, "°", RgParamEffect::reload),
			numeric("soft.search_radius", RgParamType::floating, 1.0, 64.0,
				shadowDefaults.pcss.searchRadius, true, "atlas texels", RgParamEffect::reload),
			numeric("soft.max_penumbra", RgParamType::floating, 1.0, 64.0,
				shadowDefaults.pcss.maxPenumbra, true, "atlas texels", RgParamEffect::reload),
			numeric("soft.min_footprint_texels", RgParamType::floating, 0.0, 64.0,
				shadowDefaults.pcss.minFootprintTexels, true, "atlas texels",
				RgParamEffect::reload),
			numeric("izb.grid", RgParamType::integer, 64.0, 2048.0,
				static_cast<double>(shadowDefaults.izbGrid), true, "cells",
				RgParamEffect::reload)},
		.effect = RgParamEffect::reload});

	catalog.nodeParams.push_back(RgNodeParamSchema{.node = "aa", .slot = "aa",
		.params = {
			numeric("temporal.feedback", RgParamType::floating, 0.0, 0.0,
				kSceneTaaFeedback, false, "", RgParamEffect::hot),
			numeric("temporal.jitter_scale", RgParamType::floating, 0.0, 0.0,
				kSceneTaaJitterScale, false, "", RgParamEffect::hot),
			boolean("temporal.base_space", kSceneTaaBaseSpace, RgParamEffect::hot),
			boolean("temporal.reprojection", kSceneTaaReprojection, RgParamEffect::hot)},
		.effect = RgParamEffect::hot});

	catalog.nodeParams.push_back(RgNodeParamSchema{.node = "ao", .slot = "ao",
		.params = {numeric("strength", RgParamType::floating, 0.0, 0.0,
			kSceneAoStrength, false, "", RgParamEffect::hot)},
		.effect = RgParamEffect::hot});

	// ssr 是正交实现（没有语义槽）：按实现 id 存进 RgFeatureState.params。
	catalog.nodeParams.push_back(RgNodeParamSchema{.node = "ssr", .slot = "",
		.params = {
			numeric("max_distance_radii", RgParamType::floating, 0.0, 0.0,
				runtimeDefaults.ssr.maxDistanceRadii, false, "scene radii", RgParamEffect::hot),
			numeric("thickness_px", RgParamType::floating, 0.0, 0.0,
				runtimeDefaults.ssr.thicknessPx, false, "px", RgParamEffect::hot),
			numeric("bias_px", RgParamType::floating, 0.0, 0.0,
				runtimeDefaults.ssr.biasPx, false, "px", RgParamEffect::hot),
			numeric("blur_scale", RgParamType::floating, 0.0, 0.0,
				runtimeDefaults.ssr.blurScale, false, "px", RgParamEffect::hot)},
		.effect = RgParamEffect::hot});

	// water 是正交实现：参数进 RgFeatureState.params，plan 经 RgPlanInput 读取。
	// 全部 hot（只写 scene data）、bounded=false（上下界未定，不抄数字）。
	std::vector<RgParamDesc> waterParams;
	for (const WaterParamField& field : kWaterParamFields)
		waterParams.push_back(numeric(std::string{field.name}, RgParamType::floating, 0.0, 0.0,
			runtimeDefaults.water.*field.member, false, std::string{field.unit},
			RgParamEffect::hot));
	catalog.nodeParams.push_back(RgNodeParamSchema{.node = "water", .slot = "",
		.params = std::move(waterParams), .effect = RgParamEffect::hot});

	// 阶段 4 切片 2：`upscale.train`（dev-only 正交实现）的形态参数 = `loss` 枚举
	// （l2 / l2_temporal）。graph 生效档（换 loss 形态需重编图）；schema 让
	// `storedParamsForFeature` 取到 builtinIntent 种入的 params → plan 据此分支。
	catalog.nodeParams.push_back(RgNodeParamSchema{.node = "upscale.train", .slot = "",
		.params = {
			RgParamDesc{.name = "loss", .type = RgParamType::enumeration,
				.effect = RgParamEffect::graph, .defaultText = "l2",
				.choices = {"l2", "l2_temporal"}},
			// 阶段 3 P3：rcas adjoint 段走 MathRecipe materializer（默认 false = 手写参考臂）。
			RgParamDesc{.name = "rcas_recipe", .type = RgParamType::boolean,
				.effect = RgParamEffect::graph, .defaultBoolean = false}},
		.effect = RgParamEffect::graph});
}

/**
 * 实时 GI 生产段的三个子门（目录 requiresFeatures = {gi.realtime}）注入正交状态。
 *
 * 三条的字面注入保持原样（源树判据 `tests/test_restir_gi.cppm` 逐字找这三行）。
 * 🔴 显式 `gi_producer = "ssgi"` 时把它们关掉：它们是实时链的子特性，SSGI 是互斥的
 * 单生产者（Gi 槽）——而默认 runtime.lua 里 `rtgi.realtime=true` 连带
 * `denoise_shape/denoise_split_tail=true`，若照原样保持 enabled 会被选路判
 * `missingFeature` 导致 `gi_producer="ssgi"` 开箱即拒。只对**显式 ssgi** 关（auto/baked
 * 仍保留原拒绝语义，`S3c compileFeatures：denoise_shape 而 realtime 假` 那条单测钉着）。
 * 抽成函数 = builtinIntent 的认知复杂度红线（展开 3 个分支会超 15）。
 * @param state   正交状态载体（追加三条 feature）
 * @param runtime 运行配置（三枚配置开关 + gi_producer 显式档）
 */
void addRtgiRealtimeSubFeatures(RgGraphState& state, const RuntimeConfig& runtime) {
	auto feature = [&](std::string id, bool enabled) {
		state.orthogonal.push_back(RgFeatureState{.id = std::move(id), .enabled = enabled});
	};
	feature("rtgi.restir_spatial", runtime.rtgiRestirSpatial);
	feature("rtgi.denoise_shape", runtime.rtgiDenoiseShape);
	feature("rtgi.denoise_split_tail", runtime.rtgiDenoiseSplitTail);
	if (runtime.giProducer == "ssgi") {
		for (RgFeatureState& f : state.orthogonal)
			if (f.id == "rtgi.restir_spatial" || f.id == "rtgi.denoise_shape"
				|| f.id == "rtgi.denoise_split_tail")
				f.enabled = false;
	}
}

/** GI 单生产者槽的语义档（auto 派生 + 显式直用；builtinIntent 与 hi_z 自动拉起共用）。 */
std::string giProducerChoice(const RuntimeConfig& runtime) {
	return runtime.giProducer == "auto"
		? std::string{runtime.rtgiRealtime ? "realtime" : "baked"} : runtime.giProducer;
}

/** DI 单生产者槽的语义档（auto 派生 + 显式直用；builtinIntent 与 hi_z 自动拉起共用）。 */
std::string diProducerChoice(const RuntimeConfig& runtime) {
	return runtime.diProducer == "auto"
		? std::string{runtime.rtgiDi ? "restir" : "raster"} : runtime.diProducer;
}

/**
 * 三个单生产者槽（ao / gi / di）的配置字符串 → 语义档映射（builtinIntent 抽出的
 * 认知复杂度缝；职责 = 单生产者槽选路，三枚 auto 派生规则同住一处）。
 * 顺序须与 catalog.intentSlots 一致（ao → gi → di），builtinIntent 在同一点调用它。
 * @param state 艺术意图（追加 intent 项）
 * @param runtime 运行配置（ao_producer / gi_producer / di_producer + auto 派生源门）
 */
void addProducerIntentSlots(RgGraphState& state, const RuntimeConfig& runtime) {
	auto intent = [&](std::string slot, std::string choice) {
		state.intent.push_back(
			RgIntentSlotState{.slot = std::move(slot), .choice = std::move(choice)});
	};
	// AO 单生产者槽：ao_producer 选 "ray"（RTAO）或 "gtao"（屏幕空间 GTAO，docs/ssgi_gtao_plan.md §6）。
	// 旧 `ao.mode` 双通道选路已删且绝不复活；语义档名与配置串同拼写只是巧合，映射仍显式写。
	intent("ao", runtime.aoProducer == "gtao" ? "gtao" : "ray");
	// GI 单生产者槽（docs/ssgi_gtao_plan.md §6）：gi_producer="auto" 保持既有 rtgi.realtime
	// 映射（100% 兼容）；显式值直接用（非法值已在配置解析期 fail-fast）。
	intent("gi", giProducerChoice(runtime));
	// DI 单生产者槽（docs/raster_di_plan.md 阶段 0）：di_producer="auto" 保持 rtgi.di 映射
	//（100% 兼容既有配置）；显式值直接用（非法值已在配置解析期 fail-fast）。
	intent("di", diProducerChoice(runtime));
}

/**
 * 把配置来源的节点/槽参数种进正交状态（water 标量 + `upscale.train` 的 loss 形态参数）。
 * 抽成函数 = `builtinIntent` 的认知复杂度红线（展开 3 个分支会超 15）。
 */
void seedOrthogonalParams(RgGraphState& state, const RuntimeConfig& runtime,
	bool trainingActive, bool trainingTemporalLoss) {
	for (RgFeatureState& entry : state.orthogonal) {
		if (entry.id == "water") {
			// W3：water 的标量参数从 RuntimeConfig 种进图状态（名字/成员与 schema 同一份表）。
			for (const WaterParamField& field : kWaterParamFields)
				entry.params.push_back(RgParamValue{.name = std::string{field.name},
					.number = static_cast<double>(runtime.water.*field.member)});
		} else if (entry.id == "upscale.train" && trainingActive) {
			// 阶段 4 切片 2/3a：`loss` 文本参数决定训练图形态（l2 = 9 pass/17 附件逐位不变；
			// l2_temporal = 追加时域输入上传 / temporal_dloss / 时间维 warp 转置 adjoint 三
			// pass / prev-out commit = 16 pass/25 附件）。
			entry.params.push_back(RgParamValue{.name = "loss",
				.text = trainingTemporalLoss ? "l2_temporal" : "l2"});
		}
	}
}

/** 配置枚举 → 语义档的映射（声明与契约见主接口）。 */
RgGraphState builtinIntent(const RuntimeConfig& runtime, const ShadowConfig& shadow,
	bool diagnosticsPicking, bool sceneHasTransmission, bool diagnosticsMaterialDebug,
	bool trainingActive, bool trainingTemporalLoss, std::string preset) {
	RgGraphState state;
	state.preset = std::move(preset);
	// 图级反向单开关：由现有 trainingActive（子系统已声明 + training.lua enabled）唯一种入；
	// 推断 = false（零训练节点/附件），过渡期训练图结构不变（只多这一枚可读开关）。
	state.backprop = trainingActive;
	auto intent = [&](std::string slot, std::string choice) {
		state.intent.push_back(
			RgIntentSlotState{.slot = std::move(slot), .choice = std::move(choice)});
	};
	auto feature = [&](std::string id, bool enabled) {
		state.orthogonal.push_back(RgFeatureState{.id = std::move(id), .enabled = enabled});
	};

	switch (shadow.mode) {
		case ShadowMode::none: intent("shadow.quality", "none"); break;
		case ShadowMode::csm: intent("shadow.quality", "hard"); break;
		case ShadowMode::pcss: intent("shadow.quality", "soft"); break;
		case ShadowMode::evssm: intent("shadow.quality", "very_soft"); break;
	}
	switch (runtime.aa) {
		case AaMode::off: intent("aa", "off"); break;
		case AaMode::taa: intent("aa", "aa"); break;
		case AaMode::fsr: intent("aa", "upscale"); break;
	}
	addProducerIntentSlots(state, runtime);
	switch (shadow.contactShadow) {
		case ContactShadowMode::off: intent("contact_shadow", "off"); break;
		case ContactShadowMode::screenSpace: intent("contact_shadow", "screen"); break;
		case ContactShadowMode::rayTraced: intent("contact_shadow", "ray"); break;
	}
	switch (shadow.pointShadows) {
		case PointShadowMode::off: intent("point_shadows", "off"); break;
		case PointShadowMode::rt: intent("point_shadows", "ray"); break;
		// I2 Phase 1c：新三档各有自己的意图名；evssm/hybrid 的 EVSSM 附件/pass 在 Phase 3 接，
		// 在那之前它们的 plan 仍落共用的 point_shadow pass（有影胜过静默无影）。
		case PointShadowMode::rtSsp: intent("point_shadows", "rt_ssp"); break;
		case PointShadowMode::evssm: intent("point_shadows", "evssm"); break;
		case PointShadowMode::hybrid: intent("point_shadows", "hybrid"); break;
	}

	feature("ssr", runtime.ssrEnabled);
	// 共享 Hi-Z 深度金字塔的按需自动拉起：GTAO trace / SSGI trace / di.raster Tiled 光源剔除
	// 都读 hi_z（也是它们的 requiresFeatures 前置，缺它 resolver 会判 missingFeature）。
	const std::string giChoice = giProducerChoice(runtime);
	const std::string diChoice = diProducerChoice(runtime);
	feature("hi_z", runtime.hiZ || runtime.aoProducer == "gtao"
		|| giChoice == "ssgi" || diChoice == "raster");
	feature("water", runtime.water.enabled);
	feature("bloom", runtime.bloom.enabled);
	// VFX 粒子（P2 图形侧）：创建期门 `vfx.enabled`，默认关 = plan 不跑、图里没有 vfx pass、
	// 不领附件、不建节点体条目 ⟹ 结构性逐位不变（与 water/bloom 同一条门语义）。
	feature("vfx", runtime.vfx.enabled);
	// P2b：标准透射由**场景资产事实**自动激活（任意 primitive transmission > 0），没有强制关
	// 特性门（用户 2026-12-17 拍板：不做特性关/开 A/B 配对臂）。false = 图里不插 transmission_copy、
	// 不领 transmission_color、透明段条目绑白纹理槽 ⟹ 默认场景逐位不变。
	feature("material.transmission", sceneHasTransmission);
	// 阶段 3B-2a：dev-only 训练图特性（`upscale.train`）只在训练子系统声明且训练模式激活
	// 时进入意图；requiresFeatures=aa.fsr + requiresCapabilities=upscaleTraining 由
	// computeFeatureActivation/resolver 双重裁决（子系统未声明/能力缺 = 结构化拒绝）。
	feature("upscale.train", trainingActive);
	// 速度场：显式 gi_producer="ssgi" 时自动拉起（V16：aa=off 下 SSGI 时域累积要 MV；
	// 与上面 hi_z 按需拉起同一条）——否则 gi.ssgi 的 requiresFeatures="velocity" 会在
	// 手动构造的 RuntimeConfig（测试/探针不跑 deriveVelocityField）上直接 missingFeature。
	feature("velocity", runtime.velocityField || giChoice == "ssgi");
	feature("velocity_skinned", runtime.velocityObjectMotion);
	feature("ao_apply", runtime.aaWantsFsr());
	feature("shadow.izb", shadow.izb);
	feature("rtgi.bake", true);  // RT 设备能力是硬前置（旧 rtgi.enabled 配置门已删）
	feature("rtgi.dynamic_tlas", runtime.rtgiDynamicTlas);  // S4b-1：正交开关同族映射
	// S4b-3b：meshlet 资产与逐簇剔除两道门都开才请求图内 cull pass（单项开 = 无消费者 /
	// 无产物，状态里这枚 active 特性不出现）。终图还叠加「服务在场且 itemCount>0」的运行期
	// 事实（见 main:meshlet_graph）——这里只映射配置意图，不做设备/装配裁决。
	feature("meshlet_cull", runtime.meshletAssets && runtime.meshletCull);
	// S3a：三个分支门进正交状态（无 plan，只作 `planRtgiTrace` 的输入）。它们是**实时 GI
	// 生产段**的子门；非实时 GI 生产者时不启用（判据与理由 → addRtgiRealtimeSubFeatures）。
	addRtgiRealtimeSubFeatures(state, runtime);
	// S1b：诊断开关不是艺术意图（进程级注入、不落盘），但图内归属/报告需要两枚正交项在 state
	// 里，所以无论开关真假都追加；highlight 也跟着 picking 同门（两者今天共用 diagnostics.picking）。
	feature("diagnostics.picking", diagnosticsPicking);
	feature("diagnostics.highlight", diagnosticsPicking);
	// A3d-1：材质标定 debug 视图（默认关 = 图里没有 material_debug pass/附件）。
	feature("diagnostics.material_debug", diagnosticsMaterialDebug);
	// 参数种子住独立 helper（water 标量 + upscale.train loss 形态；控 builtinIntent 复杂度）。
	seedOrthogonalParams(state, runtime, trainingActive, trainingTemporalLoss);
	return state;
}

}  // namespace Knodax
