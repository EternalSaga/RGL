module;
/**
 * test_graphics_pass —— 渲染图 **graphics pass 档**与 GraphicsRegistry（下一批收口第 2 刀）
 *
 * ## 被测契约（三句话）
 *
 *  1. `RgPassKind::graphics` 的 pass 由节点体录完整图形段：图只做位置/依赖/校验。节点体
 *     **自持**渲染目标时编译产物里它没有 colors/depth/blitTarget 条目，它的 buffer 输入输出
 *     **不进任何 barrier 计划**；声明图属 `colorWrite`/`depthWrite` 时图照常产 colors/depth
 *     条目与布局转换（barrier），执行器再把解析好的目标（`GraphicsPassTargets`）交给节点体。
 *  2. 申报白名单：state 必填、drawSource 必须为空、输入只准 sampleRead/storageRead/
 *     storageImageRead、输出只准 storageWrite/storageImageWrite/storageImageReadWrite/
 *     colorWrite/depthWrite（readwrite 只进 outputs）。
 *  3. `GraphicsRegistry`：add/find/contains + 重名与空 body 当场抛（两个模块不能抢同一 state）。
 *
 * ## 变异红线（哪个变异让我红；答不出 = 摆设）
 *
 *   G1. precheckPass 的 graphics 分派删掉（case 改 return {}）→ 组 2 拒绝用例全红。
 *   G2. 输入白名单放宽成任意 usage → 组 2 的 colorWrite 输入用例红。
 *   G3. `GraphicsRegistry::add` 的重名 throw 删掉 → 组 1 重名拒绝红。
 *   G4. `planBeginRenderingEntry` 把 graphics 的 storage 输出误记成 blit 目标 → 组 3 红。
 *   G5. 预检不放行 graphics 的 colorWrite → 组 4 正例红（图属颜色目标编不过）。
 *   G6. `buildGraphicsPassTargets` 不按 pass.colors 填（漏条目 / 错序 / 错字段）→ 组 4 映射红。
 *   G7. `buildGraphicsPassTargets` 空 view 静默放行（不 throw）→ 组 4 反例红。
 */
#include <doctest/doctest.h>
#include <cstring>  // std::memcpy：假句柄按位造值（VkImageView 可能是整数或指针）
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import kdxstd 带进来
#include <string>
#include <string_view>

export module test_graphics_pass;

import kdxstd;
import kdxvk;
import vkerror;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import graphics_registry;
import frame_draw_list;
import state_kit;        // record 签名的动态状态参数（fake 不读值）
import pass_vocabulary;  // kIzbMaskState（graphicsPass 档的合法 state 样例）

namespace Knodax {
namespace {

/** 无设备假 body：只验注册表的所有权与注入，不验录制（录制要真 CommandBuffer）。 */
class FakeGraphicsBody final : public GraphicsPassBody {
public:
	void setFrameContext(const FrameDrawList& list) override {
		seen = &list;  // 引用只在本次 record 有效；同帧断言用
		++contextCalls;
	}
	void record(vk::raii::CommandBuffer&, const RgPassPlan&, vk::Extent2D,
		const StateKit&, const GraphicsPassTargets&) override {
		++calls;
	}
	const FrameDrawList* seen = nullptr;
	uint32_t contextCalls = 0;
	uint32_t calls = 0;
};

/** 编译一张图并取错误消息（期望它**必然**失败；绿 = 空串）。 */
std::string errOfBuild(const RgGraphDesc& d) {
	const auto g = compileRenderGraph(d);
	return g.has_value() ? std::string{} : g.error().message;
}

/**
 * 最小 graphics 图：geometry（drawMesh 写 depth）→ custom（graphics 读 buf_in、写 buf_out）
 * → tonemap（drawLight 上屏）。两枚 buffer 由用例前置注册。
 */
RgGraphDesc graphicsGraph(RgUsage inputUsage = RgUsage::storageRead,
	RgUsage outputUsage = RgUsage::storageWrite, std::string drawSource = {}) {
	return RgGraphDesc{
		.attachments = {
			RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain},
			RgAttachmentDesc{.name = "depth", .kind = RgAttachmentKind::depth},
			// 读侧 resident：本用例只测 pass 机制，不想造一条"图内写×读共享"（那会要求
			// kAttachmentSyncEdges 里有表行，属于另一条判据的测试面）。
			RgAttachmentDesc{.name = "gbufIn", .kind = RgAttachmentKind::buffer,
				.resident = true},
			RgAttachmentDesc{.name = "gbufOut", .kind = RgAttachmentKind::buffer},
		},
		.passes = {
			RgPassDesc{.name = "geometry", .kind = RgPassKind::drawMesh, .state = "opaque",
				.drawSource = "opaque",
				.outputs = {RgPassAttachment{.attachment = "depth",
					.usage = RgUsage::depthWrite}}},
			RgPassDesc{.name = "custom", .kind = RgPassKind::graphics,
				.state = std::string{kIzbMaskState}, .drawSource = std::move(drawSource),
				.outputs = {RgPassAttachment{.attachment = "gbufOut", .usage = outputUsage}},
				.inputs = {RgPassAttachment{.attachment = "gbufIn", .usage = inputUsage}}},
			RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
				.outputs = {RgPassAttachment{.attachment = "swapchain",
					.usage = RgUsage::colorWrite}}},
		},
	};
}

