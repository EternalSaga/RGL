module;
/**
 * test_render_graph_runtime_plan —— S4.5 运行期资源预规划（纯 CPU，无设备）
 *
 * 被测 = kdx/scene/render_graph/render_graph_runtime_plan.cppm + :impl：
 *   ① 资源表里的附件/变体名字唯一，owner 在目录里且真的 provides 这个名字；
 *   ② 默认变体键产生现有 state（出厂图逐位不变的前提）；
 *   ③ active 特性选出的色链终点正确；
 *   ④ reserved 附件不触发 compileRenderGraph 的「从未被引用」警告；
 *   ⑤ reserved 附件能补进 provenance，且 active 时归给真实实现；
 *   ⑥ requiresResidency 与 RgResidency 的缺项判定。
 */
#include <doctest/doctest.h>
export module test_render_graph_runtime_plan;

import kdxstd;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_runtime_plan;
import shadow_config;  // ContactShadowMode（contact ss/rt 变体键）
import render_graph_feature_compiler;  // applyFeaturePlan（reserved 附件幂等）
import render_graph_assembly;
import lua_plan_provider;  // base plan 来源（LuaBasePlanProvider）  // assembleGraph（常驻快照是装配产物，不是现算的）
import runtime_config;         // RuntimeConfig / AaMode

namespace Knodax {
namespace {

/** 名字在资源表里唯一（重复 = 两个变体抢同一个 state，图上选谁不确定）。 */
bool attachmentNamesUnique(const std::vector<RgReservedAttachment>& values) {
	for (size_t i = 0; i < values.size(); ++i)
		for (size_t j = i + 1; j < values.size(); ++j)
			if (values[i].desc.name == values[j].desc.name)
				return false;
	return true;
}

/** 变体 state 名唯一。 */
bool variantNamesUnique(const std::vector<RgEntryVariant>& values) {
	for (size_t i = 0; i < values.size(); ++i)
		for (size_t j = i + 1; j < values.size(); ++j)
			if (values[i].stateName == values[j].stateName)
				return false;
	return true;
}

/** 本轮 S4.5a 会建好的常驻集（color chain + velocity）；阴影位故意留假。 */
RgResidency colorResidency() {
	RgResidency r;
	r.set(RgResidencyKey::taaChain);
	r.set(RgResidencyKey::ssrChain);
	r.set(RgResidencyKey::aoApply);
	r.set(RgResidencyKey::velocity);
	return r;
}

/** S4.5a-2：阴影 RT、contact/point 变体、light 软影档变体常驻（IZB / 矩图另判）。 */
RgResidency shadowResidency() {
	RgResidency r = colorResidency();
	r.set(RgResidencyKey::contactShadow);
	r.set(RgResidencyKey::pointShadow);
	r.set(RgResidencyKey::shadowVariants);
	return r;
}

/** EVSSM 矩图也常驻（启动 active 有 shadow.evssm 时才为真）。 */
RgResidency evssmResidency() {
	RgResidency r = shadowResidency();
	r.set(RgResidencyKey::evssmModule);
	return r;
}

/** 所有能力都可用（测试不读设备）。 */
RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/** 关掉与 RTGI 非法组合的几枚默认门（同 editor/assembly 夹具）。 */
RuntimeConfig baseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiDenoiseShape = false;
	runtime.rtgiDenoiseSplitTail = false;
	return runtime;
}

/** 默认装配输入（deferred 图 + 全能力 + 出厂 shadow 档）。 */
RgGraphAssemblyContext defaultAssemblyContext() {
	return RgGraphAssemblyContext{.basePlanProvider = std::make_shared<LuaBasePlanProvider>(),
		.catalog = builtinFeatureCatalog(), .capability = allCapabilities(),
		.runtime = baseRuntime(), .shadow = ShadowConfig{}, .diagnosticsPicking = false};
}

/** 按角色/色链找变体（找不到 = 资源表漏项）。 */
const RgEntryVariant* findVariant(const RgRuntimeResourcePlan& plan,
	RgPassRole role, RgColorChainEnd color = RgColorChainEnd::sceneHdr) {
	const auto it = std::ranges::find_if(plan.entryVariants, [&](const RgEntryVariant& v) {
		return v.key.role == role && v.key.color == color;
	});
	return it == plan.entryVariants.end() ? nullptr : &*it;
}

}  // namespace

