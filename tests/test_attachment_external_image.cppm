module;
/**
 * test_attachment_external_image —— 渲染图的 **externalImage 档**（下一批渲染图收口第 1 刀）
 *
 * ## 被测契约（四句话）
 *
 *  1. `kind = externalImage` = **模块自有持久图像**：资源、子资源视图、布局、barrier 全归
 *     归属模块（首个客户 = EVSSM 矩图，`EvssmShadow`）。图只做声明 / 校验 / 位置排序。
 *  2. 图对它**零命令产物**：不进 image barrier 计划、不进 beginRendering 条目、不 ensure RT。
 *     这不是"记得写分支"，而是 `graphPlansImageLayout(kind) == false` 的结构性早退。
 *  3. 引用档 = `sampleRead` / `storageImageRead` / `storageImageWrite`；colorWrite / depthWrite /
 *     transfer / storage(buffer) / AS 各档一律拒（图没有可兑现的语义）。
 *  4. `resident` 与 buffer/AS 同义：它豁免「读前置」，因为内容由图外生产；非 resident 时
 *     「本帧未写先读」照常拒。
 *
 * ## 为什么值得测（而不是"冒烟跑过就行"）
 *
 * 第 2 条的失效形态是**静默**的：给 externalImage 产一条 barrier，VVL 只会在下一次 barrier
 * 报一个无辜调用点（或完全不报），而画面是"偶发某块内容丢"。第 3 条的失效形态是"图以为
 * 它是渲染附件"：把它塞进 beginRendering 的 colors = 拿一个不存在的 view 去 begin。
 * 两者都只能靠编译期判据抓。
 *
 * ## 期望值出处（不抄实现返回值）
 *
 * 拒绝消息的期望串 = 消息**本身应当说清的事**（谁、为什么、去哪儿改），逐字节钉；图形态的
 * 期望值来自枚举注释与 `RgCompiledAttachment` 的字段语义。编译产物侧的阳性锚点 = 同图里
 * 一张普通 offscreen 图**必须**有 barrier/条目，否则"零条目"会因为图本身非法而恒真。
 *
 * ## 变异红线（哪个变异让我红；答不出 = 摆设）
 *
 *  1. `planBarrier` 去掉 `!graphPlansImageLayout(compiled.kind)` 早退 → 组 2 红（externalImage
 *     出现在 barrier 计划里）。
 *  2. `planBeginRenderingEntry` 同上 → 组 2 红（或者若同时放开引用档，组 2 的条目断言红）。
 *  3. `graphPlansImageLayout` 的 externalImage 分支改成 true → 组 2 红（同 1）。
 *  4. `validateStorageUsageMatch` 删 externalImage 引用档那条 → 组 3 的 colorWrite/transfer
 *     拒绝红（它们会被放行到 beginRendering）。
 *  5. `validatePassRef` 删 `!compiled.resident` 豁免 → 组 4 正向红；把正向的 resident 改成
 *     false → 组 4 反向红。
 *  6. Lua 词表删 `{"externalImage", …}` → 组 5 正向红（解析报未知 kind）。
 */
#include <doctest/doctest.h>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import rlstd 带进来
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

export module test_attachment_external_image;

import rlstd;
import rlvk;
import vkerror;
import render_graph;
import render_graph_config;  // loadRenderGraphConfig（Lua 词表那组）
import pass_vocabulary;     // kIzbMaskState（graphics 档的合法 state 样例）

