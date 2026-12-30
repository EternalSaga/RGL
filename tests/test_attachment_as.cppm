module;
/**
 * test_attachment_as —— 渲染图的 **AS 档**（长程计划 §P3a1）
 *
 * ## 被测契约（四句话）
 *
 *  1. `kind = accelerationStructure` 的附件**不持资源**：它只是"这个名字代表一枚加速结构"的
 *     申报；名字必须在 AS 注册表里（`registerAccelerationStructure`）。未注册即拒 = 拒绝面落在
 *     `registerAttachment`，于是"拼错一个字母"不会静默变成一张没人持有的 AS。
 *  2. 图内唯一合法引用 = **compute pass 的 `asRead` 输入**；`asBuildWrite` 出现在任何 pass 的
 *     input/output = 编译期拒（AS 的构建/refit 是图外工作项）。
 *  3. plan-only 做成**类型**：`asRead` 的 `UsageInfo::layout` 是 `nullopt` ⟹ AS 既不进 barrier
 *     计划、也不进 beginRendering 条目（与 buffer 档同一条结构性护栏）。
 *  4. AS 是 **resident**：图内没有写者也能被读（读前置豁免），aspect 空、无 extent、帧首不丢布局。
 *
 * ## 为什么值得测
 *
 * 第 1 条的失效形态是静默的：名字拼错、barrier 照发、画面不缺，直到某个 ray query 追到一张
 * 不存在的结构。第 3 条更坏：`eUndefined` 作 newLayout 是合法 Vulkan 值，VVL 不报。
 *
 * ## 变异红线（哪个变异让我红；答不出 = 摆设）
 *
 *  1. 删 `validateAttachmentAccelerationStructureName` 的调用 → 组 1 未注册那条红。
 *  2. 把 `if (att.kind != accelerationStructure) return {}` 改成无条件查表 → 组 1 反向那条红
 *     （image 档被 AS 注册表绑架，出厂图直接编不过）。
 *  3. 删 `asBuildWrite` 的"只准图外"规则 → 组 2 那条红。
 *  4. 删 `asUsage && !asAttachment` 规则 → 组 2 的"asRead 用在非 AS"红。
 *  5. 删 `asAttachment && usage != asRead` 规则 → 组 2 的"AS 用 sampleRead"红。
 *  6. 删 `validatePassRef` 的 resident 读前置豁免 → 组 3 的 compute 读 AS 编译不过（阳性锚点直接红）。
 *  7. `aspectOf` 的 AS 分支回落成 eColor → 组 4 红。
 *  8. `frameStartDiscards` 的 AS 分支改成 true → 组 4 红。
 *  9. `isRtBackedKind` 的 AS 分支改成 true → 组 4 的 extent 拒绝红。
 * 10. Lua 词表漏 accelerationStructure / asRead / asBuildWrite 任一条 → 组 5 红。
 */
#include <doctest/doctest.h>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import kdxstd 带进来
#include <string>
#include <string_view>

export module test_attachment_as;

import kdxstd;
import file_io;
import kdxvk;
import render_graph;
import render_graph_config;  // loadRenderGraphConfig（Lua 词表那组的入口）
import vkerror;

