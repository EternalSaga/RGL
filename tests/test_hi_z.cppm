module;
/**
 * test_hi_z —— 共享 Hi-Z 深度金字塔的**纯数学层** + 渲染图多-mip barrier 修复回归
 * （docs/ssgi_gtao_plan.md 待实施阶段 1 的批 1A）。
 *
 * ## 被测三面
 *   ① `hiZMipExtent` 的逐级尺寸（2 的幂 / NPOT 分辨率，含极小奇数尺寸）；
 *   ② `hiZDownsampleConservative` 的 **NPOT 保守性**（奇数宽末列 / 奇数高末行 / 双奇右下角
 *      3×3 合并）——与后续 compute shader 同一数学定义；
 *   ③ `RgBarrierPlan::levelCount` 与 `materializeBarrier` 的多-mip 子资源范围（修 VVL
 *      layout mismatch 缺口的回归）。
 *
 * ## 期望值出处（不抄被测码）
 *   - mip 尺寸 = 逐级 `max(dim >> 1, 1)` 手算表（1920×1080 / 1280×720 / 15×9 / 13×11）；
 *   - 保守性 = 数学契约：全局极值放在「非保守 2×2 覆盖不到」的末列/末行/右下角，逐级降采样
 *     到顶层后必须精确等于原始极值（min/max 是纯比较，无算术误差）；
 *   - barrier 范围 = `createImageBarrier` 的 `subresourceRange.{baseMipLevel,levelCount}` 语义。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   1. `hiZMipExtent` 某个维度漏 clamp 到 1（返回 0）→ 尺寸表红（15×9 / 13×11 的 level≥4）。
 *   2. 保守降采样删掉奇数宽末列补采（`extraCol` 恒 false）→ 末列与右下角两条阳性锚点红
 *      （顶层漏掉 0.05/0.95）。
 *   3. 删掉奇数高末行补采（`extraRow` 恒 false）→ 末行与右下角两条阳性锚点红。
 *   4. 反向用例守卫：若把测试里的非保守 2×2 对照也「偷偷补采末行末列」，反向对照那条红
 *      （它必须是**真的会漏**，否则「保守性阳性锚点」就没有分辨力）。
 *   5. `RgBarrierPlan::levelCount` 不填（恒 1）或 `materializeBarrier` 不传 `plan.levelCount`
 *      → 多-mip 两条断言红；单-mip 那一条是反向半边（防把 levelCount 硬编码成 8）。
 */
#include <doctest/doctest.h>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import kdxstd 带进来
#include <vulkan/vulkan.h>   // VK_NULL_HANDLE（kdxvk 只出类型别名，不含宏）

export module test_hi_z;

import kdxstd;
import kdxvk;
import hi_z_math;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_feature_compiler;
import runtime_config;
import shadow_config;
import pass_vocabulary;
import vkerror;  // Error（compileRenderGraph 的 expected 失败侧）