TEST_CASE("S4.5 资源表：附件名字唯一、owner 真的 provides 它") {
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgRuntimeResourcePlan plan = builtinRuntimeResourcePlan();
	REQUIRE_FALSE(plan.attachments.empty());
	CHECK(attachmentNamesUnique(plan.attachments));
	for (const auto& reserved : plan.attachments) {
		CHECK(reserved.resident);
		const auto* impl = catalog.implementation(reserved.ownerFeature);
		REQUIRE_MESSAGE(impl != nullptr, reserved.ownerFeature);
		CHECK(std::ranges::find(impl->providesAttachments, reserved.desc.name)
			!= impl->providesAttachments.end());
	}
	// 三条关键契约：历史、半分辨率、uint 格式。
	const auto hist = std::ranges::find_if(plan.attachments, [](const RgReservedAttachment& r) {
		return r.desc.name == kTaaHistName;
	});
	REQUIRE(hist != plan.attachments.end());
	CHECK(hist->desc.history);
	const auto trace = std::ranges::find_if(plan.attachments,
		[](const RgReservedAttachment& r) { return r.desc.name == kSsrTraceName; });
	REQUIRE(trace != plan.attachments.end());
	CHECK(trace->desc.extentScale == doctest::Approx(kSsrTraceScale));
	const auto objectId = std::ranges::find_if(plan.attachments,
		[](const RgReservedAttachment& r) { return r.desc.name == "object_id"; });
	REQUIRE(objectId != plan.attachments.end());
	CHECK(objectId->desc.format == "r32_uint");
}

TEST_CASE("S4.5 变体表：state 名唯一，默认键等于现有 state") {
	const RgRuntimeResourcePlan plan = builtinRuntimeResourcePlan();
	// tonemap 7 + taa 2 + ao_apply 2 + light 24（3 软影档 × IZB × contact × point）
	// + contact 2 + point 1
	REQUIRE(plan.entryVariants.size() == 39);
	CHECK(variantNamesUnique(plan.entryVariants));
	const auto* tonemap = findVariant(plan, RgPassRole::tonemap);
	REQUIRE(tonemap != nullptr);
	CHECK(tonemap->stateName == "tonemap");
	const auto* taa = findVariant(plan, RgPassRole::taa);
	REQUIRE(taa != nullptr);
	CHECK(taa->stateName == "taa");
	const auto* aoApply = findVariant(plan, RgPassRole::aoApply);
	REQUIRE(aoApply != nullptr);
	CHECK(aoApply->stateName == "ao_apply");
	const auto baseLight = std::ranges::find_if(plan.entryVariants, [](const RgEntryVariant& v) {
		return v.key.role == RgPassRole::light && !v.key.izb && !v.key.contactShadow
			&& !v.key.pointShadow && v.key.shadow == ShadowMode::csm;
	});
	REQUIRE(baseLight != plan.entryVariants.end());
	CHECK(baseLight->stateName == "light");
	CHECK(baseLight->specName == "light");
	const auto izbLight = std::ranges::find_if(plan.entryVariants, [](const RgEntryVariant& v) {
		return v.key.role == RgPassRole::light && v.key.izb;
	});
	REQUIRE(izbLight != plan.entryVariants.end());
	CHECK(izbLight->specName == "light_izb");
	CHECK(plan.shadowVariants.size() == 4);
}

