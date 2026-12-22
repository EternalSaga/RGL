module;
#include <fmt/format.h>
export module render_graph_slot_compat;

import rlstd;
import render_graph;  // CompiledRenderGraph / RgAttachmentKind

// S4b-3b：两段图编译的**兼容核对**（纯函数、零设备依赖）。
//
// ## 缝 = 职责边界（不是找空位）
// 早图给 C1（validateBlendSupport / wirePreBakeConsumerSlots / bakePipelineEntries）提供图事实，
// 终图给 Renderer 提供执行图；两者之间只允许「末尾追加 buffer 附件 + 图首插 cull compute pass」。
// 本模块回答的只有一个问题：**早图的图像附件名→slot 在终图里是否逐项不变**。它的失效形态是
// 「slot 漂移/附件消失而没有任何编译错误」——执行器按 slot 取 image/view，错一位就是张冠李戴
// 且画面照出。与「图编译器推导 slot」（render_graph_impl）是两件事：那里算一遍，这里在两张
// 已编译的图之间做跨图对账，故不并进图编译器，也不进 main（要被纯函数单测直接吃）。

namespace RGL {

/**
 * 兼容核对结果（纯值）：`compatible=true` 时 `detail` 为空；否则点名首个违规的附件名与两侧 slot。
 */
export struct RgImageSlotCompat {
	bool compatible = true;   ///< true = 早图全部图像附件在终图同名同 slot（且无新增图像附件）
	std::string detail;       ///< 拒绝时的人话（点名附件名 / 早图 slot / 终图 slot），成功时为空
};

/**
 * 核对早图与终图的**图像**附件表：逐项按名字查终图并比对 slot（下标），终图不许新增图像附件。
 * buffer / AS / externalImage 附件不参与——它们正是终图唯一允许追加的东西；名字用
 * `RgCompiledAttachment::name`，slot 就是它在 `attachments` 里的下标（图编译器的唯一真相源，
 * 不另抄一份映射）。
 * 🔴 纯函数：不改两张图，不读全局注册表，同输入同结果。
 * @param early 早图（`compileGraphOrThrow(..., includeMeshletCull=false)` 的产物）
 * @param finalGraph 终图（含 meshlet_cull pass 的产物）
 * @return 首个违规的归因；全通过 = `compatible=true`
 */
export RgImageSlotCompat checkImageSlotCompatibility(const CompiledRenderGraph& early,
	const CompiledRenderGraph& finalGraph) {
	// 非 image 档（buffer / AS / externalImage）：允许在终图末尾追加，也不占图像 slot。
	// externalImage 不在图像 slot 契约里：执行器从不为它解析 VkImage/View（无 barrier、
	// 无 beginRendering 条目），所以它没有"早图 slot 被缓存后漂移"的风险。
	const auto nonImage = [](RgAttachmentKind kind) {
		return kind == RgAttachmentKind::buffer || kind == RgAttachmentKind::accelerationStructure
			|| kind == RgAttachmentKind::externalImage;
	};
	for (size_t slot = 0; slot < early.attachments.size(); ++slot) {
		const auto& before = early.attachments[slot];
		if (nonImage(before.kind))
			continue;  // buffer/AS/externalImage 是允许追加的那一类，早图侧没有要守的 slot
		const auto found = std::ranges::find_if(finalGraph.attachments,
			[&](const RgCompiledAttachment& a) { return a.name == before.name; });
		if (found == finalGraph.attachments.end())
			return RgImageSlotCompat{false, fmt::format(
				"早图图像附件 '{}'（slot {}）在终图里消失——终图只允许追加 buffer/AS/externalImage 附件",
				before.name, slot)};
		const auto finalSlot = static_cast<size_t>(std::distance(finalGraph.attachments.begin(), found));
		if (finalSlot != slot)
			return RgImageSlotCompat{false, fmt::format(
				"早图图像附件 '{}' 的 slot 从 {} 漂到 {}（终图只允许在末尾追加 buffer/AS/externalImage 附件）",
				before.name, slot, finalSlot)};
		if (!nonImage(found->kind))
			continue;
		// 同名从图像变成 buffer/AS/externalImage：名字与 slot 都对，但执行器会把它当非 image 用
		// （更坏的静默错）。
		return RgImageSlotCompat{false, fmt::format(
			"早图图像附件 '{}'（slot {}）在终图里变成了 {} 附件", before.name, slot,
			kindName(found->kind))};
	}
	for (const auto& after : finalGraph.attachments) {
		if (nonImage(after.kind))
			continue;
		if (!std::ranges::any_of(early.attachments,
				[&](const RgCompiledAttachment& a) { return a.name == after.name; }))
			return RgImageSlotCompat{false, fmt::format(
				"终图新增图像附件 '{}'（slot 越界）——cull 只允许追加 buffer/AS/externalImage 附件", after.name)};
	}
	return {};
}

}  // namespace RGL
