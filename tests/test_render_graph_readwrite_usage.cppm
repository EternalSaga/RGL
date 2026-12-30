module;
/**
 * test_render_graph_readwrite_usage —— 渲染图 `storageImageReadWrite` 最小 parity 语义
 * （阶段 3 小步 B，2026-12-30 用户裁决：8 个逻辑 pass 保持，不用双变体空转孪生 /
 * history+commit；节点体自己按相位绑定 srv/uav，图不引入 parity 字段）
 *
 * ## 被测契约（三句话）
 *
 *  1. `RgUsage::storageImageReadWrite` = 单个 image 附件在一次 pass 引用里同时被 compute /
 *     graphics 节点体读+写：usageInfo = {eGeneral, AllGraphics|ComputeShader,
 *     ShaderRead|ShaderWrite}；isWriteUsage 与 isReadUsage **都** true；只放 outputs
 *     （inputs 白名单不放开它），图不产 beginRendering 条目、不生成 per-parity 计划。
 *  2. barrier 覆盖「读+写」两侧：同 layout 的两个连续 readwrite pass 之间**必须**产 barrier
 *     （sameLayoutRead 只准跳过纯读→纯读）；首次 readwrite 在非 history 附件上仍被读前置拒，
 *     history 附件合法且帧首 src 提 AllCommands/MemoryWrite；写→读 barrier 的 src 带写位。
 *  3. 拒绝面：drawMesh / drawLight / blit 声明被拒、buffer 附件被拒、放进 inputs 被拒；
 *     Lua 词表 `storageImageReadWrite` 可解析且未知值提示含它；`rgUsageName` 拼写 = 枚举名。
 *
 * ## 变异红线（哪个变异让我红；答不出 = 摆设）
 *
 *   R1. usageInfo(readwrite) 漏 ShaderWrite 或 ShaderRead → 组 1 的 access 断言红。
 *   R2. isWriteUsage(readwrite) 漏加 → 组 1 的「history 附件必须被写」/组 2 的「写→读 barrier」
 *       红；isReadUsage(readwrite) 漏加 → 组 3 的「首次 readwrite 读前置拒」红。
 *   R3. planBarrier 的 sameLayoutRead 退回只判 isReadUsage（不看 !isWriteUsage）→ 组 2 的
 *       rw2 barrier 消失红；反向对照：同用例里纯 sampleRead→sampleRead 仍不发，证明优化没被删。
 *   R4. 预检 / 三方匹配漏放 graphics 的 readwrite → 组 1 的 graphics 正向红；漏拒
 *       drawMesh/drawLight/blit 或 buffer 附件或 inputs → 组 3/4 对应拒绝红。
 *   R5. Lua 词表漏登记 → 组 5 正向红；rgUsageName 漏 case → 编译不过（穷尽 switch 无 default）。
 */
#include <doctest/doctest.h>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import kdxstd 带进来
#include <string>
#include <string_view>

export module test_render_graph_readwrite_usage;

import kdxstd;
import file_io;
import kdxvk;
import render_graph;
import render_graph_config;  // loadRenderGraphConfig（Lua 词表那组的入口）
import vkerror;