TEST_CASE("S4.5 选择：色链终点与 light 组合") {
	const std::vector<std::string> none;
	CHECK(selectVariantStates(none, colorResidency()).tonemap == "tonemap");
	CHECK(selectVariantStates(none, colorResidency()).light == "light");
	const auto ssr = std::vector<std::string>{"ssr"};
	CHECK(selectVariantStates(ssr, colorResidency()).tonemap == "tonemap_ssr");
	CHECK(selectVariantStates(ssr, colorResidency()).taa == "taa_ssr");
	CHECK(selectVariantStates(ssr, colorResidency()).aoApply == "ao_apply_ssr");
	const auto taa = std::vector<std::string>{"ssr", "aa.taa"};
	CHECK(selectVariantStates(taa, colorResidency()).tonemap == "tonemap_taa");
	const auto aoApply = std::vector<std::string>{"ssr", "aa.taa", "ao_apply"};
	CHECK(selectVariantStates(aoApply, colorResidency()).tonemap == "tonemap_ao");
	// G1：bloom 是 water 之后的新链尾 ⟹ 优先级最高；它压过水面/ao/taa/ssr。
	const auto bloom = std::vector<std::string>{"ssr", "aa.taa", "ao_apply", "water", "bloom"};
	CHECK(selectVariantStates(bloom, colorResidency()).tonemap == "tonemap_bloom");
	const auto waterOnly = std::vector<std::string>{"water"};
	CHECK(selectVariantStates(waterOnly, colorResidency()).tonemap == "tonemap_water");
	// VFX（P1）：water 之后、bloom 之前的链尾 ⟹ vfx 压过 water，被 bloom 压过。
	const auto vfxOnly = std::vector<std::string>{"vfx"};
	CHECK(selectVariantStates(vfxOnly, colorResidency()).tonemap == "tonemap_vfx");
	const auto waterVfx = std::vector<std::string>{"water", "vfx"};
	CHECK(selectVariantStates(waterVfx, colorResidency()).tonemap == "tonemap_vfx");
	const auto vfxBloom = std::vector<std::string>{"water", "vfx", "bloom"};
	CHECK(selectVariantStates(vfxBloom, colorResidency()).tonemap == "tonemap_bloom");
	const auto fsr = std::vector<std::string>{"ssr", "aa.taa", "ao_apply", "aa.fsr"};
	CHECK(selectVariantStates(fsr, colorResidency()).tonemap == "tonemap");  // FSR 走基础路径
	const auto light = std::vector<std::string>{"shadow.izb", "contact_shadow.rt",
		"point_shadows.rt"};
	// 阴影 RT 未常驻：active 有档也不选变体（不会被选中成不存在的条目/绑错槽）。
	CHECK(selectVariantStates(light, colorResidency()).light == "light");
}

TEST_CASE("S4.5 variantStateName：contact ss/rt 与 light 后缀顺序") {
	CHECK(variantStateName(RgEntryVariantKey{.role = RgPassRole::contactShadow,
		.contactMode = ContactShadowMode::screenSpace}) == "contact_shadow");
	CHECK(variantStateName(RgEntryVariantKey{.role = RgPassRole::contactShadow,
		.contactMode = ContactShadowMode::rayTraced}) == "contact_shadow_rt");
	CHECK(variantStateName(RgEntryVariantKey{.role = RgPassRole::contactShadow})
		== "contact_shadow");  // nullopt = ss 基础名
	CHECK(variantStateName(RgEntryVariantKey{.role = RgPassRole::light,
		.izb = true, .contactShadow = true, .pointShadow = true})
		== "light_izb_contact_point");
	// none/csm 不追加后缀，默认键仍等于出厂 state；pcss/evssm 各带自己的后缀。
	CHECK(variantStateName(RgEntryVariantKey{.role = RgPassRole::light,
		.shadow = ShadowMode::none}) == "light");
	CHECK(variantStateName(RgEntryVariantKey{.role = RgPassRole::light,
		.shadow = ShadowMode::csm}) == "light");
	CHECK(variantStateName(RgEntryVariantKey{.role = RgPassRole::light,
		.izb = true, .shadow = ShadowMode::pcss}) == "light_izb_shadow_pcss");
	CHECK(variantStateName(RgEntryVariantKey{.role = RgPassRole::light,
		.contactShadow = true, .pointShadow = true, .shadow = ShadowMode::evssm})
		== "light_contact_point_shadow_evssm");
}