void registerGraphicsBuffers() {
	registerBufferAttachment("gbufIn", [] { return vk::DeviceSize{128}; });
	registerBufferAttachment("gbufOut", [] { return vk::DeviceSize{128}; });
}

const RgPassPlan* passNamed(const CompiledRenderGraph& g, std::string_view name) {
	for (const auto& p : g.passes)
		if (p.name == name)
			return &p;
	return nullptr;
}

/** 附件名 → slot（编译产物里的顺序表；未注册 = kRgNoAttachment）。 */
RgAttachmentSlot slotOf(const CompiledRenderGraph& g, std::string_view name) {
	for (size_t i = 0; i < g.attachments.size(); ++i)
		if (g.attachments[i].name == name)
			return static_cast<RgAttachmentSlot>(i);
	return kRgNoAttachment;
}

/** 本 pass 的 barrier 计划里该 slot 的 newLayout（无条目 = nullopt）。 */
std::optional<vk::ImageLayout> barrierNewLayout(const RgPassPlan& p, RgAttachmentSlot slot) {
	for (const auto& b : p.barriers)
		if (b.attachment == slot)
			return b.newLayout;
	return std::nullopt;
}

/**
 * 无设备测试用的假 view 句柄：只需非空且按 slot 可区分，永不进 Vulkan 调用。
 * 按位造值（memcpy）而不是 reinterpret_cast：VkImageView 在 32/64 位下可能是整数或指针，
 * 两种定义都编译且非空。
 */
