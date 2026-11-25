module;
#include <fmt/format.h>
export module render_graph:compute;

import render_graph;  // clang 不给 partition 单元隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import vkerror;
import :usage;  // 兄弟分区（usage 角色判据的同族；本分区不重查 usageInfo，只做 pass 级预检）

// compute pass 的**图侧预检 + storage 三方匹配**（渲染图 compute pass 档第一刀，
// docs/rtgi_realtime_plan.md §3.2 第 2/3 条）。
//
// ## 为什么拆成独立接口分区（而不是继续住 :impl）
//
// 拆的判据 = **职责边界，不是文件余量**：`:impl` 是「布局链推导主循环」（游标/barrier/
// beginRendering 条目/present），本分区是「compute 这一档 pass 的申报合法性」——输入只有
// RgPassDesc / RgPassAttachment + 编译附件表的一条只读记录，不碰游标、不产计划。两者失效
// 形态也不同：主循环错 = 全图 barrier 错；预检漏 = 坏图被放行到执行器深处。症状 = 加
// storageImage 两档后 :impl 实测顶破 500 代码行红线（改前 462，compute 预检 + 三方匹配
// + blitTarget 修正约 +55），而 `render_graph:usage` / `:decorate` / `:rtslot` 三次同款
// 拆分先例都在旁边。
//
// ## 为什么是**接口分区**（`export module`）而不是实现分区
//
// 本分区两个导出项只被兄弟分区 `:impl` 消费，主接口 `render_graph` 不 `export import` 它们
// ⟹ 外部模块 import 不到，公开面一个名字都没多（形态先例逐字 = `render_graph:usage`）。
//
// 🔴 与 `validateAttachmentBufferName`（附件级拒绝面，住 :impl）的分工：那条问「这个**资源**
// 能不能被声明成附件」（与 pass 无关，落点依据 = docs/compute_调研.md §6 D1 第 4 条）；
// 本分区的 `validateStorageUsageMatch` 问「这条 **usage×附件 kind×pass kind** 的组合合不
// 合法」——它需要 pass 上下文，天然住 pass 引用校验这一侧。

namespace RGL {

namespace {

/** 统一错误构造：ErrorCode::RenderGraphInvalid + message（与 :impl 的 rgError 同口径）。 */
Error rgComputeError(std::string message) {
	return Error{ErrorCode::RenderGraphInvalid, std::move(message)};
}

/** dispatch 来源档位（S4b-2）：全 0 = 旧档（sizeFrom 驱动），全 >0 = 显式组数，其余 = 混用。 */
enum class DispatchMode { legacy, explicitGroups, mixed };

/** 三轴归档：只看 groups，不猜"哪个轴可省"——部分 0 必然是两个来源混用。 */
DispatchMode dispatchMode(const RgComputeDesc& compute) {
	const bool z0 = compute.groups[0] == 0u;
	const bool z1 = compute.groups[1] == 0u;
	const bool z2 = compute.groups[2] == 0u;
	if (z0 && z1 && z2)
		return DispatchMode::legacy;
	if (!z0 && !z1 && !z2)
		return DispatchMode::explicitGroups;
	return DispatchMode::mixed;
}

/**
 * compute pass 申报块本体形状预检：state 必填（= ComputeEntry 名）、drawSource **必须为空**
 * （compute 不消费绘制段）、workgroup 三维 ≥1（显式档也查，schema 一致性）、
 * groups 全 0 或全 >0（部分 0 = 混用），旧档 sizeFrom 非空 / 显式档 sizeFrom 为空。
 * @param pass 待预检的 pass 声明
 * @return 失败带定位 Error（消息点名 pass 与违例字段）
 */
std::expected<void, Error> precheckComputeShape(const RgPassDesc& pass) {
	if (pass.state.empty())
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: compute pass '{}' requires non-empty state (the ComputeEntry name "
			"registered in the C++ compute registry)", pass.name)));
	if (!pass.drawSource.empty())
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: compute pass '{}' must not declare draws (a compute pass consumes no "
			"FrameDrawList segment — draws is for drawMesh passes)", pass.name)));
	for (uint32_t axis = 0; axis < 3u; ++axis)
		if (pass.compute.workgroup[axis] == 0u)
			return std::unexpected(rgComputeError(fmt::format(
				"render_graph: compute pass '{}' workgroup axis {} is 0 (dispatch groups would be "
				"undefined; every axis must be >= 1)", pass.name, axis)));
	const auto mode = dispatchMode(pass.compute);
	if (mode == DispatchMode::mixed)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: compute pass '{}' compute.groups must be all 0 or all >0 (partial "
			"axes mix compile-time groups with sizeFrom-driven dispatch)", pass.name)));
	if (mode == DispatchMode::explicitGroups) {
		// 显式档：组数已由编译期给定，sizeFrom 再非空就是两个来源同时说话（执行器只认一个）。
		if (!pass.compute.sizeFrom.empty())
			return std::unexpected(rgComputeError(fmt::format(
				"render_graph: compute pass '{}' declares explicit compute.groups but also sets "
				"size_from '{}' (two dispatch sources cannot be mixed; explicit groups require "
				"sizeFrom empty)", pass.name, pass.compute.sizeFrom)));
	}
	else if (pass.compute.sizeFrom.empty()) {
		// 旧档消息逐字不变（tests/test_compute_pass.cppm 的拒绝面⑧钉着它）。
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: compute pass '{}' needs compute.size_from (the storageImageWrite output "
			"whose extent drives dispatch — the graph never guesses a dispatch size)",
			pass.name)));
	}
	return {};
}

