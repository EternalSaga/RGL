module;
#include <fmt/format.h>
module render_graph_feature_compiler:plans_rtgi;

import render_graph_feature_compiler;  // RgEditOp / RgPlanInput / diffPlans / planRtgiTrace 声明
import :helpers;                       // featureRefusal / hasAttachment（锚点判据走主接口 rgDeferredLightIndex）
import rlstd;
import render_graph;                   // decorateRtgiTracePass（S3a 的形状源，暂时只作副本生成器）
import render_graph_features;          // RgRefusal / RgRefusalCode
import pass_vocabulary;                // kDeferredLightState

// S3a：RTGI trace 的 plan 桥。**职责边界** = 「图 → 图的最小开放编辑集」这一层：
// 本分区不写显式 ops（那是 S3 后期被人手抄 970 行的那份），而是复制 desc → 调旧装饰器 →
// `diffPlans` 逐字段求差。失效形态也和 `:plans` 的简单特性不同轴：那边错 = 某个具体装饰
// 写错形状；这边错 = 桥对旧装饰器的修改表达不出来（必须**拒绝**，绝不返回半份 ops）。
//
// 计划仍是纯函数：入参 desc 一个字节都不动，唯一的写者是 `applyFeaturePlan`。S3b 的 DI plan
// 走同一个桥；gate 蕴含（rtgi.di ⇒ rtgiBake 能力）由 :active 的前置闭包裁决，不在这里重判。

namespace RGL {

namespace {

/** 一条无法表达的修改：统一 invalidEdit，消息点名 pass/附件。 */
RgRefusal unrepresentable(std::string_view what, std::string_view where,
	std::string_view detail) {
	return featureRefusal(RgRefusalCode::invalidEdit, std::string{what}, std::string{where},
		fmt::format("diffPlans：{} '{}' 的修改无法用现有 edit op 表达（{}）", what, where, detail));
}

/**
 * 附件逐字段相等（字段清单 = 主接口 `:model` 的 `visitAttachmentFields`，本分区不再手抄）。
 *
 * 🔴 P1-c 起**开始比 `reserved`**：它是 S4.5 的记账位（只影响「从未被任何 pass 引用」警告与
 *  provenance 标记），但 `appendAttachment` op 发的是**整份** `RgAttachmentDesc` ⟹ 已有附件的
 *  这一格翻转就是图声明变了，而现有 edit op 表达不了它 ⟹ 按本分区的既有纪律**拒绝**
 *  （不新造 op、不静默）。反向用例 = `tests/test_render_graph_feature_rtgi_plan.cppm` 的
 *  「已有附件的 reserved 翻转必须被桥拒绝」。
 * ⚠ 另一处形状判据（`:impl` 的 `sameAttachmentShape`）**刻意跳过**这一格，理由写在那里：
 *  预规划的占位附件与特性 plan 的附件本来就该在这一格不同（那是幂等规则的语义，不是漏比）。
 */
bool sameAttachment(const RgAttachmentDesc& a, const RgAttachmentDesc& b) {
	bool same = true;
	visitAttachmentFields(a, b,
		[&](std::string_view, const auto& x, const auto& y) { same = same && x == y; });
	return same;
}

/** pass 内一条引用逐字段相等（清单 = `visitPassAttachmentFields`；clear 也比：读角色上它是默认值）。 */
bool samePassAttachment(const RgPassAttachment& a, const RgPassAttachment& b) {
	bool same = true;
	visitPassAttachmentFields(a, b,
		[&](std::string_view, const auto& x, const auto& y) { same = same && x == y; });
	return same;
}

/**
 * 除 outputs / inputs 之外的 pass 字段**逐字段**相等：身份三格（name / state / entryState）、
 * 种类、绘制段、viewport、compute 声明块的全部四格（清单 = `visitPassFields`）。
 *
 * 🔴 **漏一格 = 等价基准假绿**（2026-12-08 重复代码审计 T1）：本函数返回「相等」时
 * `diffExistingPass` 直接**不给这条 pass 发任何 op**，桥既不产 ops 也不拒绝 = 把旧装饰器那次
 * 修改读成「等价」。当时桥与测试 helper 各抄一份清单，桥已含 `entryState` /
 * `compute.dispatch` / `compute.groups`（`dispatch` 是执行器的三分支依据 → `render_graph_impl`
 * 的 `plan.computeDispatch`；`groups` 是 explicitGroups 档的组数 → `precheckComputePass` 硬判），
 * 而 `tests/test_render_graph_feature_compiler.cppm` 没跟上 ⟹ 「逐字段等价」对这三格是绿的假绿。
 * P1-c 把清单收进 `:model` 之后，本函数与编辑器摘要、两份测试 helper 吃**同一个定义**。
 * 反向用例 = `tests/test_render_graph_feature_rtgi_plan.cppm` 的「改既有 compute pass 的
 * dispatch 档必须被桥拒绝」那两条（删掉访问器里任一格，它必红）。
 */
bool samePassStatic(const RgPassDesc& a, const RgPassDesc& b) {
	bool same = true;
	visitPassFields(a, b,
		[&](std::string_view, const auto& x, const auto& y) { same = same && x == y; });
	return same;
}

/** 同名附件出现次数（用次数差判「新增 / 删除」，不靠名字 instance）。 */
size_t attachmentCount(const RgGraphDesc& desc, std::string_view name) {
	return static_cast<size_t>(std::ranges::count_if(desc.attachments,
		[&](const RgAttachmentDesc& a) { return a.name == name; }));
}

/** pass 名在同一张图里是否唯一（重名时按名定位会静默指错，先拒）。 */
bool uniquePassNames(const RgGraphDesc& desc) {
	for (const auto& pass : desc.passes)
		if (std::ranges::count_if(desc.passes, [&](const RgPassDesc& p) {
				return p.name == pass.name;
			}) != 1)
			return false;
	return true;
}

/** new pass 的前插锚点 = after 里下一个**幸存** pass；没有 = 图末追加。 */
std::string insertionAnchor(const RgGraphDesc& before, const RgGraphDesc& after, size_t idx) {
	for (size_t j = idx + 1; j < after.passes.size(); ++j)
		if (hasPass(before, after.passes[j].name))
			return after.passes[j].name;
	return {};
}

/** 附件差：新附件按 after 序 append；已有附件字段变化 / 删除 = 拒绝。 */
RgRefusal diffAttachments(const RgGraphDesc& before, const RgGraphDesc& after,
	std::vector<RgEditOp>& ops) {
	for (const auto& att : before.attachments)
		if (attachmentCount(after, att.name) == 0)
			return unrepresentable("附件", att.name, "after 里没有它（删附件不支持）");
	for (const auto& att : after.attachments) {
		const size_t countBefore = attachmentCount(before, att.name);
		const size_t countAfter = attachmentCount(after, att.name);
		if (countAfter < countBefore)
			return unrepresentable("附件", att.name, "after 里的份数变少");
		if (countBefore == 0) {
			ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment, .attachment = att});
			continue;
		}
		const auto it = std::ranges::find_if(before.attachments,
			[&](const RgAttachmentDesc& a) { return a.name == att.name; });
		if (!sameAttachment(*it, att))
			return unrepresentable("附件", att.name, "已有附件字段变了");
	}
	return {};
}