TEST_CASE("S4.5 选择：阴影常驻齐备时选 light/contact 变体，缺常驻回落基础") {
	const auto contactSs = std::vector<std::string>{"contact_shadow.ss"};
	CHECK(selectVariantStates(contactSs, shadowResidency()).light == "light_contact");
	CHECK(selectVariantStates(contactSs, shadowResidency()).contactShadow == "contact_shadow");
	const auto contactRt = std::vector<std::string>{"contact_shadow.rt"};
	CHECK(selectVariantStates(contactRt, shadowResidency()).contactShadow == "contact_shadow_rt");
	CHECK(selectVariantStates(contactRt, colorResidency()).light == "light");
	CHECK(selectVariantStates(contactRt, colorResidency()).contactShadow == "contact_shadow");
	const auto point = std::vector<std::string>{"point_shadows.rt"};
	CHECK(selectVariantStates(point, shadowResidency()).light == "light_point");
	CHECK(selectVariantStates(point, colorResidency()).light == "light");
	const auto both = std::vector<std::string>{"contact_shadow.rt", "point_shadows.rt"};
	CHECK(selectVariantStates(both, shadowResidency()).light == "light_contact_point");
	// FSR 只截色链，不能顺手抹掉阴影绑定变体（base light 绑白纹理）。
	auto withFsr = both;
	withFsr.push_back("aa.fsr");
	CHECK(selectVariantStates(withFsr, shadowResidency()).tonemap == "tonemap");
	CHECK(selectVariantStates(withFsr, shadowResidency()).light == "light_contact_point");
	// IZB 的 8 个 light 变体条目无条件建，但 buffer 申报只在启动期门开时接线；只有
	// residency.izb 为真才允许选 light_izb 的 SPV。
	const auto izb = std::vector<std::string>{"shadow.izb", "point_shadows.rt"};
	CHECK(selectVariantStates(izb, shadowResidency()).light == "light_point");
	RgResidency izbResidency = shadowResidency();
	izbResidency.set(RgResidencyKey::izb);
	CHECK(selectVariantStates(izb, izbResidency).light == "light_izb_point");
}

TEST_CASE("S4.5 选择：point_shadows 非 off 四档实现都选到同一 pointShadow 变体") {
	// I2 Phase 1c：rt_ssp / evssm / hybrid 与旧 rt 共用 point_shadow 条目与 light 变体。
	// 变异红线：helper 只认 point_shadows.rt → 三个新档的 light / pointShadow 断言红。
	constexpr std::string_view kIds[] = {"point_shadows.rt", "point_shadows.rt_ssp",
		"point_shadows.evssm", "point_shadows.hybrid"};
	for (const std::string_view id : kIds) {
		const std::vector<std::string> active{std::string{id}};
		CHECK_MESSAGE(selectVariantStates(active, shadowResidency()).light == "light_point", id);
		CHECK_MESSAGE(selectVariantStates(active, shadowResidency()).pointShadow
			== "point_shadow", id);
		// RT 未常驻：active 有档也不选变体（与既有 rt 断言同一条判据）。
		CHECK(selectVariantStates(active, colorResidency()).light == "light");
	}
	// 反向：off 档不选任何 point 变体。
	const std::vector<std::string> off{"point_shadows.off"};
	CHECK(selectVariantStates(off, shadowResidency()).light == "light");
}

