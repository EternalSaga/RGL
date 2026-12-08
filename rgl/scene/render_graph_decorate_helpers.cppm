export module render_graph:decorate_helpers;

import render_graph;  // clang 不给 partition 单元隐式 import 主接口——必须显式
import rlstd;

// 装饰器共享的原语：depth 借还 + 帧末 commit blit 翻译（前者 2026-11-05 去噪链开工自
// render_graph:decorate 拆出，解该文件 500 代码行红线：加 à-trous 三 pass 前实测 425/500，
// rtgi 装饰器 + 本对函数一起搬 ≈ −100 行）。
//
// ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
//
// 本分区留的是「跨链共用、**不认名字只认角色**、且**会改 desc** 的装饰动作」：depth 借还
// （`borrowDepthFromPriorWriter` = 查到前驱写者后顺手把它的 storeOp 改成 store）+ 帧末 commit
// blit 翻译（`appendCommitBlits`，纯机械翻译，不认附件名、不认是哪条链）+ P3a2a 起的一对 AS
// 声明原语（`appendAccelerationStructureAttachment` / `appendAccelerationStructureRead`：
// 资源名仍由调用点给，本分区不认具体名字）。消费方 =
// `:decorate_di` / `:decorate_rtgi` / `:decorate_rtgi_nrd` 三条链；「哪些提交、什么顺序、由哪枚
// 门决定」留在各链自己的表里。失效形态同轴 = 「借错了写者 / 忘了改 storeOp / blit 两端 usage
// 写反 / AS 声明重复或漏」，与「某个装饰器插错位置」不同轴。
// ⚠ `:decorate` 分区已于 T10（2026-12-08）随 shadow base finalize 搬进 `:builtin` 而删除；
//   它删前也已不消费本分区（P2-c 第二半 / §7 T7b1 删掉 `decorateTaaPass` 之后，本分区只剩
//   picking / highlight / shadow / ao_apply 四枚，都不借 depth、也没有帧末 commit；taa 那份
//   storeOp 改写现在由 `planTaa` 的 `patchStoreOp` 表达）。
//
// ⚠ **纯查询那一半不住这里**（P1-d 单源收口，2026-12-08）：`priorDepthWriter` 的问者原本跨到
// 另一个模块（`render_graph_feature_compiler:plans` 当时自己抄了一份返回 `std::string` 的），
// 而 plan 模块 import 不到本分区 ⟹ 那份副本挡不住。它因此上收到 `render_graph` **主接口**
// （声明 + 全部论证）+ `:facts`（定义）= 与 `rgDeferredLightIndex` 同一条「desc 侧判据」轴。
// 本分区因此只吃主接口版本，不再自带查询。
//
// ## 为什么仍是**接口分区**（`export module`）而不是实现分区
//
// 逐字先例 = `render_graph:usage` / `render_graph:compute`：这里剩的两个函数只被本模块的兄弟
// 分区（`:decorate_di` / `:decorate_rtgi` / `:decorate_rtgi_nrd`）消费，主接口
// `render_graph` 里没有它们的声明 ⟹ 外部模块 import 不到，公开面一个名字都没多。
// 写成实现分区就得把声明抬进主接口，那是为了搬文件而扩大 API。
// （`priorDepthWriter` 之所以**反过来**该抬进主接口，理由见上面那段：它的消费方本来就在模块外。）
//
// 🔴 **纯搬移无损**（两次都按这条验收）：2026-11-05 那次是两个 depth 函数体自 `:decorate` 的
// 匿名 namespace 搬进本分区（匿名 namespace 跨不了分区 ⟹ 改为分区内导出，函数体逐字未动）；
// 2026-12-08 这次是 `priorDepthWriter` 的函数体自本分区逐字搬进 `:facts`（非注释行多重集差 0，
// 证明 → 任务报告）。

