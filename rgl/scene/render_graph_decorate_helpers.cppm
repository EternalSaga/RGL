export module render_graph:decorate_helpers;

import render_graph;  // clang 不给 partition 单元隐式 import 主接口——必须显式
import rlstd;

// 装饰器共享的 depth 借还原语（2026-11-05 去噪链开工自 render_graph:decorate 拆出，解该文件
// 500 代码行红线：加 à-trous 三 pass 前实测 425/500，rtgi 装饰器 + 本对函数一起搬 ≈ −100 行）。
//
// ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
//
// 这两个函数回答的是同一个问题：「插入点之前最后一个写 depth 的 pass 是谁，能不能把它的
// storeOp 借给后来的装饰器」。它**不认名字只认 usage 角色**（本模块装饰纪律），且被**两类**
// 装饰器消费：住 `:decorate` 的链装饰器（taa / velocity / ssr / highlight 的纯查询半边）与
// 住 `:decorate_rtgi` 的实时 GI 装饰器。留在 :decorate 里就得让 :decorate_rtgi import 一个
// 装着六个无关装饰器的分区；抽出来之后两个消费方各自只吃这条原语。失效形态同轴 = 「借错了
// 写者 / 忘了改 storeOp」，与「某个装饰器插错位置」不同轴。
//
// ## 为什么是**接口分区**（`export module`）而不是实现分区
//
// 逐字先例 = `render_graph:usage` / `render_graph:compute`：这两个函数只被本模块的兄弟分区
// （`:decorate` 与 `:decorate_rtgi`）消费，主接口 `render_graph` 里没有它们的声明 ⟹ 外部模块
// import 不到，公开面一个名字都没多。写成实现分区就得把声明抬进主接口，那是为了搬文件而
// 扩大 API。
//
// 🔴 **纯搬移无损**：两个函数体逐字未动（非注释行多重集差 0，证明 → 任务报告）；原住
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

}  // namespace RGL