TEST_CASE("S4.5 选择：软影档 pcss/evssm 要变体 + 矩图，缺项回落 base") {
	const auto pcss = std::vector<std::string>{"shadow.pcss", "point_shadows.rt"};
	CHECK(selectVariantStates(pcss, shadowResidency()).light == "light_point_shadow_pcss");
	// 变体没建（shadowVariants 假）时不能选不存在的 SPV；pointShadow 也没常驻。
	CHECK(selectVariantStates(pcss, colorResidency()).light == "light");
	const auto evssm = std::vector<std::string>{"shadow.evssm", "contact_shadow.ss"};
	CHECK(selectVariantStates(evssm, evssmResidency()).light == "light_contact_shadow_evssm");
	// SPV 有但矩图没建 = 不选（S4.5a-2 用 evssmModule 挡住）。
	CHECK(selectVariantStates(evssm, shadowResidency()).light == "light_contact");
	// evssm 优先于 pcss（枚举里两者互斥，这里只钉优先级，不制造非法组合）。
	const auto both = std::vector<std::string>{"shadow.pcss", "shadow.evssm"};
	CHECK(selectVariantStates(both, evssmResidency()).light == "light_shadow_evssm");
	// none/csm 回落基础名，即使变体已建。
	const auto csm = std::vector<std::string>{"shadow.csm", "shadow.none", "point_shadows.rt"};
	CHECK(selectVariantStates(csm, evssmResidency()).light == "light_point");
}

TEST_CASE("S4.5 变体表：light 24 + contact ss/rt + point rt 覆盖且 state 唯一") {
	const RgRuntimeResourcePlan plan = builtinRuntimeResourcePlan();
	size_t light = 0, contact = 0, point = 0, pcss = 0, evssm = 0;
	std::set<std::string> names;
	for (const auto& variant : plan.entryVariants) {
		CHECK(names.insert(variant.stateName).second);
		CHECK(variant.stateName == variantStateName(variant.key));
		switch (variant.key.role) {
			case RgPassRole::light:
				++light;
				// 软影档只走 key：specName 仍是 light / light_izb。
				CHECK(variant.specName == (variant.key.izb ? "light_izb" : "light"));
				if (variant.key.shadow == ShadowMode::pcss) ++pcss;
				if (variant.key.shadow == ShadowMode::evssm) ++evssm;
				break;
			case RgPassRole::contactShadow:
				++contact;
				CHECK(variant.specName
					== (variant.key.contactMode == ContactShadowMode::rayTraced
						? "contact_shadow_rt" : "contact_shadow_ss"));
				break;
			case RgPassRole::pointShadow:
				++point;
				CHECK(variant.stateName == "point_shadow");
				break;
			default: break;
		}
	}
	CHECK(light == 24);
	CHECK(pcss == 8);   // pcss × IZB × contact × point
	CHECK(evssm == 8);  // evssm × IZB × contact × point（base 档另 8 条）
	CHECK(contact == 2);
	CHECK(point == 1);
	CHECK(variantNamesUnique(plan.entryVariants));
}

TEST_CASE("S4.5 applyVariantStates：只改 state，不改名字/输入/输出") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	const auto beforePasses = desc.passes.size();
	const RgVariantSelections selections{
		.light = "light_izb", .tonemap = "tonemap_taa", .taa = "taa_ssr",
		.aoApply = "ao_apply_ssr"};
	applyVariantStates(desc, selections);
	CHECK(desc.passes.size() == beforePasses);
	for (const auto& pass : desc.passes) {
		if (pass.name == "light") {
			CHECK(pass.state == "light");
			CHECK(pass.entryState == "light_izb");
		}
		if (pass.name == "tonemap") {
			CHECK(pass.state == "tonemap");
			CHECK(pass.entryState == "tonemap_taa");
		}
	}
}

TEST_CASE("S4.5 applyVariantStates：软影变体只进 entryState，state 仍是 light") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	const RgVariantSelections selections{.light = "light_contact_shadow_evssm"};
	applyVariantStates(desc, selections);
	const auto light = std::ranges::find_if(desc.passes,
		[](const RgPassDesc& p) { return p.name == "light"; });
	REQUIRE(light != desc.passes.end());
	CHECK(light->state == "light");
	CHECK(light->entryState == "light_contact_shadow_evssm");
}