/**
 * 一条输出的差：只允许 storeOp 变（patchStoreOp），其余字段变化 / 增删输出 = 拒绝。
 * 位置按 after 的下标对齐（既有 pass 的输出序不会被桥改）。
 */
RgRefusal diffOutput(const RgPassAttachment& beforeOut, const RgPassAttachment& afterOut,
	std::string_view passName, std::vector<RgEditOp>& ops) {
	if (beforeOut.attachment != afterOut.attachment || beforeOut.usage != afterOut.usage)
		return unrepresentable("输出", std::string{beforeOut.attachment},
			fmt::format("pass '{}' 的输出身份变了", passName));
	if (beforeOut.loadOp != afterOut.loadOp || beforeOut.clear.color != afterOut.clear.color
		|| beforeOut.clear.depth != afterOut.clear.depth)
		return unrepresentable("输出", std::string{beforeOut.attachment},
			fmt::format("pass '{}' 的输出 loadOp/clear 变了", passName));
	if (beforeOut.storeOp != afterOut.storeOp)
		ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
			.targetPass = std::string{passName}, .targetAttachment = std::string{afterOut.attachment},
			.usage = afterOut.usage, .storeOp = afterOut.storeOp});
	return {};
}

/**
 * 一条输入的差：同下标的附件换名 = redirectInput；新增尾巴 = appendInput；
 * 删除 / 改 usage / 改 load/store/clear = 拒绝。下标对齐保证 op 应用后的顺序 == after。
 */
RgRefusal diffInput(const RgPassAttachment* beforeIn, const RgPassAttachment& afterIn,
	std::string_view passName, std::vector<RgEditOp>& ops) {
	if (!beforeIn) {
		ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
			.targetPass = std::string{passName}, .input = afterIn});
		return {};
	}
	if (beforeIn->usage != afterIn.usage)
		return unrepresentable("输入", std::string{beforeIn->attachment},
			fmt::format("pass '{}' 的输入 usage 变了", passName));
	if (!samePassAttachment(*beforeIn, afterIn)) {
		// 唯一可接受的差别是附件名（redirectInput）；load/store/clear 一动就拒。
		RgPassAttachment renamed = *beforeIn;
		renamed.attachment = afterIn.attachment;
		if (!samePassAttachment(renamed, afterIn))
			return unrepresentable("输入", std::string{beforeIn->attachment},
				fmt::format("pass '{}' 的已有输入 load/store/clear 变了", passName));
	}
	if (beforeIn->attachment != afterIn.attachment)
		ops.push_back(RgEditOp{.kind = RgEditOpKind::redirectInput,
			.targetPass = std::string{passName}, .fromAttachment = std::string{beforeIn->attachment},
			.toAttachment = std::string{afterIn.attachment}, .usage = afterIn.usage});
	return {};
}

