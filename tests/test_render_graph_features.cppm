module;
/**
 * test_render_graph_features —— S0 特性层地基（纯 CPU，无设备）
 *
 * 被测 = rgl/scene/render_graph_features.cppm + :impl：
 *   ① 目录自洽（每个语义档的候选都在实现组里、每个前置特性都存在）；
 *   ② 配置 → 艺术意图的映射（不含实现 id）；
 *   ③ resolve 纯函数 / 确定性 hash / 不降级；
 *   ④ 会话 override 不落盘、不能越权；
 *   ⑤ 运行期编辑事务的拒绝面；
 *   ⑥ provenance 每个 pass/附件都有主；
 *   ⑦ 目录申报的 provides == 装饰器实际产出的 pass/附件（真调装饰器对账）。
 *
 * 本文件不启动引擎、不建 VkDevice；`render_graph` 在这里只做纯数据变换。
 */
#include <doctest/doctest.h>
export module test_render_graph_features;

import rlstd;
import render_graph;
import render_graph_features;
import runtime_config;
import shadow_config;
import scene_config;                  // SceneConfig{}：aa / ao 节点参数默认值来源
import render_graph_feature_compiler;  // adoptFeature / compileFeatures（provenance 整条序列）
import offgraph_contract;  // S4a：五个申报名常量 + RgOffGraphWorkDecl 锚点字段

