module;
#include <fmt/format.h>
export module render_graph:compute;

import render_graph;  // clang 不给 partition 单元隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import vkerror;
import :usage;  // 兄弟分区（usage 角色判据的同族；本分区不重查 usageInfo，只做 pass 级预检）

// compute pass 的**图侧预检 + storage 三方匹配**（渲染图 compute pass 档第一刀，
// docs/rtgi_plan.md §3.2 第 2/3 条）。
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
// 本分区的 `validateUsageKindMatch` 问「这条 **usage×附件 kind×pass kind** 的组合合不
// 合法」——它需要 pass 上下文，天然住 pass 引用校验这一侧。

namespace RGL {

namespace {

/** 统一错误构造：ErrorCode::RenderGraphInvalid + message（与 :impl 的 rgError 同口径）。 */
Error rgComputeError(std::string message) {
	return Error{ErrorCode::RenderGraphInvalid, std::move(message)};
}

/**
 * 档位单一读点：直接读申报的显式档位（S4b-3a 判据退化修复），不再从 sizeFrom/groups 反推。
 * 🔴 反推会让「旧档忘了写 sizeFrom」静默变成 bodyOwned（groups 全 0 ⟹ 执行器传
 * groups={0,0,0}，旧节点体仍按原逻辑 dispatch 0 组 = 静默不画）。
 */
RgComputeDispatch dispatchMode(const RgComputeDesc& compute) {
	return compute.dispatch;
}

/** groups 三轴形状：只用于字段-档位匹配，不猜"哪个轴可省"。 */
struct GroupAxisShape {
	bool allZero;
	bool allNonZero;
};

/** groups 三轴 → {全 0, 全 >0}：字段-档位匹配的唯一计数落点（不猜哪轴可省）。 */
GroupAxisShape groupAxisShape(const RgComputeDesc& compute) {
	const bool z0 = compute.groups[0] == 0u;
	const bool z1 = compute.groups[1] == 0u;
	const bool z2 = compute.groups[2] == 0u;
	return {z0 && z1 && z2, !z0 && !z1 && !z2};
}

/** imageExtent 档字段匹配：groups 全 0 + sizeFrom 必填（后者消息逐字不变，是阳性锚点）。 */
std::expected<void, Error> checkImageExtentFields(const RgPassDesc& pass, GroupAxisShape shape) {
	if (!shape.allZero)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: compute pass '{}' dispatch=imageExtent requires compute.groups all 0 "
			"(got explicit groups — set dispatch=explicitGroups instead)", pass.name)));
	if (pass.compute.sizeFrom.empty())
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: compute pass '{}' needs compute.size_from (the storageImageWrite output "
			"whose extent drives dispatch — the graph never guesses a dispatch size)", pass.name)));
	return {};
}

/** explicitGroups 档字段匹配：保留 S4b-2 的混用 / sizeFrom 两条消息逐字不变。 */
std::expected<void, Error> checkExplicitGroupsFields(const RgPassDesc& pass, GroupAxisShape shape) {
	if (shape.allZero)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: compute pass '{}' dispatch=explicitGroups requires compute.groups all >0 "
			"(got all 0 — set dispatch=imageExtent or bodyOwned instead)", pass.name)));
	if (!shape.allNonZero)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: compute pass '{}' compute.groups must be all 0 or all >0 (partial "
			"axes mix compile-time groups with sizeFrom-driven dispatch)", pass.name)));
	if (!pass.compute.sizeFrom.empty())
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: compute pass '{}' declares explicit compute.groups but also sets "
			"size_from '{}' (two dispatch sources cannot be mixed; explicit groups require "
			"sizeFrom empty)", pass.name, pass.compute.sizeFrom)));
	return {};
}

/** bodyOwned 档字段匹配：groups 全 0 + sizeFrom 必须空（图不存组数也不存尺寸来源）。 */
std::expected<void, Error> checkBodyOwnedFields(const RgPassDesc& pass, GroupAxisShape shape) {
	if (!shape.allZero)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: compute pass '{}' dispatch=bodyOwned requires compute.groups all 0 "
			"(got explicit groups — set dispatch=explicitGroups instead)", pass.name)));
	if (!pass.compute.sizeFrom.empty())
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: compute pass '{}' dispatch=bodyOwned requires size_from empty (got '{}' "
			"— dispatch extent comes from the node body, not an image attachment)", pass.name,
			pass.compute.sizeFrom)));
	return {};
}