namespace Knodax {
namespace {

using Field = std::vector<HiZDepthRange>;

/** 铺一张 width×height 的常量深度区间图（默认 min=max=0.5）。 */
Field makeField(uint32_t width, uint32_t height, float minD = 0.5f, float maxD = 0.5f) {
	return Field(static_cast<size_t>(width) * height, HiZDepthRange{minD, maxD});
}

/** 在 row-major 数组里写一格。 */
void put(Field& f, uint32_t width, uint32_t x, uint32_t y, float minD, float maxD) {
	f[static_cast<size_t>(y) * width + x] = HiZDepthRange{minD, maxD};
}

/**
 * 逐级跑到顶层（对 kHiZMipLevels−1 次降采样），返回最后一层与它实际尺寸。
 * 同时断言每级 `hiZDownsampleExtent` 与 `hiZMipExtent` 同解（尺寸口径唯一）。
 */
struct ChainResult {
	Field top;
	uint32_t width = 0;
	uint32_t height = 0;
};

ChainResult runConservativeChain(Field cur, uint32_t width, uint32_t height) {
	for (uint32_t level = 1; level < kHiZMipLevels; ++level) {
		const auto want = hiZMipExtent(width, height, 1u);
		const auto [dstW, dstH] = hiZDownsampleExtent(width, height);
		CHECK(dstW == want[0]);
		CHECK(dstH == want[1]);
		cur = hiZDownsampleConservative(cur, width, height);
		width = dstW;
		height = dstH;
		REQUIRE(cur.size() == static_cast<size_t>(width) * height);
	}
	return ChainResult{std::move(cur), width, height};
}

/**
 * **非保守** 2×2 参考（只用于反向对照，不是生产实现）：严格只采 `(2x+dx, 2y+dy)`，
 * dx/dy ∈ {0,1}，越界 clamp；**不**补采奇数末列/末行。它会漏掉奇数尺寸的末列/末行极值。
 */
Field naiveDownsample2x2(const Field& src, uint32_t srcWidth, uint32_t srcHeight) {
	const auto [dstW, dstH] = hiZDownsampleExtent(srcWidth, srcHeight);
	Field dst(static_cast<size_t>(dstW) * dstH, HiZDepthRange{});
	for (uint32_t y = 0; y < dstH; ++y)
		for (uint32_t x = 0; x < dstW; ++x) {
			HiZDepthRange acc{};
			bool first = true;
			for (uint32_t dy = 0; dy < 2u; ++dy)
				for (uint32_t dx = 0; dx < 2u; ++dx) {
					const uint32_t px = std::min(x * 2u + dx, srcWidth - 1u);
					const uint32_t py = std::min(y * 2u + dy, srcHeight - 1u);
					const HiZDepthRange v = src[static_cast<size_t>(py) * srcWidth + px];
					if (first) {
						acc = v;
						first = false;
					} else {
						acc.minDepth = std::min(acc.minDepth, v.minDepth);
						acc.maxDepth = std::max(acc.maxDepth, v.maxDepth);
					}
				}
			dst[static_cast<size_t>(y) * dstW + x] = acc;
		}
	return dst;
}

/** 编译图的附件 slot 反查（测试侧自建，不依赖被测查找函数）。 */
RgAttachmentSlot slotOf(const CompiledRenderGraph& g, std::string_view name) {
	for (RgAttachmentSlot i = 0; i < g.attachments.size(); ++i)
		if (g.attachments[i].name == name)
			return i;
	return kRgNoAttachment;
}

/** 编译图的 pass 反查（按名）。 */
const RgPassPlan* passNamed(const CompiledRenderGraph& g, std::string_view name) {
	for (const auto& p : g.passes)
		if (p.name == name)
			return &p;
	return nullptr;
}

/** 某 pass 里针对某附件的 barrier（找不到 = nullptr）。 */
const RgBarrierPlan* barrierFor(const RgPassPlan& p, RgAttachmentSlot slot) {
	for (const auto& b : p.barriers)
		if (b.attachment == slot)
			return &b;
	return nullptr;
}

/** 所有能力都可用（阳性基线；本文件只验图形态，不测能力门）。 */
RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/** 未编译图里按名找 pass 下标（找不到 = passes.size()）。 */
size_t passIndexOfName(const RgGraphDesc& desc, std::string_view name) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].name == name)
			return i;
	return desc.passes.size();
}

/** 未编译图里按名找附件声明（找不到 = nullptr）。 */
const RgAttachmentDesc* attachmentNamed(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& a : desc.attachments)
		if (a.name == name)
			return &a;
	return nullptr;
}

/** 状态里某正交特性是否 enabled（不存在 = false）。 */
bool featureEnabled(const RgGraphState& state, std::string_view id) {
	const auto it = std::ranges::find_if(state.orthogonal,
		[&](const RgFeatureState& f) { return f.id == id; });
	return it != state.orthogonal.end() && it->enabled;
}

/** 只按 hiZ 门造 RuntimeConfig；关掉默认开的 rtgi 去噪两支，避免选中非法的无 RTGI 组合。 */
RuntimeConfig hiZRuntime(bool enabled) {
	RuntimeConfig runtime;
	runtime.rtgiDenoiseShape = false;
	runtime.rtgiDenoiseSplitTail = false;
	runtime.hiZ = enabled;
	// 默认 di 槽是 `di.raster`，它自身 requiresFeatures hi_z ⟹ 会按需把 hi_z 拉起；
	// 本文件测 hi_z 自身开关，用 `di.restir` 隔离开。
	runtime.diProducer = "restir";
	return runtime;
}

}  // namespace

