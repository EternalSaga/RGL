module;
#include <fmt/format.h>
export module render_graph:external;

import render_graph;  // clang 不给 partition 单元隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import vkerror;
import :usage;  // isDepthKind（色输入判据）与 RgUsage

// S2c 图外消费者边界声明的**解析层**（债-213；2026-11-25）。
//
// ## 为什么这是一条缝（判据 = 数据流方向，不是文件余量）
//
// 本分区的输入是「图外的声明」——一串 `RgExternalConsumer` / `RgExternalMemoryBarrier` +
// 已经编译好的附件表/名字表；输出是「图内注入请求」——每条声明要读哪个 slot、要不要补一条
// 图像布局转换、内存屏障挂到哪个 pass。它**只读**游标、不写编译图、不发 barrier：真正把
// 请求落成 `RgPassPlan::barriers` / `memoryBarriers` 并推进游标的是 `:impl` 的布局链主循环。
// 失效形态也不同轴：
//   ① 本分区错 = 声明解析错（锚点挑错、把 depth 当色输入、漏查附件存在）→ 编译期错误；
//   ② `:impl` 错 = barrier 计划/游标错 → 运行期布局错。
// 与 `:compute`（compute 申报合法性）/ `:precheck`（图内 pass 申报合法性）同族：都是
// 「只对声明做判断、不碰布局链」的分区。
//
// ## 触发点
//
// 首次把整段算法住进 `:impl` 后实测 516/500 代码行（`tools/checks/main.py --only style`
// 现算），按职责拆出解析层后 `:impl` 只留十余行落盘代码；不压行数、不找空位。