vk::ImageView fakeView(RgAttachmentSlot slot) {
	using Native = vk::ImageView::CType;
	Native raw{};
	const uint64_t id = 0x1000u + static_cast<uint64_t>(slot);
	static_assert(sizeof(id) >= sizeof(raw));
	std::memcpy(&raw, &id, sizeof(raw));
	return vk::ImageView{raw};
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：GraphicsRegistry（无设备）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("GraphicsRegistry：add/find/contains，重名与空 body 当场抛") {
	GraphicsRegistry registry;
	CHECK_FALSE(registry.contains("izb_mask"));
	CHECK(registry.find("izb_mask") == nullptr);
	registry.add(std::make_unique<FakeGraphicsBody>(), "izb_mask");
	REQUIRE(registry.contains("izb_mask"));
	REQUIRE(registry.find("izb_mask") != nullptr);
	// 重名 = 装配错（第二个 add 被拒，所有权留在第一个）
	CHECK_THROWS_AS(registry.add(std::make_unique<FakeGraphicsBody>(), "izb_mask"),
		std::invalid_argument);
	CHECK_THROWS_AS(registry.add(nullptr, "other"), std::invalid_argument);
	CHECK_FALSE(registry.contains("other"));
}

TEST_CASE("GraphicsPassBody 契约：执行器在 record 前注入同一份 FrameDrawList") {
	GraphicsRegistry registry;
	registry.add(std::make_unique<FakeGraphicsBody>(), "izb_mask");
	auto* body = static_cast<FakeGraphicsBody*>(registry.find("izb_mask"));
	REQUIRE(body != nullptr);
	FrameDrawList list{};
	body->setFrameContext(list);
	CHECK(body->seen == &list);
	CHECK(body->contextCalls == 1);
	CHECK(body->calls == 0);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：graphics pass 的申报白名单（拒绝面）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("graphics pass 申报白名单：draws / 非法 usage / 空 state 逐条点名") {
	registerGraphicsBuffers();
	// 正向锚点：合法形态必须过（否则下面的拒绝可能只是"图本来就编不过"）。
	{
		const auto d = graphicsGraph();
		const auto g = compileRenderGraph(d);
		REQUIRE_MESSAGE(g.has_value(), errOfBuild(d).c_str());
	}
	// 带 draws：画什么归节点体。
	{
		const auto msg = errOfBuild(graphicsGraph(RgUsage::storageRead, RgUsage::storageWrite,
			"opaque"));
		CHECK(msg.find("graphics pass 'custom' must not declare draws") != std::string::npos);
	}
	// 输入用了 colorWrite：输入侧不接渲染附件角色。
	{
		const auto msg = errOfBuild(graphicsGraph(RgUsage::colorWrite));
		CHECK(msg.find("graphics pass 'custom' input 'gbufIn' must be sampleRead, storageRead "
		               "or storageImageRead") != std::string::npos);
	}
	// 输出用了 transferWrite（blit 专用）：预检白名单仍拒。
	{
		const auto msg = errOfBuild(graphicsGraph(RgUsage::storageRead, RgUsage::transferWrite));
		CHECK(msg.find("graphics pass 'custom' output 'gbufOut' must be storageWrite, "
		               "storageImageWrite, storageImageReadWrite, colorWrite or depthWrite")
			!= std::string::npos);
	}
	// 输出 colorWrite 落在 **buffer** 上：预检已放行 graphics 的颜色目标，但 storage 三方
	// 匹配仍拒（buffer 没有渲染语义）——两条判据各管一段，不互相顶替。
	{
		const auto msg = errOfBuild(graphicsGraph(RgUsage::storageRead, RgUsage::colorWrite));
		CHECK(msg.find("references buffer attachment 'gbufOut' with non-storage usage")
			!= std::string::npos);
	}
	// 空 state。
	{
		auto d = graphicsGraph();
		d.passes[1].state.clear();
		const auto msg = errOfBuild(d);
		CHECK(msg.find("graphics pass 'custom' requires non-empty state") != std::string::npos);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：编译产物形状（不进渲染条目 / buffer 不进 barrier）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("graphics pass 编译产物：无 colors/depth/blitTarget，buffer 读写不进 barrier") {
	registerGraphicsBuffers();
	const auto d = graphicsGraph();
	const auto g = compileRenderGraph(d);
	REQUIRE_MESSAGE(g.has_value(), errOfBuild(d).c_str());
	const auto* plan = passNamed(*g, "custom");
	REQUIRE(plan != nullptr);
	CHECK(plan->kind == RgPassKind::graphics);
	CHECK(plan->state == kIzbMaskState);
	CHECK(plan->colors.empty());
	CHECK_FALSE(plan->depth.has_value());
	CHECK_FALSE(plan->blitSource.has_value());
	CHECK_FALSE(plan->blitTarget.has_value());
	CHECK(plan->barriers.empty());  // 两枚 buffer 附件都是 plan-only
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：图属颜色目标（graphics pass 声明 colorWrite）+ targets 纯映射
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("graphics pass 图属颜色目标：colorWrite 进 colors + 布局链，下游 sampleRead 转 SRO") {
	// 图：geometry 写 depth → vfx_draw（graphics，写图属 offscreen vfx_out，读 depth）→
	// tonemap（drawLight，读 vfx_out、上屏）。判据 = 编译通过 + colors 条目逐字段 +
	// 两条布局转换（首写 undefined→CAO、下游读 CAO→SRO）。
	// 变异红线：预检不放行 graphics 的 colorWrite（G5）→ REQUIRE(compiled) 红；
	// planBeginRenderingEntry 漏收 graphics 的 colorWrite → colors 断言红。
	const RgGraphDesc desc{
		.attachments = {
			RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain},
			RgAttachmentDesc{.name = "depth", .kind = RgAttachmentKind::depth},
			RgAttachmentDesc{.name = "vfx_out", .kind = RgAttachmentKind::offscreen,
				.format = "rgba16_sfloat"},
		},
		.passes = {
			RgPassDesc{.name = "geometry", .kind = RgPassKind::drawMesh, .state = "opaque",
				.drawSource = "opaque",
				.outputs = {RgPassAttachment{.attachment = "depth",
					.usage = RgUsage::depthWrite}}},
			RgPassDesc{.name = "vfx_draw", .kind = RgPassKind::graphics,
				.state = std::string{kIzbMaskState},
				.outputs = {RgPassAttachment{.attachment = "vfx_out",
					.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
					.storeOp = RgStoreOp::store,
					.clear = RgClearValue{{0.1f, 0.2f, 0.3f, 0.4f}, 0.0f}}},
				.inputs = {RgPassAttachment{.attachment = "depth",
					.usage = RgUsage::sampleRead}}},
			RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
				.outputs = {RgPassAttachment{.attachment = "swapchain",
					.usage = RgUsage::colorWrite}},
				.inputs = {RgPassAttachment{.attachment = "vfx_out",
					.usage = RgUsage::sampleRead}}},
		},
	};
	const auto compiled = compileRenderGraph(desc);
	REQUIRE_MESSAGE(compiled.has_value(), errOfBuild(desc).c_str());
	const auto vfxSlot = slotOf(*compiled, "vfx_out");
	REQUIRE(vfxSlot != kRgNoAttachment);
	const auto* vfx = passNamed(*compiled, "vfx_draw");
	REQUIRE(vfx != nullptr);
	REQUIRE(vfx->colors.size() == 1u);
	const auto& color = vfx->colors[0];
	CHECK(color.slot == vfxSlot);
	CHECK(color.layout == vk::ImageLayout::eColorAttachmentOptimal);
	CHECK(color.loadOp == vk::AttachmentLoadOp::eClear);
	CHECK(color.storeOp == vk::AttachmentStoreOp::eStore);
	// union 自证：按写入通道（color）回读四个分量。
	CHECK(color.clearValue.color.float32[0] == doctest::Approx(0.1f));
	CHECK(color.clearValue.color.float32[1] == doctest::Approx(0.2f));
	CHECK(color.clearValue.color.float32[2] == doctest::Approx(0.3f));
	CHECK(color.clearValue.color.float32[3] == doctest::Approx(0.4f));
	CHECK_FALSE(vfx->depth.has_value());  // depth 只是 sampleRead，没有 depthWrite 条目
	// 首写：帧首 undefined → CAO 的转换在 vfx pass 自己的 barrier 计划里。
	CHECK(barrierNewLayout(*vfx, vfxSlot) == std::optional{vk::ImageLayout::eColorAttachmentOptimal});
	// 下游读：CAO → SRO 在 tonemap pass 之前。
	const auto* tone = passNamed(*compiled, "tonemap");
	REQUIRE(tone != nullptr);
	CHECK(barrierNewLayout(*tone, vfxSlot) == std::optional{vk::ImageLayout::eShaderReadOnlyOptimal});
}

TEST_CASE("graphics pass 反例：同 pass 读写同一图属附件 = feedback 仍然拒绝") {
	// 放开 graphics 的 colorWrite 不绕过既有 feedback 规则：同一 pass 同附件多角色一律拒。
	const RgGraphDesc desc{
		.attachments = {
			RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain},
			RgAttachmentDesc{.name = "vfx_out", .kind = RgAttachmentKind::offscreen,
				.format = "rgba16_sfloat"},
		},
		.passes = {
			// 先给 vfx_out 一个写者，让下面的读前置不先挡路（要测的是 feedback，不是读前置）。
			RgPassDesc{.name = "seed", .kind = RgPassKind::drawLight, .state = "tonemap",
				.outputs = {RgPassAttachment{.attachment = "vfx_out",
					.usage = RgUsage::colorWrite}}},
			RgPassDesc{.name = "vfx_draw", .kind = RgPassKind::graphics,
				.state = std::string{kIzbMaskState},
				.outputs = {RgPassAttachment{.attachment = "vfx_out",
					.usage = RgUsage::colorWrite}},
				.inputs = {RgPassAttachment{.attachment = "vfx_out",
					.usage = RgUsage::sampleRead}}},
			RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
				.outputs = {RgPassAttachment{.attachment = "swapchain",
					.usage = RgUsage::colorWrite}},
				.inputs = {RgPassAttachment{.attachment = "vfx_out",
					.usage = RgUsage::sampleRead}}},
		},
	};
	const auto msg = errOfBuild(desc);
	CHECK(msg.find("references attachment 'vfx_out' more than once") != std::string::npos);
}

TEST_CASE("buildGraphicsPassTargets：pass.colors/depth → targets 逐字段；空 view 明确抛") {
	// 纯映射的执行器同一实现（不在这里另写一份）：测试只给假 view 表。
	RgPassPlan pass;
	pass.name = "vfx_draw";
	pass.colors = {
		RgAttachmentPlan{.slot = 3u, .layout = vk::ImageLayout::eColorAttachmentOptimal,
			.loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eStore,
			.clearValue = vk::ClearColorValue(std::array{0.25f, 0.5f, 0.75f, 1.0f})},
		RgAttachmentPlan{.slot = 4u, .layout = vk::ImageLayout::eColorAttachmentOptimal,
			.loadOp = vk::AttachmentLoadOp::eLoad, .storeOp = vk::AttachmentStoreOp::eDontCare,
			.clearValue = vk::ClearColorValue(std::array{9.0f, 8.0f, 7.0f, 6.0f})},
	};
	pass.depth = RgAttachmentPlan{.slot = 2u,
		.layout = vk::ImageLayout::eDepthStencilAttachmentOptimal,
		.loadOp = vk::AttachmentLoadOp::eLoad, .storeOp = vk::AttachmentStoreOp::eDontCare,
		.clearValue = vk::ClearDepthStencilValue(0.5f, 7u)};
	const vk::Rect2D rect{{1, 2}, {640u, 480u}};
	const auto targets = buildGraphicsPassTargets(pass, rect,
		[](RgAttachmentSlot slot) { return fakeView(slot); });
	REQUIRE(targets.colors.size() == 2u);
	// 序 = pass.colors 序（G6：漏条目/错序都红）。
	CHECK(targets.colors[0].view == fakeView(3u));
	CHECK(targets.colors[1].view == fakeView(4u));
	CHECK(targets.colors[0].layout == vk::ImageLayout::eColorAttachmentOptimal);
	CHECK(targets.colors[1].loadOp == vk::AttachmentLoadOp::eLoad);
	CHECK(targets.colors[1].storeOp == vk::AttachmentStoreOp::eDontCare);
	// union 自证：按写入通道回读。
	CHECK(targets.colors[0].clear.float32[0] == doctest::Approx(0.25f));
	CHECK(targets.colors[0].clear.float32[1] == doctest::Approx(0.5f));
	CHECK(targets.colors[0].clear.float32[2] == doctest::Approx(0.75f));
	CHECK(targets.colors[0].clear.float32[3] == doctest::Approx(1.0f));
	REQUIRE(targets.depth.has_value());
	CHECK(targets.depth->view == fakeView(2u));
	CHECK(targets.depth->layout == vk::ImageLayout::eDepthStencilAttachmentOptimal);
	CHECK(targets.depth->loadOp == vk::AttachmentLoadOp::eLoad);
	CHECK(targets.depth->storeOp == vk::AttachmentStoreOp::eDontCare);
	CHECK(targets.depth->clear.depth == doctest::Approx(0.5f));
	CHECK(targets.depth->clear.stencil == 7u);
	CHECK(targets.renderRect.offset.x == 1);
	CHECK(targets.renderRect.offset.y == 2);
	CHECK(targets.renderRect.extent.width == 640u);
	CHECK(targets.renderRect.extent.height == 480u);
	// 反例（G7）：空 view = 明确 throw，不静默给空句柄。
	CHECK_THROWS_AS(static_cast<void>(buildGraphicsPassTargets(pass, rect,
						[](RgAttachmentSlot) { return vk::ImageView{}; })),
		std::runtime_error);
	// 无 depth 条目 = depth 为空（不是默认构造的 depth）。
	RgPassPlan colorOnly = pass;
	colorOnly.depth.reset();
	const auto colorTargets = buildGraphicsPassTargets(colorOnly, rect,
		[](RgAttachmentSlot slot) { return fakeView(slot); });
	CHECK(colorTargets.colors.size() == 2u);
	CHECK_FALSE(colorTargets.depth.has_value());
}

}  // namespace Knodax