TEST_CASE("hi_z: 每层 mip 尺寸（2 的幂与 NPOT，逐级 max(dim>>1,1)）") {
	struct Case {
		uint32_t w;
		uint32_t h;
		std::array<std::array<uint32_t, 2>, kHiZMipLevels> want;
	};
	constexpr std::array<Case, 4> cases{{
		// 1920×1080：1080>>4=67（floor），>>7=8
		{1920, 1080, {{{1920, 1080}, {960, 540}, {480, 270}, {240, 135}, {120, 67},
			{60, 33}, {30, 16}, {15, 8}}}},
		// 1280×720
		{1280, 720, {{{1280, 720}, {640, 360}, {320, 180}, {160, 90}, {80, 45},
			{40, 22}, {20, 11}, {10, 5}}}},
		// 15×9（双奇小图）：level3 起钳到 1
		{15, 9, {{{15, 9}, {7, 4}, {3, 2}, {1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}}}},
		// 13×11（双奇）：13>>1=6, 11>>1=5 → 6×5 → 3×2 → 1×1
		{13, 11, {{{13, 11}, {6, 5}, {3, 2}, {1, 1}, {1, 1}, {1, 1}, {1, 1}, {1, 1}}}},
	}};
	for (const auto& c : cases) {
		for (uint32_t level = 0; level < kHiZMipLevels; ++level) {
			const auto got = hiZMipExtent(c.w, c.h, level);
			INFO(c.w << "x" << c.h << " level " << level);
			CHECK(got[0] == c.want[level][0]);
			CHECK(got[1] == c.want[level][1]);
		}
	}
	// 正向锚点：kHiZMipLevels 固定 8（1080p 下 mip7 = 15×8）。
	CHECK(kHiZMipLevels == 8u);
}

TEST_CASE("hi_z: 奇数尺寸末列极值经逐级保守降采样到顶层仍精确捕获（阳性锚点）") {
	// 15×9（宽高皆奇）把全局 min=0.05 / max=0.95 放在**末列**（x=14, y=4 非末行）。
	// 非保守 2×2 会在 level1 漏掉 x=14（x=6→12,13）⟹ 顶层漏极值。
	Field f = makeField(15, 9);
	put(f, 15, 14, 4, 0.05f, 0.95f);
	// 阳性锚点自证：先把被测动作绝不可能产出的值铺进去并回读（防测试写错）。
	REQUIRE(f[4 * 15 + 14].minDepth == 0.05f);
	REQUIRE(f[4 * 15 + 14].maxDepth == 0.95f);
	const ChainResult top = runConservativeChain(f, 15, 9);
	REQUIRE(top.width == 1u);
	REQUIRE(top.height == 1u);
	REQUIRE(top.top.size() == 1u);
	CHECK(top.top[0].minDepth == 0.05f);
	CHECK(top.top[0].maxDepth == 0.95f);
	// 中间层（level1 的 7×4）也必须在覆盖该像素的 texel 保留极值。
	const auto l1 = hiZDownsampleConservative(f, 15, 9);
	REQUIRE(l1.size() == 7u * 4u);
	CHECK(l1[2 * 7 + 6].minDepth == 0.05f);
	CHECK(l1[2 * 7 + 6].maxDepth == 0.95f);
}

TEST_CASE("hi_z: 奇数尺寸末行极值经逐级保守降采样到顶层仍精确捕获（阳性锚点）") {
	// 15×9 把全局极值放在**末行**（y=8, x=7 非末列）。非保守 2×2 只采 y=6,7 ⟹ 漏行 8。
	Field f = makeField(15, 9);
	put(f, 15, 7, 8, 0.05f, 0.95f);
	REQUIRE(f[8 * 15 + 7].minDepth == 0.05f);
	const ChainResult top = runConservativeChain(f, 15, 9);
	REQUIRE(top.width == 1u);
	REQUIRE(top.height == 1u);
	CHECK(top.top[0].minDepth == 0.05f);
	CHECK(top.top[0].maxDepth == 0.95f);
}

