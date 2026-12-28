module;
/**
 * test_rt_tlas_ring —— 骨骼动画 C2a 的**纯 CPU** 轮换判据（零设备、零窗口，`just test` 就跑）。
 *
 * ## 被测对象
 * `kdx/rt_assembly.cppm` 的 `kTlasFrameSlots` / `kPreviousTlasRingSlots` / `PreviousTlasRing`
 * 三个名字。这一段是本批唯一"错了以后截图与 VVL 都看不见"的面：地址轮换写死成常量、
 * ring 枚数与帧槽数脱钩、或把"两枚地址非 0"这道建成检查去掉，画面照常、`--sync` 也不响
 * （C2a 还没有消费者），只有真机日志里两枚 addr 与 frameSlot 的对应关系能看出来。
 * 设备侧的分配/克隆读数走 `just smoke --config-base qa/configs/di_point --set rtgi.dynamic_tlas=true`。
 *
 * ## 🔴 变异红线（哪个改坏形态让哪条用例红）
 *  M1 `PreviousTlasRing::slot` 改成恒返回 0 → 「轮换 0/1/0/1」红（第 2、4 帧读到 addr0）；
 *  M2 枚数常量 2→3 → 编译期 static_assert 先红；把 static_assert 也删 → 「枚数一致性」红；
 *  M3 `ready()` 去掉 size 检查（只看地址） → 「size=0 不算建成」红；
 *  M4 `ready()` 的 all_of 改成 any_of → 「半环不算建成」红；
 *  M5 `address()` 绕过 `slot()` 直接 `addresses[frameSlot]` → 轮换用例红（与其调用点同源）。
 */
#include <doctest/doctest.h>

export module test_rt_tlas_ring;

import kdxstd;
import rt_assembly;

namespace Knodax {
namespace {

/** 两枚可辨地址（低位故意不同：轮换错一格就读出另一个值，不是靠"非零"蒙过去）。 */
constexpr uint64_t kAddr0 = 0xffff'8001'2345'6000ull;
constexpr uint64_t kAddr1 = 0xffff'8001'9876'5400ull;

PreviousTlasRing builtRing() {
	PreviousTlasRing ring;
	ring.addresses = {kAddr0, kAddr1};
	ring.sizeBytes = 91712u;  // 与 C1 实测的动态 BLAS backing 同量级；本处只当非零哨兵
	return ring;
}

}  // namespace

TEST_CASE("rt_tlas_ring: 帧槽→previous 槽按 0/1/0/1 轮换，地址跟着换") {
	const auto ring = builtRing();
	CHECK(ring.slot(0u) == 0u);
	CHECK(ring.slot(1u) == 1u);
	CHECK(ring.slot(2u) == 0u);
	CHECK(ring.slot(3u) == 1u);
	// 地址必须走同一个 slot()（M5 的判据）：逐帧期望值写死，不抄被测码。
	CHECK(ring.address(0u) == kAddr0);
	CHECK(ring.address(1u) == kAddr1);
	CHECK(ring.address(2u) == kAddr0);
	CHECK(ring.address(3u) == kAddr1);
	// 大帧号不得越界（取模而非"帧号即下标"）
	CHECK(ring.slot(1025u) == 1u);
	CHECK(ring.address(1024u) == kAddr0);
}

TEST_CASE("rt_tlas_ring: ring 枚数 == 帧槽数（两处常量不许各自漂）") {
	CHECK(kPreviousTlasRingSlots == 2u);
	CHECK(kTlasFrameSlots == 2u);
	CHECK(kPreviousTlasRingSlots == kTlasFrameSlots);
	CHECK(PreviousTlasRing{}.addresses.size() == kTlasFrameSlots);
}

TEST_CASE("rt_tlas_ring: 建成判定 = size 非 0 **且**两枚地址都非 0（门关 = 全 0）") {
	PreviousTlasRing empty;
	CHECK_FALSE(empty.ready());  // 门关：零分配

	const auto full = builtRing();
	CHECK(full.ready());         // 阳性锚点：真建成必须判建成

	auto half = builtRing();
	half.addresses[1] = 0u;
	CHECK_FALSE(half.ready());   // 半环不算建成（M4）

	auto noSize = builtRing();
	noSize.sizeBytes = 0u;
	CHECK_FALSE(noSize.ready()); // size 为 0 不算建成（M3）

	auto noAddr0 = builtRing();
	noAddr0.addresses[0] = 0u;
	CHECK_FALSE(noAddr0.ready());
}

}  // namespace Knodax
