module;
/**
 * test_compute_pass —— 渲染图 **compute pass 档**（第一刀：只做机制，不接生产 pass）
 * 设计出处 = docs/rtgi_plan.md §3.2 + docs/compute_调研.md §6 D1（plan-only 红线）
 *
 * ## 被测契约（四句话）
 *
 *  1. `RgPassKind::compute` 的 pass **不 beginRendering**：编译产物里它没有 colors/depth
 *     条目、没有 blitTarget（`planBeginRenderingEntry` 的兜底 else 已收窄到 transferWrite）；
 *     它的输出只产一条 →eGeneral 的 barrier。
 *  2. 图像 storage 三档（storageImageRead/Write/ReadWrite）是**第三条轴**：只准非 buffer 附件 +
 *     只准 compute / graphics pass（`validateStorageUsageMatch` 三方匹配）；buffer 档的 storage
 *     两档语义（无布局、plan-only）逐字节不动。readwrite 只进 outputs（inputs 白名单不放开它）。
 *  3. `sampleRead` 的 stage = AllGraphics | **ComputeShader**：ALL_GRAPHICS 不含 compute，
 *     改窄 = compute 采样 image 的 barrier 静默漏同步（VVL syncval 实测盲区）。
 *  4. dispatch 尺寸 = 「sizeFrom 附件自己的 extent 逐轴 ceil ÷ workgroup，任何轴至少 1」，
 *     口径唯一落点 = `computeDispatchGroups`（执行器与单测吃同一个闭式）。
 *  5.（S4b-2）`RgComputeDesc::groups` 三轴全 >0 = 显式档（sizeFrom 必须空、可只写 buffer），
 *     部分 0 = 两个来源混用、编译期拒；显式档经 `RgPassPlan::computeGroups` 原样透传。
 *  6.（S4b-3a）档位是显式字段 `RgComputeDesc::dispatch`（imageExtent / explicitGroups /
 *     bodyOwned），**不从 sizeFrom/groups 反推**——缺 sizeFrom 在默认 imageExtent 档仍是编译期
 *     拒绝（组 3 恢复的拒绝用例钉着它）。bodyOwned：至少一条输出即可（buffer-only 合法），
 *     plan 的 computeDispatch 原样透传，组数由节点体决定且其 ownsDispatch() 必须为 true；
 *     执行器每次 record 前经 `setFrameContext` 注入本帧 FrameDrawList。
 *
 * ## 期望值出处（不抄实现返回值）
 *
 * barrier 的 layout/stage/access 期望值出处 = Vulkan spec（storage image 读写只允许
 * GENERAL 布局；ALL_GRAPHICS 位定义不含 compute）+ `docs/rtgi_plan.md` §3.2 第 2
 * 条的定案；组数期望值 = 手算闭式（1280/8=160、641/8→81、361/8→46、1×1 恒 1×1×1）；
 * 错误消息的期望串 = 消息本身应当说清的事（哪个 pass、哪条附件、期望什么 usage）。
 *
 * ## 变异红线（哪个变异让我红；答不出 = 摆设）
 *
 *   M1. `precheckPass` 的 compute 分派删掉（case 改 `return {}`）→ 组 3 的拒绝面全红
 *       （带 0 workgroup / 无图像写 / 带 draws 的 compute pass 全部被放行）。
 *   M2. `planBeginRenderingEntry` 改回 `else plan.blitTarget = slot;`（兜底档）→ 组 1 的
 *       「blitTarget 必须 nullopt」红（compute 输出被误记成 blit 目标 = 执行器对非 transfer
 *       附件解引用 blitSource 发 vkCmdBlitImage）。
 *   M3. `usageInfo(sampleRead).stage` 改窄回 `eAllGraphics` → 组 1 的 dstStage 断言红 +
 *       tests/test_render_graph.cppm「跨布局读→读」那条的 srcStage 红。
 *   M4. `validateStorageUsageMatch` 删「storageImage 只准 compute/graphics pass」一条 →
 *       组 3「draw pass 用 storageImageWrite」红（图形 pass 绕开 beginRendering 写 image）。
 *   M4b. 同条规则退回「只准 compute」（不放行 graphics）→ 组 3.1 的 graphics 正向用例红。
 *   M5. 删「storageImage 档用在 buffer 附件」一条 → 组 3 对应条红（会落进泛化的
 *       non-storage 消息，逐字节钉的期望串拦住归因错）。
 *   M6. 删「至少一个 storageImageWrite」一条 → 组 3 第一条红（纯 buffer 写的 compute
 *       进图 = 图外工作的形态披上图内节点皮）。
 *   M7. 删 sizeFrom 命中检查（只判非空）→ 组 3 的「sizeFrom 指向输入」红。
 *   M8. `computeDispatchGroups` 的 workgroup-0 守卫删掉 → 组 2 的除零断言红（UB/崩，
 *       总之过不了「返回全 0」这条钉）。
 *   M9. ceilDiv 的 `max(1u, …)` 去掉 → 组 2 的 extent 0 档红（0 组 dispatch = 静默不跑）。
 *  M10. `ComputeRegistry::add` 的重名 throw 删掉 → 组 4 重名拒绝红（后注册者顶掉前者 =
 *       「图里有 pass、录的却是别人的活」）。
 *  M11. 把 `restir_init` 并进 kAllPassStates（compute 词表与 StateKit 词表合并）→ 组 5 的
 *       「isKnownStateName("restir_init") == false」红（并表会绑架 stateNamesCoverAll，
 *       逼着给 compute 造无用的图形动态状态）。
 *  M12. Lua 词表漏登记（compute kind 或 storageImage 两档，债-122 原始形态）→ 组 6 正向红。
 *  M13. `kindName(RgPassKind)` 不加 compute → **编译不过**（穷尽 switch 无 default，这条
 *       是构造性护栏，不占运行时判据）。
 *  M14. `readComputeBlock` 去掉 workgroup `< 1` 检查 → 组 6 的负数用例红（-8 回绕成
 *       4294967288，dispatch 只发 1 组，输出图大半未写；precheck 只拒 0 拦不住）。
 *  M15. `validateAttachmentStorageImage` 删 kind 检查 / 删 inherit 检查 → 组 1b 两条
 *       反向用例各自红（depth 用 storageImage 被放行 / storage view 指向不保证 STORAGE
 *       的后缓冲格式，错误推迟到 vkCreateImageView）。
 *  M16. `precheckComputeShape` 删「显式档 sizeFrom 必须为空」一条 → 组 3.2 的混用拒绝红
 *       （两个 dispatch 来源同时说话，执行器只读其中一个）。
 *  M17. `compileOnePass` 删 `plan.computeGroups = pass.compute.groups` → 组 3.2 的
 *       两条正例在「computeGroups 三轴透传」处红（显式组数在编译器与执行器之间丢失）。
 *  M18. `checkComputeHasOutput` 让 bodyOwned 跳过「至少一条输出」→ 组 3.3③ 无输出用例红
 *       （零输出的 compute pass 被放行 = 图里挂了个不写任何东西的节点）。
 *  M19. `dispatchMode` 改回按 sizeFrom/groups 反推（不读显式档位）→ 组 3 恢复的
 *       「imageExtent 缺 sizeFrom」拒绝红（同一字段形状被误判成 bodyOwned 放行）。
 *  M20. `checkImageExtentFields` 删「sizeFrom 必填」→ 同 M19 的红，恢复用例就是这枚
 *       阳性锚点（判据退化的直接靶子）。
 *  M21. `bodyOwnsDispatchFor` 改成恒 true（吞掉 ownsDispatch 检查）→ 组 4.5 的 false
 *       负例红（bodyOwned 交给不 own dispatch 的旧节点体 = 静默 dispatch 0 组）。
 *
 * 🔴 **本文件测不到的**：执行器 dispatch 分支的端到端（recordComputePass → ComputeEntry
 * 真录命令）——本刀不接生产 pass、无真 shader，判据 = `just gates` 门开冒烟逐位不变 +
 * 四枚截图锚；带设备的正向录制形态随真实的 compute pass 落地（届时按 §3.6 的口径立判据，
 * 不是哈希锚）。
 */