/** 既有 pass 的输出差（只允许 patchStoreOp；增删输出 = 拒绝）。 */
RgRefusal diffOutputs(const RgPassDesc& beforePass, const RgPassDesc& afterPass,
	std::vector<RgEditOp>& ops) {
	if (beforePass.outputs.size() > afterPass.outputs.size())
		return unrepresentable("pass", afterPass.name, "删了输出");
	for (size_t i = 0; i < afterPass.outputs.size(); ++i) {
		if (i >= beforePass.outputs.size())
			return unrepresentable("pass", afterPass.name, "给既有 pass 加了输出");
		if (const auto refusal = diffOutput(beforePass.outputs[i], afterPass.outputs[i],
				afterPass.name, ops);
			refusal.refused())
			return refusal;
	}
	return {};
}

/** 既有 pass 的输入差：尾巴 appendInput，同下标换名 redirectInput，删除 = 拒绝。 */
RgRefusal diffInputs(const RgPassDesc& beforePass, const RgPassDesc& afterPass,
	std::vector<RgEditOp>& ops) {
	if (beforePass.inputs.size() > afterPass.inputs.size())
		return unrepresentable("pass", afterPass.name, "删了输入");
	for (size_t i = 0; i < afterPass.inputs.size(); ++i) {
		const auto* oldInput = i < beforePass.inputs.size() ? &beforePass.inputs[i] : nullptr;
		if (const auto refusal = diffInput(oldInput, afterPass.inputs[i], afterPass.name, ops);
			refusal.refused())
			return refusal;
	}
	return {};
}

/** 既有 pass 的差：静态字段 + 输出 + 输入；身份变化（replacePassIdentity）刻意不做。 */
RgRefusal diffExistingPass(const RgPassDesc& beforePass, const RgPassDesc& afterPass,
	std::vector<RgEditOp>& ops) {
	if (!samePassStatic(beforePass, afterPass))
		return unrepresentable("pass", afterPass.name,
			"身份/种类/状态/条目变体(entryState)/viewport/compute 变了");
	if (const auto refusal = diffOutputs(beforePass, afterPass, ops); refusal.refused())
		return refusal;
	return diffInputs(beforePass, afterPass, ops);
}

/** 两张图里都存在的 pass 名（各按本图序）。 */
std::vector<std::string> survivorNames(const RgGraphDesc& one, const RgGraphDesc& other) {
	std::vector<std::string> names;
	for (const auto& pass : one.passes)
		if (hasPass(other, pass.name))
			names.push_back(pass.name);
	return names;
}

/** 新 pass 按 after 序发（同锚点的插入顺序由此保证）。 */
void appendNewPassOps(const RgGraphDesc& before, const RgGraphDesc& after,
	std::vector<RgEditOp>& ops) {
	for (size_t i = 0; i < after.passes.size(); ++i) {
		const auto& pass = after.passes[i];
		if (hasPass(before, pass.name))
			continue;
		std::string anchor = insertionAnchor(before, after, i);
		ops.push_back(RgEditOp{.kind = anchor.empty() ? RgEditOpKind::appendPass
			: RgEditOpKind::insertPassBefore, .pass = pass, .anchor = std::move(anchor)});
	}
}

/** 既有 pass 的修改按 after 序发（输入/输出 op 都在 pass 插入之后）。 */
RgRefusal appendExistingPassOps(const RgGraphDesc& before, const RgGraphDesc& after,
	std::vector<RgEditOp>& ops) {
	for (const auto& pass : after.passes) {
		if (!hasPass(before, pass.name))
			continue;
		const auto it = std::ranges::find_if(before.passes,
			[&](const RgPassDesc& p) { return p.name == pass.name; });
		if (const auto refusal = diffExistingPass(*it, pass, ops); refusal.refused())
			return refusal;
	}
	return {};
}

/** pass 差：先查幸存序，再按 after 序发新 pass 的前插/追加，最后改既有 pass。 */
RgRefusal diffPasses(const RgGraphDesc& before, const RgGraphDesc& after,
	std::vector<RgEditOp>& ops) {
	if (!uniquePassNames(before) || !uniquePassNames(after))
		return unrepresentable("pass", "", "图里有重名 pass（按名定位会指错）");
	if (survivorNames(before, after) != survivorNames(after, before))
		return unrepresentable("pass", "", "幸存 pass 的相对顺序变了（重排/删除不支持）");
	appendNewPassOps(before, after, ops);
	return appendExistingPassOps(before, after, ops);
}

