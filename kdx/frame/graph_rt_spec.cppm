module;
#include <fmt/format.h>
export module graph_rt_spec;

import kdxstd;
import kdxvk;
import vkerror;              // Error / ErrorCode（预建条目判据的失败面）
import render_graph;         // RgCompiledAttachment / RgAttachmentDescriptorDesc
import render_target_cache;  // RtAttachmentSpec / RtDescriptorSpec

namespace Knodax {

/**
 * 图属 RT 附件 → RT 缓存规格的**唯一转换点**（多 mip / 自定义 usage / 多描述符能力单元）。
 *
 * ## 为什么这是一条缝
 *
 * 同一份规格有三个时刻要它：启动期模块 ensure（把槽号烘进 shader object）、执行器逐帧
 * `ensureOffscreenAttachments`、以及将来按图解析句柄的节点体。任何一处自己拼
 * `RtAttachmentSpec`，就会长出第二份真相——两处只要有一项不同（描述符项数 / 类型 /
 * layout / 子资源范围），RT 缓存的 `checkSpec` 当场报漂移；更坏的是漏归一化时**不报**，
 * 只是描述符指错 mip。转换只在这里写一次，三个消费方吃同一份。
 *
 * ## 默认档 = 老四参入口的规格，逐项相同（不是"近似"）
 *
 * `descriptors` 空 ⟹ 一个全 mip `SAMPLED_IMAGE / eShaderReadOnlyOptimal`，范围
 * `{att.aspect, 0, att.mipLevels, 0, 1}`；`mipLevels` 默认 1、`usage` 默认空 ⟹ 与
 * `RenderTargetCache::ensure(name, extent, format, aspect)` 构造的那份规格逐字段相同
 * （老入口注释：「老四参入口 = 本规格的一份取值」）。`storageImage` 项**不由本函数追加**：
 * 那是 RT 缓存 `ensure` 的归一化（`withStorageDescriptor`），追加在描述符清单末尾。
 *
 * @param att                 编译后的图属附件（kind 必须是 offscreen / depthOffscreen）
 * @param preIssuedSampleSlot 采样描述符的**预发槽号**（外部台账已发、管线条目已烘）。
 *   nullopt = 交 RT 缓存首建时领号。非 nullopt 时只作用于 SAMPLED_IMAGE 那一项：
 *   STORAGE_IMAGE 项的槽在启动期 ensure 时就由缓存领好（那时 shader object 还没烘），
 *   不需要图侧预发；若将来 per-mip storage 也要预发，扩展成按项 slot 表，而不是在
 *   调用点再拼一份规格。
 * @return RT 缓存规格（描述符顺序 = 图声明顺序；heapSlot 除采样项外恒 nullopt）
 */
export RtAttachmentSpec rtSpecFor(const RgCompiledAttachment& att,
	std::optional<uint32_t> preIssuedSampleSlot = std::nullopt) {
	RtAttachmentSpec spec{};
	spec.aspect = att.aspect;
	spec.mipLevels = att.mipLevels;
	spec.usage = att.usage;  // 非空 = 图声明的完整 usage（校验已在图侧做，不在此补位）
	spec.storageImage = att.storageImage;
	if (att.descriptors.empty()) {
		spec.descriptors.push_back(RtDescriptorSpec{
			.range = vk::ImageSubresourceRange{att.aspect, 0, att.mipLevels, 0, 1},
			.type = vk::DescriptorType::eSampledImage,
			.layout = vk::ImageLayout::eShaderReadOnlyOptimal,
			.heapSlot = preIssuedSampleSlot,
		});
		return spec;
	}
	spec.descriptors.reserve(att.descriptors.size());
	for (const RgAttachmentDescriptorDesc& d : att.descriptors) {
		spec.descriptors.push_back(RtDescriptorSpec{
			.range = vk::ImageSubresourceRange{att.aspect, d.mipLevel, d.mipCount, 0, 1},
			.type = d.type,
			.layout = d.layout,
			// 预发号只给采样项：storage 项的槽在启动期 ensure 时由缓存领（见函数注释）。
			.heapSlot = d.type == vk::DescriptorType::eSampledImage ? preIssuedSampleSlot
			                                                       : std::nullopt,
		});
	}
	return spec;
}

/**
 * 这张附件是否要求 RT 缓存条目**先于**执行器存在（首建会领新槽 ⟹ 已烘进管线的槽号失效）。
 *
 * 判据 = 有显式描述符链。理由不是"多描述符特殊"，而是**槽号的生命周期**：描述符链的槽号
 * 要么由外部台账预发、要么由 RT 缓存首建时领，两者都发生在管线条目烘焙之前；执行器逐帧
 * ensure 若成为**首建**，它领到的是新槽，而 shader object 里烘的是旧槽（或根本没有）。
 * 这种错配不会崩、不会 VVL 报错，只会让节点体读写一张自己的图读不到的 view。
 *
 * 执行器的处置见 `checkPreCreatedRtEntry`（本谓词 + 两次缓存查询的纯函数形态）。
 * 裸 mip 数 / usage 的附件不在此列：它们没有"必须预知槽号"的结构，首建由缓存领号仍是老行为。
 * @param att 编译后的图属附件
 * @return true = 执行器必须先找到已存在的缓存条目（或待继承的退役条目）
 */
export bool needsPreCreatedRtEntry(const RgCompiledAttachment& att) {
	return !att.descriptors.empty();
}

/**
 * 执行器断言：显式描述符链的附件必须在 RT 缓存里**已有落点**（活动条目，或退役台账里待
 * 继承描述符链的条目）。三段输入全是纯事实 ⟹ 无设备可测；执行器只做两次缓存查询再调它。
 *
 * 失败消息点名附件与修法（启动期用同一份 `rtSpecFor` ensure），因为这条错配在运行期
 * 没有 VVL/崩溃兜底，日志是唯一现场。
 * @param att              编译后的图属附件
 * @param cacheEntryExists 活动表里是否已有同名 RT（`RenderTargetCache::find`）
 * @param retiredPending   退役台账里是否有同名 RT（`retiredPending`；重建会继承它的槽）
 * @return 空 = 可以 ensure；Error = 会静默领新槽的形态
 */
export std::expected<void, Error> checkPreCreatedRtEntry(const RgCompiledAttachment& att,
	bool cacheEntryExists, bool retiredPending) {
	if (!needsPreCreatedRtEntry(att) || cacheEntryExists || retiredPending)
		return {};
	return std::unexpected(Error{ErrorCode::RenderGraphInvalid, fmt::format(
		"render graph: RT '{}' declares an explicit descriptor chain but has no pre-created "
		"cache entry (and no retired entry to inherit slots from) — a frame-time first build "
		"would allocate heap slots that baked shader objects do not know; ensure it at startup "
		"with the same spec (graph_rt_spec::rtSpecFor)",
		att.name)});
}

}  // namespace Knodax