/**
 * compute pass 输出侧预检：只准 storageImageWrite / storageWrite（buffer 写）——两档相同。
 * 旧档（groups 全 0）：至少一张 storageImageWrite + sizeFrom 命中本 pass 的图像写（指向输入 /
 * 指向别人的附件都在这里拒），两条消息逐字不变。
 * 显式档（groups 全 >0）：不要求图像（buffer-only 合法），但至少一条输出；sizeFrom 为空已由
 * precheckComputeShape 保证，这里不再要求它命中任何东西。
 * @param pass 待预检的 pass 声明
 * @return 失败带定位 Error（消息点名 pass、非法附件名与期望的 usage）
 */
std::expected<void, Error> precheckComputeOutputs(const RgPassDesc& pass) {
	uint32_t imageWrites = 0;
	uint32_t outputs = 0;
	bool sizeFromHitsImageWrite = false;
	for (const auto& a : pass.outputs) {
		++outputs;
		if (a.usage == RgUsage::storageImageWrite) {
			++imageWrites;
			if (a.attachment == pass.compute.sizeFrom)
				sizeFromHitsImageWrite = true;
		}
		else if (a.usage != RgUsage::storageWrite)
			return std::unexpected(rgComputeError(fmt::format(
				"render_graph: compute pass '{}' output '{}' must be storageImageWrite or "
				"storageWrite (colorWrite/depthWrite/transfer* belong to rendering passes — a "
				"compute pass never calls beginRendering)", pass.name, a.attachment)));
	}
	if (dispatchMode(pass.compute) == DispatchMode::explicitGroups) {
		if (outputs == 0u)
			return std::unexpected(rgComputeError(fmt::format(
				"render_graph: compute pass '{}' declares explicit compute.groups but has no "
				"output (at least one storageWrite or storageImageWrite required)", pass.name)));
		return {};
	}
	if (imageWrites == 0u)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: compute pass '{}' has no storageImageWrite output (a compute pass in "
			"the graph must write at least one image; buffer-only production is off-graph work)",
			pass.name)));
	if (!sizeFromHitsImageWrite)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: compute pass '{}' size_from '{}' is not one of its storageImageWrite "
			"outputs (dispatch extent must come from an image this very pass writes)", pass.name,
			pass.compute.sizeFrom)));
	return {};
}

/**
 * compute pass 输入侧预检：只准 sampleRead / storageRead / storageImageRead。
 * @param pass 待预检的 pass 声明
 * @return 失败带定位 Error（首个非法输入，消息点名附件与期望的 usage 集合）
 */