#include <doctest/doctest.h>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import kdxstd 带进来
#include <string>
#include <string_view>

export module test_compute_pass;

import kdxstd;
import file_io;
import kdxvk;
import render_graph;
import render_graph_config;  // loadRenderGraphConfig（Lua 词表那组的入口）
import pass_vocabulary;      // kComputePassStates 与 StateKit 词表的**分表**判据
import compute_registry;     // ComputeRegistry（fake body 的 add/find/重名拒绝）
import frame_draw_list;      // S4b-3a：fake body 验证 setFrameContext 收到本帧 FrameDrawList
import vkerror;

namespace Knodax {
namespace {

/** 临时 lua 配置（构造写盘、析构删除）。形态照 tests/test_attachment_buffer.cppm。 */
class TempLua {
public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("kdx_compcfg_" + std::string(tag) + ".lua")) {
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

/**
 * 最小 compute 图：geometry（drawMesh 写 depth）→ rtgi（compute 写半分辨率 rt、采 depth）
 * → tonemap（drawLight 上屏）。compute 侧的每条判据（barrier/plan 形状/dispatch 透传）都在
 * 这张图上验；拒绝面组各改一处。
 * @param workgroup compute 工作组（默认 8×8×1）
 * @param sizeFrom dispatch 尺寸来源附件名（默认 "rt"）
 */
RgGraphDesc computeGraph(std::array<uint32_t, 3> workgroup = {8u, 8u, 1u},
	std::string sizeFrom = "rt", bool storageImage = false) {
	return RgGraphDesc{
		.attachments = {
			RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain},
			RgAttachmentDesc{.name = "depth", .kind = RgAttachmentKind::depth},
			RgAttachmentDesc{.name = "rt", .kind = RgAttachmentKind::offscreen,
				.format = "rgba16_sfloat", .extentScale = 0.5f,
				.storageImage = storageImage},
		},
		.passes = {
			RgPassDesc{.name = "geometry", .kind = RgPassKind::drawMesh, .state = "opaque",
				.drawSource = "opaque",
				.outputs = {RgPassAttachment{.attachment = "depth",
					.usage = RgUsage::depthWrite}}},
			RgPassDesc{.name = "rtgi", .kind = RgPassKind::compute, .state = "restir_init",
				.compute = RgComputeDesc{.workgroup = workgroup, .sizeFrom = std::move(sizeFrom)},
				.outputs = {RgPassAttachment{.attachment = "rt",
					.usage = RgUsage::storageImageWrite}},
				.inputs = {RgPassAttachment{.attachment = "depth",
					.usage = RgUsage::sampleRead}}},
			RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
				.outputs = {RgPassAttachment{.attachment = "swapchain",
					.usage = RgUsage::colorWrite}}},
		},
	};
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

/** 无节点体的假 body：只验注册表的分派与所有权，不验录制（录制要真 CommandBuffer）。 */
class FakeBody final : public ComputePassBody {
public:
	void record(vk::raii::CommandBuffer&, const RgPassPlan&,
		const std::array<uint32_t, 3>&, vk::Extent2D, vk::Extent2D) override {
		++calls;
	}
	uint32_t calls = 0;
};

/**
 * 记录帧上下文注入的假 body（S4b-3a）：只断言「收到哪一份 FrameDrawList、收了几次」，
 * 不碰 Vulkan。`record` 沿用 FakeBody 的空实现——执行器每次 record 前注入这一条是契约。
 */
class ContextAwareBody final : public ComputePassBody {
public:
	// 这枚 fake 模拟 bodyOwned 节点体：接手 dispatch，必须显式声明 ownsDispatch()==true。
	bool ownsDispatch() const override { return true; }
	void setFrameContext(const FrameDrawList& list) override {
		seen = &list;  // 引用只在本次 record 有效；这里只存指针供同帧断言，不跨帧持有
		++contextCalls;
	}
	void record(vk::raii::CommandBuffer&, const RgPassPlan&,
		const std::array<uint32_t, 3>&, vk::Extent2D, vk::Extent2D) override {
		++calls;
	}
	const FrameDrawList* seen = nullptr;
	uint32_t contextCalls = 0;
	uint32_t calls = 0;
};

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：最小 compute 图 —— barrier 形状 + plan 不产渲染条目 + dispatch 透传
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("compute pass：输出转 eGeneral/Compute、不产 colors/depth/blitTarget、workgroup/sizeSource 透传") {
	const auto d = computeGraph();
	const auto g = compileRenderGraph(d);
	REQUIRE_MESSAGE(g.has_value(), errOfBuild(d).c_str());

	const auto* plan = passNamed(*g, "rtgi");
	REQUIRE(plan != nullptr);
	CHECK(plan->kind == RgPassKind::compute);
	CHECK(plan->state == "restir_init");

	// 🔴 阳性锚点（少了它下面的"零条目"会因"图根本没编出 compute"而空真）：compute 的
	// 输出附件**确实产了一条 barrier**，且三元组 = storageImageWrite 的定义
	// （eGeneral / AllGraphics|ComputeShader / ShaderWrite —— 出处 = Vulkan spec：storage
	// image 读写只允许 GENERAL 布局；pass-kind 校验放行 compute 与 graphics 两档，stage 必须
	// 同时覆盖两阶段，只给 ComputeShader = graphics 消费者漏同步）。
	const RgAttachmentSlot rtSlot = plan->computeSizeSource;
	REQUIRE(rtSlot != kRgNoAttachment);
	const auto* writeBarrier = barrierAt(*plan, rtSlot);
	REQUIRE(writeBarrier != nullptr);
	CHECK(writeBarrier->newLayout == vk::ImageLayout::eGeneral);
	CHECK(writeBarrier->dstStage
		== (vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader));
	CHECK(writeBarrier->dstAccess == vk::AccessFlagBits2::eShaderWrite);

	// sampleRead 的 dst 侧必须覆盖 compute（变异 M3 的靶子）：geometry 的 depthWrite →
	// rtgi 的 sampleRead，这条 barrier 的 dst 阶段漏 ComputeShader = compute 采样深度是
	// 一次没有任何依赖的读（VVL 对"布局对、缺顺序"不报，§4/N3）。
	const auto depthSlot = static_cast<RgAttachmentSlot>(1);
	const auto* readBarrier = barrierAt(*plan, depthSlot);
	REQUIRE(readBarrier != nullptr);
	CHECK(readBarrier->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
	CHECK(readBarrier->dstStage
		== (vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader));
	CHECK(readBarrier->dstAccess == vk::AccessFlagBits2::eShaderRead);

	// 判据本体（变异 M2 的靶子）：compute 不调 beginRendering ⟹ 它**没有任何**渲染条目。
	// 旧的 `else plan.blitTarget = slot;` 兜底会把 storageImageWrite 输出误记成 blit 目标。
	CHECK(plan->colors.empty());
	CHECK_FALSE(plan->depth.has_value());
	CHECK_FALSE(plan->blitSource.has_value());
	CHECK_MESSAGE(!plan->blitTarget.has_value(),
		"compute 输出被误记成 blitTarget（planBeginRenderingEntry 的兜底 else 没收窄）");

	// dispatch 透传：档位显式、workgroup 原样、sizeSource 指向 sizeFrom 解析出的 slot（= rt，下标 2）。
	CHECK(plan->computeDispatch == RgComputeDispatch::imageExtent);
	CHECK(plan->computeWorkgroup == (std::array<uint32_t, 3>{8u, 8u, 1u}));
	CHECK(rtSlot == 2u);
	CHECK(g->attachments[rtSlot].name == "rt");

	// 非 compute pass 的 compute 字段恒默认值（透传不是全局赋值；执行器按 kind 分派，
	// 默认值让"读错档"是显式的默认档/kRgNoAttachment 而不是别的 pass 的真值）。
	const auto* geo = passNamed(*g, "geometry");
	REQUIRE(geo != nullptr);
	CHECK(geo->computeDispatch == RgComputeDispatch::imageExtent);
	CHECK(geo->computeWorkgroup == (std::array<uint32_t, 3>{0u, 0u, 0u}));
	CHECK(geo->computeSizeSource == kRgNoAttachment);
}

TEST_CASE("storageImage 附件：仅 offscreen + 具名格式；编译产物透传（compute 输出 RT 的规格位）") {
	// 正向：rt 声明 storageImage=true，编译产物必须原样带位（执行器据此走带 STORAGE 的
	// RT 规格；漏透传 = 每帧 ensure 仍建 sampled-only 图，storage view 非法）。
	const auto okDesc = computeGraph({8u, 8u, 1u}, "rt", true);
	const auto g = compileRenderGraph(okDesc);
	REQUIRE_MESSAGE(g.has_value(), errOfBuild(okDesc).c_str());
	REQUIRE(g->attachments.size() == 3);
	CHECK(g->attachments[2].name == "rt");
	CHECK(g->attachments[2].storageImage);

	// 反向 1：depth 附件声明 storageImage = 声明一个执行器不会兑现的意图（资源归 Resources）。
	auto badDepth = computeGraph();
	badDepth.attachments[1].storageImage = true;
	const auto e1 = errOfBuild(badDepth);
	CHECK_MESSAGE(e1.find("storageImage=true requires kind=offscreen") != std::string::npos,
		"depth 附件用 storageImage 未被拒：", e1);

	// 反向 2：offscreen + "inherit" —— storage image 的格式必须支持 STORAGE，后缓冲格式
	// 是否支持随驱动/格式而异；要求显式格式，把错误留在编译期而不是 vkCreateImageView。
	auto badFmt = computeGraph({8u, 8u, 1u}, "rt", true);
	badFmt.attachments[2].format = "inherit";
	const auto e2 = errOfBuild(badFmt);
	CHECK_MESSAGE(e2.find("must declare an explicit format") != std::string::npos,
		"storageImage + inherit 未被拒：", e2);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：computeDispatchGroups 闭式（口径唯一落点，期望值手算）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("computeDispatchGroups：逐轴 ceil、z 按 1 层、任何轴至少 1、workgroup 含 0 = 全 0") {
	// 闭式手算：1280/8 = 160、720/8 = 90（整除档：ceil 不许多给一格，变异 = ceil 写成 +1）
	CHECK(computeDispatchGroups({1280u, 720u}, {8u, 8u, 1u})
		== (std::array<uint32_t, 3>{160u, 90u, 1u}));
	// 非整除档：641/8 = 80.125 → 81、361/8 = 45.125 → 46（floor 的写法在这里必红）
	CHECK(computeDispatchGroups({641u, 361u}, {8u, 8u, 1u})
		== (std::array<uint32_t, 3>{81u, 46u, 1u}));
	// 小于一个工作组：至少 1 组（0 组 = "看起来跑了其实没跑"）
	CHECK(computeDispatchGroups({1u, 1u}, {8u, 8u, 1u})
		== (std::array<uint32_t, 3>{1u, 1u, 1u}));
	// extent 0（退化档，变异 M9 的靶子）：仍 ≥1
	CHECK(computeDispatchGroups({0u, 0u}, {8u, 8u, 1u})
		== (std::array<uint32_t, 3>{1u, 1u, 1u}));
	// z 轴按 extent.z = 1 算：wgZ 再大也是 1 组（图属 RT 恒单层）
	CHECK(computeDispatchGroups({64u, 64u}, {16u, 16u, 16u})
		== (std::array<uint32_t, 3>{4u, 4u, 1u}));
	// 🔴 workgroup 含 0 = 调用方违约（precheckComputePass 已在编译期拒过；这里是纯函数的
	// 钉：返回**全 0**，不抛、不兜 1 —— 变异 M8 删守卫后这条红/崩）。
	CHECK(computeDispatchGroups({64u, 64u}, {0u, 8u, 1u})
		== (std::array<uint32_t, 3>{0u, 0u, 0u}));
	CHECK(computeDispatchGroups({64u, 64u}, {8u, 0u, 1u})
		== (std::array<uint32_t, 3>{0u, 0u, 0u}));
	CHECK(computeDispatchGroups({64u, 64u}, {8u, 8u, 0u})
		== (std::array<uint32_t, 3>{0u, 0u, 0u}));
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：拒绝面（每条消息点名 pass + 附件/字段 + 期望；逐条与"合法形态"成对）
// ═══════════════════════════════════════════════════════════════════════════

// ⑧「缺 size_from」在 S4b-3a 显式档位下**恢复**为编译期拒绝（imageExtent 档必填）；
// 同一字段形状改成 bodyOwned 档即放行——这对正/反用例证明判据读的是显式档位而非字段推断。
TEST_CASE("compute 预检拒绝面：无图像写 / sizeFrom 不命中 / colorWrite 输出 / 带 draws / workgroup 0 / 缺 state / imageExtent 缺 size_from") {
	// 阳性锚点（本组的一半价值）：基准图**必须**编译得过，否则下面的红可能只是"compute
	// 档整个编不过"。
	CHECK_MESSAGE(compileRenderGraph(computeGraph()).has_value(),
		errOfBuild(computeGraph()).c_str());

	// ① 无 storageImageWrite 输出（只写 buffer = 图外工作的形态披上图内节点皮）。
	// sizeFrom 保持 "rt"（非空，不先撞 shape）——输出里没有 rt 的图像写，先撞"无图像写"。
	{
		registerBufferAttachment("rtmpCompBufOnly", [] { return vk::DeviceSize{64}; });
		auto d = computeGraph();
		d.passes[1].outputs = {RgPassAttachment{.attachment = "rtmpCompBufOnly",
			.usage = RgUsage::storageWrite}};
		const auto msg = errOfBuild(d);
		CHECK(msg.find("compute pass 'rtgi' has no storageImageWrite or storageImageReadWrite "
		               "output") != std::string::npos);
	}

	// ② sizeFrom 指向**输入**（不是本 pass 写的图像）。
	{
		auto d = computeGraph();
		d.passes[1].compute.sizeFrom = "depth";  // depth 是本 pass 的 sampleRead 输入
		const auto msg = errOfBuild(d);
		CHECK(msg.find("size_from 'depth' is not one of its storageImageWrite or "
		               "storageImageReadWrite outputs") != std::string::npos);
	}

	// ③ sizeFrom 指向图里根本没有的名字。
	{
		auto d = computeGraph();
		d.passes[1].compute.sizeFrom = "nope";
		const auto msg = errOfBuild(d);
		CHECK(msg.find("size_from 'nope' is not one of its storageImageWrite or "
		               "storageImageReadWrite outputs") != std::string::npos);
	}

	// ④ compute pass 带 colorWrite 输出（compute 不 beginRendering）。
	{
		auto d = computeGraph();
		d.passes[1].outputs.push_back(RgPassAttachment{.attachment = "swapchain",
			.usage = RgUsage::colorWrite});
		const auto msg = errOfBuild(d);
		CHECK(msg.find("compute pass 'rtgi' output 'swapchain' must be storageImageWrite, "
		               "storageImageReadWrite or storageWrite") != std::string::npos);
	}

	// ⑤ compute pass 带 drawSource（不消费绘制段）。
	{
		auto d = computeGraph();
		d.passes[1].drawSource = "opaque";
		const auto msg = errOfBuild(d);
		CHECK(msg.find("compute pass 'rtgi' must not declare draws") != std::string::npos);
	}

	// ⑥ workgroup 含 0（逐轴点名）。
	{
		auto d = computeGraph({8u, 0u, 1u});
		const auto msg = errOfBuild(d);
		CHECK(msg.find("compute pass 'rtgi' workgroup axis 1 is 0") != std::string::npos);
	}

	// ⑦ state 空。
	{
		auto d = computeGraph();
		d.passes[1].state = "";
		const auto msg = errOfBuild(d);
		CHECK(msg.find("compute pass 'rtgi' requires non-empty state") != std::string::npos);
	}

	// ⑧（判据退化阳性锚，M19/M20 的靶子）：imageExtent 档缺 sizeFrom → 必须拒（原消息逐字）。
	// 正/反对偶：同一份图只把档位改成 bodyOwned 就必须放行——证明档位是承重字段。
	{
		auto d = computeGraph();
		d.passes[1].compute.dispatch = RgComputeDispatch::imageExtent;
		d.passes[1].compute.sizeFrom = "";
		const auto msg = errOfBuild(d);
		CHECK(msg.find("needs compute.size_from") != std::string::npos);

		auto owned = d;
		owned.passes[1].compute.dispatch = RgComputeDispatch::bodyOwned;
		CHECK_MESSAGE(compileRenderGraph(owned).has_value(), errOfBuild(owned).c_str());
	}

	// ⑨ 输入侧非法 usage（transferRead 对 compute pass 无意义——blit 两端才用它）。
	{
		auto d = computeGraph();
		d.passes[1].inputs.push_back(RgPassAttachment{.attachment = "rt",
			.usage = RgUsage::transferRead});  // rt 已被本 pass 写，读前置不拦，专打输入白名单
		const auto msg = errOfBuild(d);
		CHECK(msg.find("compute pass 'rtgi' input 'rt' must be sampleRead, storageRead, "
		               "storageImageRead or asRead") != std::string::npos);
	}
}

TEST_CASE("三方匹配拒绝面：draw pass 用 storageImageWrite / buffer 附件用 storageImage / image 附件用 storage（原反向仍红）") {
	// 阳性锚点：compute pass 用 storageImageWrite（组 1 已钉）+ 本用例的合法 buffer 图。
	registerBufferAttachment("rtmpCompTriBuf", [] { return vk::DeviceSize{128}; });

	// ①（变异 M4 的靶子）draw pass 用 storageImageWrite：图形 pass 的写就是
	// colorWrite/depthWrite，绕到 storageImage 写 = 声明一个不 beginRendering 的渲染写。
	{
		auto d = computeGraph();
		d.passes[0].outputs.push_back(RgPassAttachment{.attachment = "rt",
			.usage = RgUsage::storageImageWrite});
		const auto msg = errOfBuild(d);
		// graphics 档也允许 storageImage*（节点体自己绑描述符），drawMesh/drawLight 仍是
		// 拒绝面；消息点名两档合法 pass。
		CHECK(msg.find("pass 'geometry' uses storage image usage on attachment 'rt' but only "
		               "compute or graphics passes may declare it") != std::string::npos);
	}

	// ②（变异 M5 的靶子）buffer 附件用 storageImageWrite：消息必须是"buffer 用错"那条，
	// 不是泛化的 non-storage（两种坏法的修复位置不同）。
	{
		auto d = computeGraph();
		d.attachments.push_back(RgAttachmentDesc{.name = "rtmpCompTriBuf",
			.kind = RgAttachmentKind::buffer});
		d.passes[1].outputs = {RgPassAttachment{.attachment = "rtmpCompTriBuf",
			.usage = RgUsage::storageImageWrite}};
		d.passes[1].compute.sizeFrom = "rtmpCompTriBuf";
		const auto msg = errOfBuild(d);
		CHECK(msg.find("uses storage image usage on buffer attachment 'rtmpCompTriBuf'")
			!= std::string::npos);
	}

	// ③ 原有反向规则仍红（逐字节不变，test_attachment_buffer 组 3 同款消息）：image 附件
	// 用 buffer 档的 storageWrite = 声明"这块 image 我不转布局"。⚠ 挂在 **draw pass** 上——
	// 挂 compute pass 会先撞 compute 预检的"无图像写"，红的就不是三方匹配这条了。
	{
		auto d = computeGraph();
		d.passes[0].outputs.push_back(RgPassAttachment{.attachment = "rt",
			.usage = RgUsage::storageWrite});
		const auto msg = errOfBuild(d);
		CHECK(msg.find("uses storage usage on non-buffer attachment 'rt'")
			!= std::string::npos);
	}

	// ④ compute pass 的输入用 storageImageRead 读**未写过**的图 → 读前置照常拦
	//（storageImageRead 计为读角色：isReadUsage 漏加它 = 读前置从此看不见这档）。
	{
		auto d = computeGraph();
		d.passes[1].inputs.push_back(RgPassAttachment{.attachment = "swapchain",
			.usage = RgUsage::storageImageRead});
		const auto msg = errOfBuild(d);
		CHECK(msg.find("reads 'swapchain' before any write in the frame") != std::string::npos);
	}
}

TEST_CASE("三方匹配正向：graphics 节点体可声明 storageImageRead/Write（节点体自己绑描述符）") {
	// 图：trace（compute 写 rtIn storageImageWrite）→ compose（graphics 读 rtIn
	// storageImageRead、写 rtOut storageImageWrite）→ tonemap（drawLight 读 rtOut 上屏）。
	// 阳性锚点（变异 M4b 的靶子）：validateStorageUsageMatch 的 storageImage* 规则必须放行
	// graphics 档；退回「只准 compute」→ REQUIRE(compiled) 红。同图把 compose 改成 drawMesh
	// 则仍被拒（拒绝面在上一用例 ①）。
	const RgGraphDesc d{
		.attachments = {
			RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain},
			RgAttachmentDesc{.name = "rtIn", .kind = RgAttachmentKind::offscreen,
				.format = "rgba16_sfloat", .storageImage = true},
			RgAttachmentDesc{.name = "rtOut", .kind = RgAttachmentKind::offscreen,
				.format = "rgba16_sfloat", .storageImage = true},
		},
		.passes = {
			RgPassDesc{.name = "trace", .kind = RgPassKind::compute, .state = "restir_init",
				.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u}, .sizeFrom = "rtIn"},
				.outputs = {RgPassAttachment{.attachment = "rtIn",
					.usage = RgUsage::storageImageWrite}}},
			RgPassDesc{.name = "compose", .kind = RgPassKind::graphics, .state = "izb_mask",
				.outputs = {RgPassAttachment{.attachment = "rtOut",
					.usage = RgUsage::storageImageWrite}},
				.inputs = {RgPassAttachment{.attachment = "rtIn",
					.usage = RgUsage::storageImageRead}}},
			RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
				.outputs = {RgPassAttachment{.attachment = "swapchain",
					.usage = RgUsage::colorWrite}},
				.inputs = {RgPassAttachment{.attachment = "rtOut",
					.usage = RgUsage::sampleRead}}},
		},
	};
	const auto g = compileRenderGraph(d);
	REQUIRE_MESSAGE(g.has_value(), errOfBuild(d).c_str());
	const auto* compose = passNamed(*g, "compose");
	REQUIRE(compose != nullptr);
	CHECK(compose->kind == RgPassKind::graphics);
	// 图仍为它在 compute 写之后发 General 转换（storageImage 读写布局 = GENERAL；
	// dst 阶段必须同时覆盖 graphics 与 compute）。
	CHECK(barrierAt(*compose, 1u) != nullptr);
	CHECK(barrierAt(*compose, 1u)->newLayout == vk::ImageLayout::eGeneral);
	CHECK(barrierAt(*compose, 1u)->dstStage
		== (vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader));
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3.2：S4b-2 显式组数档 —— buffer-only 放行 / 图像放行 / 混用与部分 0 拒
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("compute 显式组数档：buffer-only 与图像输出均可编译；sizeFrom 混用、三轴部分 0 被拒") {
	const std::array<uint32_t, 3> groups{1u, 2u, 3u};
	const std::string buf = "rtmpCompExplicitBuf";
	registerBufferAttachment(buf, [] { return vk::DeviceSize{64}; });

	// ① 正例（变异 M17 的靶子，buffer-only）：显式组数 + 只写 buffer + sizeFrom 空。
	// 同一形态在旧档必须红（组 3①，M6 语义不丢）；显式档放行是为 meshlet_cull 纳图铺路。
	auto explicitBuf = computeGraph();
	explicitBuf.attachments.push_back(
		RgAttachmentDesc{.name = buf, .kind = RgAttachmentKind::buffer});
	explicitBuf.passes[1].compute.dispatch = RgComputeDispatch::explicitGroups;
	explicitBuf.passes[1].compute.groups = groups;
	explicitBuf.passes[1].compute.sizeFrom.clear();
	explicitBuf.passes[1].outputs = {RgPassAttachment{.attachment = buf,
		.usage = RgUsage::storageWrite}};
	explicitBuf.passes[1].inputs.clear();  // 无图像读写 ⟹ 本 pass 不产生任何图像 barrier
	const auto gb = compileRenderGraph(explicitBuf);
	REQUIRE_MESSAGE(gb.has_value(), errOfBuild(explicitBuf).c_str());
	const auto* plan = passNamed(*gb, "rtgi");
	REQUIRE(plan != nullptr);
	CHECK(plan->computeDispatch == RgComputeDispatch::explicitGroups);
	CHECK(plan->computeGroups == groups);
	CHECK(plan->computeSizeSource == kRgNoAttachment);
	// 🔴 显式档不产生图像 barrier：buffer 档 usage 无布局（plan-only 护栏在 planBarrier），
	// 若有人让显式档也走 sizeFrom 解析，这条会因 kRgNoAttachment 被解析成真实 slot 而红。
	CHECK(plan->barriers.empty());
	// 旧档 barrier 语义不改（组 1 已逐字段钉三元组）：组数恒默认 0、sizeSource 仍是图像写。
	const auto legacy = computeGraph();
	const auto gl = compileRenderGraph(legacy);
	REQUIRE_MESSAGE(gl.has_value(), errOfBuild(legacy).c_str());
	const auto* legacyPlan = passNamed(*gl, "rtgi");
	REQUIRE(legacyPlan != nullptr);
	CHECK(legacyPlan->computeDispatch == RgComputeDispatch::imageExtent);
	CHECK(legacyPlan->computeGroups == (std::array<uint32_t, 3>{0u, 0u, 0u}));
	CHECK(legacyPlan->computeSizeSource != kRgNoAttachment);

	// ② 正例：显式组数 + 图像输出（sizeFrom 空也合法，不要求它命中本 pass 的图像写）。
	auto explicitImg = computeGraph();
	explicitImg.passes[1].compute.dispatch = RgComputeDispatch::explicitGroups;
	explicitImg.passes[1].compute.groups = groups;
	explicitImg.passes[1].compute.sizeFrom.clear();
	const auto gi = compileRenderGraph(explicitImg);
	REQUIRE_MESSAGE(gi.has_value(), errOfBuild(explicitImg).c_str());
	const auto* imgPlan = passNamed(*gi, "rtgi");
	REQUIRE(imgPlan != nullptr);
	CHECK(imgPlan->computeDispatch == RgComputeDispatch::explicitGroups);
	CHECK(imgPlan->computeGroups == groups);
	CHECK(imgPlan->computeSizeSource == kRgNoAttachment);
	// 图像写仍产 barrier（显式档只换组数来源，不换布局链；判据口径复用组 1）。
	CHECK(barrierAt(*imgPlan, 2u) != nullptr);

	// ③ 拒绝（变异 M16 的靶子）：显式组数 + sizeFrom 非空 = 两个来源同时说话。
	{
		auto d = computeGraph();
		d.passes[1].compute.dispatch = RgComputeDispatch::explicitGroups;
		d.passes[1].compute.groups = groups;
		const auto msg = errOfBuild(d);
		CHECK(msg.find("two dispatch sources cannot be mixed") != std::string::npos);
		CHECK(msg.find("size_from 'rt'") != std::string::npos);
	}

	// ④ 拒绝：三轴部分 0（x/y/z 各一条，只钉一个轴会让另两种坏法溜过去）。
	for (const auto bad : {std::array<uint32_t, 3>{0u, 1u, 1u},
		                      std::array<uint32_t, 3>{1u, 0u, 1u},
		                      std::array<uint32_t, 3>{1u, 1u, 0u}}) {
		auto d = computeGraph();
		d.passes[1].compute.dispatch = RgComputeDispatch::explicitGroups;
		d.passes[1].compute.groups = bad;
		const auto msg = errOfBuild(d);
		CHECK_MESSAGE(msg.find("compute.groups must be all 0 or all >0") != std::string::npos,
			msg.c_str());
	}

	// ⑤ 拒绝（档位-字段不匹配）：声明 explicitGroups 却 groups 全 0（且 sizeFrom 已清空）。
	{
		auto d = computeGraph();
		d.passes[1].compute.dispatch = RgComputeDispatch::explicitGroups;
		d.passes[1].compute.sizeFrom.clear();
		const auto msg = errOfBuild(d);
		CHECK(msg.find("dispatch=explicitGroups requires compute.groups all >0")
			!= std::string::npos);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3.3：S4b-3a bodyOwned 档 —— 显式档位，sizeFrom 空 + groups 全 0，组数归节点体
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("compute bodyOwned 档：buffer-only 与图像输出均可编译、plan 透传档位；无输出/带 groups/带 sizeFrom/workgroup 0 被拒") {
	const std::string buf = "rtmpCompBodyBuf";
	registerBufferAttachment(buf, [] { return vk::DeviceSize{64}; });

	// ① 正例：显式 bodyOwned + 只写 buffer，sizeFrom 空、groups 全 0。
	// 同一形态在默认 imageExtent 档必须红（组 3⑧，判据退化阳性锚）；bodyOwned 是为 meshlet_cull 铺路。
	auto bodyBuf = computeGraph();
	bodyBuf.attachments.push_back(
		RgAttachmentDesc{.name = buf, .kind = RgAttachmentKind::buffer});
	bodyBuf.passes[1].compute.dispatch = RgComputeDispatch::bodyOwned;
	bodyBuf.passes[1].compute.sizeFrom.clear();
	bodyBuf.passes[1].outputs = {RgPassAttachment{.attachment = buf,
		.usage = RgUsage::storageWrite}};
	bodyBuf.passes[1].inputs.clear();  // 无图像读写 ⟹ 本 pass 不产生任何图像 barrier
	const auto gbuf = compileRenderGraph(bodyBuf);
	REQUIRE_MESSAGE(gbuf.has_value(), errOfBuild(bodyBuf).c_str());
	const auto* plan = passNamed(*gbuf, "rtgi");
	REQUIRE(plan != nullptr);
	// 🔴 档位显式透传（不加字段推断）：plan 的 computeDispatch 就是 bodyOwned。
	CHECK(plan->computeDispatch == RgComputeDispatch::bodyOwned);
	CHECK(plan->computeGroups == (std::array<uint32_t, 3>{0u, 0u, 0u}));
	CHECK(plan->computeSizeSource == kRgNoAttachment);
	CHECK(plan->barriers.empty());

	// ② 正例：显式 bodyOwned + 图像输出。图像 barrier 仍由图发（只换组数来源，不换布局链）。
	auto bodyImg = computeGraph();
	bodyImg.passes[1].compute.dispatch = RgComputeDispatch::bodyOwned;
	bodyImg.passes[1].compute.sizeFrom.clear();
	const auto gimg = compileRenderGraph(bodyImg);
	REQUIRE_MESSAGE(gimg.has_value(), errOfBuild(bodyImg).c_str());
	const auto* imgPlan = passNamed(*gimg, "rtgi");
	REQUIRE(imgPlan != nullptr);
	CHECK(imgPlan->computeDispatch == RgComputeDispatch::bodyOwned);
	CHECK(imgPlan->computeGroups == (std::array<uint32_t, 3>{0u, 0u, 0u}));
	CHECK(imgPlan->computeSizeSource == kRgNoAttachment);
	CHECK(barrierAt(*imgPlan, 2u) != nullptr);

	// ③ 拒绝（变异 M18 的靶子）：bodyOwned 至少要一条输出。
	{
		auto d = computeGraph();
		d.passes[1].compute.dispatch = RgComputeDispatch::bodyOwned;
		d.passes[1].compute.sizeFrom.clear();
		d.passes[1].outputs.clear();
		const auto msg = errOfBuild(d);
		CHECK(msg.find("is bodyOwned (no size_from and no groups) but has no output")
			!= std::string::npos);
	}

	// ④ 拒绝（档位-字段不匹配）：bodyOwned 带显式 groups。
	{
		auto d = computeGraph();
		d.passes[1].compute.dispatch = RgComputeDispatch::bodyOwned;
		d.passes[1].compute.sizeFrom.clear();
		d.passes[1].compute.groups = {1u, 2u, 3u};
		const auto msg = errOfBuild(d);
		CHECK(msg.find("dispatch=bodyOwned requires compute.groups all 0") != std::string::npos);
	}

	// ⑤ 拒绝（档位-字段不匹配）：bodyOwned 带 sizeFrom（图不该存 dispatch 尺寸来源）。
	{
		auto d = computeGraph();
		d.passes[1].compute.dispatch = RgComputeDispatch::bodyOwned;
		const auto msg = errOfBuild(d);
		CHECK(msg.find("dispatch=bodyOwned requires size_from empty") != std::string::npos);
	}

	// ⑥ 拒绝：bodyOwned 仍查 workgroup 三轴 ≥1（schema 一致性，bodyOwned 不消费但要合法）。
	{
		auto d = computeGraph({8u, 0u, 1u});
		d.passes[1].compute.dispatch = RgComputeDispatch::bodyOwned;
		d.passes[1].compute.sizeFrom.clear();
		const auto msg = errOfBuild(d);
		CHECK(msg.find("compute pass 'rtgi' workgroup axis 1 is 0") != std::string::npos);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3.5：history 附件 × compute（rtgi 时域链的 commit 形态）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("compute 读 history + compute 写 history 能编译；帧首读 barrier 提 AllCommands/MemoryWrite；只读不写仍被拒") {
	// 形态 = docs/rtgi_plan.md §3.3：当前缓冲 cur + 历史 hist + 帧末 commit pass
	//（compute 一次拷回）。hist 的"本帧第一手读"来自上一帧 ⟹ history 豁免读前置。
	RgGraphDesc d;
	d.attachments = {
		RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain},
		RgAttachmentDesc{.name = "hist", .kind = RgAttachmentKind::offscreen,
			.format = "rgba16_sfloat", .history = true},
		RgAttachmentDesc{.name = "cur", .kind = RgAttachmentKind::offscreen,
			.format = "rgba16_sfloat"},
	};
	d.passes = {
		RgPassDesc{.name = "trace", .kind = RgPassKind::compute, .state = "restir_init",
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u}, .sizeFrom = "cur"},
			.outputs = {RgPassAttachment{.attachment = "cur",
				.usage = RgUsage::storageImageWrite}},
			.inputs = {RgPassAttachment{.attachment = "hist",
				.usage = RgUsage::storageImageRead}}},
		RgPassDesc{.name = "commit", .kind = RgPassKind::compute, .state = "restir_init",
			.compute = RgComputeDesc{.workgroup = {8u, 8u, 1u}, .sizeFrom = "hist"},
			.outputs = {RgPassAttachment{.attachment = "hist",
				.usage = RgUsage::storageImageWrite}},
			.inputs = {RgPassAttachment{.attachment = "cur",
				.usage = RgUsage::storageImageRead}}},
		RgPassDesc{.name = "present", .kind = RgPassKind::drawLight, .state = "tonemap",
			.outputs = {RgPassAttachment{.attachment = "swapchain",
				.usage = RgUsage::colorWrite}},
			.inputs = {RgPassAttachment{.attachment = "cur",
				.usage = RgUsage::sampleRead}}},
	};
	const auto g = compileRenderGraph(d);
	REQUIRE_MESSAGE(g.has_value(), errOfBuild(d).c_str());

	// 帧首**读** history 附件的 barrier src 必须提 AllCommands/MemoryWrite（kFramesInFlight=2
	// 下帧 N 与 N-1 可重叠，TopOfPipe 不建立任何依赖）——这条提档此前只对 sampleRead/
	// transferRead 生效过；storageImageRead 同为读角色，必须同档（TAA 的论证逐字复用，
	// 见 RgAttachmentDesc::history）。
	const auto* trace = passNamed(*g, "trace");
	REQUIRE(trace != nullptr);
	const auto* histBarrier = barrierAt(*trace, 1);
	REQUIRE(histBarrier != nullptr);
	CHECK(histBarrier->srcStage == vk::PipelineStageFlagBits2::eAllCommands);
	CHECK(histBarrier->srcAccess == vk::AccessFlagBits2::eMemoryWrite);
	CHECK(histBarrier->newLayout == vk::ImageLayout::eGeneral);

	// 反向（"history 必须被写"仍红）：删掉 commit pass（hist 无人写）⟹ 编译期拒。
	auto readOnly = d;
	readOnly.passes.erase(readOnly.passes.begin() + 1);
	const auto msg = errOfBuild(readOnly);
	CHECK(msg.find("history attachment 'hist' is never written by any pass")
		!= std::string::npos);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：ComputeRegistry（fake body，无设备）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("ComputeRegistry：add/find/contains 成对；重名与 null body 拒收且消息点名") {
	ComputeRegistry registry;
	// 反向先行：空表上 find/contains 都答"没有"（恒 true 的判据在这里现形）。
	CHECK(registry.find("restir_init") == nullptr);
	CHECK_FALSE(registry.contains("restir_init"));

	auto* a = new FakeBody;
	registry.add(std::unique_ptr<ComputePassBody>(a), "restir_init");
	// 阳性锚点：登记 → 可查，且拿到的就是**那一个**（指针身份，不是"某个 body"）。
	CHECK(registry.find("restir_init") == a);
	CHECK(registry.contains("restir_init"));
	CHECK_FALSE(registry.contains("rtgi_never"));

	// 变异 M10 的靶子：重名 = 装配错，当场抛且消息点名（后注册者静默顶掉前者 = 图里有
	// pass、录的却是别人的活）。
	auto second = std::make_unique<FakeBody>();
	CHECK_THROWS_AS(registry.add(std::move(second), "restir_init"), std::invalid_argument);
	// 抛了之后前者所有权与登记**都不变**（add 的失败路径不产生半登记）。
	CHECK(registry.find("restir_init") == a);

	// null body = 装配错（登记一个"有名字没有身体"的条目 = 录制期 nullptr 解引用）。
	CHECK_THROWS_AS(registry.add(nullptr, "rtgi_null"), std::invalid_argument);
	CHECK_FALSE(registry.contains("rtgi_null"));
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4.5：ComputePassBody 的帧上下文注入 + ownsDispatch 契约（S4b-3a）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("ComputePassBody：setFrameContext 默认空不破坏旧 body、override 收到每次注入；ownsDispatch 正负例") {
	FrameDrawList list;
	FrameDrawList other;

	// 默认实现（旧节点体不覆盖）：接口可调用、不改动可观测状态、不触发 record。
	FakeBody plain;
	plain.setFrameContext(list);
	CHECK(plain.calls == 0);

	// override：注入的是**同一份**引用（不是拷贝/默认构造的另一张），且每次 record 前都注入。
	ContextAwareBody aware;
	CHECK(aware.seen == nullptr);
	CHECK(aware.contextCalls == 0);
	aware.setFrameContext(list);
	CHECK(aware.seen == &list);
	CHECK(aware.contextCalls == 1);
	aware.setFrameContext(other);
	CHECK(aware.seen == &other);
	CHECK(aware.contextCalls == 2);

	// ownsDispatch 契约（纯判据，构造期核对与执行器兜底共用 bodyOwnsDispatchFor）：
	// 旧体默认 false、bodyOwned 体必须 override true；负例（M21 靶子）钉住判据退化。
	RgPassPlan ownedPlan;
	ownedPlan.computeDispatch = RgComputeDispatch::bodyOwned;
	CHECK_FALSE(plain.ownsDispatch());
	CHECK(aware.ownsDispatch());
	CHECK_FALSE(bodyOwnsDispatchFor(ownedPlan, plain));
	CHECK(bodyOwnsDispatchFor(ownedPlan, aware));
	// 非 bodyOwned 档不要求 ownsDispatch（默认 false 仍合法，旧档/显式档零改动）。
	RgPassPlan legacyPlan;
	legacyPlan.computeDispatch = RgComputeDispatch::imageExtent;
	CHECK(bodyOwnsDispatchFor(legacyPlan, plain));
	RgPassPlan explicitPlan;
	explicitPlan.computeDispatch = RgComputeDispatch::explicitGroups;
	CHECK(bodyOwnsDispatchFor(explicitPlan, plain));
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 5：compute state 词表与 StateKit 词表**分表**（红线：不并表）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("kComputePassStates 独立于 kAllPassStates：compute 档的 state 都在 compute 词表、不在 StateKit 档") {
	// 正向：compute 档认 ReSTIR 生产段、à-trous/upsample 与去噪尾的 state。表从 1 枚长到
	// 今天的规模**不改变**分表判据，只证明这张表真的会长。
	CHECK(isComputePassState("restir_init"));
	CHECK(isComputePassState("restir_temporal"));
	CHECK(isComputePassState("rtgi_atrous0"));
	CHECK(isComputePassState("rtgi_atrous1"));
	CHECK(isComputePassState("rtgi_atrous2"));
	CHECK(isComputePassState("rtgi_upsample"));
	CHECK(isComputePassState("rtgi_denoise_pack"));
	// denoise 形状去噪尾（门 `rtgi.denoise_shape`）的三条 pass：三条**各自**登记，判据与 à-trous
	// 那三条同一条（「图里有 pass 而表里无条目」这条核对按名查，两条共用一个名就绕过它）。
	// `rtgi_denoise_temporal` 是第二刀新增的那条时域累积（本尾**唯一**有跨帧状态的一环）。
	CHECK(isComputePassState("rtgi_denoise_pack"));
	CHECK(isComputePassState("rtgi_denoise_temporal"));
	CHECK(isComputePassState("rtgi_denoise_unpack"));
	// 反向半边：图形档的名字不是 compute 档的（并表 = 让 draw pass 拿 compute state 蒙混）。
	CHECK_FALSE(isComputePassState("light"));
	CHECK_FALSE(isComputePassState("opaque"));
	CHECK_FALSE(isComputePassState(""));
	// 反向半边（防"拼接式登记"，与下面 `rtgi_atrous` 那条同一条）：`rtgi_denoise`（不带后缀）与
	// `rtgi_denoise_pack_unpack` 都**不是** state——把两条合成一个名就绕过了按名核对。
	CHECK_FALSE(isComputePassState("rtgi_denoise"));
	CHECK_FALSE(isComputePassState("rtgi_denoise_pack_unpack"));
	// 🔴 帧末那条 `rtgi_denoise_commit` 是 **blit** 档，**不进**本表（逐字同 `rtgi_commit` /
	// `restir_commit*`：blit 不查 compute 词表）。它回来时这里必须红一条。
	CHECK_FALSE(isComputePassState("rtgi_denoise_commit"));
	// 🔴 分表判据（变异 M11 的靶子）：两条 rtgi state **都不在** StateKit 绑定的 kAllPassStates 里
	// ——并进那张表会绑架 StateKit::stateNamesCoverAll 的 static_assert，逼着给 compute 造
	// 一堆无用的图形动态状态（pass_vocabulary 注释块的原话）。
	CHECK_FALSE(isKnownStateName("restir_init"));
	CHECK_FALSE(isMeshPassState("restir_init"));
	CHECK_FALSE(isFullscreenPassState("restir_init"));
	CHECK_FALSE(isKnownStateName("restir_temporal"));
	CHECK_FALSE(isMeshPassState("restir_temporal"));
	CHECK_FALSE(isFullscreenPassState("restir_temporal"));
	for (const std::string s : {"rtgi_atrous0", "rtgi_atrous1", "rtgi_atrous2", "rtgi_upsample",
		 "rtgi_denoise_pack", "rtgi_denoise_temporal", "rtgi_denoise_unpack"}) {
		CHECK_FALSE_MESSAGE(isKnownStateName(s), s.c_str());
		CHECK_FALSE_MESSAGE(isMeshPassState(s), s.c_str());
		CHECK_FALSE_MESSAGE(isFullscreenPassState(s), s.c_str());
	}
	// 反向半边（防"拼接式登记"）：`rtgi_atrous`（无轮次号）与 `rtgi_atrous01` 都**不是** state
	// ——三条 pass 的名字是三个具名常量拼不出来的形态，注册表按名核对才拦得住接错线。
	CHECK_FALSE(isComputePassState("rtgi_atrous"));
	CHECK_FALSE(isComputePassState("rtgi_atrous01"));
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 6：Lua 词表（债-122 的原始形态 = 枚举有值、配置词表没挂号）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("Lua：kind=compute + workgroup/size_from + storageImage 两档解析；未知 kind/usage 仍拒且消息带合法清单") {
	// 正向：compute pass 全字段写进配置，必须解析成功且逐字段落位。
	TempLua cfg("compute_pass",
		"return {\n"
		"  attachments = {\n"
		"    { name = \"swapchain\", kind = \"swapchain\" },\n"
		"    { name = \"rt\", kind = \"offscreen\", format = \"rgba16_sfloat\" },\n"
		"  },\n"
		"  passes = {\n"
		"    { name = \"present\", kind = \"drawLight\", state = \"tonemap\",\n"
		"      outputs = { { attachment = \"swapchain\", usage = \"colorWrite\" } } },\n"
		"    { name = \"trace\", kind = \"compute\", state = \"rtgi_trace\",\n"
		"      workgroup = { 16, 16, 1 }, size_from = \"rt\",\n"
		"      outputs = { { attachment = \"rt\", usage = \"storageImageWrite\" } },\n"
		"      inputs = { { attachment = \"swapchain\", usage = \"storageImageRead\" } } },\n"
		"  },\n"
		"}\n");
	const auto loaded = loadRenderGraphConfig(cfg.pathStr());
	const std::string loadErr = errOfConfig(loaded);
	if (!loaded.has_value())
		FAIL("loadRenderGraphConfig 失败：" << loadErr);
	REQUIRE(loaded->passes.size() == 2);
	const auto kind = loaded->passes[1].kind;
	CHECK(kind == RgPassKind::compute);
	CHECK(loaded->passes[1].compute.sizeFrom == "rt");
	CHECK(loaded->passes[1].compute.workgroup
		== (std::array<uint32_t, 3>{16u, 16u, 1u}));
	const auto writeUsage = loaded->passes[1].outputs[0].usage;
	const auto readUsage = loaded->passes[1].inputs[0].usage;
	CHECK(writeUsage == RgUsage::storageImageWrite);
	CHECK(readUsage == RgUsage::storageImageRead);

	// workgroup 缺省 = 8,8,1（可选字段的默认档；漏写 ≠ 0 —— 0 会被预检响亮拒）。
	TempLua defaults("compute_defaults",
		"return { attachments = { { name = \"swapchain\", kind = \"swapchain\" } },\n"
		"  passes = { { name = \"t\", kind = \"compute\", state = \"rtgi_trace\",\n"
		"    size_from = \"x\", outputs = {}, inputs = {} } } }\n");
	const auto dd = loadRenderGraphConfig(defaults.pathStr());
	REQUIRE_MESSAGE(dd.has_value(), errOfConfig(dd).c_str());
	CHECK(dd->passes[0].compute.workgroup == (std::array<uint32_t, 3>{8u, 8u, 1u}));

	// workgroup 负数 = 配置期拒（uint32 回绕成 42 亿 ⟹ dispatch 组数算成 1，输出图大半 texel
	// 从未被写 = 「看起来跑了、其实只写了角上一块」；precheck 只拒 0，拦不住回绕后的巨大值）。
	TempLua badWg("compute_badworkgroup",
		"return { attachments = { { name = \"swapchain\", kind = \"swapchain\" } },\n"
		"  passes = { { name = \"t\", kind = \"compute\", state = \"rtgi_trace\",\n"
		"    workgroup = { -8, 8, 1 }, size_from = \"x\", outputs = {}, inputs = {} } } }\n");
	const auto rw = loadRenderGraphConfig(badWg.pathStr());
	REQUIRE_FALSE(rw.has_value());
	CHECK(rw.error().message.find("workgroup axis 0") != std::string::npos);
	CHECK(rw.error().message.find("-8") != std::string::npos);

	// 反向（变异 M12 的对偶）：词表**不许**变成来者不拒；未知串被拒且消息带合法清单。
	TempLua badKind("compute_badkind",
		"return { attachments = { { name = \"swapchain\", kind = \"swapchain\" } },\n"
		"  passes = { { name = \"p\", kind = \"comput\" } } }\n");
	const auto rk = loadRenderGraphConfig(badKind.pathStr());
	REQUIRE_FALSE(rk.has_value());
	CHECK(rk.error().message.find("comput") != std::string::npos);      // 非法串在场
	CHECK(rk.error().message.find("drawLight / compute") != std::string::npos);  // 合法清单在场

	TempLua badUsage("compute_badusage",
		"return { attachments = { { name = \"swapchain\", kind = \"swapchain\" } },\n"
		"  passes = { { name = \"p\", kind = \"compute\", state = \"rtgi_trace\",\n"
		"    outputs = { { attachment = \"swapchain\", usage = \"storageImage\" } } } } }\n");
	const auto ru = loadRenderGraphConfig(badUsage.pathStr());
	REQUIRE_FALSE(ru.has_value());
	CHECK(ru.error().message.find("storageImage") != std::string::npos);
	CHECK(ru.error().message.find("storageImageRead") != std::string::npos);  // 清单指路
}

}  // namespace Knodax
