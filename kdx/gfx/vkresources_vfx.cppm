module;
#include <fmt/format.h>
module vk_resources:vfx;

/**
 * vk_resources 的 **VFX 粒子池持久槽** 分区（`module vk_resources:vfx;`）。
 *
 * ## 为什么槽归 Resources、buffer 归 VfxParticlePool
 *
 * `allocSlotPersistent` 只服务 Resources 自己的持久缓存槽（槽号与背身资源跨场景存活），
 * 是私有分配口。VFX 的四张 buffer 由 kdxgfx 的 `VfxParticlePool` 持有并在换 buffer 时
 * 重写 descriptor，但**槽号必须终身固定**（已烘进四枚 shader object 的 binding mapping），
 * 且 `Resources` 实例跨场景世界存活。于是发号这件事留在 Resources（本分区只发号、不建
 * buffer），buffer/描述符内容归池。
 *
 * 门 `vfx.enabled` 关 = 装配层根本不调用 ⟹ 零槽领取、零 descriptor 写。
 */

import vk_resources;  // clang 不给分区 impl unit 隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import vfx_pool_contract;

namespace Knodax {

/** 槽用途名（日志归因；顺序 = VfxPoolBuffer 下标）。 */
constexpr const char* kVfxPoolSlotNames[] = {"vfx.particles", "vfx.spawn", "vfx.emitters",
	"vfx.lut"};

std::expected<std::array<uint32_t, static_cast<size_t>(VfxPoolBuffer::count)>, Error>
Resources::ensureVfxPoolSlots() {
	constexpr size_t n = static_cast<size_t>(VfxPoolBuffer::count);
	static_assert(std::size(kVfxPoolSlotNames) == n, "槽名表必须与 VfxPoolBuffer 一一对应");
	bool ready = true;
	for (size_t i = 0; i < n; ++i)
		ready = ready && vfxPoolSlots[i] != kNoVfxPoolSlot;
	if (ready)
		return vfxPoolSlots;  // 幂等：槽号永久固定，换 buffer 由池重写同一槽 descriptor
	uint32_t allocated = 0;
	for (size_t i = 0; i < n; ++i) {
		if (vfxPoolSlots[i] != kNoVfxPoolSlot)
			continue;
		auto slot = allocSlotPersistent(SlotSegment::Runtime, kVfxPoolSlotNames[i]);
		if (!slot)
			return std::unexpected(std::move(slot).error());
		vfxPoolSlots[i] = *slot;
		++allocated;
	}
	if (auto* logger = KDXLogger::getInstance())
		logger->info("vfx: 粒子池持久槽 {}/{}/{}/{}（本段新领 {}，Runtime 段）",
			vfxPoolSlots[0], vfxPoolSlots[1], vfxPoolSlots[2], vfxPoolSlots[3], allocated);
	return vfxPoolSlots;
}

}  // namespace Knodax