TEST_CASE("S4.5 applyVariantStates：contact/point 只写 entryState，state 保持基础名") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	desc.passes.push_back(RgPassDesc{.name = "contact_shadow", .kind = RgPassKind::drawLight,
		.state = "contact_shadow"});
	desc.passes.push_back(RgPassDesc{.name = "point_shadow", .kind = RgPassKind::drawLight,
		.state = "point_shadow"});
	const RgVariantSelections selections{.contactShadow = "contact_shadow_rt",
		.pointShadow = "point_shadow"};
	applyVariantStates(desc, selections);
	const auto contact = std::ranges::find_if(desc.passes,
		[](const RgPassDesc& p) { return p.name == "contact_shadow"; });
	REQUIRE(contact != desc.passes.end());
	CHECK(contact->state == "contact_shadow");
	CHECK(contact->entryState == "contact_shadow_rt");
	const auto point = std::ranges::find_if(desc.passes,
		[](const RgPassDesc& p) { return p.name == "point_shadow"; });
	REQUIRE(point != desc.passes.end());
	CHECK(point->state == "point_shadow");
	CHECK(point->entryState.empty());  // 基础名 = 空串，执行器继续按 state 取条目
}

TEST_CASE("S4.5 reserved 附件不报 never used；普通孤儿仍报") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	desc.attachments.push_back(RgAttachmentDesc{.name = "reserved_probe",
		.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat", .reserved = true});
	auto compiled = compileRenderGraph(desc);
	REQUIRE(compiled.has_value());
	CHECK(compiled->warnings.empty());

	RgGraphDesc orphanDesc = deferredRenderGraphDesc();
	orphanDesc.attachments.push_back(RgAttachmentDesc{.name = "orphan_probe",
		.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat"});
	auto orphan = compileRenderGraph(orphanDesc);
	REQUIRE(orphan.has_value());
	REQUIRE(orphan->warnings.size() == 1);
	CHECK(orphan->warnings.front().find("orphan_probe") != std::string::npos);
}

TEST_CASE("S4.5 provenance：reserved 附件补 owner；active 时归真实实现") {
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgRuntimeResourcePlan plan = builtinRuntimeResourcePlan();
	RgGraphDesc desc = deferredRenderGraphDesc();
	desc.attachments.push_back(RgAttachmentDesc{.name = std::string{kTaaOutName},
		.kind = RgAttachmentKind::offscreen, .format = std::string{kTaaFormat},
		.reserved = true});
	RgGraphState state;
	RgResolutionReport report;
	auto provenance = buildProvenance(desc, catalog, state, report);
	const auto before = std::ranges::find_if(provenance.attachments,
		[](const RgProvenanceEntry& e) { return e.name == kTaaOutName; });
	REQUIRE(before != provenance.attachments.end());
	CHECK(before->owner == RgProvenanceOwnerKind::unknown);
	annotateReservedProvenance(provenance, plan, catalog, report);
	const auto after = std::ranges::find_if(provenance.attachments,
		[](const RgProvenanceEntry& e) { return e.name == kTaaOutName; });
	REQUIRE(after != provenance.attachments.end());
	CHECK(after->owner == RgProvenanceOwnerKind::feature);
	CHECK(after->feature == "aa.taa");
	CHECK(after->reserved);

	report.activeFeatures = {"aa.taa"};
	auto activeProvenance = buildProvenance(desc, catalog, state, report);
	annotateReservedProvenance(activeProvenance, plan, catalog, report);
	const auto active = std::ranges::find_if(activeProvenance.attachments,
		[](const RgProvenanceEntry& e) { return e.name == kTaaOutName; });
	REQUIRE(active != activeProvenance.attachments.end());
	CHECK(active->feature == "aa.taa");
	CHECK_FALSE(active->reserved);
}

TEST_CASE("S4.5 residency：缺项按 requiresResidency 顺序点名") {
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	RgResidency empty;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgResidencyKey::count); ++i)
		empty.set(static_cast<RgResidencyKey>(i), false);
	const auto* taa = catalog.implementation("aa.taa");
	REQUIRE(taa != nullptr);
	auto missing = missingResidency(*taa, empty);
	REQUIRE(missing.has_value());
	CHECK(*missing == RgResidencyKey::taaChain);
	empty.set(RgResidencyKey::taaChain);
	CHECK_FALSE(missingResidency(*taa, empty).has_value());

	const auto* fsr = catalog.implementation("aa.fsr");
	REQUIRE(fsr != nullptr);
	missing = missingResidency(*fsr, empty);
	REQUIRE(missing.has_value());
	CHECK(*missing == RgResidencyKey::fsrModule);
	empty.set(RgResidencyKey::fsrModule);
	missing = missingResidency(*fsr, empty);
	REQUIRE(missing.has_value());
	CHECK(*missing == RgResidencyKey::velocity);
	CHECK(residencyKeyName(RgResidencyKey::taaChain) == "taaChain");
}

TEST_CASE("S4.5 reserved history 附件无写者也能编过（预规划占位）") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	desc.attachments.push_back(RgAttachmentDesc{.name = "reserved_hist",
		.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat", .history = true,
		.reserved = true});
	auto compiled = compileRenderGraph(desc);
	REQUIRE(compiled.has_value());
	CHECK(compiled->warnings.empty());
}