/** active 里是否含某 id（gate 标志无 plan，只在 plan 输入里出现）。 */
bool activeHas(const RgPlanInput& input, std::string_view id) {
	return std::ranges::any_of(input.activeFeatures,
		[&](const std::string& active) { return active == id; });
}

}  // namespace

/**
 * 两张图求最小开放编辑集（声明/契约见主接口）：先附件 op，再 pass 插入/修改 op；
 * 任一环拒绝即整份失败（不返回半份）。
 */
std::expected<std::vector<RgEditOp>, RgRefusal> diffPlans(const RgGraphDesc& before,
	const RgGraphDesc& after) {
	std::vector<RgEditOp> ops;
	if (const auto refusal = diffAttachments(before, after, ops); refusal.refused())
		return std::unexpected(refusal);
	if (const auto refusal = diffPasses(before, after, ops); refusal.refused())
		return std::unexpected(refusal);
	return ops;
}

/**
 * RTGI trace 的计划函数（声明/契约见主接口）：复制 desc → 旧装饰器 → `diffPlans`，纯函数。
 */
RgFeaturePlan planRtgiTrace(const RgGraphDesc& desc, const RgPlanInput& input) {
	RgFeaturePlan plan;
	// 五个门从 **plan 输入** 读，不从 RuntimeConfig 再读第二遍（平面图不认识配置头）。
	const bool skyNee = activeHas(input, "rtgi.sky_nee");
	const bool restir = activeHas(input, "rtgi.restir");
	const bool spatial = activeHas(input, "rtgi.restir_spatial");
	const bool nrdShape = activeHas(input, "rtgi.nrd_shape");
	const bool nrdSplitTail = activeHas(input, "rtgi.nrd_split_tail");
	RgGraphDesc copy = desc;  // 纯函数：旧装饰器只碰副本
	if (!decorateRtgiTracePass(copy, skyNee, restir, spatial, nrdShape, nrdSplitTail)) {
		const bool hasLight = rgDeferredLightIndex(desc).has_value();
		plan.refusal = featureRefusal(hasLight ? RgRefusalCode::missingRole
			: RgRefusalCode::missingAnchor, "gi.realtime",
			hasLight ? "gbuffer" : std::string{kDeferredLightState},
			fmt::format("decorateRtgiTracePass 两条判据之一未过：① 图里没有 kind=drawLight 且 "
				"state=\"{}\" 的 deferred light pass（rtgi_trace 锚在它之前）② G-buffer 契约表 "
				"kGBufferAttachments 不齐 = 这张图不是 deferred 图（本图判：{}）",
				kDeferredLightState, hasLight ? "②" : "①"));
		return plan;
	}
	auto ops = diffPlans(desc, copy);
	if (!ops) {
		plan.refusal = std::move(ops).error();
		return plan;
	}
	plan.ops = std::move(*ops);
	return plan;
}

/**
 * ReSTIR DI 的计划函数（声明/契约见主接口）：复制 desc → 旧装饰器 → 同一个 `diffPlans` 桥。
 * DI 的唯一分支门是 `rtgi.dynamic_tlas`（决定 previous TLAS ring 是否在图里申报读边）；
 * 其余门不归它。
 */
RgFeaturePlan planRtgiDi(const RgGraphDesc& desc, const RgPlanInput& input) {
	RgFeaturePlan plan;
	RgGraphDesc copy = desc;  // 纯函数：旧装饰器只碰副本
	const bool previousTlas = activeHas(input, "rtgi.dynamic_tlas");
	if (!decorateRtgiDiPass(copy, previousTlas)) {
		// 旧装饰器的两条 false 判据与 trace 同形：无 deferred light / G-buffer 契约不齐。
		const bool hasLight = rgDeferredLightIndex(desc).has_value();
		plan.refusal = featureRefusal(hasLight ? RgRefusalCode::missingRole
			: RgRefusalCode::missingAnchor, "rtgi.di",
			hasLight ? "gbuffer" : std::string{kDeferredLightState},
			fmt::format("decorateRtgiDiPass 两条判据之一未过：① 图里没有 kind=drawLight 且 "
				"state=\"{}\" 的 deferred light pass（DI 四条 pass 锚在它之前）② G-buffer 契约表 "
				"kGBufferAttachments 不齐 = 这张图不是 deferred 图（本图判：{}）",
				kDeferredLightState, hasLight ? "②" : "①"));
		return plan;
	}
	auto ops = diffPlans(desc, copy);
	if (!ops) {
		plan.refusal = std::move(ops).error();
		return plan;
	}
	plan.ops = std::move(*ops);
	return plan;
}

}  // namespace RGL