/**
 * compute pass 申报块本体形状预检：state 必填（= ComputeEntry 名）、drawSource **必须为空**
 * （compute 不消费绘制段）、workgroup 三维 ≥1（三档都查，schema 一致性），然后按显式档位
 * 分派到逐档字段匹配——档位与字段不匹配一律拒，消息点名档位与字段（不再靠反推）。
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
	const auto shape = groupAxisShape(pass.compute);
	switch (dispatchMode(pass.compute)) {
	case RgComputeDispatch::imageExtent:
		return checkImageExtentFields(pass, shape);
	case RgComputeDispatch::explicitGroups:
		return checkExplicitGroupsFields(pass, shape);
	case RgComputeDispatch::bodyOwned:
		return checkBodyOwnedFields(pass, shape);
	}
	return {};  // 不可达（穷尽），消 -Wreturn-type
}

/**
 * 扫一遍 compute pass 的输出：累加总条数 / 图像写条数 / sizeFrom 是否命中图像写，
 * 并在第一条非 storageWrite / storageImageWrite 处拒（消息逐字不变，三档共用）。
 * 拆的判据 = 职责边界：本 helper 只做「逐条输出的 usage 白名单 + 计数」这一件事，
 * 档位判据与「旧档必须写图像」留在调用方；触发点 = S4b-3a 加档后本函数认知复杂度 16>15。
 * @param pass 待预检的 pass 声明
 * @param sizeFromHitsImageWrite [out] sizeFrom 是否命中本 pass 的一条 storageImageWrite
 * @return {输出条数, 图像写条数}；非法 usage 带定位 Error
 */
std::expected<std::pair<uint32_t, uint32_t>, Error> scanComputeOutputs(const RgPassDesc& pass,
	bool& sizeFromHitsImageWrite) {
	uint32_t imageWrites = 0;
	uint32_t outputs = 0;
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
	return std::pair<uint32_t, uint32_t>{outputs, imageWrites};
}

/**
 * 显式档 / bodyOwned 的「至少一条输出」判据：显式档消息逐字不变，bodyOwned 只换归因词。
 * @param pass    待预检的 pass 声明
 * @param mode    显式档或 bodyOwned
 * @param outputs 输出条数
 * @return 至少一条 = 放行；零条 = 带定位 Error
 */
std::expected<void, Error> checkComputeHasOutput(const RgPassDesc& pass, RgComputeDispatch mode,
	uint32_t outputs) {
	if (outputs != 0u)
		return {};
	const char* why = mode == RgComputeDispatch::bodyOwned
		? "is bodyOwned (no size_from and no groups)"
		: "declares explicit compute.groups";
	return std::unexpected(rgComputeError(fmt::format(
		"render_graph: compute pass '{}' {} but has no output (at least one storageWrite or "
		"storageImageWrite required)", pass.name, why)));
}

/**
 * compute pass 输出侧预检：只准 storageImageWrite / storageWrite（buffer 写）——三档相同。
 * imageExtent 档：至少一张 storageImageWrite + sizeFrom 命中本 pass 的图像写（指向输入 /
 * 指向别人的附件都在这里拒），两条消息逐字不变。
 * explicitGroups / bodyOwned 档：不要求图像（buffer-only 合法），但至少一条输出；sizeFrom
 * 为空已由逐档字段匹配保证。
 * @param pass 待预检的 pass 声明
 * @return 失败带定位 Error（消息点名 pass、非法附件名与期望的 usage）
 */