TEST_CASE("S4.5 entryState 透传：基础 state 与条目变体分开") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	for (auto& pass : desc.passes)
		if (pass.name == "tonemap")
			pass.entryState = "tonemap_taa";
	auto compiled = compileRenderGraph(desc);
	REQUIRE(compiled.has_value());
	const auto it = std::ranges::find_if(compiled->passes,
		[](const RgPassPlan& p) { return p.name == "tonemap"; });
	REQUIRE(it != compiled->passes.end());
	CHECK(it->state == "tonemap");
	CHECK(it->entryState == "tonemap_taa");
}

TEST_CASE("S4.5 residency 缺链时选择回落基础 state") {
	RgResidency empty;
	const std::vector<std::string> active{"ssr", "aa.taa"};
	CHECK(selectVariantStates(active, empty).tonemap == "tonemap");
	CHECK(selectVariantStates(active, empty).taa == "taa");
}

TEST_CASE("S4.5 appendAttachment：reserved 同名同形状幂等，不同形状拒绝") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	desc.attachments.push_back(RgAttachmentDesc{.name = "probe_att",
		.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat", .reserved = true});
	RgFeaturePlan plan;
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = "probe_att",
			.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat"}});
	CHECK_FALSE(applyFeaturePlan(desc, plan).refused());
	plan.ops.front().attachment.format = "rgba8_unorm";
	const auto refusal = applyFeaturePlan(desc, plan);
	REQUIRE(refusal.refused());
	CHECK(refusal.code == RgRefusalCode::nameCollision);
}

TEST_CASE("S5b 应用事实：completeResidencyFromAppFacts 只碰四枚键") {
	// 先造一份「全真」快照：没被点名的键必须逐位不变（装配层给的事实不许被覆盖）。
	RgResidency all;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgResidencyKey::count); ++i)
		all.set(static_cast<RgResidencyKey>(i), true);

	// ① 四枚全假：tlas=false / fsr=false / 不含 rtao / 不含 gi.realtime。
	RgResidency a = all;
	const std::vector<std::string> none;
	completeResidencyFromAppFacts(a, none, /*tlasPresent=*/false, /*fsrUsable=*/false);
	CHECK_FALSE(a.has(RgResidencyKey::tlas));
	CHECK_FALSE(a.has(RgResidencyKey::fsrModule));
	CHECK_FALSE(a.has(RgResidencyKey::rtao));
	CHECK_FALSE(a.has(RgResidencyKey::rtgiRealtimeModule));

	// ② 四枚全真 + 两条 active 特征。
	RgResidency b;
	const std::vector<std::string> allFour{"ao.rtao", "gi.realtime"};
	completeResidencyFromAppFacts(b, allFour, /*tlasPresent=*/true, /*fsrUsable=*/true);
	CHECK(b.has(RgResidencyKey::tlas));
	CHECK(b.has(RgResidencyKey::fsrModule));
	CHECK(b.has(RgResidencyKey::rtao));
	CHECK(b.has(RgResidencyKey::rtgiRealtimeModule));
	CHECK_FALSE(b.has(RgResidencyKey::taaChain));  // 装配层没给的不能凭空出现

	// ③/④ 两组正交：只给 rtao / 只给 rtgi，且 tlas 与 fsr 取值交叉。
	RgResidency c = all;
	const std::vector<std::string> rtaoOnly{"ao.rtao"};
	completeResidencyFromAppFacts(c, rtaoOnly, /*tlasPresent=*/true, /*fsrUsable=*/false);
	CHECK(c.has(RgResidencyKey::tlas));
	CHECK_FALSE(c.has(RgResidencyKey::fsrModule));
	CHECK(c.has(RgResidencyKey::rtao));
	CHECK_FALSE(c.has(RgResidencyKey::rtgiRealtimeModule));
	RgResidency d = all;
	const std::vector<std::string> giOnly{"gi.realtime"};
	completeResidencyFromAppFacts(d, giOnly, /*tlasPresent=*/false, /*fsrUsable=*/true);
	CHECK_FALSE(d.has(RgResidencyKey::tlas));
	CHECK(d.has(RgResidencyKey::fsrModule));
	CHECK_FALSE(d.has(RgResidencyKey::rtao));
	CHECK(d.has(RgResidencyKey::rtgiRealtimeModule));

	// 其余十枚键逐位核对（① 里的整组比较写成可读的逐键断言）。
	for (const auto key : {RgResidencyKey::taaChain, RgResidencyKey::ssrChain,
			RgResidencyKey::aoApply, RgResidencyKey::velocity, RgResidencyKey::contactShadow,
			RgResidencyKey::pointShadow, RgResidencyKey::shadowVariants, RgResidencyKey::izb,
			RgResidencyKey::evssmModule, RgResidencyKey::pickingService}) {
		CHECK(a.has(key));
		CHECK(c.has(key));
		CHECK(d.has(key));
	}
}