namespace Knodax {
namespace {

/** 临时 lua 配置（构造写盘、析构删除）。形态照 tests/test_compute_pass.cppm。 */
class TempLua {
public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("kdx_rwcfg_" + std::string(tag) + ".lua")) {
		(void)Knodax::file_io::writeText(path_, std::string("--!role config engine\n") + std::string(body));
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

private:
	std::filesystem::path path_;
};

/** 编译一张图并取错误消息（期望它**必然**失败；绿 = 空串）。 */
std::string errOfBuild(const RgGraphDesc& d) {
	const auto g = compileRenderGraph(d);
	return g.has_value() ? std::string{} : g.error().message;
}

std::string errOfConfig(const std::expected<RgGraphDesc, Error>& c) {
	return c.has_value() ? std::string{"<配置竟然加载通过了>"} : c.error().message;
}

const RgPassPlan* passNamed(const CompiledRenderGraph& g, std::string_view name) {
	for (const auto& p : g.passes)
		if (p.name == name)
			return &p;
	return nullptr;
}

const RgBarrierPlan* barrierAt(const RgPassPlan& p, RgAttachmentSlot slot) {
	for (const auto& b : p.barriers)
		if (b.attachment == slot)
			return &b;
	return nullptr;
}

RgAttachmentSlot slotOf(const CompiledRenderGraph& g, std::string_view name) {
	for (size_t i = 0; i < g.attachments.size(); ++i)
		if (g.attachments[i].name == name)
			return static_cast<RgAttachmentSlot>(i);
	return kRgNoAttachment;
}

constexpr auto kAllStageMask
	= vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader;
constexpr auto kRwAccess
	= vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;

RgAttachmentDesc swapchainAtt() {
	return RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain};
}

RgAttachmentDesc offscreenAtt(std::string name, bool history = false, bool storageImage = false) {
	return RgAttachmentDesc{.name = std::move(name), .kind = RgAttachmentKind::offscreen,
		.format = "rgba16_sfloat", .history = history, .storageImage = storageImage};
}

RgAttachmentDesc depthAtt() {
	return RgAttachmentDesc{.name = "depth", .kind = RgAttachmentKind::depth};
}

RgPassAttachment depthOut(std::string name = "depth") {
	return RgPassAttachment{.attachment = std::move(name), .usage = RgUsage::depthWrite};
}

RgPassAttachment sampleIn(std::string name) {
	return RgPassAttachment{.attachment = std::move(name), .usage = RgUsage::sampleRead};
}

RgPassAttachment colorOut(std::string name, RgLoadOp load = RgLoadOp::clear) {
	return RgPassAttachment{.attachment = std::move(name), .usage = RgUsage::colorWrite,
		.loadOp = load};
}

RgPassAttachment rwOut(std::string name) {
	return RgPassAttachment{.attachment = std::move(name),
		.usage = RgUsage::storageImageReadWrite};
}

/**
 * 最小 ping-pong 图：geometry（depth）→ pingpong（compute 对 history 附件 accum 声明
 * storageImageReadWrite，sizeFrom 命中它）→ tonemap（drawLight 读 accum 上屏）。
 * 正锚：history 豁免读前置、readwrite 计写、sizeFrom 接受图像写。
 */
RgGraphDesc pingpongGraph(bool history = true) {
	return RgGraphDesc{
		.attachments = {swapchainAtt(), depthAtt(),
			offscreenAtt("accum", history, /*storageImage=*/true)},
		.passes = {
			RgPassDesc{.name = "geometry", .kind = RgPassKind::drawMesh, .state = "opaque",
				.drawSource = "opaque", .outputs = {depthOut()}},
			RgPassDesc{.name = "pingpong", .kind = RgPassKind::compute, .state = "restir_init",
				.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u}, .sizeFrom = "accum"},
				.outputs = {rwOut("accum")}, .inputs = {sampleIn("depth")}},
			RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
				.outputs = {colorOut("swapchain")}, .inputs = {sampleIn("accum")}},
		},
	};
}

/** 最小 graphics 正向图：trace（compute 写 rtIn）→ compose（graphics 对 history 附件 rtOut
 *  声明 readwrite、读 rtIn）→ tonemap（读 rtOut 上屏）。 */
