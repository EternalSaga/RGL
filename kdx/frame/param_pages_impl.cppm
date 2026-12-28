module;
#include <entt/entt.hpp>  // registry ctx/view（分区实现单元同 GMF）
#include <glm/glm.hpp>    // glm::vec3/vec4（控件颜色写通道）

module param_pages:impl;

import param_pages;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import param_registry;        // ParamPage 条目结构
import asset_table;           // AssetTable/MaterialAsset（材质写通道）
import param_semantics_generated;  // 面板控件语义元数据（label/range/speed，批 10.6）
import ecs;               // SelectedObject ctx
import scene_context;     // Light / MaterialRef / SceneEnv 组件与 ctx
import runtime_config;    // SsrTuning ctx（hot 镜像的另一半）
import scene_param_mirror;  // applyHotParam（/param 的 ao/TAA 写入走同一映射，不另建第二套）
import param_value;    // RgParamValue（hot 写入载荷；与镜像表同一枚值类型）
import render_graph_editor_service;  // 水面 pass 运行期开关（setFeatureEnabled 提交）
import render_graph_features;        // RgFeatureState（开关读面）
import kdxlogger;                     // 队列满时点名（不静默吞点击）

namespace Knodax {

/** 材质五参数控件块（批 10.2c 材质页 / 批 10.5 "选中"页共用；调用方保证
 *  matId < assets.materialSize()）。写通道 = getMaterialMut（renderListSystem 每帧
 *  读本表写 ObjectDraw = 下一帧生效）；材质表仅注册期增长 = 引用地址稳定。
 *  写入口只在值实际变化时 `bumpMaterialEpoch(rg)`（重复同值拖动不误报材质换代）。
 *  语义（label/range/speed）= param_semantics_generated（批 10.6，数据源
 *  kdx/param_semantics.json）——本函数只留写入通道。 */
void appendMaterialControls(ParamPage& page, Knodax::AssetTable& assets, uint32_t matId,
	entt::registry& rg) {
	MaterialAsset& mat = assets.getMaterialMut(matId);
	page.colors.push_back({.label = std::string(semantics::kMatBaseColor.label),
		.get = [&mat] { return glm::vec3(mat.baseColor); },
		.set = [&mat, &rg](const glm::vec3& v) {
			const glm::vec4 next(v, mat.baseColor.a);
			if (mat.baseColor == next) return;
			mat.baseColor = next;
			bumpMaterialEpoch(rg);
		}});
	page.sliders.push_back({.label = std::string(semantics::kMatAlpha.label),
		.minValue = semantics::kMatAlpha.minValue, .maxValue = semantics::kMatAlpha.maxValue,
		.speed = semantics::kMatAlpha.speed,
		.get = [&mat] { return mat.baseColor.a; },
		.set = [&mat, &rg](float v) {
			const float next = v;
			if (mat.baseColor.a == next) return;
			mat.baseColor.a = next;
			bumpMaterialEpoch(rg);
		}});
	page.sliders.push_back({.label = std::string(semantics::kMatRoughness.label),
		.minValue = semantics::kMatRoughness.minValue, .maxValue = semantics::kMatRoughness.maxValue,
		.speed = semantics::kMatRoughness.speed,
		.get = [&mat] { return mat.roughness; },
		.set = [&mat, &rg](float v) {
			if (mat.roughness == v) return;
			mat.roughness = v;
			bumpMaterialEpoch(rg);
		}});
	page.sliders.push_back({.label = std::string(semantics::kMatMetallic.label),
		.minValue = semantics::kMatMetallic.minValue, .maxValue = semantics::kMatMetallic.maxValue,
		.speed = semantics::kMatMetallic.speed,
		.get = [&mat] { return mat.metallic; },
		.set = [&mat, &rg](float v) {
			if (mat.metallic == v) return;
			mat.metallic = v;
			bumpMaterialEpoch(rg);
		}});
	page.colors.push_back({.label = std::string(semantics::kMatEmissive.label),
		.get = [&mat] { return mat.emissive; },
		.set = [&mat, &rg](const glm::vec3& v) {
			if (mat.emissive == v) return;
			mat.emissive = v;
			bumpMaterialEpoch(rg);
		}});
	page.sliders.push_back({.label = std::string(semantics::kMatAlphaCutoff.label),
		.minValue = semantics::kMatAlphaCutoff.minValue, .maxValue = semantics::kMatAlphaCutoff.maxValue,
		.speed = semantics::kMatAlphaCutoff.speed,
		.get = [&mat] { return mat.alphaModeMask ? mat.alphaCutoff : 0.0f; },
		.set = [&mat, &rg](float v) {
			if (mat.alphaCutoff == v) return;
			mat.alphaCutoff = v;
			bumpMaterialEpoch(rg);
		}});
}

/**
 * “选中”页：`SelectedObject` ctx（编辑器视图快照写；普通场景里 GPU 点选也写）→ 实体信息行
 * + 该实体材质五参数（`appendMaterialControls` 复用，编辑影响共享该材质的全部实体）。
 * 只在确实有选中实体时由 `buildDebugParamPages` 调用（没选中就不出现该页/窗口）。
 * 选中实体不一定是图元：资产组实例的绑定实体是 root（只有 Transform，没有材质），
 * 对它直接 `get<MaterialRef>` 会读到不存在的组件（Release 下接着用就是崩溃），故用 try_get。
 */
ParamPage buildSelectionPage(entt::registry& rg, AssetTable& assets) {
	ParamPage page{.name = "选中"};
	const auto& picked = rg.ctx().get<SelectedObject>();
	const entt::entity entity = picked.entity;
	const uint32_t slot = picked.objectSlot;
	if (const MaterialRef* material = rg.try_get<MaterialRef>(entity); material != nullptr) {
		const uint32_t matId = material->material;
		// 共享实体数（材质是共享资产，编辑波及全部引用者——与「材质」页同一口径明示范围；
		// 高亮也按材质染，同材质实体一起亮）
		uint32_t sharedCount = 0;
		rg.view<MaterialRef>().each(
			[&](const MaterialRef& m) { if (m.material == matId) ++sharedCount; });
		page.texts.push_back({.text = [slot, matId, sharedCount] {
			return "点中 objectSlot " + std::to_string(slot) + " → 材质 M"
				+ std::to_string(matId) + " · 共享该材质的实体数 "
				+ std::to_string(sharedCount); }});
		if (matId < assets.materialSize())
			appendMaterialControls(page, assets, matId, rg);
	} else {
		page.texts.push_back({.text = [slot] {
			return "点中 objectSlot " + std::to_string(slot)
				+ "（选中实体是组根，没有材质）";
		}});
	}
	// 选中实体变化 / 点选显式请求 → 让 wx 视图自动弹出并置前“选中”窗口（消费即清，
	// 不会反复弹）。视图只认页面上的 selectOnPick，不认页名字符串。
	const uint64_t selectionKey = static_cast<uint64_t>(static_cast<uint32_t>(entity)) + 1u;
	if (auto* panel = rg.ctx().find<DebugPanelState>(); panel != nullptr) {
		page.selectOnPick = panel->pendingSelectJump || panel->lastSelectionKey != selectionKey;
		panel->pendingSelectJump = false;
		panel->lastSelectionKey = selectionKey;
	}
	return page;
}

/**
 * 水面页（W3 写侧）：标量全部走 `applyHotParam`（与图编辑服务的 param sink 同一张映射表，
 * 不另建第二条写路）；四个颜色直接写 `WaterTuning`（scene data 每帧从它填）。
 * pass 开关走 `RgGraphEditorService::submitState` 整份状态提交（帧边界生效），提交前把
 * 面板标量同步回 state，避免一次开关把刚调的参数打回启动值。
 *
 * `WaterTuning::enabled` 是**创建期**门：它决定 water_out RT / WaterPass 节点体 / tonemap
 * 变体条目是否领建。门关时本页只调参数、不给开关（运行期补建资源 = 另一个刀）。
 */
ParamPage buildWaterPage(entt::registry& rg, SceneEnv& env, SsrTuning& ssr,
	WaterTuning& water) {
	ParamPage page{.name = "水面"};
	auto* materialEpoch = rg.ctx().find<MaterialEpoch>();
	auto writeHot = [&env, &ssr, &water, materialEpoch](std::string name, float v) {
		applyHotParam("water", RgParamValue{.name = std::move(name), .number = v}, env, ssr,
			water, materialEpoch);
	};
	const auto addSlider = [&page](const auto& meta, auto get, auto set) {
		page.sliders.push_back({.label = std::string(meta.label), .minValue = meta.minValue,
			.maxValue = meta.maxValue, .speed = meta.speed, .get = std::move(get),
			.set = std::move(set)});
	};
	addSlider(semantics::kWaterLevel, [&water] { return water.level; },
		[writeHot](float v) { writeHot("level", v); });
	addSlider(semantics::kWaterWaveScale, [&water] { return water.waveScale; },
		[writeHot](float v) { writeHot("waveScale", v); });
	addSlider(semantics::kWaterWaveSpeed, [&water] { return water.waveSpeed; },
		[writeHot](float v) { writeHot("waveSpeed", v); });
	addSlider(semantics::kWaterNormalStrength, [&water] { return water.normalStrength; },
		[writeHot](float v) { writeHot("normalStrength", v); });
	addSlider(semantics::kWaterRefraction, [&water] { return water.refraction; },
		[writeHot](float v) { writeHot("refraction", v); });
	addSlider(semantics::kWaterAbsorptionDistance, [&water] { return water.absorptionDistance; },
		[writeHot](float v) { writeHot("absorptionDistance", v); });
	addSlider(semantics::kWaterF0, [&water] { return water.f0; },
		[writeHot](float v) { writeHot("f0", v); });
	addSlider(semantics::kWaterDepthScale, [&water] { return water.depthScale; },
		[writeHot](float v) { writeHot("depthScale", v); });
	addSlider(semantics::kWaterFoamDepth, [&water] { return water.foamDepth; },
		[writeHot](float v) { writeHot("foamDepth", v); });
	addSlider(semantics::kWaterFoamStrength, [&water] { return water.foamStrength; },
		[writeHot](float v) { writeHot("foamStrength", v); });

	const auto addColor = [&page, &rg](const auto& meta, std::array<double, 3>& dst) {
		page.colors.push_back({.label = std::string(meta.label),
			.get = [&dst] {
				return glm::vec3(static_cast<float>(dst[0]), static_cast<float>(dst[1]),
					static_cast<float>(dst[2]));
			},
			.set = [&dst, &rg](const glm::vec3& v) {
				const std::array<double, 3> next{v.x, v.y, v.z};
				if (dst == next) return;
				dst = next;
				bumpMaterialEpoch(rg);
			}});
	};
	addColor(semantics::kWaterAbsorptionColor, water.absorptionColor);
	addColor(semantics::kWaterShallowColor, water.shallowColor);
	addColor(semantics::kWaterDeepColor, water.deepColor);
	addColor(semantics::kWaterReflectionColor, water.reflectionColor);

	page.texts.push_back({.text = [] {
		return std::string("波纹时间 = 引擎帧号/60 秒（确定性、不读墙钟）；"
			"waveSpeed / waveScale / normalStrength / 颜色立即生效");
	}});

	auto* serviceSlot = rg.ctx().find<std::shared_ptr<RgGraphEditorService>>();
	if (water.enabled && serviceSlot != nullptr && static_cast<bool>(*serviceSlot)) {
		std::shared_ptr<RgGraphEditorService> service = *serviceSlot;
		// 提交整份状态：把面板当前的 10 个标量同步回图状态，否则 service 在 commit 后按
		// 启动时种的旧值回写 hot 镜像，一次开关就把刚调的参数打回原形。只改 state 里已有
		// 的同名参数（不补 schema 默认值，保持 service 的稀疏语义）。
		const auto syncWaterParams = [&water](RgFeatureState& feature) {
			const auto set = [&feature](std::string_view name, double value) {
				for (RgParamValue& param : feature.params)
					if (param.name == name) {
						param.number = value;
						return;
					}
			};
			set("level", water.level);
			set("waveScale", water.waveScale);
			set("waveSpeed", water.waveSpeed);
			set("normalStrength", water.normalStrength);
			set("refraction", water.refraction);
			set("absorptionDistance", water.absorptionDistance);
			set("f0", water.f0);
			set("depthScale", water.depthScale);
			set("foamDepth", water.foamDepth);
			set("foamStrength", water.foamStrength);
		};
		page.bools.push_back({.label = "水面 pass（运行期图特性）",
			.get = [service] {
				const RgGraphStateView view = service->state();
				for (const RgFeatureState& feature : view.state.orthogonal)
					if (feature.id == "water")
						return feature.enabled;
				return false;
			},
			.set = [service, syncWaterParams](bool v) {
				const RgGraphStateView view = service->state();
				RgGraphState desired = view.state;
				for (RgFeatureState& feature : desired.orthogonal) {
					if (feature.id != "water")
						continue;
					feature.enabled = v;
					syncWaterParams(feature);
				}
				const auto ticket = service->submitState(std::move(desired), view.overrides,
					RgEditMode::commit);
				if (!ticket) {
					if (auto* logger = KDXLogger::getInstance())
						logger->warn("水面开关提交失败：图编辑队列满（本次点击未生效）");
				}
			}});
		page.texts.push_back({.text = [] {
			return std::string("开关走图提交（帧边界生效）；参数下一帧生效");
		}});
	} else {
		page.texts.push_back({.text = [] {
			return std::string("图编辑服务未装配：只能调参数，pass 开关不可用");
		}});
	}
	return page;
}

/** buildDebugParamPages 定义（接口注释见 param_pages.cppm）。 */
std::vector<ParamPage> buildDebugParamPages(entt::registry& rg, Knodax::AssetTable& assets) {
	ParamPage renderPage{.name = "渲染"};
	auto& env = rg.ctx().get<SceneEnv>();
	auto& tuning = rg.ctx().get<SsrTuning>();
	auto& water = rg.ctx().get<WaterTuning>();
	auto* materialEpoch = rg.ctx().find<MaterialEpoch>();
	// S5 参数面：ao.strength / TAA 的写入与 service 的 param sink 共用 applyHotParam。
	auto writeHot = [&env, &tuning, &water, materialEpoch](
		std::string_view node, std::string param, float v) {
		applyHotParam(node, RgParamValue{.name = std::move(param), .number = v}, env, tuning,
			water, materialEpoch);
	};
	renderPage.sliders.push_back({.label = std::string(semantics::kEnvExposure.label),
		.minValue = semantics::kEnvExposure.minValue, .maxValue = semantics::kEnvExposure.maxValue,
		.speed = semantics::kEnvExposure.speed,
		.get = [&env] { return env.exposure; },
		.set = [&env](float v) { env.exposure = v; }});
	// Phase 11 批 11.4：SSAO 强度（ao.strength → scene data @60；0 = 逐位旁路）
	renderPage.sliders.push_back({.label = std::string(semantics::kAoStrength.label),
		.minValue = semantics::kAoStrength.minValue, .maxValue = semantics::kAoStrength.maxValue,
		.speed = semantics::kAoStrength.speed,
		.get = [&env] { return env.aoStrength; },
		.set = [writeHot](float v) { writeHot("ao", "strength", v); }});
	// 批 12.6 TAA 运行参数（图形态 = 启动期 taa.enabled 定，UI 只调"混多强/抖多大"；
	// enabled 不进 UI：会话内翻它会出现「抖了但图里没滤波」的半开态）。
	renderPage.sliders.push_back({.label = std::string(semantics::kTaaFeedback.label),
		.minValue = semantics::kTaaFeedback.minValue, .maxValue = semantics::kTaaFeedback.maxValue,
		.speed = semantics::kTaaFeedback.speed,
		.get = [&env] { return env.taaFeedback; },
		.set = [writeHot](float v) { writeHot("aa", "temporal.feedback", v); }});
	renderPage.sliders.push_back({.label = std::string(semantics::kTaaJitterScale.label),
		.minValue = semantics::kTaaJitterScale.minValue, .maxValue = semantics::kTaaJitterScale.maxValue,
		.speed = semantics::kTaaJitterScale.speed,
		.get = [&env] { return env.taaJitterScale; },
		.set = [writeHot](float v) { writeHot("aa", "temporal.jitter_scale", v); }});
	renderPage.sliders.push_back({.label = std::string(semantics::kEnvIntensity.label),
		.minValue = semantics::kEnvIntensity.minValue, .maxValue = semantics::kEnvIntensity.maxValue,
		.speed = semantics::kEnvIntensity.speed,
		.get = [&env] { return env.intensity; },
		.set = [&env](float v) { env.intensity = v; }});
	renderPage.sliders.push_back({.label = std::string(semantics::kEnvMipRange.label),
		.minValue = semantics::kEnvMipRange.minValue, .maxValue = semantics::kEnvMipRange.maxValue,
		.speed = semantics::kEnvMipRange.speed,
		.get = [&env] { return env.mipRange; },
		.set = [&env](float v) { env.mipRange = v; }});

	ParamPage lightPage{.name = "灯光"};
	// P2-I I1：灯光页不再有 8 槽固定数组；按实际存在的 Light 实体（index 升序）逐盏出控件。
	std::map<uint32_t, Light*> slots;
	rg.view<Light>().each([&slots](Light& L) {
		slots[L.index] = &L;  // 组件池地址稳定（面板不增删 entity）；重复 index 同旧行为后写胜
	});
	for (const auto& [i, p] : slots) {
		if (!p)
			continue;  // 画不画 = 实体有无（灯位空缺 = 无该 index 的 entity）
		const std::string tag = std::to_string(i);
		lightPage.sliders.push_back({.label = std::string(semantics::kLightIntensity.label) + tag,
			.minValue = semantics::kLightIntensity.minValue,
			.maxValue = semantics::kLightIntensity.maxValue,
			.speed = semantics::kLightIntensity.speed,
			.get = [p] { return p->intensity; },
			.set = [p](float v) { p->intensity = v; }});
		// 点光（type=1）才有 range 线性衰减；方向光（type=0）不显示 range 滑块（该字段不参与着色）。
		if (p->type == 1u)
			lightPage.sliders.push_back({.label = std::string(semantics::kLightRange.label) + tag,
				.minValue = semantics::kLightRange.minValue,
				.maxValue = semantics::kLightRange.maxValue,
				.speed = semantics::kLightRange.speed,
				.get = [p] { return p->range; },
				.set = [p](float v) { p->range = v; }});
		lightPage.colors.push_back({.label = std::string(semantics::kLightColor.label) + tag,
			.get = [p] { return p->color; },
			.set = [p](const glm::vec3& v) { p->color = v; }});
		lightPage.drags.push_back({.label = std::string(semantics::kLightDirection.label) + tag,
			.minValue = semantics::kLightDirection.minValue,
			.maxValue = semantics::kLightDirection.maxValue,
			.speed = semantics::kLightDirection.speed,
			.get = [p] { return p->direction; },
			.set = [p](const glm::vec3& v) { p->direction = v; }});
		if (i == 0)  // 主光专属：场景共享 ambient（scene data @36 仅此灯生效）
			lightPage.colors.push_back({.label = std::string(semantics::kLightAmbient.label),
				.get = [p] { return p->ambient; },
				.set = [p](const glm::vec3& v) { p->ambient = v; }});
	}

	std::vector<ParamPage> out;
	out.push_back(std::move(renderPage));
	if (!lightPage.sliders.empty())  // 没有灯光实体时不留空页/空窗口
		out.push_back(std::move(lightPage));
	// 水面是场景级全局特性（不是实体/水体对象）：只在创建期门开启时出现；
	// 门关场景连窗口都不出现（后续水体对象化见债-228）。
	if (water.enabled)
		out.push_back(buildWaterPage(rg, env, tuning, water));

	// 材质页（Phase 10 批 10.2c）：id 选择器（DebugPanelState 持久）→ 选中材质五参数
	//（baseColor rgb+α / metallic / roughness / emissive / alphaCutoff）+ 共享实体数提示
	//（材质值去重共享，编辑影响全部引用者——面板明示）。
	if (auto* panel = rg.ctx().find<DebugPanelState>();
		panel != nullptr && assets.materialSize() > 0) {
		panel->materialSel = std::min(panel->materialSel, assets.materialSize() - 1);
		const uint32_t sel = panel->materialSel;
		ParamPage matPage{.name = "材质"};
		matPage.intSliders.push_back({.label = "材质 id",
			.minValue = 0, .maxValue = static_cast<int>(assets.materialSize()) - 1,
			.get = [panel] { return static_cast<int>(panel->materialSel); },
			.set = [panel](int v) { panel->materialSel = static_cast<uint32_t>(v); }});
		uint32_t sharedCount = 0;
		rg.view<MaterialRef>().each(
			[&](const MaterialRef& m) { if (m.material == sel) ++sharedCount; });
		matPage.texts.push_back({.text = [sel, sharedCount] {
			return "材质 M" + std::to_string(sel) + " · 共享该材质的实体数 " +
				std::to_string(sharedCount); }});
		appendMaterialControls(matPage, assets, sel, rg);
		out.push_back(std::move(matPage));
	}

	// “选中”页只在确实选中实体时出现；选中消失时重置键，下次选中会再次自动弹出。
	const auto* picked = rg.ctx().find<SelectedObject>();
	const bool hasSelection = picked != nullptr
		&& picked->entity != static_cast<entt::entity>(entt::null);
	if (hasSelection)
		out.push_back(buildSelectionPage(rg, assets));
	else if (auto* panel = rg.ctx().find<DebugPanelState>(); panel != nullptr)
		panel->lastSelectionKey = 0;
	return out;
}

}  // namespace Knodax
