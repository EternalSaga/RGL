export module render_graph_feature_compiler:helpers;

import kdxstd;
import render_graph_feature_compiler;  // RgFeaturePlan（deferredLightAnchor 的拒绝载体）
import render_graph;            // RgGraphDesc / RgAttachmentDesc / RgPassDesc
import render_graph_features;  // RgRefusal / RgFeatureState / RgResolutionReport
import pass_vocabulary;       // kDeferredLightState（deferred 锚点判据）

// S1 plan/ops 的共享原语（接口分区：只被本模块的 :impl / :plans 消费，主接口不 re-export
// ⟹ 公开面零增长。先例 = render_graph:decorate_helpers（已删））。

namespace Knodax {

/** 造一条结构化拒绝。 */
export RgRefusal featureRefusal(RgRefusalCode code, std::string feature, std::string anchor,
	std::string message) {
	return RgRefusal{.code = code, .feature = std::move(feature), .anchor = std::move(anchor),
		.message = std::move(message)};
}

/** 按名字找 pass 下标（未命中 = nullopt）。 */
export std::optional<size_t> findPassIndex(const RgGraphDesc& desc, std::string_view name) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].name == name)
			return i;
	return std::nullopt;
}

/** 按 state 找 pass 下标（未命中 = nullopt）。 */
export std::optional<size_t> findPassIndexByState(const RgGraphDesc& desc,
	std::string_view state) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].state == state)
			return i;
	return std::nullopt;
}

/** 附件是否存在。 */
export bool hasAttachment(const RgGraphDesc& desc, std::string_view name) {
	return std::ranges::any_of(desc.attachments,
		[&](const RgAttachmentDesc& a) { return a.name == name; });
}

/** 按名找附件声明（找不到 = nullptr；plan 里只用它读 kind/format）。 */
export const RgAttachmentDesc* findAttachmentDesc(const RgGraphDesc& desc,
	std::string_view name) {
	for (const auto& attachment : desc.attachments)
		if (attachment.name == name)
			return &attachment;
	return nullptr;
}

/**
 * 某 pass 的**色输入**：第一条 `sampleRead` 且附件 kind 不是 depth/depthOffscreen 的输入。
 * 找不到 = nullopt（调用方给 `missingRole`）。
 *
 * 两个 plan 分区（water / bloom）共用这一条「链头是谁」的解析——各写一份时最轻的漂移
 * （一个认 depth、一个不认）会表现为其中一条特性读到深度图，而那不会报错。
 * @param desc 基图
 * @param passName 目标 pass 名（内建图 = kTonemapState）
 */
export std::optional<std::string> sampledColorInput(const RgGraphDesc& desc,
	std::string_view passName) {
	for (const auto& pass : desc.passes) {
		if (pass.name != passName)
			continue;
		for (const auto& input : pass.inputs) {
			if (input.usage != RgUsage::sampleRead)
				continue;
			const auto* attachment = findAttachmentDesc(desc, input.attachment);
			if (attachment == nullptr)
				continue;
			if (attachment->kind == RgAttachmentKind::depth
				|| attachment->kind == RgAttachmentKind::depthOffscreen)
				continue;
			return input.attachment;
		}
	}
	return std::nullopt;
}

/** pass 名是否已存在。 */
export bool hasPass(const RgGraphDesc& desc, std::string_view name) {
	return std::ranges::any_of(desc.passes,
		[&](const RgPassDesc& p) { return p.name == name; });
}

// 图编辑原语已**统一住 `render_graph` 主接口**（声明 + 全部论证在主接口，定义在 `:facts` 分区），
// 本分区不再自带副本（P1-d 单源收口，2026-12-08）。搬走的四条：
// `priorDepthWriter` / `isColorAttachment` / `sampledColorName` / `swapchainColorConsumerIndex`。
// 原先这里与 `render_graph:decorate` 各有一份、谓词体逐字同义而不同源 ⟹ 每个装饰器和每份 plan
// 各自解释一次「谁是成片消费者」。⚠ `priorDepthWriter` 的返回类型换了：主接口版给整条
// `RgPassAttachment`（highlight 的 plan 要读 `storeOp`），本模块原先那版给
// `std::string` ⟹ 调用点取 `prior->second.attachment`。

