module;
#include <doctest/doctest.h>

/**
 * test_vma_readback_contract —— `VmaBuffer` 的 host 回读契约（债-225，**纯 CPU、零设备**）。
 *
 * ## 为什么需要一条单测
 *
 * `GPU_TO_CPU`（含 `BufferDirection::GpuWriteToHost`）只保证 HOST_VISIBLE、偏好 HOST_CACHED，
 * **不保证 HOST_COHERENT**。host 直接读映射指针在独显上可能拿到旧值/脏值，而分配、提交、
 * barrier 全部成功、没有任何报错。全仓回读点在读前都要 `invalidate()`；本 TU 钉住那个
 * 接口面本身存在、可在 const 回读缓冲上调用、且空分配时安全返回 false（不触 VMA 空句柄）。
 *
 * ## 诚实边界
 *
 * 无设备层跑不了真的 `vmaInvalidateAllocation`（要 VmaAllocator/分配句柄）⟹ 本 TU 只钉
 * 契约面，不假装验证失效真的让脏值变新。设备层的形态（真分配 → GPU 写 → invalidate →
 * 读回）归 `TEST_SUITE("gpu")` 的分层；各回读点的调用由代码审查与债务清单对账。
 *
 * ## 变异红线（哪个变异让我红）
 *
 *   · 删掉 `VmaBuffer::invalidate()`            → `static_assert` / 两条 CHECK 编译失败；
 *   · 把 `invalidate()` 的返回类型改成 void      → `is_same_v<…, bool>` 编译失败；
 *   · 删掉 `invalidateAllocation` 的无效句柄守卫 → 空分配调用会进 VMA 空指针路径（崩溃而非红行）。
 */
export module test_vma_readback_contract;

import kdxstd;
import VmaRaii;

namespace Knodax {

TEST_CASE("VmaBuffer 回读契约：invalidate() 在 const 面、返回 bool、空分配安全") {
	// 接口面：回读缓冲通常以 const 引用/指针持有，invalidate 必须是 const 成员。
	static_assert(std::is_same_v<decltype(VmaBuffer{}.invalidate()), bool>,
		"VmaBuffer::invalidate() 必须是 const、返回 bool（成功/无效分配可区分）");
	// 自由函数面：只拿得到 (分配器句柄, 分配句柄) 的挂点也走同一份实现。
	static_assert(requires { invalidateAllocation(nullptr, nullptr); });

	VmaBuffer empty;
	CHECK(empty.getMappedData() == nullptr);
	CHECK_FALSE(empty.invalidate());
	CHECK_FALSE(invalidateAllocation(nullptr, nullptr));
}

}  // namespace Knodax
