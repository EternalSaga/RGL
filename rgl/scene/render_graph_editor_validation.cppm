module;
#include <fmt/format.h>  // 拒绝文案（唯一口径，不另造消息表）

export module render_graph_editor_validation;

import rlstd;
import render_graph_features;

// 图编辑服务的前段**语义闸门**（S5b-4 从 render_graph_editor_service:impl 按职责拆出）。
//
// ## 为什么这是一条缝（拆的判据 = 输入输出类型 + 失效形态，不是文件余量）
// 输入只有 (state, catalog, 两份 resolution report, residency)，输出只有一枚 RgRefusal
// 或一个「缺哪枚常驻」的缺口；不碰队列、ticket、committed、sink、HTTP。失效形态是
// 「把该拒的状态放过去 / 归因指错实现」，而 :impl 的失效形态是「换错版本 / 丢 ticket /
// 写者失败却改了状态」——两类问题要用不同的测试夹具才能复现。
//
// 触发点 = :impl 加完 baseRevision 执行时裁决后实测 485/500 代码行（本刀还要接 REST 写面），
// 贴着上限放新逻辑就是把结构问题藏起来；按上缝搬出后两边都留余量。
// 🔴 纯搬移：函数体逐字不动（仅改调用点的函数名与参数聚合方式），非注释语句不变。