/** 申报名是否被该实现认领（逐名或前缀）。 */
export bool declares(const std::vector<std::string>& names,
	const std::vector<std::string>& prefixes, std::string_view name) {
	if (std::ranges::any_of(names, [&](const std::string& n) { return n == name; }))
		return true;
	return std::ranges::any_of(prefixes, [&](const std::string& prefix) {
		return name.size() >= prefix.size() && name.substr(0, prefix.size()) == prefix;
	});
}

/** 名字快照（申报对账用）。 */
export std::vector<std::string> passNames(const RgGraphDesc& desc) {
	std::vector<std::string> names;
	names.reserve(desc.passes.size());
	for (const auto& pass : desc.passes)
		names.push_back(pass.name);
	return names;
}

/** 附件名快照（申报对账用）。 */
export std::vector<std::string> attachmentNames(const RgGraphDesc& desc) {
	std::vector<std::string> names;
	names.reserve(desc.attachments.size());
	for (const auto& att : desc.attachments)
		names.push_back(att.name);
	return names;
}

/** 新增名字（同一名字多出现一次也算新增）。 */
export std::vector<std::string> addedNames(const std::vector<std::string>& before,
	const std::vector<std::string>& after) {
	std::vector<std::string> added;
	for (const auto& name : after) {
		if (std::ranges::count(after, name) <= std::ranges::count(before, name))
			continue;
		if (!std::ranges::any_of(added, [&](const std::string& n) { return n == name; }))
			added.push_back(name);
	}
	return added;
}

/** 状态里的正交特性（未出现 = null）。 */
export const RgFeatureState* findStateFeature(const RgGraphState& state, std::string_view id) {
	const auto it = std::ranges::find_if(state.orthogonal,
		[&](const RgFeatureState& f) { return f.id == id; });
	return it == state.orthogonal.end() ? nullptr : &*it;
}

/** 解析报告里某实现组的结果（未命中 = null）。 */
export const RgResolution* findResolution(const RgResolutionReport& report,
	std::string_view implementationSlot) {
	for (const auto& resolution : report.resolutions)
		if (resolution.implementationSlot == implementationSlot)
			return &resolution;
	return nullptr;
}

/**
 * deferred light 锚点 + G-buffer 契约，两条判据各配一条结构化拒绝（审计 D12）。
 *
 * 🔴 原名 `contactShadowAnchor` 把它的职责写窄了：锚点与契约是「这张图是不是 deferred 图」
 * 的判据，不属于 contact_shadow —— `planPointShadowRt` 内联重写过的正是同一段（两份的 code /
 * anchor / message 逐字相同，只差 feature id），现收成本份。feature 由调用方给定，拒绝文案
 * 照旧点名特性。
 * @param desc 当前工作图（只读）
 * @param plan 拒绝要写回的那个 plan（命中判据时本函数只填 refusal，不碰 ops）
 * @param feature 报拒绝时用的特性 id（`contact_shadow.ss` / `contact_shadow.rt` / `point_shadows.rt`）
 * @return 锚点下标；nullopt = 已写 refusal（无 deferred light = `missingAnchor`；契约不齐 = `missingRole`）
 */
export std::optional<size_t> deferredLightAnchor(const RgGraphDesc& desc, RgFeaturePlan& plan,
	std::string_view feature) {
	const auto lightIdx = rgDeferredLightIndex(desc);
	if (!lightIdx) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, std::string{feature},
			std::string{kDeferredLightState},
			"图里没有 deferred 光照 pass（kind=drawLight 且 state=light）");
		return std::nullopt;
	}
	if (!rgGBufferContractHeld(desc)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, std::string{feature},
			"gbuffer", "G-buffer 契约表不齐（这张图不是 deferred 图）");
		return std::nullopt;
	}
	return lightIdx;
}

}  // namespace Knodax