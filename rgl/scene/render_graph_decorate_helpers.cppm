export module render_graph:decorate_helpers;

import render_graph;  // clang 不给 partition 单元隐式 import 主接口——必须显式
import rlstd;

// 装饰器共享的原语：depth 借还 + 帧末 commit blit 翻译（前者 2026-11-05 去噪链开工自
// render_graph:decorate 拆出，解该文件 500 代码行红线：加 à-trous 三 pass 前实测 425/500，
// rtgi 装饰器 + 本对函数一起搬 ≈ −100 行）。
//
// ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
//
// 这两个 depth 函数回答的是同一个问题：「插入点之前最后一个写 depth 的 pass 是谁，能不能把它的
// storeOp 借给后来的装饰器」。它**不认名字只认 usage 角色**（本模块装饰纪律），且被**两类**
// 装饰器消费：住 `:decorate` 的链装饰器（taa / velocity / ssr / highlight 的纯查询半边）与
// 住 `:decorate_rtgi` 的实时 GI 装饰器。留在 :decorate 里就得让 :decorate_rtgi import 一个
// 装着六个无关装饰器的分区；抽出来之后两个消费方各自只吃这条原语。失效形态同轴 = 「借错了
// 写者 / 忘了改 storeOp」，与「某个装饰器插错位置」不同轴。
//
// 第三个住户（2026-12-08 第 2d 批 D8）= `appendCommitBlits`：它把 `RgHistoryCommit` 三元组
// 机械翻译成帧末 blit pass，与上面两个同属「跨链共用、且不认名字只认角色的装饰原语」。
// 消费方 = `:decorate` / `:decorate_di` / `:decorate_rtgi` / `:decorate_rtgi_nrd` 四条链；
// 「哪些提交、什么顺序、由哪枚门决定」留在各链自己的表里，本分区只做翻译。
//
// ## 为什么是**接口分区**（`export module`）而不是实现分区
//
// 逐字先例 = `render_graph:usage` / `render_graph:compute`：这些函数只被本模块的兄弟分区
// （`:decorate` / `:decorate_di` / `:decorate_rtgi` / `:decorate_rtgi_nrd`）消费，主接口
// `render_graph` 里没有它们的声明 ⟹ 外部模块 import 不到，公开面一个名字都没多。
// 写成实现分区就得把声明抬进主接口，那是为了搬文件而扩大 API。
//
// 🔴 **纯搬移无损**：两个 depth 函数体逐字未动（非注释行多重集差 0，证明 → 任务报告）；原住
// `:decorate` 的匿名 namespace，搬进接口分区后改为分区内导出（匿名 namespace 跨不了分区）。

namespace RGL {

/**
 * 插入点之前**最后一个写 depth 的 pass**（纯查询版，B2-5）。
 *
 * 为什么从 `borrowDepthFromPriorWriter`（边查边改）拆成纯查询：B2-5 起「改前驱 storeOp」这件事
 * 要能被**记录 + 还原**（撤 pass 时必须还原成原值），于是补丁得先算成数据（`RgStoreOpPatch`）
 * 再由 apply 落盘 —— 边查边改的函数产不出「原值是什么」这条信息。
 *
 * @return {pass 下标, 那条 depthWrite 输出}；插入点之前无人写 depth 时 nullopt
 *         （高亮会糊成一片，判不支持）
 */
export std::optional<std::pair<size_t, RgPassAttachment>> priorDepthWriter(const RgGraphDesc& desc,
	size_t insertIdx) {
	for (size_t i = insertIdx; i-- > 0;) {
		for (const auto& out : desc.passes[i].outputs) {
			if (out.usage != RgUsage::depthWrite)
				continue;
			return std::pair { i, out };
		}
	}
	return std::nullopt;
}

/**
 * 上面那条的「边查边改」版：查到就顺手把它的 storeOp 改成 store 并返回附件名。
 *
 * B2-5 起 highlight 不再走它（要走纯查询 + 可还原的补丁），但 taa / ssr / velocity / rtgi 四个
 * 装饰器仍在用——它们没有「撤回」这一档（一次性启动期装饰），保留原形态即可。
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

}  // namespace RGL