namespace RGL {

// 闸门内部的纯 helper（只在本 TU 使用，不进模块公开面）。
namespace {

/**
 * 整份状态的语义槽段校验：槽 id 必须在目录；参数值复用 :params 的唯一校验面。
 * 缝 = 被校验对象的类型（语义槽 vs 正交特性）：两段的拒绝码不同，分开后各自认知复杂度低。
 */
RgRefusal validateIntentSlots(const RgGraphState& desired, const RgFeatureCatalog& catalog) {
	std::set<std::string> seen;
	for (const auto& slot : desired.intent) {
		if (!catalog.intentSlot(slot.slot))
			return RgRefusal{.code = RgRefusalCode::unknownSlot, .feature = slot.slot,
				.anchor = slot.slot,
				.message = fmt::format("未知语义槽 '{}'（查 catalog.intentSlots）", slot.slot)};
		if (!seen.insert(slot.slot).second)
			return RgRefusal{.code = RgRefusalCode::invalidEdit, .feature = slot.slot,
				.anchor = "duplicate",
				.message = fmt::format("语义槽 '{}' 出现两次：findIntent 只取第一份，第二份会被"
					"无声吞掉（整份状态必须每槽恰一条）", slot.slot)};
		// 整份状态只做形状/类型校验：生效档由 service 的效果门按「值变没变」裁决，
		// 原样带过来的 reload 参数必须放行（否则编辑器整份提交永远过不了）。
		for (const auto& param : slot.params)
			if (const RgRefusal bad = validateNodeParam(catalog, slot.slot, param.name, param,
					/*ignoreEffect=*/true);
				bad.refused())
				return bad;
	}
	return {};
}

/** @see validateIntentSlots（正交段：id 必须是目录里的实现）。 */
RgRefusal validateOrthogonalFeatures(const RgGraphState& desired,
	const RgFeatureCatalog& catalog) {
	std::set<std::string> seen;
	for (const auto& feature : desired.orthogonal) {
		const auto* impl = catalog.implementation(feature.id);
		// 🔴 组替代项（如 aa.taa）不是正交特性：放它进来 = 用 orthogonal 列表绕过语义槽，
		// 让 intent 不再是选择的单一来源。判据只有 implementationSlot 是否为空。
		if (!impl || !impl->implementationSlot.empty())
			return RgRefusal{.code = RgRefusalCode::unknownFeature, .feature = feature.id,
				.anchor = feature.id,
				.message = fmt::format("'{}' 不是正交特性（不在目录，或是实现组的替代项："
					"组切换必须走语义槽）", feature.id)};
		if (!seen.insert(feature.id).second)
			return RgRefusal{.code = RgRefusalCode::invalidEdit, .feature = feature.id,
				.anchor = "duplicate",
				.message = fmt::format("正交特性 '{}' 出现两次：第二份会被无声吞掉"
					"（整份状态必须每条恰一份）", feature.id)};
		for (const auto& param : feature.params)
			if (const RgRefusal bad = validateNodeParam(catalog, feature.id, param.name, param,
					/*ignoreEffect=*/true);
				bad.refused())
				return bad;
	}
	return {};
}

/** 语义档的 effective choice：state 里没这条槽就用目录缺省（与 resolver 同口径）。 */
std::string effectiveChoice(const RgGraphState& state, const RgIntentSlot& slot) {
	for (const auto& entry : state.intent)
		if (entry.slot == slot.id)
			return entry.choice;
	return slot.defaultChoice;
}

/**
 * trial 报告里**这次新打开**的实现 id（delta = trial − committed）。
 * 缝 = 判据的输入域：全量 active 里有 `point_shadows.rt` 这类「已 active、但本次装配没建
 * tlas」的项，全量查会让所有 trial 恒拒；delta 才是用户这一次真正请求的切换（设计 §4.4）。
 */
std::vector<std::string> newlyActiveIds(const std::vector<std::string>& trial,
	const std::vector<std::string>& committed) {
	const std::set<std::string> committedSet(committed.begin(), committed.end());
	std::vector<std::string> out;
	for (const auto& id : trial)
		if (!committedSet.contains(id))
			out.push_back(id);
	return out;
}

/**
 * 本次**新解析出来**的实现 id：逐语义槽比 `implementation`，再并上正交项的新 active 集。
 *
 * 🔴 为什么不能只看 `activeFeatures`：外部档（`aa.fsr`）不进 activeFeatures（它没有图内
 * pass），只查 active delta 会把它整个漏掉——trial 会假绿成 `executable=true`，直到 commit
 * 才被拒。槽解析差集才是「用户这次请求换的实现」的完整集合。
 */
std::vector<std::string> newlyResolvedImplementationIds(
	const RgResolutionReport& trial, const RgResolutionReport& committed) {
	std::vector<std::string> out;
	std::set<std::string> seen;
	for (const auto& row : trial.resolutions) {
		if (row.status != RgResolutionStatus::resolved)
			continue;  // 不可用 = 由 assembleGraph 结构化拒绝，不在这里抢归因
		const auto* old = committed.find(row.intentSlot);
		if (old && old->status == RgResolutionStatus::resolved
			&& old->implementation == row.implementation)
			continue;
		if (seen.insert(row.implementation).second)
			out.push_back(row.implementation);
	}
	for (const auto& id : newlyActiveIds(trial.activeFeatures, committed.activeFeatures))
		if (seen.insert(id).second)
			out.push_back(id);
	return out;
}

}  // namespace

/** 对外暴露同一份「本次新解析出来」的集合（实现门与常驻门共用，不抄第二份差集逻辑）。 */
export [[nodiscard]] std::vector<std::string> rgNewlyResolvedImplementationIds(
	const RgResolutionReport& trial, const RgResolutionReport& committed) {
	return newlyResolvedImplementationIds(trial, committed);
}

/** delta 里第一个缺常驻的实现（目录查不到就跳过：交给 assembleGraph 结构化拒绝）。 */
export struct RgResidencyGap {
	const RgImplementationDesc* impl = nullptr;
	RgResidencyKey key = RgResidencyKey::count;
};

/**
 * 整份期望状态的结构化校验（原 service::validateDesired）：choice 不在这里判，留给 resolve。
 * @return none = 通过；否则 unknownSlot / invalidEdit / unknownFeature / unknownParam
 */
export [[nodiscard]] RgRefusal rgValidateDesiredState(const RgGraphState& desired,
	const RgFeatureCatalog& catalog) {
	if (const RgRefusal bad = validateIntentSlots(desired, catalog); bad.refused())
		return bad;
	return validateOrthogonalFeatures(desired, catalog);
}

/**
 * 本次「choice 变了」的槽里，trial 解析成 unavailable 的第一行。
 * 缝 = 运行期入口 vs 启动期降级：启动就不可用、本次没碰的外部档（aa=fsr 降级档）不进这条，
 * 不能阻塞无关编辑；只在编译层加拒绝会把启动期的「门开但接不起来 → 降级跑」改掉。
 */
export [[nodiscard]] const RgResolution* rgNewlyUnavailableSlot(const RgFeatureCatalog& catalog,
	const RgGraphState& trialState, const RgGraphState& committedState,
	const RgResolutionReport& trialReport) {
	for (const auto& slot : catalog.intentSlots) {
		if (effectiveChoice(trialState, slot) == effectiveChoice(committedState, slot))
			continue;
		const auto* row = trialReport.find(slot.id);
		if (row && row->status == RgResolutionStatus::unavailable)
			return row;
	}
	return nullptr;
}

/**
 * 逐个查 delta 里的实现，返回第一项 `missingResidency` 非空者（@see RgResidencyGap）。
 * @param trial 本次试算的解析报告
 * @param committed committed 基线解析报告（用于算「新解析出来」的差集）
 * @param catalog 特性目录（查实现的 requiresResidency）
 * @param residency 本次装配的常驻快照
 * @return 首个缺口或空（impl 为空 = 全过）
 */
export [[nodiscard]] RgResidencyGap rgFirstResidencyGap(const RgResolutionReport& trial,
	const RgResolutionReport& committed, const RgFeatureCatalog& catalog,
	const RgResidency& residency) {
	for (const auto& id : newlyResolvedImplementationIds(trial, committed)) {
		const auto* impl = catalog.implementation(id);
		if (!impl)
			continue;
		if (const auto missing = missingResidency(*impl, residency))
			return RgResidencyGap{.impl = impl, .key = *missing};
	}
	return {};
}

}  // namespace RGL