namespace RGL {
namespace {

/**
 * 临时 lua 配置（构造写盘、析构删除）。形态照 `tests/test_attachment_buffer.cppm`，
 * 本文件自带一份而不是共享：那份住在测试文件里而不是 `test_support`，抽公共 = 顺手改别人。
 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
		: path_(std::filesystem::temp_directory_path() / ("rgl_extimg_" + std::string(tag) + ".lua")) {
		std::ofstream out(path_);
		out << body;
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

std::string errOf(const std::expected<CompiledRenderGraph, Error>& g) {
	return g.has_value() ? "<编译竟然通过了>" : g.error().message;
}

std::string errOfConfig(const std::expected<RgGraphDesc, Error>& c) {
	return c.has_value() ? "<配置竟然加载通过了>" : c.error().message;
}

/** 单附件图（零 pass）：validator 拒绝面最先开火，不受 pass 规则干扰。 */
RgGraphDesc singleAtt(RgAttachmentDesc att) {
	RgGraphDesc d;
	d.attachments.push_back(std::move(att));
	return d;
}

/** 基图：swapchain + depth + 一张普通 offscreen（阳性锚点）+ 一张 externalImage。 */
RgGraphDesc baseGraph(RgAttachmentDesc ext) {
	return RgGraphDesc{
		.attachments = {
			RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain},
			RgAttachmentDesc{.name = "depth", .kind = RgAttachmentKind::depth},
			RgAttachmentDesc{.name = "img", .kind = RgAttachmentKind::offscreen,
				.format = "rgba16_sfloat"},
			std::move(ext),
		},
	};
}

/** 附件名在编译产物里的 slot（按名查；找不到 = 调用方错）。 */
RgAttachmentSlot slotOf(const CompiledRenderGraph& g, std::string_view name) {
	const auto it = std::ranges::find(g.attachments, name, &RgCompiledAttachment::name);
	REQUIRE(it != g.attachments.end());
	return static_cast<RgAttachmentSlot>(it - g.attachments.begin());
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：附件字段的按 kind 校验（消息逐字节）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("externalImage 字段面：只认 inherit / 零 extent / 零缩放 / 无 history·storageImage") {
	// format：非 offscreen/depthOffscreen 档只认 inherit（与 swapchain/depth 同一条兜底）。
	CHECK(errOf(compileRenderGraph(singleAtt(RgAttachmentDesc{
		        .name = "x", .kind = RgAttachmentKind::externalImage, .format = "rgba8_unorm"})))
		== "render graph: externalImage attachment 'x' must use format 'inherit' (got 'rgba8_unorm')");
	// extent：图不持有它的尺寸（模块规格里），填了 = 声明一个没人遵守的意图。
	CHECK(errOf(compileRenderGraph(singleAtt(RgAttachmentDesc{
		        .name = "x", .kind = RgAttachmentKind::externalImage, .extent = {64u, 64u}})))
		== "render graph: externalImage attachment 'x' must leave extent {0,0} (follows swapchain)");
	// extentScale 只对 offscreen 开放。
	CHECK(errOf(compileRenderGraph(singleAtt(RgAttachmentDesc{
		        .name = "x", .kind = RgAttachmentKind::externalImage, .extentScale = 0.5f})))
		== "render graph: extentScale is only allowed on offscreen attachments, but 'x' is "
		   "externalImage");
	// history 只对 offscreen 开放（externalImage 的跨帧内容由模块管，不需要图的历史档）。
	CHECK(errOf(compileRenderGraph(singleAtt(RgAttachmentDesc{
		        .name = "x", .kind = RgAttachmentKind::externalImage, .history = true})))
		== "render_graph: history=true requires kind=offscreen, but attachment 'x' is externalImage");
	// storageImage 是「执行器装配 RT 时加 STORAGE usage」的字段，对模块自有的图没有意义。
	CHECK(errOf(compileRenderGraph(singleAtt(RgAttachmentDesc{.name = "x",
		        .kind = RgAttachmentKind::externalImage, .storageImage = true})))
		== "render graph: storageImage=true requires kind=offscreen, but attachment 'x' is "
		   "externalImage");
	// 阳性锚点：默认字段（inherit / 零 extent / resident）必须编得过。
	CHECK_MESSAGE(compileRenderGraph(singleAtt(RgAttachmentDesc{
		            .name = "x", .kind = RgAttachmentKind::externalImage, .resident = true}))
		            .has_value(),
		"externalImage 的默认声明竟然编不过");
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：plan-only 做成结构（不进 barrier / 不进 beginRendering / 不 ensure RT）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("externalImage plan-only：零 barrier、零渲染条目；同图普通 offscreen 有 barrier（阳性锚点）") {
	const std::string ext = "extImg";
	RgGraphDesc d = baseGraph(RgAttachmentDesc{.name = ext,
		.kind = RgAttachmentKind::externalImage});
	d.passes = {
		// 普通 image 的写者 + depth 写者（阳性锚点：它们必须产 barrier）。
		RgPassDesc{.name = "writer", .kind = RgPassKind::drawMesh, .state = "opaque",
			.drawSource = "opaque",
			.outputs = {
				RgPassAttachment{.attachment = "depth", .usage = RgUsage::depthWrite},
				RgPassAttachment{.attachment = "img", .usage = RgUsage::colorWrite}}},
		// compute 节点体写 externalImage（storageImageWrite 是它的合法引用档）。
		RgPassDesc{.name = "moments", .kind = RgPassKind::compute, .state = "evssm_moments",
			.compute = RgComputeDesc{.dispatch = RgComputeDispatch::explicitGroups,
				.groups = {1u, 1u, 1u}},
			.outputs = {RgPassAttachment{.attachment = ext,
				.usage = RgUsage::storageImageWrite}}},
		// 图内读者采样它。
		RgPassDesc{.name = "light", .kind = RgPassKind::drawLight, .state = "light",
			.outputs = {RgPassAttachment{.attachment = "swapchain",
				.usage = RgUsage::colorWrite}},
			.inputs = {RgPassAttachment{.attachment = ext, .usage = RgUsage::sampleRead}}},
	};
	const auto compiled = compileRenderGraph(d);
	REQUIRE_MESSAGE(compiled.has_value(), errOf(compiled).c_str());
	const RgAttachmentSlot extSlot = slotOf(*compiled, ext);
	const RgAttachmentSlot imgSlot = slotOf(*compiled, "img");

	bool imgInBarriers = false;
	bool extInBarriers = false;
	bool extInRenderEntries = false;
	for (const auto& p : compiled->passes) {
		for (const auto& b : p.barriers) {
			imgInBarriers = imgInBarriers || b.attachment == imgSlot;
			extInBarriers = extInBarriers || b.attachment == extSlot;
		}
		for (const auto& c : p.colors)
			extInRenderEntries = extInRenderEntries || c.slot == extSlot;
		if (p.depth)
			extInRenderEntries = extInRenderEntries || p.depth->slot == extSlot;
		if (p.blitTarget)
			extInRenderEntries = extInRenderEntries || *p.blitTarget == extSlot;
	}
	// 阳性锚点：普通 offscreen 的颜色写必须产一条布局转换，否则下面的"零"是空真。
	CHECK_MESSAGE(imgInBarriers, "普通 offscreen 附件没进 barrier 计划——本用例的阳性锚点失效");
	// 被测：externalImage 一条都不产。
	CHECK_MESSAGE(!extInBarriers, "externalImage 出现在 barrier 计划里（图拿编出来的 oldLayout 转模块的图）");
	CHECK_MESSAGE(!extInRenderEntries, "externalImage 出现在 beginRendering 条目里（图没有它的 view）");
	// 编译产物字段：aspect 空（图不解析子资源）、frameStartDiscard=false（无图追踪布局）。
	const auto& compiledExt = compiled->attachments[extSlot];
	CHECK(compiledExt.aspect == vk::ImageAspectFlags{});
	CHECK_FALSE(compiledExt.frameStartDiscard);
	CHECK_FALSE(compiledExt.resident);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：引用档 × kind 匹配（允许三档 / 拒绝其余）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("externalImage 引用档：colorWrite / transfer / storage(buffer) 逐条拒，消息点名三档合法值") {
	const std::string ext = "extImg";
	const auto withRef = [&](RgPassDesc pass) {
		RgGraphDesc d = baseGraph(RgAttachmentDesc{.name = ext,
			.kind = RgAttachmentKind::externalImage, .resident = true});
		d.passes.push_back(std::move(pass));
		return errOf(compileRenderGraph(d));
	};
	// colorWrite：图没有它的 image/view，dynamic rendering 条目写不出来。
	const std::string colorMsg = withRef(RgPassDesc{.name = "p", .kind = RgPassKind::drawMesh,
		.state = "opaque", .drawSource = "opaque",
		.outputs = {RgPassAttachment{.attachment = ext, .usage = RgUsage::colorWrite}}});
	CHECK(colorMsg.find("references external image 'extImg' with usage 'colorWrite'")
		!= std::string::npos);
	CHECK(colorMsg.find("sampleRead/storageImageRead/storageImageWrite only") != std::string::npos);
	// transferRead：布局链归模块，图不代转。blit 档才允许 transferRead（draw 档的输入白名单
	// 是 sampleRead/storageRead，会先报一条别的错——那样测不到本档的判据）。
	const std::string transferMsg = withRef(RgPassDesc{.name = "p", .kind = RgPassKind::blit,
		.outputs = {RgPassAttachment{.attachment = "img", .usage = RgUsage::transferWrite}},
		.inputs = {RgPassAttachment{.attachment = ext, .usage = RgUsage::transferRead}}});
	CHECK(transferMsg.find("references external image 'extImg' with usage 'transferRead'")
		!= std::string::npos);
	// storage(buffer) 档：规则 9 先于规则 5 报"这一档不收"（可归因），不是泛泛的"非 buffer"。
	const std::string storageMsg = withRef(RgPassDesc{.name = "p", .kind = RgPassKind::drawMesh,
		.state = "opaque", .drawSource = "opaque",
		.outputs = {RgPassAttachment{.attachment = "swapchain", .usage = RgUsage::colorWrite}},
		.inputs = {RgPassAttachment{.attachment = ext, .usage = RgUsage::storageRead}}});
	CHECK(storageMsg.find("references external image 'extImg' with usage 'storageRead'")
		!= std::string::npos);
	// 反向配对：同一张图把引用换成 sampleRead（resident）必须编得过，否则上面三条红可能
	// 只是"externalImage 整个接不进来"。
	RgGraphDesc ok = baseGraph(RgAttachmentDesc{.name = ext,
		.kind = RgAttachmentKind::externalImage, .resident = true});
	ok.passes.push_back(RgPassDesc{.name = "p", .kind = RgPassKind::drawMesh, .state = "opaque",
		.drawSource = "opaque",
		.outputs = {RgPassAttachment{.attachment = "swapchain", .usage = RgUsage::colorWrite}},
		.inputs = {RgPassAttachment{.attachment = ext, .usage = RgUsage::sampleRead}}});
	CHECK_MESSAGE(compileRenderGraph(ok).has_value(), errOf(compileRenderGraph(ok)).c_str());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：resident = 读前置豁免（与 buffer/AS 同一个字段、同一条判据）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("externalImage 读前置：非 resident 无写者 → 拒；resident=true 同图 → 过且零 barrier") {
	const std::string ext = "extReadOnly";
	const auto graph = [&](bool resident) {
		RgGraphDesc d = baseGraph(RgAttachmentDesc{.name = ext,
			.kind = RgAttachmentKind::externalImage, .resident = resident});
		d.passes.push_back(RgPassDesc{.name = "p", .kind = RgPassKind::drawMesh, .state = "opaque",
			.drawSource = "opaque",
			.outputs = {RgPassAttachment{.attachment = "swapchain", .usage = RgUsage::colorWrite}},
			.inputs = {RgPassAttachment{.attachment = ext, .usage = RgUsage::sampleRead}}});
		return d;
	};
	// 反向：非 resident 且本帧没有写者 = 读未初始化内容。
	const auto plain = compileRenderGraph(graph(/*resident=*/false));
	REQUIRE_FALSE(plain.has_value());
	CHECK(plain.error().message.find("reads 'extReadOnly' before any write in the frame")
		!= std::string::npos);
	// 正向：resident = 内容由图外生产 ⟹ 豁免；且依旧零 barrier（plan-only 不受 resident 影响）。
	const auto resident = compileRenderGraph(graph(/*resident=*/true));
	REQUIRE_MESSAGE(resident.has_value(), errOf(resident).c_str());
	const RgAttachmentSlot extSlot = slotOf(*resident, ext);
	CHECK(resident->attachments[extSlot].resident);
	for (const auto& p : resident->passes)
		for (const auto& b : p.barriers)
			CHECK_MESSAGE(b.attachment != extSlot,
				("resident externalImage 出现在 barrier 计划里（pass=" + p.name + "）").c_str());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4b：depthWrite 的声明性产出（下一批收口第 3 刀）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("externalImage depthWrite：graphics 节点体声明合法（仍零 barrier/零条目）；其余形态与图属深度逐条拒") {
	const std::string ext = "extDepth";
	// 正向：graphics pass 把 externalImage 当深度附件写（点光 EVSSM face 的形态）。
	RgGraphDesc d = baseGraph(
		RgAttachmentDesc{.name = ext, .kind = RgAttachmentKind::externalImage});
	d.passes = {
		RgPassDesc{.name = "face", .kind = RgPassKind::graphics,
			.state = std::string{kIzbMaskState},
			.outputs = {RgPassAttachment{
				.attachment = ext, .usage = RgUsage::depthWrite}}},
		// 阳性锚点：swapchain 必须有人写（present 转换的前提），否则"零条目"是空真。
		RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
			.outputs = {RgPassAttachment{
				.attachment = "swapchain", .usage = RgUsage::colorWrite}}},
	};
	const auto compiled = compileRenderGraph(d);
	REQUIRE_MESSAGE(compiled.has_value(), errOf(compiled).c_str());
	const RgAttachmentSlot extSlot = slotOf(*compiled, ext);
	for (const auto& p : compiled->passes) {
		for (const auto& b : p.barriers)
			CHECK(b.attachment != extSlot);
		CHECK_FALSE(p.depth.has_value());  // 图不为 externalImage 产 beginRendering 条目
	}
	// 反向 1：非 graphics 形态（drawMesh）声明 depthWrite = 档位错，消息点名 graphics。
	{
		RgGraphDesc g = baseGraph(
			RgAttachmentDesc{.name = ext, .kind = RgAttachmentKind::externalImage});
		g.passes.push_back(RgPassDesc{.name = "p", .kind = RgPassKind::drawMesh,
			.state = "opaque", .drawSource = "opaque",
			.outputs = {RgPassAttachment{
				.attachment = ext, .usage = RgUsage::depthWrite}}});
		const std::string msg = errOf(compileRenderGraph(g));
		CHECK(msg.find("declares depthWrite on module-owned external image") != std::string::npos);
		CHECK(msg.find("only a graphics pass may declare it") != std::string::npos);
	}
	// 反向 2：graphics 对**图属**深度附件声明 depthWrite = 一条没人消费的深度条目，拒。
	{
		RgGraphDesc g;
		g.attachments = {RgAttachmentDesc{.name = "swapchain",
			.kind = RgAttachmentKind::swapchain}};
		g.attachments.push_back(
			RgAttachmentDesc{.name = "depth", .kind = RgAttachmentKind::depth});
		g.passes.push_back(RgPassDesc{.name = "face", .kind = RgPassKind::graphics,
			.state = std::string{kIzbMaskState},
			.outputs = {RgPassAttachment{
				.attachment = "depth", .usage = RgUsage::depthWrite}}});
		const std::string msg = errOf(compileRenderGraph(g));
		CHECK(msg.find("graphics pass 'face' declares depthWrite on 'depth'")
			!= std::string::npos);
		CHECK(msg.find("only module-owned external images accept") != std::string::npos);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 5：Lua 词表（枚举有值、配置词表必须挂号）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("Lua 词表认 externalImage；未知 kind 仍拒且消息带合法清单") {
	TempLua cfg("kind",
		"return { attachments = {\n"
		"  { name = \"swapchain\", kind = \"swapchain\" },\n"
		"  { name = \"ext\", kind = \"externalImage\" },\n"
		"},\n"
		"passes = {\n"
		"  { name = \"p\", state = \"opaque\", draws = \"opaque\",\n"
		"    outputs = { { attachment = \"swapchain\", usage = \"colorWrite\" } },\n"
		"    inputs = { { attachment = \"ext\", usage = \"sampleRead\" } } },\n"
		"} }\n");
	const auto loaded = loadRenderGraphConfig(cfg.pathStr());
	REQUIRE_MESSAGE(loaded.has_value(), errOfConfig(loaded).c_str());
	REQUIRE(loaded->attachments.size() == 2);
	CHECK(loaded->attachments[1].kind == RgAttachmentKind::externalImage);

	TempLua bad("badkind",
		"return { attachments = { { name = \"x\", kind = \"externalimage\" } } }\n");
	const auto rejected = loadRenderGraphConfig(bad.pathStr());
	REQUIRE_FALSE(rejected.has_value());
	CHECK(rejected.error().message.find("externalimage") != std::string::npos);
}

}  // namespace RGL
