module;
export module render_graph_compiler:external;
import kdxfmt;

import render_graph_compiler;  // 本模块主接口（编译入口声明；同模块分区须显式 import）
import render_graph;  // clang 不给 partition 单元隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import vkerror;

// 图外声明（外部内存屏障 / 外部 buffer 屏障）的**解析层**。
//
// ## 为什么这是一条缝（判据 = 数据流方向，不是文件余量）
//
// 本分区的输入是「图外的声明」——`RgExternalMemoryBarrier` / `RgExternalBufferBarrier` +
// 已经编译好的附件表/名字表；输出是「锚点 pass 下标」与「把 plan 追加进 pass 计划」。
// 它**只读**、不写编译图、不发 barrier：真正发射的是执行器。失效形态也不同轴：
//   ① 本分区错 = 声明解析错（锚点挑错 / 名字非法）→ 编译期错误；
//   ② `:impl` 错 = barrier 计划/游标错 → 运行期布局错。
// 与 `:compute`（compute 申报合法性）/ `:precheck`（图内 pass 申报合法性）同族：都是
// 「只对声明做判断、不碰布局链」的分区。
//
// ## 阶段 1 退役了什么
//
// 图外图像消费者声明 `RgExternalConsumer` / `RgExternalRead`（唯一用户 `aa.fsr`）已随 FSR
// 纳图（`upscale` pass + 图属 `upscale_out`）删除：图属附件的布局全由图计划发。

namespace Knodax {

/** 统一错误构造：ErrorCode::RenderGraphInvalid + message（与 :impl / :compute 同口径）。 */
Error rgExternalError(std::string message) {
	return Error{ErrorCode::RenderGraphInvalid, std::move(message)};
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

/** 两族外部声明的锚点表（与各自声明同序）：memoryBarriers = 内存屏障，
 *  bufferBarriers = buffer 屏障。 */
export struct RgExternalAnchorTables {
	std::vector<uint32_t> memoryBarriers;
	std::vector<uint32_t> bufferBarriers;
};

/**
 * 一次校验两族外部声明并解析锚点（P3b 内存屏障 / P3b-BUF buffer 屏障）。
 *
 * 两族共用同一条锚点口径（`beforePass` 名字恰好命中一个 pass，同一个
 * `resolveBeforePassAnchor`）。收在一个函数里的理由 = `compileRenderGraph` 的认知复杂度
 * 红线（逐族展开 = 一层 `if` 嵌套各一次）；语义一条没挪。
 * @param desc 渲染意图声明
 * @param memoryBarriers 外部内存屏障声明
 * @param bufferBarriers 外部 buffer 屏障声明
 * @return 同序锚点表；失败带定位 Error
 */
export std::expected<RgExternalAnchorTables, Error> resolveExternalAnchors(
	const RgGraphDesc& desc,
	std::span<const RgExternalMemoryBarrier> memoryBarriers,
	std::span<const RgExternalBufferBarrier> bufferBarriers) {
	RgExternalAnchorTables anchors;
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

}  // namespace Knodax