TEST_CASE("S5b 装配产物：residency 是 assembleGraph 的正式输出，fsrModule 留空") {
	const auto context = defaultAssemblyContext();
	auto assembled = assembleGraph(context,
		builtinIntent(context.runtime, context.shadow, context.diagnosticsPicking),
		/*includeMeshletCull=*/true, {});
	REQUIRE(assembled.has_value());
	const RgResidency& r = assembled->residency;
	// 默认 deferred 图：装配层看得见的七枚常驻全为真。
	for (const auto key : {RgResidencyKey::taaChain, RgResidencyKey::ssrChain,
			RgResidencyKey::aoApply, RgResidencyKey::velocity, RgResidencyKey::contactShadow,
			RgResidencyKey::pointShadow, RgResidencyKey::shadowVariants})
		CHECK(r.has(key));
	// 四枚应用事实还没补：fsrModule 必须是 false（应用侧唯一补点在 main_impl）。
	CHECK_FALSE(r.has(RgResidencyKey::fsrModule));
	CHECK_FALSE(r.has(RgResidencyKey::tlas));
	CHECK_FALSE(r.has(RgResidencyKey::rtao));
	CHECK_FALSE(r.has(RgResidencyKey::rtgiRealtimeModule));
	// 默认 shadow 档是 csm / izb 关 / picking 关，三枚派生位必须是假。
	CHECK_FALSE(r.has(RgResidencyKey::evssmModule));
	CHECK_FALSE(r.has(RgResidencyKey::izb));
	CHECK_FALSE(r.has(RgResidencyKey::pickingService));
}

}  // namespace Knodax