TEST_CASE("hi_z: 双奇右下角 (W-1,H-1) 3×3 合并捕获极值 + 非保守 2×2 会漏（反向对照）") {
	// 15×9 的右下角 (14,8)。保守实现：level1 x=6,z=? 合并 3×3（列 12..14、行 6..8）。
	// 非保守 2×2 既漏列 14 又漏行 8 ⟹ 顶层只能是背景 0.5。
	Field f = makeField(15, 9);
	put(f, 15, 14, 8, 0.05f, 0.95f);
	REQUIRE(f[8 * 15 + 14].minDepth == 0.05f);
	const ChainResult top = runConservativeChain(f, 15, 9);
	REQUIRE(top.width == 1u);
	REQUIRE(top.height == 1u);
	CHECK(top.top[0].minDepth == 0.05f);
	CHECK(top.top[0].maxDepth == 0.95f);

	// 反向对照：同一张图走非保守 2×2 ⟹ 顶层必须**漏掉**极值（min 仍是 0.5、max 仍是 0.5）。
	// 这条钉住「上面两条阳性锚点有分辨力」：若对照本身也补采末行末列，它会一起绿 = 摆设。
	Field naive = f;
	uint32_t w = 15, h = 9;
	for (uint32_t level = 1; level < kHiZMipLevels; ++level) {
		naive = naiveDownsample2x2(naive, w, h);
		const auto [nw, nh] = hiZDownsampleExtent(w, h);
		w = nw;
		h = nh;
	}
	REQUIRE(w == 1u);
	REQUIRE(h == 1u);
	REQUIRE(naive.size() == 1u);
	CHECK(naive[0].minDepth > 0.05f);  // 漏了全局最小 = 0.5 > 0.05
	CHECK(naive[0].maxDepth < 0.95f);  // 漏了全局最大 = 0.5 < 0.95
	CHECK(naive[0].minDepth == 0.5f);
	CHECK(naive[0].maxDepth == 0.5f);

	// 13×11（双奇、更小）同一形态的第二个阳性锚点。
	Field f2 = makeField(13, 11);
	put(f2, 13, 12, 10, 0.02f, 0.98f);
	const ChainResult top2 = runConservativeChain(f2, 13, 11);
	REQUIRE(top2.width == 1u);
	REQUIRE(top2.height == 1u);
	CHECK(top2.top[0].minDepth == 0.02f);
	CHECK(top2.top[0].maxDepth == 0.98f);
}

TEST_CASE("hi_z: 降采样非法尺寸/长度返回空（反向守卫）") {
	Field f = makeField(4, 4);
	CHECK(hiZDownsampleConservative(f, 0, 4).empty());
	CHECK(hiZDownsampleConservative(f, 4, 0).empty());
	CHECK(hiZDownsampleConservative(f, 3, 4).empty());  // 长度不匹配（4×4 vs 3×4）
	// 合法 4×4 → 2×2（偶偶边界，不补采）。
	const auto d = hiZDownsampleConservative(f, 4, 4);
	REQUIRE(d.size() == 4u);
	CHECK(d[0].minDepth == 0.5f);
}