std::expected<void, Error> precheckComputeOutputs(const RgPassDesc& pass) {
	bool sizeFromHitsImageWrite = false;
	auto counted = scanComputeOutputs(pass, sizeFromHitsImageWrite);
	if (!counted)
		return std::unexpected(std::move(counted).error());
	const auto [outputs, imageWrites] = *counted;
	const auto mode = dispatchMode(pass.compute);
	if (mode == RgComputeDispatch::explicitGroups || mode == RgComputeDispatch::bodyOwned)
		return checkComputeHasOutput(pass, mode, outputs);
	// imageExtent 档：两条消息逐字不变（tests/test_compute_pass.cppm 的组 3①②钉着它们）。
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
 * compute pass 输入侧预检：只准 sampleRead / storageRead / storageImageRead / asRead。
 * `asRead` 的 kind 约束（只准 AS 附件、只在 compute）不在这里判——那是
 * `validateUsageKindMatch` 的三方匹配（本函数只管"这档 pass 允许出现哪些 usage"）。
 * @param pass 待预检的 pass 声明
 * @return 失败带定位 Error（首个非法输入，消息点名附件与期望的 usage 集合）
 */
std::expected<void, Error> precheckComputeInputs(const RgPassDesc& pass) {
	for (const auto& a : pass.inputs)
		if (a.usage != RgUsage::sampleRead && a.usage != RgUsage::storageRead
		    && a.usage != RgUsage::storageImageRead && a.usage != RgUsage::asRead)
			return std::unexpected(rgComputeError(fmt::format(
				"render_graph: compute pass '{}' input '{}' must be sampleRead, storageRead, "
				"storageImageRead or asRead", pass.name, a.attachment)));
	return {};
}

}  // namespace

/**
 * compute pass 预检（precheckPass 按 kind 分派到本函数）：申报块形状 → 输出侧 → 输入侧。
 * 三道预检各配单测（tests/test_compute_pass.cppm 的拒绝面组）；前两道按显式档位
 * imageExtent / explicitGroups / bodyOwned 分（S4b-3a），输入侧三档相同。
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
 * **AS 半边**的三方匹配（§P3a1；规则 1-3 按判错优先级排列）：
 *  1. `asBuildWrite` / `asCopyWrite` 出现在 **pass** 里 → 拒（任何 kind、任何 pass）。本路线
 *     没有图内 AS build / copy pass：AS 的构建/refit 与 previous ring 拷贝都是图外工作项
 *     （`RgOffGraphWorkDecl::writes`）。
 *  2. `asRead` / `asBuildWrite` / `asCopyWrite` 引用**非 AS** 附件 → 拒（与 buffer 的 storage
 *     规则对称：image/buffer 没有加速结构语义）。
 *  3. AS 附件被**非 `asRead`** 档引用 → 拒（AS 在图内只能被读；写只走图外声明）。
 * 「asRead 只准 compute」不在这里判：本函数只被 `validatePassRef` 调，而它前面已经跑过
 * pass 级预检——`precheckComputeInputs` 是唯一把 asRead 放进输入白名单的地方（其余 pass 形态
 * 的输入白名单都不含它），所以非 compute 的 asRead 在预检就被拒。在这里再写一条会是一条
 * **永远打不响**的守卫（判据无法让它红 = 摆设），故不写。
 * 规则 2 排在 1 后面：`asBuildWrite` 无论挂在哪都先报"只能在图外声明"这条更可归因的消息。
 * @param pass     引用所在 pass（kind 与错误消息用）
 * @param a        单条附件引用
 * @param compiled 已解析的编译附件记录（kind 判据来源）
 * @return 空值 = 放行；否则首个违例的 Error
 */
std::expected<void, Error> validateAsUsageMatch(const RgPassDesc& pass, const RgPassAttachment& a,
	const RgCompiledAttachment& compiled) {
	const bool asUsage = a.usage == RgUsage::asRead || a.usage == RgUsage::asBuildWrite
		|| a.usage == RgUsage::asCopyWrite;
	const bool asAttachment = compiled.kind == RgAttachmentKind::accelerationStructure;
	// 1. AS 构建 / 拷贝写只属于图外工作项声明，不属于 pass。
	if (a.usage == RgUsage::asBuildWrite || a.usage == RgUsage::asCopyWrite)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: pass '{}' declares {} on '{}' — AS build/refit/copy is off-graph "
			"work (declare it in RgOffGraphWorkDecl::writes; there is no in-graph AS build or "
			"copy pass)", pass.name, rgUsageName(a.usage), a.attachment)));
	// 2. AS 专用 usage 只能落在 AS 附件上。
	if (asUsage && !asAttachment)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: pass '{}' uses AS usage on non-AS attachment '{}' (only "
			"accelerationStructure attachments accept asRead)",
			pass.name, a.attachment)));
	// 3. AS 附件在图内只准被 asRead 引用（color/depth/transfer/storage* 全拒）。
	if (asAttachment && a.usage != RgUsage::asRead)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: pass '{}' references AS attachment '{}' with usage '{}' (an AS is "
			"read in-graph with asRead only; builds are off-graph work)",
			pass.name, a.attachment, rgUsageName(a.usage))));
	return {};
}

