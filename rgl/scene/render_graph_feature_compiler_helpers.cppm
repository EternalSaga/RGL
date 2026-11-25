export module render_graph_feature_compiler:helpers;

import rlstd;
import render_graph;            // RgGraphDesc / RgAttachmentDesc / RgPassDesc
import render_graph_features;  // RgRefusal / RgFeatureState / RgResolutionReport
import pass_vocabulary;         // kDeferredLightState

// S1 plan/ops 的共享原语（接口分区：只被本模块的 :impl / :plans 消费，主接口不 re-export
// ⟹ 公开面零增长。先例 = render_graph:decorate_helpers）。

namespace RGL {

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

/** pass 名是否已存在。 */
export bool hasPass(const RgGraphDesc& desc, std::string_view name) {
	return std::ranges::any_of(desc.passes,
		[&](const RgPassDesc& p) { return p.name == name; });
}

/**
 * 触发点之前最后一个写 depth 的 pass。
 * 与 render_graph:decorate_helpers 的 `priorDepthWriter` 同义；S1 期间两处并存，
 * 等旧装饰器退场后这里留一份（等价性测试逐字段对拍）。
 */
export std::optional<std::pair<size_t, std::string>> priorDepthWriter(const RgGraphDesc& desc,
	size_t insertIdx) {
	for (size_t i = insertIdx; i-- > 0;)
		for (const auto& out : desc.passes[i].outputs)
			if (out.usage == RgUsage::depthWrite)
				return std::pair{i, out.attachment};
	return std::nullopt;
}

/** 附件是否按「色附件」判（与 render_graph:decorate 的 isColorAttachment 同义）。 */
export bool isColorAttachment(const RgGraphDesc& desc, std::string_view name) {
	const auto it = std::ranges::find_if(desc.attachments,
		[&](const RgAttachmentDesc& a) { return a.name == name; });
	if (it == desc.attachments.end())
		return true;
	switch (it->kind) {
		case RgAttachmentKind::swapchain: return true;
		case RgAttachmentKind::depth: return false;
		case RgAttachmentKind::offscreen: return true;
		case RgAttachmentKind::depthOffscreen: return true;
		case RgAttachmentKind::buffer: return false;
	}
	return true;
}

/** pass 的首个 sampleRead 色附件（无 = nullopt）。 */
export std::optional<std::string> sampledColorName(const RgGraphDesc& desc,
	const RgPassDesc& pass) {
	for (const auto& in : pass.inputs)
		if (in.usage == RgUsage::sampleRead && isColorAttachment(desc, in.attachment))
			return in.attachment;
	return std::nullopt;
}

/** 「写 swapchain 且 sampleRead 色附件」的 pass 下标（tonemap 类锚点）。 */
export std::optional<size_t> swapchainColorConsumerIndex(const RgGraphDesc& desc) {
	const auto swapIt = std::ranges::find(desc.attachments, RgAttachmentKind::swapchain,
		&RgAttachmentDesc::kind);
	if (swapIt == desc.attachments.end())
		return std::nullopt;
	for (size_t i = 0; i < desc.passes.size(); ++i) {
		const auto& pass = desc.passes[i];
		const bool writesSwapchain = std::ranges::any_of(pass.outputs,
			[&](const RgPassAttachment& out) { return out.attachment == swapIt->name; });
		if (writesSwapchain && sampledColorName(desc, pass))
			return i;
	}
	return std::nullopt;
}

/** deferred light pass 下标（kind + state 两条一起判）。 */
export std::optional<size_t> deferredLightIndex(const RgGraphDesc& desc) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].kind == RgPassKind::drawLight
			&& desc.passes[i].state == std::string{kDeferredLightState})
			return i;
	return std::nullopt;
}

/** G-buffer 契约表是否逐一在场（deferred-only 边界）。 */
export bool gBufferContractHeld(const RgGraphDesc& desc) {
	return std::ranges::all_of(kGBufferAttachments, [&](const RgGBufferDesc& gb) {
		return hasAttachment(desc, gb.name);
	});
}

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

}  // namespace RGL