TEST_CASE("render_graph: RgBarrierPlan::levelCount 覆盖整条 mip 链（多-mip 8 / 单-mip 1）") {
	// 图：geometry 写 swapchain（让图有合法成片消费者），
	// write8（compute）写 m8（8 mip）→ read8（compute）采 m8 的 sampleRead 并写 m1（单 mip）。
	// 期望：m8 的两次 barrier 都是 levelCount=8（写 Undefined→General + 读 General→SRO），
	//       m1 的 barrier 是 levelCount=1（反向半边：防把 levelCount 硬编码成 8）。
	RgGraphDesc d;
	d.attachments = {
		RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain},
		RgAttachmentDesc{.name = "m8", .kind = RgAttachmentKind::offscreen,
			.format = "rgba16_sfloat", .storageImage = true, .mipLevels = 8u},
		RgAttachmentDesc{.name = "m1", .kind = RgAttachmentKind::offscreen,
			.format = "rgba16_sfloat", .storageImage = true, .mipLevels = 1u},
	};
	d.passes = {
		RgPassDesc{.name = "geometry", .kind = RgPassKind::drawMesh, .state = "opaque",
			.drawSource = "opaque",
			.outputs = {RgPassAttachment{.attachment = "swapchain",
				.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}}},
		RgPassDesc{.name = "write8", .kind = RgPassKind::compute, .state = "water",
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u},
				.dispatch = RgComputeDispatch::imageExtent, .sizeFrom = "m8"},
			.outputs = {RgPassAttachment{.attachment = "m8",
				.usage = RgUsage::storageImageWrite}}},
		RgPassDesc{.name = "read8", .kind = RgPassKind::compute, .state = "water",
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u},
				.dispatch = RgComputeDispatch::imageExtent, .sizeFrom = "m1"},
			.outputs = {RgPassAttachment{.attachment = "m1",
				.usage = RgUsage::storageImageWrite}},
			.inputs = {RgPassAttachment{.attachment = "m8",
				.usage = RgUsage::sampleRead}}},
	};
	auto compiled = compileRenderGraph(d);
	REQUIRE(compiled.has_value());
	const CompiledRenderGraph& g = *compiled;
	const RgAttachmentSlot m8 = slotOf(g, "m8");
	const RgAttachmentSlot m1 = slotOf(g, "m1");
	REQUIRE(m8 != kRgNoAttachment);
	REQUIRE(m1 != kRgNoAttachment);
	const RgPassPlan* write8 = passNamed(g, "write8");
	const RgPassPlan* read8 = passNamed(g, "read8");
	REQUIRE(write8 != nullptr);
	REQUIRE(read8 != nullptr);

	// 写侧（Undefined→General）与读侧（General→SRO）两条都覆盖全部 8 mip。
	const RgBarrierPlan* wb = barrierFor(*write8, m8);
	const RgBarrierPlan* rb = barrierFor(*read8, m8);
	REQUIRE(wb != nullptr);
	REQUIRE(rb != nullptr);
	CHECK(wb->levelCount == 8u);
	CHECK(wb->newLayout == vk::ImageLayout::eGeneral);
	CHECK(rb->levelCount == 8u);
	CHECK(rb->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
	// 物化后的子资源范围逐位等于计划（baseMipLevel=0 / levelCount=8）。
	const vk::ImageMemoryBarrier2 wm
		= materializeBarrier(*wb, VK_NULL_HANDLE, vk::ImageLayout::eUndefined);
	CHECK(wm.subresourceRange.baseMipLevel == 0u);
	CHECK(wm.subresourceRange.levelCount == 8u);
	CHECK(wm.subresourceRange.aspectMask == vk::ImageAspectFlagBits::eColor);
	const vk::ImageMemoryBarrier2 rm
		= materializeBarrier(*rb, VK_NULL_HANDLE, vk::ImageLayout::eGeneral);
	CHECK(rm.subresourceRange.baseMipLevel == 0u);
	CHECK(rm.subresourceRange.levelCount == 8u);
	CHECK(rm.oldLayout == vk::ImageLayout::eGeneral);
	CHECK(rm.newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);

	// 反向半边：单 mip 附件 m1 的 barrier 必须是 levelCount=1（防硬编码 8）。
	const RgBarrierPlan* sb = barrierFor(*read8, m1);
	REQUIRE(sb != nullptr);
	CHECK(sb->levelCount == 1u);
	const vk::ImageMemoryBarrier2 sm
		= materializeBarrier(*sb, VK_NULL_HANDLE, vk::ImageLayout::eUndefined);
	CHECK(sm.subresourceRange.baseMipLevel == 0u);
	CHECK(sm.subresourceRange.levelCount == 1u);
}

