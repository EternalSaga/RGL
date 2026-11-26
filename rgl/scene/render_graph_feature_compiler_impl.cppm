module;
#include <fmt/format.h>
module render_graph_feature_compiler:impl;

import render_graph_feature_compiler;
import :helpers;
import rlstd;
import render_graph;
import render_graph_features;

// S1 的唯一写者：applyFeaturePlan（逐 op 校验）+ adoptFeature / adoptIntentSlot（生效判定 +
// 申报对账）。plan 函数住 :plans；本文件只负责“把计划安全地落到图上”。

namespace RGL {

namespace {

/** 附件形状相等（reserved 只是记账位，不参与形状比较）。 */
bool sameAttachmentShape(const RgAttachmentDesc& a, const RgAttachmentDesc& b) {
	return a.name == b.name && a.kind == b.kind && a.format == b.format
		&& a.extent == b.extent && a.extentScale == b.extentScale
		&& a.history == b.history && a.storageImage == b.storageImage;
}

/**
 * appendAttachment：名字不得已存在。
 * 🔴 S4.5：预先放进 base 的 **reserved** 附件是合法的「已经占好 slot」，同名同形状 = 空操作；
 * 同名不同形状仍拒绝。这样运行期资源表可以先占位，特性 plan 仍用 appendAttachment 幂等落图。
 */
RgRefusal applyAppendAttachment(RgGraphDesc& desc, const RgEditOp& op) {
	const auto existing = std::ranges::find_if(desc.attachments,
		[&](const RgAttachmentDesc& a) { return a.name == op.attachment.name; });
	if (existing != desc.attachments.end()) {
		if (existing->reserved && sameAttachmentShape(*existing, op.attachment))
			return {};
		return featureRefusal(RgRefusalCode::nameCollision, op.attachment.name, "attachment",
			fmt::format("附件 '{}' 已存在", op.attachment.name));
	}
	desc.attachments.push_back(op.attachment);
	return {};
}

/** insertPassBefore / insertPassAfter：锚点必须存在，新 pass 名不得撞。 */
RgRefusal applyInsertPass(RgGraphDesc& desc, const RgEditOp& op, bool before) {
	if (hasPass(desc, op.pass.name))
		return featureRefusal(RgRefusalCode::nameCollision, op.pass.name, "pass",
			fmt::format("pass '{}' 已存在", op.pass.name));
	const auto anchorIdx = findPassIndex(desc, op.anchor);
	if (!anchorIdx)
		return featureRefusal(RgRefusalCode::missingAnchor, op.pass.name, op.anchor,
			fmt::format("锚点 pass '{}' 不在图里", op.anchor));
	const size_t insertIdx = before ? *anchorIdx : *anchorIdx + 1;
	desc.passes.insert(desc.passes.begin() + static_cast<long>(insertIdx), op.pass);
	return {};
}

/** appendPass：新 pass 名不得撞。 */
RgRefusal applyAppendPass(RgGraphDesc& desc, const RgEditOp& op) {
	if (hasPass(desc, op.pass.name))
		return featureRefusal(RgRefusalCode::nameCollision, op.pass.name, "pass",
			fmt::format("pass '{}' 已存在", op.pass.name));
	desc.passes.push_back(op.pass);
	return {};
}

/** appendInput：目标 pass 与附件都必须存在，且同一读边不得重复。 */
RgRefusal applyAppendInput(RgGraphDesc& desc, const RgEditOp& op) {
	const auto targetIdx = findPassIndex(desc, op.targetPass);
	if (!targetIdx)
		return featureRefusal(RgRefusalCode::missingAnchor, op.targetPass, "pass",
			fmt::format("目标 pass '{}' 不在图里", op.targetPass));
	if (!hasAttachment(desc, op.input.attachment))
		return featureRefusal(RgRefusalCode::missingRole, op.input.attachment, "attachment",
			fmt::format("输入附件 '{}' 不在图里", op.input.attachment));
	auto& inputs = desc.passes[*targetIdx].inputs;
	if (std::ranges::any_of(inputs, [&](const RgPassAttachment& in) {
			return in.attachment == op.input.attachment && in.usage == op.input.usage;
		}))
		return featureRefusal(RgRefusalCode::nameCollision, op.input.attachment,
			op.targetPass, "同一 pass 已引用该附件（重复读边）");
	inputs.push_back(op.input);
	return {};
}

/** redirectInput：目标 pass 上必须有那条旧输入，新附件必须在图里。 */
RgRefusal applyRedirectInput(RgGraphDesc& desc, const RgEditOp& op) {
	const auto targetIdx = findPassIndex(desc, op.targetPass);
	if (!targetIdx)
		return featureRefusal(RgRefusalCode::missingAnchor, op.targetPass, "pass",
			fmt::format("目标 pass '{}' 不在图里", op.targetPass));
	if (!hasAttachment(desc, op.toAttachment))
		return featureRefusal(RgRefusalCode::missingRole, op.toAttachment, "attachment",
			fmt::format("新输入附件 '{}' 不在图里", op.toAttachment));
	auto& inputs = desc.passes[*targetIdx].inputs;
	const auto it = std::ranges::find_if(inputs, [&](const RgPassAttachment& in) {
		return in.attachment == op.fromAttachment && in.usage == op.usage;
	});
	if (it == inputs.end())
		return featureRefusal(RgRefusalCode::missingRole, op.fromAttachment, "input",
			fmt::format("pass '{}' 没有 '{}' 这条输入", op.targetPass, op.fromAttachment));
	it->attachment = op.toAttachment;
	return {};
}

/** patchStoreOp：目标 pass 上必须有那条 output。 */
RgRefusal applyPatchStoreOp(RgGraphDesc& desc, const RgEditOp& op) {
	const auto targetIdx = findPassIndex(desc, op.targetPass);
	if (!targetIdx)
		return featureRefusal(RgRefusalCode::missingAnchor, op.targetPass, "pass",
			fmt::format("目标 pass '{}' 不在图里", op.targetPass));
	auto& outputs = desc.passes[*targetIdx].outputs;
	const auto it = std::ranges::find_if(outputs, [&](const RgPassAttachment& out) {
		return out.attachment == op.targetAttachment && out.usage == op.usage;
	});
	if (it == outputs.end())
		return featureRefusal(RgRefusalCode::missingRole, op.targetAttachment, "output",
			fmt::format("pass '{}' 没有 '{}' 这条输出", op.targetPass, op.targetAttachment));
	it->storeOp = op.storeOp;
	return {};
}

/** replacePassIdentity：目标 pass 必须存在，新名字不得撞。 */
RgRefusal applyReplaceIdentity(RgGraphDesc& desc, const RgEditOp& op) {
	const auto targetIdx = findPassIndex(desc, op.targetPass);
	if (!targetIdx)
		return featureRefusal(RgRefusalCode::missingAnchor, op.targetPass, "pass",
			fmt::format("目标 pass '{}' 不在图里", op.targetPass));
	if (op.newName != op.targetPass && hasPass(desc, op.newName))
		return featureRefusal(RgRefusalCode::nameCollision, op.newName, "pass",
			fmt::format("pass '{}' 已存在", op.newName));
	desc.passes[*targetIdx].name = op.newName;
	desc.passes[*targetIdx].state = op.newState;
	return {};
}

/** 生效判定：组替代项必须被 resolve 选中；正交特性必须已开。 */
RgRefusal featureActiveRefusal(const RgGraphState& state,
	const RgResolutionReport& report, const RgImplementationDesc& impl,
	std::string_view featureId) {
	if (!impl.implementationSlot.empty()) {
		const auto* resolution = findResolution(report, impl.implementationSlot);
		if (!resolution || resolution->status != RgResolutionStatus::resolved
			|| resolution->implementation != featureId)
			return featureRefusal(RgRefusalCode::featureNotActive, std::string{featureId},
				impl.implementationSlot,
				fmt::format("'{}' 当前不是该实现组的生效项", featureId));
		return {};
	}
	const auto* stateFeature = findStateFeature(state, featureId);
	if (!stateFeature || !stateFeature->enabled)
		return featureRefusal(RgRefusalCode::featureNotActive, std::string{featureId}, "",
			fmt::format("正交特性 '{}' 未开启", featureId));
	return {};
}

/** 申报对账：新增的 pass/附件必须被目录的 provides 认领。 */
RgRefusal verifyProvides(const RgImplementationDesc& impl, std::string_view featureId,
	const std::vector<std::string>& beforePasses,
	const std::vector<std::string>& beforeAttachments, const RgGraphDesc& after) {
	for (const auto& name : addedNames(beforePasses, passNames(after)))
		if (!declares(impl.providesPasses, impl.providesPassPrefixes, name))
			return featureRefusal(RgRefusalCode::providesMismatch, std::string{featureId},
				name, fmt::format("'{}' 产出了未申报的 pass '{}'", featureId, name));
	for (const auto& name : addedNames(beforeAttachments, attachmentNames(after)))
		if (!declares(impl.providesAttachments, impl.providesAttachmentPrefixes, name))
			return featureRefusal(RgRefusalCode::providesMismatch, std::string{featureId},
				name, fmt::format("'{}' 产出了未申报的附件 '{}'", featureId, name));
	return {};
}

/** 目录次序：other.after 含本 id，或本实现的 before 含 other.id，都要求本 id 先落。 */
bool mustPrecede(const RgImplementationDesc& impl, const RgImplementationDesc& other) {
	if (std::ranges::any_of(other.after, [&](const std::string& id) { return id == impl.id; }))
		return true;
	return std::ranges::any_of(impl.before, [&](const std::string& id) { return id == other.id; });
}

/** other 申报的 pass 是否已有的一条在图里（逐名 + 前缀，与 provides 对账同源）。 */
std::string presentPassOf(const RgGraphDesc& desc, const RgImplementationDesc& other) {
	for (const auto& pass : desc.passes)
		if (declares(other.providesPasses, other.providesPassPrefixes, pass.name))
			return pass.name;
	return {};
}

/**
 * S3c 目录驱动的次序不变量：违反应有 after/before 且对方的 pass 已落图 = orderConflict。
 * 替代 velocity / velocity_skinned / ssr plan 里的 graphDecoratedTooLate 硬编码早退。
 */
RgRefusal checkAdoptionOrder(const RgGraphDesc& desc, const RgFeatureCatalog& catalog,
	std::string_view featureId) {
	const auto* impl = catalog.implementation(featureId);
	if (!impl)
		return {};
	for (const auto& other : catalog.implementations) {
		if (other.id == featureId || !mustPrecede(*impl, other))
			continue;
		const std::string hit = presentPassOf(desc, other);
		if (!hit.empty())
			return featureRefusal(RgRefusalCode::orderConflict, std::string{featureId}, other.id,
				fmt::format("'{}' 必须排在 '{}' 之前，但该实现的 pass '{}' 已在图里"
					"（落图次序违反目录 after/before）", featureId, other.id, hit));
	}
	return {};
}

/** 特性报告里按 id 查条目（未命中 = null）。 */
const RgFeatureReportEntry* featureReportEntry(const RgFeatureReport& report,
	std::string_view id) {
	const auto it = std::ranges::find_if(report.entries,
		[&](const RgFeatureReportEntry& e) { return e.id == id; });
	return it == report.entries.end() ? nullptr : &*it;
}

/** 某 id 是否本次跳过（S3a：已在原位 adoptFeature，compileFeatures 不再重复落）。 */
template <typename Skip>
bool skipped(std::string_view id, const Skip& skip) {
	return std::ranges::any_of(skip, [&](const auto& skippedId) { return skippedId == id; });
}

/**
 * S2c / 债-213：从 report 的 **active 项**收集图外消费者声明。
 * 🔴 不能从 `applied` / `plannedActiveOrder` 收：`aa.fsr` 是 external 档、**没有 plan**，
 * 它从来不进那两张表；而它恰恰是唯一有边界声明的实现。
 * @param catalog 特性目录
 * @param report 特性报告（active 才是真实生效口径）
 * @param skip 本次不落图的 id（S3a：原位已落的不重复收声明）
 * @return 声明表；重名/空名 = 结构化拒绝（点名实现与消费者）
 */
template <typename Skip>
std::expected<std::vector<RgExternalConsumer>, RgRefusal> collectExternalConsumers(
	const RgFeatureCatalog& catalog, const RgFeatureReport& report, const Skip& skip) {
	std::vector<RgExternalConsumer> consumers;
	for (const auto& impl : catalog.implementations) {
		const auto* entry = featureReportEntry(report, impl.id);
		if (!entry || entry->status != RgFeatureStatus::active || skipped(impl.id, skip))
			continue;
		for (const auto& consumer : impl.externalConsumers) {
			if (consumer.name.empty()
				|| std::ranges::any_of(consumers, [&](const RgExternalConsumer& c) {
					return c.name == consumer.name;
				}))
				return std::unexpected(featureRefusal(RgRefusalCode::nameCollision, impl.id,
					consumer.name, fmt::format("图外消费者 '{}' 名字为空或重复（实现 '{}'）",
						            consumer.name, impl.id)));
			consumers.push_back(consumer);
		}
	}
	return consumers;
}

/** 某 id 是否已在 order 里。 */
bool ordered(const std::vector<std::string>& order, std::string_view id) {
	return std::ranges::any_of(order, [&](const std::string& s) { return s == id; });
}

/** 某 id 是否在 active 里且还没进 order。 */
bool pending(const std::vector<std::string>& active, const std::vector<std::string>& order,
	std::string_view id) {
	return std::ranges::any_of(active, [&](const std::string& s) { return s == id; })
		&& !ordered(order, id);
}

/** 收集“已迁移且当前生效”的特性 id（目录序）。已迁移但不可用 = 拒绝，不静默丢。 */
template <typename Skip>
std::vector<std::string> collectPlannedActive(const RgFeatureCatalog& catalog,
	const RgFeatureReport& report, const Skip& skip, RgRefusal& refusal) {
	std::vector<std::string> active;
	for (const auto& impl : catalog.implementations) {
		if (!featurePlanFunction(impl.id) || skipped(impl.id, skip))
			continue;
		const auto* entry = featureReportEntry(report, impl.id);
		if (!entry)
			continue;
		if (entry->status == RgFeatureStatus::unavailable) {
			refusal = entry->refusal.refused() ? entry->refusal
				: featureRefusal(RgRefusalCode::capabilityMissing, impl.id, "",
					fmt::format("'{}' 当前不可用", impl.id));
			return {};
		}
		if (entry->status == RgFeatureStatus::active)
			active.push_back(impl.id);
	}
	return active;
}

/** 本特性的 after 依赖是否都已落序。 */
bool afterSatisfied(const RgImplementationDesc& impl,
	const std::vector<std::string>& active, const std::vector<std::string>& order) {
	for (const auto& dep : impl.after)
		if (pending(active, order, dep))
			return false;
	return true;
}

/** 是否有别的“未落序”特性声明必须排在自己之前（before 反向边）。 */
bool beforeSatisfied(std::string_view id, const RgFeatureCatalog& catalog,
	const std::vector<std::string>& active, const std::vector<std::string>& order) {
	for (const auto& other : active) {
		if (ordered(order, other) || other == id)
			continue;
		const auto* otherImpl = catalog.implementation(other);
		for (const auto& before : otherImpl->before)
			if (before == id)
				return false;
	}
	return true;
}

/** 下一个可落序的特性（目录序）；nullopt = 有环。 */
std::optional<std::string> nextReady(const RgFeatureCatalog& catalog,
	const std::vector<std::string>& active, const std::vector<std::string>& order) {
	for (const auto& id : active) {
		if (ordered(order, id))
			continue;
		const auto* impl = catalog.implementation(id);
		if (afterSatisfied(*impl, active, order)
			&& beforeSatisfied(id, catalog, active, order))
			return id;
	}
	return std::nullopt;
}

/** 已迁移特性的确定性拓扑排序（并列 = 目录序）。 */
template <typename Skip>
std::vector<std::string> plannedActiveOrder(const RgFeatureCatalog& catalog,
	const RgFeatureReport& report, const Skip& skip, RgRefusal& refusal) {
	const auto active = collectPlannedActive(catalog, report, skip, refusal);
	if (refusal.refused())
		return {};
	std::vector<std::string> order;
	while (order.size() < active.size()) {
		const auto pick = nextReady(catalog, active, order);
		if (!pick) {
			refusal = featureRefusal(RgRefusalCode::orderConflict, "", "",
				"特性 after/before 有环（拓扑排序无可用项）");
			return {};
		}
		order.push_back(*pick);
	}
	return order;
}

}  // namespace

RgRefusal applyFeaturePlan(RgGraphDesc& desc, const RgFeaturePlan& plan) {
	if (plan.refusal.refused())
		return plan.refusal;
	for (const auto& op : plan.ops) {
		RgRefusal result;
		switch (op.kind) {
			case RgEditOpKind::appendAttachment:
				result = applyAppendAttachment(desc, op);
				break;
			case RgEditOpKind::insertPassBefore:
				result = applyInsertPass(desc, op, true);
				break;
			case RgEditOpKind::insertPassAfter:
				result = applyInsertPass(desc, op, false);
				break;
			case RgEditOpKind::appendPass:
				result = applyAppendPass(desc, op);
				break;
			case RgEditOpKind::appendInput:
				result = applyAppendInput(desc, op);
				break;
			case RgEditOpKind::redirectInput:
				result = applyRedirectInput(desc, op);
				break;
			case RgEditOpKind::patchStoreOp:
				result = applyPatchStoreOp(desc, op);
				break;
			case RgEditOpKind::replacePassIdentity:
				result = applyReplaceIdentity(desc, op);
				break;
		}
		if (result.refused())
			return result;
	}
	return {};
}

RgRefusal adoptFeature(RgGraphDesc& desc, const RgFeatureCatalog& catalog,
	const RgGraphState& state, const RgResolutionReport& report, std::string_view featureId,
	std::span<const RgParamValue> params) {
	const auto* impl = catalog.implementation(featureId);
	if (!impl)
		return featureRefusal(RgRefusalCode::unknownFeature, std::string{featureId}, "",
			fmt::format("特性 '{}' 不在目录里", featureId));
	if (const RgRefusal active = featureActiveRefusal(state, report, *impl, featureId);
		active.refused())
		return active;
	// S3c：整份状态非法（例如 sky_nee 而 realtime 假）时，任何特性都不许落图；错序同样先拒。
	if (report.selectionRefusal.refused())
		return report.selectionRefusal;
	if (const RgRefusal order = checkAdoptionOrder(desc, catalog, featureId); order.refused())
		return order;

	const auto planFn = featurePlanFunction(featureId);
	if (!planFn)
		return featureRefusal(RgRefusalCode::legacyNotPlanned, std::string{featureId}, "",
			fmt::format("'{}' 还没迁移到 plan/ops（S1/S2 逐特性迁移）", featureId));

	const auto beforePasses = passNames(desc);
	const auto beforeAttachments = attachmentNames(desc);
	const auto activeFeatures = activeFeatureIds(state, report);
	const RgPlanInput input{.params = params, .activeFeatures = activeFeatures};
	RgFeaturePlan plan = planFn(desc, input);
	if (plan.refusal.refused())
		return plan.refusal;

	RgGraphDesc working = desc;
	const RgRefusal applied = applyFeaturePlan(working, plan);
	if (applied.refused())
		return applied;
	if (const RgRefusal mismatch = verifyProvides(*impl, featureId, beforePasses,
			beforeAttachments, working);
		mismatch.refused())
		return mismatch;

	desc = std::move(working);
	return {};
}

RgRefusal adoptIntentSlot(RgGraphDesc& desc, const RgFeatureCatalog& catalog,
	const RgGraphState& state, const RgResolutionReport& report, std::string_view intentSlot,
	std::span<const RgParamValue> params) {
	if (!catalog.intentSlot(intentSlot))
		return featureRefusal(RgRefusalCode::unknownSlot, std::string{intentSlot}, "",
			fmt::format("语义槽 '{}' 不在目录里", intentSlot));
	const auto* resolution = report.find(intentSlot);
	if (!resolution)
		return featureRefusal(RgRefusalCode::unknownSlot, std::string{intentSlot}, "",
			fmt::format("语义槽 '{}' 没有解析结果", intentSlot));
	if (resolution->status != RgResolutionStatus::resolved)
		return resolution->refusal.refused() ? resolution->refusal
			: featureRefusal(RgRefusalCode::capabilityMissing, std::string{intentSlot},
				resolution->implementationSlot, "语义槽没有可用实现");
	return adoptFeature(desc, catalog, state, report, resolution->implementation, params);
}

RgFeatureCompileResult compileFeatures(const RgGraphDesc& base,
	const RgFeatureCatalog& catalog, const RgGraphState& state,
	const RgCapability& capability, std::span<const RgResolutionOverride> overrides,
	std::initializer_list<std::string_view> skip) {
	RgFeatureCompileResult result;
	result.desc = base;
	result.resolution = resolve(state, catalog, capability, overrides);
	result.report = buildFeatureReport(catalog, state, capability, result.resolution);

	// S2c：按 report 的 active 项收集图外消费者（aa.fsr 无 plan，不在 applied 里）。
	auto consumers = collectExternalConsumers(catalog, result.report, skip);
	if (!consumers) {
		result.refusal = std::move(consumers).error();
		return result;
	}
	result.externalConsumers = std::move(*consumers);

	const auto order = plannedActiveOrder(catalog, result.report, skip, result.refusal);
	if (result.refusal.refused())
		return result;  // 根因（如 gi.realtime 缺能力）先报，不被 gate 的 missingFeature 盖住
	// S3c：非法正交选择在整份编译层就拒绝（例如 restir=true 而 realtime=false）；
	// 上面那轮已迁移特性不可用先报，所以这里不会把根因换成门的一条前置。
	if (result.resolution.selectionRefusal.refused()) {
		result.refusal = result.resolution.selectionRefusal;
		result.desc = base;
		return result;
	}

	RgGraphDesc working = base;
	for (const auto& featureId : order) {
		const RgRefusal refused =
			adoptFeature(working, catalog, state, result.resolution, featureId);
		if (refused.refused()) {
			result.refusal = refused;
			result.desc = base;
			return result;
		}
		result.applied.push_back(featureId);
	}
	result.provenance = buildProvenance(working, catalog, state, result.resolution);
	result.desc = std::move(working);
	return result;
}

std::string_view editOpName(RgEditOpKind kind) {
	switch (kind) {
		case RgEditOpKind::appendAttachment: return "append-attachment";
		case RgEditOpKind::insertPassBefore: return "insert-pass-before";
		case RgEditOpKind::insertPassAfter: return "insert-pass-after";
		case RgEditOpKind::appendPass: return "append-pass";
		case RgEditOpKind::redirectInput: return "redirect-input";
		case RgEditOpKind::appendInput: return "append-input";
		case RgEditOpKind::patchStoreOp: return "patch-store-op";
		case RgEditOpKind::replacePassIdentity: return "replace-pass-identity";
	}
	return "?";
}

}  // namespace RGL