namespace RGL {

/** 统一错误构造：ErrorCode::RenderGraphInvalid + message（与 :impl / :compute 同口径）。 */
Error rgExternalError(std::string message) {
	return Error{ErrorCode::RenderGraphInvalid, std::move(message)};
}

/**
 * 锚点 pass 的首个 **sampleRead 色输入**（`readAnchorColorInput` / 空 attachment 的解析落点）。
 * depth / depthOffscreen 与 buffer 不算色（复用 `:usage` 的 `isDepthKind` 与附件 kind 判据）——
 * 把 depth 当"色输入"会让外部消费者误吃深度图当场景色。
 */
std::optional<std::string> anchorColorInput(const RgPassDesc& anchor,
	const CompiledRenderGraph& graph,
	const std::map<std::string, RgAttachmentSlot>& nameToSlot) {
	for (const auto& a : anchor.inputs) {
		if (a.usage != RgUsage::sampleRead)
			continue;
		const auto it = nameToSlot.find(a.attachment);
		if (it == nameToSlot.end())
			continue;
		const auto kind = graph.attachments[it->second].kind;
		if (kind == RgAttachmentKind::buffer || kind == RgAttachmentKind::accelerationStructure
			|| kind == RgAttachmentKind::externalImage || isDepthKind(kind))
			continue;
		return a.attachment;
	}
	return std::nullopt;
}

/** 把"空 attachment"解析成锚点色输入，解析不到就报一条点名 consumer + anchor 的错。 */
std::expected<std::string, Error> resolvedName(const std::optional<std::string>& color,
	const RgExternalConsumer& consumer, const RgPassDesc& anchor, std::string_view why) {
	if (!color)
		return std::unexpected(rgExternalError(fmt::format(
			"render_graph: external consumer '{}' anchor {} (state '{}') has no sampleRead color "
			"input (depth / buffer do not count) — {}", consumer.name, kindName(anchor.kind),
			anchor.state, why)));
	return *color;
}

/** 一条外部读的**注入请求**（纯数据；barrier 与游标推进由 `:impl` 落盘）。 */
export struct RgExternalReadRequest {
	std::string attachment;                   ///< 解析后的附件名（报错归因 + planBarrier 载体）
	RgAttachmentSlot slot = kRgNoAttachment;  ///< 附件下标
	bool needsBarrier = false;                ///< true = 锚点前不是 sampleRead，需图像布局转换
};

/**
 * 把消费者的读声明解析成对图内 slot 的注入请求：显式附件名必须存在；空名 /
 * `readAnchorColorInput` 解析锚点 pass 的首个 sampleRead 色输入（depth / buffer / AS /
 * externalImage 不算）；
 * 读前置与本帧写入对账（跨帧历史按 `RgAttachmentDesc::history` 的既有规则豁免）。
 * 🔴 **只读**：不推进游标、不写图——同一 slot 被两条声明读到时两条请求各自成立，
 * 幂等由 `:impl` 依 `needsBarrier` 落盘时保证。
 * @param consumer 一条消费者声明
 * @param anchor 命中的锚点 pass 声明
 * @param graph 已编译图（附件表 / aspect / history）
 * @param nameToSlot 附件名 → slot 表
 * @param lastUse 查 slot 帧内上次 usage 的读函数（由 `:impl` 直接读自己的游标，不复制）
 * @param everWritten 查 slot 本帧是否有写的读函数（同上）
 * @return 注入请求表（按声明序）；失败带定位 Error（点名 consumer + attachment）
 *
 * @note 🔴 游标以**两个读函数**透传而不是 span<派生游标>：派生→基的指针数组不能按基大小
 * 做指针算术（sizeof 不同 ⟹ 读错 slot，实测踩中），复制一份又会让"声明层看到的"与
 * "主循环推进的"变成两份状态。函数既零拷贝又与主循环同源。
 */
export std::expected<std::vector<RgExternalReadRequest>, Error> planExternalReads(
	const RgExternalConsumer& consumer, const RgPassDesc& anchor,
	const CompiledRenderGraph& graph,
	const std::map<std::string, RgAttachmentSlot>& nameToSlot,
	std::function<std::optional<RgUsage>(RgAttachmentSlot)> lastUse,
	std::function<bool(RgAttachmentSlot)> everWritten) {
	std::vector<RgExternalReadRequest> requests;
	const auto push = [&](const std::string& name) -> std::expected<void, Error> {
		const auto it = nameToSlot.find(name);
		if (it == nameToSlot.end())
			return std::unexpected(rgExternalError(fmt::format(
				"render_graph: external consumer '{}' references unknown attachment '{}'",
				consumer.name, name)));
		const auto slot = it->second;
		const auto& compiled = graph.attachments[slot];
		// 🔴 plan-only 红线：图外消费者只能声明**图属图像**读。buffer / AS 的 barrier 由归属模块经
		// `offgraph_sync` 发，图一行都不代发；externalImage 同理（它的布局与 barrier 也归模块，
		// 图连 oldLayout 都没追踪过）——不在这里挡住的话，sampleRead 的固定 layout (SRO) 会让一张
		// 非图属图混进 image barrier 计划，正是 §7.10 点名的静默错。
		if (compiled.kind == RgAttachmentKind::buffer
			|| compiled.kind == RgAttachmentKind::accelerationStructure
			|| compiled.kind == RgAttachmentKind::externalImage)
			return std::unexpected(rgExternalError(fmt::format(
				"render_graph: external consumer '{}' cannot read {} attachment '{}' "
				"(image layout only; buffer/AS/externalImage barriers belong to the owning module)",
				consumer.name, kindName(compiled.kind), name)));
		const bool alreadySro = lastUse(slot) == RgUsage::sampleRead;
		if (!alreadySro && !everWritten(slot) && !compiled.history)
			return std::unexpected(rgExternalError(fmt::format(
				"render_graph: external consumer '{}' reads '{}' before any write in the frame",
				consumer.name, name)));
		requests.push_back(
			RgExternalReadRequest{.attachment = name, .slot = slot, .needsBarrier = !alreadySro});
		return {};
	};
	for (const auto& read : consumer.reads) {
		if (!read.attachment.empty()) {
			if (auto r = push(read.attachment); !r)
				return std::unexpected(std::move(r).error());
			continue;
		}
		auto name = resolvedName(anchorColorInput(anchor, graph, nameToSlot), consumer, anchor,
			"empty read.attachment");
		if (!name)
			return std::unexpected(std::move(name).error());
		if (auto r = push(*name); !r)
			return std::unexpected(std::move(r).error());
	}
	if (consumer.readAnchorColorInput) {
		auto name = resolvedName(anchorColorInput(anchor, graph, nameToSlot), consumer, anchor,
			"readAnchorColorInput");
		if (!name)
			return std::unexpected(std::move(name).error());
		if (auto r = push(*name); !r)
			return std::unexpected(std::move(r).error());
	}
	return requests;
}

/**
 * 单条声明的**形状**校验：名字非空、`anchorState` 非空、至少一项读、usage 只准 `sampleRead`。
 * @param consumer 一条消费者声明
 * @return 失败带 Error
 */
std::expected<void, Error> validateConsumerShape(const RgExternalConsumer& consumer) {
	if (consumer.name.empty())
		return std::unexpected(rgExternalError("render_graph: external consumer has empty name"));
	if (consumer.anchorState.empty())
		return std::unexpected(rgExternalError(fmt::format(
			"render_graph: external consumer '{}' has empty anchorState", consumer.name)));
	if (consumer.reads.empty() && !consumer.readAnchorColorInput)
		return std::unexpected(rgExternalError(fmt::format(
			"render_graph: external consumer '{}' declares no reads", consumer.name)));
	for (const auto& read : consumer.reads)
		if (read.usage != RgUsage::sampleRead)
			return std::unexpected(rgExternalError(fmt::format(
				"render_graph: external consumer '{}' read '{}' usage must be sampleRead",
				consumer.name, read.attachment)));
	return {};
}

/**
 * 锚点解析：`kind == anchorKind && state == anchorState` 必须**恰好命中一个** pass。
 * 0 个或多个都是编译期错误，不静默挑一个（与 `OffGraphSchedule::build` 的锚点口径一致）。
 * @param desc 渲染意图声明
 * @param consumer 一条消费者声明
 * @return 命中的 pass 下标；失败带 Error（点名 consumer + anchor）
 */
std::expected<uint32_t, Error> resolveExternalAnchor(const RgGraphDesc& desc,
	const RgExternalConsumer& consumer) {
	uint32_t hits = 0;
	uint32_t anchorIdx = 0;
	for (uint32_t i = 0; i < desc.passes.size(); ++i) {
		const auto& pass = desc.passes[i];
		if (pass.kind == consumer.anchorKind && pass.state == consumer.anchorState) {
			anchorIdx = i;
			++hits;
		}
	}
	if (hits != 1)
		return std::unexpected(rgExternalError(fmt::format(
			"render_graph: external consumer '{}' anchor {} (state '{}') matched {} passes "
			"(need exactly one)", consumer.name, kindName(consumer.anchorKind),
			consumer.anchorState, hits)));
	return anchorIdx;
}

/**
 * 一次校验全部消费者声明：逐条查形状与名字唯一性，再解析锚点。
 * 🔴 名字唯一性**跨声明**查，所以形状校验与锚点解析拆成两个 helper 后仍在这里按序调用。
 * @param desc 渲染意图声明
 * @param consumers 图外消费者声明
 * @return 与声明同序的锚点 pass 下标；失败带定位 Error（点名 consumer + anchor）
 */
export std::expected<std::vector<uint32_t>, Error> validateExternalConsumers(
	const RgGraphDesc& desc, std::span<const RgExternalConsumer> consumers) {
	std::vector<uint32_t> anchors;
	anchors.reserve(consumers.size());
	std::vector<std::string> names;
	for (const auto& consumer : consumers) {
		if (auto r = validateConsumerShape(consumer); !r)
			return std::unexpected(std::move(r).error());
		if (std::ranges::find(names, consumer.name) != names.end())
			return std::unexpected(rgExternalError(fmt::format(
				"render_graph: duplicate external consumer name '{}'", consumer.name)));
		names.push_back(consumer.name);
		auto anchor = resolveExternalAnchor(desc, consumer);
		if (!anchor)
			return std::unexpected(std::move(anchor).error());
		anchors.push_back(*anchor);
	}
	return anchors;
}

/**
 * 单条 `beforePass` 锚点解析：名字必须**恰好命中一个** pass（0 个或多个都是编译期错误，
 * 不静默挑一个，与 `resolveExternalAnchor` 的 `(kind,state)` 口径一致）。
 *
 * 内存屏障与 buffer 屏障共用本函数（P3b-BUF 起）：「锚点唯一」只有一条判据，两族各写一份
 * 迟早漂出「一族允许多命中」的形态。`what` / `reason` 只进错误消息做归因。
 * @param desc 渲染意图声明
 * @param beforePass 锚点 pass 名
 * @param what 声明种类（报错用，如 "external memory barrier"）
 * @param reason 归因名（plan.reason；报错用）
 * @return 命中的 pass 下标；失败带定位 Error
 */
std::expected<uint32_t, Error> resolveBeforePassAnchor(const RgGraphDesc& desc,
	std::string_view beforePass, std::string_view what, std::string_view reason) {
	if (beforePass.empty())
		return std::unexpected(rgExternalError(fmt::format(
			"render_graph: {} has empty beforePass (reason '{}')", what, reason)));
	uint32_t hits = 0;
	uint32_t anchorIdx = 0;
	for (uint32_t i = 0; i < desc.passes.size(); ++i) {
		if (desc.passes[i].name == beforePass) {
			anchorIdx = i;
			++hits;
		}
	}
	if (hits != 1)
		return std::unexpected(rgExternalError(fmt::format(
			"render_graph: {} (reason '{}') anchor pass '{}' matched {} passes "
			"(need exactly one)", what, reason, beforePass, hits)));
	return anchorIdx;
}

/**
 * 一次校验全部外部内存屏障声明并解析锚点。
 *
 * 与图像消费者不同，这里没有附件/布局要解析：屏障是纯掩码计划，执行器只读它发射。
 * @param desc 渲染意图声明
 * @param barriers 外部内存屏障声明
 * @return 与声明同序的锚点 pass 下标；失败带定位 Error（点名 beforePass 与命中数）
 */
export std::expected<std::vector<uint32_t>, Error> validateExternalMemoryBarriers(
	const RgGraphDesc& desc, std::span<const RgExternalMemoryBarrier> barriers) {
	std::vector<uint32_t> anchors;
	anchors.reserve(barriers.size());
	for (const auto& barrier : barriers) {
		auto anchor = resolveBeforePassAnchor(desc, barrier.beforePass,
			"external memory barrier", barrier.plan.reason);
		if (!anchor)
			return std::unexpected(std::move(anchor).error());
		anchors.push_back(*anchor);
	}
	return anchors;
}

/**
 * 一次校验全部外部 buffer 屏障声明并解析锚点（锚点判据 = 上一条同一个
 * `resolveBeforePassAnchor`；额外只查 buffer 名非空）。
 * @param desc 渲染意图声明
 * @param barriers 外部 buffer 屏障声明
 * @return 与声明同序的锚点 pass 下标；失败带定位 Error
 */
export std::expected<std::vector<uint32_t>, Error> validateExternalBufferBarriers(
	const RgGraphDesc& desc, std::span<const RgExternalBufferBarrier> barriers) {
	std::vector<uint32_t> anchors;
	anchors.reserve(barriers.size());
	for (const auto& barrier : barriers) {
		if (barrier.plan.buffer.empty())
			return std::unexpected(rgExternalError(fmt::format(
				"render_graph: external buffer barrier has empty buffer name (beforePass "
				"'{}', reason '{}')", barrier.beforePass, barrier.plan.reason)));
		auto anchor = resolveBeforePassAnchor(desc, barrier.beforePass,
			"external buffer barrier", barrier.plan.reason);
		if (!anchor)
			return std::unexpected(std::move(anchor).error());
		anchors.push_back(*anchor);
	}
	return anchors;
}

/** 三族外部声明的锚点表（与各自声明同序）：consumers = 图像消费者，memoryBarriers =
 *  内存屏障，bufferBarriers = buffer 屏障。 */
export struct RgExternalAnchorTables {
	std::vector<uint32_t> consumers;
	std::vector<uint32_t> memoryBarriers;
	std::vector<uint32_t> bufferBarriers;
};

/**
 * 一次校验三族外部声明并解析锚点（S2c 图像消费者 / P3b 内存屏障 / P3b-BUF buffer 屏障）。
 *
 * 三族共用同一条锚点口径（恰好命中一个 pass），但载体不同：图像消费者按
 * `(anchorKind, anchorState)` 命中，后两族按 `beforePass` 名字命中（同一个
 * `resolveBeforePassAnchor`）。收在一个函数里的理由 = `compileRenderGraph` 的认知复杂度
 * 红线（逐族展开 = 一层 `if` 嵌套各一次）；语义一条没挪。
 * @param desc 渲染意图声明
 * @param consumers 外部图像消费者声明
 * @param memoryBarriers 外部内存屏障声明
 * @param bufferBarriers 外部 buffer 屏障声明
 * @return 同序锚点表；失败带定位 Error
 */
export std::expected<RgExternalAnchorTables, Error> resolveExternalAnchors(
	const RgGraphDesc& desc, std::span<const RgExternalConsumer> consumers,
	std::span<const RgExternalMemoryBarrier> memoryBarriers,
	std::span<const RgExternalBufferBarrier> bufferBarriers) {
	RgExternalAnchorTables anchors;
	if (!consumers.empty()) {
		auto resolved = validateExternalConsumers(desc, consumers);
		if (!resolved)
			return std::unexpected(std::move(resolved).error());
		anchors.consumers = std::move(*resolved);
	}
	if (!memoryBarriers.empty()) {
		auto resolved = validateExternalMemoryBarriers(desc, memoryBarriers);
		if (!resolved)
			return std::unexpected(std::move(resolved).error());
		anchors.memoryBarriers = std::move(*resolved);
	}
	if (!bufferBarriers.empty()) {
		auto resolved = validateExternalBufferBarriers(desc, bufferBarriers);
		if (!resolved)
			return std::unexpected(std::move(resolved).error());
		anchors.bufferBarriers = std::move(*resolved);
	}
	return anchors;
}

/**
 * 图外内存屏障落盘：锚点已在编译前解析成 pass 下标（`validateExternalMemoryBarriers`），
 * 这里按同序把 plan 追加进对应 pass 的 `memoryBarriers`。
 *
 * 🔴 由 `compileRenderGraph` 在 pass 循环**之后**调用，不塞进 `compileOnePass`：内存屏障不
 * 参与布局链 / 游标 / 读前置任何一步（纯执行序，没有资源名），编译产物与 `desc.passes` 又是
 * 1:1 保序 ⟹ 注入不需要 pass 级上下文。塞进主循环只会给那条已承载布局推导的函数多一个无关参数。
 * @param graph 编译产物（passes 已填满）
 * @param barriers 外部内存屏障声明
 * @param anchors 与 barriers 同序的锚点 pass 下标
 */
export void injectExternalMemoryBarriers(CompiledRenderGraph& graph,
	std::span<const RgExternalMemoryBarrier> barriers, std::span<const uint32_t> anchors) {
	for (size_t i = 0; i < barriers.size(); ++i)
		graph.passes[anchors[i]].memoryBarriers.push_back(barriers[i].plan);
}

/**
 * 图外 buffer 屏障落盘：锚点已在编译前解析成 pass 下标（`validateExternalBufferBarriers`），
 * 这里按同序把 plan 追加进对应 pass 的 `bufferBarriers`。
 *
 * 与 `injectExternalMemoryBarriers` 同一条落盘时机（pass 循环之后）与同一条理由：buffer
 * 屏障不参与布局链 / 游标，编译产物与 `desc.passes` 1:1 保序 ⟹ 注入不需要 pass 级上下文。
 * @param graph 编译产物（passes 已填满）
 * @param barriers 外部 buffer 屏障声明
 * @param anchors 与 barriers 同序的锚点 pass 下标
 */
export void injectExternalBufferBarriers(CompiledRenderGraph& graph,
	std::span<const RgExternalBufferBarrier> barriers, std::span<const uint32_t> anchors) {
	for (size_t i = 0; i < barriers.size(); ++i)
		graph.passes[anchors[i]].bufferBarriers.push_back(barriers[i].plan);
}

}  // namespace RGL