// ═══════════════════════════════════════════════════════════════════════════
// 批 1C：planHiZ 形状（附件规格 / pass 位置 / barrier 多 mip / 幂等 / 拒绝 / 撤回）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("planHiZ：附件多 mip 规格 + pass 在 geometry 之后 light 之前 + 编译 barrier levelCount=8") {
	RuntimeConfig runtime = hiZRuntime(true);
	ShadowConfig shadow;
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgCapability capability = allCapabilities();
	const RgGraphState state = builtinIntent(runtime, shadow);
	const RgResolutionReport report = resolve(state, catalog, capability);
	CHECK(featureEnabled(state, "hi_z"));

	// 基线里把 geometry 的 depth storeOp 改成 dontCare，证明 plan 的 patchStoreOp 真的补回 store。
	RgGraphDesc desc = deferredRenderGraphDesc();
	bool patchedSource = false;
	for (auto& out : desc.passes[passIndexOfName(desc, "geometry")].outputs)
		if (out.attachment == kDepthName && out.usage == RgUsage::depthWrite) {
			out.storeOp = RgStoreOp::dontCare;
			patchedSource = true;
		}
	REQUIRE(patchedSource);
	const RgRefusal refusal = adoptFeature(desc, catalog, state, report, "hi_z");
	REQUIRE_MESSAGE(!refusal.refused(), refusal.message);

	// 附件 = hiZAttachmentDesc 单源：hi_z / offscreen / rg32_sfloat / extent {0,0} /
	// kHiZMipLevels 级 / STORAGE|SAMPLED / 前 8 项 storage General + 末项全 mip sampled SRO。
	const RgAttachmentDesc* hiZ = attachmentNamed(desc, kHiZName);
	REQUIRE(hiZ != nullptr);
	CHECK(hiZ->format == kHiZFormat);
	CHECK(hiZ->format == "rg32_sfloat");
	CHECK(hiZ->kind == RgAttachmentKind::offscreen);
	CHECK(hiZ->extent[0] == 0u);
	CHECK(hiZ->extent[1] == 0u);
	CHECK(hiZ->mipLevels == kHiZMipLevels);
	CHECK(hiZ->mipLevels == 8u);
	CHECK(hiZ->usage == (vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled));
	REQUIRE(hiZ->descriptors.size() == kHiZMipLevels + 1u);
	for (uint32_t mip = 0; mip < kHiZMipLevels; ++mip) {
		INFO("storage descriptor mip=" << mip);
		CHECK(hiZ->descriptors[mip].mipLevel == mip);
		CHECK(hiZ->descriptors[mip].mipCount == 1u);
		CHECK(hiZ->descriptors[mip].type == vk::DescriptorType::eStorageImage);
		CHECK(hiZ->descriptors[mip].layout == vk::ImageLayout::eGeneral);
	}
	CHECK(hiZ->descriptors[kHiZMipLevels].mipLevel == 0u);
	CHECK(hiZ->descriptors[kHiZMipLevels].mipCount == kHiZMipLevels);
	CHECK(hiZ->descriptors[kHiZMipLevels].type == vk::DescriptorType::eSampledImage);
	CHECK(hiZ->descriptors[kHiZMipLevels].layout == vk::ImageLayout::eShaderReadOnlyOptimal);

	// 位置：geometry → hi_z → ao → light（insertPassAfter(depthWriter) 天然在 ao/light 之前）。
	const size_t geometryAt = passIndexOfName(desc, "geometry");
	const size_t hiZAt = passIndexOfName(desc, kHiZPassName);
	const size_t aoAt = passIndexOfName(desc, "ao");
	const size_t lightAt = passIndexOfName(desc, "light");
	REQUIRE(geometryAt < desc.passes.size());
	REQUIRE(hiZAt < desc.passes.size());
	REQUIRE(aoAt < desc.passes.size());
	REQUIRE(lightAt < desc.passes.size());
	CHECK(hiZAt == geometryAt + 1u);
	CHECK(hiZAt < aoAt);
	CHECK(aoAt < lightAt);

	// 深度写者的 storeOp 已补回 store（阳性锚点：上面把它改成 dontCare 才落图）。
	bool depthStored = false;
	for (const auto& out : desc.passes[geometryAt].outputs)
		if (out.attachment == kDepthName && out.usage == RgUsage::depthWrite)
			depthStored = out.storeOp == RgStoreOp::store;
	CHECK(depthStored);

	// pass 形状：compute / state = hi_z / bodyOwned / 读 depth sampleRead / 写 hi_z storageImageWrite。
	const RgPassDesc& pass = desc.passes[hiZAt];
	CHECK(pass.kind == RgPassKind::compute);
	CHECK(pass.state == kHiZState);
	CHECK(pass.compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});
	CHECK(pass.compute.dispatch == RgComputeDispatch::bodyOwned);
	REQUIRE(pass.inputs.size() == 1u);
	CHECK(pass.inputs[0].attachment == kDepthName);
	CHECK(pass.inputs[0].usage == RgUsage::sampleRead);
	REQUIRE(pass.outputs.size() == 1u);
	CHECK(pass.outputs[0].attachment == kHiZName);
	CHECK(pass.outputs[0].usage == RgUsage::storageImageWrite);

	// 编译：图产 barrier，写侧 hi_z 附件的多 mip barrier 覆盖全部 8 级（General）。
	auto compiled = compileRenderGraph(desc);
	REQUIRE_MESSAGE(compiled.has_value(), "编译失败");
	const CompiledRenderGraph& g = *compiled;
	const RgAttachmentSlot hiZSlot = slotOf(g, kHiZName);
	REQUIRE(hiZSlot != kRgNoAttachment);
	const RgPassPlan* hiZPlan = passNamed(g, kHiZPassName);
	REQUIRE(hiZPlan != nullptr);
	const RgBarrierPlan* writeBarrier = barrierFor(*hiZPlan, hiZSlot);
	REQUIRE(writeBarrier != nullptr);
	CHECK(writeBarrier->levelCount == kHiZMipLevels);
	CHECK(writeBarrier->levelCount == 8u);
	CHECK(writeBarrier->newLayout == vk::ImageLayout::eGeneral);
}

