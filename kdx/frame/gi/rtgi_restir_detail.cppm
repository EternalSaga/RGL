module;
// GMF 归属判据（先例 = `rtgi_realtime:detail`）：本分区要 `fmt::format` 拼可归因的装配失败
// 消息，接口 unit 与兄弟实现分区都不带 fmt。
export module rtgi_restir:detail;
import kdxfmt;

/**
 * `rtgi_restir` 的**跨 pass 共享装配 helper**（接口分区；主接口不 re-export ⟹ 公开面零增长）。
 *
 * ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
 *
 * 本分区只回答两件四条节点体**共用**的事，不认识任何一条 pass 的 push/dispatch 语义：
 *  ① 装配失败的消息形状（`refuseRtgiRestir`）与「同规格图组一起 ensure、任一失败即点名」
 *     的循环（`ensureRestirStorages` / `ensureRestirSampled` / `ensureRestirHistories`）；
 *  ② 跨帧历史图的**名字表**（`kRestirAllHistNames`）——它是「换代判据读哪几枚 generation」的
 *     唯一名单，与四条节点体各自接哪些附件无关。
 * 四条节点体的装配体仍住 `rtgi_restir:impl`；触发拆分的实测读数 = A3c 给 resolve 加 MASK
 * 三件套后 `:impl` 的 505/500 代码行（加之前 499/500），按「贴线主动拆到有余量」处理，
 * 不做压行数/压缩注释那类绕法。
 *
 * ## 为什么是**接口分区**（`export module`）而不是实现分区
 *
 * 匿名 namespace 跨不了分区，而 `:impl` 的这几枚 helper 需要被同模块的兄弟分区按名字可见
 * （先例逐字 = `rtgi_realtime:detail`：接口分区内导出，主接口不 re-export ⟹ 外部模块
 * import 不到，公开面一个名字都没多）。
 *
 * 🔴 **纯搬移无损**：函数体与注释逐字未动（含前缀字符串 `"rtgi restir: "`，各节点体共用
 * 同一个前缀 = 启动日志仍能一网打尽）。
 */

import kdxstd;
import kdxvk;
import vkerror;              // Error::describe()
import render_target_cache;  // RenderTargetCache
import render_graph;  // ensureRestirStorageSlot / ensureRtgiHistoryTarget / resolveRgFormat / kRtgi*
import render_graph_rt_slots;  // 运行期 RT 槽装配（ensure*Slot；阶段 4c 拆出）

namespace Knodax {

export {

/** 装配失败统一构造（消息前缀点名词，逐字同 `refuseRtgiRealtime` 的形态）。 */
[[noreturn]] void refuseRtgiRestir(std::string message) {
	throw std::runtime_error(fmt::format("rtgi restir: {}", std::move(message)));
}

/**
 * 一组「由 compute 写的」同规格图**一起** ensure，返回各张的 **storage** 槽。
 *
 * 🔴 为什么是一个函数返回一个数组而不是逐张独立判空：少领到一张的失效形态是「那条通道指到
 * 别的图的 storage 槽」（0 号槽恰好是别的图），画面照动、compile 照过、VVL 照静默，
 * 只有那一个字段是错的。循环 + 单一失败出口在结构上不给「漏判某一张」的机会。
 * @param names 名单（调用点给 `kRestirInitImageNames` / `kRestirTemporalImageNames` /
 *              `kRestirSurfaceImageNames`，🔴 **不在本函数里写死**：这三批图规格逐字相同，
 *              写三份循环就是三个真相源，加一张图时只会改其中一份）
 * @tparam N 由名单长度推出（`static_assert` 挡住"名单比返回值短"这种静默截断）
 * @throw 任一张失败（消息点名是哪一张）
 */
template <size_t N>
std::array<uint32_t, N> ensureRestirStorages(RenderTargetCache& rtCache,
		vk::Extent2D renderExtent, std::span<const std::string_view> names) {
	static_assert(N <= 8, "名单长度超过 8 说明调用点把两批图混进一张表了（分派对的判据 = 生命周期）");
	std::array<uint32_t, N> storages{};
	for (size_t i = 0; i < N; ++i) {
		auto target = ensureRestirStorageSlot(rtCache, renderExtent, names[i]);
		if (!target)
			refuseRtgiRestir(fmt::format("{} RT 创建失败：{}", names[i],
				target.error().describe()));
		storages[i] = target->storage;
	}
	return storages;
}

/**
 * 同一批图，返回各张的 **sampled** 槽（读侧）。
 *
 * 与 `ensureRestirStorages` 是**同一次 ensure 的两个面**（同一个 `ensureRestirStorageSlot`、
 * 同一份规格）⟹ 规格漂移的机会在结构上不存在，而 `checkSpec` 的项数对账也不会报漂移。
 */
template <size_t N>
std::array<uint32_t, N> ensureRestirSampled(RenderTargetCache& rtCache,
		vk::Extent2D renderExtent, std::span<const std::string_view> names) {
	std::array<uint32_t, N> sampled{};
	for (size_t i = 0; i < N; ++i) {
		auto target = ensureRestirStorageSlot(rtCache, renderExtent, names[i]);
		if (!target)
			refuseRtgiRestir(fmt::format("{} RT 创建失败：{}", names[i],
				target.error().describe()));
		sampled[i] = target->sampled;
	}
	return sampled;
}

/**
 * 一组**跨帧历史**图（`history = true` 而 `storageImage = false`）一起 ensure，
 * 返回各张的 sampled 槽 + 各张的 generation（换代判据的读数本体）。
 *
 * 🔴 规格走 `ensureRtgiHistoryTarget`（与对照臂 `rtgi_hist` 同一个函数、同一份规格）：
 * 这里多给一个 storageImage=true 就是多一枚描述符，`checkSpec` 的项数对账当场报漂移
 * （写者是帧末 `restir_commit*` blit，不是 compute）。
 * @param halfExtent 历史图自己的 extent（**不是** renderExtent：那条 helper 收现成尺寸）
 */
template <size_t N>
std::pair<std::array<uint32_t, N>, std::array<uint64_t, N>> ensureRestirHistories(
		RenderTargetCache& rtCache, vk::Extent2D halfExtent,
		std::span<const std::string_view> names) {
	const vk::Format format = resolveRgFormat(
		std::string{kRtgiMomentFormat}, vk::Format::eUndefined);
	std::array<uint32_t, N> sampled{};
	std::array<uint64_t, N> generations{};
	for (size_t i = 0; i < N; ++i) {
		auto target = ensureRtgiHistoryTarget(rtCache, names[i], halfExtent, format);
		if (!target)
			refuseRtgiRestir(fmt::format("{} RT 创建失败：{}", names[i],
				target.error().describe()));
		sampled[i] = target->sampled;
		generations[i] = target->generation;
	}
	return {sampled, generations};
}

/// 七张跨帧历史图的名字（四张 reservoir + 三张 primary 接收面）。
/// 🔴 这张表**只服务换代判据**：那七张图必须同新旧，任一代变都算换代。
/// 领槽仍按上面两批分别 ensure（规格相同但语义不同：reservoir 历史与接收面历史
/// 的读者、字段契约都不一样），只有"读 generation"这件事是合在一起的。
inline constexpr std::array<std::string_view, 8> kRestirAllHistNames{
	kRestirHist0Name, kRestirHist1Name, kRestirHist2Name, kRestirHistMetaName,
	kRestirSurfaceHist0Name, kRestirSurfaceHist1Name, kRestirSurfaceHist2Name,
	kRestirSurfaceHist3Name};

}  // export

}  // namespace Knodax
