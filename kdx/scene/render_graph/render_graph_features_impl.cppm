module;
module render_graph_features:impl;
import kdxfmt;

import render_graph_features;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import render_graph;      // RgGraphDesc（provenance 的输入）

// S0 resolver / 编辑 / 归属：纯判定逻辑。目录与配置映射住 :catalog（数据与逻辑分家）。

namespace Knodax {

namespace {

// S3c：能力名表 / 缺能力判定 / 不可用原因口径已搬到 `:active` 分区（主接口声明），
// 本分区只消费它们；两处各写一份正是「resolver 认、报告不认」那类漂移的温床。

/** 状态里的语义槽（未出现 = null）。 */
const RgIntentSlotState* findIntent(const RgGraphState& state, std::string_view slot) {
	const auto it = std::ranges::find_if(state.intent,
		[&](const RgIntentSlotState& s) { return s.slot == slot; });
	return it == state.intent.end() ? nullptr : &*it;
}

/** 状态里的正交特性（可写）。 */
RgFeatureState* findFeature(RgGraphState& state, std::string_view id) {
	const auto it = std::ranges::find_if(state.orthogonal,
		[&](const RgFeatureState& s) { return s.id == id; });
	return it == state.orthogonal.end() ? nullptr : &*it;
}

/** 状态里的正交特性（只读）。 */
const RgFeatureState* findFeature(const RgGraphState& state, std::string_view id) {
	const auto it = std::ranges::find_if(state.orthogonal,
		[&](const RgFeatureState& s) { return s.id == id; });
	return it == state.orthogonal.end() ? nullptr : &*it;
}

/** 语义槽里的某个档（未出现 = null）。 */
const RgIntentChoice* findChoice(const RgIntentSlot& slot, std::string_view choice) {
	const auto it = std::ranges::find_if(slot.choices,
		[&](const RgIntentChoice& c) { return c.choice == choice; });
	return it == slot.choices.end() ? nullptr : &*it;
}

/** 字符串列表里是否有该项（小列表，线性足够且确定性）。 */
bool contains(const std::vector<std::string>& list, std::string_view value) {
	return std::ranges::any_of(list, [&](const std::string& s) { return s == value; });
}

/** 实现组 → 语义槽 id（报错归因用；找不到就回落到实现组 id）。 */
std::string_view intentSlotFor(const RgFeatureCatalog& catalog,
	std::string_view implementationSlot) {
	for (const auto& slot : catalog.intentSlots)
		if (slot.implementationSlot == implementationSlot)
			return slot.id;
	return implementationSlot;
}

/** name 是否以 prefix 开头。 */
bool startsWith(std::string_view name, std::string_view prefix) {
	return name.size() >= prefix.size() && name.substr(0, prefix.size()) == prefix;
}

/** 造一条结构化拒绝。 */
RgRefusal refusal(RgRefusalCode code, std::string feature, std::string anchor,
	std::string message) {
	return RgRefusal{.code = code, .feature = std::move(feature), .anchor = std::move(anchor),
		.message = std::move(message)};
}

/** 精确名归属（先查这一档，避免前缀把逐名申报的实现抢走）。 */
const RgImplementationDesc* exactOwner(const RgFeatureCatalog& catalog,
	const std::vector<std::string>& active, std::string_view name, bool forPass) {
	for (const auto& id : active) {
		const auto* impl = catalog.implementation(id);
		if (!impl)
			continue;
		const auto& declared = forPass ? impl->providesPasses : impl->providesAttachments;
		for (const auto& candidate : declared)
			if (candidate == name)
				return impl;
	}
	return nullptr;
}

/** legacy 前缀归属：最长前缀胜出（rtgi_di_ 必须压过 rtgi_）。 */
const RgImplementationDesc* prefixOwner(const RgFeatureCatalog& catalog,
	const std::vector<std::string>& active, std::string_view name, bool forPass) {
	const RgImplementationDesc* best = nullptr;
	size_t bestPrefix = 0;
	for (const auto& id : active) {
		const auto* impl = catalog.implementation(id);
		if (!impl)
			continue;
		const auto& prefixes =
			forPass ? impl->providesPassPrefixes : impl->providesAttachmentPrefixes;
		for (const auto& prefix : prefixes) {
			if (!startsWith(name, prefix) || prefix.size() <= bestPrefix)
				continue;
			best = impl;
			bestPrefix = prefix.size();
		}
	}
	return best;
}

/** 某个名字归哪枚生效特性：精确名优先，legacy 前缀取最长者；无主 = null。 */
const RgImplementationDesc* matchFeature(const RgFeatureCatalog& catalog,
	const std::vector<std::string>& active, std::string_view name, bool forPass) {
	if (const auto* exact = exactOwner(catalog, active, name, forPass))
		return exact;
	return prefixOwner(catalog, active, name, forPass);
}

/** enum class → 稳定的小整数（哈希用，不用 std::hash）。 */
template <typename E>
void appendEnum(std::string& out, std::string_view key, E value) {
	rgAppendCanonicalField(out, key);
	rgAppendCanonicalField(out, std::to_string(static_cast<int>(value)));
}

/** 参数值规范化（按名字排序由调用方保证）。 */
void appendParam(std::string& out, const RgParamValue& value) {
	rgAppendCanonicalField(out, value.name);
	rgAppendCanonicalField(out, std::to_string(value.number));
	rgAppendCanonicalField(out, value.boolean ? "1" : "0");
	rgAppendCanonicalField(out, value.text);
}

/** 会话 override 查表（同一实现组只取第一条）。 */
const RgResolutionOverride* findOverride(std::span<const RgResolutionOverride> overrides,
	std::string_view implementationSlot) {
	for (const auto& candidate : overrides)
		if (candidate.implementationSlot == implementationSlot)
			return &candidate;
	return nullptr;
}

/** 候选集里第一个存在的实现（决定 unavailable 时的切换代价）。 */
const RgImplementationDesc* firstImplementation(const RgIntentChoice& choice,
	const RgFeatureCatalog& catalog) {
	for (const auto& id : choice.implementations)
		if (const auto* impl = catalog.implementation(id))
			return impl;
	return nullptr;
}

/** 候选集里第一个能力齐全的实现（默认优先级）。 */
const RgImplementationDesc* pickFirstAvailable(const RgIntentChoice& choice,
	const RgFeatureCatalog& catalog, const RgCapability& capability) {
	for (const auto& id : choice.implementations) {
		const auto* impl = catalog.implementation(id);
		if (impl && !missingCapabilityName(*impl, capability))
			return impl;
	}
	return nullptr;
}

/** 会话 override 裁决：命中候选才用；越权/缺能力只记 overrideRefusal，不静默换档。 */
const RgImplementationDesc* pickOverride(const RgIntentSlot& slot,
	const RgIntentChoice& choice, const RgResolutionOverride* override,
	const RgFeatureCatalog& catalog, const RgCapability& capability,
	RgRefusal& overrideRefusal) {
	if (!override)
		return nullptr;
	const RgImplementationDesc* requested = nullptr;
	for (const auto& id : choice.implementations)
		if (id == override->implementation) {
			requested = catalog.implementation(id);
			break;
		}
	if (!requested) {
		overrideRefusal = refusal(RgRefusalCode::overrideRejected,
			override->implementation, slot.implementationSlot,
			fmt::format("'{}' 不在语义档 '{}' 的候选集里（override 不能越权）",
				override->implementation, choice.choice));
		return nullptr;
	}
	if (!requested->runtimeEditable || requested->switchCost == RgSwitchCost::reload) {
		overrideRefusal = refusal(RgRefusalCode::notRuntimeEditable, requested->id,
			slot.implementationSlot,
			fmt::format("'{}' 是 reload 档，运行期不能切（保存后重载）", requested->id));
		return nullptr;
	}
	if (const auto missing = missingCapabilityName(*requested, capability)) {
		overrideRefusal = refusal(RgRefusalCode::capabilityMissing, requested->id, *missing,
			fmt::format("会话 override 到 '{}' 不可用：缺能力 {}", requested->id, *missing));
		return nullptr;
	}
	return requested;
}

/** 没有可用实现时的结构化原因（点名第一候选缺哪项能力）。 */
RgRefusal unavailableRefusal(const RgIntentSlot& slot, const RgIntentChoice& choice,
	const RgFeatureCatalog& catalog, const RgCapability& capability) {
	const auto* first = firstImplementation(choice, catalog);
	if (!first)
		return refusal(RgRefusalCode::unknownFeature, choice.choice, slot.id,
			"该语义档的候选实现都不在目录");
	if (const auto missing = missingCapabilityName(*first, capability))
		return refusal(RgRefusalCode::capabilityMissing, first->id, *missing,
			fmt::format("语义档 '{}' 在这台机器上没有可用实现：'{}' 缺能力 {}（不降级）",
				choice.choice, first->id, *missing));
	return refusal(RgRefusalCode::capabilityMissing, first->id, slot.id,
		fmt::format("语义档 '{}' 的候选实现均不可用", choice.choice));
}

/** 单个语义槽的解析（能力筛选 + override + 不降级）。 */
RgResolution resolveSlot(const RgIntentSlot& slot, const RgGraphState& state,
	const RgFeatureCatalog& catalog, const RgCapability& capability,
	std::span<const RgResolutionOverride> overrides) {
	RgResolution resolution;
	resolution.intentSlot = slot.id;
	resolution.implementationSlot = slot.implementationSlot;

	const std::string choiceName = rgEffectiveChoice(state, slot);
	const auto* choice = findChoice(slot, choiceName);
	if (!choice) {
		resolution.refusal = refusal(RgRefusalCode::unknownChoice, slot.id, choiceName,
			fmt::format("语义槽 '{}' 没有取值 '{}'（不降级：改配置或用目录里的档）",
				slot.id, choiceName));
		return resolution;
	}

	const auto* override = findOverride(overrides, slot.implementationSlot);
	const auto* chosen = pickOverride(slot, *choice, override, catalog, capability,
		resolution.overrideRefusal);
	if (!chosen)
		chosen = pickFirstAvailable(*choice, catalog, capability);
	if (chosen) {
		resolution.implementation = chosen->id;
		resolution.status = RgResolutionStatus::resolved;
		resolution.switchCost = chosen->switchCost;
		return resolution;
	}

	const auto* preferred = firstImplementation(*choice, catalog);
	resolution.switchCost = preferred ? preferred->switchCost : RgSwitchCost::reload;
	resolution.refusal = unavailableRefusal(slot, *choice, catalog, capability);
	return resolution;
}

/** 第二遍：组实现的 requiresFeatures 必须落在 S3c 生效闭包里，否则该槽不可用。 */
void applyFeatureRequirements(RgResolutionReport& report, const RgFeatureCatalog& catalog,
	const RgCapability& capability) {
	for (auto& resolution : report.resolutions) {
		if (resolution.status != RgResolutionStatus::resolved)
			continue;
		const auto* impl = catalog.implementation(resolution.implementation);
		if (!impl)
			continue;
		for (const auto& required : impl->requiresFeatures) {
			if (contains(report.activeFeatures, required))
				continue;
			resolution.status = RgResolutionStatus::unavailable;
			resolution.refusal = featureRefusalFor(*impl, capability, required);
			resolution.implementation.clear();
			break;
		}
	}
}

/** 正交特性的一行报告。 */
RgFeatureReportEntry reportOrthogonal(const RgImplementationDesc& impl,
	const RgGraphState& state, const RgCapability& capability,
	const std::vector<std::string>& active) {
	RgFeatureReportEntry entry;
	entry.id = impl.id;
	entry.legacy = impl.legacy;
	const auto* stateFeature = findFeature(state, impl.id);
	if (!stateFeature || !stateFeature->enabled) {
		entry.status = RgFeatureStatus::inactive;
		return entry;
	}
	// S3c：active 是 computeFeatureActivation 的闭包（不是「enabled 就算 active」）；报告不得
	// 在这里再写一套判据，否则 resolver 认门而面板显示灰掉，两边漂。
	if (contains(active, impl.id)) {
		entry.status = RgFeatureStatus::active;
		return entry;
	}
	entry.status = RgFeatureStatus::unavailable;
	std::string required;
	for (const auto& candidate : impl.requiresFeatures)
		if (!contains(active, candidate)) {
			required = candidate;
			break;
		}
	entry.refusal = featureRefusalFor(impl, capability, required);
	return entry;
}

/** 实现组里某个替代项的一行报告。 */
RgFeatureReportEntry reportGroup(const RgImplementationDesc& impl, const RgGraphState& state,
	const RgFeatureCatalog& catalog, const RgResolutionReport& report) {
	RgFeatureReportEntry entry;
	entry.id = impl.id;
	entry.legacy = impl.legacy;

	const RgResolution* resolution = nullptr;
	for (const auto& candidate : report.resolutions)
		if (candidate.implementationSlot == impl.implementationSlot) {
			resolution = &candidate;
			break;
		}
	// unavailable 时 resolution.implementation 是空的（不假装解析到了实现），
	// 所以“这一档是不是当前选中的”要回看意图的语义档候选集。
	bool selectedByIntent = false;
	if (const auto* slot = catalog.intentSlot(intentSlotFor(catalog, impl.implementationSlot))) {
		const std::string choiceName = rgEffectiveChoice(state, *slot);
		if (const auto* choice = findChoice(*slot, choiceName))
			selectedByIntent = contains(choice->implementations, impl.id);
	}
	if (resolution && resolution->implementation == impl.id) {
		entry.status = resolution->status == RgResolutionStatus::resolved
			? RgFeatureStatus::active : RgFeatureStatus::unavailable;
		entry.refusal = resolution->refusal;
	} else if (resolution && resolution->status == RgResolutionStatus::unavailable
		&& selectedByIntent) {
		entry.status = RgFeatureStatus::unavailable;
		entry.refusal = resolution->refusal;
	} else {
		entry.status = RgFeatureStatus::inactive;
	}
	return entry;
}

}  // namespace

/** canonical 串的长度前缀字段（声明/契约见主接口）：所有 canonical 输入只用这一份拼法。 */
void rgAppendCanonicalField(std::string& out, std::string_view value) {
	out += std::to_string(value.size());
	out += ':';
	out += value;
	out += ';';
}

/** canonical → FNV-1a 64 → 16 位小写 hex（声明/契约见主接口；RPC 面，逐位不许变）。 */
std::string rgCanonicalHash(std::string_view canonical) {
	uint64_t hash = 14695981039346656037ull;
	for (const unsigned char byte : canonical) {
		hash ^= byte;
		hash *= 1099511628211ull;
	}
	static constexpr char kHex[] = "0123456789abcdef";
	std::string out;
	out.reserve(16);
	for (int shift = 60; shift >= 0; shift -= 4)
		out.push_back(kHex[(hash >> shift) & 0xfu]);
	return out;
}

/** 语义槽的 effective choice（声明/契约见主接口）：resolver 与编辑器的同一份口径。 */
std::string rgEffectiveChoice(const RgGraphState& state, const RgIntentSlot& slot) {
	const auto* slotState = findIntent(state, slot.id);
	return slotState ? slotState->choice : slot.defaultChoice;
}

const RgIntentSlot* RgFeatureCatalog::intentSlot(std::string_view id) const {
	const auto it = std::ranges::find_if(intentSlots,
		[&](const RgIntentSlot& s) { return s.id == id; });
	return it == intentSlots.end() ? nullptr : &*it;
}

const RgImplementationSlot* RgFeatureCatalog::implementationSlot(std::string_view id) const {
	const auto it = std::ranges::find_if(implementationSlots,
		[&](const RgImplementationSlot& s) { return s.id == id; });
	return it == implementationSlots.end() ? nullptr : &*it;
}

const RgImplementationDesc* RgFeatureCatalog::implementation(std::string_view id) const {
	const auto it = std::ranges::find_if(implementations,
		[&](const RgImplementationDesc& d) { return d.id == id; });
	return it == implementations.end() ? nullptr : &*it;
}

const RgResolution* RgResolutionReport::find(std::string_view intentSlotId) const {
	const auto it = std::ranges::find_if(resolutions,
		[&](const RgResolution& r) { return r.intentSlot == intentSlotId; });
	return it == resolutions.end() ? nullptr : &*it;
}

RgResolutionReport resolve(const RgGraphState& state, const RgFeatureCatalog& catalog,
	const RgCapability& capability, std::span<const RgResolutionOverride> overrides) {
	RgResolutionReport report;
	report.resolutions.reserve(catalog.intentSlots.size());
	for (const auto& slot : catalog.intentSlots)
		report.resolutions.push_back(resolveSlot(slot, state, catalog, capability, overrides));
	// S3c：组解析后先算一次生效闭包与第一条非法选择；后续消费者只读这两份派生值。
	const auto activation = computeFeatureActivation(state, catalog, capability, report);
	report.activeFeatures = activation.active;
	report.selectionRefusal = activation.refusal;
	applyFeatureRequirements(report, catalog, capability);
	report.stateHash = rgStateHash(state, capability, report);
	return report;
}

RgRefusal applyGraphEdit(RgGraphState& state, const RgFeatureCatalog& catalog,
	const RgGraphEdit& edit) {
	switch (edit.kind) {
		case RgGraphEditKind::setIntentChoice: {
			const auto* slot = catalog.intentSlot(edit.slot);
			if (!slot)
				return refusal(RgRefusalCode::unknownSlot, edit.slot, edit.slot,
					fmt::format("未知语义槽 '{}'", edit.slot));
			if (!findChoice(*slot, edit.choice))
				return refusal(RgRefusalCode::unknownChoice, edit.slot, edit.choice,
					fmt::format("语义槽 '{}' 没有取值 '{}'", edit.slot, edit.choice));
			for (auto& entry : state.intent)
				if (entry.slot == edit.slot) {
					entry.choice = edit.choice;
					return {};
				}
			state.intent.push_back(
				RgIntentSlotState{.slot = edit.slot, .choice = edit.choice});
			return {};
		}
		case RgGraphEditKind::setNodeParam:
			return setNodeParamEdit(state, catalog, edit);  // S1b：校验/落值住在 :params
		case RgGraphEditKind::setFeatureEnabled: {
			const auto* impl = catalog.implementation(edit.feature);
			if (!impl)
				return refusal(RgRefusalCode::unknownFeature, edit.feature, edit.feature,
					fmt::format("未知特性 '{}'", edit.feature));
			if (!impl->implementationSlot.empty())
				return refusal(RgRefusalCode::invalidEdit, edit.feature,
					impl->implementationSlot,
					fmt::format("'{}' 是组替代项；改它要走语义槽 '{}'（组切换 = 一次事务）",
						edit.feature, intentSlotFor(catalog, impl->implementationSlot)));
			if (!impl->runtimeEditable)
				return refusal(RgRefusalCode::notRuntimeEditable, edit.feature, "",
					fmt::format("'{}' 运行期不可编辑", edit.feature));
			if (auto* entry = findFeature(state, edit.feature)) {
				entry->enabled = edit.enabled;
				return {};
			}
			state.orthogonal.push_back(
				RgFeatureState{.id = edit.feature, .enabled = edit.enabled});
			return {};
		}
	}
	return refusal(RgRefusalCode::invalidEdit, "", "", "未知编辑 op");
}

RgFeatureReport buildFeatureReport(const RgFeatureCatalog& catalog, const RgGraphState& state,
	const RgCapability& capability, const RgResolutionReport& report) {
	RgFeatureReport out;
	for (const auto& impl : catalog.implementations) {
		if (impl.implementationSlot.empty())
			out.entries.push_back(reportOrthogonal(impl, state, capability,
				report.activeFeatures));
		else
			out.entries.push_back(reportGroup(impl, state, catalog, report));
	}

	// 状态里有、目录里没有的正交特性：显式未知，不装成可开关。
	std::vector<std::string> unknown;
	for (const auto& f : state.orthogonal)
		if (!catalog.implementation(f.id))
			unknown.push_back(f.id);
	std::ranges::sort(unknown);
	for (const auto& id : unknown)
		out.entries.push_back(RgFeatureReportEntry{.id = id, .status = RgFeatureStatus::unknown,
			.refusal = refusal(RgRefusalCode::unknownFeature, id, "", "特性不在目录里")});
	return out;
}

RgProvenance buildProvenance(const RgGraphDesc& desc, const RgFeatureCatalog& catalog,
	const RgGraphState&, const RgResolutionReport& report) {
	RgProvenance out;
	const auto& active = report.activeFeatures;  // S3c：单一生效集，不再按 enabled 现算
	out.passes.reserve(desc.passes.size());
	out.attachments.reserve(desc.attachments.size());

	for (const auto& pass : desc.passes) {
		if (const auto* owner = matchFeature(catalog, active, pass.name, true))
			out.passes.push_back(RgProvenanceEntry{.name = pass.name,
				.owner = RgProvenanceOwnerKind::feature, .feature = owner->id});
		else if (contains(catalog.basePasses, pass.name))
			out.passes.push_back(RgProvenanceEntry{.name = pass.name,
				.owner = RgProvenanceOwnerKind::base});
		else
			out.passes.push_back(RgProvenanceEntry{.name = pass.name});
	}
	for (const auto& att : desc.attachments) {
		if (const auto* owner = matchFeature(catalog, active, att.name, false))
			out.attachments.push_back(RgProvenanceEntry{.name = att.name,
				.owner = RgProvenanceOwnerKind::feature, .feature = owner->id});
		else if (contains(catalog.baseAttachments, att.name))
			out.attachments.push_back(RgProvenanceEntry{.name = att.name,
				.owner = RgProvenanceOwnerKind::base});
		else
			out.attachments.push_back(RgProvenanceEntry{.name = att.name});
	}
	return out;
}

/** 能力快照进 canonical 串（内置键按序 + 扩展命名键按 map 序；声明/契约见主接口）。 */
void appendCapabilityHash(std::string& canonical, const RgCapability& capability) {
	for (size_t i = 0; i < kRgCapabilityKeyCount; ++i) {
		rgAppendCanonicalField(canonical, std::to_string(i));
		rgAppendCanonicalField(canonical, capability.available[i] ? "1" : "0");
	}
	for (const auto& [key, value] : capability.extensionAvailable) {
		rgAppendCanonicalField(canonical, key);
		rgAppendCanonicalField(canonical, value ? "1" : "0");
	}
}

std::string rgStateHash(const RgGraphState& state, const RgCapability& capability,
	const RgResolutionReport& report) {
	std::string canonical;
	rgAppendCanonicalField(canonical, state.preset);
	rgAppendCanonicalField(canonical, state.backprop ? "1" : "0");

	auto intent = state.intent;
	std::ranges::sort(intent, {}, &RgIntentSlotState::slot);
	for (const auto& entry : intent) {
		rgAppendCanonicalField(canonical, entry.slot);
		rgAppendCanonicalField(canonical, entry.choice);
		auto params = entry.params;
		std::ranges::sort(params, {}, &RgParamValue::name);
		for (const auto& param : params)
			appendParam(canonical, param);
	}
	auto orthogonal = state.orthogonal;
	std::ranges::sort(orthogonal, {}, &RgFeatureState::id);
	for (const auto& entry : orthogonal) {
		rgAppendCanonicalField(canonical, entry.id);
		rgAppendCanonicalField(canonical, entry.enabled ? "1" : "0");
		auto params = entry.params;
		std::ranges::sort(params, {}, &RgParamValue::name);
		for (const auto& param : params)
			appendParam(canonical, param);
	}
	appendCapabilityHash(canonical, capability);
	auto resolutions = report.resolutions;
	std::ranges::sort(resolutions, {}, &RgResolution::intentSlot);
	for (const auto& resolution : resolutions) {
		rgAppendCanonicalField(canonical, resolution.intentSlot);
		rgAppendCanonicalField(canonical, resolution.implementationSlot);
		rgAppendCanonicalField(canonical, resolution.implementation);
		appendEnum(canonical, "status", resolution.status);
		appendEnum(canonical, "cost", resolution.switchCost);
		appendEnum(canonical, "refusal", resolution.refusal.code);
		rgAppendCanonicalField(canonical, resolution.refusal.feature);
		rgAppendCanonicalField(canonical, resolution.refusal.anchor);
		appendEnum(canonical, "override", resolution.overrideRefusal.code);
		rgAppendCanonicalField(canonical, resolution.overrideRefusal.feature);
		rgAppendCanonicalField(canonical, resolution.overrideRefusal.anchor);
	}
	return rgCanonicalHash(canonical);
}

/** 解析结果里的装配变体（声明/契约见主接口）。 */
std::optional<ShadowMode> shadowModeOfResolution(const RgFeatureCatalog& catalog,
	const RgResolutionReport& report) {
	const auto* resolution = report.find("shadow.quality");
	if (!resolution || resolution->status != RgResolutionStatus::resolved
		|| resolution->implementation.empty())
		return std::nullopt;
	const auto* impl = catalog.implementation(resolution->implementation);
	return impl ? impl->shadowMode : std::nullopt;
}

}  // namespace Knodax