std::expected<void, Error> precheckComputeInputs(const RgPassDesc& pass) {
	for (const auto& a : pass.inputs)
		if (a.usage != RgUsage::sampleRead && a.usage != RgUsage::storageRead
		    && a.usage != RgUsage::storageImageRead)
			return std::unexpected(rgComputeError(fmt::format(
				"render_graph: compute pass '{}' input '{}' must be sampleRead, storageRead or "
				"storageImageRead", pass.name, a.attachment)));
	return {};
}

}  // namespace

/**
 * compute pass 预检（precheckPass 按 kind 分派到本函数）：申报块形状 → 输出侧 → 输入侧。
 * 三道预检各配单测（tests/test_compute_pass.cppm 的拒绝面组）；S4b-2 起前两道按
 * dispatchMode 分旧档 / 显式档，输入侧两档相同。
 * @param pass 待预检的 pass 声明（name 非空已由调用方把过）
 * @return 失败带定位 Error（首个违例）
 */
export std::expected<void, Error> precheckComputePass(const RgPassDesc& pass) {
	if (auto r = precheckComputeShape(pass); !r)
		return std::unexpected(std::move(r).error());
	if (auto r = precheckComputeOutputs(pass); !r)
		return std::unexpected(std::move(r).error());
	return precheckComputeInputs(pass);
}

/**
 * **usage × 附件 kind × pass kind 的三方匹配**（validatePassRef 的 storage 半边，批次 B2-3
 * 双向规则 + compute pass 档第一刀的扩展；四条规则按判错优先级排列）：
 *  1.（原有，消息逐字节不变）buffer 档 storage 用法引用**非 buffer** 附件 → 拒。image 的同步
 *     语义是布局，写成 storage = 声明"我不转布局" = 静默漏同步（syncval 实测盲区）。
 *  2.（新增）storageImage 两档引用 **buffer** 附件 → 拒。消息与规则 1 可区分（"buffer 用错"：
 *     buffer 没有布局，storageImage 档承诺的就是转布局）。
 *  3.（新增）storageImage 两档出现在**非 compute** pass → 拒（"非 compute 用错"：图形 pass 的
 *     写就是 colorWrite/depthWrite，绕到 storageImage 写 = 声明一个不 beginRendering 的渲染写）。
 *  4.（原有，消息逐字节不变）buffer 附件用非 storage 档引用 → 拒。
 * 规则 2 排在 4 前面：buffer + storageImage 同时满足"非 storage 档"，但**可归因**的那条是
 * "buffer 用错了档"，不是泛泛的"非 storage usage"。
 * @param pass     引用所在 pass（kind 与错误消息用）
 * @param a        单条附件引用
 * @param compiled 已解析的编译附件记录（kind 判据来源）
 * @return 空值 = 放行（含"非 storage 类 usage，与本规则无关"）；否则首个违例的 Error
 */
export std::expected<void, Error> validateStorageUsageMatch(const RgPassDesc& pass,
	const RgPassAttachment& a, const RgCompiledAttachment& compiled) {
	const bool storageUsage = a.usage == RgUsage::storageRead || a.usage == RgUsage::storageWrite;
	const bool storageImageUsage
		= a.usage == RgUsage::storageImageRead || a.usage == RgUsage::storageImageWrite;
	const bool bufferAttachment = compiled.kind == RgAttachmentKind::buffer;
	if (storageUsage && !bufferAttachment)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: pass '{}' uses storage usage on non-buffer attachment '{}'", pass.name,
			a.attachment)));
	if (storageImageUsage && bufferAttachment)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: pass '{}' uses storage image usage on buffer attachment '{}' (a buffer "
			"has no image layout to transition — reference buffers with storageRead/storageWrite)",
			pass.name, a.attachment)));
	if (storageImageUsage && pass.kind != RgPassKind::compute)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: pass '{}' uses storage image usage on attachment '{}' but only compute "
			"passes may declare it (rendering passes write images via colorWrite/depthWrite)",
			pass.name, a.attachment)));
	if (bufferAttachment && !storageUsage)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: pass '{}' references buffer attachment '{}' with non-storage usage",
			pass.name, a.attachment)));
	return {};
}

}  // namespace RGL
