module;
module render_graph_features:active;
import kdxfmt;

import render_graph_features;  // RgGraphState / RgResolutionReport / RgImplementationDesc
import kdxstd;

// S3c：生效集 = 满足前置闭包后的 id，且同一遍给第一条非法正交选择。
//
// ## 为什么这是一条缝（拆的判据 = 输入/输出类型 + 失效形态，不是文件余量）
// 本分区只读「状态 + 目录 + 能力 + 组解析结果」，吐一份**派生**的生效集/拒绝；resolver
// (`:impl`) 的失效形态是「槽解析错/归属错」，plan 的失效形态是「图形状错」，而这里的失效
// 形态是「配了能力却没生效 / 生效了不该生效的门」——三者不同轴。`resolve` 算一次写进报告，
// plan / 报告 / provenance / 图外消费者都吃同一份，杜绝「resolver 认门而 plan 漏门」。
// 触发点 = `:impl` 实测 492/500 代码行贴线，S3c 的闭包判定再塞进去就顶上限——按职责拆。

namespace Knodax {

namespace {

/** 造一条结构化拒绝（本分区各判据共用）。 */
RgRefusal makeRefusal(RgRefusalCode code, std::string_view feature, std::string_view anchor,
	std::string_view message) {
	return RgRefusal{.code = code, .feature = std::string{feature},
		.anchor = std::string{anchor}, .message = std::string{message}};
}

/** 小列表里按 id 查（生效集与候选集都短，线性足够且确定）。 */
bool containsId(const std::vector<std::string>& ids, std::string_view id) {
	return std::ranges::any_of(ids, [&](const std::string& s) { return s == id; });
}

/** 去重追加候选（保首见序：组解析序 + 状态序）。 */
void addCandidate(std::vector<std::string>& candidates, std::string_view id) {
	if (!id.empty() && !containsId(candidates, id))
		candidates.push_back(std::string{id});
}

/** 候选集：resolved 的组实现 + enabled 的正交 id。 */
std::vector<std::string> activationCandidates(const RgGraphState& state,
	const RgResolutionReport& report) {
	std::vector<std::string> candidates;
	for (const auto& resolution : report.resolutions)
		if (resolution.status == RgResolutionStatus::resolved)
			addCandidate(candidates, resolution.implementation);
	for (const auto& feature : state.orthogonal)
		if (feature.enabled)
			addCandidate(candidates, feature.id);
	return candidates;
}

/** 一项候选是否已可加入：目录存在 + 能力齐 + 每个前置已在 satisfied 里。 */
bool satisfiedNow(const RgImplementationDesc& impl, const RgCapability& capability,
	const std::vector<std::string>& satisfied) {
	if (missingCapabilityName(impl, capability))
		return false;
	return std::ranges::all_of(impl.requiresFeatures,
		[&](const std::string& required) { return containsId(satisfied, required); });
}

/** 迭代到不动点；按候选序输出（满足先后不泄漏到报告顺序）。 */
std::vector<std::string> closedActive(const std::vector<std::string>& candidates,
	const RgFeatureCatalog& catalog, const RgCapability& capability) {
	std::vector<std::string> satisfied;
	bool changed = true;
	while (changed) {
		changed = false;
		for (const auto& id : candidates) {
			if (containsId(satisfied, id))
				continue;
			const auto* impl = catalog.implementation(id);
			if (!impl || !satisfiedNow(*impl, capability, satisfied))
				continue;
			satisfied.push_back(id);
			changed = true;
		}
	}
	std::vector<std::string> ordered;
	for (const auto& id : candidates)
		if (containsId(satisfied, id))
			ordered.push_back(id);
	return ordered;
}

/** 第一条 enabled 但不在 active 的正交项（状态序）；unknown / 能力 / 前置三类。 */
RgRefusal firstSelectionRefusal(const RgGraphState& state, const RgFeatureCatalog& catalog,
	const RgCapability& capability, const std::vector<std::string>& active) {
	for (const auto& feature : state.orthogonal) {
		if (!feature.enabled || containsId(active, feature.id))
			continue;
		const auto* impl = catalog.implementation(feature.id);
		if (!impl)
			return makeRefusal(RgRefusalCode::unknownFeature, feature.id, feature.id,
				fmt::format("正交特性 '{}' 不在目录里（删掉它或补进目录）", feature.id));
		std::string required;
		for (const auto& candidate : impl->requiresFeatures)
			if (!containsId(active, candidate)) {
				required = candidate;
				break;
			}
		if (RgRefusal refusal = featureRefusalFor(*impl, capability, required);
			refusal.refused())
			return refusal;
		return makeRefusal(RgRefusalCode::missingFeature, feature.id, required,
			fmt::format("正交特性 '{}' 的前置闭包未满足（可能有环），或能力不齐", feature.id));
	}
	return {};
}

}  // namespace

/** 能力键可读名（声明/契约见主接口；穷尽 switch，加键必须编译不过）。 */
std::string_view capabilityKeyName(RgCapabilityKey key) {
	switch (key) {
		case RgCapabilityKey::rayTracing: return "rayTracing";
		case RgCapabilityKey::accelerationStructure: return "accelerationStructure";
		case RgCapabilityKey::rtgiBake: return "rtgiBake";
		case RgCapabilityKey::fsrUpscaler: return "fsrUpscaler";
		case RgCapabilityKey::count: return "count";
	}
	return "?";
}

/** 常驻资源键可读名（声明/契约见主接口；穷尽 switch，加键必须编译不过）。 */
std::string_view residencyKeyName(RgResidencyKey key) {
	switch (key) {
		case RgResidencyKey::taaChain: return "taaChain";
		case RgResidencyKey::ssrChain: return "ssrChain";
		case RgResidencyKey::aoApply: return "aoApply";
		case RgResidencyKey::velocity: return "velocity";
		case RgResidencyKey::contactShadow: return "contactShadow";
		case RgResidencyKey::pointShadow: return "pointShadow";
		case RgResidencyKey::shadowVariants: return "shadowVariants";
		case RgResidencyKey::izb: return "izb";
		case RgResidencyKey::pickingService: return "pickingService";
		case RgResidencyKey::tlas: return "tlas";
		case RgResidencyKey::rtao: return "rtao";
		case RgResidencyKey::fsrModule: return "fsrModule";
		case RgResidencyKey::evssmModule: return "evssmModule";
		case RgResidencyKey::pointEvssmModule: return "pointEvssmModule";
		case RgResidencyKey::rtgiRealtimeModule: return "rtgiRealtimeModule";
		case RgResidencyKey::count: return "count";
	}
	return "?";
}

/** 缺的第一项常驻资源（声明/契约见主接口）。 */
std::optional<RgResidencyKey> missingResidency(const RgImplementationDesc& impl,
	const RgResidency& residency) {
	for (const auto key : impl.requiresResidency)
		if (!residency.has(key))
			return key;
	return std::nullopt;
}

/** 缺的第一项能力名（声明/契约见主接口；内置键优先，再查扩展命名键）。 */
std::optional<std::string> missingCapabilityName(const RgImplementationDesc& impl,
	const RgCapability& capability) {
	for (const auto key : impl.requiresCapabilities)
		if (!capability.has(key))
			return std::string{capabilityKeyName(key)};
	for (const auto& key : impl.requiresExtensionCapabilities)
		if (!capability.hasExtension(key))
			return key;
	return std::nullopt;
}

/** 不可用原因的唯一口径（声明/契约见主接口）。 */
RgRefusal featureRefusalFor(const RgImplementationDesc& impl, const RgCapability& capability,
	std::string_view required) {
	if (const auto missing = missingCapabilityName(impl, capability)) {
		if (impl.id == "di.restir" && *missing == "rtgiBake")
			return makeRefusal(RgRefusalCode::capabilityMissing, impl.id, "rtgiBake",
				"特性 'di.restir' 缺能力 rtgiBake（DI 的初始可见性射线要 TLAS）："
				"改用 di_producer=\"raster\" 或检查 RT 烘焙是否在场");
		return makeRefusal(RgRefusalCode::capabilityMissing, impl.id, *missing,
			fmt::format("特性 '{}' 缺能力 {}（补齐设备/装配能力，或关掉该特性）",
				impl.id, *missing));
	}
	return makeRefusal(RgRefusalCode::missingFeature, impl.id, required,
		fmt::format("特性 '{}' 需要 '{}' 同时生效（先打开/满足 '{}'，或关掉 '{}'）",
			impl.id, required, required, impl.id));
}

/** 生效闭包 + 第一条非法选择（声明/契约见主接口）。 */
RgFeatureActivation computeFeatureActivation(const RgGraphState& state,
	const RgFeatureCatalog& catalog, const RgCapability& capability,
	const RgResolutionReport& report) {
	RgFeatureActivation out;
	const auto candidates = activationCandidates(state, report);
	out.active = closedActive(candidates, catalog, capability);
	out.refusal = firstSelectionRefusal(state, catalog, capability, out.active);
	return out;
}

/** 生效 id（声明/契约见主接口）：S3c 起只读报告里的派生值。 */
std::vector<std::string> activeFeatureIds(const RgGraphState&,
	const RgResolutionReport& report) {
	return report.activeFeatures;
}

}  // namespace Knodax