/**
 * externalImage 的引用档（规则 9a/9b/9，从 `validateStorageUsageMatch` 拆出的第二半）。
 *
 * 拆的判据 = 职责边界：这三条只回答「模块自有的图能被谁、以什么角色引用」，与 buffer/image
 * 的 storage 双向匹配（规则 5-8）不同轴；混在一起时认知复杂度实测 17>15。
 *
 *  9a. depthWrite 只准由 graphics 节点体**声明**（节点体自己开合 render pass 并写深度附件）；
 *  9b. 反过来，graphics 的 depthWrite 只对模块自有图有意义（图属深度条目没人消费）；
 *  9.  其余引用只收 sampleRead / storageImageRead / storageImageWrite。
 * @param pass     引用所在 pass（kind 与错误消息用）
 * @param a        单条附件引用
 * @param compiled 已解析的编译附件记录（kind 判据来源）
 * @return 空值 = 放行；否则首个违例的 Error
 */
std::expected<void, Error> validateExternalImageUsage(const RgPassDesc& pass,
	const RgPassAttachment& a, const RgCompiledAttachment& compiled) {
	const bool external = compiled.kind == RgAttachmentKind::externalImage;
	const bool depthWrite = a.usage == RgUsage::depthWrite;
	if (external && depthWrite && pass.kind != RgPassKind::graphics)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: pass '{}' declares depthWrite on module-owned external image '{}' "
			"(only a graphics pass may declare it: its node body owns the render pass)",
			pass.name, a.attachment)));
	if (!external && depthWrite && pass.kind == RgPassKind::graphics)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: graphics pass '{}' declares depthWrite on '{}' (only module-owned "
			"external images accept a declarative depthWrite from a graphics pass)",
			pass.name, a.attachment)));
	if (external && !depthWrite && a.usage != RgUsage::sampleRead
		&& a.usage != RgUsage::storageImageRead && a.usage != RgUsage::storageImageWrite)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: pass '{}' references external image '{}' with usage '{}' (a "
			"module-owned image accepts sampleRead/storageImageRead/storageImageWrite only — "
			"its layout and barriers belong to the owning module)",
			pass.name, a.attachment, rgUsageName(a.usage))));
	return {};
}

/**
 * **storage 半边**的三方匹配（批次 B2-3 双向规则 + compute pass 档第一刀 + externalImage
 * 的引用档，规则 5-9）：
 *  5.（原有，消息逐字节不变）buffer 档 storage 用法引用**非 buffer** 附件 → 拒。image 的同步
 *     语义是布局，写成 storage = 声明"我不转布局" = 静默漏同步（syncval 实测盲区）。
 *  6.（原有）storageImage 两档引用 **buffer** 附件 → 拒。消息与规则 5 可区分（"buffer 用错"：
 *     buffer 没有布局，storageImage 档承诺的就是转布局）。
 *  7.（原有）storageImage 两档出现在**非 compute** pass → 拒（"非 compute 用错"：图形 pass 的
 *     写就是 colorWrite/depthWrite，绕到 storageImage 写 = 声明一个不 beginRendering 的渲染写）。
 *  8.（原有，消息逐字节不变）buffer 附件用非 storage 档引用 → 拒。
 *  9.（本刀）**externalImage** 只收 `sampleRead` / `storageImageRead` / `storageImageWrite`
 *     三档（外加 graphics pass 的 `depthWrite` 声明，规则 9a）：它的布局与 barrier 归模块，
 *     colorWrite/depthWrite/transfer 两档/storage（buffer）两档/AS 各档对它都没有可兑现的
 *     语义（图既不为它 beginRendering，也不为它发 barrier）。规则 9 排在 5 之前：
 *     externalImage 用 storage(buffer) 档时，可归因的是"这一档不收这个 usage"，而不是泛泛的
 *     "非 buffer 附件用了 storage"。9a/9b/9 实现在 `validateExternalImageUsage`（拆出去 =
 *     认知复杂度红线，判据一条没挪）。
 * 规则 6 排在 8 前面：buffer + storageImage 同时满足"非 storage 档"，但**可归因**的那条是
 * "buffer 用错了档"，不是泛泛的"非 storage usage"。
 * @param pass     引用所在 pass（kind 与错误消息用）
 * @param a        单条附件引用
 * @param compiled 已解析的编译附件记录（kind 判据来源）
 * @return 空值 = 放行；否则首个违例的 Error
 */
