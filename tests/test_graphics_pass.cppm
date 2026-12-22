module;
/**
 * test_graphics_pass —— 渲染图 **graphics pass 档**与 GraphicsRegistry（下一批收口第 2 刀）
 *
 * ## 被测契约（三句话）
 *
 *  1. `RgPassKind::graphics` 的 pass 由节点体录完整图形段：图只做位置/依赖/校验，编译产物里
 *     它没有 colors/depth/blitTarget 条目；它的 buffer 输入输出**不进任何 barrier 计划**。
 *  2. 申报白名单：state 必填、drawSource 必须为空、输入只准 sampleRead/storageRead/
 *     storageImageRead、输出只准 storageWrite/storageImageWrite。
 *  3. `GraphicsRegistry`：add/find/contains + 重名与空 body 当场抛（两个模块不能抢同一 state）。
 *
 * ## 变异红线（哪个变异让我红；答不出 = 摆设）
 *
 *   G1. precheckPass 的 graphics 分派删掉（case 改 return {}）→ 组 2 四条拒绝全红。
 *   G2. 输入/输出白名单放宽成任意 usage → 组 2 的 colorWrite 两条红。
 *   G3. `GraphicsRegistry::add` 的重名 throw 删掉 → 组 1 重名拒绝红。
 *   G4. `planBeginRenderingEntry` 把 graphics 的 storage 输出误记成 blit 目标 → 组 3 红。
 */
#include <doctest/doctest.h>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import rlstd 带进来
#include <string>
#include <string_view>

export module test_graphics_pass;

import rlstd;
import rlvk;
import vkerror;
import render_graph;
import graphics_registry;
import frame_draw_list;
import state_kit;        // record 签名的动态状态参数（fake 不读值）
import pass_vocabulary;  // kIzbMaskState（graphicsPass 档的合法 state 样例）

namespace RGL {
namespace {

/** 无设备假 body：只验注册表的所有权与注入，不验录制（录制要真 CommandBuffer）。 */
class FakeGraphicsBody final : public GraphicsPassBody {
public:
	void setFrameContext(const FrameDrawList& list) override {
		seen = &list;  // 引用只在本次 record 有效；同帧断言用
		++contextCalls;
	}
	void record(vk::raii::CommandBuffer&, const RgPassPlan&, vk::Extent2D,
		const StateKit&) override {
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

TEST_CASE("graphics pass 申报白名单：draws / colorWrite 输入输出 / 空 state 逐条点名") {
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
	// 输入用了 colorWrite：图形附件归节点体，不走图字段。
	{
		const auto msg = errOfBuild(graphicsGraph(RgUsage::colorWrite));
		CHECK(msg.find("graphics pass 'custom' input 'gbufIn' must be sampleRead, storageRead "
		               "or storageImageRead") != std::string::npos);
	}
	// 输出用了 colorWrite。
	{
		const auto msg = errOfBuild(graphicsGraph(RgUsage::storageRead, RgUsage::colorWrite));
		CHECK(msg.find("graphics pass 'custom' output 'gbufOut' must be storageWrite, "
		               "storageImageWrite or depthWrite") != std::string::npos);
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

}  // namespace RGL