namespace RGL {

/**
 * `priorDepthWriter`（声明与论证见 render_graph 主接口，定义住 `:facts`）的
 * 「边查边改」版：查到就顺手把它的 storeOp 改成 store 并返回附件名。
 *
 * B2-5 起 highlight 不再走它（要走纯查询 + 可还原的补丁），P2-a / P2-c 起 velocity / ssr / taa
 * 也不再走它（三枚旧装饰器已退场，它们的 storeOp 改写由各自 plan 的 `patchStoreOp` 表达）；
 * 今天仍在用它的是 rtgi 与 di 两条链（一次性启动期装饰，没有「撤回」这一档）。
 *
 * 🔴 为什么本函数不跟着上收主接口：它**改 desc**（改的是前驱那条 output 的 storeOp），
 * 不是判据；主接口那族 desc 判据全部是纯查询（`const RgGraphDesc&`），混进一条会改图的函数
 * 等于把「问图长什么样」和「改图」重新搅回一个面。
 */
export std::optional<std::string> borrowDepthFromPriorWriter(RgGraphDesc& desc, size_t insertIdx) {
	const auto prior = priorDepthWriter(desc, insertIdx);
	if (!prior)
		return std::nullopt;
	for (auto& out : desc.passes[prior->first].outputs)
		if (out.usage == RgUsage::depthWrite && out.attachment == prior->second.attachment) {
			out.storeOp = RgStoreOp::store;  // 装饰的一部分；门关 = 不调用 = 图逐位同
			break;
		}
	return prior->second.attachment;
}

/**
 * 按 `RgHistoryCommit` 三元组把帧末历史提交 blit **追加到图末**（顺序 = 传入顺序）。
 *
 * 放图末的理由（各调用点头注释）= 本帧所有对源的读先于提交完成；下一帧的跨帧读由 history
 * 的帧首 barrier 建立依赖。两端同格式、同分辨率 ⟹ `recordBlitPass` 走 1:1 拷贝。
 *
 * 🔴 为什么这是一条缝（拆的判据 = 职责边界）：本函数只做「三元组 → blit pass 描述」这一件
 * 机械翻译，不认附件名、不认是哪条链；而「哪些提交、什么顺序、由哪枚门决定」留在各链自己
 * 的表里（`kRtgiDiCommits` / `restirCommits()` / `kRtgiNrdCommits` / 单体三元组）。失效形态
 * 不同轴：这里是「blit 的两端 usage 写反」，那里是「配对错位 / 门漏开」。
 * 🔴 配对不可错位这件事由传入的**三元组**表达（先例 = `kRestirCommits` 的注释），本函数
 * 因此按元素整体消费，绝不接受三份平行列表。
 */
export void appendCommitBlits(RgGraphDesc& desc, std::span<const RgHistoryCommit> commits) {
	for (const auto& c : commits)
		desc.passes.push_back(RgPassDesc{
			.name = std::string{c.passName}, .kind = RgPassKind::blit,
			.outputs = {RgPassAttachment{.attachment = std::string{c.destination},
				.usage = RgUsage::transferWrite}},
			.inputs = {RgPassAttachment{.attachment = std::string{c.source},
				.usage = RgUsage::transferRead}}});
}

/**
 * **幂等**申报一枚 AS 附件（P3a2a：第一个图内 AS 客户 = `scene_tlas`）。
 *
 * 两枚 RTGI 形状源（`:decorate_rtgi` 的 trace 与 `:decorate_di`）都调它，而同一个 desc 可能
 * 已经被前一枚落过这枚附件（生产路径 = trace plan 先落图、DI plan 再复制它；测试里两条旧
 * 装饰器也常先后跑在同一个 desc 上）⟹ 同名已存在时**不追加**。非幂等的后果不是重复声明那么
 * 轻：后一枚的 `appendAttachment` op 会在 `applyFeaturePlan` 撞 `nameCollision`（双 RTGI 档
 * 直接拒），而图里两份同名附件还会让按名定位的每一条判据静默指错。
 *
 * 只回答"这枚声明在不在"：句柄 / 设备地址 / 尺寸全归 `RtAssembly`，图不持也不问
 * （`RgAttachmentKind::accelerationStructure` 契约②）。
 *
 * 🔴 声明 `resident = true`（P3a2c1）：AS 的生产在图外（静态 = RtAssembly 启动期建好，
 * 动态 = 每帧 refit，都是 offgraph 工作项），图内只读。这是读前置豁免的唯一判据，
 * 不再按 kind 特判。
 * @param desc 图声明（原地追加）
 * @param name AS 资源名（调用点给；本分区不认具体资源名）
 */
export void appendAccelerationStructureAttachment(RgGraphDesc& desc, std::string_view name) {
	if (std::ranges::any_of(desc.attachments,
			[&](const RgAttachmentDesc& a) { return a.name == name; }))
		return;
	desc.attachments.push_back(RgAttachmentDesc{
		.name = std::string{name}, .kind = RgAttachmentKind::accelerationStructure,
		.resident = true});
}

/**
 * 给一条 pass **末尾**追加 AS 的 `asRead` 输入（P3a2a）。
 *
 * 追加在末尾 = 既有纪律（不插首位，别改 `sampledColorName` 的「首个 sampleRead 色附件」语义；
 * AS 不是色附件，但纪律不按今天恰好查不到而放宽）。幂等：同一 pass 已引用过同一 AS 的
 * asRead 就不再加（`applyAppendInput` 对重复读边报 `nameCollision`，而形状源可能被调两次）。
 * @param pass 目标 pass（原地追加输入）
 * @param name AS 资源名（调用点给）
 */
export void appendAccelerationStructureRead(RgPassDesc& pass, std::string_view name) {
	if (std::ranges::any_of(pass.inputs, [&](const RgPassAttachment& in) {
			return in.attachment == name && in.usage == RgUsage::asRead;
		}))
		return;
	pass.inputs.push_back(
		RgPassAttachment{.attachment = std::string{name}, .usage = RgUsage::asRead});
}

}  // namespace RGL