std::expected<void, Error> validateStorageUsageMatch(const RgPassDesc& pass,
	const RgPassAttachment& a, const RgCompiledAttachment& compiled) {
	const bool storageUsage = a.usage == RgUsage::storageRead || a.usage == RgUsage::storageWrite;
	const bool storageImageUsage
		= a.usage == RgUsage::storageImageRead || a.usage == RgUsage::storageImageWrite;
	const bool bufferAttachment = compiled.kind == RgAttachmentKind::buffer;
	// 9a/9b/9：externalImage 的引用档与 graphics depthWrite 的归属（见上方 helper）。
	if (auto r = validateExternalImageUsage(pass, a, compiled); !r)
		return std::unexpected(std::move(r).error());
	if (storageUsage && !bufferAttachment)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: pass '{}' uses storage usage on non-buffer attachment '{}'", pass.name,
			a.attachment)));
	if (storageImageUsage && bufferAttachment)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: pass '{}' uses storage image usage on buffer attachment '{}' (a buffer "
			"has no image layout to transition — reference buffers with storageRead/storageWrite)",
			pass.name, a.attachment)));
	// compute 与 graphics 两档都允许 storageImage*：前者的节点体是 dispatch、后者是完整
	// 渲染录制，两者的共同点是「节点体自己绑描述符」，与 drawMesh/drawLight 由图字段建
	// beginRendering 条目相反。
	if (storageImageUsage && pass.kind != RgPassKind::compute
	    && pass.kind != RgPassKind::graphics)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: pass '{}' uses storage image usage on attachment '{}' but only compute "
			"or graphics passes may declare it (rendering passes write images via "
			"colorWrite/depthWrite)", pass.name, a.attachment)));
	if (bufferAttachment && !storageUsage)
		return std::unexpected(rgComputeError(fmt::format(
			"render_graph: pass '{}' references buffer attachment '{}' with non-storage usage",
			pass.name, a.attachment)));
	return {};
}

/**
 * **usage × 附件 kind × pass kind 的三方匹配**（validatePassRef 的唯一调用点）：先 AS 半边
 * （`validateAsUsageMatch` 规则 1-4），再 storage 半边（`validateStorageUsageMatch` 规则
 * 5-8）。拆成两半的判据 = 职责边界：AS 的资源模型（加速结构、图外构建）与 buffer/image 的
 * 存储模型（布局、阶段掩码）是两类资源，各自的规则只随自己那一类演化。两半共用一个入口是为了
 * 让调用点不出现"只调了一半"的形态。
 * @param pass     引用所在 pass（kind 与错误消息用）
 * @param a        单条附件引用
 * @param compiled 已解析的编译附件记录（kind 判据来源）
 * @return 空值 = 放行；否则首个违例的 Error
 */
export std::expected<void, Error> validateUsageKindMatch(const RgPassDesc& pass,
	const RgPassAttachment& a, const RgCompiledAttachment& compiled) {
	if (auto r = validateAsUsageMatch(pass, a, compiled); !r)
		return std::unexpected(std::move(r).error());
	return validateStorageUsageMatch(pass, a, compiled);
}

}  // namespace RGL
