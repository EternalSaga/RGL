module render_graph_runtime_plan:impl;

import render_graph_runtime_plan;
import kdxstd;
import render_graph;
import render_graph_features;
import shadow_config;  // ContactShadowMode（contact shadow 的 ss/rt 变体键）

namespace Knodax {

namespace {

/** 角色默认 state 名（必须与现有 pass.state 逐字一致）。 */
std::string roleBaseName(RgPassRole role) {
	switch (role) {
		case RgPassRole::light: return "light";
		case RgPassRole::tonemap: return "tonemap";
		case RgPassRole::taa: return "taa";
		case RgPassRole::aoApply: return "ao_apply";
		case RgPassRole::ssrTrace: return kSsrTracePassName.data();
		case RgPassRole::ssr: return kSsrPassName.data();
		case RgPassRole::velocity: return kVelocityPassName.data();
		case RgPassRole::ao: return "ao";
		case RgPassRole::rtao: return "rtao";
		case RgPassRole::contactShadow: return kContactShadowPassName.data();
		case RgPassRole::pointShadow: return kPointShadowState.data();
		case RgPassRole::picking: return "picking";
		case RgPassRole::highlight: return "highlight";
	}
	return {};
}

/** 色链终点的后缀（空 = 默认档）。 */
std::string colorSuffix(RgColorChainEnd color) {
	switch (color) {
		case RgColorChainEnd::sceneHdr: return {};
		case RgColorChainEnd::ssrApplied: return "_ssr";
		case RgColorChainEnd::taaOut: return "_taa";
		case RgColorChainEnd::aoApplied: return "_ao";
		case RgColorChainEnd::fsrOut: return "_fsr";
		case RgColorChainEnd::waterOut: return "_water";
		case RgColorChainEnd::vfxOut: return "_vfx";
		case RgColorChainEnd::bloomOut: return "_bloom";
	}
	return {};
}

/** 某实现是否申报了这个附件。 */
bool provides(const RgImplementationDesc& impl, std::string_view name) {
	return std::ranges::any_of(impl.providesAttachments,
		[&](const std::string& s) { return s == name; });
}

/** 追加一个 reserved 图像附件。 */
void addAttachment(RgRuntimeResourcePlan& plan, std::string name, std::string format,
	std::string owner, bool history = false, float extentScale = 0.0f) {
	plan.attachments.push_back(RgReservedAttachment{
		.desc = RgAttachmentDesc{.name = std::move(name),
			.kind = RgAttachmentKind::offscreen, .format = std::move(format),
			.extentScale = extentScale, .history = history, .reserved = true},
		.ownerFeature = std::move(owner),
	});
}

/** 追加一个 fullscreen 变体。 */
void addVariant(RgRuntimeResourcePlan& plan, RgEntryVariantKey key, std::string specName) {
	RgEntryVariant variant{.key = key, .stateName = variantStateName(key),
		.specName = std::move(specName)};
	plan.entryVariants.push_back(std::move(variant));
}

/**
 * 图像附件族（resident 时全部进 base；lazy 时只占位）。
 * 缝 = 数据类型：这一族进 `RgGraphDesc.attachments` / provenance，与下面的条目变体
 * （进 ShaderRegistry / fullscreenPipelineIdx）是两个互不相交的消费面，各自还有独立的
 * 「provides 对账」判据。
 */
void addReservedAttachments(RgRuntimeResourcePlan& plan) {
	addAttachment(plan, std::string{kTaaOutName}, std::string{kTaaFormat}, "aa.taa");
	addAttachment(plan, std::string{kTaaHistName}, std::string{kTaaFormat}, "aa.taa",
		/*history=*/true);
	addAttachment(plan, std::string{kSsrTraceName}, std::string{kSsrTraceFormat}, "ssr",
		/*history=*/false, kSsrTraceScale);
	addAttachment(plan, std::string{kSsrAppliedName}, std::string{kSsrAppliedFormat}, "ssr");
	addAttachment(plan, std::string{kAoAppliedName}, std::string{kAoAppliedFormat}, "ao_apply");
	addAttachment(plan, std::string{kVelocityName}, std::string{kVelocityFormat}, "velocity");
	addAttachment(plan, std::string{kContactShadowName}, std::string{kContactShadowFormat},
		"contact_shadow.ss");
	addAttachment(plan, std::string{kPointShadowName}, std::string{kPointShadowFormat},
		"point_shadows.rt");
	addAttachment(plan, "object_id", "r32_uint", "diagnostics.picking");
}

/**
 * 色链变体（tonemap / taa / ao_apply）：key 轴是「上游颜色是谁」，消费侧只由
 * `selectVariantStates` 的色链选择逻辑驱动。
 */
void addColorChainVariants(RgRuntimeResourcePlan& plan) {
	for (const auto color : {RgColorChainEnd::sceneHdr, RgColorChainEnd::ssrApplied,
			RgColorChainEnd::taaOut, RgColorChainEnd::aoApplied, RgColorChainEnd::fsrOut,
			RgColorChainEnd::waterOut, RgColorChainEnd::vfxOut, RgColorChainEnd::bloomOut})
		addVariant(plan, RgEntryVariantKey{.role = RgPassRole::tonemap, .color = color},
			"tonemap");
	for (const auto color : {RgColorChainEnd::sceneHdr, RgColorChainEnd::ssrApplied})
		addVariant(plan, RgEntryVariantKey{.role = RgPassRole::taa, .color = color}, "taa");
	for (const auto color : {RgColorChainEnd::sceneHdr, RgColorChainEnd::ssrApplied})
		addVariant(plan, RgEntryVariantKey{.role = RgPassRole::aoApply, .color = color},
			"ao_apply");
}

/**
 * light 的软影档 × IZB × contact × point 绑定矩阵（3 × 2 × 2 × 2 = 24 条）。
 * 缝 = 这一族全是**同一 pass**（light）的不同绑定表 / 采样 SPV；与下面的两条阴影 pass
 * 自己的条目不同轴。none/csm 共用原版 light frag，资源表只列一次（不列重复 base）。
 */
void addLightBindingVariants(RgRuntimeResourcePlan& plan) {
	// 显式 ShadowMode 只走 key：specName 仍是 light / light_izb，SPV 后缀由
	// ShaderRegistry::shadowVariantSpecFor 按 mode 生成（设计稿 §3.5）。
	// 🔴 基础档必须显式写 csm/none，不能留 nullopt：nullopt 会走旧 findSpec 的**全局当前档**，
	// 当前是 pcss 时“基础 light”条目会变成 pcss SPV，运行期切回 csm 就选错。
	for (const auto shadow : {ShadowMode::csm, ShadowMode::pcss, ShadowMode::evssm})
		for (const bool izb : {false, true})
			for (const bool contact : {false, true})
				for (const bool point : {false, true})
					addVariant(plan, RgEntryVariantKey{.role = RgPassRole::light, .izb = izb,
						.contactShadow = contact, .pointShadow = point,
						.shadow = std::optional<ShadowMode>{shadow}},
						izb ? "light_izb" : "light");
}

/**
 * 阴影绑定变体（light 的软影矩阵 + 两条阴影 pass 自己的档）：key 轴是「绑定哪张真附件 /
 * 采哪份 SPV」，与色链正交。分开的理由 = 失效形态不同轴——这里漏一条 = 运行期选到不存在
 * 的条目 / 绑白纹理，色链漏一条 = 成片取错上游。
 */
void addShadowBindingVariants(RgRuntimeResourcePlan& plan) {
	addLightBindingVariants(plan);
	// 接触阴影 ss/rt 各一条（ss = base 名），point shadow 只有 rt 一档落图（基础名即可）。
	for (const auto mode : {ContactShadowMode::screenSpace, ContactShadowMode::rayTraced})
		addVariant(plan, RgEntryVariantKey{.role = RgPassRole::contactShadow,
			.contactMode = mode},
			mode == ContactShadowMode::rayTraced ? "contact_shadow_rt" : "contact_shadow_ss");
	addVariant(plan, RgEntryVariantKey{.role = RgPassRole::pointShadow}, "point_shadow");
}

/**
 * light 的键 → 后缀。四个正交轴各自独立，顺序固定为 izb → contact → point → 软影档；
 * 抽成一处是为了让 `variantStateName` 只做角色分派，而命名规则只有这一份。
 */
std::string lightStateSuffix(const RgEntryVariantKey& key) {
	std::string suffix;
	if (key.izb) suffix += "_izb";
	if (key.contactShadow) suffix += "_contact";
	if (key.pointShadow) suffix += "_point";
	// none/csm 用原版 light frag，不追加后缀（默认键仍等于现有出厂 state）。
	if (key.shadow == ShadowMode::pcss) suffix += "_shadow_pcss";
	if (key.shadow == ShadowMode::evssm) suffix += "_shadow_evssm";
	return suffix;
}

/** 色链三角色的键 → 后缀（tonemap 看终点，taa/ao_apply 只看是否 SSR 上游）。 */
std::string colorChainSuffix(const RgEntryVariantKey& key) {
	if (key.role == RgPassRole::tonemap)
		return colorSuffix(key.color);
	if ((key.role == RgPassRole::taa || key.role == RgPassRole::aoApply)
		&& key.color == RgColorChainEnd::ssrApplied)
		return "_ssr";
	return {};
}

/** active 里是否有某特性 id。 */
bool hasFeature(std::span<const std::string> active, std::string_view id) {
	return std::ranges::any_of(active, [&](const std::string& s) { return s == id; });
}

/**
 * 点光阴影是否非 off（I2 Phase 1c）：四档实现共用同一条 `point_shadow` 条目与 light 变体。
 * 判据住这里而不是在各调用点各抄一份 id 清单——新档漏一处 = 变体静默回落基础名（绑错 SPV）。
 */
bool pointShadowsActive(std::span<const std::string> active) {
	for (const std::string_view id : {"point_shadows.rt", "point_shadows.rt_ssp",
		"point_shadows.evssm", "point_shadows.hybrid"})
		if (hasFeature(active, id))
			return true;
	return false;
}

/**
 * light 的软影档选择：evssm 要矩图 + 变体都常驻，pcss 只要变体常驻；
 * none/csm 回落 base（无后缀）。两道门分开是为了不选出「SPV 有、矩图没建」的档。
 * @return 空 = 基础档（none/csm）
 */
std::optional<ShadowMode> selectedShadowMode(std::span<const std::string> active,
	const RgResidency& residency) {
	const bool variants = residency.has(RgResidencyKey::shadowVariants);
	if (hasFeature(active, "shadow.evssm") && variants
		&& residency.has(RgResidencyKey::evssmModule))
		return ShadowMode::evssm;
	if (hasFeature(active, "shadow.pcss") && variants)
		return ShadowMode::pcss;
	return std::nullopt;
}

/**
 * 阴影**绑定**轴（light / contact / point）的选择。缝 = 与色链正交：FSR 只截 tonemap 的
 * 色链终点，不能截掉这里的绑定选择——基础 light 条目绑的是 1×1 白纹理，漏选就会丢真阴影。
 */
void selectShadowBindingStates(std::span<const std::string> active,
	const RgResidency& residency, RgVariantSelections& out) {
	out.light = variantStateName(RgEntryVariantKey{.role = RgPassRole::light,
		.izb = hasFeature(active, "shadow.izb") && residency.has(RgResidencyKey::izb),
		.contactShadow = (hasFeature(active, "contact_shadow.ss")
			|| hasFeature(active, "contact_shadow.rt"))
			&& residency.has(RgResidencyKey::contactShadow),
		.pointShadow = pointShadowsActive(active)
			&& residency.has(RgResidencyKey::pointShadow),
		.shadow = selectedShadowMode(active, residency)});
	out.contactShadow = variantStateName(RgEntryVariantKey{.role = RgPassRole::contactShadow,
		.contactMode = hasFeature(active, "contact_shadow.rt")
			&& residency.has(RgResidencyKey::contactShadow)
			? std::optional<ContactShadowMode>{ContactShadowMode::rayTraced} : std::nullopt});
	out.pointShadow = variantStateName(RgEntryVariantKey{.role = RgPassRole::pointShadow,
		.pointShadow = pointShadowsActive(active)
			&& residency.has(RgResidencyKey::pointShadow)});
}

}  // namespace

/** 变体键 → state 名（声明/契约见主接口）。 */
std::string variantStateName(const RgEntryVariantKey& key) {
	std::string name = roleBaseName(key.role);
	if (key.role == RgPassRole::light)
		return name + lightStateSuffix(key);  // 后缀顺序在 helper 里钉住
	name += colorChainSuffix(key);
	// contact shadow 的 ss 档沿用 base 名（出厂逐位不变），rt 档另开条目。
	if (key.role == RgPassRole::contactShadow
		&& key.contactMode == ContactShadowMode::rayTraced)
		name += "_rt";
	return name;
}

/** 内建资源表（声明/契约见主接口；三族数据的缝见各 helper 头注）。 */
RgRuntimeResourcePlan builtinRuntimeResourcePlan() {
	RgRuntimeResourcePlan plan;
	addReservedAttachments(plan);
	addColorChainVariants(plan);
	addShadowBindingVariants(plan);
	// shadow 每资产变体不是 fullscreen 条目，按 vertexSlot 绑定，独立成族。
	plan.shadowVariants = {ShadowMode::none, ShadowMode::csm, ShadowMode::pcss,
		ShadowMode::evssm};
	return plan;
}

/** 按当前生效特性 + 常驻资源选 fullscreen 变体（声明/契约见主接口）。 */
RgVariantSelections selectVariantStates(std::span<const std::string> activeFeatures,
	const RgResidency& residency) {
	RgVariantSelections out;
	selectShadowBindingStates(activeFeatures, residency, out);
	// FSR 是零拷贝外部输出，S4.5a 仍走基础 tonemap 条目（旧路径）；只截色链，不截阴影。
	if (hasFeature(activeFeatures, "aa.fsr"))
		return out;
	RgColorChainEnd color = RgColorChainEnd::sceneHdr;
	// 后处理链尾优先级（高 → 低）：bloom_out > vfx_out > water_out > ao_applied > taa_out >
	// ssr_applied > scene_hdr。落图序 = 目录 after/before：water 先、vfx 叠在它上面、
	// bloom 最后读 vfx_out 并 redirect tonemap，所以 bloom 在场时 tonemap 读的永远是 bloom_out。
	// 它下面那几档仍按原序判断（taa/ao_apply 条目变体各自选自己的上游）。
	if (hasFeature(activeFeatures, "bloom"))
		color = RgColorChainEnd::bloomOut;
	else if (hasFeature(activeFeatures, "vfx"))
		color = RgColorChainEnd::vfxOut;
	else if (hasFeature(activeFeatures, "water"))
		color = RgColorChainEnd::waterOut;
	else if (hasFeature(activeFeatures, "ao_apply") && residency.has(RgResidencyKey::aoApply))
		color = RgColorChainEnd::aoApplied;
	else if (hasFeature(activeFeatures, "aa.taa") && residency.has(RgResidencyKey::taaChain))
		color = RgColorChainEnd::taaOut;
	else if (hasFeature(activeFeatures, "ssr") && residency.has(RgResidencyKey::ssrChain))
		color = RgColorChainEnd::ssrApplied;
	out.tonemap = variantStateName(RgEntryVariantKey{.role = RgPassRole::tonemap,
		.color = color});
	const bool ssrResident = hasFeature(activeFeatures, "ssr")
		&& residency.has(RgResidencyKey::ssrChain);
	out.taa = variantStateName(RgEntryVariantKey{.role = RgPassRole::taa,
		.color = ssrResident ? RgColorChainEnd::ssrApplied : RgColorChainEnd::sceneHdr});
	out.aoApply = variantStateName(RgEntryVariantKey{.role = RgPassRole::aoApply,
		.color = ssrResident ? RgColorChainEnd::ssrApplied : RgColorChainEnd::sceneHdr});
	return out;
}

/** 把变体 state 落到图上（声明/契约见主接口）。 */
void applyVariantStates(RgGraphDesc& desc, const RgVariantSelections& selections) {
	const auto apply = [](RgPassDesc& pass, std::string_view base, std::string_view entry) {
		pass.state = std::string{base};
		pass.entryState = entry == base ? std::string{} : std::string{entry};
	};
	for (auto& pass : desc.passes) {
		if (pass.name == "light")
			apply(pass, "light", selections.light);
		else if (pass.name == "tonemap")
			apply(pass, "tonemap", selections.tonemap);
		else if (pass.name == "taa")
			apply(pass, "taa", selections.taa);
		else if (pass.name == "ao_apply")
			apply(pass, "ao_apply", selections.aoApply);
		else if (pass.name == std::string_view{kContactShadowPassName})
			apply(pass, kContactShadowPassName, selections.contactShadow);
		else if (pass.name == std::string_view{kPointShadowState})
			apply(pass, kPointShadowState, selections.pointShadow);
	}
}

/** 补应用侧常驻事实（声明/唯一补点契约见主接口；只碰四枚键）。 */
void completeResidencyFromAppFacts(RgResidency& residency,
	std::span<const std::string> activeFeatures, bool tlasPresent, bool fsrUsable) {
	residency.set(RgResidencyKey::tlas, tlasPresent);
	residency.set(RgResidencyKey::fsrModule, fsrUsable);
	residency.set(RgResidencyKey::rtao, hasFeature(activeFeatures, "ao.rtao"));
	residency.set(RgResidencyKey::rtgiRealtimeModule,
		hasFeature(activeFeatures, "gi.realtime"));
}

/** 补 reserved 归属（声明/契约见主接口）。 */
void annotateReservedProvenance(RgProvenance& provenance,
	const RgRuntimeResourcePlan& plan, const RgFeatureCatalog& catalog,
	const RgResolutionReport& report) {
	for (auto& entry : provenance.attachments) {
		if (entry.owner != RgProvenanceOwnerKind::unknown)
			continue;
		const auto it = std::ranges::find_if(plan.attachments,
			[&](const RgReservedAttachment& r) { return r.desc.name == entry.name; });
		if (it == plan.attachments.end())
			continue;
		entry.owner = RgProvenanceOwnerKind::feature;
		entry.feature = it->ownerFeature;
		entry.reserved = true;
		for (const auto& id : report.activeFeatures) {
			const auto* impl = catalog.implementation(id);
			if (impl && provides(*impl, entry.name)) {
				entry.feature = id;
				entry.reserved = false;
				break;
			}
		}
	}
}

}  // namespace Knodax