namespace RGL {
namespace {

/** 所有能力都可用（阳性基线；反向用例再逐项清零）。 */
RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/** S3c：默认 RuntimeConfig 的 denoise 门开着而 realtime 关 = 非法；合法基准要显式关。 */
RuntimeConfig baseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiDenoiseShape = false;
	runtime.rtgiDenoiseSplitTail = false;
	return runtime;
}

/** 名字是否在列表里。 */
bool has(const std::vector<std::string>& names, std::string_view name) {
	return std::ranges::any_of(names, [&](const std::string& n) { return n == name; });
}

/** 取图里所有 pass 名（对账用）。 */
std::vector<std::string> passNames(const RgGraphDesc& desc) {
	std::vector<std::string> names;
	for (const auto& pass : desc.passes)
		names.push_back(pass.name);
	return names;
}

/** 取图里所有附件名（对账用）。 */
std::vector<std::string> attachmentNames(const RgGraphDesc& desc) {
	std::vector<std::string> names;
	for (const auto& att : desc.attachments)
		names.push_back(att.name);
	return names;
}

/** after 里比 before 多出来的名字（同名多次出现也算新增）。 */
std::vector<std::string> addedNames(const std::vector<std::string>& before,
	const std::vector<std::string>& after) {
	std::vector<std::string> added;
	for (const auto& name : after) {
		const auto beforeCount = std::ranges::count(before, name);
		const auto afterCount = std::ranges::count(after, name);
		if (afterCount > beforeCount && !has(added, name))
			added.push_back(name);
	}
	return added;
}

/** 某 pass 的归属（未命中返回 unknown 条目）。 */
RgProvenanceEntry ownerOfPass(const RgProvenance& provenance, std::string_view name) {
	const auto it = std::ranges::find_if(provenance.passes,
		[&](const RgProvenanceEntry& e) { return e.name == name; });
	return it == provenance.passes.end() ? RgProvenanceEntry{} : *it;
}

/** 某附件的归属（未命中返回 unknown 条目）。 */
RgProvenanceEntry ownerOfAttachment(const RgProvenance& provenance, std::string_view name) {
	const auto it = std::ranges::find_if(provenance.attachments,
		[&](const RgProvenanceEntry& e) { return e.name == name; });
	return it == provenance.attachments.end() ? RgProvenanceEntry{} : *it;
}

/** 某特性 id 的报告条目。 */
RgFeatureReportEntry reportEntry(const RgFeatureReport& report, std::string_view id) {
	const auto it = std::ranges::find_if(report.entries,
		[&](const RgFeatureReportEntry& e) { return e.id == id; });
	return it == report.entries.end() ? RgFeatureReportEntry{} : *it;
}

/** 断言一批新增 pass/附件都在该特性的 provides 里（申报 = 实际）。 */
void checkDeclared(const RgFeatureCatalog& catalog, const std::string& feature,
	const std::vector<std::string>& passes, const std::vector<std::string>& attachments) {
	const auto* impl = catalog.implementation(feature);
	REQUIRE(impl != nullptr);
	for (const auto& pass : passes)
		CHECK_MESSAGE(has(impl->providesPasses, pass),
			feature << " 申报的 pass 里没有实际产出的 '" << pass << "'");
	for (const auto& att : attachments)
		CHECK_MESSAGE(has(impl->providesAttachments, att),
			feature << " 申报的附件里没有实际产出的 '" << att << "'");
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：目录自洽
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("特性目录自洽：语义档候选 → 实现组 → 具体实现三层同名") {
	const auto catalog = builtinFeatureCatalog();
	CHECK(catalog.basePreset == "builtin.deferred");
	CHECK(has(catalog.basePasses, "geometry"));
	CHECK(has(catalog.basePasses, "light"));
	CHECK(has(catalog.basePasses, "tonemap"));
	CHECK(has(catalog.basePasses, "shadow"));
	CHECK(has(catalog.baseAttachments, "swapchain"));
	CHECK(has(catalog.baseAttachments, "scene_hdr"));
	CHECK(has(catalog.baseAttachments, "shadow_map"));

	CHECK_FALSE(catalog.intentSlots.empty());
	CHECK_FALSE(catalog.implementationSlots.empty());
	CHECK_FALSE(catalog.implementations.empty());

	for (const auto& slot : catalog.intentSlots) {
		const auto* implementationSlot = catalog.implementationSlot(slot.implementationSlot);
		REQUIRE_MESSAGE(implementationSlot != nullptr, "语义槽 " << slot.id << " 的实现组不存在");
		CHECK_FALSE(slot.choices.empty());
		CHECK_MESSAGE(std::ranges::any_of(slot.choices, [&](const RgIntentChoice& c) {
				return c.choice == slot.defaultChoice;
			}),
			"语义槽 " << slot.id << " 的 defaultChoice 不在 choices 里");
		for (const auto& choice : slot.choices) {
			CHECK_FALSE(choice.implementations.empty());
			for (const auto& id : choice.implementations) {
				const auto* impl = catalog.implementation(id);
				REQUIRE_MESSAGE(impl != nullptr, slot.id << " 的档 " << choice.choice
					<< " 引用了不存在的实现 " << id);
				CHECK_MESSAGE(impl->implementationSlot == slot.implementationSlot,
					id << " 不属于实现组 " << slot.implementationSlot);
				CHECK_MESSAGE(has(implementationSlot->alternatives, id),
					id << " 不在实现组的 alternatives 里");
			}
		}
	}

	for (const auto& slot : catalog.implementationSlots) {
		CHECK_FALSE(slot.alternatives.empty());
		CHECK_MESSAGE(has(slot.alternatives, slot.defaultAlternative),
			slot.id << " 的 defaultAlternative 不在 alternatives 里");
		for (const auto& id : slot.alternatives) {
			const auto* impl = catalog.implementation(id);
			REQUIRE_MESSAGE(impl != nullptr, slot.id << " 的替代项 " << id << " 不存在");
			CHECK(impl->implementationSlot == slot.id);
		}
	}

	// id 唯一：重复 id 会让 resolver 的线性查找静默取第一个。
	for (size_t i = 0; i < catalog.implementations.size(); ++i)
		for (size_t j = i + 1; j < catalog.implementations.size(); ++j)
			CHECK(catalog.implementations[i].id != catalog.implementations[j].id);

	// requiresFeatures 必须指得到目录里的项（拼错 = 永远 missingFeature = 假不可用）。
	for (const auto& impl : catalog.implementations)
		for (const auto& required : impl.requiresFeatures)
			CHECK_MESSAGE(catalog.implementation(required) != nullptr,
				impl.id << " 依赖了不存在的特性 " << required);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：配置 → 艺术意图（不含实现 id）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("builtinIntent：配置枚举映射成语义档，且不出现实现名") {
	RuntimeConfig runtime;
	ShadowConfig shadow;
	auto state = builtinIntent(runtime, shadow);
	CHECK(state.preset == "builtin.deferred");

	const auto choiceOf = [&](std::string_view slot) -> std::string {
		const auto it = std::ranges::find_if(state.intent,
			[&](const RgIntentSlotState& s) { return s.slot == slot; });
		return it == state.intent.end() ? std::string{} : it->choice;
	};
	CHECK(choiceOf("shadow.quality") == "hard");  // 代码默认 csm
	CHECK(choiceOf("aa") == "off");
	CHECK(choiceOf("ao") == "screen");
	CHECK(choiceOf("gi") == "baked");
	CHECK(choiceOf("contact_shadow") == "off");
	CHECK(choiceOf("point_shadows") == "off");

	// 换配置：每个语义槽都要跟着换，且不得把 evssm/fsr/rtao 这些实现名写进意图。
	runtime.aa = AaMode::fsr;
	runtime.aoMode = AoMode::rtao;
	runtime.rtgiRealtime = true;
	runtime.ssrEnabled = true;
	runtime.velocityField = true;
	runtime.velocityObjectMotion = true;
	runtime.rtgiDi = true;
	shadow.mode = ShadowMode::evssm;
	shadow.izb = true;
	shadow.contactShadow = ContactShadowMode::rayTraced;
	shadow.pointShadows = PointShadowMode::rt;
	state = builtinIntent(runtime, shadow);
	CHECK(choiceOf("shadow.quality") == "very_soft");
	CHECK(choiceOf("aa") == "upscale");
	CHECK(choiceOf("ao") == "ray");
	CHECK(choiceOf("gi") == "realtime");
	CHECK(choiceOf("contact_shadow") == "ray");
	CHECK(choiceOf("point_shadows") == "ray");

	const auto featureOf = [&](std::string_view id) -> bool {
		const auto it = std::ranges::find_if(state.orthogonal,
			[&](const RgFeatureState& s) { return s.id == id; });
		return it != state.orthogonal.end() && it->enabled;
	};
	CHECK(featureOf("ssr"));
	CHECK(featureOf("velocity"));
	CHECK(featureOf("velocity_skinned"));
	CHECK(featureOf("shadow.izb"));
	CHECK(featureOf("rtgi.di"));

	// W3：water 标量参数从 RuntimeConfig 种进图状态，schema 与种子同一份名字表。
	runtime.water.level = 1.5f;
	state = builtinIntent(runtime, shadow);
	const auto water = std::ranges::find_if(state.orthogonal,
		[](const RgFeatureState& s) { return s.id == "water"; });
	REQUIRE(water != state.orthogonal.end());
	const auto level = std::ranges::find_if(water->params,
		[](const RgParamValue& v) { return v.name == "level"; });
	REQUIRE(level != water->params.end());
	CHECK(level->number == doctest::Approx(1.5));
	// 目录必须先落地再取指针：`builtinFeatureCatalog().nodeParamSchema(...)` 的目录是临时量，
	// 指针在语句末就悬空（实测：唯一超过 SSO 的参数名读出的是已释放堆字节）。
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgNodeParamSchema* waterSchema = catalog.nodeParamSchema("water");
	REQUIRE(waterSchema != nullptr);
	CHECK(waterSchema->params.size() == water->params.size());
	for (const RgParamValue& value : water->params)
		CHECK_MESSAGE(std::ranges::any_of(waterSchema->params,
			[&](const RgParamDesc& desc) { return desc.name == value.name; }),
			"seeded param '" << value.name << "' 不在 water schema 里");

	// 艺术意图不含实现 id：整份状态的字符串里不能出现目录里的实现名。
	for (const auto& slot : state.intent)
		for (const auto& impl : builtinFeatureCatalog().implementations)
			CHECK_MESSAGE(slot.choice != impl.id,
				"艺术意图的 choice 竟然是实现 id " << impl.id);
}

TEST_CASE("point_shadows 五档：意图档名 → 实现 id → 能力/常驻声明") {
	// I2 Phase 1c：off 之外四档共用同一条 point_shadow pass，但各有自己的意图名与实现 id。
	// 变异红线：任一档的 choice 退回旧 "ray"（或在 builtinIntent 里漏一档）→ choice 断言红；
	// 新实现漏 requiresCapabilities / tlas → 能力与常驻断言红；evssm 提前摘掉 RT 声明 →
	// 缺能力分支红（本阶段它共用含 RayQuery 的 SPV，见 catalog 里的 Phase 3 TODO）。
	struct Row {
		PointShadowMode mode;
		const char* choice;
		const char* id;
	};
	constexpr Row kRows[] = {
		{PointShadowMode::off, "off", "point_shadows.off"},
		{PointShadowMode::rt, "ray", "point_shadows.rt"},
		{PointShadowMode::rtSsp, "rt_ssp", "point_shadows.rt_ssp"},
		{PointShadowMode::evssm, "evssm", "point_shadows.evssm"},
		{PointShadowMode::hybrid, "hybrid", "point_shadows.hybrid"},
	};
	const auto catalog = builtinFeatureCatalog();
	const auto capability = allCapabilities();
	for (const Row& row : kRows) {
		ShadowConfig shadow;
		shadow.pointShadows = row.mode;
		const auto state = builtinIntent(baseRuntime(), shadow);
		const auto choice = std::ranges::find_if(state.intent,
			[](const RgIntentSlotState& s) { return s.slot == "point_shadows"; });
		REQUIRE(choice != state.intent.end());
		CHECK_MESSAGE(choice->choice == row.choice, pointShadowModeName(row.mode));

		const auto report = resolve(state, catalog, capability);
		const auto* resolution = report.find("point_shadows");
		REQUIRE(resolution != nullptr);
		CHECK(resolution->status == RgResolutionStatus::resolved);
		CHECK_MESSAGE(resolution->implementation == row.id, pointShadowModeName(row.mode));

		const auto* impl = catalog.implementation(row.id);
		REQUIRE(impl != nullptr);
		if (row.mode == PointShadowMode::off) {
			CHECK(impl->requiresCapabilities.empty());
			CHECK(impl->requiresResidency.empty());
			CHECK(impl->providesPasses.empty());
			continue;
		}
		constexpr std::array kCapabilityKeys{RgCapabilityKey::rayTracing,
			RgCapabilityKey::accelerationStructure};
		for (const auto key : kCapabilityKeys)
			CHECK(std::ranges::find(impl->requiresCapabilities, key)
				!= impl->requiresCapabilities.end());
		constexpr std::array kResidencyKeys{RgResidencyKey::pointShadow, RgResidencyKey::tlas};
		for (const auto key : kResidencyKeys)
			CHECK(std::ranges::find(impl->requiresResidency, key)
				!= impl->requiresResidency.end());
		// 下一批收口第 3 刀：evssm/hybrid 的两枚图节点体在启动装配期构造，
		// 运行期切换靠这枚常驻键干净拒绝；rt/rt_ssp 的图里没有它们，不该要求。
		const bool wantsPointEvssmModule = row.id == std::string_view{"point_shadows.evssm"}
			|| row.id == std::string_view{"point_shadows.hybrid"};
		CHECK_MESSAGE((std::ranges::find(impl->requiresResidency,
						  RgResidencyKey::pointEvssmModule)
			              != impl->requiresResidency.end())
				== wantsPointEvssmModule,
			pointShadowModeName(row.mode));
		CHECK(std::ranges::find(impl->providesPasses, std::string{"point_shadow"})
			!= impl->providesPasses.end());
		CHECK(std::ranges::find(impl->providesAttachments, std::string{"point_shadow"})
			!= impl->providesAttachments.end());
		// 常驻判定：第一缺项 = pointShadow（声明序），两枚齐备 = 可用。
		const auto missing = missingResidency(*impl, RgResidency{});
		REQUIRE(missing.has_value());
		CHECK(*missing == RgResidencyKey::pointShadow);
		RgResidency resident;
		resident.set(RgResidencyKey::pointShadow);
		resident.set(RgResidencyKey::tlas);
		resident.set(RgResidencyKey::pointEvssmModule);  // 只有 evssm/hybrid 要求；多设无副作用
		CHECK_FALSE(missingResidency(*impl, resident).has_value());
	}

	// 缺 RT 能力：四档非 off 全部 unavailable（evssm 本阶段同判），且不悄悄换档。
	auto noRt = capability;
	noRt.set(RgCapabilityKey::rayTracing, false);
	for (const Row& row : kRows) {
		if (row.mode == PointShadowMode::off)
			continue;
		ShadowConfig shadow;
		shadow.pointShadows = row.mode;
		const auto report = resolve(builtinIntent(baseRuntime(), shadow), catalog, noRt);
		const auto* resolution = report.find("point_shadows");
		REQUIRE(resolution != nullptr);
		CHECK(resolution->status == RgResolutionStatus::unavailable);
		CHECK(resolution->implementation.empty());
		CHECK(resolution->refusal.code == RgRefusalCode::capabilityMissing);
		CHECK_MESSAGE(resolution->refusal.feature == row.id, pointShadowModeName(row.mode));
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：resolve 纯函数 / 确定性 / 不降级
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("resolve：同输入同 hash；状态顺序无关；解析结果按语义档") {
	const auto catalog = builtinFeatureCatalog();
	const auto capability = allCapabilities();
	RuntimeConfig runtime;
	ShadowConfig shadow;
	runtime.aa = AaMode::taa;
	runtime.aoMode = AoMode::rtao;
	runtime.rtgiRealtime = true;
	runtime.ssrEnabled = true;
	shadow.mode = ShadowMode::pcss;
	shadow.contactShadow = ContactShadowMode::screenSpace;
	shadow.pointShadows = PointShadowMode::rt;
	const auto state = builtinIntent(runtime, shadow);

	const auto first = resolve(state, catalog, capability);
	const auto second = resolve(state, catalog, capability);
	CHECK(first.stateHash == second.stateHash);
	CHECK(first.resolutions.size() == catalog.intentSlots.size());

	const auto implOf = [&](std::string_view slot) -> std::string {
		const auto* r = first.find(slot);
		return r ? r->implementation : std::string{};
	};
	CHECK(implOf("shadow.quality") == "shadow.pcss");
	CHECK(implOf("aa") == "aa.taa");
	CHECK(implOf("ao") == "ao.rtao");
	CHECK(implOf("gi") == "gi.realtime");
	CHECK(implOf("contact_shadow") == "contact_shadow.ss");
	CHECK(implOf("point_shadows") == "point_shadows.rt");

	// 状态里的向量顺序不该影响 hash（canonical 化按 id 排序）。
	auto reordered = state;
	const auto reverse = [](auto& values) {
		for (size_t i = 0, j = values.size(); i + 1 < j; ++i, --j) {
			auto tmp = std::move(values[i]);
			values[i] = std::move(values[j - 1]);
			values[j - 1] = std::move(tmp);
		}
	};
	reverse(reordered.intent);
	reverse(reordered.orthogonal);
	const auto third = resolve(reordered, catalog, capability);
	CHECK(third.stateHash == first.stateHash);
}

TEST_CASE("resolve：缺能力 = unavailable，不偷偷换成另一个语义档") {
	const auto catalog = builtinFeatureCatalog();
	auto capability = allCapabilities();
	capability.set(RgCapabilityKey::rayTracing, false);

	RuntimeConfig runtime;
	ShadowConfig shadow;
	runtime.rtgiRealtime = true;  // 语义意图 = realtime
	const auto state = builtinIntent(runtime, shadow);
	const auto report = resolve(state, catalog, capability);
	const auto* gi = report.find("gi");
	REQUIRE(gi != nullptr);
	CHECK(gi->status == RgResolutionStatus::unavailable);
	CHECK(gi->implementation.empty());  // 关键：不回落成 gi.baked
	CHECK(gi->refusal.code == RgRefusalCode::capabilityMissing);
	CHECK(gi->refusal.feature == "gi.realtime");

	// 反向半边：同一意图给足能力就 resolved（证明拒绝来自能力，不是常开）。
	const auto ok = resolve(state, catalog, allCapabilities());
	CHECK(ok.find("gi")->status == RgResolutionStatus::resolved);
	CHECK(ok.find("gi")->implementation == "gi.realtime");
}

TEST_CASE("resolve：gi baked 与 realtime 共用 bake，但能力缺失仍显式不可用") {
	const auto catalog = builtinFeatureCatalog();
	auto capability = allCapabilities();
	capability.set(RgCapabilityKey::rtgiBake, false);

	RuntimeConfig runtime;
	ShadowConfig shadow;
	runtime.rtgiRealtime = false;  // baked
	const auto state = builtinIntent(runtime, shadow);
	const auto report = resolve(state, catalog, capability);
	const auto* gi = report.find("gi");
	REQUIRE(gi != nullptr);
	CHECK(gi->status == RgResolutionStatus::unavailable);
	CHECK(gi->implementation.empty());
	CHECK(gi->refusal.code == RgRefusalCode::capabilityMissing);
	CHECK(gi->refusal.anchor == "rtgiBake");
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：会话 override
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("override：命中候选就切；不写回意图；越权/缺能力只记 overrideRefusal") {
	const auto catalog = builtinFeatureCatalog();
	const auto capability = allCapabilities();
	RuntimeConfig runtime;
	ShadowConfig shadow;
	runtime.aa = AaMode::taa;
	const auto state = builtinIntent(runtime, shadow);
	const auto report = resolve(state, catalog, capability);
	CHECK(report.find("aa")->implementation == "aa.taa");

	// 同一语义档（off）的候选只有 aa.off；override 到 aa.taa 属于越权。
	std::array<RgResolutionOverride, 1> overrides{{
		{.implementationSlot = "aa", .implementation = "aa.taa"}}};
	RuntimeConfig offRuntime;
	const auto offState = builtinIntent(offRuntime, shadow);
	const auto rejected = resolve(offState, catalog, capability, overrides);
	CHECK(rejected.find("aa")->implementation == "aa.off");       // 回落到语义档默认
	CHECK(rejected.find("aa")->overrideRefusal.code == RgRefusalCode::overrideRejected);
	CHECK(offState.intent == builtinIntent(offRuntime, shadow).intent);  // 意图没被改

	// 缺能力的 override：同样不越权，但原因是 capabilityMissing。
	auto noFsr = capability;
	noFsr.set(RgCapabilityKey::fsrUpscaler, false);
	std::array<RgResolutionOverride, 1> fsrOverride{{
		{.implementationSlot = "aa", .implementation = "aa.fsr"}}};
	auto fastRuntime = runtime;
	fastRuntime.aa = AaMode::fsr;
	fastRuntime.velocityField = true;
	const auto fsrState = builtinIntent(fastRuntime, shadow);
	const auto noFsrReport = resolve(fsrState, catalog, noFsr, fsrOverride);
	CHECK(noFsrReport.find("aa")->status == RgResolutionStatus::unavailable);
	CHECK(noFsrReport.find("aa")->overrideRefusal.code == RgRefusalCode::capabilityMissing);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 5：运行期编辑事务
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("applyGraphEdit：改语义档/正交开关；失败不写半态；组替代项不可直接 enable") {
	const auto catalog = builtinFeatureCatalog();
	RuntimeConfig runtime;
	ShadowConfig shadow;
	auto state = builtinIntent(runtime, shadow);

	const auto choiceOf = [&](std::string_view slot) -> std::string {
		const auto it = std::ranges::find_if(state.intent,
			[&](const RgIntentSlotState& s) { return s.slot == slot; });
		return it == state.intent.end() ? std::string{} : it->choice;
	};

	CHECK(applyGraphEdit(state, catalog,
		RgGraphEdit{.kind = RgGraphEditKind::setIntentChoice, .slot = "aa",
			.choice = "upscale"}).refused() == false);
	CHECK(choiceOf("aa") == "upscale");

	// 组切换 = 一条编辑；resolver 随后选到新实现（不打补丁）。
	// aa.fsr 的前置 = velocity（配置层由 aa 蕴含派生；这里显式把意图里的那条正交开关打开）。
	CHECK(applyGraphEdit(state, catalog,
		RgGraphEdit{.kind = RgGraphEditKind::setFeatureEnabled, .feature = "velocity",
			.enabled = true}).refused() == false);
	auto capability = allCapabilities();
	CHECK(resolve(state, catalog, capability).find("aa")->implementation == "aa.fsr");

	CHECK(applyGraphEdit(state, catalog,
		RgGraphEdit{.kind = RgGraphEditKind::setFeatureEnabled, .feature = "ssr",
			.enabled = true}).refused() == false);
	CHECK(std::ranges::any_of(state.orthogonal, [](const RgFeatureState& f) {
		return f.id == "ssr" && f.enabled;
	}));

	const auto before = state;
	CHECK(applyGraphEdit(state, catalog,
		RgGraphEdit{.kind = RgGraphEditKind::setIntentChoice, .slot = "nope",
			.choice = "off"}).code == RgRefusalCode::unknownSlot);
	CHECK(applyGraphEdit(state, catalog,
		RgGraphEdit{.kind = RgGraphEditKind::setIntentChoice, .slot = "aa",
			.choice = "nope"}).code == RgRefusalCode::unknownChoice);
	CHECK(applyGraphEdit(state, catalog,
		RgGraphEdit{.kind = RgGraphEditKind::setFeatureEnabled, .feature = "nope",
			.enabled = true}).code == RgRefusalCode::unknownFeature);
	CHECK(applyGraphEdit(state, catalog,
		RgGraphEdit{.kind = RgGraphEditKind::setFeatureEnabled, .feature = "aa.taa",
			.enabled = true}).code == RgRefusalCode::invalidEdit);
	CHECK(state.intent.size() == before.intent.size());
	CHECK(state.orthogonal.size() == before.orthogonal.size());
}

/**
 * `rgEffectiveChoice`（审计 D13：这条规则原先 resolver 两份、编辑器两份，各自注释「同口径」）。
 * 两条各断言一次：state 有覆盖取覆盖值，无覆盖取目录缺省。
 * 阳性锚点：变异 = 函数恒返回 defaultChoice（第一半红）或恒返回 state 里的值（后两半红）。
 */
TEST_CASE("rgEffectiveChoice：state 有覆盖用覆盖值，无覆盖用目录缺省") {
	const auto catalog = builtinFeatureCatalog();
	const auto* slot = catalog.intentSlot("shadow.quality");
	REQUIRE(slot != nullptr);
	CHECK(slot->defaultChoice == "hard");  // 目录缺省（本用例的对照组）

	// 无覆盖：state 里没有这条槽 ⟹ 目录缺省。
	RgGraphState untouched;
	untouched.intent.push_back(
		RgIntentSlotState{.slot = "aa", .choice = "upscale"});  // 别的槽有值不算覆盖
	CHECK(rgEffectiveChoice(untouched, *slot) == "hard");

	// 有覆盖：state 里存了这条槽 ⟹ 用存值（哪怕与缺省不同档）。
	RgGraphState overridden;
	overridden.intent.push_back(
		RgIntentSlotState{.slot = "shadow.quality", .choice = "very_soft"});
	CHECK(rgEffectiveChoice(overridden, *slot) == "very_soft");

	// 与 resolver 同一条规则：编辑前后各比一次，effective choice 与实际解析出的档同源。
	RgGraphState state = builtinIntent(baseRuntime(), ShadowConfig{}, false);
	CHECK(rgEffectiveChoice(state, *slot) == "hard");
	REQUIRE_FALSE(applyGraphEdit(state, catalog,
		RgGraphEdit{.kind = RgGraphEditKind::setIntentChoice, .slot = "shadow.quality",
			.choice = "soft"}).refused());
	CHECK(rgEffectiveChoice(state, *slot) == "soft");
	const auto report = resolve(state, catalog, allCapabilities(), {});
	const auto* resolution = report.find("shadow.quality");
	REQUIRE(resolution != nullptr);
	CHECK(resolution->implementation == "shadow.pcss");  // soft 档的唯一候选
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 6：provenance —— 每个 pass/附件都有主
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("provenance：base + ssr/velocity/taa 装饰后每个 pass/附件都有主") {
	const auto catalog = builtinFeatureCatalog();
	const auto capability = allCapabilities();
	// 🔴 基准必须是**合法**组合（`baseRuntime` 显式关掉 restir/denoise 门）：velocity 今天走
	// `adoptFeature`，而它会先看 `report.selectionRefusal`（整份状态非法 = 任何特性都不落图）。
	// 默认 RuntimeConfig 的 restir/denoise 门是开的而 realtime 关 ⟹ 那条非法会先挡住本用例。
	// ⚠ `buildProvenance` 不看这条判据（只读归属表），所以旧写法在它那里是绿的——别据此
	//   认为"非法组合也能落图"。
	RuntimeConfig runtime = baseRuntime();
	ShadowConfig shadow;
	runtime.aa = AaMode::taa;
	runtime.ssrEnabled = true;
	runtime.velocityField = true;
	runtime.velocityObjectMotion = true;
	runtime.rtgiRealtime = false;  // 本用例只验可枚举的特性；RTGI 前缀在下一组
	const auto state = builtinIntent(runtime, shadow);
	const auto report = resolve(state, catalog, capability);

	RgGraphDesc desc = deferredRenderGraphDesc();
	buildShadowBasePasses(desc, 4096u);

	// 与装配序同序（ssr → velocity → velocity_skinned → taa），并逐特性对账申报。
	// P2-a（2026-12-08）起 velocity / velocity_skinned 走 `adoptFeature`、P2-c 第一半（同日，
	// §7 T7a）起 ssr、第二半（同日，§7 T7b1）起 taa 也走（三枚旧装饰器都已删）⟹ 本用例现在
	// **四枚全走目录入口**，申报对账（`checkDeclared`）因此真的在钉"落图产物 = 目录申报"。
	auto beforePasses = passNames(desc);
	auto beforeAttachments = attachmentNames(desc);
	const auto ssrRefusal = adoptFeature(desc, catalog, state, report, "ssr");
	INFO("ssr adopt 被拒：" << ssrRefusal.message);
	REQUIRE_FALSE(ssrRefusal.refused());
	checkDeclared(catalog, "ssr", addedNames(beforePasses, passNames(desc)),
		addedNames(beforeAttachments, attachmentNames(desc)));

	beforePasses = passNames(desc);
	beforeAttachments = attachmentNames(desc);
	const auto velocityRefusal = adoptFeature(desc, catalog, state, report, "velocity");
	INFO("velocity adopt 被拒：" << velocityRefusal.message);
	REQUIRE_FALSE(velocityRefusal.refused());
	checkDeclared(catalog, "velocity", addedNames(beforePasses, passNames(desc)),
		addedNames(beforeAttachments, attachmentNames(desc)));

	beforePasses = passNames(desc);
	beforeAttachments = attachmentNames(desc);
	const auto skinnedRefusal = adoptFeature(desc, catalog, state, report, "velocity_skinned");
	INFO("velocity_skinned adopt 被拒：" << skinnedRefusal.message);
	REQUIRE_FALSE(skinnedRefusal.refused());
	checkDeclared(catalog, "velocity_skinned", addedNames(beforePasses, passNames(desc)),
		addedNames(beforeAttachments, attachmentNames(desc)));

	beforePasses = passNames(desc);
	beforeAttachments = attachmentNames(desc);
	const auto taaRefusal = adoptFeature(desc, catalog, state, report, "aa.taa");
	INFO("aa.taa adopt 被拒：" << taaRefusal.message);
	REQUIRE_FALSE(taaRefusal.refused());
	checkDeclared(catalog, "aa.taa", addedNames(beforePasses, passNames(desc)),
		addedNames(beforeAttachments, attachmentNames(desc)));

	const auto provenance = buildProvenance(desc, catalog, state, report);
	CHECK(provenance.unknownCount() == 0);

	CHECK(ownerOfPass(provenance, "ssr").feature == "ssr");
	CHECK(ownerOfPass(provenance, "ssr_trace").feature == "ssr");
	CHECK(ownerOfAttachment(provenance, "ssr_applied").feature == "ssr");
	CHECK(ownerOfPass(provenance, "velocity").feature == "velocity");
	CHECK(ownerOfAttachment(provenance, "velocity").feature == "velocity");
	CHECK(ownerOfPass(provenance, "velocity_skinned").feature == "velocity_skinned");
	CHECK(ownerOfPass(provenance, "taa").feature == "aa.taa");
	CHECK(ownerOfPass(provenance, "taa_commit").feature == "aa.taa");
	CHECK(ownerOfAttachment(provenance, "taa_out").feature == "aa.taa");
	CHECK(ownerOfAttachment(provenance, "taa_hist").feature == "aa.taa");
	CHECK(ownerOfPass(provenance, "light").owner == RgProvenanceOwnerKind::base);
	CHECK(ownerOfPass(provenance, "shadow").owner == RgProvenanceOwnerKind::base);
	CHECK(ownerOfAttachment(provenance, "shadow_map").owner == RgProvenanceOwnerKind::base);
}

// ── P2b：material.transmission 的自动激活 + 申报对账 + 归属 ──────────────────────────────
// 变异红线：自动激活判据丢掉 sceneHasTransmission（恒 false）→ ② 的 active/落图红；
// 恒 true → ① 的"没透射不激活"红；provides 少报附件/ pass → checkDeclared 红。
TEST_CASE("material.transmission：场景有 transmission 才自动激活；目录申报 = 实际落图；有归属") {
	const auto catalog = builtinFeatureCatalog();
	const auto capability = allCapabilities();
	RuntimeConfig runtime = baseRuntime();
	ShadowConfig shadow;
	const auto transmissionFeature = [](const RgGraphState& s) {
		return std::ranges::find_if(s.orthogonal,
			[](const RgFeatureState& f) { return f.id == "material.transmission"; });
	};
	// ① 无透射场景：状态里有这项但 disabled（builtinIntent 恒追加），解析不激活 ⟹ 不落图。
	{
		const auto state = builtinIntent(runtime, shadow, false, /*sceneHasTransmission=*/false);
		const auto feature = transmissionFeature(state);
		REQUIRE(feature != state.orthogonal.end());
		CHECK_FALSE(feature->enabled);
	}
	// ② 有透射：自动激活（不设强制关门），落图产物与 provides 对上、provenance 有主。
	const auto state = builtinIntent(runtime, shadow, false, /*sceneHasTransmission=*/true);
	const auto feature = transmissionFeature(state);
	REQUIRE(feature != state.orthogonal.end());
	CHECK(feature->enabled);
	const auto report = resolve(state, catalog, capability);
	CHECK(std::ranges::find(report.activeFeatures, "material.transmission")
		!= report.activeFeatures.end());

	RgGraphDesc desc = deferredRenderGraphDesc();
	buildShadowBasePasses(desc, 4096u);
	const auto beforePasses = passNames(desc);
	const auto beforeAttachments = attachmentNames(desc);
	const auto refusal = adoptFeature(desc, catalog, state, report, "material.transmission");
	INFO("material.transmission adopt 被拒：" << refusal.message);
	REQUIRE_FALSE(refusal.refused());
	checkDeclared(catalog, "material.transmission", addedNames(beforePasses, passNames(desc)),
		addedNames(beforeAttachments, attachmentNames(desc)));
	const auto provenance = buildProvenance(desc, catalog, state, report);
	CHECK(provenance.unknownCount() == 0);
	CHECK(ownerOfPass(provenance, "transmission_copy").feature == "material.transmission");
	CHECK(ownerOfAttachment(provenance, "transmission_color").feature == "material.transmission");
}

TEST_CASE("provenance：RTGI 链按 legacy 前缀归属，DI 用更长前缀胜出") {
	const auto catalog = builtinFeatureCatalog();
	const auto capability = allCapabilities();
	RuntimeConfig runtime;
	ShadowConfig shadow;
	runtime.rtgiRealtime = true;
	runtime.rtgiDi = true;
	const auto state = builtinIntent(runtime, shadow);
	const auto report = resolve(state, catalog, capability);

	RgGraphDesc desc;
	desc.passes = {
		RgPassDesc{.name = "rtgi_trace", .kind = RgPassKind::compute},
		RgPassDesc{.name = "restir_init", .kind = RgPassKind::compute},
		RgPassDesc{.name = "rtgi_di_initial", .kind = RgPassKind::compute},
	};
	desc.attachments = {
		RgAttachmentDesc{.name = "rtgi_signal", .kind = RgAttachmentKind::offscreen,
			.format = "rgba16_sfloat"},
		RgAttachmentDesc{.name = "rtgi_di_out", .kind = RgAttachmentKind::offscreen,
			.format = "rgba16_sfloat"},
		// P3a2a：两枚 RTGI 特性都申报了它（谁先落图谁 append，目录两边都 provides）。
		RgAttachmentDesc{.name = std::string{kSceneTlasResourceName},
			.kind = RgAttachmentKind::accelerationStructure},
		// P3a2c1：DI 灯 buffer 不匹配 `rtgi_di_` 前缀，靠 rtgi.di 的逐名申报归属。
		RgAttachmentDesc{.name = std::string{kDiLightBufferResourceName},
			.kind = RgAttachmentKind::buffer, .resident = true},
	};
	const auto provenance = buildProvenance(desc, catalog, state, report);
	CHECK(provenance.unknownCount() == 0);
	CHECK(ownerOfPass(provenance, "rtgi_trace").feature == "gi.realtime");
	CHECK(ownerOfPass(provenance, "restir_init").feature == "gi.realtime");
	CHECK(ownerOfPass(provenance, "rtgi_di_initial").feature == "rtgi.di");
	CHECK(ownerOfAttachment(provenance, "rtgi_signal").feature == "gi.realtime");
	CHECK(ownerOfAttachment(provenance, "rtgi_di_out").feature == "rtgi.di");
	// scene_tlas 一个附件一个 owner：exact 申报按 activeFeatures 序取第一个。
	// 不猜顺序：先断言实际次序（gi.realtime 在前），再断言 owner 就是它。
	const auto& active = report.activeFeatures;
	const auto giPos = std::ranges::find(active, "gi.realtime");
	const auto diPos = std::ranges::find(active, "rtgi.di");
	REQUIRE(giPos != active.end());
	REQUIRE(diPos != active.end());
	CHECK(giPos < diPos);
	CHECK(ownerOfAttachment(provenance, kSceneTlasResourceName).feature == "gi.realtime");
	// P3a2c1：灯 buffer 只由 rtgi.di 逐名申报（无前缀可匹配）⟹ 归属必须是它。
	CHECK(ownerOfAttachment(provenance, kDiLightBufferResourceName).feature == "rtgi.di");
	CHECK(catalog.implementation("gi.realtime")->legacy);
}

TEST_CASE("provenance：没有声明认领的 pass 必须显示 unknown（不装成 base）") {
	const auto catalog = builtinFeatureCatalog();
	const auto capability = allCapabilities();
	RuntimeConfig runtime;
	ShadowConfig shadow;
	const auto state = builtinIntent(runtime, shadow);
	const auto report = resolve(state, catalog, capability);
	RgGraphDesc desc;
	desc.passes = {RgPassDesc{.name = "mystery_pass", .kind = RgPassKind::compute}};
	const auto provenance = buildProvenance(desc, catalog, state, report);
	REQUIRE(provenance.passes.size() == 1);
	CHECK(provenance.passes[0].owner == RgProvenanceOwnerKind::unknown);
	CHECK(provenance.unknownCount() == 1);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 7：特性报告 / 名字表
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("featureReport：不可用/未选/未知三种状态分得开") {
	const auto catalog = builtinFeatureCatalog();
	RuntimeConfig runtime;
	ShadowConfig shadow;
	runtime.rtgiRealtime = true;
	runtime.ssrEnabled = true;
	auto state = builtinIntent(runtime, shadow);
	state.orthogonal.push_back(RgFeatureState{.id = "not_in_catalog", .enabled = true});

	auto capability = allCapabilities();
	capability.set(RgCapabilityKey::rayTracing, false);
	const auto report = resolve(state, catalog, capability);
	const auto features = buildFeatureReport(catalog, state, capability, report);

	CHECK(reportEntry(features, "gi.realtime").status == RgFeatureStatus::unavailable);
	CHECK(reportEntry(features, "gi.baked").status == RgFeatureStatus::inactive);
	CHECK(reportEntry(features, "ssr").status == RgFeatureStatus::active);
	CHECK(reportEntry(features, "not_in_catalog").status == RgFeatureStatus::unknown);
}

TEST_CASE("名字表：每个枚举值都有非空名字（加枚举必须同步）") {
	const std::array<RgSwitchCost, 4> costs{RgSwitchCost::hot, RgSwitchCost::graph,
		RgSwitchCost::device, RgSwitchCost::reload};
	for (const auto cost : costs)
		CHECK_FALSE(switchCostName(cost).empty());

	const auto codeCount = static_cast<uint8_t>(RgRefusalCode::count);
	for (uint8_t i = 0; i < codeCount; ++i)
		CHECK_FALSE(refusalCodeName(static_cast<RgRefusalCode>(i)).empty());

	const std::array<RgFeatureStatus, 4> statuses{RgFeatureStatus::active,
		RgFeatureStatus::inactive, RgFeatureStatus::unavailable, RgFeatureStatus::unknown};
	for (const auto status : statuses)
		CHECK_FALSE(featureStatusName(status).empty());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 9：S3c —— 生效闭包 + 第一条非法选择（五门矩阵 / DI 烘焙档 / 报告一致性）
// ═══════════════════════════════════════════════════════════════════════════

/** 按 id 改一条正交状态（前置守卫：缺 id = 0 例假绿）。 */
void setGate(RgGraphState& state, std::string_view id, bool enabled) {
	const auto it = std::ranges::find_if(state.orthogonal,
		[&](const RgFeatureState& feature) { return feature.id == id; });
	REQUIRE(it != state.orthogonal.end());
	it->enabled = enabled;
}

/** 合法 factory 档：realtime + denoise_shape / denoise_split_tail 生效，拒绝为空。 */
TEST_CASE("S3c 生效集：合法 factory 组合的 activeFeatures 与 selectionRefusal") {
	RuntimeConfig runtime = baseRuntime();
	runtime.rtgiRealtime = true;
	runtime.rtgiDenoiseShape = true;
	runtime.rtgiDenoiseSplitTail = true;
	const auto catalog = builtinFeatureCatalog();
	const auto state = builtinIntent(runtime, ShadowConfig{});
	const auto report = resolve(state, catalog, allCapabilities());

	CHECK_FALSE(report.selectionRefusal.refused());
	CHECK(has(report.activeFeatures, "gi.realtime"));
	CHECK(has(report.activeFeatures, "rtgi.denoise_shape"));
	CHECK(has(report.activeFeatures, "rtgi.denoise_split_tail"));
	CHECK_FALSE(has(report.activeFeatures, "rtgi.restir_spatial"));
	CHECK(has(activeFeatureIds(state, report), "gi.realtime"));  // 单一来源：直接读报告
}

/** 非法矩阵：每条只打开一个门（或一对），断言第一条拒绝点名缺哪个前置。 */
TEST_CASE("S3c 非法门矩阵：spatial / denoise_shape / split_tail 各有 missingFeature") {
	const auto catalog = builtinFeatureCatalog();
	const auto check = [&](RuntimeConfig runtime, std::string_view badId,
			std::string_view missing, bool realtime = false) {
		runtime.rtgiRealtime = realtime;
		auto state = builtinIntent(runtime, ShadowConfig{});
		if (badId == "rtgi.restir_spatial") setGate(state, badId, true);
		if (badId == "rtgi.denoise_shape") setGate(state, badId, true);
		if (badId == "rtgi.denoise_split_tail") setGate(state, badId, true);
		const auto report = resolve(state, catalog, allCapabilities());
		REQUIRE(report.selectionRefusal.refused());
		CHECK(report.selectionRefusal.code == RgRefusalCode::missingFeature);
		CHECK(report.selectionRefusal.feature == badId);
		CHECK(report.selectionRefusal.anchor == missing);
		CHECK_FALSE(has(report.activeFeatures, badId));
	};

	check(baseRuntime(), "rtgi.restir_spatial", "gi.realtime");
	check(baseRuntime(), "rtgi.denoise_shape", "gi.realtime");
	// split_tail 的 realtime 满足、denoise_shape 缺 → 第一条拒绝必须点 denoise_shape
	check(baseRuntime(), "rtgi.denoise_split_tail", "rtgi.denoise_shape", /*realtime=*/true);
}

TEST_CASE("S3c 传递闭包：前置自己不生效时，下游不假装 active，拒绝不点假满足") {
	auto runtime = baseRuntime();
	runtime.rtgiDenoiseSplitTail = true;  // denoise_shape 关 ⟹ split_tail 自己就不生效
	const auto catalog = builtinFeatureCatalog();
	const auto state = builtinIntent(runtime, ShadowConfig{});
	const auto report = resolve(state, catalog, allCapabilities());

	CHECK_FALSE(has(report.activeFeatures, "rtgi.denoise_shape"));
	CHECK_FALSE(has(report.activeFeatures, "rtgi.denoise_split_tail"));
	REQUIRE(report.selectionRefusal.refused());
	CHECK(report.selectionRefusal.feature == "rtgi.denoise_split_tail");  // 不是下游的假满足
	CHECK(report.selectionRefusal.anchor == "rtgi.denoise_shape");
}

TEST_CASE("S3c rtgi.di：蕴含烘焙能力（rtgiBake），不蕴含 realtime") {
	const auto catalog = builtinFeatureCatalog();
	RuntimeConfig noBake = baseRuntime();
	noBake.rtgiEnabled = false;  // rtgiBake 能力位由装配层从 rtgi.enabled 推出
	noBake.rtgiDi = true;
	auto capability = allCapabilities();
	capability.set(RgCapabilityKey::rtgiBake, false);
	const auto badReport = resolve(builtinIntent(noBake, ShadowConfig{}), catalog, capability);
	REQUIRE(badReport.selectionRefusal.refused());
	CHECK(badReport.selectionRefusal.code == RgRefusalCode::capabilityMissing);
	CHECK(badReport.selectionRefusal.feature == "rtgi.di");
	CHECK(badReport.selectionRefusal.anchor == "rtgiBake");
	CHECK(badReport.selectionRefusal.message.find("rtgi.enabled=false") != std::string::npos);

	// 回归锚：realtime=false + di=true + 烘焙在场 = 合法（di_point 的形态）
	RuntimeConfig diOnly = baseRuntime();
	diOnly.rtgiEnabled = true;
	diOnly.rtgiDi = true;
	const auto okState = builtinIntent(diOnly, ShadowConfig{});
	const auto okReport = resolve(okState, catalog, allCapabilities());
	CHECK_FALSE(okReport.selectionRefusal.refused());
	CHECK(has(okReport.activeFeatures, "rtgi.di"));
	CHECK_FALSE(has(okReport.activeFeatures, "gi.realtime"));
}

TEST_CASE("S3c 一致性：报告里每个正交项 active ⟺ 在 report.activeFeatures 里") {
	const auto catalog = builtinFeatureCatalog();
	for (bool realtime : {false, true}) {
		auto runtime = baseRuntime();
		runtime.rtgiRealtime = realtime;
		runtime.rtgiEnabled = true;
		runtime.rtgiDi = true;
		const auto state = builtinIntent(runtime, ShadowConfig{});
		const auto report = resolve(state, catalog, allCapabilities());
		const auto features = buildFeatureReport(catalog, state, allCapabilities(), report);
		for (const auto& impl : catalog.implementations) {
			if (!impl.implementationSlot.empty())
				continue;
			const bool reportedActive =
				reportEntry(features, impl.id).status == RgFeatureStatus::active;
			CHECK_MESSAGE(reportedActive == has(report.activeFeatures, impl.id), impl.id);
		}
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 10：S1b —— diagnostics 归属、节点参数 schema、setNodeParam 校验、provenance 序列
// ═══════════════════════════════════════════════════════════════════════════

/** 与 main:graph 同形的 base（deferred + 无条件 shadow）。 */
RgGraphDesc s1bBaseGraph() {
	RgGraphDesc desc = deferredRenderGraphDesc();
	buildShadowBasePasses(desc, 4096u);
	return desc;
}

/** 正交状态里按 id 查（未命中 = null）。 */
const RgFeatureState* stateFeature(const RgGraphState& state, std::string_view id) {
	const auto it = std::ranges::find_if(state.orthogonal,
		[&](const RgFeatureState& feature) { return feature.id == id; });
	return it == state.orthogonal.end() ? nullptr : &*it;
}

/** schema 内按参数名查（未命中 = null）。 */
const RgParamDesc* schemaParam(const RgNodeParamSchema& schema, std::string_view name) {
	const auto it = std::ranges::find_if(schema.params,
		[&](const RgParamDesc& param) { return param.name == name; });
	return it == schema.params.end() ? nullptr : &*it;
}

TEST_CASE("S1b diagnostics：builtinIntent 第三参让两枚诊断项进 state 与报告") {
	const auto catalog = builtinFeatureCatalog();
	const auto off = builtinIntent(baseRuntime(), ShadowConfig{});
	const auto on = builtinIntent(baseRuntime(), ShadowConfig{}, true);
	for (const auto* id : {"diagnostics.picking", "diagnostics.highlight"}) {
		const auto* offFeature = stateFeature(off, id);
		const auto* onFeature = stateFeature(on, id);
		REQUIRE(offFeature != nullptr);
		REQUIRE(onFeature != nullptr);
		CHECK_FALSE(offFeature->enabled);
		CHECK(onFeature->enabled);
		CHECK(reportEntry(buildFeatureReport(catalog, off, allCapabilities(),
			resolve(off, catalog, allCapabilities())), id).status == RgFeatureStatus::inactive);
		CHECK(reportEntry(buildFeatureReport(catalog, on, allCapabilities(),
			resolve(on, catalog, allCapabilities())), id).status == RgFeatureStatus::active);
	}
}

TEST_CASE("S1b 节点参数目录：宿主合法、名字唯一、范围有序、默认值取自配置结构体") {
	const auto catalog = builtinFeatureCatalog();
	const ShadowConfig shadowDefaults;
	const SceneConfig sceneDefaults;
	const RuntimeConfig runtimeDefaults;
	CHECK(catalog.nodeParams.size() == 5);
	for (const auto& schema : catalog.nodeParams) {
		const bool knownHost = catalog.intentSlot(schema.node) != nullptr
			? true : catalog.implementation(schema.node) != nullptr;
		CHECK(knownHost);
		// schema.slot 也必须是目录里的语义槽：编辑器的 effective choice 先按 id 查目录
		// （`rgEffectiveChoice` 要的是槽声明）。槽不在目录 ⟹ 面板读成「无档」而 resolver
		// 仍按 state 装配，两边各答各的。
		if (!schema.slot.empty())
			CHECK(catalog.intentSlot(schema.slot) != nullptr);
		for (size_t i = 0; i < schema.params.size(); ++i) {
			for (size_t j = 0; j < i; ++j)
				CHECK(schema.params[i].name != schema.params[j].name);
			if (schema.params[i].bounded)
				CHECK(schema.params[i].minValue <= schema.params[i].maxValue);
			CHECK(schema.params[i].effect == schema.effect);
		}
		CHECK(catalog.nodeParamSchema(schema.node) != nullptr);
	}
	const auto& shadow = *catalog.nodeParamSchema("shadow.quality");
	CHECK(shadow.effect == RgParamEffect::reload);
	CHECK(schemaParam(shadow, "soft.sun_degrees")->defaultValue == shadowDefaults.pcss.sunDegrees);
	CHECK(schemaParam(shadow, "soft.search_radius")->defaultValue
		== shadowDefaults.pcss.searchRadius);
	CHECK(schemaParam(shadow, "soft.max_penumbra")->defaultValue
		== shadowDefaults.pcss.maxPenumbra);
	CHECK(schemaParam(shadow, "soft.min_footprint_texels")->defaultValue
		== shadowDefaults.pcss.minFootprintTexels);
	CHECK(schemaParam(shadow, "izb.grid")->defaultValue
		== static_cast<double>(shadowDefaults.izbGrid));

	const auto& aa = *catalog.nodeParamSchema("aa");
	CHECK(aa.effect == RgParamEffect::hot);
	CHECK(schemaParam(aa, "temporal.feedback")->defaultValue == sceneDefaults.taaFeedback);
	CHECK(schemaParam(aa, "temporal.jitter_scale")->defaultValue == sceneDefaults.taaJitterScale);
	CHECK(schemaParam(aa, "temporal.base_space")->defaultBoolean == sceneDefaults.taaBaseSpace);
	CHECK(schemaParam(aa, "temporal.reprojection")->defaultBoolean
		== sceneDefaults.taaReprojection);
	const auto& ao = *catalog.nodeParamSchema("ao");
	CHECK(schemaParam(ao, "strength")->defaultValue == sceneDefaults.aoStrength);
	const auto& ssr = *catalog.nodeParamSchema("ssr");
	CHECK(ssr.slot.empty());  // 正交实现，不是语义槽
	CHECK(schemaParam(ssr, "max_distance_radii")->defaultValue
		== runtimeDefaults.ssr.maxDistanceRadii);
	CHECK(schemaParam(ssr, "thickness_px")->defaultValue == runtimeDefaults.ssr.thicknessPx);
	CHECK(schemaParam(ssr, "bias_px")->defaultValue == runtimeDefaults.ssr.biasPx);
	CHECK(schemaParam(ssr, "blur_scale")->defaultValue == runtimeDefaults.ssr.blurScale);
}

TEST_CASE("S1b nodeParamValue：未设值取默认，写入后取存值，未知参数 nullopt") {
	const auto catalog = builtinFeatureCatalog();
	auto state = builtinIntent(baseRuntime(), ShadowConfig{});
	const auto& aa = *catalog.nodeParamSchema("aa");
	const auto before = nodeParamValue(state, aa, "temporal.feedback");
	REQUIRE(before.has_value());
	CHECK(before->number == schemaParam(aa, "temporal.feedback")->defaultValue);
	CHECK_FALSE(nodeParamValue(state, aa, "not.a.param").has_value());

	CHECK(applyGraphEdit(state, catalog, RgGraphEdit{.kind = RgGraphEditKind::setNodeParam,
		.node = "aa", .param = "temporal.feedback",
		.value = RgParamValue{.name = "temporal.feedback", .number = 0.25}}).refused() == false);
	const auto after = nodeParamValue(state, aa, "temporal.feedback");
	REQUIRE(after.has_value());
	CHECK(after->number == 0.25);
}

TEST_CASE("S1b setNodeParam：reload/越界/类型/未知 node/未知 param 均拒绝且 state 不变") {
	const auto catalog = builtinFeatureCatalog();
	auto state = builtinIntent(baseRuntime(), ShadowConfig{});
	const auto before = state;
	const auto reject = [&](RgGraphEdit edit, RgRefusalCode expected) {
		const RgRefusal refusal = applyGraphEdit(state, catalog, edit);
		CHECK(refusal.code == expected);
		CHECK(state == before);  // 任何失败都不改 state
		return refusal;
	};
	const auto shadowValue = RgParamValue{.name = "soft.sun_degrees", .number = 0.7};
	reject(RgGraphEdit{.kind = RgGraphEditKind::setNodeParam, .node = "shadow.quality",
		.param = "soft.sun_degrees", .value = shadowValue}, RgRefusalCode::notRuntimeEditable);
	reject(RgGraphEdit{.kind = RgGraphEditKind::setNodeParam, .node = "no.node",
		.param = "x", .value = {}}, RgRefusalCode::unknownParam);
	reject(RgGraphEdit{.kind = RgGraphEditKind::setNodeParam, .node = "aa",
		.param = "no.param", .value = {}}, RgRefusalCode::unknownParam);
	reject(RgGraphEdit{.kind = RgGraphEditKind::setNodeParam, .node = "aa",
		.param = "temporal.feedback",
		.value = RgParamValue{.name = "temporal.feedback", .boolean = true}},
		RgRefusalCode::invalidEdit);  // 数值参数写 boolean 字段

	// 范围拒绝需要 bounded 档：shadow 是 reload（先被拒），故在副本上把 aa 的一条改成 bounded hot。
	auto boundedCatalog = catalog;
	const auto boundedIt = std::ranges::find_if(boundedCatalog.nodeParams,
		[](const RgNodeParamSchema& s) { return s.node == "aa"; });
	REQUIRE(boundedIt != boundedCatalog.nodeParams.end());
	boundedIt->params.front().bounded = true;
	boundedIt->params.front().minValue = 0.0;
	boundedIt->params.front().maxValue = 1.0;
	const auto outOfRange = applyGraphEdit(state, boundedCatalog,
		RgGraphEdit{.kind = RgGraphEditKind::setNodeParam, .node = "aa",
			.param = "temporal.feedback",
			.value = RgParamValue{.name = "temporal.feedback", .number = 5.0}});
	CHECK(outOfRange.code == RgRefusalCode::invalidEdit);
	CHECK(outOfRange.anchor == "range");
	CHECK(outOfRange.message.find("[0, 1]") != std::string::npos);
	CHECK(state == before);

	// reload 不是 shadow 硬编码：合成一个正交 reload schema，同样拒绝。
	auto synthetic = catalog;
	synthetic.nodeParams.push_back(RgNodeParamSchema{.node = "diag.reload", .slot = "",
		.params = {RgParamDesc{.name = "x", .type = RgParamType::floating,
			.effect = RgParamEffect::reload}}, .effect = RgParamEffect::reload});
	CHECK(applyGraphEdit(state, synthetic, RgGraphEdit{.kind = RgGraphEditKind::setNodeParam,
		.node = "diag.reload", .param = "x",
		.value = RgParamValue{.name = "x", .number = 1.0}}).code
		== RgRefusalCode::notRuntimeEditable);
	CHECK(state == before);
}

TEST_CASE("S1b setNodeParam：写进 aa 槽 / ssr 正交实现，同名参数替换不追加") {
	auto state = builtinIntent(baseRuntime(), ShadowConfig{});
	const auto catalog = builtinFeatureCatalog();
	for (int i = 0; i < 2; ++i) {
		CHECK(applyGraphEdit(state, catalog, RgGraphEdit{.kind = RgGraphEditKind::setNodeParam,
			.node = "aa", .param = "temporal.feedback",
			.value = RgParamValue{.name = "temporal.feedback", .number = 0.1 * (i + 1)}}).refused()
			== false);
	}
	const auto aaSlot = std::ranges::find_if(state.intent,
		[&](const RgIntentSlotState& s) { return s.slot == "aa"; });
	REQUIRE(aaSlot != state.intent.end());
	CHECK(aaSlot->params.size() == 1);
	CHECK(nodeParamValue(state, *catalog.nodeParamSchema("aa"), "temporal.feedback")->number
		== 0.2);

	CHECK(applyGraphEdit(state, catalog, RgGraphEdit{.kind = RgGraphEditKind::setNodeParam,
		.node = "ssr", .param = "thickness_px",
		.value = RgParamValue{.name = "thickness_px", .number = 20.0}}).refused() == false);
	const auto* ssrFeature = stateFeature(state, "ssr");
	REQUIRE(ssrFeature != nullptr);
	CHECK(ssrFeature->params.size() == 1);
	CHECK(nodeParamValue(state, *catalog.nodeParamSchema("ssr"), "thickness_px")->number == 20.0);
	// 有 slot 的 schema 写到槽、没 slot 的写到正交实现，互不串台
	CHECK(std::ranges::find_if(state.orthogonal, [&](const RgFeatureState& f) {
		return f.id == "ssr" && f.params.size() == 1;
	}) != state.orthogonal.end());
}

TEST_CASE("S1b provenance：shadow + picking + highlight + 多特性的整条序列无 unknown") {
	auto runtime = baseRuntime();
	runtime.ssrEnabled = true;
	runtime.aa = AaMode::taa;
	runtime.velocityField = true;
	runtime.velocityObjectMotion = true;
	runtime.aoMode = AoMode::rtao;
	runtime.rtgiRealtime = true;
	runtime.rtgiDenoiseShape = true;
	runtime.rtgiDenoiseSplitTail = true;
	runtime.rtgiEnabled = true;
	runtime.rtgiDi = true;
	ShadowConfig shadow;
	shadow.contactShadow = ContactShadowMode::screenSpace;
	shadow.pointShadows = PointShadowMode::rt;
	const auto catalog = builtinFeatureCatalog();
	const auto state = builtinIntent(runtime, shadow, true);
	const auto capability = allCapabilities();
	const auto report = resolve(state, catalog, capability);
	REQUIRE_FALSE(report.selectionRefusal.refused());

	RgGraphDesc desc = s1bBaseGraph();
	// §7 T9b：highlight 与 picking 都由 `compileFeatures` 落图（与 `assembleGraph` 同形），
	// 这里不手写申报单。派生配方从实际应用的 highlight plan 带出（运行期撤回要的原值在落图前
	// 才读得到；旧可逆配方已随 §7 T9c 删除）。
	const auto compiled = compileFeatures(desc, catalog, state, capability, {});
	REQUIRE_FALSE(compiled.refusal.refused());
	CHECK(compiled.highlightPlan.applicable);
	CHECK(compiled.highlightPlan.decl.insertBefore == "tonemap");
	CHECK(compiled.provenance.unknownCount() == 0);
	const auto ownerOf = [&](const std::vector<RgProvenanceEntry>& entries,
		std::string_view name) {
		const auto it = std::ranges::find_if(entries,
			[&](const RgProvenanceEntry& e) { return e.name == name; });
		REQUIRE(it != entries.end());
		return it->feature;
	};
	CHECK(ownerOf(compiled.provenance.passes, "picking") == "diagnostics.picking");
	CHECK(ownerOf(compiled.provenance.passes, "highlight") == "diagnostics.highlight");
	CHECK(ownerOf(compiled.provenance.attachments, "object_id") == "diagnostics.picking");
	CHECK(compiled.applied.size() >= 5);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 11：S3d —— shadow 解析结果 = 装配事实（四档往返 / 幽灵能力键已删）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("S3d shadow.quality：四档 mode ↔ 实现 id ↔ shadowMode 往返") {
	const auto catalog = builtinFeatureCatalog();
	const auto capability = allCapabilities();
	for (const auto& [mode, id] : {
		std::pair{ShadowMode::none, "shadow.none"},
		std::pair{ShadowMode::csm, "shadow.csm"},
		std::pair{ShadowMode::pcss, "shadow.pcss"},
		std::pair{ShadowMode::evssm, "shadow.evssm"}}) {
		ShadowConfig shadow;
		shadow.mode = mode;
		const auto state = builtinIntent(baseRuntime(), shadow);
		const auto report = resolve(state, catalog, capability);
		const auto* resolution = report.find("shadow.quality");
		REQUIRE(resolution != nullptr);
		CHECK(resolution->status == RgResolutionStatus::resolved);
		CHECK(resolution->implementation == id);
		const auto resolvedMode = shadowModeOfResolution(catalog, report);
		REQUIRE(resolvedMode.has_value());
		CHECK(*resolvedMode == mode);
	}
}

TEST_CASE("S3d catalog：四档 shadowMode 齐全，shadow.izb 与非 shadow 实现为空") {
	const auto catalog = builtinFeatureCatalog();
	for (const auto& impl : catalog.implementations) {
		if (impl.id == "shadow.none" || impl.id == "shadow.csm" || impl.id == "shadow.pcss"
			|| impl.id == "shadow.evssm") {
			REQUIRE(impl.shadowMode.has_value());
			const std::string expected = "shadow." + std::string(shadowModeName(*impl.shadowMode));
			CHECK(impl.id == expected);
		} else {
			CHECK_FALSE(impl.shadowMode.has_value());
		}
	}
}

TEST_CASE("S3d EVSSM 不再被幽灵能力 evssmShadow 挡住（空能力集也 resolved）") {
	const auto catalog = builtinFeatureCatalog();
	ShadowConfig shadow;
	shadow.mode = ShadowMode::evssm;
	const auto state = builtinIntent(baseRuntime(), shadow);
	const RgCapability noCapabilities;  // 全空：EVSSM 是 shader 变体，没有设备能力门
	const auto report = resolve(state, catalog, noCapabilities);
	const auto* resolution = report.find("shadow.quality");
	REQUIRE(resolution != nullptr);
	CHECK(resolution->status == RgResolutionStatus::resolved);
	CHECK(resolution->implementation == "shadow.evssm");
	const auto resolvedMode = shadowModeOfResolution(catalog, report);
	REQUIRE(resolvedMode.has_value());
	CHECK(*resolvedMode == ShadowMode::evssm);

	// 解析失败时 shadowModeOfResolution 必须 nullopt（不静默换档）
	const auto unresolved = shadowModeOfResolution(catalog, RgResolutionReport{});
	CHECK_FALSE(unresolved.has_value());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 12：S4a / S4b-1 / 下一批收口第 2 刀 —— 图外工作申报归位（特性-owned 两项）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("S4b-1 offGraphWorkDecls：恰好两项、名字唯一、与目录实现一一对应") {
	const auto catalog = builtinFeatureCatalog();
	const auto works = offGraphWorkDecls(catalog);
	REQUIRE(works.size() == 2);
	// 目录序（不是旧 Renderer 表序）：aa.fsr → rtgi.dynamic_tlas。
	// 门位按名字求值，顺序只决定门位数组位序，覆盖对账两半边同源 ⇒ 行为逐条不变。
	const auto has = [&](std::string_view name) {
		return std::ranges::find_if(works, [&](const RgOffGraphWorkDecl& work) {
			return work.name == name;
		}) != works.end();
	};
	CHECK_FALSE(has(kWorkIzbMask));  // 下一批收口第 2 刀：IZB 纳图，不再是图外工作项
	CHECK(has(kWorkFsrUpscale));
	CHECK(has(kWorkTlasRefit));  // S4b-1：从 Renderer 硬编码搬进目录
	for (size_t i = 0; i < works.size(); ++i)
		for (size_t j = 0; j < i; ++j)
			CHECK(works[i].name != works[j].name);
	for (const auto& impl : catalog.implementations) {
		if (impl.id == "aa.fsr" || impl.id == "rtgi.dynamic_tlas")
			CHECK(impl.offGraphWork.size() == 1);
		else
			CHECK(impl.offGraphWork.empty());  // 含 shadow.izb：已改 graphPass
	}
	// S4b-3b 起 meshlet_cull 已纳图（图首 compute pass），下一批收口第 1/2 刀又把 evssm 矩链
	// 与 IZB 收进图——引擎-owned 归零，三项都不进图外申报目录，也不在 Renderer 的合并表里
	// （kOffGraphWorkCount 2）。
	const auto noneOf = [&](std::string_view name) {
		return std::ranges::find_if(works, [&](const RgOffGraphWorkDecl& work) {
			return work.name == name;
		}) == works.end();
	};
	CHECK(noneOf(kWorkMeshletCull));
	CHECK(noneOf(kWorkEvssmMoments));
	CHECK(noneOf(kWorkIzbMask));
}

TEST_CASE("S4a 锚点逐字段等于旧表：drawLight + tonemap，mayBeAbsent") {
	const auto catalog = builtinFeatureCatalog();
	const auto works = offGraphWorkDecls(catalog);
	REQUIRE(works.size() == 2);
	for (const auto& work : works) {
		if (work.name == kWorkTlasRefit)
			continue;  // S4b-1：帧首段锚点，另有用例（不依赖 beforePass 字段）
		CHECK(work.anchor.kind == RgOffGraphAnchor::Kind::beforePass);
		CHECK(work.anchor.passKind == RgPassKind::drawLight);
		CHECK(work.anchor.mayBeAbsent);
		if (work.name == kWorkFsrUpscale)
			CHECK(work.anchor.passState == "tonemap");
		else
			CHECK(work.anchor.passState == "light");
	}
}

TEST_CASE("S4b-1 dynamic_tlas：一条帧首段申报，不依赖 beforePass 字段") {
	const auto catalog = builtinFeatureCatalog();
	const auto* impl = catalog.implementation("rtgi.dynamic_tlas");
	REQUIRE(impl != nullptr);
	REQUIRE(impl->offGraphWork.size() == 1);
	CHECK(impl->offGraphWork[0].name == kWorkTlasRefit);
	CHECK(impl->offGraphWork[0].anchor.kind == RgOffGraphAnchor::Kind::framePrologue);
	// framePrologue 恒可解析：不标 mayBeAbsent，也不消费 passKind / passState（不是 beforePass）。
	CHECK_FALSE(impl->offGraphWork[0].anchor.mayBeAbsent);
	const auto works = offGraphWorkDecls(catalog);
	REQUIRE(works.size() == 2);
	const auto it = std::ranges::find_if(works, [&](const RgOffGraphWorkDecl& work) {
		return work.name == kWorkTlasRefit;
	});
	REQUIRE(it != works.end());
	CHECK(it->anchor.kind == RgOffGraphAnchor::Kind::framePrologue);
	// P3a1：读写面的第一条真实申报 = TLAS 的构建写（scene_tlas / asBuildWrite）。
	// P3a2c2：第二条 = previous ring 的 clone 目的（scene_tlas_prev / asCopyWrite）。
	REQUIRE(it->writes.size() == 2);
	CHECK(it->writes[0].resource == kSceneTlasResourceName);
	CHECK(it->writes[0].usage == RgUsage::asBuildWrite);
	CHECK(it->writes[1].resource == kSceneTlasPrevResourceName);
	CHECK(it->writes[1].usage == RgUsage::asCopyWrite);
	CHECK(it->reads.empty());
}

TEST_CASE("P3a2c2：rtgi.di 的目录申报含 previous TLAS 逻辑名（provides 是声明面）") {
	const auto catalog = builtinFeatureCatalog();
	const auto* impl = catalog.implementation("rtgi.di");
	REQUIRE(impl != nullptr);
	CHECK(std::ranges::find(impl->providesAttachments,
		std::string{kSceneTlasPrevResourceName}) != impl->providesAttachments.end());
}

TEST_CASE("S4b-1 builtinIntent：dynamic_tlas 跟随 RuntimeConfig 的正交开关") {
	const auto offState = builtinIntent(RuntimeConfig{}, ShadowConfig{});
	const auto* offFeature = stateFeature(offState, "rtgi.dynamic_tlas");
	REQUIRE(offFeature != nullptr);
	CHECK_FALSE(offFeature->enabled);

	RuntimeConfig runtime;
	runtime.rtgiDynamicTlas = true;
	const auto onState = builtinIntent(runtime, ShadowConfig{});
	const auto* onFeature = stateFeature(onState, "rtgi.dynamic_tlas");
	REQUIRE(onFeature != nullptr);
	CHECK(onFeature->enabled);
}

TEST_CASE("S4b-1 resolver：dynamic_tlas 前置由 gi.realtime 与 rtgiBake 裁决") {
	const auto catalog = builtinFeatureCatalog();
	const auto reportFor = [&](const RuntimeConfig& runtime, const RgCapability& capability) {
		return resolve(builtinIntent(runtime, ShadowConfig{}), catalog, capability);
	};

	RuntimeConfig enabled = baseRuntime();  // 五门保持关，isolate 出 dynamic_tlas 这一条
	enabled.rtgiEnabled = true;
	enabled.rtgiRealtime = true;
	enabled.rtgiDynamicTlas = true;
	const auto ok = reportFor(enabled, allCapabilities());
	CHECK_FALSE(ok.selectionRefusal.refused());
	CHECK(has(ok.activeFeatures, "gi.realtime"));
	CHECK(has(ok.activeFeatures, "rtgi.dynamic_tlas"));

	RuntimeConfig noRealtime = enabled;
	noRealtime.rtgiRealtime = false;
	const auto bad = reportFor(noRealtime, allCapabilities());
	REQUIRE(bad.selectionRefusal.refused());
	CHECK(bad.selectionRefusal.code == RgRefusalCode::missingFeature);
	CHECK(bad.selectionRefusal.feature == "rtgi.dynamic_tlas");
	CHECK(bad.selectionRefusal.anchor == "gi.realtime");
	CHECK_FALSE(has(bad.activeFeatures, "rtgi.dynamic_tlas"));

	auto noBake = allCapabilities();
	noBake.set(RgCapabilityKey::rtgiBake, false);  // 装配层从 rtgi.enabled 推出，这里直接清位
	const auto noBakeReport = reportFor(enabled, noBake);
	REQUIRE(noBakeReport.selectionRefusal.refused());
	CHECK(noBakeReport.selectionRefusal.code == RgRefusalCode::capabilityMissing);
	CHECK(noBakeReport.selectionRefusal.feature == "rtgi.dynamic_tlas");
	CHECK(noBakeReport.selectionRefusal.anchor == "rtgiBake");
	CHECK_FALSE(has(noBakeReport.activeFeatures, "rtgi.dynamic_tlas"));
}

}  // namespace RGL