namespace Knodax {
namespace {

/** 临时 lua 配置（构造写盘、析构删除；形态照 test_attachment_buffer）。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("kdx_ascfg_" + std::string(tag) + ".lua")) {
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

/**
 * 注册一枚 AS 名并返回它。名字逐个用例唯一：注册表是进程级单例、跨 TEST_CASE 不清空，
 * 两个用例抢同一名字 = 读数随执行序漂（同 test_attachment_buffer 的注册纪律）。
 */
std::string registerAs(std::string_view name) {
	registerAccelerationStructure(name);
	return std::string(name);
}

/** 单一 AS 附件、零 pass 的图（注册期校验最先开火，不受 pass 规则干扰）。 */
RgGraphDesc singleAsGraph(RgAttachmentDesc att) {
	RgGraphDesc d;
	d.attachments = {std::move(att)};
	return d;
}

std::string errOf(const std::expected<CompiledRenderGraph, Error>& g) {
	return g.has_value() ? std::string{"<编译竟然通过了>"} : g.error().message;
}

/** 编译一张图并取错误消息（期望它**必然**失败；绿 = 空串）。 */
std::string errOfBuild(const RgGraphDesc& d) {
	const auto g = compileRenderGraph(d);
	return g.has_value() ? std::string{} : g.error().message;
}

std::string errOfConfig(const std::expected<RgGraphDesc, Error>& c) {
	return c.has_value() ? std::string{"<配置竟然加载通过了>"} : c.error().message;
}

/**
 * AS 被 compute pass 以 asRead 读的最小图：AS 是 resident（图内没有任何写者），compute pass
 * 写一张 offscreen 图当阳性锚点（否则"AS 零 barrier"会因为整图零 barrier 而恒真）。
 * P3a2c1 起读前置豁免只认 `resident`（不再按 kind 特判）⟹ 这里必须显式声明它。
 */
RgGraphDesc computeReadsAsGraph(const std::string& asName) {
	return RgGraphDesc{
		.attachments = {
			RgAttachmentDesc{.name = asName, .kind = RgAttachmentKind::accelerationStructure,
				.resident = true},
			RgAttachmentDesc{.name = "rtOut", .kind = RgAttachmentKind::offscreen,
				.format = "rgba16_sfloat"},
		},
		.passes = {RgPassDesc{.name = "trace", .kind = RgPassKind::compute,
			.state = "rtgi_trace",
			.compute = RgComputeDesc{.dispatch = RgComputeDispatch::bodyOwned},
			.outputs = {RgPassAttachment{.attachment = "rtOut",
				.usage = RgUsage::storageImageWrite}},
			.inputs = {RgPassAttachment{.attachment = asName, .usage = RgUsage::asRead}}}},
	};
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 0：注册表数据面（阳性锚点 + 未注册反向 + 与 buffer 表互不串味）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("AS 注册表：登记过的名字查得到、没登记的查不到；与 buffer 表互不串味") {
	const auto name = registerAs("rtmpAsRegistryBasic");
	CHECK(isAccelerationStructureRegistered(name));
	// 反向：没登记的名字必须答"没有"（答有 = 未注册名带着一个编出来的身份进图）。
	CHECK_FALSE(isAccelerationStructureRegistered("rtmpAsNeverRegistered"));
	// 两张表各管各的：buffer 名不是 AS 名，反过来也一样（并成一张表会让 kind 校验失去意义）。
	registerBufferAttachment("rtmpAsCrossBuf", [] { return vk::DeviceSize{64}; });
	CHECK_FALSE(isAccelerationStructureRegistered("rtmpAsCrossBuf"));
	CHECK_FALSE(isBufferAttachmentRegistered(name));
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：拒绝面 —— kind=accelerationStructure 的名字必须已注册
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("kind=accelerationStructure 未注册名即拒；消息点名注册表与注册入口") {
	const RgAttachmentDesc att{.name = "rtmpAsTypoName",
		.kind = RgAttachmentKind::accelerationStructure};
	const auto msg = errOf(compileRenderGraph(singleAsGraph(att)));
	REQUIRE(msg.find("<编译竟然通过了>") == std::string::npos);
	CHECK(msg
		== "render graph: accelerationStructure attachment 'rtmpAsTypoName' is not registered in "
		   "the C++ AS registry (register it with registerAccelerationStructure before compiling "
		   "the graph; RtAssembly owns the handle/device address/backing, the graph only declares "
		   "and validates the name — see kdx/render_graph_buffers.cppm)");

	// 阳性锚点（变异 1 的反向配对）：登记之后同一张图必须编得过。
	const auto name = registerAs("rtmpAsTypoName");
	CHECK_MESSAGE(compileRenderGraph(singleAsGraph(
		RgAttachmentDesc{.name = name, .kind = RgAttachmentKind::accelerationStructure})).has_value(),
		"登记后仍编不过 = 注册面没接通");
}

TEST_CASE("非 AS 档与 AS 注册表无关（变异 2：不许把 image 档也绑上这张表）") {
	const auto name = registerAs("rtmpAsSharedName");
	RgGraphDesc d;
	d.attachments = {
		RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain},
		RgAttachmentDesc{.name = name, .kind = RgAttachmentKind::offscreen,
			.format = "rgba8_unorm"},
	};
	d.passes = {RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
		.drawSource = "opaque",
		.outputs = {RgPassAttachment{.attachment = "swapchain", .usage = RgUsage::colorWrite}}}};
	CHECK_MESSAGE(compileRenderGraph(d).has_value(), errOf(compileRenderGraph(d)).c_str());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：usage × kind 规则
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("asRead 用在非 AS 附件 → 拒（AS usage 只属于加速结构）") {
	const auto asName = registerAs("rtmpAsUsesAs");
	RgGraphDesc d;
	d.attachments = {
		RgAttachmentDesc{.name = asName, .kind = RgAttachmentKind::accelerationStructure},
		RgAttachmentDesc{.name = "rtOut", .kind = RgAttachmentKind::offscreen,
			.format = "rgba16_sfloat"},
		RgAttachmentDesc{.name = "rtIn", .kind = RgAttachmentKind::offscreen,
			.format = "rgba16_sfloat"},
	};
	d.passes = {RgPassDesc{.name = "p", .kind = RgPassKind::compute, .state = "probe",
		.compute = RgComputeDesc{.dispatch = RgComputeDispatch::bodyOwned},
		.outputs = {RgPassAttachment{.attachment = "rtOut", .usage = RgUsage::storageImageWrite}},
		.inputs = {RgPassAttachment{.attachment = "rtIn", .usage = RgUsage::asRead}}}};
	const auto msg = errOf(compileRenderGraph(d));
	REQUIRE(msg.find("<编译竟然通过了>") == std::string::npos);
	CHECK(msg.find("uses AS usage on non-AS attachment 'rtIn'") != std::string::npos);
}

TEST_CASE("AS 附件用 sampleRead → 拒（图内只准 asRead）") {
	const auto asName = registerAs("rtmpAsSample");
	RgGraphDesc d;
	d.attachments = {
		RgAttachmentDesc{.name = asName, .kind = RgAttachmentKind::accelerationStructure},
		RgAttachmentDesc{.name = "rtOut", .kind = RgAttachmentKind::offscreen,
			.format = "rgba16_sfloat"},
	};
	d.passes = {RgPassDesc{.name = "p", .kind = RgPassKind::compute, .state = "probe",
		.compute = RgComputeDesc{.dispatch = RgComputeDispatch::bodyOwned},
		.outputs = {RgPassAttachment{.attachment = "rtOut", .usage = RgUsage::storageImageWrite}},
		.inputs = {RgPassAttachment{.attachment = asName, .usage = RgUsage::sampleRead}}}};
	const auto msg = errOf(compileRenderGraph(d));
	REQUIRE(msg.find("<编译竟然通过了>") == std::string::npos);
	CHECK(msg.find("references AS attachment '" + asName + "' with usage 'sampleRead'")
		!= std::string::npos);
}

TEST_CASE("asBuildWrite 出现在 pass 的 output → 拒（AS 构建是图外工作，图内没有这一档）") {
	const auto asName = registerAs("rtmpAsBuildInPass");
	RgGraphDesc d;
	d.attachments = {
		RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain},
		RgAttachmentDesc{.name = asName, .kind = RgAttachmentKind::accelerationStructure},
	};
	d.passes = {RgPassDesc{.name = "p", .kind = RgPassKind::drawMesh, .state = "opaque",
		.drawSource = "opaque",
		.outputs = {RgPassAttachment{.attachment = "swapchain", .usage = RgUsage::colorWrite},
			RgPassAttachment{.attachment = asName, .usage = RgUsage::asBuildWrite}}}};
	const auto msg = errOf(compileRenderGraph(d));
	REQUIRE(msg.find("<编译竟然通过了>") == std::string::npos);
	CHECK(msg.find("declares asBuildWrite") != std::string::npos);
	CHECK(msg.find("off-graph") != std::string::npos);
}

TEST_CASE("asCopyWrite 出现在 pass 的 output → 拒（AS copy 写是图外工作，图内没有这一档）") {
	const auto asName = registerAs("rtmpAsCopyInPass");
	RgGraphDesc d;
	d.attachments = {
		RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain},
		RgAttachmentDesc{.name = asName, .kind = RgAttachmentKind::accelerationStructure},
	};
	d.passes = {RgPassDesc{.name = "p", .kind = RgPassKind::drawMesh, .state = "opaque",
		.drawSource = "opaque",
		.outputs = {RgPassAttachment{.attachment = "swapchain", .usage = RgUsage::colorWrite},
			RgPassAttachment{.attachment = asName, .usage = RgUsage::asCopyWrite}}}};
	const auto msg = errOf(compileRenderGraph(d));
	REQUIRE(msg.find("<编译竟然通过了>") == std::string::npos);
	CHECK(msg.find("declares asCopyWrite") != std::string::npos);
	CHECK(msg.find("off-graph") != std::string::npos);
}

TEST_CASE("asRead 出现在图形 pass 的 input → 拒（ray query 只在 compute shader 里）") {
	const auto asName = registerAs("rtmpAsDrawRead");
	RgGraphDesc d;
	d.attachments = {
		RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain},
		RgAttachmentDesc{.name = asName, .kind = RgAttachmentKind::accelerationStructure},
	};
	d.passes = {RgPassDesc{.name = "p", .kind = RgPassKind::drawMesh, .state = "opaque",
		.drawSource = "opaque",
		.outputs = {RgPassAttachment{.attachment = "swapchain", .usage = RgUsage::colorWrite}},
		.inputs = {RgPassAttachment{.attachment = asName, .usage = RgUsage::asRead}}}};
	const auto msg = errOf(compileRenderGraph(d));
	REQUIRE(msg.find("<编译竟然通过了>") == std::string::npos);
	// 由 draw pass 的输入白名单拒（asRead 只进 compute 的输入白名单）。
	CHECK(msg.find("must be sampleRead or storageRead") != std::string::npos);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：plan-only 做成类型 + resident 读前置豁免
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("AS 不进 barrier 计划、不进 beginRendering 条目；resident 无写者也能读（变异 6）") {
	const auto asName = registerAs("rtmpAsNoPlan");
	const auto graph = computeReadsAsGraph(asName);
	const auto g = compileRenderGraph(graph);
	REQUIRE_MESSAGE(g.has_value(), errOfBuild(graph).c_str());

	REQUIRE(g->attachments.size() == 2);
	const RgAttachmentSlot asSlot = 0;
	CHECK(g->attachments[asSlot].kind == RgAttachmentKind::accelerationStructure);

	// 🔴 阳性锚点：同图里 rtOut 必须确实产 barrier，否则下面的"零 barrier"恒真。
	uint32_t totalBarriers = 0;
	for (const auto& p : g->passes)
		totalBarriers += static_cast<uint32_t>(p.barriers.size());
	CHECK_MESSAGE(totalBarriers >= 1, "rtOut 的 storageImageWrite 必须产 barrier，否则断言空真");

	for (const auto& p : g->passes) {
		for (const auto& b : p.barriers)
			CHECK_MESSAGE(b.attachment != asSlot,
				("AS 附件出现在 barrier 计划里（pass=" + p.name + "）").c_str());
		for (const auto& c : p.colors)
			CHECK(c.slot != asSlot);
		const bool depthIsAs = p.depth.has_value() && p.depth->slot == asSlot;
		const bool blitIsAs = p.blitTarget.has_value() && *p.blitTarget == asSlot;
		CHECK_FALSE(depthIsAs);
		CHECK_FALSE(blitIsAs);
	}
	CHECK_FALSE(g->presentTransition.has_value());  // 本图无 swapchain
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：AS 档在"image 专属概念"上的答案（aspect / extent / 帧首丢弃）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("AS 档：aspect 空 mask、extent 必须留空、frameStartDiscard = false") {
	const auto asName = registerAs("rtmpAsImageConcepts");
	const auto g = compileRenderGraph(computeReadsAsGraph(asName));
	REQUIRE(g.has_value());
	const auto& att = g->attachments[0];
	CHECK(att.aspect == vk::ImageAspectFlags{});
	CHECK_FALSE(att.frameStartDiscard);
	CHECK_FALSE(att.history);
	CHECK(att.resident);  // P3a2c1：AS = 图外生产、图内只读（读前置豁免的唯一判据）

	RgGraphDesc bad;
	bad.attachments = {RgAttachmentDesc{
		.name = asName, .kind = RgAttachmentKind::accelerationStructure, .extent = {4u, 4u}}};
	const auto msg = errOf(compileRenderGraph(bad));
	REQUIRE(msg.find("<编译竟然通过了>") == std::string::npos);
	CHECK(msg.find("accelerationStructure attachment '" + asName + "' must leave extent {0,0}")
		!= std::string::npos);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 5：Lua 词表（枚举有值、配置词表也必须挂号）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("Lua 词表：kind 认 accelerationStructure、usage 认 asRead/asBuildWrite；未知串仍拒") {
	const auto asName = registerAs("rtmpAsLua");
	TempLua cfg("as_kinds",
		"return {\n"
		"  attachments = {\n"
		"    { name = \"" + asName + "\", kind = \"accelerationStructure\" },\n"
		"    { name = \"rt\", kind = \"offscreen\", format = \"rgba16_sfloat\" },\n"
		"  },\n"
		"  passes = {\n"
		"    { name = \"trace\", kind = \"compute\", state = \"rtgi_trace\",\n"
		"      outputs = { { attachment = \"rt\", usage = \"storageImageWrite\" } },\n"
		"      inputs = { { attachment = \"" + asName + "\", usage = \"asRead\" } } },\n"
		"    { name = \"refit\",\n"
		"      outputs = { { attachment = \"" + asName + "\", usage = \"asBuildWrite\" } } },\n"
		"  },\n"
		"}\n");
	const auto loaded = loadRenderGraphConfig(cfg.pathStr());
	const std::string loadErr = errOfConfig(loaded);
	if (!loaded.has_value())
		FAIL("loadRenderGraphConfig 失败：" << loadErr);
	const auto& atts = loaded->attachments;
	const auto& passes = loaded->passes;
	REQUIRE(atts.size() == 2);
	CHECK(atts[0].kind == RgAttachmentKind::accelerationStructure);
	REQUIRE(passes.size() == 2);
	CHECK(passes[0].inputs[0].usage == RgUsage::asRead);
	CHECK(passes[1].outputs[0].usage == RgUsage::asBuildWrite);

	// 反向：词表不是来者不拒（未知串点名合法清单）。
	TempLua badKind("as_badkind",
		"return { attachments = { { name = \"x\", kind = \"as\" } } }\n");
	const auto rk = loadRenderGraphConfig(badKind.pathStr());
	REQUIRE_FALSE(rk.has_value());
	CHECK(rk.error().message.find("as") != std::string::npos);
	TempLua badUsage("as_badusage",
		"return { attachments = { { name = \"swapchain\", kind = \"swapchain\" } },\n"
		"  passes = { { name = \"p\", state = \"opaque\", draws = \"opaque\",\n"
		"    outputs = { { attachment = \"swapchain\", usage = \"asWrite\" } } } } }\n");
	const auto ru = loadRenderGraphConfig(badUsage.pathStr());
	REQUIRE_FALSE(ru.has_value());
	CHECK(ru.error().message.find("asWrite") != std::string::npos);
}

}  // namespace Knodax