RgGraphDesc graphicsReadWriteGraph() {
	return RgGraphDesc{
		.attachments = {swapchainAtt(),
			offscreenAtt("rtIn", /*history=*/false, /*storageImage=*/true),
			offscreenAtt("rtOut", /*history=*/true, /*storageImage=*/true)},
		.passes = {
			RgPassDesc{.name = "trace", .kind = RgPassKind::compute, .state = "restir_init",
				.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u}, .sizeFrom = "rtIn"},
				.outputs = {RgPassAttachment{.attachment = "rtIn",
					.usage = RgUsage::storageImageWrite}}},
			RgPassDesc{.name = "compose", .kind = RgPassKind::graphics, .state = "izb_mask",
				.outputs = {rwOut("rtOut")},
				.inputs = {RgPassAttachment{.attachment = "rtIn",
					.usage = RgUsage::storageImageRead}}},
			RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
				.outputs = {colorOut("swapchain")}, .inputs = {sampleIn("rtOut")}},
		},
	};
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：正向 —— compute / graphics 可声明，barrier 覆盖读+写，不产渲染条目
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("readwrite 正向：compute pass 对 history 附件声明；barrier=eGeneral+读+写；不产渲染条目") {
	const auto d = pingpongGraph();
	const auto g = compileRenderGraph(d);
	REQUIRE_MESSAGE(g.has_value(), errOfBuild(d).c_str());

	const auto* plan = passNamed(*g, "pingpong");
	REQUIRE(plan != nullptr);
	const RgAttachmentSlot accumSlot = slotOf(*g, "accum");
	REQUIRE(accumSlot != kRgNoAttachment);

	// 阳性锚点：sizeFrom 可以指向 readwrite 输出（scanComputeOutputs 把它计为图像写）。
	CHECK(plan->computeSizeSource == accumSlot);
	CHECK(plan->computeDispatch == RgComputeDispatch::imageExtent);
	CHECK(plan->computeWorkgroup == (std::array<uint32_t, 3>{8u, 8u, 1u}));
	CHECK(plan->computeGroups == (std::array<uint32_t, 3>{0u, 0u, 0u}));

	// barrier 三元组 = usageInfo(readwrite) 的闭式（期望值出处 = Vulkan spec + 任务裁决：
	// eGeneral 是 storage 读写 image 唯一合法布局；stage 覆盖 graphics+compute；
	// access 必须读+写都在 —— 变异 R1 的靶子）。
	const auto* rwBarrier = barrierAt(*plan, accumSlot);
	REQUIRE(rwBarrier != nullptr);
	CHECK(rwBarrier->newLayout == vk::ImageLayout::eGeneral);
	CHECK(rwBarrier->dstStage == kAllStageMask);
	CHECK(rwBarrier->dstAccess == kRwAccess);
	// history 附件帧首读 → src 提 AllCommands/MemoryWrite（跨 submission RAW 依赖）。
	CHECK(rwBarrier->srcStage == vk::PipelineStageFlagBits2::eAllCommands);
	CHECK(rwBarrier->srcAccess == vk::AccessFlagBits2::eMemoryWrite);
	CHECK(rwBarrier->oldLayoutDiscard == false);

	// 不产 beginRendering 条目（readwrite 是节点体自己绑的 storage 目标，不是 color/depth/blit）。
	CHECK(plan->colors.empty());
	CHECK_FALSE(plan->depth.has_value());
	CHECK_FALSE(plan->blitSource.has_value());
	CHECK_FALSE(plan->blitTarget.has_value());

	// 写→读 barrier 的 src 必须带写位（isWriteUsage 漏加 readwrite 的第二处红点）：
	// readwrite（eGeneral）之后 tonemap 以 sampleRead 读 accum。
	const auto* tonemap = passNamed(*g, "tonemap");
	REQUIRE(tonemap != nullptr);
	const auto* readBarrier = barrierAt(*tonemap, accumSlot);
	REQUIRE(readBarrier != nullptr);
	CHECK(readBarrier->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
	CHECK(readBarrier->srcStage == kAllStageMask);
	CHECK(readBarrier->srcAccess == kRwAccess);
	CHECK(readBarrier->dstAccess == vk::AccessFlagBits2::eShaderRead);
}

TEST_CASE("readwrite 正向：graphics 节点体可声明（对 history 附件）；barrier=General/读+写、无渲染条目") {
	const auto d = graphicsReadWriteGraph();
	const auto g = compileRenderGraph(d);
	REQUIRE_MESSAGE(g.has_value(), errOfBuild(d).c_str());

	const auto* compose = passNamed(*g, "compose");
	REQUIRE(compose != nullptr);
	CHECK(compose->kind == RgPassKind::graphics);
	const RgAttachmentSlot outSlot = slotOf(*g, "rtOut");
	REQUIRE(outSlot != kRgNoAttachment);

	const auto* b = barrierAt(*compose, outSlot);
	REQUIRE(b != nullptr);
	CHECK(b->newLayout == vk::ImageLayout::eGeneral);
	CHECK(b->dstStage == kAllStageMask);
	CHECK(b->dstAccess == kRwAccess);
	CHECK(b->srcStage == vk::PipelineStageFlagBits2::eAllCommands);
	CHECK(b->srcAccess == vk::AccessFlagBits2::eMemoryWrite);

	// readwrite 不把 graphics pass 变成图属渲染目标：无 colors/depth/blit。
	CHECK(compose->colors.empty());
	CHECK_FALSE(compose->depth.has_value());
	CHECK_FALSE(compose->blitSource.has_value());
	CHECK_FALSE(compose->blitTarget.has_value());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：sameLayoutRead 不吞写侧 —— 连续两个 readwrite 之间必须产 barrier
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("连续两个 readwrite 之间必须产 barrier；反向对照：纯 sampleRead 读→读仍跳过") {
	// 正向图：accum 为 history + storage，两个 compute pass 各对 accum 声明 readwrite
	// （同一布局 eGeneral）。旧 sameLayoutRead（只看 isReadUsage）会因两侧都"读"而跳过
	// rw2 的 barrier = 写后写/读后写漏同步（变异 R3 的靶子）。
	RgGraphDesc rwGraph;
	rwGraph.attachments = {swapchainAtt(), offscreenAtt("accum", true, true)};
	rwGraph.passes = {
		RgPassDesc{.name = "rw1", .kind = RgPassKind::compute, .state = "restir_init",
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u}, .sizeFrom = "accum"},
			.outputs = {rwOut("accum")}},
		RgPassDesc{.name = "rw2", .kind = RgPassKind::compute, .state = "restir_init",
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u}, .sizeFrom = "accum"},
			.outputs = {rwOut("accum")}},
		RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
			.outputs = {colorOut("swapchain")}, .inputs = {sampleIn("accum")}},
	};
	const auto g = compileRenderGraph(rwGraph);
	REQUIRE_MESSAGE(g.has_value(), errOfBuild(rwGraph).c_str());
	const auto accumSlot = slotOf(*g, "accum");
	const auto* rw1 = passNamed(*g, "rw1");
	const auto* rw2 = passNamed(*g, "rw2");
	REQUIRE(rw1 != nullptr);
	REQUIRE(rw2 != nullptr);
	// 阳性锚点：rw1（帧首）确实有 barrier，否则下面的"rw2 有"可能只是图没编出两段。
	REQUIRE(barrierAt(*rw1, accumSlot) != nullptr);
	const auto* b2 = barrierAt(*rw2, accumSlot);
	REQUIRE_MESSAGE(b2 != nullptr,
		"连续两个 eGeneral readwrite pass 之间 barrier 被 sameLayoutRead 吞掉（写后写漏同步）");
	CHECK(b2->newLayout == vk::ImageLayout::eGeneral);
	CHECK(b2->oldLayoutDiscard == false);
	CHECK(b2->srcStage == kAllStageMask);
	CHECK(b2->dstStage == kAllStageMask);
	CHECK(b2->srcAccess == kRwAccess);
	CHECK(b2->dstAccess == kRwAccess);

	// 反向对照：纯读→读（sampleRead → sampleRead，同布局 SRO）仍**不发** barrier
	// ——证明修 sameLayoutRead 没有把优化整个删掉（变异：删优化 = 这条红）。
	RgGraphDesc readGraph;
	readGraph.attachments = {swapchainAtt(), offscreenAtt("tmp"), offscreenAtt("out")};
	readGraph.passes = {
		RgPassDesc{.name = "seed", .kind = RgPassKind::drawMesh, .state = "opaque",
			.drawSource = "opaque", .outputs = {colorOut("tmp")}},
		RgPassDesc{.name = "readA", .kind = RgPassKind::drawLight, .state = "tonemap",
			.outputs = {colorOut("out")}, .inputs = {sampleIn("tmp")}},
		RgPassDesc{.name = "readB", .kind = RgPassKind::drawLight, .state = "tonemap",
			.outputs = {colorOut("swapchain")}, .inputs = {sampleIn("tmp")}},
	};
	const auto rg = compileRenderGraph(readGraph);
	REQUIRE_MESSAGE(rg.has_value(), errOfBuild(readGraph).c_str());
	const auto tmpSlot = slotOf(*rg, "tmp");
	const auto* readA = passNamed(*rg, "readA");
	const auto* readB = passNamed(*rg, "readB");
	REQUIRE(readA != nullptr);
	REQUIRE(readB != nullptr);
	REQUIRE_MESSAGE(barrierAt(*readA, tmpSlot) != nullptr,
		"种子 colorWrite → sampleRead 的 barrier 缺失（下面的「读→读不发」会因无机制而假绿）");
	CHECK_MESSAGE(barrierAt(*readB, tmpSlot) == nullptr,
		"纯读→纯读（同布局 SRO）的 barrier 必须跳过——sameLayoutRead 优化被删");
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：读前置 —— 首次 readwrite 非 history 被拒，history 合法（正反对偶）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("首次 readwrite：非 history 附件被读前置拒；同图开 history 即合法") {
	{
		const auto d = pingpongGraph(/*history=*/false);
		const auto msg = errOfBuild(d);
		CHECK(msg.find("reads 'accum' before any write in the frame") != std::string::npos);
	}
	// 正反对偶：只把 history 从 false 改 true 就必须放行（证明判据读的是 history 豁免 +
	// isReadUsage(readwrite)=true，而不是把 readwrite 静默漏出读前置）。
	{
		const auto d = pingpongGraph(/*history=*/true);
		const auto g = compileRenderGraph(d);
		REQUIRE_MESSAGE(g.has_value(), errOfBuild(d).c_str());
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：拒绝面 —— drawMesh/drawLight/blit、buffer 附件、inputs
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("readwrite 拒绝面：drawMesh/drawLight/blit 声明被拒、buffer 附件被拒") {
	// 阳性锚点：基准 compute readwrite 图必须编译得过（否则下面的拒可能只是图本身编不过）。
	CHECK_MESSAGE(compileRenderGraph(pingpongGraph()).has_value(),
		errOfBuild(pingpongGraph()).c_str());

	// ① drawMesh 声明 readwrite（挂 colorWrite+depthWrite 之外）：三方匹配拒
	//（validateStorageUsageMatch 规则 7：只有 compute / graphics 节点体可声明）。
	{
		auto d = pingpongGraph();
		d.passes[0].outputs.push_back(rwOut("accum"));
		const auto msg = errOfBuild(d);
		CHECK(msg.find("pass 'geometry' uses storage image usage on attachment 'accum' but only "
		               "compute or graphics passes may declare it") != std::string::npos);
	}

	// ② drawLight 声明 readwrite：预检白名单拒（全屏 pass 输出只准 colorWrite / storageWrite）。
	{
		RgGraphDesc d;
		d.attachments = {swapchainAtt(), offscreenAtt("accum", true, true)};
		d.passes = {
			RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
				.outputs = {colorOut("swapchain"), rwOut("accum")}},
		};
		const auto msg = errOfBuild(d);
		CHECK(msg.find("light pass 'tonemap' output 'accum' must be colorWrite")
			!= std::string::npos);
	}

	// ③ blit 声明 readwrite：预检拒（blit 必须恰一 transferWrite 出 + transferRead 入）。
	{
		RgGraphDesc d;
		d.attachments = {swapchainAtt(), offscreenAtt("rt")};
		d.passes = {
			RgPassDesc{.name = "copy", .kind = RgPassKind::blit,
				.outputs = {rwOut("rt")},
				.inputs = {RgPassAttachment{.attachment = "swapchain",
					.usage = RgUsage::transferRead}}},
		};
		const auto msg = errOfBuild(d);
		CHECK(msg.find("blit pass 'copy' must have exactly one transferWrite output and one "
		               "transferRead input") != std::string::npos);
	}

	// ④ buffer 附件用 readwrite：三方匹配拒（buffer 没有 image 布局）。
	{
		registerBufferAttachment("rtmpRwBuf", [] { return vk::DeviceSize{64}; });
		auto d = pingpongGraph();
		d.attachments.push_back(
			RgAttachmentDesc{.name = "rtmpRwBuf", .kind = RgAttachmentKind::buffer});
		d.passes[1].compute = RgComputeDesc{.workgroup = {8u, 8u, 1u},
			.dispatch = RgComputeDispatch::bodyOwned};
		d.passes[1].outputs = {rwOut("rtmpRwBuf")};
		const auto msg = errOfBuild(d);
		CHECK(msg.find("uses storage image usage on buffer attachment 'rtmpRwBuf'")
			!= std::string::npos);
	}
}

TEST_CASE("readwrite 放 inputs 被拒：compute / graphics / drawMesh 三档输入白名单都不放开它") {
	// ① compute：pingpong 的 depth 输入改成 readwrite（同 pass 输出侧 readwrite 不动）。
	{
		auto d = pingpongGraph();
		d.passes[1].inputs = {RgPassAttachment{.attachment = "depth",
			.usage = RgUsage::storageImageReadWrite}};
		const auto msg = errOfBuild(d);
		CHECK(msg.find("compute pass 'pingpong' input 'depth' must be sampleRead, storageRead, "
		               "storageImageRead or asRead") != std::string::npos);
	}

	// ② graphics：compose 的 rtIn 输入改成 readwrite。
	{
		auto d = graphicsReadWriteGraph();
		d.passes[1].inputs = {RgPassAttachment{.attachment = "rtIn",
			.usage = RgUsage::storageImageReadWrite}};
		const auto msg = errOfBuild(d);
		CHECK(msg.find("graphics pass 'compose' input 'rtIn' must be sampleRead, storageRead or "
		               "storageImageRead") != std::string::npos);
	}

	// ③ drawMesh：geometry 的输入改成 readwrite。
	{
		auto d = pingpongGraph();
		d.passes[0].inputs.push_back(RgPassAttachment{.attachment = "depth",
			.usage = RgUsage::storageImageReadWrite});
		const auto msg = errOfBuild(d);
		CHECK(msg.find("draw pass 'geometry' input 'depth' must be sampleRead or storageRead")
			!= std::string::npos);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 5：Lua 词表 + rgUsageName
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("Lua 词表：storageImageReadWrite 可解析；未知 usage 提示列表含它；rgUsageName 同拼写") {
	TempLua cfg("readwrite",
		"return {\n"
		"  attachments = {\n"
		"    { name = \"swapchain\", kind = \"swapchain\" },\n"
		"    { name = \"rt\", kind = \"offscreen\", format = \"rgba16_sfloat\" },\n"
		"  },\n"
		"  passes = {\n"
		"    { name = \"present\", kind = \"drawLight\", state = \"tonemap\",\n"
		"      outputs = { { attachment = \"swapchain\", usage = \"colorWrite\" } } },\n"
		"    { name = \"rw\", kind = \"compute\", state = \"rtgi_trace\",\n"
		"      workgroup = { 8, 8, 1 }, size_from = \"rt\",\n"
		"      outputs = { { attachment = \"rt\", usage = \"storageImageReadWrite\" } } },\n"
		"  },\n"
		"}\n");
	const auto loaded = loadRenderGraphConfig(cfg.pathStr());
	const std::string loadErr = errOfConfig(loaded);
	if (!loaded.has_value())
		FAIL("loadRenderGraphConfig 失败：" << loadErr);
	REQUIRE(loaded->passes.size() == 2);
	CHECK(loaded->passes[1].outputs[0].usage == RgUsage::storageImageReadWrite);

	// 反向：未知串仍被拒，且合法清单里已含新档（词表不是来者不拒）。
	TempLua bad("readwrite_bad",
		"return { attachments = { { name = \"swapchain\", kind = \"swapchain\" } },\n"
		"  passes = { { name = \"p\", kind = \"compute\", state = \"rtgi_trace\",\n"
		"    outputs = { { attachment = \"swapchain\", usage = \"storageImage\" } } } } }\n");
	const auto r = loadRenderGraphConfig(bad.pathStr());
	REQUIRE_FALSE(r.has_value());
	CHECK(r.error().message.find("storageImage") != std::string::npos);
	CHECK(r.error().message.find("storageImageReadWrite") != std::string::npos);

	// rgUsageName 的拼写 = 枚举名（摘要 / 报错归因共用这一份）。
	CHECK(rgUsageName(RgUsage::storageImageReadWrite) == "storageImageReadWrite");
	CHECK(rgUsageName(RgUsage::storageImageReadWrite) != rgUsageName(RgUsage::storageImageWrite));
}

}  // namespace Knodax