TEST_CASE("planHiZ 幂等：同一份 desc 二次调用返回空 ops") {
	RgGraphDesc desc = deferredRenderGraphDesc();
	RuntimeConfig runtime = hiZRuntime(true);
	ShadowConfig shadow;
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgGraphState state = builtinIntent(runtime, shadow);
	const RgResolutionReport report = resolve(state, catalog, allCapabilities());
	REQUIRE_FALSE(adoptFeature(desc, catalog, state, report, "hi_z").refused());
	const RgFeaturePlan second = planHiZ(desc, RgPlanInput{});
	CHECK_FALSE(second.refusal.refused());
	CHECK(second.ops.empty());
	// 再 adopt 也不长第二份。
	const size_t passesBefore = desc.passes.size();
	const size_t attachmentsBefore = desc.attachments.size();
	const RgRefusal again = adoptFeature(desc, catalog, state, report, "hi_z");
	CHECK_FALSE(again.refused());
	CHECK(desc.passes.size() == passesBefore);
	CHECK(desc.attachments.size() == attachmentsBefore);
}

TEST_CASE("planHiZ 拒绝面：缺 depth 写者 = missingAnchor（结构化拒绝）") {
	RgGraphDesc bare;
	bare.passes.push_back(RgPassDesc{.name = "geometry", .kind = RgPassKind::drawMesh,
		.state = "opaque", .drawSource = "opaque"});
	const RgFeaturePlan plan = planHiZ(bare, RgPlanInput{});
	CHECK(plan.refusal.code == RgRefusalCode::missingAnchor);
	CHECK(plan.refusal.feature == "hi_z");
	CHECK(plan.refusal.anchor == kDepthName);
	CHECK(plan.ops.empty());
}

TEST_CASE("planHiZ 撤回：hi_z 关态不进生效集、adopt 拒绝 featureNotActive 且图回到基线") {
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgCapability capability = allCapabilities();
	ShadowConfig shadow;
	RuntimeConfig offRuntime = hiZRuntime(false);
	const RgGraphState offState = builtinIntent(offRuntime, shadow);
	const RgResolutionReport offReport = resolve(offState, catalog, capability);
	CHECK_FALSE(featureEnabled(offState, "hi_z"));

	const RgGraphDesc baseline = deferredRenderGraphDesc();
	RgGraphDesc desc = baseline;
	const RgRefusal refusal = adoptFeature(desc, catalog, offState, offReport, "hi_z");
	CHECK(refusal.code == RgRefusalCode::featureNotActive);
	// 撤回口径 = 同一份 base + 关态重算：pass/附件一个不多、图回到基线。
	CHECK(passIndexOfName(desc, kHiZPassName) == desc.passes.size());
	CHECK(attachmentNamed(desc, kHiZName) == nullptr);
	CHECK(desc.passes.size() == baseline.passes.size());
	CHECK(desc.attachments.size() == baseline.attachments.size());
}

}  // namespace Knodax
