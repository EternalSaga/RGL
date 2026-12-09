module;
/**
 * test_render_graph —— 渲染图编译（批 12.2d）
 *
 * 被测 = rgl/render_graph.cppm（rlscene 成员）的**纯计算**部分：校验、布局链推导、
 * barrier 计划生成、present 转换派生、RT slot 分配、三个装饰函数。
 *
 * 它 import rlvk（要 `vk::Format` / `vk::ImageLayout` 等类型），但**不需要任何
 * VkDevice** —— compileRenderGraph 是纯数据变换。**编译期类型依赖 ≠ 运行期设备依赖**，
 * 故这些用例在 `just test`（无 GPU 子集）里跑。
 *
 * ## 为什么值得测
 *
 * 渲染图是「意图 → 执行」的唯一翻译层，一处推导错就是整场画面错，而症状（画面某处
 * 莫名不对）离真因极远。本文件覆盖两类：
 *   ① **校验规则**：每条编译期拒绝路径都配一条**同形态但不该触发**的反向用例。
 *      否则无法区分「这条 guard 没生效」与「这条 guard 坏了」——两者都表现为绿。
 *   ② **推导规则**：slot = 声明序、aspect 按 kind、frameStartDiscard 三档、
 *      usage→layout/stage/access 查表、帧末 present 转换、swapchainWaitStage 派生。
 *
 * ## 写这份测试时纠正的六处「我以为的行为」（都以源码为准改了）
 *
 * 列在这里是因为**它们本身就是有价值的契约信息**，而不是我个人的失误记录：
 *   1. `RgUsage` 没有 `shaderRead`，采样读叫 **`sampleRead`**。
 *   2. swapchain / depth 附件的 format **必须** 是 `"inherit"`（给具体格式是编译错误），
 *      词表格式只对 offscreen / depthOffscreen 开放。
 *   3. depthWrite 的目标布局是 **DepthStencilAttachmentOptimal**、stage 是
 *      **Early|Late 两段并集**（load 写在 Early、store 写与深度测试在 Late）——
 *      不是「跟 colorWrite 一样的 ColorAttachmentOptimal」，也不是只给 Early。
 *   4. `buildShadowBasePasses` **没有任何失败分支**（不校验 mapSize；债-129 S1c 起返回类型
 *      就是 `void`——原来那个恒真的 `bool` 会让 selfCheck 误以为自己在断一条真判据），
 *      且 extent 用**入参** mapSize、分块尺寸却用**常量** kShadowMapSize 推 —— 两者只在
 *      mapSize == kShadowMapSize 时自洽（见组 8，那条断言钉的就是这个耦合）。
 *   5. 全屏规则（恰一 colorWrite、无 depth 输出）按 **kind == drawLight** 判，不按
 *      state 名判。写 state="light" 但 kind=drawMesh 的 pass 走的是普通 draw pass 规则。
 *   6. 高亮装饰不只是插图：它还会**就地改写**被借 depth 的那个输出的 storeOp
 *      （dontCare → store）。改的是入参，故「装饰不该改图」这种直觉是错的。
 */
#include <doctest/doctest.h>
#include <cstdio>            // 阳性锚点的格式名打印（doctest 把 std::string 当容器打印成字节表）
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import rlstd 带进来
                             // （clang 需要本 TU 的 GMF 里有一个真 STL 头才声明它）

export module test_render_graph;

import rlstd;
import rlvk;
import render_graph;
import vkerror;  // Error（compileRenderGraph 的 expected 失败侧）
import scene_data;  // kActiveShadowCascades（render_graph 内部用它，但不 re-export）
import pass_vocabulary;  // kAllPassStates / kMeshPassStates / kFullscreenPassStates / kAllDrawSources
import frame_draw_list;  // FrameDrawList / segmentSpan（段名词表的映射侧）
// P2-a（长程计划 §7 T5）：velocity 的旧装饰器已删，本文件的 velocity/次序用例改喂 plan/ops
// 与目录入口，所以需要特性层那几个模块（此前只有 test_render_graph_feature_compiler 引它们）。
import render_graph_features;          // RgRefusal / builtinFeatureCatalog / builtinIntent / resolve
import render_graph_feature_compiler;  // featurePlanFunction / applyFeaturePlan / adoptFeature
import runtime_config;                 // RuntimeConfig（adopt 夹具的输入）
import shadow_config;                  // ShadowConfig（同上）

namespace RGL {
namespace {

// ── 最小合法图（单 opaque pass 直渲骨架）──────────────────────────────────
// swapchain 颜色附件 + depth + 一个 opaque drawMesh pass 清 depth 并写 color。
// 注意 format：swapchain / depth 都必须是 "inherit"（词表格式只开放给图属 RT）。

RgAttachmentDesc swapchainAtt() {
    return RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain};
}

RgAttachmentDesc depthAtt() {
    return RgAttachmentDesc{.name = "depth", .kind = RgAttachmentKind::depth};
}

RgAttachmentDesc offscreenAtt(std::string name, std::string format = "r8_unorm") {
    return RgAttachmentDesc{
        .name = std::move(name), .kind = RgAttachmentKind::offscreen, .format = std::move(format)};
}

RgPassAttachment colorOut(std::string name, RgLoadOp load = RgLoadOp::clear) {
    return RgPassAttachment{
        .attachment = std::move(name), .usage = RgUsage::colorWrite, .loadOp = load};
}

RgPassAttachment depthOut(std::string name, RgLoadOp load = RgLoadOp::clear,
    RgStoreOp store = RgStoreOp::store) {
    return RgPassAttachment{.attachment = std::move(name), .usage = RgUsage::depthWrite,
        .loadOp = load, .storeOp = store};
}

RgPassAttachment sampleIn(std::string name) {
    return RgPassAttachment{.attachment = std::move(name), .usage = RgUsage::sampleRead};
}

RgGraphDesc minimalGraph() {
    RgGraphDesc d;
    d.attachments = {swapchainAtt(), depthAtt()};
    d.passes = {RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
        .drawSource = "opaque", .outputs = {colorOut("swapchain"), depthOut("depth")}}};
    return d;
}

/** slot 反查（测试侧自建，不依赖被测代码的查找函数——否则查找函数坏了就一起瞎）。 */
RgAttachmentSlot slotOf(const CompiledRenderGraph& g, const std::string& name) {
    for (RgAttachmentSlot i = 0; i < g.attachments.size(); ++i)
        if (g.attachments[i].name == name)
            return i;
    return kRgNoAttachment;
}

/** 取某 pass 里针对某附件的 barrier（找不到即失败）。 */
const RgBarrierPlan* barrierFor(const RgPassPlan& p, RgAttachmentSlot slot) {
    for (const auto& b : p.barriers)
        if (b.attachment == slot)
            return &b;
    return nullptr;
}

std::string errOf(const std::expected<CompiledRenderGraph, Error>& g) {
    return g.has_value() ? "<编译竟然通过了>" : g.error().message;
}

/**
 * 按特性 id 走 plan/ops 落图（= 旧 `decorateXxx` 的行为面，但拒绝是有码的结构化结果）。
 *
 * 🔴 为什么这条帮助函数住在文件**开头**那组通用夹具里（P2-c 第二半 / §7 T7b1 搬的）：它只吃
 * `featurePlanFunction` + `applyFeaturePlan`（模块级，文件头已 import），不像 `adoptForTest`
 * 那样要等中段的 adopt 环境（`AdoptEnv` / `adoptEnvFor`）才建得起来。taa 那几组用例住在
 * 「组 9：跨帧历史附件」里（比那份环境早），旧入口删掉后它们也要能吃到 plan/ops 入口，
 * 所以搬这一条、**不搬** `adoptForTest`（那条留在原处，段头的两条入口分工不变）。
 */
RgRefusal applyPlanned(RgGraphDesc& desc, std::string_view feature) {
	const auto fn = featurePlanFunction(feature);
	REQUIRE(fn != nullptr);
	return applyFeaturePlan(desc, fn(desc, RgPlanInput{}));
}

/**
 * 整图**形状指纹**：附件名 + 每条 pass 的名字 / 每条输出的「附件+storeOp」/ 每条输入的附件名。
 * 拒绝侧「不许改图」的判据用它，而不是只数 `attachments.size()` / `passes.size()`——那两格挡不住
 * 「附件加在最后而 light 已经多了一条输入」这类半成品装饰，而拒绝路径本应**整条**不生效。
 * 带 storeOp 是因为前驱 depth 补丁改的就是这一格。
 */
std::string graphShape(const RgGraphDesc& d) {
	std::string text;
	for (const auto& att : d.attachments)
		text += "A:" + att.name + ";";
	for (const auto& pass : d.passes) {
		text += "P:" + pass.name;
		for (const auto& out : pass.outputs)
			text += "/out=" + out.attachment + "/" + std::to_string(
				static_cast<uint8_t>(out.storeOp));
		for (const auto& in : pass.inputs)
			text += "/in=" + in.attachment;
		text += ";";
	}
	return text;
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：最小图能编译，且派生产物符合契约
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("最小图编译成功：slot = 声明序、aspect 按 kind 推、帧末 present 转换存在") {
    const auto g = compileRenderGraph(minimalGraph());
    REQUIRE(g.has_value());
    const CompiledRenderGraph& c = *g;

    // ① slot = 声明序（产物 attachments 向量下标即 slot；执行器按 slot 索引资源）
    REQUIRE(c.attachments.size() == 2);
    CHECK(c.attachments[0].name == "swapchain");
    CHECK(c.attachments[1].name == "depth");
    CHECK(slotOf(c, "swapchain") == 0);
    CHECK(slotOf(c, "depth") == 1);
    CHECK(slotOf(c, "nosuch") == kRgNoAttachment);

    // ② aspect 按 kind 推：color 类 → eColor，depth/depthOffscreen → eDepth。
    //   推错 = barrier 打在错误的 image view aspect 上 → 要么 VVL 报错要么静默失效。
    CHECK(c.attachments[0].aspect == vk::ImageAspectFlagBits::eColor);
    CHECK(c.attachments[1].aspect == vk::ImageAspectFlagBits::eDepth);

    // ③ 帧首写档：swapchain / depth = 丢弃（true）；offscreen = false（跨帧追踪）。
    //   决定帧首 barrier 的 oldLayout 是 eUndefined 还是追踪值 —— 错就是首帧脏内容。
    CHECK(c.attachments[0].frameStartDiscard == true);
    CHECK(c.attachments[1].frameStartDiscard == true);

    // ④ 帧末 present 转换：swapchain 被写过 ⟹ 必须有 → PresentSrcKHR
    REQUIRE(c.presentTransition.has_value());
    CHECK(c.presentTransition->attachment == 0);
    CHECK(c.presentTransition->newLayout == vk::ImageLayout::ePresentSrcKHR);

    // ⑤ swapchainWaitStage：单段直渲 = ColorAttachmentOutput（offscreen 变体 = Transfer，
    //   见组 6）。派生太早 = submit 时读到未就绪的 swapchain 图像（偶发花屏/撕裂）。
    CHECK(c.swapchainWaitStage == vk::PipelineStageFlagBits2::eColorAttachmentOutput);

    // ⑥ 无 warning：两个附件都被用了
    CHECK(c.warnings.empty());
}

TEST_CASE("pass 计划：colors 只收 colorWrite 且顺序 = 声明序，depth 至多一个") {
    const auto g = compileRenderGraph(minimalGraph());
    REQUIRE(g.has_value());
    REQUIRE(g->passes.size() == 1);
    const RgPassPlan& p = g->passes[0];
    CHECK(p.name == "opaque");
    CHECK(p.kind == RgPassKind::drawMesh);
    CHECK(p.state == "opaque");
    CHECK(p.drawSource == "opaque");
    // colors 顺序 = color index，执行器按它绑 RT；把 depthWrite 混进来会整体错位
    REQUIRE(p.colors.size() == 1);
    CHECK(p.colors[0].slot == 0);
    REQUIRE(p.depth.has_value());
    CHECK(p.depth->slot == 1);
    // blit 两端只对 blit pass 有值
    CHECK_FALSE(p.blitSource.has_value());
    CHECK_FALSE(p.blitTarget.has_value());
}

TEST_CASE("usage → {layout, stage} 查表：colorWrite 与 depthWrite 的布局**不同**") {
    const auto g = compileRenderGraph(minimalGraph());
    REQUIRE(g.has_value());
    REQUIRE(g->passes.size() == 1);
    const RgPassPlan& p = g->passes[0];

    // 首帧两个附件都是「本帧首次使用」⟹ src = TopOfPipe / eNone（没有可依赖的上一次），
    // oldLayoutDiscard = 该附件的 frameStartDiscard（这里都是 true）。
    REQUIRE(p.barriers.size() == 2);
    for (const auto& b : p.barriers) {
        INFO("barrier slot=" << b.attachment);
        CHECK(b.oldLayoutDiscard == true);
        CHECK(b.srcStage == vk::PipelineStageFlagBits2::eTopOfPipe);
        CHECK(b.srcAccess == vk::AccessFlagBits2::eNone);
    }
    // 关键：**newLayout 按 usage 分流**。若把两者都写成 ColorAttachmentOptimal，
    // 深度附件的 view 布局就与后续 depth test 期望的布局不符（VVL 报 + 深度可能失效）。
    const auto* cb = barrierFor(p, slotOf(*g, "swapchain"));
    const auto* db = barrierFor(p, slotOf(*g, "depth"));
    REQUIRE(cb != nullptr);
    REQUIRE(db != nullptr);
    CHECK(cb->newLayout == vk::ImageLayout::eColorAttachmentOptimal);
    CHECK(cb->dstStage == vk::PipelineStageFlagBits2::eColorAttachmentOutput);
    CHECK(db->newLayout == vk::ImageLayout::eDepthStencilAttachmentOptimal);
    // 深度附件的 stage 必须**同时**含 Early 与 Late 两段（spec synchronization-pipeline-stages：
    // 深度/模板格式附件的 **load** 操作归 EARLY_FRAGMENT_TESTS、**store** 操作与晚期深度
    // 测试归 LATE_FRAGMENT_TESTS）。本表同时喂 barrier 的 src 与 dst，只写 Early 的实测后果
    // = VVL syncval 报 5 条 "WRITE_AFTER_WRITE hazard ... previously written at the end of
    // the render pass instance by the attachment storeOp"（阴影图 DSAO→SRO 那条）。
    CHECK(db->dstStage == (vk::PipelineStageFlagBits2::eEarlyFragmentTests
                              | vk::PipelineStageFlagBits2::eLateFragmentTests));
}

TEST_CASE("第二次使用同一附件的 barrier：oldLayoutDiscard 转 false 且 src = 上一次 usage") {
    RgGraphDesc d;
    d.attachments = {swapchainAtt(),
        offscreenAtt("tmp", "rgba16_sfloat"), offscreenAtt("out", "rgba16_sfloat")};
    d.passes = {
        RgPassDesc{.name = "p1", .kind = RgPassKind::drawMesh, .state = "opaque",
            .drawSource = "opaque", .outputs = {colorOut("tmp")}},
        RgPassDesc{.name = "p2", .kind = RgPassKind::drawLight, .state = "tonemap",
            .outputs = {colorOut("out")}, .inputs = {sampleIn("tmp")}},
        // 让 swapchain 也被写一次，否则「swapchain never written」会先拒掉整张图
        RgPassDesc{.name = "p3", .kind = RgPassKind::drawMesh, .state = "present",
            .drawSource = "opaque", .outputs = {colorOut("swapchain", RgLoadOp::load)}},
    };
    const auto g = compileRenderGraph(d);
    INFO(errOf(g));
    REQUIRE(g.has_value());
    // p1 首写 tmp：offscreen 的 frameStartDiscard = false，但「本帧首次使用」走
    // 的是**该附件的** frameStartDiscard（offscreen = false → 追踪跨帧布局）
    const auto* b1 = barrierFor(g->passes[0], slotOf(*g, "tmp"));
    REQUIRE(b1 != nullptr);
    CHECK(b1->oldLayoutDiscard == false);
    // p2 采样 tmp：src 必须是上一次的 usage（ColorAttachmentOutput / color 写），
    // 这条 barrier 是**真正的同步边**，丢了就是读到未写完的内容（data race）。
    const auto* b2 = barrierFor(g->passes[1], slotOf(*g, "tmp"));
    REQUIRE(b2 != nullptr);
    CHECK(b2->oldLayoutDiscard == false);
    CHECK(b2->srcStage == vk::PipelineStageFlagBits2::eColorAttachmentOutput);
    CHECK(b2->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
}

TEST_CASE("depthWrite → sampleRead 的 barrier：src 必须覆盖 Late fragment tests（syncval 实测）") {
    // 实机 VVL 同步验证（VK_LAYER_VALIDATE_SYNC=1，2026-10-09）抓出的洞：deferred 图里阴影图
    // 由 shadow pass 以 storeOp=store 收尾，随后光照 pass 以 sampleRead 读它 ⟹ 图发一条
    // DSAO→SRO 布局转换。**布局转换本身是一次写**，其 src 侧必须覆盖"上一次写发生的阶段"，
    // 而深度格式附件的 storeOp 写在 LATE_FRAGMENT_TESTS（spec synchronization-pipeline-stages：
    // EARLY = 早期深度测试 + 该格式附件的 load 操作，LATE = 晚期深度测试 + 该格式附件的 store
    // 操作）。只给 EARLY 时 VVL 每帧报一条 WRITE_AFTER_WRITE（阴影图 5 条/轮冒烟）。
    // 变异红线：usageInfo(depthWrite).stage 退回只含 eEarlyFragmentTests → 本用例红。
    RgGraphDesc d;
    d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("rt", "rgba16_sfloat")};
    d.passes = {
        RgPassDesc{.name = "shadow", .kind = RgPassKind::drawMesh, .state = "shadow",
            .drawSource = "shadow", .outputs = {depthOut("depth")}},
        RgPassDesc{.name = "light", .kind = RgPassKind::drawLight, .state = "tonemap",
            .outputs = {colorOut("rt")}, .inputs = {sampleIn("depth")}},
        RgPassDesc{.name = "present", .kind = RgPassKind::drawLight, .state = "tonemap",
            .outputs = {colorOut("swapchain", RgLoadOp::load)}},
    };
    const auto g = compileRenderGraph(d);
    INFO(errOf(g));
    REQUIRE(g.has_value());
    const auto* b = barrierFor(g->passes[1], slotOf(*g, "depth"));
    REQUIRE(b != nullptr);
    CHECK(b->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
    // 期望值出处 = spec 的阶段归属，不是 usageInfo 查表本身（抄表 = 表怎么改都绿）。
    CHECK((b->srcStage & vk::PipelineStageFlagBits2::eLateFragmentTests)
        == vk::PipelineStageFlagBits2::eLateFragmentTests);
    CHECK((b->srcStage & vk::PipelineStageFlagBits2::eEarlyFragmentTests)
        == vk::PipelineStageFlagBits2::eEarlyFragmentTests);  // load/clear 写在 Early
    CHECK((b->srcAccess & vk::AccessFlagBits2::eDepthStencilAttachmentWrite)
        == vk::AccessFlagBits2::eDepthStencilAttachmentWrite);
}

TEST_CASE("跨布局读→读必须发 barrier（TAA taa_out 首例）；同布局读→读保持不发") {
    // 实机 VVL 抓出的洞（2026-10-03）：旧 planBarrier 对「读→读」整体跳过，但
    // sampleRead(SRO) → transferRead(TsrcOptimal) 两次读的**目标布局不同**，跳过 =
    // 执行器按追踪布局 SRO 记 vkCmdBlitImage → layout mismatch（TAA 的 taa_out→
    // taa_commit 是本图形态首例）。反向对照：同布局读→读（sampleRead→sampleRead）
    // 依旧不发（identity barrier 无意义，且旧行为逐位不变）。
    RgGraphDesc d;
    d.attachments = {swapchainAtt(), offscreenAtt("tmp", "rgba16_sfloat"),
        offscreenAtt("p3_rt", "rgba16_sfloat")};
    d.passes = {
        RgPassDesc{.name = "p1", .kind = RgPassKind::drawMesh, .state = "opaque",
            .drawSource = "opaque", .outputs = {colorOut("tmp")}},
        RgPassDesc{.name = "p2", .kind = RgPassKind::drawLight, .state = "tonemap",
            .outputs = {colorOut("swapchain", RgLoadOp::load)}, .inputs = {sampleIn("tmp")}},
        RgPassDesc{.name = "p3", .kind = RgPassKind::drawLight, .state = "tonemap",
            .outputs = {colorOut("p3_rt", RgLoadOp::clear)}, .inputs = {sampleIn("tmp")}},
        RgPassDesc{.name = "commit", .kind = RgPassKind::blit,
            .outputs = {RgPassAttachment{.attachment = "swapchain",
                .usage = RgUsage::transferWrite}},
            .inputs = {RgPassAttachment{.attachment = "tmp",
                .usage = RgUsage::transferRead}}},
    };
    const auto g = compileRenderGraph(d);
    INFO(errOf(g));
    REQUIRE(g.has_value());
    // p3（tmp 的第二次 sampleRead）：同布局 → **无** barrier
    CHECK(barrierFor(g->passes[2], slotOf(*g, "tmp")) == nullptr);
    // commit（transferRead）：跨布局 → **必须**有一条，src = 上次 sampleRead 的读侧
    const auto* bb = barrierFor(g->passes[3], slotOf(*g, "tmp"));
    REQUIRE(bb != nullptr);  // 变异红线：planBarrier 退回「读→读整体跳过」→ 本条红
    CHECK(bb->newLayout == vk::ImageLayout::eTransferSrcOptimal);
    // 期望值 = AllGraphics | ComputeShader（compute pass 档第一刀起 sampleRead 的 stage
    // 改宽：VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT **不含** compute 阶段，而 compute pass 以
    // sampleRead 采样 image 是内建形态（rtgi_trace 读 G-buffer/depth），dst 侧漏 compute =
    // 静默漏同步（论证全文 → render_graph_usage.cppm::usageInfo 头注释的 🔴 段）。本断言的
    // src 侧继承上次 usage 的 stage，随查表同步变宽；改窄回 AllGraphics 单档必红。
    CHECK(bb->srcStage
        == (vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader));
    CHECK(bb->oldLayoutDiscard == false);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：格式词表
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("G-buffer 5 通道格式名全部可解析（少一个就静默走 inherit fallback）") {
    // 词表是 lua 侧 format 字符串 → vk::Format 的唯一映射点。少一个通道 = 那个通道
    // 静默拿 swapchain 格式 → G-buffer 的位深/通道数全错，而编译不报错。
    for (const auto& att : kGBufferAttachments) {
        INFO("attachment = " << att.name << " format = " << att.format);
        CHECK(isKnownRgFormat(std::string{att.format}));
        CHECK(resolveRgFormat(std::string{att.format}, vk::Format::eUndefined) !=
            vk::Format::eUndefined);
    }
    REQUIRE(kGBufferAttachments.size() == 5);
}

TEST_CASE("resolveRgFormat 的 fallback **只服务 \"inherit\"**；未知名返回 eUndefined") {
    // 契约（我原先以为 fallback 是通用兜底，实测不是）：
    //   "inherit" → 返回调用方给的 fallback（= swapchain 格式，由调用点决定）
    //   词表具名   → 返回映射的 vk::Format（先颜色词表 14 项，再深度词表）
    //   其他      → **eUndefined**，调用方须自己先用 isKnownRgFormat 把关
    // 把未知当 inherit 会把配置里的拼写错误静默变成 swapchain 格式（编译不报错、
    // 画面通道数/位深不对），所以「返回 eUndefined」是对的方向。
    CHECK(resolveRgFormat("inherit", vk::Format::eB8G8R8A8Srgb) == vk::Format::eB8G8R8A8Srgb);
    CHECK(resolveRgFormat("inherit", vk::Format::eR8G8B8A8Unorm) == vk::Format::eR8G8B8A8Unorm);
    CHECK(resolveRgFormat("no_such_format", vk::Format::eB8G8R8A8Srgb) == vk::Format::eUndefined);
    CHECK(resolveRgFormat("", vk::Format::eR8G8B8A8Unorm) == vk::Format::eUndefined);
    // 合法名不吃 fallback
    CHECK(resolveRgFormat("r32_uint", vk::Format::eUndefined) == vk::Format::eR32Uint);
    CHECK(resolveRgFormat("rgba16_sfloat", vk::Format::eUndefined) ==
        vk::Format::eR16G16B16A16Sfloat);
    // 深度词表也走同一个入口（先颜色后深度）
    CHECK(resolveRgFormat("d32_sfloat", vk::Format::eUndefined) != vk::Format::eUndefined);
}

TEST_CASE("深度词表与颜色词表互不越界（串了 = 深度附件拿到 color aspect 的 view）") {
    CHECK(isKnownDepthRgFormat("d32_sfloat"));
    CHECK(isKnownDepthRgFormat("d16_unorm"));
    CHECK_FALSE(isKnownDepthRgFormat("b8g8r8a8_unorm"));
    CHECK_FALSE(isKnownDepthRgFormat("r8_unorm"));
    CHECK_FALSE(isKnownDepthRgFormat("no_such_format"));
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：附件声明校验（每条拒绝 + 配对反向用例）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("校验：swapchain 给具体格式 → 拒绝；反向：inherit 通过") {
    RgGraphDesc d = minimalGraph();
    d.attachments[0].format = "b8g8r8a8_unorm";
    const auto g = compileRenderGraph(d);
    REQUIRE_FALSE(g.has_value());
    INFO("error = " << g.error().message);
    CHECK(g.error().message.find("inherit") != std::string::npos);

    // 反向用例：inherit 必须通过（上一轮的我以为可以填具体格式 —— 正是这条把它拦下的）
    CHECK(compileRenderGraph(minimalGraph()).has_value());
}

TEST_CASE("校验：offscreen 用未知格式 → 拒绝；反向：词表内格式通过") {
    RgGraphDesc d = minimalGraph();
    d.attachments.push_back(offscreenAtt("tmp", "no_such_format"));
    d.passes[0].outputs.push_back(colorOut("tmp"));
    const auto g = compileRenderGraph(d);
    REQUIRE_FALSE(g.has_value());
    INFO("error = " << g.error().message);
    CHECK(g.error().message.find("unknown format") != std::string::npos);

    RgGraphDesc e = minimalGraph();
    e.attachments.push_back(offscreenAtt("tmp", "r8_unorm"));
    e.passes[0].outputs.push_back(colorOut("tmp"));
    INFO(errOf(compileRenderGraph(e)));
    CHECK(compileRenderGraph(e).has_value());
}

TEST_CASE("校验：depthOffscreen 用颜色格式 → 拒绝；反向：d32_sfloat 通过") {
    // 图形态注意：一个 drawMesh pass **最多一个 depthWrite**（引擎规则，实测踩过）。
    // 所以被测的深度附件必须独占一个 pass，不能与骨架图的 depth 并列。
    auto buildWith = [](std::string format) {
        RgGraphDesc d;
        d.attachments = {swapchainAtt(), RgAttachmentDesc{
            .name = "shadowy", .kind = RgAttachmentKind::depthOffscreen,
            .format = std::move(format)}};
        d.passes = {RgPassDesc{.name = "shadow", .kind = RgPassKind::drawMesh,
                         .state = "shadow", .drawSource = "shadow",
                         .outputs = {depthOut("shadowy")}},
            RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
                .drawSource = "opaque", .outputs = {colorOut("swapchain", RgLoadOp::load)}}};
        return d;
    };
    const auto g = compileRenderGraph(buildWith("r8_unorm"));
    REQUIRE_FALSE(g.has_value());
    INFO("error = " << g.error().message);
    CHECK(g.error().message.find("depth format") != std::string::npos);

    INFO(errOf(compileRenderGraph(buildWith("d32_sfloat"))));
    CHECK(compileRenderGraph(buildWith("d32_sfloat")).has_value());
}

TEST_CASE("校验：同一 pass 两个 depthWrite → 拒绝（本测试自己就先踩过这条）") {
    RgGraphDesc d = minimalGraph();
    d.attachments.push_back(RgAttachmentDesc{
        .name = "depth2", .kind = RgAttachmentKind::depthOffscreen, .format = "d32_sfloat"});
    d.passes[0].outputs.push_back(depthOut("depth2"));  // 与 depth 并列 = 两个 depthWrite
    const auto g = compileRenderGraph(d);
    REQUIRE_FALSE(g.has_value());
    INFO("error = " << g.error().message);
    CHECK(g.error().message.find("depthWrite outputs (max 1)") != std::string::npos);
}

TEST_CASE("校验：空名 / 重名附件 → 拒绝；反向：改个名就通过") {
    RgGraphDesc a = minimalGraph();
    a.attachments[0].name = "";
    const auto ga = compileRenderGraph(a);
    REQUIRE_FALSE(ga.has_value());
    CHECK(ga.error().message.find("empty name") != std::string::npos);

    RgGraphDesc b = minimalGraph();
    b.attachments.push_back(swapchainAtt());  // 与 [0] 同名
    const auto gb = compileRenderGraph(b);
    REQUIRE_FALSE(gb.has_value());
    CHECK(gb.error().message.find("duplicate attachment name") != std::string::npos);

    RgGraphDesc c = minimalGraph();
    c.attachments[0].name = "SwapChain";  // 大小写敏感：这是**另一个**名字，不重名
    c.passes[0].outputs[0].attachment = "SwapChain";
    INFO(errOf(compileRenderGraph(c)));
    CHECK(compileRenderGraph(c).has_value());
}

TEST_CASE("校验：swapchain / depth 不得声明独立 extent（必须跟随窗口）") {
    RgGraphDesc d = minimalGraph();
    d.attachments[0].extent = {512, 512};
    const auto g = compileRenderGraph(d);
    REQUIRE_FALSE(g.has_value());
    INFO("error = " << g.error().message);
    CHECK(g.error().message.find("extent") != std::string::npos);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：pass 校验（三种 kind 各自的规则）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("校验：引用未声明的附件名 → 拒绝，且错误信息带 pass 名与附件名（可定位）") {
    RgGraphDesc d = minimalGraph();
    d.passes[0].outputs[0].attachment = "not_declared";
    const auto g = compileRenderGraph(d);
    REQUIRE_FALSE(g.has_value());
    const std::string& msg = g.error().message;
    INFO("error = " << msg);
    // 错误信息必须**能定位**：含 pass 名 + 附件名，否则 30 个 pass 的图里无从查起
    CHECK(msg.find("opaque") != std::string::npos);
    CHECK(msg.find("not_declared") != std::string::npos);
}

TEST_CASE("校验：同 pass 内一个附件被引用两次 → 拒绝") {
    RgGraphDesc d = minimalGraph();
    d.passes[0].outputs.push_back(colorOut("swapchain"));
    const auto g = compileRenderGraph(d);
    REQUIRE_FALSE(g.has_value());
    INFO("error = " << g.error().message);
    CHECK(g.error().message.find("more than once") != std::string::npos);
}

TEST_CASE("校验：读先于写 → 拒绝；反向：先写后读（跨 pass）通过") {
    // 注意（我原先的图错在这）：在**已经写 depth 的那个 pass** 里再读 depth，触发的
    // 是「同 pass 一个附件引用两次（read/write feedback）」，不是「读先于写」。
    // 要命中前置规则，读者必须是**另一个** pass，且目标附件整帧没被写过。
    RgGraphDesc d;
    d.attachments = {swapchainAtt(), offscreenAtt("never_written")};
    d.passes = {RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
        .drawSource = "opaque", .outputs = {colorOut("swapchain")}},
        RgPassDesc{.name = "reader", .kind = RgPassKind::drawMesh, .state = "post",
            .drawSource = "opaque", .outputs = {colorOut("swapchain", RgLoadOp::load)},
            .inputs = {sampleIn("never_written")}}};
    const auto g = compileRenderGraph(d);
    REQUIRE_FALSE(g.has_value());
    INFO("error = " << g.error().message);
    CHECK(g.error().message.find("before any write") != std::string::npos);

    // 反向用例：p1 写 tmp、p2 读 tmp ⟹ 合法。少了这条，「读前置」guard 被写成
    // 无条件拒绝也能过上面那条（那等于把图表达能力砍掉）。
    RgGraphDesc e;
    e.attachments = {swapchainAtt(), offscreenAtt("tmp")};
    e.passes = {RgPassDesc{.name = "w", .kind = RgPassKind::drawMesh, .state = "opaque",
                     .drawSource = "opaque", .outputs = {colorOut("swapchain"), colorOut("tmp")}},
        RgPassDesc{.name = "r", .kind = RgPassKind::drawMesh, .state = "post",
            .drawSource = "opaque", .outputs = {colorOut("swapchain", RgLoadOp::load)},
            .inputs = {sampleIn("tmp")}}};
    INFO(errOf(compileRenderGraph(e)));
    CHECK(compileRenderGraph(e).has_value());
}

TEST_CASE("校验：后续还要用的附件被 DontCare 存 → 拒绝；反向：无人用则合法") {
    auto build = [](RgStoreOp storeOp) {
        RgGraphDesc d;
        d.attachments = {swapchainAtt(), offscreenAtt("tmp")};
        d.passes = {RgPassDesc{.name = "w", .kind = RgPassKind::drawMesh, .state = "opaque",
                         .drawSource = "opaque",
                         .outputs = {colorOut("swapchain"),
                             RgPassAttachment{.attachment = "tmp", .usage = RgUsage::colorWrite,
                                 .storeOp = storeOp}}},
            RgPassDesc{.name = "r", .kind = RgPassKind::drawMesh, .state = "post",
                .drawSource = "opaque", .outputs = {colorOut("swapchain", RgLoadOp::load)},
                .inputs = {sampleIn("tmp")}}};
        return d;
    };
    const auto bad = compileRenderGraph(build(RgStoreOp::dontCare));
    REQUIRE_FALSE(bad.has_value());
    INFO("error = " << bad.error().message);
    CHECK(bad.error().message.find("DontCare") != std::string::npos);

    // 反向用例：同是 DontCare，但**没有**后续读者 ⟹ 必须通过。否则 offscreen 附件
    // 永远无法用 DontCare，而 dontCare 是省带宽的主要手段。
    RgGraphDesc ok;
    ok.attachments = {swapchainAtt(), offscreenAtt("tmp")};
    ok.passes = {RgPassDesc{.name = "w", .kind = RgPassKind::drawMesh, .state = "opaque",
        .drawSource = "opaque",
        .outputs = {colorOut("swapchain"),
            RgPassAttachment{.attachment = "tmp", .usage = RgUsage::colorWrite,
                .storeOp = RgStoreOp::dontCare}}}};
    INFO(errOf(compileRenderGraph(ok)));
    CHECK(compileRenderGraph(ok).has_value());
}

TEST_CASE("校验：swapchain 从未被写 → 拒绝（nothing to present）") {
    RgGraphDesc d;
    d.attachments = {swapchainAtt(), depthAtt()};
    d.passes = {RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
        .drawSource = "opaque", .outputs = {depthOut("depth")}}};  // 只写 depth
    const auto g = compileRenderGraph(d);
    REQUIRE_FALSE(g.has_value());
    INFO("error = " << g.error().message);
    CHECK(g.error().message.find("never written") != std::string::npos);
}

TEST_CASE("校验 drawMesh：空 state / 空 drawSource / 无写输出 / 两个 depthWrite") {
    // 四条都是 drawMesh 的形态规则，逐条给**独立**的破坏方式与独立断言，
    // 这样回归时能一眼看出是哪条规则松了。
    {  // 空 state
        RgGraphDesc d = minimalGraph();
        d.passes[0].state = "";
        const auto g = compileRenderGraph(d);
        REQUIRE_FALSE(g.has_value());
        CHECK(g.error().message.find("non-empty state") != std::string::npos);
    }
    {  // 空 drawSource
        RgGraphDesc d = minimalGraph();
        d.passes[0].drawSource = "";
        const auto g = compileRenderGraph(d);
        REQUIRE_FALSE(g.has_value());
        CHECK(g.error().message.find("non-empty state") != std::string::npos);
    }
    {  // 无写输出（只读不写）
        RgGraphDesc d = minimalGraph();
        d.attachments.push_back(offscreenAtt("src", "rgba16_sfloat"));
        d.passes.push_back(RgPassDesc{.name = "reader", .kind = RgPassKind::drawMesh,
            .state = "post", .drawSource = "opaque", .inputs = {sampleIn("src")}});
        // src 从没被写过，先被这条拒；换成立即可判的形态：让 reader 无任何 output
        const auto g = compileRenderGraph(d);
        REQUIRE_FALSE(g.has_value());  // 被拒（读先于写或无写输出，两条 guard 之一）
    }
}

TEST_CASE("校验 drawMesh：drawLight 规则**不按 state 名生效**（kind 才是判据）") {
    // 契约信息（我原先以为是按 state 判的）：全屏规则（恰一 colorWrite、无 depth 输出）
    // 挂在 kind == drawLight 上。所以 state="tonemap" + kind=drawMesh 的 pass 走的是
    // 普通 draw pass 规则 —— 可以带 depth 输出，编译器不管。
    RgGraphDesc d;
    d.attachments = {swapchainAtt(), depthAtt()};
    d.passes = {RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
                     .drawSource = "opaque", .outputs = {colorOut("swapchain"), depthOut("depth")}},
        // 故意画得不合规：state 叫 tonemap，但 kind 是 drawMesh 且带 depth 输出
        RgPassDesc{.name = "fake_tonemap", .kind = RgPassKind::drawMesh, .state = "tonemap",
            .drawSource = "opaque", .outputs = {depthOut("depth", RgLoadOp::load)}}};
    const auto g = compileRenderGraph(d);
    INFO(errOf(g));
    CHECK(g.has_value());
    // 对照：把 kind 改成 drawLight，同一个形态就该被拒（恰一 colorWrite）
    RgGraphDesc e = d;
    e.passes[1].kind = RgPassKind::drawLight;
    e.passes[1].drawSource = "";
    const auto ge = compileRenderGraph(e);
    REQUIRE_FALSE(ge.has_value());
    INFO("对照 error = " << ge.error().message);
    CHECK(ge.error().message.find("colorWrite") != std::string::npos);
}

TEST_CASE("校验 blit：恰一 transferWrite + 一 transferRead；且不得碰 depth") {
    RgGraphDesc ok;
    ok.attachments = {swapchainAtt(), offscreenAtt("scene", "rgba16_sfloat")};
    ok.passes = {RgPassDesc{.name = "scene_pass", .kind = RgPassKind::drawMesh,
                     .state = "opaque", .drawSource = "opaque", .outputs = {colorOut("scene")}},
        RgPassDesc{.name = "blit", .kind = RgPassKind::blit,
            .outputs = {RgPassAttachment{.attachment = "swapchain",
                .usage = RgUsage::transferWrite}},
            .inputs = {RgPassAttachment{.attachment = "scene", .usage = RgUsage::transferRead}}}};
    INFO(errOf(compileRenderGraph(ok)));
    CHECK(compileRenderGraph(ok).has_value());  // 反向用例：合法形态必须通过

    // 少一端（没有 transferRead 输入）
    RgGraphDesc missing = ok;
    missing.passes[1].inputs.clear();
    const auto g1 = compileRenderGraph(missing);
    REQUIRE_FALSE(g1.has_value());
    CHECK(g1.error().message.find("exactly one transferWrite") != std::string::npos);

    // blit 触碰 depth 附件
    RgGraphDesc dep;
    dep.attachments = {swapchainAtt(), depthAtt()};
    dep.passes = {RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
                     .drawSource = "opaque",
                     .outputs = {colorOut("swapchain"), depthOut("depth")}},
        RgPassDesc{.name = "blit", .kind = RgPassKind::blit,
            .outputs = {RgPassAttachment{.attachment = "swapchain",
                .usage = RgUsage::transferWrite}},
            .inputs = {RgPassAttachment{.attachment = "depth", .usage = RgUsage::transferRead}}}};
    const auto g2 = compileRenderGraph(dep);
    REQUIRE_FALSE(g2.has_value());
    INFO("error = " << g2.error().message);
    CHECK(g2.error().message.find("cannot touch depth attachment") != std::string::npos);

    // drawMesh pass 声明 transferWrite（transfer 写只属 blit）
    RgGraphDesc d = minimalGraph();
    d.passes[0].outputs.push_back(RgPassAttachment{
        .attachment = "swapchain", .usage = RgUsage::transferWrite});
    // swapchain 会被引用两次，先被「more than once」拒；改用独立 offscreen 附件测本规则
    RgGraphDesc e = minimalGraph();
    e.attachments.push_back(offscreenAtt("tgt"));
    e.passes[0].outputs.push_back(RgPassAttachment{
        .attachment = "tgt", .usage = RgUsage::transferWrite});
    const auto g3 = compileRenderGraph(e);
    REQUIRE_FALSE(g3.has_value());
    INFO("error = " << g3.error().message);
    CHECK(g3.error().message.find("blit pass only") != std::string::npos);
}

TEST_CASE("未被任何 pass 引用的附件 → 非致命 warning（不拒绝编译）") {
    RgGraphDesc d = minimalGraph();
    d.attachments.push_back(offscreenAtt("orphan"));
    const auto g = compileRenderGraph(d);
    // 「死附件」是配置疏漏不是编程错误 ⟹ 出 warning 而非硬失败。
    // 这条测的是**分级**：图能跑，但配置里有一行没用到。
    REQUIRE(g.has_value());
    const bool found = std::ranges::any_of(
        g->warnings, [](const std::string& w) { return w.find("orphan") != std::string::npos; });
    INFO("warnings 数量 = " << g->warnings.size());
    CHECK(found);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 5：frameStartDiscard 三档
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("frameStartDiscard 三档：swapchain/depth/depthOffscreen = true，offscreen = false") {
    RgGraphDesc d;
    d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("tmp"),
        RgAttachmentDesc{
            .name = "shadowy", .kind = RgAttachmentKind::depthOffscreen, .format = "d32_sfloat"}};
    // 两个深度附件必须分属两个 pass（同 pass 最多 1 个 depthWrite）
    d.passes = {RgPassDesc{.name = "shadow", .kind = RgPassKind::drawMesh, .state = "shadow",
                     .drawSource = "shadow", .outputs = {depthOut("shadowy")}},
        RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
            .drawSource = "opaque",
            .outputs = {colorOut("swapchain"), depthOut("depth"), colorOut("tmp")}}};
    const auto g = compileRenderGraph(d);
    REQUIRE(g.has_value());
    CHECK(g->attachments[0].frameStartDiscard == true);   // swapchain
    CHECK(g->attachments[1].frameStartDiscard == true);   // depth
    CHECK(g->attachments[2].frameStartDiscard == false);  // offscreen：跨帧追踪布局
    CHECK(g->attachments[3].frameStartDiscard == true);   // depthOffscreen：每帧整幅 clear
    // aspect 分档与之一致：depth/depthOffscreen 才 eDepth
    CHECK(g->attachments[2].aspect == vk::ImageAspectFlagBits::eColor);
    CHECK(g->attachments[3].aspect == vk::ImageAspectFlagBits::eDepth);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 6：blit 变体（offscreen 图）—— presentTransition 与 waitStage 都不同
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("blit 变体：swapchainWaitStage = Transfer，blit 两端被解析成 slot") {
    RgGraphDesc d;
    d.attachments = {swapchainAtt(), offscreenAtt("scene", "rgba16_sfloat")};
    d.passes = {RgPassDesc{.name = "scene_pass", .kind = RgPassKind::drawMesh,
                     .state = "opaque", .drawSource = "opaque", .outputs = {colorOut("scene")}},
        RgPassDesc{.name = "blit", .kind = RgPassKind::blit,
            .outputs = {RgPassAttachment{.attachment = "swapchain",
                .usage = RgUsage::transferWrite}},
            .inputs = {RgPassAttachment{.attachment = "scene", .usage = RgUsage::transferRead}}}};
    const auto g = compileRenderGraph(d);
    REQUIRE(g.has_value());
    // 路由差异：直渲图 swapchain 首用 = ColorAttachmentOutput；blit 图 = Transfer。
    // 派生太早 ⟹ imageAvailable 的等待点不足，读到未就绪的 swapchain 图像。
    CHECK(g->swapchainWaitStage == vk::PipelineStageFlagBits2::eTransfer);
    REQUIRE(g->passes.size() == 2);
    // blit 两端解析成 slot（执行器据此 record blit；解析错 = 拷错图）
    REQUIRE(g->passes[1].blitSource.has_value());
    REQUIRE(g->passes[1].blitTarget.has_value());
    CHECK(*g->passes[1].blitSource == slotOf(*g, "scene"));
    CHECK(*g->passes[1].blitTarget == slotOf(*g, "swapchain"));
    // drawMesh pass 的 blit 字段必须为空（不串味）
    CHECK_FALSE(g->passes[0].blitSource.has_value());
    CHECK_FALSE(g->passes[0].blitTarget.has_value());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 7：pass 词表（pass_vocabulary）——派生子集 / 两档互斥红线 / 段名↔segmentSpan
// ═══════════════════════════════════════════════════════════════════════════

// 期望值写成**字面量**（出处 = 契约本身，不抄被测的派生代码）：改词表 = 本组红，
// 那是刻意的——名单变动必须是有意识的决定。
// "skybox" 段名已随 forward 绘制机制删除（2026-10-18 图变体收敛刀②.2）——删除的名单面
// 由下方「kAllDrawSources」用例里的 CHECK_FALSE 钉住，不许静默回流。
constexpr std::array<std::string_view, 6> kExpectMesh{"opaque", "transparent",
    "picking", "highlight", "shadow", "velocity_skinned"};  // D 批：蒙皮速度 prepass（drawMesh 段重放，depth EQUAL/不写深度）
constexpr std::array<std::string_view, 11> kExpectFullscreen{"light", "ao", "rtao",
    "contact_shadow", "point_shadow", "taa",
    "tonemap", "velocity", "ao_apply", "ssr_trace", "ssr"};  // 批 14.4 加 velocity（逐像素速度场）；批 14.5 加 ao_apply（AO 施加专用）；
    // 批 15.1 加 ssr（屏幕空间反射，deferred-only）；批 15.3B 加 ssr_trace（SSR march 半分辨率）；
    // 2026-11-06 加 rtao（AO 双通道重构：与 "ao" **互斥**的另一条完整通道，同一时刻只有一条在图上）；
    // 2026-11-07 加 contact_shadow（债-178 接触阴影：与两条 AO 通道**不互斥**，施加点 = 直接光）；
    // 2026-11-21 加 point_shadow（前向点光硬阴影：只乘点光分支，与接触阴影/两条 AO 各管一项）
constexpr std::array<std::string_view, 1> kExpectInternal{"izb_mask"};

/** name 数组 → 集合（比较用；kAllPassStates 走 scope 过滤后也汇成它）。 */
std::set<std::string_view> toSet(std::span<const std::string_view> names) {
    return {names.begin(), names.end()};
}

/** internal 档名字集合（按 scope 现算——与「派生子集」不同的第二条路径，用来验派生）。 */
std::set<std::string_view> namesInInternal() {
    std::set<std::string_view> out;
    for (const auto& e : kAllPassStates)
        if (e.scope == RgStateScope::internal)
            out.insert(e.name);
    return out;
}

TEST_CASE("kAllPassStates = 十八名、无重复、每名恰属一档") {
    // 计数写死 = 「加一个状态」必须是显式决定（本项目的口径漂移正是从多一个名字
    // 而四处口径没人改开始的：izb_mask 落地时单测/Lua 头注释/AGENTS 三处都没跟）。
    // "skybox" 一条已随 forward 绘制机制删除（2026-10-18 刀②.2），15 → 14；
    // 2026-11-06 AO 双通道重构加 "rtao"（与 "ao" 互斥的另一条完整通道），14 → 15；
    // 2026-11-07 债-178 加 "contact_shadow"（施加点 = 直接光，与两条 AO 通道不互斥），15 → 16；
    // 2026-11-21 加 "point_shadow"（前向点光硬阴影，只乘点光分支），16 → 17。
    // 2026-11-23 D 批加 "velocity_skinned"（蒙皮速度 prepass，drawMesh 档），17 → 18。
    REQUIRE(kAllPassStates.size() == 18);
    // 无重复 + 每名都能被自己那一档承认（档判据与表自洽）。
    for (const auto& e : kAllPassStates) {
        INFO("state = " << e.name);
        uint32_t hits = 0;
        for (const auto& f : kAllPassStates)
            if (f.name == e.name)
                ++hits;
        CHECK(hits == 1);
        const bool inSomeScope = isMeshPassState(e.name) || isFullscreenPassState(e.name)
            || e.scope == RgStateScope::internal;
        CHECK(inSomeScope);
    }
}

TEST_CASE("kFullscreenPassStates 恰含 light / ao / rtao / contact_shadow / point_shadow / taa / tonemap / velocity / ao_apply / ssr_trace / ssr 十一个（派生自 fullscreenPass 档）") {
    // 这张表决定「哪些 state 是全屏终图」：少一个 = 该 pass 在图校验里不被承认为
    // 全屏，多一个 = kind 与 state 串味的图被放行。现由 kAllPassStates 派生，
    // 故这条同时在验派生机制本身（namesInScope 填错/漏填都会红）。
    REQUIRE(kFullscreenPassStates.size() == 11);
    CHECK(toSet(kFullscreenPassStates) == toSet(kExpectFullscreen));
}

TEST_CASE("kMeshPassStates 恰含六个（两主段 + picking / highlight / shadow / velocity_skinned）") {
    REQUIRE(kMeshPassStates.size() == 6);
    CHECK(toSet(kMeshPassStates) == toSet(kExpectMesh));
}

TEST_CASE("两档 state 词表互斥、并起来 = 全表减 internal（**防扁平化红线**）") {
    // 为什么单独一条：执行器按 pass.kind 分档校验 state。若有人为了"少写代码"把两档
    // 并成一张 kAllPassStates 直接判，`kind=drawLight, state="opaque"` 就会通过校验，
    // 而 drawLight 分支随后按 state 名去 registry 取预建全屏条目 → 深处崩溃或静默不画。
    // 本条把"两档必须是真分区"钉成断言：交集空 + 并集恰好是全表减 internal。
    const auto mesh = toSet(kMeshPassStates);
    const auto full = toSet(kFullscreenPassStates);
    for (const auto& n : mesh) {
        INFO("同时出现在两档的名字 = " << n);
        CHECK(full.count(n) == 0);  // 非空 = 档已塌成一张
    }
    std::set<std::string_view> unionMeshFull(mesh.begin(), mesh.end());
    unionMeshFull.insert(full.begin(), full.end());
    std::set<std::string_view> expectUnion(kExpectMesh.begin(), kExpectMesh.end());
    expectUnion.insert(kExpectFullscreen.begin(), kExpectFullscreen.end());
    CHECK(unionMeshFull == expectUnion);  // 两档并集必须正好是"能上图的全部名"（= 全表减 internal）
    CHECK(unionMeshFull.size() + kExpectInternal.size() == kAllPassStates.size());
}

TEST_CASE("izb_mask 属 internal 档：两档图校验都不认（反向用例）") {
    // 反向用例（不触发的分支也要有"不该触发"的用据）：izb_mask 由执行器硬编码录制
    // 路径直接 stateFor，不是一张图上的 pass。若有人把它塞进 meshPass 档，这里红；
    // 后果是"图里可以写 state=izb_mask"——而没有任何执行器路径会去录它（静默少一块）。
    CHECK(isKnownStateName("izb_mask"));  // StateKit 侧承认（stateFor 能解析）
    CHECK_FALSE(isMeshPassState("izb_mask"));
    CHECK_FALSE(isFullscreenPassState("izb_mask"));
    CHECK(namesInInternal() == toSet(kExpectInternal));
}

TEST_CASE("kAllDrawSources 段名词表 + isKnownDrawSource 的精确/前缀两式") {
    // shadow 是**前缀档**：分块号可变（kActiveShadowCascades 1→4），写死字面量会在
    // 切级联时漏校验。前缀档的宽松面如实记录（照源码写，不照期望写）：任何 "shadow"
    // 开头的名字都算合法，"shadowmap" 也放行，解析不出数字时落 0 级。
    REQUIRE(kAllDrawSources.size() == 3);
    CHECK(isKnownDrawSource("opaque"));
    // "skybox" 段名已随 forward 绘制机制删除（2026-10-18 刀②.2）——反向半边钉住「删了就不
    // 许再被承认」：图里写 state/drawSource = skybox 必须过不了校验（回流 = 画一张没有段可
    // 执行的图，静默少一块）。
    CHECK_FALSE(isKnownDrawSource("skybox"));
    CHECK(isKnownDrawSource("transparent"));
    CHECK(isKnownDrawSource("shadow"));    // 无后缀 = 0 级
    CHECK(isKnownDrawSource("shadow13"));  // 前缀档
    CHECK(isKnownDrawSource("shadowmap")); // 前缀档的宽松面（放行）
    CHECK_FALSE(isKnownDrawSource(""));
    CHECK_FALSE(isKnownDrawSource("Opaque"));    // 大小写敏感
    CHECK_FALSE(isKnownDrawSource("opaques"));   // 精确档不做前缀
    CHECK_FALSE(isKnownDrawSource("light"));     // state 名不是段名
}

TEST_CASE("segmentSpan 覆盖 kAllDrawSources 每个段名（表 ↔ if 链的漂移闸门）") {
    // 词表回答"段名合法吗"，**段名 → 哪一段 draw** 是 segmentSpan 的 if 链——两者不
    // 共享机制。把每个合法段名喂进链里逐段比对（含 shadow 前缀 → 对应级），链里
    // 写错边界 / 漏一条前缀分支都会红（漏前缀 = shadow pass 拿到 transparent 段 =
    // 把透明体画进阴影图）。
    FrameDrawList list;
    for (uint32_t i = 0; i < 6; ++i)
        list.calls.push_back(DrawCall{.pipeline = i, .pushData = {}, .groupCount = 1u});
    list.transparentStart = 2;  // opaque = [0,2)、transparent = [2,6)（skybox 段随刀②.2 删）
    for (uint32_t c = 0; c < kSceneShadowCascadeCount; ++c)
        list.shadowCalls.push_back(DrawCall{.pipeline = 100 + c, .pushData = {}, .groupCount = 1u});
    for (uint32_t c = 0; c < list.shadowBoundaries.size(); ++c)
        list.shadowBoundaries[c] = c;  // 每级各 1 个 draw

    // expectBegin ≥ 100 → 取自 shadowCalls（下标 = 级号），否则取自 calls。
    const auto segOf = [&list](std::string_view src) { return segmentSpan(src, list); };
    const auto expectSpan = [&list](uint32_t begin, uint32_t size) {
        return begin < 100
            ? std::span<const DrawCall>{list.calls.data() + begin, size}
            : std::span<const DrawCall>{list.shadowCalls.data() + (begin - 100), size};
    };
    const auto check = [&](std::string_view src, uint32_t begin, uint32_t size) {
        INFO("drawSource = " << src);
        const auto expect = expectSpan(begin, size);
        const auto got = segOf(src);
        CHECK(got.size() == expect.size());
        CHECK(got.data() == expect.data());  // 边界错 = 数据指针错
        if (!expect.empty())
            CHECK(got[0].pipeline == expect[0].pipeline);
    };
    check("opaque", 0, 2);
    check("transparent", 2, 4);
    check("shadow", 100, 1);  // 无后缀 = 0 级
    check("shadow2", 102, 1);
    check("shadow3", 103, 1);

    // **兜底分支的危险面**（图校验必须拦未知段名的理由）：不认识的段名不报错，
    // 而是返回 transparent 段——静默多画一遍透明体。
    const auto unknown = segOf("nosuchsegment");
    CHECK(unknown.size() == 4);
    CHECK(unknown.data() == list.calls.data() + 2);
}

TEST_CASE("graphHasDeferredLight：deferred 的「图事实」判据（内建 deferred 图为真 + 三张图为假）") {
    // 收口原 IZB / EVSSM 各写一份逐字相同的 any_of（vkrenderer_passrec 两处）。
    // 语义 = 图事实（有没有人在跑 deferred 光照），**不是**配置层的形态开关——
    // 两者不等价正是本判据存在的理由（自定义 Lua 图自己手写 light pass 也算真）。
    // 变异红线：判据的 kind 侧或 state 侧任一半被删 → 下面几条反例立刻变 true 而红。
    // （原第三条内建 offscreen 图的 CHECK 随该变体删除〔2026-10-18 刀①〕；blit 上屏形态
    //  的存活表示 = tests/test_offgraph_contract.cppm 的 offscreenLikePasses。）
    const auto passesOf = [](const RgGraphDesc& d) {
        auto g = compileRenderGraph(d);
        REQUIRE(g.has_value());
        return g->passes;
    };
    // 假侧的「完整图」样本（原出厂 forward 图随刀②.2 删除，本段自建其替代物）：
    // opaque 写 scene_hdr + tonemap 采它上屏的两段 HDR 链——图能编译、只是没有 deferred
    // 光照 pass，判据在这种图上必须 false。
    RgGraphDesc hdrChain;
    hdrChain.attachments = {swapchainAtt(), depthAtt(),
        offscreenAtt(std::string{kSceneHdrName}, std::string{kSceneHdrFormat})};
    hdrChain.passes = {
        RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
            .drawSource = "opaque",
            .outputs = {colorOut(std::string{kSceneHdrName}), depthOut("depth")}},
        RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
            .outputs = {colorOut("swapchain")}, .inputs = {sampleIn(std::string{kSceneHdrName})}},
    };
    CHECK(graphHasDeferredLight(passesOf(hdrChain)) == false);   // 无 light pass 的 HDR 链
    CHECK(graphHasDeferredLight(passesOf(deferredRenderGraphDesc())) == true);   // 内建 deferred

    // 反例 1：drawMesh 写 state="light" —— kind 不对，不算（且执行器 state 词表也不认它）
    RgGraphDesc meshLight = minimalGraph();
    meshLight.passes[0].state = "light";
    CHECK(graphHasDeferredLight(passesOf(meshLight)) == false);

    // 反例 2：只有 tonemap 的 drawLight（终图不是 deferred 光照消费方）
    RgGraphDesc d = minimalGraph();
    d.passes.push_back(RgPassDesc{
        .name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
        .outputs = {colorOut("swapchain")}});
    CHECK(graphHasDeferredLight(passesOf(d)) == false);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 8：picking / highlight / shadow 三条图编辑面（shadow = base finalize，
// 行为以 `buildShadowBasePasses` 在 `:builtin` 的定义为准；picking / highlight 走 plan/ops）
// ═══════════════════════════════════════════════════════════════════════════

// 🔴 入口 = `applyPlanned(d, "diagnostics.picking")`（`featurePlanFunction` → `planDiagnosticsPicking`
// + `applyFeaturePlan`）。旧入口 `decoratePickingPass` 已随长程计划 §7 T8（2026-12-08）删除：
// 装配层不再有 picking 的原位 `adoptFeature`，picking 与链上特性同批由 `compileFeatures` 落图。
// 这三条钉的是 **plan 的产物形状 + 拒绝面**（生产装配次序另由 `tests/test_render_graph_assembly.cppm` 钉）。
TEST_CASE("picking plan：锚点后插 picking pass + 加 object_id 附件") {
    RgGraphDesc d = minimalGraph();
    const size_t before = d.passes.size();
    REQUIRE_FALSE(applyPlanned(d, "diagnostics.picking").refused());
    REQUIRE(d.passes.size() == before + 1);
    const RgPassDesc& p = d.passes[1];  // 锚点 = passes[0]，picking 紧随其后
    CHECK(p.name == "picking");
    CHECK(p.kind == RgPassKind::drawMesh);
    CHECK(p.state == "picking");
    CHECK(p.drawSource == "opaque");  // 整段重放（与 opaque 同一份 draw list）
    // 两个输出：object_id（色）+ 借来的 depth（**名字从锚点反查**，不硬编码）
    REQUIRE(p.outputs.size() == 2);
    CHECK(p.outputs[0].attachment == "object_id");
    CHECK(p.outputs[0].usage == RgUsage::colorWrite);
    CHECK(p.outputs[1].attachment == "depth");
    CHECK(p.outputs[1].usage == RgUsage::depthWrite);
    CHECK(p.outputs[1].loadOp == RgLoadOp::load);  // load：复用锚点写的深度，不清
    CHECK(p.outputs[1].storeOp == RgStoreOp::store);  // store：object_id 的可见性判据要吃它
    // object_id 附件真的被声明成了 r32_uint
    const auto g = compileRenderGraph(d);
    INFO(errOf(g));
    REQUIRE(g.has_value());
    const auto idSlot = slotOf(*g, "object_id");
    REQUIRE(idSlot != kRgNoAttachment);
    CHECK(g->attachments[idSlot].format == "r32_uint");
    CHECK(g->attachments[idSlot].aspect == vk::ImageAspectFlagBits::eColor);
}

TEST_CASE("picking plan：object_id 的 clear **四个分量全为 0**（r32ui 下 float 默认值是垃圾 id）") {
    // VkClearValue 是 union：RgClearValue 的 color 默认是 {0.1,0.1,0.1,1}，
    // 在 r32uint 附件下 reinterpret 成一个巨大的非零 id ⟹ 背景不再是「无对象」，
    // 拾取会命中一个不存在的对象。所以落图必须显式写零。
    RgGraphDesc d = minimalGraph();
    REQUIRE_FALSE(applyPlanned(d, "diagnostics.picking").refused());
    const RgPassAttachment& out = d.passes[1].outputs[0];
    REQUIRE(out.attachment == "object_id");
    CHECK(out.loadOp == RgLoadOp::clear);
    CHECK(out.storeOp == RgStoreOp::store);
    for (int i = 0; i < 4; ++i) {
        INFO("clear.color[" << i << "]");
        CHECK(out.clear.color[i] == 0.0f);
    }
}

TEST_CASE("反向用例：picking plan 对无 depth 输出的图报 missingAnchor（不插一个测不到深度的 pass）") {
    RgGraphDesc d;
    d.attachments = {swapchainAtt()};
    d.passes = {RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
        .drawSource = "opaque", .outputs = {colorOut("swapchain")}}};  // 无 depthWrite
    // 🔴 旧入口这里只有一个 `false`；换成 plan 入口后同一个判点交出三格可归因的信息
    //（码 + 特性 + 锚点），这正是 §7 T8 要钉住的升级面。
    const auto refusal = applyPlanned(d, "diagnostics.picking");
    REQUIRE(refusal.refused());
    CHECK(refusal.code == RgRefusalCode::missingAnchor);
    CHECK(refusal.feature == "diagnostics.picking");
    CHECK(refusal.anchor == "opaque+depth");
    CHECK(d.passes.size() == 1);  // 入参未被改动
    // 插一个坏 pass 比不插更糟：它能编译通过，但拾取永远命中背景（表现为「点不中」，
    // 而「点不中」的排查方向有一堆，成本远高于这里拒一次并点名缺什么）。
}

TEST_CASE("highlight plan：插在采样成片的 pass **之前**，写既有颜色附件（load/store）") {
    RgGraphDesc d;
    d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("scene", "rgba16_sfloat")};
    d.passes = {
        RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
            .drawSource = "opaque",
            .outputs = {colorOut("scene"), depthOut("depth", RgLoadOp::clear, RgStoreOp::dontCare)}},
        RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
            .outputs = {colorOut("swapchain")}, .inputs = {sampleIn("scene")}},
    };
    const size_t before = d.passes.size();
    REQUIRE_FALSE(applyPlanned(d, "diagnostics.highlight").refused());
    REQUIRE(d.passes.size() == before + 1);
    // 插在 tonemap 之前：插图末 = 落在 tonemap 之后，盖不到上屏内容
    CHECK(d.passes[1].name == "highlight");
    CHECK(d.passes[1].state == "highlight");
    CHECK(d.passes[1].drawSource == "opaque");
    // 复用**场景色附件**（scene，不是 swapchain —— 按角色反查而非按名字）
    REQUIRE(d.passes[1].outputs.size() == 2);
    CHECK(d.passes[1].outputs[0].attachment == "scene");
    CHECK(d.passes[1].outputs[0].usage == RgUsage::colorWrite);
    CHECK(d.passes[1].outputs[0].loadOp == RgLoadOp::load);   // ← 保留成片，不是 clear
    CHECK(d.passes[1].outputs[0].storeOp == RgStoreOp::store);
    // 借 depth：load 既有深度（实际是否写由 state_kit 关），store 给后续消费者
    CHECK(d.passes[1].outputs[1].attachment == "depth");
    CHECK(d.passes[1].outputs[1].usage == RgUsage::depthWrite);
    CHECK(d.passes[1].outputs[1].loadOp == RgLoadOp::load);
    CHECK(d.passes[1].outputs[1].storeOp == RgStoreOp::store);
}

TEST_CASE("highlight plan 会**改写**被借 depth 的那个输出的 storeOp（落图不是纯函数）") {
    // opaque 段按「depth 后续无人用」把 depth 声明成 dontCare；高亮要读它，plan 必须
    // 申报一条带原值的补丁，落图改成 store，否则读到未定义内容。
    RgGraphDesc d;
    d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("scene", "rgba16_sfloat")};
    d.passes = {
        RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
            .drawSource = "opaque",
            .outputs = {colorOut("scene"), depthOut("depth", RgLoadOp::clear, RgStoreOp::dontCare)}},
        RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
            .outputs = {colorOut("swapchain")}, .inputs = {sampleIn("scene")}},
    };
    // 前置条件：落图前那个 depth 输出确实是 dontCare
    REQUIRE(d.passes[0].outputs[1].storeOp == RgStoreOp::dontCare);
    REQUIRE_FALSE(applyPlanned(d, "diagnostics.highlight").refused());
    CHECK(d.passes[0].outputs[1].storeOp == RgStoreOp::store);
    // 门关 = 不调用 = 图逐位不变（这个副作用只发生在 plan 被落图时）
}

TEST_CASE("反向用例：highlight plan 两档拒绝（无成片消费者 / 无前驱 depth）且不改图") {
    {  // 无「采样色附件」的消费 pass ⟹ 无成片可叠加
        RgGraphDesc d = minimalGraph();
        const RgGraphDesc before = d;
        const auto refusal = applyPlanned(d, "diagnostics.highlight");
        REQUIRE(refusal.refused());
        CHECK(refusal.code == RgRefusalCode::missingRole);
        CHECK(refusal.feature == "diagnostics.highlight");
        CHECK(refusal.anchor == "sceneColor");
        CHECK(graphShape(d) == graphShape(before));  // 拒绝路径不得留下半成品
    }
    {  // 有消费者，但插入点之前没人写 depth ⟹ 高亮会糊成一片
        RgGraphDesc d;
        d.attachments = {swapchainAtt(), offscreenAtt("scene", "rgba16_sfloat")};
        d.passes = {RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh,
                         .state = "opaque", .drawSource = "opaque",
                         .outputs = {colorOut("scene"), colorOut("swapchain", RgLoadOp::load)}},
            RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
                .outputs = {colorOut("swapchain", RgLoadOp::load)},
                .inputs = {sampleIn("scene")}}};
        const RgGraphDesc before = d;
        const auto refusal = applyPlanned(d, "diagnostics.highlight");
        REQUIRE(refusal.refused());
        CHECK(refusal.code == RgRefusalCode::missingRole);
        CHECK(refusal.anchor == "depth");
        CHECK(graphShape(d) == graphShape(before));
    }
}

TEST_CASE("highlight plan：采样**深度**的全屏 pass（ao 形态）不算色消费者（批 12.3d · B4）") {
    // sampledColorName（定义 render_graph_facts.cppm，声明在 render_graph 主接口）必须排除
    // kind=depth 的 sampleRead：
    // ao pass（Phase 11 批 11.4）也以 sampleRead 读 depth，若只看 usage 会把它误当"成片消费
    // 者" → highlight 的 colorAtt 与借来的 depthAtt 同为 "depth" → 同 pass 引用同一附件两次，
    // 编译报 "references attachment 'depth' more than once"（源码注释点名这条撞名史）。
    // 图形态照 deferredRenderGraphDesc 的 aoPass()/tonemapPass()（render_graph_builtin.cppm）。
    // **精确语义**（isColorAttachment 同住在 render_graph_facts.cppm）：只排除 RgAttachmentKind::depth；
    // depthOffscreen（shadow_map 那类）仍按色处理——本条钉 depth 排除分支，不外推到 depthOffscreen。
    RgGraphDesc d;
    d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("scene", "rgba16_sfloat"),
        offscreenAtt("ao", "r8_unorm")};
    d.passes = {
        RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
            .drawSource = "opaque",
            .outputs = {colorOut("scene"), depthOut("depth", RgLoadOp::clear, RgStoreOp::dontCare)}},
        RgPassDesc{.name = "ao", .kind = RgPassKind::drawLight, .state = "ao",
            .outputs = {colorOut("ao")}, .inputs = {sampleIn("depth")}},
        RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
            .outputs = {colorOut("swapchain")}, .inputs = {sampleIn("scene")}},
    };
    REQUIRE_FALSE(applyPlanned(d, "diagnostics.highlight").refused());
    REQUIRE(d.passes.size() == 4);
    // 插入点 = **首个色消费者 tonemap 之前**，与"无 ao pass"的基线图一致：只读 depth 的
    // ao 不得把插入点提前到它之前（变异红线：sampledColorName 去掉 depth 排除 →
    // ao 被判消费者 → 顺序变 opaque/highlight/ao/tonemap → 红）。
    CHECK(d.passes[0].name == "opaque");
    CHECK(d.passes[1].name == "ao");
    CHECK(d.passes[2].name == "highlight");
    CHECK(d.passes[3].name == "tonemap");
    // highlight 写场景色 scene（load 保留成片）+ 借 depth——两个输出附件名互不撞车
    REQUIRE(d.passes[2].outputs.size() == 2);
    CHECK(d.passes[2].outputs[0].attachment == "scene");
    CHECK(d.passes[2].outputs[0].usage == RgUsage::colorWrite);
    CHECK(d.passes[2].outputs[0].loadOp == RgLoadOp::load);
    CHECK(d.passes[2].outputs[1].attachment == "depth");
    // 借的 depth 来自 opaque（插入点前反查：先扫 ao——它无 depthWrite 输出——再到 opaque），
    // 其 storeOp 被落图改成 store
    CHECK(d.passes[0].outputs[1].storeOp == RgStoreOp::store);
    // 落图后的图能编译（撞名形态是编译期硬错误，必须把"不撞"钉成绿）
    INFO(errOf(compileRenderGraph(d)));
    CHECK(compileRenderGraph(d).has_value());
}

TEST_CASE("highlight plan 喂**真 deferred 图**：锚 = tonemap、写 scene_hdr（不是 albedo G-buffer）") {
    // 上面几条 highlight 用例喂的全是合成图（opaque 写 scene / tonemap 采 scene = 已删 forward
    // 图的形状）。真 deferred 图里「首个 sampleRead 色附件」命中的是 **light**（gbuffer_albedo
    // 是 offscreen ⟹ isColorAttachment 判 true），所以「首个采色 pass」那种锚点会把高亮插到
    // light 之前、把边缘光混合进 albedo G-buffer。本用例 = 那个破口的阳性对照（2026-10-18 刀2 修）。
    // **变异红线**：把 planDiagnosticsHighlight 的锚点换回「首个采色 pass」（不要求写 swapchain）
    // → insertBefore 变 "light"、写的附件变 gbuffer_albedo → 本用例两条同时红。
    RgGraphDesc d = deferredRenderGraphDesc();
    const auto planFn = featurePlanFunction("diagnostics.highlight");
    REQUIRE(planFn != nullptr);
    const RgFeaturePlan plan = planFn(d, RgPlanInput{});
    REQUIRE_FALSE(plan.refusal.refused());
    // 内建图里前驱 depth 写者 = 透明段（刀1 起它排在 tonemap 前且声明 depthWrite），
    // 它的 storeOp **本来就是 store** ⟹ 不该发 store→store 的空补丁：ops 只有一条 insert。
    REQUIRE(plan.ops.size() == 1);
    const RgEditOp& insert = plan.ops[0];
    CHECK(insert.kind == RgEditOpKind::insertPassBefore);
    CHECK(insert.anchor == "tonemap");
    CHECK(insert.pass.state == "highlight");
    REQUIRE(insert.pass.outputs.size() == 2);
    CHECK(insert.pass.outputs[0].attachment == std::string{kSceneHdrName});
    CHECK(insert.pass.outputs[0].loadOp == RgLoadOp::load);  // 保留成片，不是清
    CHECK(insert.pass.outputs[1].attachment == std::string{kDepthName});
    // 落图后：高亮紧贴 tonemap 之前（插图末 = 盖不到上屏内容），且整图仍可编译
    REQUIRE_FALSE(applyPlanned(d, "diagnostics.highlight").refused());
    REQUIRE(d.passes.size() == 6);
    CHECK(d.passes[4].name == "highlight");
    CHECK(d.passes[5].name == "tonemap");
    INFO(errOf(compileRenderGraph(d)));
    CHECK(compileRenderGraph(d).has_value());
    // 次序那一面（taa 已在图里 = 不许晚落）今天由目录边 + adoptFeature 的 orderConflict 钉：
    // 行为矩阵 = tests/test_render_graph_order.cppm（本文件不再有旧轨谓词可对账）。
}

TEST_CASE("graphDrawsTransparentSegment：判据是 drawSource，不是 state") {
    // 正例：内建 deferred 图（刀1 起带透明段）
    const auto g = compileRenderGraph(deferredRenderGraphDesc());
    REQUIRE(g.has_value());
    CHECK(graphDrawsTransparentSegment(g->passes));
    // 反向 1：把透明段的**段名**换掉（state 留着不动）→ 假。这条钉住"没人画那一段"
    // 真的会被读出来——装配期的拒启动就靠它。
    RgGraphDesc renamed = deferredRenderGraphDesc();
    for (auto& p : renamed.passes)
        if (p.drawSource == "transparent")
            p.drawSource = "opaque";
    const auto rg = compileRenderGraph(renamed);
    REQUIRE(rg.has_value());
    CHECK_FALSE(graphDrawsTransparentSegment(rg->passes));
    // 反向 2：state **留着** "transparent"、只把段名挪走 → 仍假。这条钉住判据的轴选对了
    //（"有没有人画那一段" ≠ "有没有人用那套动态状态"）。变异红线：谓词体内 p.drawSource
    // 换成 p.state → 本条红（而反向 1 会绿——两条各拦一个方向，缺一条就是半边判据）。
    RgGraphDesc stateOnly = deferredRenderGraphDesc();
    bool sawTransparentState = false;
    for (auto& p : stateOnly.passes)
        if (p.state == "transparent") {
            p.drawSource = "shadow";  // 词表内的另一个段名（前缀档），state 原样留
            sawTransparentState = true;
        }
    REQUIRE(sawTransparentState);  // 前提守卫：内建图确实有一格 state = "transparent"
    const auto rs = compileRenderGraph(stateOnly);
    REQUIRE(rs.has_value());
    INFO(errOf(rs));
    CHECK_FALSE(graphDrawsTransparentSegment(rs->passes));
    // 空集合守卫：内建图确有 ≥1 个 pass（否则上面 any_of 恒真是假绿）
    CHECK_FALSE(g->passes.empty());
}

TEST_CASE("buildShadowBasePasses：图首插 kActiveShadowCascades 个 pass + 阴影图附件") {
    RgGraphDesc d = minimalGraph();
    const size_t before = d.passes.size();
    buildShadowBasePasses(d, kShadowMapSize);  // 返回 void：它没有「图形态不支持」的失败分支
    // 一级一个 pass，各渲染图集里自己那一块；前插（阴影深度不依赖相机深度 ⟹ barrier 链最短）
    REQUIRE(d.passes.size() == before + kActiveShadowCascades);
    CHECK(d.passes[0].name == "shadow");
    CHECK(d.passes[0].state == "shadow");
    if (kActiveShadowCascades > 1)
        CHECK(d.passes[1].name == "shadow1");  // 级 0 无后缀，级 ≥1 带序号
    // 每一级的 depth 输出 loadOp = **clear**（批 12.3d · B3，"各清各块"契约）：动态渲染的
    // clear 只作用于本 pass 的 renderArea（= 自己的分块子矩形，viewport 由下一条 TEST_CASE
    // 钉住）→ 分块互不重叠、清不到别级。若误改成 load（2026-09-29 4 级首测即"只清级 0"
    // 的坑，`buildShadowBasePasses` 的定义注释点名）：块 1..N 永不初始化 → 采到未定义深度
    // （实测 ≈0 → 全判影，画面 60% 像素加深）。clear 值走默认 = 深度 1.0 = 无遮挡。
    for (uint32_t c = 0; c < kActiveShadowCascades; ++c) {
        INFO("cascade " << c);
        REQUIRE(d.passes[c].outputs.size() == 1);
        const RgPassAttachment& out = d.passes[c].outputs[0];
        CHECK(out.attachment == std::string{kShadowMapName});
        CHECK(out.usage == RgUsage::depthWrite);
        CHECK(out.loadOp == RgLoadOp::clear);   // 变异红线：clear→load → 红
        CHECK(out.storeOp == RgStoreOp::store);
    }
    // 消费方接线：state ∈ {opaque, transparent, light} 的 pass 拿到阴影图 sampleRead 输入
    //（不接的话编译器不生成 DSAO→ShaderReadOnly 的转换，采样端报 VVL）
    const RgPassDesc* opaque = nullptr;
    for (const auto& p : d.passes)
        if (p.state == "opaque") opaque = &p;
    REQUIRE(opaque != nullptr);
    const auto wiredToShadow = [](const RgPassDesc& p) {
        return std::ranges::any_of(p.inputs, [](const RgPassAttachment& a) {
            return a.attachment == std::string{kShadowMapName} && a.usage == RgUsage::sampleRead;
        });
    };
    CHECK(wiredToShadow(*opaque));
    // 三个语义 state 都要接线（opaque/transparent/light）：selfCheck 只在真实 deferred 图上断
    // barrier，这里对合成图逐 state 断**声明**，防 kShadowLitStates 悄悄缩表：
    RgGraphDesc multi = minimalGraph();
    multi.passes.push_back(RgPassDesc{.name = "transparent_stub", .kind = RgPassKind::drawMesh,
        .state = "transparent", .drawSource = "transparent"});
    multi.passes.push_back(RgPassDesc{.name = "light_stub", .kind = RgPassKind::drawLight,
        .state = "light"});
    buildShadowBasePasses(multi, kShadowMapSize);
    for (const std::string_view state : {"opaque", "transparent", "light"}) {
        INFO("consumer state " << state);
        const auto it = std::ranges::find_if(multi.passes,
            [state](const RgPassDesc& p) { return p.state == state; });
        REQUIRE(it != multi.passes.end());
        CHECK(wiredToShadow(*it));
    }
    // 附件本体：depthOffscreen + d32_sfloat + aspect eDepth + frameStartDiscard true
    const auto g = compileRenderGraph(d);
    INFO(errOf(g));
    REQUIRE(g.has_value());
    const auto slot = slotOf(*g, std::string{kShadowMapName});
    REQUIRE(slot != kRgNoAttachment);
    CHECK(g->attachments[slot].kind == RgAttachmentKind::depthOffscreen);
    CHECK(g->attachments[slot].format == std::string{kShadowMapFormat});
    CHECK(g->attachments[slot].aspect == vk::ImageAspectFlagBits::eDepth);
    CHECK(g->attachments[slot].frameStartDiscard == true);
}

TEST_CASE("buildShadowBasePasses 的一条**隐式耦合**：extent 用入参 mapSize，分块尺寸用常量 kShadowMapSize") {
    // 这是读实现时挖出来的契约（不是我以为的行为）：附件 extent = {mapSize, mapSize}，
    // 但每个 pass 的 viewport 来自 shadowTileSize(shadowAtlasColumns(n))
    // = **kShadowMapSize / cols**。所以只有 mapSize == kShadowMapSize 时分块才铺满图集。
    // 传别的值不报错、不返回 false —— 只会得到「分块只盖住图集一部分」的错误布局。
    // 这条断言钉住「canonical 调用下分块正好铺满」，任何人改其中一个来源就会红。
    const uint32_t cols = shadowAtlasColumns(kActiveShadowCascades);
    const uint32_t tile = shadowTileSize(cols);
    CHECK(cols == (kActiveShadowCascades <= 1u ? 1u : 2u));  // 列数规则本身
    CHECK(tile * cols == kShadowMapSize);                    // 分块 × 列数 = 图集整幅

    RgGraphDesc d = minimalGraph();
    buildShadowBasePasses(d, kShadowMapSize);  // 返回 void（同上）；下面按实际形状断
    const auto g = compileRenderGraph(d);
    REQUIRE(g.has_value());
    const auto slot = slotOf(*g, std::string{kShadowMapName});
    REQUIRE(slot != kRgNoAttachment);
    CHECK(g->attachments[slot].extent[0] == kShadowMapSize);
    CHECK(g->attachments[slot].extent[1] == kShadowMapSize);
    // 每一级的 viewport 必须落在图集内（右/下边界不越界）
    for (uint32_t c = 0; c < kActiveShadowCascades; ++c) {
        INFO("cascade " << c);
        const auto& vp = d.passes[c].viewport;
        CHECK(vp[2] == tile);
        CHECK(vp[3] == tile);
        CHECK(vp[0] + vp[2] <= kShadowMapSize);
        CHECK(vp[1] + vp[3] <= kShadowMapSize);
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 9：跨帧历史附件（批 12.6 TAA）——读前置豁免 + 帧间 barrier 提档
// ═══════════════════════════════════════════════════════════════════════════

RgAttachmentDesc historyAtt(std::string name = "hist") {
    return RgAttachmentDesc{.name = std::move(name), .kind = RgAttachmentKind::offscreen,
        .format = "rgba16_sfloat", .history = true};
}

/**
 * 历史链最小图：opaque 写 src+depth → tonemap **读历史** 写 swapchain → blit 把 src 提交回历史。
 * 形状与 taa plan（`planTaa`，旧装饰器已退场）的产物同构（taa_hist 被读在前、写在后，跨帧靠帧首 barrier）。
 */
RgGraphDesc historyGraph(bool history = true) {
    auto d = minimalGraph();
    d.attachments.push_back(offscreenAtt("src"));
    auto h = historyAtt();
    h.history = history;
    d.attachments.push_back(h);
    d.passes[0].outputs = {colorOut("src"), depthOut("depth")};  // opaque 不再写 swapchain
    d.passes.push_back(RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight,
        .state = "tonemap", .outputs = {colorOut("swapchain")}, .inputs = {sampleIn("hist")}});
    d.passes.push_back(RgPassDesc{.name = "commit", .kind = RgPassKind::blit,
        .outputs = {RgPassAttachment{.attachment = "hist", .usage = RgUsage::transferWrite}},
        .inputs = {RgPassAttachment{.attachment = "src", .usage = RgUsage::transferRead}}});
    return d;
}

TEST_CASE("history 附件：帧内未写先读**合法**，且帧首 barrier 提档成跨 submission 的真依赖") {
    // 阳性锚点：把 history 标志摘掉本图必须编译失败（组 4 的「读先于写」负例即其反面）；
    // 若豁免写成「无脑放行一切读」，本用例仍然绿 —— 所以同时断言 barrier 的 src：
    // 提档（AllCommands/MemoryWrite）才是真生效的证据，光"编译过"不是。
    const auto g = compileRenderGraph(historyGraph(/*history=*/true));
    INFO(errOf(g));
    REQUIRE(g.has_value());
    const auto hist = slotOf(*g, "hist");
    REQUIRE(hist != kRgNoAttachment);
    REQUIRE(g->attachments[hist].history == true);      // 声明透传到编译产物

    const RgPassPlan* tone = nullptr;
    for (const auto& p : g->passes)
        if (p.name == "tonemap") tone = &p;
    REQUIRE(tone != nullptr);
    const auto* b = barrierFor(*tone, hist);
    REQUIRE(b != nullptr);
    // ① src 必须是**真依赖**（TopOfPipe/eNone 一条依赖都不建立 = 跨帧读到旧帧/垃圾）
    CHECK(b->srcStage == vk::PipelineStageFlagBits2::eAllCommands);   // 变异红线：→TopOfPipe 红
    CHECK(b->srcAccess == vk::AccessFlagBits2::eMemoryWrite);         // 变异红线：→eNone 红
    // ② 布局**不得丢弃**：eUndefined 意味着每帧把历史内容当未初始化丢掉（TAA 永无历史）
    CHECK(b->oldLayoutDiscard == false);
    CHECK(b->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
    // 反向配对：同一张图里**非 history** 的 swapchain 帧首 barrier 仍是 TopOfPipe/eNone
    //（防「一刀切把帧首 src 全提档」的变异——那会让基线图的 barrier 静默变贵）
    const auto swap = slotOf(*g, "swapchain");
    const auto* bs = barrierFor(*tone, swap);
    REQUIRE(bs != nullptr);
    CHECK(bs->srcStage == vk::PipelineStageFlagBits2::eTopOfPipe);
    CHECK(bs->srcAccess == vk::AccessFlagBits2::eNone);
}

TEST_CASE("history 的两条反向用例：非 history 同形图仍被拒；history 但无人写也被拒") {
    // ① 同形态但 history=false → 必须报「read before write」（豁免只认 history，不是放行一切）
    const auto gOff = compileRenderGraph(historyGraph(/*history=*/false));
    CHECK_FALSE(gOff.has_value());
    CHECK(errOf(gOff).find("read") != std::string::npos);
    // ② history 但图里没有任何 pass 写它 → 永远读未初始化内存，只能编译期抓
    RgGraphDesc d;
    d.attachments = {swapchainAtt(), depthAtt(), historyAtt()};
    d.passes = {RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight,
        .state = "tonemap", .outputs = {colorOut("swapchain")}, .inputs = {sampleIn("hist")}}};
    const auto gNoWriter = compileRenderGraph(d);
    INFO(errOf(gNoWriter));
    CHECK_FALSE(gNoWriter.has_value());
    CHECK(errOf(gNoWriter).find("never written") != std::string::npos);
}

TEST_CASE("history 只能挂在 offscreen 上（swapchain/depth/depthOffscreen 声明历史 = 拒绝）") {
    // 只放这一个附件、零 pass：kind 校验在注册阶段就开火，不会被别的规则抢先/稀释。
    // 格式按各 kind 的合法值填（否则先撞「格式」那条 guard，测不到 history guard）。
    for (const auto [kind, format] : {std::pair{RgAttachmentKind::swapchain, "inherit"},
             {RgAttachmentKind::depth, "inherit"}, {RgAttachmentKind::depthOffscreen, "d32_sfloat"}}) {
        RgGraphDesc d;
        auto att = historyAtt("hist");
        att.kind = kind;
        att.format = format;
        if (kind == RgAttachmentKind::depthOffscreen)
            att.extent = {1024u, 1024u};
        d.attachments = {att};
        const auto g = compileRenderGraph(d);
        INFO("kind=" << static_cast<int>(kind) << " err=" << errOf(g));
        CHECK_FALSE(g.has_value());
        CHECK(errOf(g).find("history") != std::string::npos);
    }
    // 反向配对：同一条声明挂到 offscreen 上必须通过（否则上面三条可能只是图本身非法）
    CHECK(compileRenderGraph(historyGraph(/*history=*/true)).has_value());
}

TEST_CASE("taa plan 产物形状（aa.taa）：两附件 + taa pass 插在 tonemap 前 + 消费者输入改写 + 帧末 commit") {
    // 图形态 = 两条路线的公共骨架：opaque 写 depth+scene_hdr，tonemap 采 scene_hdr 写 swapchain
    // ⚠ P2-c 第二半（长程计划 §7 T7b1）起入口 = `applyPlanned(d, "aa.taa")`（`planTaa` 算 ops +
    //   `applyFeaturePlan` 落图；旧 `decorateTaaPass` 的定义与声明都已删）。下面**每条**形状判据
    //   原样保留，只有「落图成功」的表达方式从 `REQUIRE(返回 true)` 换成 `REQUIRE_FALSE(被拒绝)`。
    RgGraphDesc d;
    d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("scene_hdr", "rgba16_sfloat")};
    d.passes = {
        RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
            .drawSource = "opaque", .outputs = {colorOut("scene_hdr"), depthOut("depth")}},
        RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
            .outputs = {colorOut("swapchain")}, .inputs = {sampleIn("scene_hdr")}},
    };
    REQUIRE_FALSE(applyPlanned(d, "aa.taa").refused());

    // 附件：taa_out（普通 offscreen）+ taa_hist（history）
    const auto histIt = std::ranges::find(d.attachments, std::string{kTaaHistName},
        &RgAttachmentDesc::name);
    const auto outIt = std::ranges::find(d.attachments, std::string{kTaaOutName},
        &RgAttachmentDesc::name);
    REQUIRE(histIt != d.attachments.end());
    REQUIRE(outIt != d.attachments.end());
    CHECK(histIt->history == true);   // 变异红线：漏 history → 编译期即被「读先于写」打死
    CHECK(outIt->history == false);
    CHECK(histIt->format == std::string{kTaaFormat});

    // pass 序：taa 紧邻 tonemap 之前，帧末是 taa_commit(blit)
    size_t taaIdx = d.passes.size(), toneIdx = d.passes.size();
    for (size_t i = 0; i < d.passes.size(); ++i) {
        if (d.passes[i].name == kTaaPassName) taaIdx = i;
        if (d.passes[i].state == "tonemap") toneIdx = i;
    }
    REQUIRE(taaIdx != d.passes.size());
    CHECK(taaIdx + 1 == toneIdx);     // 变异红线：插到 tonemap 之后 → 滤波结果上不了屏
    CHECK(d.passes[taaIdx].kind == RgPassKind::drawLight);
    CHECK(d.passes[taaIdx].state == "taa");
    CHECK(d.passes.back().kind == RgPassKind::blit);
    CHECK(d.passes.back().name == std::string{kTaaCommitPassName});

    // taa pass 的输入 = 成片 + 深度 + 历史；输出 = taa_out
    const auto& taa = d.passes[taaIdx];
    REQUIRE(taa.outputs.size() == 1);
    CHECK(taa.outputs[0].attachment == std::string{kTaaOutName});
    for (std::string_view want : {"scene_hdr", "depth", "taa_hist"}) {
        const bool has = std::ranges::any_of(taa.inputs,
            [&](const RgPassAttachment& a) { return a.attachment == want && a.usage == RgUsage::sampleRead; });
        INFO(want);
        CHECK(has);
    }
    // 消费者的色输入被改写成 taa_out，且**不再**直接读 scene_hdr
    const auto& tone = d.passes[toneIdx];
    CHECK(std::ranges::any_of(tone.inputs,
        [&](const RgPassAttachment& a) { return a.attachment == std::string{kTaaOutName}; }));
    CHECK_FALSE(std::ranges::any_of(tone.inputs,
        [&](const RgPassAttachment& a) { return a.attachment == "scene_hdr"; }));

    // 整图能编译（阳性锚点：装饰产物必须自洽，任何一处形状错这里就红）
    const auto g = compileRenderGraph(d);
    INFO(errOf(g));
    REQUIRE(g.has_value());
    // 历史图帧首 barrier 提档（装饰产物真的拿到了跨帧依赖，而不只是"图里有这附件"）
    const RgPassPlan* compiledTaa = nullptr;
    for (const auto& p : g->passes)
        if (p.name == kTaaPassName) compiledTaa = &p;
    REQUIRE(compiledTaa != nullptr);
    const auto* b = barrierFor(*compiledTaa, slotOf(*g, std::string{kTaaHistName}));
    REQUIRE(b != nullptr);
    CHECK(b->srcStage == vk::PipelineStageFlagBits2::eAllCommands);
    CHECK(b->srcAccess == vk::AccessFlagBits2::eMemoryWrite);
}

TEST_CASE("批 13.6：AO 施加点搬进 taa pass ⟹ 必须声明 ao 输入，且不得抢走「首个色附件」锚点") {
    // 【为什么这条值得单测】AO 在 taa pass 内施加 ⟹ 本 pass 开始**采样** ao 附件。图里少声明
    // 这条边 = 编译器不生成 ColorAttachmentOptimal → ShaderReadOnly 的布局转换 ⟹ 症状只在
    // 真机 VVL 上出现（无设备单测子集抓不到），所以这条边得由单测钉住。
    // 【另一半风险更阴】ao 附件也是**色**附件，而 picking / highlight / taa 三处装饰都按
    // 「首个 sampleRead 色附件」反查场景色（`sampledColorName`，定义 render_graph_facts.cppm）
    // ⟹ ao 一旦排到 scene_hdr 前面，高亮 pass 会把 AO 图当场景色去写 = 画面直接花掉。
    auto build = [](bool withAo) {
        RgGraphDesc d;
        d.attachments = {swapchainAtt(), depthAtt(),
            offscreenAtt("scene_hdr", "rgba16_sfloat")};
        if (withAo)
            d.attachments.push_back(offscreenAtt("ao"));  // r8_unorm = kAoFormat
        d.passes = {
            RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
                .drawSource = "opaque", .outputs = {colorOut("scene_hdr"), depthOut("depth")}},
        };
        if (withAo)
            d.passes.push_back(RgPassDesc{.name = "ao", .kind = RgPassKind::drawLight,
                .state = "ao", .outputs = {colorOut("ao")}, .inputs = {sampleIn("depth")}});
        d.passes.push_back(RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight,
            .state = "tonemap", .outputs = {colorOut("swapchain")},
            .inputs = {sampleIn("scene_hdr")}});
        return d;
    };
    auto firstColorOf = [](const RgPassDesc& p) -> std::string {
        for (const auto& a : p.inputs)
            if (a.usage == RgUsage::sampleRead && a.attachment != "depth")
                return a.attachment;
        return {};
    };

    RgGraphDesc d = build(/*withAo=*/true);
    REQUIRE_FALSE(applyPlanned(d, "aa.taa").refused());
    const auto it = std::ranges::find(d.passes, std::string{kTaaPassName}, &RgPassDesc::name);
    REQUIRE(it != d.passes.end());

    // ① 阳性锚点：taa pass 采 ao。删掉 planTaa 里那条 ao 输入（`hasAttachment(desc, kAoName)`
    //    那个分支）→ 本行红。
    CHECK(std::ranges::any_of(it->inputs, [&](const RgPassAttachment& a) {
        return a.attachment == std::string{kAoName} && a.usage == RgUsage::sampleRead; }));
    // 变异红线：删掉 AO 输入声明 → ① 红（真机表现 = 采样未转布局，VVL 报 VUID-VkCmdDraw*）
    // ② 锚点顺序：首个 sampleRead 色附件**仍是** scene_hdr。
    // 变异红线：把 AO 排到 inputs 首位 → 本行红（真机表现 = 高亮/装饰锚到 AO 图上，画面花）
    CHECK(firstColorOf(*it) == "scene_hdr");
    // 且 AO 排在深度之后、历史之前（输入序 = barrier 发射序：AO 是本帧刚写的色附件）
    const auto idxOf = [&](std::string_view n) {
        size_t i = 0;
        for (; i < it->inputs.size(); ++i)
            if (it->inputs[i].attachment == n) break;
        return i;
    };
    CHECK(idxOf("depth") < idxOf(std::string_view{kAoName}));
    CHECK(idxOf(std::string_view{kAoName}) < idxOf(std::string_view{kTaaHistName}));

    // ③ 反向配对：**没有** ao 附件的图形态不得凭空声明它（漏了存在性判断 → 这里会拿到一条
    // 指向不存在附件的输入；而"无 ao 图仍能编译"这条 guard 若写成"永远不加 AO"也会让 ① 红）
    RgGraphDesc d2 = build(/*withAo=*/false);
    REQUIRE_FALSE(applyPlanned(d2, "aa.taa").refused());
    const auto it2 = std::ranges::find(d2.passes, std::string{kTaaPassName}, &RgPassDesc::name);
    REQUIRE(it2 != d2.passes.end());
    CHECK_FALSE(std::ranges::any_of(it2->inputs,
        [&](const RgPassAttachment& a) { return a.attachment == std::string{kAoName}; }));

    // ④ 整图编译通过（阳性锚点：装饰产物自洽，布局链推得出来）
    const auto g = compileRenderGraph(d);
    INFO(errOf(g));
    REQUIRE(g.has_value());
}

TEST_CASE("taa plan 的图形态拒绝：没有「写 swapchain 且采色」的 pass → missingRole（anchor=sceneColor）且不动图") {
    // offscreen DIAG 变体用 blit 上屏（transferRead ≠ sampleRead）→ 不支持。
    // 🔴 入口换成 plan/ops（T7b1）后本档从「`return false`」升级为**带码的结构化拒绝**：
    //   `planTaa` 的这条判点是 `missingRole` + anchor `sceneColor`（消息由码生成 ⟹ 码不许写错，
    //   否则装配层会把人支去查错的东西 —— 债-129 S3-C 的纪律）。
    // 反向配对：加一个采色写 swapchain 的 pass 就必须落图成功（否则这条门槛可能是恒 false）。
    RgGraphDesc d;
    d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("scene_rt", "rgba16_sfloat")};
    d.passes = {
        RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
            .drawSource = "opaque", .outputs = {colorOut("scene_rt"), depthOut("depth")}},
        RgPassDesc{.name = "composite", .kind = RgPassKind::blit,
            .outputs = {RgPassAttachment{.attachment = "swapchain", .usage = RgUsage::transferWrite}},
            .inputs = {RgPassAttachment{.attachment = "scene_rt", .usage = RgUsage::transferRead}}},
    };
    const size_t attsBefore = d.attachments.size();
    const size_t passesBefore = d.passes.size();
    const auto refusal = applyPlanned(d, "aa.taa");
    CHECK(refusal.code == RgRefusalCode::missingRole);
    CHECK(refusal.feature == "aa.taa");
    CHECK(refusal.anchor == "sceneColor");   // 点名缺的是哪个角色（装配层的消息由码 + anchor 生成）
    CHECK(refusal.refused());
    CHECK(d.attachments.size() == attsBefore);   // 失败路径不得留下半成品附件
    CHECK(d.passes.size() == passesBefore);      // 也不得留下半个 pass

    d.passes.push_back(RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight,
        .state = "tonemap", .outputs = {colorOut("swapchain")}, .inputs = {sampleIn("scene_rt")}});
    const size_t passesWithConsumer = d.passes.size();
    const size_t attsWithConsumer = d.attachments.size();
    CHECK_FALSE(applyPlanned(d, "aa.taa").refused());
    // 阳性配对不只是"没被拒"：真落了图才说明这条门槛不是恒拒（两附件 + taa + 帧末 commit）
    CHECK(d.attachments.size() == attsWithConsumer + 2);
    CHECK(d.passes.size() == passesWithConsumer + 2);
}

/**
 * 批 14.5 第三批：AO 施加专用 pass 的装饰产物。
 *
 * 【为什么这条值得单测】本 pass 一落地就同时踩两条既有纪律的刀刃：
 *  ① 它**采样** ao 附件 ⟹ 图里少声明这条边 = 编译器不生成 ColorAttachment→ShaderReadOnly
 *     转换，症状只在真机 VVL 上出现（无设备单测子集抓不到）。同 taa plan 挂 ao
 *     输入那条教训（本文件上方）。
 *  ② ao 也是**色**附件，而所有装饰都按「首个 sampleRead 色附件」反查场景色 ⟹ ao 一旦排到
 *     成片前面，后续装饰会把 AO 图当场景色去写 = 画面直接花掉。
 * 外加本 pass 独有的第三条：它存在的意义就是「AO 只施一次」，所以**跳过条件比产物更需要
 * 钉**——跳过条件失效的后果（AO 乘两次）是画面整体变暗，肉眼容易被当成"材质变暗了"放过。
 */
TEST_CASE("ao_apply plan 产物形状：ao_applied 附件 + pass 插在 tonemap 前 + 消费者改写 + 无帧末 copy") {
    auto build = []() {
        RgGraphDesc d;
        d.attachments = {swapchainAtt(), depthAtt(),
            offscreenAtt("scene_hdr", "rgba16_sfloat"), offscreenAtt("ao")};
        d.passes = {
            RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
                .drawSource = "opaque", .outputs = {colorOut("scene_hdr"), depthOut("depth")}},
            RgPassDesc{.name = "ao", .kind = RgPassKind::drawLight, .state = "ao",
                .outputs = {colorOut("ao")}, .inputs = {sampleIn("depth")}},
            RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
                .outputs = {colorOut("swapchain")},
                .inputs = {sampleIn("scene_hdr"), sampleIn("ao")}},
        };
        return d;
    };

    RgGraphDesc d = build();
    const size_t passesBefore = d.passes.size();
    // 🔴 入口 = `applyPlanned`（`featurePlanFunction("ao_apply")` → `planAoApply` + `applyFeaturePlan`）。
    //   旧 `decorateAoApplyPass` 已随长程计划 §7 T7b2b2 退场（定义 + 主接口声明 + allowlist 条目
    //   同批删除），下面每条断言钉的还是**原契约**，只是换了入口。
    REQUIRE_FALSE(applyPlanned(d, "ao_apply").refused());

    // ① 附件：offscreen + rgba16_sfloat，且**不是** history（本 pass 不跨帧；误标 history
    //    会在帧首多一条 AllCommands barrier，且语义上假装自己是历史图）
    const auto att = std::ranges::find(d.attachments, std::string{kAoAppliedName},
        &RgAttachmentDesc::name);
    REQUIRE(att != d.attachments.end());
    CHECK(att->kind == RgAttachmentKind::offscreen);
    CHECK(att->format == std::string{kAoAppliedFormat});
    CHECK_FALSE(att->history);

    // ② pass 位置在 tonemap **之前**（AO 必须在消费者之前施加；插在之后 = 白插一 pass）
    const auto passIt = std::ranges::find(d.passes, std::string{kAoApplyPassName}, &RgPassDesc::name);
    REQUIRE(passIt != d.passes.end());
    const auto toneIt = std::ranges::find(d.passes, std::string{"tonemap"}, &RgPassDesc::name);
    REQUIRE(toneIt != d.passes.end());
    CHECK(passIt < toneIt);
    CHECK(passIt->state == std::string{kAoApplyPassName});

    // ③ 输入序（= barrier 发射序）：成片在前、ao 在后。
    // 变异红线：把两条 inputs 调换 → 本段红（真机表现 = 后续装饰把 AO 图认成场景色）
    REQUIRE(passIt->inputs.size() == 2);
    CHECK(passIt->inputs[0].attachment == "scene_hdr");
    CHECK(passIt->inputs[0].usage == RgUsage::sampleRead);
    CHECK(passIt->inputs[1].attachment == std::string{kAoName});
    CHECK(passIt->inputs[1].usage == RgUsage::sampleRead);
    // 变异红线：删掉 ao 输入声明 → 上面 inputs.size() 与 [1] 两行红（真机 = 采样未转布局）

    // ④ 消费者的色输入换成 ao_applied，且**不再**直接读 scene_hdr
    //   （不改写 = tonemap 仍吃未乘 AO 的成片，而施加点标志已置真 ⟹ AO 一次都不施加）
    CHECK(std::ranges::any_of(toneIt->inputs,
        [&](const RgPassAttachment& a) { return a.attachment == std::string{kAoAppliedName}; }));
    CHECK_FALSE(std::ranges::any_of(toneIt->inputs,
        [&](const RgPassAttachment& a) { return a.attachment == "scene_hdr"; }));

    // ⑤ **只多一个 pass**：本装饰没有帧末 copy（不跨帧，与 taa plan 的关键差别）
    CHECK(d.passes.size() == passesBefore + 1);

    // ⑥ 整图能编译（阳性锚点：装饰产物必须自洽，任何一处形状错这里就红）
    const auto g = compileRenderGraph(d);
    INFO(errOf(g));
    REQUIRE(g.has_value());
    // ⑦ 图真的承认了这两条写→读边（不只是"图里有这附件"）：ao_apply 读 ao、tonemap 读
    //    ao_applied，两者的 newLayout 都必须是 ShaderReadOnly。
    // 变异红线：把 usage 从 sampleRead 写成别的 → 本段红（真机 = 采样 COLOR_ATTACHMENT 布局）
    const RgPassPlan* compiled = nullptr;
    for (const auto& p : g->passes)
        if (p.name == kAoApplyPassName) compiled = &p;
    REQUIRE(compiled != nullptr);
    const auto* bAo = barrierFor(*compiled, slotOf(*g, std::string{kAoName}));
    REQUIRE(bAo != nullptr);
    CHECK(bAo->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
    // srcAccess 取的是**上一条使用者**的 access（帧内写→读），ao 的上一条 = ao pass 的
    // colorWrite ⟹ eColorAttachmentWrite。别抄成 eMemoryWrite——那是 history 附件跨
    // submission 才有的分支（见 planBarrier 的帧间分析注释）。
    CHECK(bAo->srcAccess == vk::AccessFlagBits2::eColorAttachmentWrite);
    const RgPassPlan* compiledTone = nullptr;
    for (const auto& p : g->passes)
        if (p.name == "tonemap") compiledTone = &p;
    REQUIRE(compiledTone != nullptr);
    const auto* bApplied = barrierFor(*compiledTone, slotOf(*g, std::string{kAoAppliedName}));
    REQUIRE(bApplied != nullptr);
    CHECK(bApplied->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
}

TEST_CASE("ao_apply plan 两条拒绝（债-129 S3-A：原「无 ao 附件」一档已换成「照插」）"
          "：taa 在图里 → orderConflict / 无采色上屏 pass → missingRole，两者都不动图") {
    auto build = [](bool withAo) {
        RgGraphDesc d;
        d.attachments = {swapchainAtt(), depthAtt(),
            offscreenAtt("scene_hdr", "rgba16_sfloat")};
        if (withAo)
            d.attachments.push_back(offscreenAtt("ao"));
        d.passes = {
            RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
                .drawSource = "opaque", .outputs = {colorOut("scene_hdr"), depthOut("depth")}},
        };
        if (withAo)
            d.passes.push_back(RgPassDesc{.name = "ao", .kind = RgPassKind::drawLight,
                .state = "ao", .outputs = {colorOut("ao")}, .inputs = {sampleIn("depth")}});
        d.passes.push_back(RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight,
            .state = "tonemap", .outputs = {colorOut("swapchain")},
            .inputs = {sampleIn("scene_hdr")}});
        return d;
    };
    auto unchanged = [](const RgGraphDesc& d, size_t a, size_t p) {
        CHECK(d.attachments.size() == a);   // 失败路径不得留下半成品附件
        CHECK(d.passes.size() == p);
    };

    // ①【最重要的一条】taa 在图里 ⟹ 不落图。**这就是「AO 只施一次」的护栏**：AO 施加点在
    //   taa.frag 里（批 13.6），再插本 pass = 乘两次 = 遮蔽处全黑。
    //   用真实的落图次序复现（装配层就是先落 taa plan 再落 ao_apply plan），比手搓图更硬。
    // 🔴 【入口为什么选 `applyPlanned` 而不是 `adoptForTest`】这条互斥判点**住在 `planAoApply`
    //   本体**（`hasPass(kTaaPassName)`），与 ssr / velocity 那两枚的「taa 已在图里」**不同轴**：
    //   那两枚拒的是**次序**（不住 plan，只有 `adoptFeature` → `checkAdoptionOrder` 拦得到，
    //   见上面 §7 T7a 那节的两条入口分工），本条拒的是**互斥**（AO 施加点只能有一个，与图里
    //   怎么排无关）⟹ 它从两条入口都拦得到，而**测的对象是 plan 自己**，就用最直接的 plan 入口。
    //   ao_apply 的**目录**覆盖面（`ao_apply.after` 那三格边）由 `tests/test_render_graph_order.cppm`
    //   的矩阵钉，不在此重复。
    //   变异红线：删掉 `planAoApply` 开头那个 taa 判点 → 本行红
    //   （真机表现 = 开 TAA 后 AO 边缘明显发黑，容易被误读成"材质变暗"）。
    {
        RgGraphDesc d = build(/*withAo=*/true);
        REQUIRE_FALSE(applyPlanned(d, "aa.taa").refused());  // 前置条件：taa 真在图里
        const size_t a = d.attachments.size(), p = d.passes.size();
        const auto refusal = applyPlanned(d, "ao_apply");
        CHECK(refusal.code == RgRefusalCode::orderConflict);
        CHECK(refusal.feature == "ao_apply");
        CHECK(refusal.anchor == "aa.taa");  // 点名是谁占了 AO 施加点（装配层的消息由码 + anchor 生成）
        CHECK(refusal.refused());
        unchanged(d, a, p);
    }

    // ② 🔴 债-129 S3-A **换契约**（原「无 ao 附件 ⟹ 不插」的 A 类自我审查已删）：
    //   图里没有 ao 附件时**照插**，判定交回 compileRenderGraph —— 它会报
    //   `references unknown attachment 'ao'`（正确的硬失败），而不是旧行为「warn + AO 施加
    //   点静默退回 tonemap 内」。compile 侧的硬失败判据（含消息点名附件名 + 三档存在性）
    //   由下面「债-129 S3-A 新契约（ao_apply）」那组用例逐条钉；本档只钉 plan 这一半：
    //   不拒绝 + 真动了图（`planAoApply` 同样**不**自查缺附件，与旧装饰器一字未改的同一条契约）。
    //   变异红线：给 plan 加回 hasAo 那条早退（改成 missingRole）→ 本行红（退回"静默不生效"）。
    {
        RgGraphDesc d = build(/*withAo=*/false);
        const size_t a = d.attachments.size(), p = d.passes.size();
        CHECK_FALSE(applyPlanned(d, "ao_apply").refused());
        CHECK(d.attachments.size() == a + 1);  // 照插 = 多一张 ao_applied
        CHECK(d.passes.size() == p + 1);       //      + 一个 ao_apply pass
    }

    // ③ 没有「写 swapchain 且采色」的 pass（offscreen DIAG 变体走 blit）⟹ 无锚点，拒。
    //   ⚠ 本档与 ① 都是**不动图**的拒绝（锚点 / 互斥两类判点），断言原样保留；迁移后**多**钉了
    //     拒绝码 / feature / anchor 三格（旧入口那里只有一个 `return false`）。
    {
        RgGraphDesc d;
        d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("scene_rt", "rgba16_sfloat"),
            offscreenAtt("ao")};
        d.passes = {
            RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
                .drawSource = "opaque", .outputs = {colorOut("scene_rt"), depthOut("depth")}},
            RgPassDesc{.name = "composite", .kind = RgPassKind::blit,
                .outputs = {RgPassAttachment{.attachment = "swapchain", .usage = RgUsage::transferWrite}},
                .inputs = {RgPassAttachment{.attachment = "scene_rt", .usage = RgUsage::transferRead}}},
        };
        const size_t a = d.attachments.size(), p = d.passes.size();
        const auto refusal = applyPlanned(d, "ao_apply");
        CHECK(refusal.code == RgRefusalCode::missingRole);
        CHECK(refusal.feature == "ao_apply");
        CHECK(refusal.anchor == "sceneColor");  // 与 ① 分得开（两种失败不许塌进同一个码）
        unchanged(d, a, p);
    }

    // ④ 阳性配对：两条拒绝条件（①互斥 / ③锚点）都不命中时必须落得成
    //   （防上面两条门槛被写成"恒拒"）
    {
        RgGraphDesc d = build(/*withAo=*/true);
        CHECK_FALSE(applyPlanned(d, "ao_apply").refused());
    }
}

// ============================================================================
// SSR 骨架图（批 15.1 建、批 15.3 子步 B 起 = 双 pass）的三种 G-buffer 档位
// —— 四组判据用例整组挪到下面「P2-c 第一半（§7 T7a）：SSR」那节（那里要用文件后半
// 才定义的 `applyPlanned` / `adoptForTest` 帮助函数），本处只留造图的那几行
// ============================================================================
//
// 15.3B 形状 = **两附件两 pass**：trace（半分辨率 march，写 premultiplied ssr_trace）+
// apply（全分辨率模糊加法，写 ssr_applied）。图侧契约就是全部判据：两 pass 插在
// 上屏消费者之前（trace 紧邻 apply 前）、色输入链 scene_hdr → ssr_applied → 消费者、
// G-buffer/深度读边**声明进图**（15.1 后半 (a)：不声明则真 shader 采样它们的布局保证
// 来自"没人中途写它"的巧合）。断言里的附件名写**字面量**（不 import gbuffer_contract
// 常量）——断言独立于实现，常量漂了测试要红。

namespace {

/** ssr 骨架图的 G-buffer 配置档（跳过条件「契约表全体存在」的三种存在形态）。 */
enum class SsrGBufferMode {
	none,     // 无任何 G-buffer 附件（= 非 deferred 图形态）
	partial,  // 只有 gbuffer_position（= 前半旧判据会放行、后半必须跳过的半张契约表）
	full,     // 契约表全部 5 通道（= deferred 图形态）
};

/**
 * ssr 装饰适用的图骨架 = taa/ao_apply 用例同款 + 按 mode 配 G-buffer 契约表。
 * 附件名/格式写**字面量**（镜像 kGBufferAttachments 现值，断言独立于实现）。
 * full 档里 opaque 顺带写全部通道（镜像真实 geometry pass）——ssr 的 G-buffer 读边
 * 要求「先写后读」，不写它们骨架图编译不过。
 */
RgGraphDesc ssrSkeletonGraph(SsrGBufferMode mode) {
	RgGraphDesc d;
	d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("scene_hdr", "rgba16_sfloat")};
	RgPassDesc opaque{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
		.drawSource = "opaque", .outputs = {colorOut("scene_hdr"), depthOut("depth")}};
	auto addGBuffer = [&](std::string name, std::string format) {
		d.attachments.push_back(offscreenAtt(name, std::move(format)));
		opaque.outputs.push_back(colorOut(std::move(name)));
	};
	if (mode == SsrGBufferMode::partial)
		addGBuffer("gbuffer_position", "rgba32_sfloat");
	if (mode == SsrGBufferMode::full) {
		addGBuffer("gbuffer_albedo", "rgba8_srgb");
		addGBuffer("gbuffer_normal", "rg16_snorm");
		addGBuffer("gbuffer_position", "rgba32_sfloat");
		addGBuffer("gbuffer_metalrough", "rgba8_unorm");
		addGBuffer("gbuffer_emissive", "rgba16_sfloat");
	}
	d.passes = {std::move(opaque),
		RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
			.outputs = {colorOut("swapchain")}, .inputs = {sampleIn("scene_hdr")}}};
	return d;
}

size_t passIndexOf(const RgGraphDesc& d, std::string_view name) {
	for (size_t i = 0; i < d.passes.size(); ++i)
		if (d.passes[i].name == name)
			return i;
	return d.passes.size();
}

}  // namespace

// ============================================================================
// 前向点光硬阴影 + 接触阴影（P2-b 起改喂 plan/ops）
// ============================================================================
//
// ⚠ 2026-12-08 长程计划 §7 T6：`decoratePointShadowPass` / `decorateContactShadowPass` 两枚旧
// 装饰器已退场（`rgl/` 内零生产调用者，图拓扑只由 `featurePlanFunction` + `applyFeaturePlan`
// 决定）。它们的「产物形状 + 跳过条件 + 幂等」三组用例因此**整组挪到下面** `applyPlanned`
// 帮助函数之后（新入口要用那份帮助函数），段头写着迁移前后的对照，判据没有缩水。

// ============================================================================
// 债-129 S3-A：装饰器不再自查「缺输入附件」（A 类跳过条件已删）
// ============================================================================
//
// 【本刀改的契约】旧的 taa / velocity / ssr 三枚装饰器（`decorateTaaPass` / `decorateVelocityPass`
// / `decorateSsrPass`，三枚都已退场）原来各有一条 `if (!depthAtt) return false;`、
// 已退场的 `decorateAoApplyPass` 原来有一条 `if (!hasAo) return false;`。
// 四条全删：装饰器不再替 compile 做它本来就会做的判断。
// ⚠ P2-a（2026-12-08）起 velocity、P2-c 第一半（同日）起 ssr、第二半（同日，§7 T7b1）起 taa、
//   第三半（同日，§7 T7b2b2）起 ao_apply 四枚旧装饰器已退场，本组它们的用例改喂
//   `applyPlanned(d, "velocity" | "ssr" | "aa.taa" | "ao_apply")` —— 契约不变：plan 同样**不**自查缺附件，
//   借不到前驱写者时引用规范名，判定交回 compile。
//
// 【为什么删】旧 skip 自述的理由是「怕装饰出引用不存在附件的 pass（编译期错误，图起不来）
// ⟹ 跳过比悬空引用保守」。但**编译错误正是本项目要的**（AGENTS §项目哲学 4：让错的东西
// 编不过 > 让错的东西被看见），而 skip 的实际行为 = main_impl 打一条 warn 然后**降级继续跑**
// = 该能力静默不生效 = 债-129 的病本体。「怕编译错误」不该成为不申报的理由。
//
// 【新契约】缺附件时装饰器**照插**，判定交回 compileRenderGraph（rgl/render_graph_impl.cppm
// 的 `validatePassRef`）。它对「引用了不该引用的东西」有**两条**独立拒绝路径，本组逐条钉：
//  ① 名不在附件表 → `references unknown attachment 'X'`；
//  ② 名在表里、但本 pass 之前无人写过它 → `reads 'X' before any write in the frame`。
// 两档都测是因为只测 ① 会漏掉一类变异：把回落名改成图里**恰好存在但插入点前没人写**的名字
// ——它躲得过 ①，躲不过 ②。
//
// 【每条判据都配阳性锚点】同一张骨架把附件与写者补齐后 compileRenderGraph **必须成功**。
// 没有它，失败侧可能只是因为骨架图本来就编译不过而"绿"（本文件头 ① 类反向用例的纪律）。
//
// 🔴 **本组不含 `contact_shadow.ss`**（2026-12-08 裁决，别照着本组去"修好"那条拒绝）：那四枚照插
// 之后 compile **看得见**那条声明过的引用，所以能报；ss 档是连 depth 的**名字**都反查不到，照插
// 只会让图上少一条输入，compile 对这种图完全放行 ⟹ 它按不变量 5 在 plan 阶段就拒
// （用例 → 本文件「contact_shadow.ss 借不到前驱 depth 写者」那条）。

namespace {

/** 缺输入附件的三档存在性（段头 ① / ② / 阳性锚点）。 */
enum class MissingAtt {
	missing,   // 附件名根本不在表里 → 拒绝路径 ①
	unwritten, // 名在表里但插入点之前无人写 → 拒绝路径 ②
	present,   // 附件 + 写者齐备 → compile 必须成功（阳性锚点）
};

/**
 * 「借 depth」的三个装饰器（taa / velocity / ssr）共用骨架：opaque 写 scene_hdr（+ 按档写
 * depth），tonemap 采 scene_hdr 写 swapchain（= 三个装饰器共用的锚点判据命中点）。
 *
 * ⚠ `withGBuffer` = ssr 那组必须为真：它的跳过条件 3（G-buffer 契约表全体存在 = D 类）按
 * 裁决**原样保留**，不给全表则装饰器根本走不到 depth 那一步，本组判据会空转。G-buffer 五
 * 通道由 opaque 全写 —— trace pass 的 inputs 里 G-buffer **排在 depth 之前**，它们若先报
 * 「读前置」就会遮住本组要钉的 depth 那条消息。
 */
RgGraphDesc depthPresenceGraph(MissingAtt mode, bool withGBuffer) {
	RgGraphDesc d;
	d.attachments = {swapchainAtt(), offscreenAtt("scene_hdr", "rgba16_sfloat")};
	if (mode != MissingAtt::missing)
		d.attachments.push_back(depthAtt());
	RgPassDesc opaque{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
		.drawSource = "opaque", .outputs = {colorOut("scene_hdr")}};
	if (mode == MissingAtt::present)
		opaque.outputs.push_back(depthOut("depth"));
	auto addGBuffer = [&](std::string name, std::string format) {
		d.attachments.push_back(offscreenAtt(name, std::move(format)));
		opaque.outputs.push_back(colorOut(std::move(name)));
	};
	if (withGBuffer) {
		addGBuffer("gbuffer_albedo", "rgba8_srgb");
		addGBuffer("gbuffer_normal", "rg16_snorm");
		addGBuffer("gbuffer_position", "rgba32_sfloat");
		addGBuffer("gbuffer_metalrough", "rgba8_unorm");
		addGBuffer("gbuffer_emissive", "rgba16_sfloat");
	}
	d.passes = {std::move(opaque),
		RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
			.outputs = {colorOut("swapchain")}, .inputs = {sampleIn("scene_hdr")}}};
	return d;
}

/**
 * ao_apply plan 的骨架（旧 `decorateAoApplyPass` 的同名夹具，该装饰器已随 §7 T7b2b2 退场）：
 * depth 恒备（plan 不借 depth，但它引用的 ao pass 要读 depth；
 * 且缺 depth 会让骨架图先报别的错，遮住 ao 那条消息），只切 ao 的三档存在性。
 */
RgGraphDesc aoPresenceGraph(MissingAtt mode) {
	RgGraphDesc d;
	d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("scene_hdr", "rgba16_sfloat")};
	if (mode != MissingAtt::missing)
		d.attachments.push_back(offscreenAtt("ao"));  // r8_unorm = kAoFormat
	d.passes = {RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
		.drawSource = "opaque", .outputs = {colorOut("scene_hdr"), depthOut("depth")}}};
	if (mode == MissingAtt::present)
		d.passes.push_back(RgPassDesc{.name = "ao", .kind = RgPassKind::drawLight,
			.state = "ao", .outputs = {colorOut("ao")}, .inputs = {sampleIn("depth")}});
	d.passes.push_back(RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight,
		.state = "tonemap", .outputs = {colorOut("swapchain")},
		.inputs = {sampleIn("scene_hdr")}});
	return d;
}

/**
 * compile 必须失败，且消息**点名到位**：哪个 pass + 哪条拒绝路径带上哪张附件。
 *
 * 🔴 附件名一律带**单引号**搜（`'ao'` 而不是 `ao`）：不带引号时 "ao" 会被同一条消息里的
 *    `ao_apply` / `ao_applied` 命中 ⟹ needle 恒真、变异自证第 3 条验不出东西。
 * 🔴 两条 needle 都不可省成「失败了」：骨架图本来就编译不过时，只断言失败的那条判据也绿。
 */
void expectCompileFailNaming(const RgGraphDesc& d, std::string_view passNeedle,
	std::string_view attNeedle) {
	const auto g = compileRenderGraph(d);
	// ⚠ 用文件既有惯例 INFO(errOf(g))：本构建的 doctest 在 modules 下把 std::string 打成
	//    字节数组、把 .c_str() 打成野指针，只有前者**保内容**（排变异时按 ASCII 解码消息）。
	INFO(errOf(g));
	CHECK_FALSE(g.has_value());
	if (!g.has_value()) {
		const std::string& msg = g.error().message;
		CHECK(msg.find(passNeedle) != std::string::npos);
		CHECK(msg.find(attNeedle) != std::string::npos);
	}
}

/** 阳性锚点：同一骨架补齐后 compile 必须成功（否则失败侧的判据是恒真的）。 */
void expectCompileOk(const RgGraphDesc& d) {
	// P3a2a：含 RTGI 的图会在编译期校验 `scene_tlas` 已在 AS 注册表里（装配层在真机上也
	// 先 registerAccelerationStructure 再装配 Renderer）。注册表进程级、幂等，放在这个
	// 编译夹具里 = 所有真编图的用例共用一处，不逐用例抄。
	registerAccelerationStructure(kSceneTlasResourceName);
	// P3a2c2：上一帧 TLAS ring 的逻辑名同理（2 槽由 RtAssembly 持有，图只按名声明）。
	registerAccelerationStructure(kSceneTlasPrevResourceName);
	// P3a2c1：DI 灯 buffer 同理（resource owner = Resources，规格字节数 1024 = 16×64；
	// 注册表进程级、幂等）。
	registerBufferAttachment(kDiLightBufferResourceName, [] { return vk::DeviceSize{1024}; });
	const auto g = compileRenderGraph(d);
	INFO(errOf(g));
	CHECK(g.has_value());
}

/** 一个 pass 里 `name` 这条输入的**下标**（没有 = npos）与出现次数。 */
size_t inputIndexOf(const RgPassDesc& p, std::string_view name) {
	for (size_t i = 0; i < p.inputs.size(); ++i)
		if (p.inputs[i].attachment == name)
			return i;
	return static_cast<size_t>(-1);
}

/**
 * 一张 ReSTIR 附件的**规格形状**判据（格式 / 缩放 / storage / history 四项一次查完）。
 *
 * 为什么做成一个函数而不是把四个 CHECK 在调用点写三遍：那三遍的**唯一**差别就是
 * `storage`/`history` 这两个 bool 的组合，而写三遍 ⟹ 有人改格式时只改一处。
 * 🔴 两个 bool 必须**成对**判（而不是只判 history）：`storageImage=false` 而 `history=true`
 * 是"写者是 blit"这一条契约的两面，只判一面就允许「hist 多给一枚 STORAGE usage」——
 * 那不会让本测试红，只会在启动期 `checkSpec` 的项数对账里红（离根因更远）。
 * @return false = 附件不在图里，或四项里任一项不符（调用点 CHECK 本返回值）
 */
bool restirAttachmentShape(const RgGraphDesc& d, std::string_view name, bool storage,
		bool history) {
	const auto att = std::ranges::find(d.attachments, std::string{name}, &RgAttachmentDesc::name);
	if (att == d.attachments.end())
		return false;
	return att->kind == RgAttachmentKind::offscreen
		&& att->format == std::string{kRtgiMomentFormat}
		&& att->format != std::string{kRtgiSignalFormat} && att->extentScale == kRestirScale
		&& att->storageImage == storage && att->history == history;
}

// ── P2-a（2026-12-08，长程计划 §7 T5）：velocity 旧装饰器退场后，本文件改吃 plan/ops 与目录入口 ──
//
// 【两条入口的分工，用例别选错】
//  - `applyPlanned` = `featurePlanFunction(id)` 算计划 + `applyFeaturePlan` 落图。**只管单特性的
//    图编辑与其锚点/重名/引用校验**，不看目录次序（旧 `decorateVelocityPass` 的行为用例迁移到这条）。
//    🔴 它住在**文件开头**那组通用夹具里（T7b1 搬的）：它只吃模块级那两个函数，而 taa 那几组用例
//    住在它上面（组 9），旧入口删掉后也要能用这条入口。
//  - `adoptForTest` = `adoptFeature`（目录生效判定 → `checkAdoptionOrder` → plan → 申报对账）。
//    🔴 **次序拒绝只在这条**：plan 里不判次序（旧的内联次序早退已随 §7 T9c 删除），
//    「taa / ao_apply 已在图里」由目录的 after/before + `checkAdoptionOrder` 裁决，
//    拒绝码 = `orderConflict`。
//
// 【为什么要一份"合法基准"runtime】`builtinIntent` 吃 RuntimeConfig，而出厂默认的 restir/nrd 门
// 是**开**的而 `rtgiRealtime` 关 ⟹ 整份状态非法（`report.selectionRefusal` 有值）⟹ 任何 adopt
// 都会先带回那份非法，本组想钉的次序码就永远看不到。所以显式关成合法组合（同
// `test_render_graph_feature_compiler.cppm` 的 `baseRuntime`），底座见 `legalBaseRuntime`。
// 🔴 底座之上还要**把被 adopt 的那枚开关打开**（`velocityRuntime` / `ssrRuntime`）：adopt 的
// 第一道门是生效判定，没开就只回 `featureNotActive`。P2-c 第一半（§7 T7a，ssr 退场）起本文件
// 有两枚这样的特性，环境按 id 选（`adoptEnvFor`），一份环境只服务一枚。

/**
 * 合法基准 runtime 的**公共底座**：restir / nrd 四道门显式关（出厂默认是开的而
 * `rtgiRealtime` 关 ⟹ 整份状态非法）。各特性在这份底座上只加自己那一格，
 * 免得每加一枚退到 plan 的特性就抄一遍 catalog/state 构造。
 */
RuntimeConfig legalBaseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestir = false;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiNrdShape = false;
	runtime.rtgiNrdSplitTail = false;
	runtime.rtgiSkyNee = false;
	return runtime;
}

/** 合法基准 + 速度场两枚按档位开（所有能力都可用：本组不考能力门，只考次序与锚点）。 */
RuntimeConfig velocityRuntime(bool objectMotion = true) {
	auto runtime = legalBaseRuntime();
	runtime.velocityField = true;
	runtime.velocityObjectMotion = objectMotion;
	return runtime;
}

/**
 * 合法基准 + ssr 生效（P2-c 第一半 / §7 T7a 加）。🔴 生效判定是 `adoptFeature` 的**第一道门**
 * （`featureActiveRefusal`）：runtime 没开它就只回 `featureNotActive`，本组要钉的
 * `orderConflict` 永远看不到 ⟹ 次序用例必须配一份"该特性确实生效"的 runtime。
 */
RuntimeConfig ssrRuntime() {
	auto runtime = legalBaseRuntime();
	runtime.ssrEnabled = true;
	return runtime;
}

/** 所有能力都可用（同上：本组不考能力门）。 */
RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/** `adoptFeature` 要的四个入参（一次造好，逐用例复用）。 */
struct AdoptEnv {
	RgFeatureCatalog catalog;
	RgGraphState state;
	RgCapability capability;
	RgResolutionReport report;
};

/** 由一份 runtime 造 adopt 环境（能力全开；非法组合的口径见 `legalBaseRuntime`）。 */
AdoptEnv makeAdoptEnv(const RuntimeConfig& runtime) {
	AdoptEnv env;
	env.catalog = builtinFeatureCatalog();
	env.state = builtinIntent(runtime, ShadowConfig{});
	env.capability = allCapabilities();
	env.report = resolve(env.state, env.catalog, env.capability);
	return env;
}

/**
 * 按特性 id 取「该特性已生效 + 其余门合法」的那份 adopt 环境。
 * ⚠ 一份环境只服务一枚特性：拿 velocity 的环境 adopt ssr 会先撞 `featureNotActive`。
 *   🔴 **本文件只登记"次序用例要吃 adopt 的那枚特性"**：T7b1 的 taa 没有在这里加行，因为本文件
 *   的 late 图夹具只要"taa 已在图里"这个**前置形态**（喂 `applyPlanned` 即可），被拒的是
 *   velocity / ssr 那两枚 adopt，不是 taa 自己。`aa.taa` 的目录入口另有两处覆盖：
 *   `test_render_graph_features.cppm` 的 provenance 组（`adoptFeature("aa.taa")` + 申报对账）与
 *   `test_render_graph_feature_compiler.cppm` 的 S3c 组（`compileFeatures` 落 taa 后再 adopt ssr
 *   撞 `orderConflict`）。ao_apply 自 §7 T7b2b2 退场后**也没有在本文件加行**：它的「taa 在图里」
 *   是住在 `planAoApply` 本体的**互斥**判点（本文件用 `applyPlanned` 就钉得到），而它的**目录**
 *   次序面（`ao_apply.after∋{ssr,velocity,velocity_skinned}`）由 `tests/test_render_graph_order.cppm`
 *   的矩阵整段承担。要在这里补 adopt 用例才需要加行，届时**不要**再抄一份 catalog/state 构造。
 */
const AdoptEnv& adoptEnvFor(std::string_view feature) {
	static const AdoptEnv velocityEnv = makeAdoptEnv(velocityRuntime());
	static const AdoptEnv ssrEnv = makeAdoptEnv(ssrRuntime());
	return feature == "ssr" ? ssrEnv : velocityEnv;
}

/** 走目录入口落图（次序拒绝 = `orderConflict` 只从这里出）。 */
RgRefusal adoptForTest(RgGraphDesc& desc, std::string_view feature) {
	const AdoptEnv& env = adoptEnvFor(feature);
	return adoptFeature(desc, env.catalog, env.state, env.report, feature);
}

}  // namespace

// ============================================================================
// P2-b（2026-12-08，长程计划 §7 T6）：接触阴影 / 点光硬阴影 —— plan 落图的形状与拒绝面
// ============================================================================
//
// 【迁移前后对照（判据不许缩水）】这两组原来直接调 `decorateContactShadowPass` /
// `decoratePointShadowPass`（函数连同主接口声明已删）。现在喂 `applyPlanned(desc, <feature id>)`
// = `featurePlanFunction(id)` + `applyFeaturePlan`。旧函数的每条承诺都还在，只是换了入口：
//  ① 附件形状（名字 / kind=offscreen / 格式；**断言里写字面量**而不是吃实现常量——常量漂了
//     测试要红。那张 RT 的格式同时被启动期 `ensureContactShadowSlot` / `ensurePointShadowSlot`
//     吃，两侧必须同源，测试不再跟着一起漂）；
//  ② pass 插在 deferred light **之前**（下标逐格对账）+ kind=drawLight + state=通道名 +
//     唯一输出 colorWrite，loadOp=clear / storeOp=store / **clear 1.0**（「无遮挡 = 全亮」这个
//     语义的零元：清 0 = 整屏直接光归零）；
//  ③ 给 light 的 inputs **末尾**追加一条 sampleRead：既有输入一条不少、次序一个不动。
//     🔴「末尾」的真正含义不是 `inputs.back()` 恰好是新边，而是**前面的原样**——新边排首位会让
//     下游 taa / ao_apply / ssr 装饰按「首个 sampleRead 色附件」把阴影图认成场景色（色附件
//     恒排首位那条纪律的反面）；
//  ④ 档差 = depth 那条 sampleRead 的有无（`contact_shadow.ss` 有、`contact_shadow.rt` 没有）
//     **加上**「ss 档顺手把前驱 depth 写者的 storeOp 补成 store、rt 档一个字节都不改」。
//     少/多的代价在真机上是两个方向：ss 少那条读边 = 采一张从未转到 SHADER_READ_ONLY 的图
//     （VVL 报布局不符）；rt 多那条 = 白搭一趟 barrier，还把「这条 pass 不读深度」从图上抹掉；
//  ⑤ 整图可编译（阳性锚点：①–④ 那些格可能钉的是一张本来就编译不过的废图）；
//  ⑥ 幂等：同一 plan 再走一次不拒绝、整图形状不变（旧函数那条「已装饰必须返回 true，返回
//     false = 调用方把『已经接好』读成『图不支持』而拒启动」的教训，现代表达 = 不拒绝）；
//  ⑦ 三条拒绝：缺 deferred light pass = `missingAnchor`；G-buffer 契约表不齐 = `missingRole`；
//     ss 档按角色反查不到前驱 depth 写者 = `missingRole`（anchor = "depth"）。旧函数这里只有
//     `return false`，什么也没说 ⟹ 迁移后**多**钉了拒绝码 / feature / anchor；
//  ⑧ 拒绝**不许改图**（用整图形状指纹对账，比只数附件/pass 数严：挪一位、多一条输入都红）。
//
// 🔴 ⑦ 的第三条与旧函数**不同源**（2026-12-08 裁决，不是照搬旧口径）：旧 `decorateContactShadowPass`
//   借不到 depth 时引用规范名 `depth` 照插、判定交回 compile（债-129 S3-A 那条换契约）。那条契约
//   成立的前提是「compile 看得见这条边」——taa / velocity / ssr / ao_apply 都照插了一条**声明过的**
//   引用，所以 compile 会报；而 ss 档连名字都反查不到，照插 = 图上少一条输入，compile 眼里这张图
//   完全合法 ⟹ 「这张图接不了 ss 档」被伪装成「接好了」，症状推迟到真机 VVL。按 §2 不变量 5
//   （不支持 = 结构化拒绝，没有 warn + 继续跑这一档）改成 plan 阶段拒。

namespace {

/** 某 pass 里第一条 depthWrite 输出（没有 = nullptr）。测试侧自建反查，不吃被测的查找函数。 */
const RgPassAttachment* depthOutput(const RgPassDesc& pass) {
	for (const auto& out : pass.outputs)
		if (out.usage == RgUsage::depthWrite)
			return &out;
	return nullptr;
}

/**
 * 「一附件 + 一全屏 pass + 给 light 末尾追加 sampleRead」三件套的共用形状判据。
 *
 * 为什么收成一份而不是三处各写一遍：三条调用（contact ss / contact rt / point rt）的形态只差
 * 两格（格式、要不要 depth 输入），写三遍的代价 = 有人改「末尾追加」或「clear 1.0」这条纪律时
 * 只改其中一处。
 * @param d 已落图的 desc
 * @param channelName pass 名 = state 名 = 附件名（这两枚通道都是这个同名单）
 * @param format 期望的附件格式（字面量，理由见段头 ①）
 * @param lightBefore 落图**前** light 的下标（插入后 light 后移一格）
 * @param lightInputsBefore 落图**前** light 的输入清单（按值抄，落图后逐条对回）
 * @param wantsDepth true = 该档该有 depth 那条 sampleRead（ss），false = 不该有（rt）
 */
void expectShadowPassShape(const RgGraphDesc& d, std::string_view channelName,
	std::string_view format, size_t lightBefore,
	const std::vector<RgPassAttachment>& lightInputsBefore, bool wantsDepth) {
	// ① 附件：只多一张，规格 = 契约
	const auto att = std::ranges::find(d.attachments, std::string{channelName},
		&RgAttachmentDesc::name);
	REQUIRE(att != d.attachments.end());
	CHECK(att->kind == RgAttachmentKind::offscreen);
	CHECK(att->format == format);

	// ② pass：插在 light 之前（light 因此后移一格）
	const size_t passIdx = passIndexOf(d, channelName);
	REQUIRE(passIdx != d.passes.size());
	CHECK(passIdx == lightBefore);
	const auto& pass = d.passes[passIdx];
	CHECK(pass.kind == RgPassKind::drawLight);
	CHECK(pass.state == std::string{channelName});
	REQUIRE(pass.outputs.size() == 1);
	CHECK(pass.outputs[0].attachment == std::string{channelName});
	CHECK(pass.outputs[0].usage == RgUsage::colorWrite);
	CHECK(pass.outputs[0].loadOp == RgLoadOp::clear);
	CHECK(pass.outputs[0].storeOp == RgStoreOp::store);
	CHECK(pass.outputs[0].clear.color[0] == 1.0f);  // 无遮挡 = 全亮的零元

	// ④ 档差：两条 G-buffer 输入恒在，depth 那条按档给，且**排在末尾**（段头 ③ 同一条纪律）
	const size_t wantInputs = wantsDepth ? 3u : 2u;
	REQUIRE(pass.inputs.size() == wantInputs);
	CHECK(pass.inputs[0].attachment == "gbuffer_position");
	CHECK(pass.inputs[1].attachment == "gbuffer_normal");
	if (wantsDepth) {
		CHECK(pass.inputs[2].attachment == "depth");
		CHECK(pass.inputs[2].usage == RgUsage::sampleRead);
	}
	CHECK(std::ranges::count_if(pass.inputs, [](const RgPassAttachment& in) {
		return in.attachment == "depth";
	}) == static_cast<int>(wantInputs - 2u));

	// ③ 消费者 light 此刻在 lightBefore + 1：既有输入一个不少、次序不动，新边排末尾。
	REQUIRE(d.passes[lightBefore + 1].name == "light");
	const auto& light = d.passes[lightBefore + 1];
	REQUIRE(light.inputs.size() == lightInputsBefore.size() + 1);
	for (size_t i = 0; i < lightInputsBefore.size(); ++i) {
		CHECK(light.inputs[i].attachment == lightInputsBefore[i].attachment);
		CHECK(light.inputs[i].usage == lightInputsBefore[i].usage);
	}
	CHECK(light.inputs.back().attachment == std::string{channelName});
	CHECK(light.inputs.back().usage == RgUsage::sampleRead);
}

}  // namespace

TEST_CASE("contact_shadow.ss plan 落图的形状（golden）：r8_unorm 附件 + pass 插在 light 之前 + 读 depth + light 末尾 sampleRead + 可编译 + 幂等") {
	auto d = deferredRenderGraphDesc();
	const size_t lightBefore = passIndexOf(d, "light");
	REQUIRE(lightBefore != d.passes.size());
	const auto lightInputsBefore = d.passes[lightBefore].inputs;
	REQUIRE_FALSE(applyPlanned(d, "contact_shadow.ss").refused());

	expectShadowPassShape(d, "contact_shadow", "r8_unorm", lightBefore, lightInputsBefore,
		/*wantsDepth=*/true);

	// ⑤ 阳性锚点 + ⑥ 幂等（`hasPass` 早退 ⟹ 空计划 ⟹ 不拒绝、不改图）
	const auto g = compileRenderGraph(d);
	INFO(errOf(g));
	REQUIRE(g.has_value());
	const auto shapeBefore = graphShape(d);
	CHECK_FALSE(applyPlanned(d, "contact_shadow.ss").refused());
	CHECK(graphShape(d) == shapeBefore);
}

TEST_CASE("contact_shadow.rt plan 落图的形状（golden）：与 ss 档同形，唯一差别 = **不读 depth**") {
	auto d = deferredRenderGraphDesc();
	const size_t lightBefore = passIndexOf(d, "light");
	REQUIRE(lightBefore != d.passes.size());
	const auto lightInputsBefore = d.passes[lightBefore].inputs;
	REQUIRE_FALSE(applyPlanned(d, "contact_shadow.rt").refused());

	// 段头 ④：rt 档那条 SPV 不采深度。
	expectShadowPassShape(d, "contact_shadow", "r8_unorm", lightBefore, lightInputsBefore,
		/*wantsDepth=*/false);

	const auto g = compileRenderGraph(d);
	INFO(errOf(g));
	REQUIRE(g.has_value());
	const auto shapeBefore = graphShape(d);
	CHECK_FALSE(applyPlanned(d, "contact_shadow.rt").refused());
	CHECK(graphShape(d) == shapeBefore);
}

TEST_CASE("point_shadows.rt plan 落图的形状（golden）：RGBA8 附件 + point_shadow pass 插在 light 之前 + light 末尾 sampleRead + 可编译 + 幂等") {
	auto d = deferredRenderGraphDesc();
	const size_t lightBefore = passIndexOf(d, "light");
	REQUIRE(lightBefore != d.passes.size());
	const auto lightInputsBefore = d.passes[lightBefore].inputs;
	REQUIRE_FALSE(applyPlanned(d, "point_shadows.rt").refused());

	// rgba8_unorm = 四通道对应前向灯槽 0..3（与逐灯可见度的打包格式同源，漂一侧必红）。
	expectShadowPassShape(d, "point_shadow", "rgba8_unorm", lightBefore, lightInputsBefore,
		/*wantsDepth=*/false);

	const auto g = compileRenderGraph(d);
	INFO(errOf(g));
	REQUIRE(g.has_value());
	const auto shapeBefore = graphShape(d);
	CHECK_FALSE(applyPlanned(d, "point_shadows.rt").refused());
	CHECK(graphShape(d) == shapeBefore);
}

TEST_CASE("两条阴影 plan 可复合：contact 先落、point 后落，两条 pass 都紧贴 light 之前、两条读边各自追加互不覆盖") {
	// 钉的是「两条装饰各自现搜锚点、各自插在 light 之前」这条既有性质的现代表达：op 用的是
	// `insertPassBefore(anchor="light")` + `appendInput(targetPass="light")`，两者都按**名字**
	// 定位 ⟹ 第二条不会把第一条顶错位，也不会覆盖它那条输入边。
	// 变异红线：把 anchor 换成下标、或把 appendInput 换成 redirectInput（覆盖同一条边）。
	const RgGraphDesc base = deferredRenderGraphDesc();
	auto d = deferredRenderGraphDesc();
	const size_t lightBefore = passIndexOf(d, "light");
	REQUIRE(lightBefore != d.passes.size());
	REQUIRE_FALSE(applyPlanned(d, "contact_shadow.ss").refused());
	REQUIRE_FALSE(applyPlanned(d, "point_shadows.rt").refused());

	const size_t lightIdx = passIndexOf(d, "light");
	CHECK(lightIdx == lightBefore + 2);  // 两条 pass 都插在 light 之前
	CHECK(d.passes[lightIdx - 2].name == "contact_shadow");  // 先落的那条更靠外
	CHECK(d.passes[lightIdx - 1].name == "point_shadow");    // 后落的那条紧贴 light
	CHECK(d.passes[lightIdx].name == "light");
	// 两条读边各自在位、各恰好一条，且都在末尾（顺序 = 落图顺序）
	const auto& light = d.passes[lightIdx];
	CHECK(light.inputs.back().attachment == "point_shadow");
	const auto countIn = [](const RgPassDesc& p, std::string_view name) {
		return static_cast<int>(std::ranges::count(p.inputs, std::string{name},
			&RgPassAttachment::attachment));
	};
	CHECK(countIn(light, "contact_shadow") == 1);
	CHECK(countIn(light, "point_shadow") == 1);
	CHECK(light.inputs.size() == base.passes[lightBefore].inputs.size() + 2);

	const auto g = compileRenderGraph(d);
	INFO(errOf(g));
	REQUIRE(g.has_value());
}

TEST_CASE("contact_shadow 的前驱 depth 补丁按档分流（golden）：ss 把写者的 storeOp 补成 store，rt 一个字节都不改") {
	// 内建 deferred 图的 depth 写者本来就 store，看不出这条补丁 ⟹ 换骨架才判得出来：把 geometry
	// 对 depth 的 storeOp 退回「后续无人用」那一档（自定义图的常见声明习惯）。
	//  - ss 档：必须补成 store，否则它读到的内容未定义，而「后续使用的写必须 store」那条编译期
	//    校验也直接失败（反向半边 = 手工退回 dontCare，compile 必拒并点名 depth）；
	//  - rt 档：🔴 **不许**碰 storeOp。反查前驱写者是**有副作用**的，rt 档不读深度却因为借 depth
	//    而改了图 = 出厂锚之外的图形态被动变化（这条纪律从旧装饰器原样迁到 plan）。
	auto skeleton = [] {
		RgGraphDesc d = deferredRenderGraphDesc();
		for (auto& out : d.passes[passIndexOf(d, "geometry")].outputs)
			if (out.usage == RgUsage::depthWrite)
				out.storeOp = RgStoreOp::dontCare;
		return d;
	};

	// ── rt 档：纯增量，那一格原样不动（连 pass 都不该有 depth 输入）──
	RgGraphDesc rt = skeleton();
	REQUIRE(depthOutput(rt.passes[passIndexOf(rt, "geometry")])->storeOp == RgStoreOp::dontCare);
	REQUIRE_FALSE(applyPlanned(rt, "contact_shadow.rt").refused());
	CHECK(depthOutput(rt.passes[passIndexOf(rt, "geometry")])->storeOp == RgStoreOp::dontCare);

	// ── ss 档：同一张骨架，补丁落在那条**按 usage 反查**到的输出上 ──
	RgGraphDesc ss = skeleton();
	REQUIRE(depthOutput(ss.passes[passIndexOf(ss, "geometry")]) != nullptr);
	REQUIRE_FALSE(applyPlanned(ss, "contact_shadow.ss").refused());
	const auto* patched = depthOutput(ss.passes[passIndexOf(ss, "geometry")]);
	REQUIRE(patched != nullptr);
	CHECK(patched->storeOp == RgStoreOp::store);  // 原来 = dontCare，被 patchStoreOp 改掉
	CHECK(patched->attachment == "depth");        // 反查到的名字 = pass 上那条 depth 输入的名字

	// ⑤ 阳性锚点：补齐后可编译
	const auto g = compileRenderGraph(ss);
	INFO(errOf(g));
	REQUIRE(g.has_value());
	// 反向半边：手工退回 dontCare（= 现场复刻「删掉 plan 里那条 patchStoreOp」）⟹ compile 必拒
	for (auto& out : ss.passes[passIndexOf(ss, "geometry")].outputs)
		if (out.usage == RgUsage::depthWrite)
			out.storeOp = RgStoreOp::dontCare;
	const auto bad = compileRenderGraph(ss);
	CHECK_FALSE(bad.has_value());
	if (!bad)
		CHECK(bad.error().message.find("depth") != std::string::npos);
}

TEST_CASE("两条阴影 plan 的拒绝：没有 deferred light pass → missingAnchor / G-buffer 契约表不齐 → missingRole，且都不动图") {
	// 旧函数这里只有 `return false`；新轨必须说清**是哪条判据**没过（§2 不变量 5：图不支持 =
	// 结构化拒绝，没有 warn + 继续跑这一档），且拒绝是原子的：图一个字节都不许变。
	const std::array<std::string_view, 3> kAllShadowFeatures{
		{"contact_shadow.ss", "contact_shadow.rt", "point_shadows.rt"}};
	// 反向用例 1：非 deferred 图（无 kind=drawLight 且 state=light 的 pass）→ 锚点未命中
	{
		RgGraphDesc d;
		d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("scene_hdr", "rgba16_sfloat")};
		d.passes = {RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
			.drawSource = "opaque", .outputs = {colorOut("swapchain"), depthOut("depth")}}};
		const auto shape = graphShape(d);
		for (const auto feature : kAllShadowFeatures) {
			const auto refusal = applyPlanned(d, feature);
			CHECK(refusal.code == RgRefusalCode::missingAnchor);
			CHECK(refusal.feature == feature);
			CHECK(refusal.anchor == "light");
		}
		CHECK(graphShape(d) == shape);  // ⑧ 拒绝不许改图
	}
	// 反向用例 2：有 light pass 但 G-buffer 契约表只有一半。删的是**本装饰根本不引用**的 emissive
	// 一列也算不齐 ⟹ 判据是「这张图不是 deferredRenderGraphDesc 产出的那张」，不是
	// 「我引用的那两条附件在不在」（compile 对前者是放行的，所以这条只能由 plan 拒）。
	{
		RgGraphDesc d = deferredRenderGraphDesc();
		const auto it = std::ranges::find(d.attachments, std::string{"gbuffer_emissive"},
			&RgAttachmentDesc::name);
		REQUIRE(it != d.attachments.end());
		d.attachments.erase(it);
		const auto shape = graphShape(d);
		for (const auto feature : kAllShadowFeatures) {
			const auto refusal = applyPlanned(d, feature);
			CHECK(refusal.code == RgRefusalCode::missingRole);
			CHECK(refusal.feature == feature);
			CHECK(refusal.anchor == "gbuffer");
		}
		CHECK(graphShape(d) == shape);
	}
}

TEST_CASE("contact_shadow.ss 借不到前驱 depth 写者 = 结构化拒绝（missingRole / anchor=depth）且不动图；同一张图 rt 档仍能落") {
	// 骨架 = deferred 形态**齐全**（有 deferred light pass、G-buffer 契约表五通道都在）但整张图
	// 没有任何 pass 写 depth ⟹ ss 档那条「按 usage 反查 depth 附件名」的判据落到 nullopt。
	// 🔴 这条只能由 plan 拒：compile 只校验「声明了的引用」，图上没声明那条输入 = 在它眼里这张图
	//    完全合法，于是少发输入的产物会带着「已经接好」的脸跑起来，症状推迟到真机 VVL
	//    （采一张从未转到 SHADER_READ_ONLY 的深度图）。长程计划 §2 不变量 5：不支持 = 结构化拒绝。
	// ⚠ 已退场的旧装饰器在这里是引用规范名 `depth` 照插、判定交回 compile（债-129 S3-A 的换
	//    契约）；那条契约的射程是 taa / velocity / ssr / ao_apply（见上面那组），不含这一格。
	// 🔴 同时钉 rt 档**不受影响**：它不读深度，缺 depth 写者与它无关（少这条断言，有人把判据
	//    提到 `appendContactShadowOps` 里也不会红，那就把 rt 档一起拒了）。
	auto lightNoDepth = [] {
		RgGraphDesc d;
		d.attachments = {swapchainAtt(), offscreenAtt("scene_hdr", "rgba16_sfloat")};
		RgPassDesc geometry{.name = "geometry", .kind = RgPassKind::drawMesh, .state = "opaque",
			.drawSource = "opaque"};
		RgPassDesc light{.name = "light", .kind = RgPassKind::drawLight, .state = "light",
			.outputs = {colorOut("scene_hdr")}};
		// 通道名/格式写字面量（镜像 kGBufferAttachments 现值，断言独立于实现常量）
		struct Channel { const char* name; const char* format; };
		static constexpr std::array<Channel, 5> kChannels{{{"gbuffer_albedo", "rgba8_srgb"},
			{"gbuffer_normal", "rg16_snorm"}, {"gbuffer_position", "rgba32_sfloat"},
			{"gbuffer_metalrough", "rgba8_unorm"}, {"gbuffer_emissive", "rgba16_sfloat"}}};
		for (const auto& gb : kChannels) {
			d.attachments.push_back(offscreenAtt(std::string{gb.name}, std::string{gb.format}));
			geometry.outputs.push_back(colorOut(std::string{gb.name}));
			light.inputs.push_back(sampleIn(std::string{gb.name}));
		}
		d.passes = {std::move(geometry), std::move(light),
			RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
				.outputs = {colorOut("swapchain")}, .inputs = {sampleIn("scene_hdr")}}};
		return d;
	};

	// ── ss 档：结构化拒绝，且一个字节都不改 ──
	RgGraphDesc ss = lightNoDepth();
	// 先把「不是因为别的判据才拒」钉住：锚点与契约两条都过。
	REQUIRE(passIndexOf(ss, "light") != ss.passes.size());
	REQUIRE(rgGBufferContractHeld(ss));
	CHECK_FALSE(std::ranges::any_of(ss.passes, [](const RgPassDesc& p) {
		return std::ranges::any_of(p.outputs,
			[](const RgPassAttachment& o) { return o.usage == RgUsage::depthWrite; });
	}));  // 骨架确实没有 depth 写者（否则本条测的是别的东西）
	const auto shape = graphShape(ss);
	const auto refusal = applyPlanned(ss, "contact_shadow.ss");
	CHECK(refusal.code == RgRefusalCode::missingRole);
	CHECK(refusal.feature == "contact_shadow.ss");
	CHECK(refusal.anchor == "depth");
	CHECK(graphShape(ss) == shape);  // 拒绝是原子的：不许留下「pass 已插但少一条输入」的半成品

	// ── rt 档：同一张图照常落图，且整图可编译（阳性锚点）──
	RgGraphDesc rt = lightNoDepth();
	REQUIRE_FALSE(applyPlanned(rt, "contact_shadow.rt").refused());
	const size_t passIdx = passIndexOf(rt, "contact_shadow");
	REQUIRE(passIdx != rt.passes.size());
	CHECK(passIdx + 1 == passIndexOf(rt, "light"));
	REQUIRE(rt.passes[passIdx].inputs.size() == 2);  // 只有 position + normal，本来就不读深度
	CHECK(std::ranges::any_of(rt.passes[passIndexOf(rt, "light")].inputs,
		[](const RgPassAttachment& in) { return in.attachment == "contact_shadow"; }));
	const auto g = compileRenderGraph(rt);
	INFO(errOf(g));
	REQUIRE(g.has_value());
}

// ============================================================================
// P2-c 第一半（2026-12-08，长程计划 §7 T7a）：SSR —— plan/ops 落图的形状与拒绝面
// ============================================================================
//
// 【迁移前后对照（判据不许缩水）】这四组原来直接调 `decorateSsrPass`（函数连同主接口声明已删）。
// 现在按**两条入口**分开喂（分工见上面 P2-a 那段：plan 不管目录次序，两半不能混）：
//  ① 形状 / 图形态拒绝 / 与 taa·ao_apply 复合 = `applyPlanned(d, "ssr")`
//     （`featurePlanFunction("ssr")` → `planSsr` + `applyFeaturePlan`）。旧函数的
//     「两附件 + trace/apply 两 pass + 换消费者色输入」逐条还在，只是入口换了；
//     旧函数 `return false` 表达的两种「图不支持」（无成片消费者 / 契约表不齐）现在是
//     **带码的**结构化拒绝（`missingRole` + anchor `sceneColor` / `gbuffer`）
//     ⟹ 迁移后在这里**多**钉了拒绝码 / feature / anchor 三格。
//  ② 时序（「taa / ao_apply 已在图里」）= `adoptForTest(d, "ssr")` 的 `orderConflict`。
//     🔴 这条**不能**喂 `applyPlanned`：S3c 的裁决是次序不住 plan，直接落图的坏形态（ssr 夹在
//     taa 与 tonemap 之间、吃不到时域滤波）照样落成功 —— 谁把这条改成 plan 入口，谁就把
//     「挪错装配序」重新变回无人可观测（本节段头记着那个形态）。
//  ③ 缺 depth 照插、判定交回 compile 那条换契约（债-129 S3-A）不在本组，见下面
//     「债-129 S3-A 新契约（ssr）」那条，它同批改喂 `applyPlanned`。
//
// 断言里的附件名/pass 名仍写字面量（不吃实现常量）—— 断言独立于实现，常量漂了测试要红。

TEST_CASE("ssr plan 产物形状（15.3B 双 pass）：trace+apply 附件与 pass + 次序 + 唯一色输入改写 + 整图可编译") {
    auto d = ssrSkeletonGraph(SsrGBufferMode::full);
    REQUIRE_FALSE(applyPlanned(d, "ssr").refused());

    // 附件两张：ssr_trace = offscreen rgba16_sfloat + **extentScale 0.5**（半分辨率档，
    // 口径 = scaleRtExtent，执行器装配与 renderRectFor 都消费它）；ssr_applied = offscreen
    // rgba16_sfloat + extentScale 0（跟随渲染网格——它的消费者 tonemap/taa/ao_apply 都在
    // 渲染网格上工作）。与 scene_hdr **同格式**是「SSR 未作用像素逐位 = 门关」的必要非
    // 充分条件：格式不同则 apply 的直通早退路径连"原值写回"都不成立。
    const auto itTrace = std::ranges::find(d.attachments, std::string{kSsrTraceName},
        &RgAttachmentDesc::name);
    REQUIRE(itTrace != d.attachments.end());
    CHECK(itTrace->kind == RgAttachmentKind::offscreen);
    CHECK(itTrace->format == "rgba16_sfloat");
    CHECK(itTrace->extentScale == 0.5f);
    const auto it = std::ranges::find(d.attachments, std::string{kSsrAppliedName},
        &RgAttachmentDesc::name);
    REQUIRE(it != d.attachments.end());
    CHECK(it->kind == RgAttachmentKind::offscreen);
    CHECK(it->format == std::string{kSsrAppliedFormat});
    CHECK(it->format == "rgba16_sfloat");
    CHECK(it->extentScale == 0.0f);

    // pass 序：trace → apply → tonemap（两 pass 一起插在消费者前，trace 紧邻 apply 前；
    // 变异红线：apply 先插 trace 后插 = apply 在自己的上游采自己还没人写的 ssr_trace，
    // 编译期「读先于写」即错；插到 tonemap 之后 = 反射永远上不了屏）。
    const size_t traceIdx = passIndexOf(d, kSsrTracePassName);
    const size_t ssrIdx = passIndexOf(d, kSsrPassName);
    const size_t toneIdx = passIndexOf(d, "tonemap");
    REQUIRE(traceIdx != d.passes.size());
    REQUIRE(ssrIdx != d.passes.size());
    CHECK(traceIdx + 1 == ssrIdx);
    CHECK(ssrIdx + 1 == toneIdx);
    CHECK(d.passes[traceIdx].kind == RgPassKind::drawLight);
    CHECK(d.passes[traceIdx].state == std::string{kSsrTracePassName});
    CHECK(d.passes[ssrIdx].kind == RgPassKind::drawLight);
    CHECK(d.passes[ssrIdx].state == std::string{kSsrPassName});

    // trace pass 的边：输出 = ssr_trace 且 **clear 全零**（premultiplied 契约的零元：
    // 「未写到的 texel」与「早退写入的 texel」必须同值）。输入 = **六项定序**（15.1 后半
    // (a) 契约：成片 + 四个 G-buffer 通道 + 深度，全部 sampleRead）。顺序本身就是契约，
    // 两处各有名堂：
    //  ① 色恒排首位——`sampledColorName` 取「首个 sampleRead 色附件」，而 gbuffer_* 四个
    //     也全是色附件，任何一个排到 scene_hdr 之前，下游 taa / ao_apply 装饰就会把
    //     G-buffer 误认成场景色（本断言钉这条纪律，变异红线：把任一 gbuffer 输入插到
    //     首位 → 本行红）。
    //  ② G-buffer 按契约表序、depth 垫尾——输入序 = barrier 发射序（plan 侧注释）。
    const auto& trace = d.passes[traceIdx];
    REQUIRE(trace.outputs.size() == 1);
    CHECK(trace.outputs[0].attachment == std::string{kSsrTraceName});
    CHECK(trace.outputs[0].usage == RgUsage::colorWrite);
    CHECK(trace.outputs[0].clear.color == std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f});
    REQUIRE(trace.inputs.size() == 6);
    CHECK(trace.inputs[0].attachment == std::string{"scene_hdr"});
    CHECK(trace.inputs[1].attachment == std::string{"gbuffer_albedo"});
    CHECK(trace.inputs[2].attachment == std::string{"gbuffer_normal"});
    CHECK(trace.inputs[3].attachment == std::string{"gbuffer_position"});
    CHECK(trace.inputs[4].attachment == std::string{"gbuffer_metalrough"});
    CHECK(trace.inputs[5].attachment == std::string{"depth"});
    for (const auto& in : trace.inputs)
        CHECK(in.usage == RgUsage::sampleRead);
    // emissive 不被 SSR 消费 ⟹ 不得声明读边（变异红线：inputs 循环不排 emissive → 红）。
    CHECK_FALSE(std::ranges::any_of(trace.inputs, [](const RgPassAttachment& a) {
        return a.attachment == std::string{"gbuffer_emissive"}; }));

    // apply pass 的边：输出 = ssr_applied；输入 = **三项定序** [scene_hdr, ssr_trace,
    // gbuffer_metalrough]——成片排首位（直通早退要 Load 它 + 下游装饰器认色），ssr_trace
    // 第二（本帧 trace 刚写 → CAO→ShaderReadOnly barrier 由这条声明生成），metalrough
    // 第三（模糊半径自变量）。变异红线：ssr_trace 排到 scene_hdr 前 → 下游认错场景色。
    const auto& ssr = d.passes[ssrIdx];
    REQUIRE(ssr.outputs.size() == 1);
    CHECK(ssr.outputs[0].attachment == std::string{kSsrAppliedName});
    CHECK(ssr.outputs[0].usage == RgUsage::colorWrite);
    REQUIRE(ssr.inputs.size() == 3);
    CHECK(ssr.inputs[0].attachment == std::string{"scene_hdr"});
    CHECK(ssr.inputs[1].attachment == std::string{kSsrTraceName});
    CHECK(ssr.inputs[2].attachment == std::string{"gbuffer_metalrough"});
    for (const auto& in : ssr.inputs)
        CHECK(in.usage == RgUsage::sampleRead);

    // 消费者的色输入换成 ssr_applied，且**不再**直接读 scene_hdr（变异红线：漏 `redirectInput`
    // = apply 白跑、tonemap 读旧成片；真机表现 = 门开画面仍正确但 pass 是死代码）。
    const auto& tone = d.passes[toneIdx];
    CHECK(std::ranges::any_of(tone.inputs, [&](const RgPassAttachment& a) {
        return a.attachment == std::string{kSsrAppliedName} && a.usage == RgUsage::sampleRead; }));
    CHECK_FALSE(std::ranges::any_of(tone.inputs,
        [&](const RgPassAttachment& a) { return a.attachment == "scene_hdr"; }));

    // 整图能编译（阳性锚点：落图产物必须自洽）+ 各读边真的生成 barrier：
    // trace pass 对 scene_hdr / gbuffer_normal / depth 都是读（→ShaderReadOnly）、对
    // ssr_trace 是写（→ColorAttachmentOptimal）；apply 对 ssr_trace 是读（**跨 pass
    // 依赖的正身**：这条 barrier 不存在 = apply 读到的内容无保证）；tonemap 对 ssr_applied
    // 是读。normal 与 depth 这两条是 (a) 的正身：读边不声明进图，真 shader 采样它们的布局
    // 保证就来自"没人中途写它"的巧合而非图（变异红线：删掉 plan 里的对应输入 → 本段红）。
    const auto g = compileRenderGraph(d);
    INFO(errOf(g));
    REQUIRE(g.has_value());
    const auto* ssrRead = barrierFor(g->passes[traceIdx], slotOf(*g, "scene_hdr"));
    REQUIRE(ssrRead != nullptr);
    CHECK(ssrRead->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
    const auto* ssrGb = barrierFor(g->passes[traceIdx], slotOf(*g, "gbuffer_normal"));
    REQUIRE(ssrGb != nullptr);
    CHECK(ssrGb->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
    const auto* ssrDepth = barrierFor(g->passes[traceIdx], slotOf(*g, "depth"));
    REQUIRE(ssrDepth != nullptr);
    CHECK(ssrDepth->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
    const auto* traceWrite = barrierFor(g->passes[traceIdx], slotOf(*g, std::string{kSsrTraceName}));
    REQUIRE(traceWrite != nullptr);
    CHECK(traceWrite->newLayout == vk::ImageLayout::eColorAttachmentOptimal);
    const auto* applyTraceRead = barrierFor(g->passes[ssrIdx], slotOf(*g, std::string{kSsrTraceName}));
    REQUIRE(applyTraceRead != nullptr);
    CHECK(applyTraceRead->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
    // apply 对 scene_hdr 的读**不产生 barrier**是正确行为：trace 已把它带进
    // ShaderReadOnlyOptimal，barrier 按布局迁移去重（apply 的读边声明仍必须存在——
    // 上面 inputs[0] 的断言钉的是它，barrier 判据在这里钉反而是过度规定）。
    CHECK(barrierFor(g->passes[ssrIdx], slotOf(*g, "scene_hdr")) == nullptr);
    const auto* ssrWrite = barrierFor(g->passes[ssrIdx], slotOf(*g, std::string{kSsrAppliedName}));
    REQUIRE(ssrWrite != nullptr);
    CHECK(ssrWrite->newLayout == vk::ImageLayout::eColorAttachmentOptimal);
    const auto* toneRead = barrierFor(g->passes[toneIdx], slotOf(*g, std::string{kSsrAppliedName}));
    REQUIRE(toneRead != nullptr);
    CHECK(toneRead->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
}

TEST_CASE("ssr plan 的图形态拒绝：blit 上屏变体 / G-buffer 契约表不全（无表与半表）→ missingRole 且不动图；阳性配对防门槛恒 false") {
    // 旧函数在这两种形态下只有 `return false`（什么也没说）；plan 必须说清**是哪条判据**没过，
    // 且拒绝是原子的：整图形状指纹一个字节都不许变（比旧用例只数附件/pass 数严）。
    // ① blit 变体（offscreen DIAG 路线）：消费者判据不命中（transferRead ≠ sampleRead）。
    {
        RgGraphDesc d;
        d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("scene_rt", "rgba16_sfloat"),
            offscreenAtt("gbuffer_position", "rgba32_sfloat")};
        d.passes = {
            RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
                .drawSource = "opaque", .outputs = {colorOut("scene_rt"), depthOut("depth")}},
            RgPassDesc{.name = "composite", .kind = RgPassKind::blit,
                .outputs = {RgPassAttachment{.attachment = "swapchain",
                    .usage = RgUsage::transferWrite}},
                .inputs = {RgPassAttachment{.attachment = "scene_rt",
                    .usage = RgUsage::transferRead}}},
        };
        const size_t attsBefore = d.attachments.size();
        const auto shapeBefore = graphShape(d);
        const auto refusal = applyPlanned(d, "ssr");
        CHECK(refusal.code == RgRefusalCode::missingRole);
        CHECK(refusal.feature == "ssr");
        CHECK(refusal.anchor == "sceneColor");  // 缺的角色 = 成片消费者，不是 G-buffer
        CHECK(d.attachments.size() == attsBefore);  // 失败路径不得留下半成品附件
        CHECK(d.passes.size() == 2);
        CHECK(graphShape(d) == shapeBefore);
    }
    // ② 无 G-buffer 附件的图（= 非 deferred 图形态）：SSR 的 deferred-only 边界（当年 D1
    // 对等豁免拍板 forward 不跟，forward 已随刀②.2 删除，这条边界自此是唯一形态）。
    // 拒绝 = 原图不动，**不是**编译错误——门关路径与这类图都不许被这条落图改变。
    {
        auto d = ssrSkeletonGraph(SsrGBufferMode::none);
        const size_t attsBefore = d.attachments.size();
        const auto shapeBefore = graphShape(d);
        const auto refusal = applyPlanned(d, "ssr");
        CHECK(refusal.code == RgRefusalCode::missingRole);
        CHECK(refusal.anchor == "gbuffer");  // 缺的角色 = 契约表，与 ① 分得开（两码不许塌一格）
        CHECK(d.attachments.size() == attsBefore);
        CHECK(d.passes.size() == 2);
        CHECK(d.passes[1].inputs[0].attachment == std::string{"scene_hdr"});  // 未被改写
        CHECK(graphShape(d) == shapeBefore);
    }
    // ③ **半张契约表**（只有 gbuffer_position）：15.1 前半的判据只查 position，会放行并
    //    落出引用 gbuffer_albedo / normal / metalrough / depth 的 pass（编译期「未知
    //    附件」错误，图起不来）。后半判据 = 契约表**全体**存在 ⟹ 必须拒。这条用例钉
    //    的就是这次收紧（变异红线：判据退回「有 position 即可」→ 本行红）。
    //    🔴 注意它与 compile 的分工：`emissive` 不被任何 pass 引用 ⟹ 缺了它 compile **照样放行**，
    //    所以这条只能由 plan 拒（判据本体与"查全表"的理由 → `rgGBufferContractHeld` 的接口注释）。
    {
        auto d = ssrSkeletonGraph(SsrGBufferMode::partial);
        const size_t attsBefore = d.attachments.size();
        const auto shapeBefore = graphShape(d);
        const auto refusal = applyPlanned(d, "ssr");
        CHECK(refusal.code == RgRefusalCode::missingRole);
        CHECK(refusal.anchor == "gbuffer");
        CHECK(d.attachments.size() == attsBefore);
        CHECK(d.passes.size() == 2);
        CHECK(d.passes[1].inputs[0].attachment == std::string{"scene_hdr"});  // 未被改写
        CHECK(graphShape(d) == shapeBefore);
    }
    //    阳性配对：同一骨架把契约表配齐就必须落得成（证明 ②③ 确由缺附件触发，
    //    不是别的判据写死恒拒）。
    {
        auto d = ssrSkeletonGraph(SsrGBufferMode::full);
        CHECK_FALSE(applyPlanned(d, "ssr").refused());
    }
}

TEST_CASE("ssr 落图次序（目录判据）：taa / ao_apply 已在图里 → orderConflict 且不动图；装配序阳性配对") {
    // 这条把装配层的「SSR 先于 taa / ao_apply 落图」次序不变量变成**结构性**的。
    // 没有它：把 ssr 挪到 taa / ao_apply 之后，图**仍然自洽**（能编译、无 hazard、无
    // warning），只是 SSR 静默建在时域滤波之后（抖动网格不匹配 + SSR 不被滤波），图/布局/
    // 像素三个层面都无异常——单测与冒烟全绿抓不到（phase15_plan §3.2 缺口 2，主 agent 实测）。
    // 有了它：症状变成「SSR 静默消失」= smoke --ssr 双向核对看见 ssr RT 行消失 = 可观测。
    // 🔴 入口 = `adoptForTest`（= `adoptFeature`），**不是** `applyPlanned`：次序不住 plan
    //   （plan 里没有内联次序早退；旧谓词已随 §7 T9c 删除），拦它的是目录申报
    //   （`aa.taa.after` / `ao_apply.after` 都含 `ssr`）+ `checkAdoptionOrder`。
    // ⚠ 与 ao_apply 那条「taa 在图里就跳过」的**互斥**判点语义不同（判点今天住在 `planAoApply`
    //   本体，旧装饰器已随 §7 T7b2b2 退场）：那条是**互斥**（AO 施加点只能有一个），
    //   本条是**时序**（SSR 与 TAA 串联，正确顺序下根本走不到拒绝）。
    // ① taa 在图里：用**真实落图入口**复现挪错后的图（先落 taa plan 再 adopt ssr），比手搓
    //    一个"看起来像"的图更硬。⚠ 这张图**没有次序判据也能落图**（锚点 = 读 taa_out 的
    //    tonemap，G-buffer / depth 全在）⟹ ssr 会插进 taa 与 tonemap 之间、色输入 = taa_out
    //    = 正是"建在时域滤波之后"的坏形态——所以本用例的失败侧观察的是"坏形态没有发生"。
    {
        auto d = ssrSkeletonGraph(SsrGBufferMode::full);
        REQUIRE_FALSE(applyPlanned(d, "aa.taa").refused());  // taa 已在图里（T7b1 起走 plan/ops）
        const size_t attsBefore = d.attachments.size();
        const size_t passesBefore = d.passes.size();
        const auto shapeBefore = graphShape(d);
        const auto refusal = adoptForTest(d, "ssr");
        CHECK(refusal.code == RgRefusalCode::orderConflict);
        CHECK(refusal.feature == "ssr");
        CHECK(refusal.anchor == "aa.taa");  // 点名是哪一枚的申报被违反（装配层的消息由码生成）
        CHECK(d.attachments.size() == attsBefore);  // 失败路径不得留下半成品附件
        CHECK(d.passes.size() == passesBefore);      // 也不得留下半个 pass
        CHECK(graphShape(d) == shapeBefore);
    }
    // ② ao_apply 在图里（aa=fsr 形态挪错）：同理，没有判据时 ssr 会插进 ao_apply 与
    //    tonemap 之间、色输入 = ao_applied（SSR 读了乘过 AO 的成片 = 输入口径错）。
    //    这一半与 ① **分开钉**：目录里 `aa.taa.after` 与 `ao_apply.after` 是两条申报，
    //    删掉任一条只该红对应那一半。
    {
        auto d = ssrSkeletonGraph(SsrGBufferMode::full);
        d.attachments.push_back(offscreenAtt("ao"));  // r8_unorm = kAoFormat
        d.passes.insert(d.passes.begin() + 1, RgPassDesc{.name = "ao",
            .kind = RgPassKind::drawLight, .state = "ao", .outputs = {colorOut("ao")},
            .inputs = {sampleIn("depth")}});
        REQUIRE_FALSE(applyPlanned(d, "ao_apply").refused());  // ao_apply 已在图里（§7 T7b2b2 起走 plan/ops）
        const size_t attsBefore = d.attachments.size();
        const size_t passesBefore = d.passes.size();
        const auto shapeBefore = graphShape(d);
        const auto refusal = adoptForTest(d, "ssr");
        CHECK(refusal.code == RgRefusalCode::orderConflict);
        CHECK(refusal.anchor == "ao_apply");
        CHECK(d.attachments.size() == attsBefore);
        CHECK(d.passes.size() == passesBefore);
        CHECK(graphShape(d) == shapeBefore);
    }
    // ③ 阳性配对：同一 full 骨架**不**先跑 taa / ao_apply 就必须落图成功，且落点 = 紧贴
    //    tonemap 之前——证明 ①② 确由图里已有那两个 pass 触发，不是判据写死恒拒（形状用例
    //    即其延伸）。
    {
        auto d = ssrSkeletonGraph(SsrGBufferMode::full);
        REQUIRE_FALSE(adoptForTest(d, "ssr").refused());
        CHECK(passIndexOf(d, kSsrPassName) + 1 == passIndexOf(d, "tonemap"));
    }
}

TEST_CASE("ssr plan 与 taa / ao_apply 可复合：装配序下链自动接成"
          " scene_hdr → ssr_applied → {taa_out | ao_applied} → tonemap") {
    // 顺序 = 装配序（ssr 先于 taa / ao_apply）。这条测试钉的是**可复合性**：ssr 改写消费者
    // 输入后，后续装饰再搜「首个 sampleRead 色附件」会读到 ssr_applied，链自动接上——
    // 任何一环漂了，真机表现 = SSR 产物被下游装饰绕过（门开=门关的逐位判据反而测不出这种
    // "绕过后又绕回来"的巧合），所以图侧形状必须由单测钉。
    // 🔴 链上三枚今天**同轨**：ssr（§7 T7a）、taa（§7 T7b1）、ao_apply（§7 T7b2b2）的旧装饰器都已
    //   退场，本用例喂的全是 `applyPlanned` ⟹ 它钉的就是出厂图真实的链形态（旧版本这里曾是
    //   「两枚新轨 + 一枚旧轨」的复合，那种过渡形态已不存在）。
    {
        auto d = ssrSkeletonGraph(SsrGBufferMode::full);
        REQUIRE_FALSE(applyPlanned(d, "ssr").refused());
        REQUIRE_FALSE(applyPlanned(d, "aa.taa").refused());
        const size_t ssrIdx = passIndexOf(d, kSsrPassName);
        const size_t taaIdx = passIndexOf(d, kTaaPassName);
        const size_t toneIdx = passIndexOf(d, "tonemap");
        REQUIRE(taaIdx != d.passes.size());
        CHECK(ssrIdx + 1 == taaIdx);   // ssr 紧邻 taa 之前（装配序 = 图序）
        CHECK(taaIdx + 1 == toneIdx);  // taa 紧邻 tonemap 之前（既有契约不变）
        // ssr 恒读 scene_hdr；taa 的色输入接 ssr_applied；tonemap 接 taa_out。
        CHECK(d.passes[ssrIdx].inputs[0].attachment == std::string{"scene_hdr"});
        const auto& taa = d.passes[taaIdx];
        const auto taaColor = std::ranges::find_if(taa.inputs,
            [](const RgPassAttachment& a) { return a.usage == RgUsage::sampleRead
                && a.attachment != "depth" && a.attachment != std::string{kTaaHistName}
                && a.attachment != std::string{kAoName}; });
        REQUIRE(taaColor != taa.inputs.end());
        CHECK(taaColor->attachment == std::string{kSsrAppliedName});
        CHECK(std::ranges::any_of(d.passes[toneIdx].inputs,
            [&](const RgPassAttachment& a) { return a.attachment == std::string{kTaaOutName}; }));
        const auto g = compileRenderGraph(d);
        INFO(errOf(g));
        REQUIRE(g.has_value());  // 全链 barrier 成立
    }
    // ssr → ao_apply（aa=fsr 时的真实形态：FSR 色输入 = ao_applied）。
    {
        auto d = ssrSkeletonGraph(SsrGBufferMode::full);
        d.attachments.push_back(offscreenAtt("ao"));  // r8_unorm = kAoFormat
        d.passes.insert(d.passes.begin() + 1, RgPassDesc{.name = "ao",
            .kind = RgPassKind::drawLight, .state = "ao", .outputs = {colorOut("ao")},
            .inputs = {sampleIn("depth")}});
        REQUIRE_FALSE(applyPlanned(d, "ssr").refused());
        REQUIRE_FALSE(applyPlanned(d, "ao_apply").refused());  // §7 T7b2b2 起 ao_apply 也走 plan/ops
        const size_t ssrIdx = passIndexOf(d, kSsrPassName);
        const size_t aoIdx = passIndexOf(d, kAoApplyPassName);
        const size_t toneIdx = passIndexOf(d, "tonemap");
        REQUIRE(aoIdx != d.passes.size());
        CHECK(ssrIdx + 1 == aoIdx);
        CHECK(aoIdx + 1 == toneIdx);
        // ao_apply 的色输入 = ssr_applied（且排首位，AO 在其后）；tonemap 读 ao_applied。
        const auto& ao = d.passes[aoIdx];
        REQUIRE(ao.inputs.size() >= 2);
        CHECK(ao.inputs[0].attachment == std::string{kSsrAppliedName});
        CHECK(ao.inputs[1].attachment == std::string{kAoName});
        CHECK(std::ranges::any_of(d.passes[toneIdx].inputs,
            [&](const RgPassAttachment& a) {
                return a.attachment == std::string{kAoAppliedName}; }));
        const auto g = compileRenderGraph(d);
        INFO(errOf(g));
        REQUIRE(g.has_value());
    }
}

TEST_CASE("decorateRtgiTracePass 的消费者边：light / transparent **末尾追加** rtgi_diffuse_full，"
	"transparent 缺席时只接 light，整图可编译") {
	// 本用例钉的是「实时 GI 消费」这条链在**图侧**的全部承诺。为什么值得单独钉：这三条
	// 失效形态在真机上都不炸——
	//  ① 忘了给 transparent 接边 → bistro 出厂 0 个 BLEND 图元 ⟹ 那条 pass 一帧都不画 ⟹
	//     VVL 与画面双双无异常，只有换成带玻璃的场景才暴露（「门关假绿」的同族：门开但没人）；
	//  ② 把 GI 附件插到 inputs **首位** → `sampledColorName` 取「首个 sampleRead 色附件」，
	//     下游 taa / velocity / highlight 三个装饰器会把它认成场景色 ⟹ 整条消费者链挪位；
	//  ③ 忘了声明这条边 → 采样时布局未转换，真机 VVL 报（这条最响，也最容易被"门关逐位不变"
	//     的四枚锚掩护过去——锚全在门关上跑，门开路径结构性失明，正是 rtgi-gate-on 补的洞）。
	// 🔴 时域那一刀起，消费者读的是 **`rtgi_accum`**（时域累积后），`rtgi_signal` 只被 temporal
	//    读。本用例同时钉住"消费者不再读 signal"——只查"读 accum"的话，两条边都在也过。
	auto d = deferredRenderGraphDesc();
	const size_t lightBefore = passIndexOf(d, "light");
	const size_t transBefore = passIndexOf(d, "transparent");
	REQUIRE(lightBefore != d.passes.size());
	REQUIRE(transBefore != d.passes.size());
	// 装饰**前**的两个消费者的输入清单（按值抄一份，装饰后逐条对回）——"末尾追加"的真正含义
	// 不是"下标 > 0"，而是**既有输入的附件名/角色一个不少、次序一个不动**。
	// ⚠ 别把它写成 `inputs[0] != rtgi_accum`：内建图的 transparent 装饰前**没有输入**
	//   （阴影边是 buildShadowBasePasses 加的，本用例不跑它），追加后 rtgi_accum 恰好就是
	//   inputs[0]——那条断言会在正确的实现上红（本用例的第一版就是这么错的）。
	const auto lightInputsBefore = d.passes[lightBefore].inputs;
	const auto transInputsBefore = d.passes[transBefore].inputs;

	REQUIRE(decorateRtgiTracePass(d, /*skyNee=*/false, /*restir=*/false, /*spatial=*/false, /*nrdShape=*/false));

	// ── 附件形状（单一真相源 = kRtgi* 常量，装饰器不写第二份字面量）──
	const auto att = std::ranges::find(d.attachments, std::string{kRtgiSignalName},
		&RgAttachmentDesc::name);
	REQUIRE(att != d.attachments.end());
	CHECK(att->kind == RgAttachmentKind::offscreen);
	CHECK(att->format == std::string{kRtgiSignalFormat});
	CHECK(att->extentScale == kRtgiSignalScale);
	CHECK(att->storageImage == true);  // 不给这枚位 → storage view 非法、storageSlot 恒 nullopt
	CHECK_FALSE(att->history);         // signal 是本帧信号，不是跨帧历史
	// accum：与 signal 同格式同缩放同 storage 档（它就是"同一数据产品的时域版"）。
	const auto accum = std::ranges::find(d.attachments, std::string{kRtgiAccumName},
		&RgAttachmentDesc::name);
	REQUIRE(accum != d.attachments.end());
	CHECK(accum->format == att->format);
	CHECK(accum->extentScale == kRtgiSignalScale);
	CHECK(accum->storageImage == true);
	CHECK_FALSE(accum->history);
	// hist：同格式同缩放，但 **history=true 而 storageImage=false**——写者是帧末 blit 不是
	// compute。变异红线：把 storageImage 也设成 true → 本条红（症状 = 启动期与逐帧两份规格
	// 的 `checkSpec` 项数对账报漂移，而这里先红，毫秒级）。
	const auto hist = std::ranges::find(d.attachments, std::string{kRtgiHistName},
		&RgAttachmentDesc::name);
	REQUIRE(hist != d.attachments.end());
	CHECK(hist->format == att->format);
	CHECK(hist->extentScale == kRtgiSignalScale);
	CHECK(hist->history == true);
	CHECK_FALSE(hist->storageImage);
	// ── 去噪第一刀：二阶矩两附件（rgba32_sfloat——L² 超 fp16，理由 → kRtgiAccum2Name 那条 🔴；
	//    storage/history 分工与 accum/hist 逐字同型）──
	const auto accum2 = std::ranges::find(d.attachments, std::string{kRtgiAccum2Name},
		&RgAttachmentDesc::name);
	REQUIRE(accum2 != d.attachments.end());
	CHECK(accum2->format == std::string{kRtgiMomentFormat});
	CHECK(accum2->extentScale == kRtgiSignalScale);
	CHECK(accum2->storageImage == true);   // temporal 写 + à-trous 采样读 + commit2 transfer 读
	CHECK_FALSE(accum2->history);
	const auto hist2 = std::ranges::find(d.attachments, std::string{kRtgiHist2Name},
		&RgAttachmentDesc::name);
	REQUIRE(hist2 != d.attachments.end());
	CHECK(hist2->format == std::string{kRtgiMomentFormat});
	CHECK(hist2->extentScale == kRtgiSignalScale);
	CHECK(hist2->history == true);         // 写者 = 帧末 rtgi_commit2（blit）
	CHECK_FALSE(hist2->storageImage);
	// ── 探针先验那一刀：fixed / fixed2（history_fix 写；à-trous 与 commit 读）──
	const auto fixed = std::ranges::find(d.attachments, std::string{kRtgiFixedName},
		&RgAttachmentDesc::name);
	REQUIRE(fixed != d.attachments.end());
	CHECK(fixed->format == std::string{kRtgiSignalFormat});
	CHECK(fixed->extentScale == kRtgiSignalScale);
	CHECK(fixed->storageImage == true);
	CHECK_FALSE(fixed->history);
	const auto fixed2 = std::ranges::find(d.attachments, std::string{kRtgiFixed2Name},
		&RgAttachmentDesc::name);
	REQUIRE(fixed2 != d.attachments.end());
	CHECK(fixed2->format == std::string{kRtgiMomentFormat});
	CHECK(fixed2->extentScale == kRtgiSignalScale);
	CHECK(fixed2->storageImage == true);
	CHECK_FALSE(fixed2->history);
	// ── P3a2a：scene_tlas 以 AS 档进图（非 image：format 继承、无 history/storage）──
	const auto tlas = std::ranges::find(d.attachments, std::string{kSceneTlasResourceName},
		&RgAttachmentDesc::name);
	REQUIRE(tlas != d.attachments.end());
	CHECK(tlas->kind == RgAttachmentKind::accelerationStructure);
	CHECK(tlas->format == "inherit");
	CHECK_FALSE(tlas->history);
	CHECK_FALSE(tlas->storageImage);

	// ── pass 序：trace → temporal → light → transparent → … → commit → commit2 ──
	// 三条先后各有判据，缺一条就是"读未写"的编译期拒或历史提交读到本帧刚改的 accum。
	const size_t traceIdx = passIndexOf(d, kRtgiTracePassName);
	const size_t temporalIdx = passIndexOf(d, kRtgiTemporalPassName);
	const size_t fixIdx = passIndexOf(d, kRtgiHistoryFixPassName);
	const size_t commitIdx = passIndexOf(d, kRtgiCommitPassName);
	const size_t commit2Idx = passIndexOf(d, kRtgiCommit2PassName);
	const size_t lightIdx = passIndexOf(d, "light");
	const size_t transIdx = passIndexOf(d, "transparent");
	REQUIRE(traceIdx != d.passes.size());
	REQUIRE(temporalIdx != d.passes.size());
	REQUIRE(commitIdx != d.passes.size());
	REQUIRE(commit2Idx != d.passes.size());
	CHECK(traceIdx < temporalIdx);      // temporal 读 trace 本帧写的 signal
	CHECK(temporalIdx < fixIdx);        // history_fix 读 temporal 本帧写的 accum/accum2
	CHECK(fixIdx < lightIdx);           // 消费者在整条链之后
	CHECK(lightIdx < transIdx);         // 消费者必须在生产者之后
	CHECK(transIdx < commitIdx);        // 提交在图末：本帧所有 accum 读先于拷贝
	CHECK(d.passes[traceIdx].kind == RgPassKind::compute);
	// P3a2a：trace 真的读 g_tlas（binding 0）⟹ 输入清单末尾一条 scene_tlas / asRead。
	CHECK(inputIndexOf(d.passes[traceIdx], std::string{kSceneTlasResourceName})
		!= static_cast<size_t>(-1));
	CHECK(d.passes[traceIdx].inputs.back().attachment == std::string{kSceneTlasResourceName});
	CHECK(d.passes[traceIdx].inputs.back().usage == RgUsage::asRead);
	CHECK(d.passes[temporalIdx].kind == RgPassKind::compute);
	CHECK(d.passes[fixIdx].kind == RgPassKind::compute);
	CHECK(d.passes[commitIdx].kind == RgPassKind::blit);
	CHECK(d.passes[commit2Idx].kind == RgPassKind::blit);  // 二阶矩提交与一阶矩并列图尾
	// temporal 的 sizeFrom 必须命中**它自己**的 storageImageWrite 输出（写的是 accum 不是
	// signal）——precheckComputeOutputs 的第二条规则，指错附件这里就红。
	CHECK(d.passes[temporalIdx].compute.sizeFrom == std::string{kRtgiAccumName});
	CHECK(d.passes[fixIdx].compute.sizeFrom == std::string{kRtgiFixedName});
	CHECK(inputIndexOf(d.passes[fixIdx], std::string{kRtgiAccumName}) != static_cast<size_t>(-1));
	CHECK(inputIndexOf(d.passes[fixIdx], std::string{kRtgiAccum2Name}) != static_cast<size_t>(-1));
	// 去噪第一刀：temporal 现在有**两条** storageImageWrite 输出（accum + accum2，同一次
	// dispatch 写完两条递推），且 hist2 与 hist 同为 sampleRead 输入（跨帧历史排末尾两条）。
	// 变异红线：删掉 accum2 输出 → 本条红（症状 = shader 写 g_accum2 而图未申报 = VVL 报
	// storage 写未转布局，而 à-trous 读到的布局保证也从这条声明来）。
	const auto& temporalPass = d.passes[temporalIdx];
	CHECK(inputIndexOf(temporalPass, std::string{kRtgiHist2Name}) != static_cast<size_t>(-1));
	CHECK(std::ranges::any_of(temporalPass.outputs, [](const RgPassAttachment& o) {
		return o.attachment == std::string{kRtgiAccum2Name}
			&& o.usage == RgUsage::storageImageWrite;
	}));
	// ── 去噪第一刀：à-trous 三轮的接线（A→B→diffuse，表驱动）────────────────────
	// 三条 pass 的先后 + 各自 sizeFrom 指自己的输出 + 第 k 轮读第 k−1 轮的输出——这三条
	// 任何一条错都是「读前置」的编译期拒或"消费者采到没写过的图"，而 expectCompileOk 兜底。
	const size_t a0 = passIndexOf(d, kRtgiAtrous0PassName);
	const size_t a1 = passIndexOf(d, kRtgiAtrous1PassName);
	const size_t a2 = passIndexOf(d, kRtgiAtrous2PassName);
	REQUIRE(a0 != d.passes.size());
	REQUIRE(a1 != d.passes.size());
	REQUIRE(a2 != d.passes.size());
	CHECK(fixIdx < a0);        // 第 1 轮读 history_fix 刚写的 fixed / fixed2
	CHECK(a0 < a1);            // 第 2 轮读第 1 轮刚写的 A
	CHECK(a1 < a2);            // 第 3 轮读第 2 轮刚写的 B
	CHECK(a2 < lightIdx);      // 消费者读 upsampled 的 diffuse_full
	CHECK(d.passes[a0].kind == RgPassKind::compute);
	CHECK(d.passes[a2].kind == RgPassKind::compute);
	// 接线表逐格钉（round k 的 sizeFrom = 自己的输出；prev = 上一轮输出，round 0 = accum）：
	CHECK(d.passes[a0].compute.sizeFrom == std::string{kRtgiAtrousAName});
	CHECK(d.passes[a1].compute.sizeFrom == std::string{kRtgiAtrousBName});
	CHECK(d.passes[a2].compute.sizeFrom == std::string{kRtgiDiffuseName});
	CHECK(inputIndexOf(d.passes[a0], std::string{kRtgiFixedName}) != static_cast<size_t>(-1));
	// 🔴 round 0 **不重复声明** fixed（g_m1 与 g_prev 同槽由节点体映射表兑现，图侧引用同一
	// 附件两次会被 compile 拒）——a0 的输入里 fixed 恰出现一次。
	int fixedRefsInA0 = 0;
	for (const auto& i : d.passes[a0].inputs)
		if (i.attachment == std::string{kRtgiFixedName})
			++fixedRefsInA0;
	CHECK(fixedRefsInA0 == 1);
	CHECK(inputIndexOf(d.passes[a1], std::string{kRtgiAtrousAName}) != static_cast<size_t>(-1));
	CHECK(inputIndexOf(d.passes[a2], std::string{kRtgiAtrousBName}) != static_cast<size_t>(-1));
	CHECK(inputIndexOf(d.passes[a2], std::string{kRtgiFixed2Name}) != static_cast<size_t>(-1));
	// ── 全分辨率上采样 pass 的接线（最后一轮 à-trous 之后、light 之前）──
	// 读半分辨率 `rtgi_diffuse`（读错了 = 采到没写完的图，compile 的"读前置"或内容的双重错）
	// + depth/normal（引导）；写全分辨率 `rtgi_diffuse_full`；sizeFrom = 自己的全分辨率输出
	// （指半分辨率 = dispatch 只覆盖左上四分之一，画面整体缩小、边缘留黑）。
	const size_t up = passIndexOf(d, kRtgiUpsamplePassName);
	REQUIRE(up != d.passes.size());
	CHECK(a2 < up);
	CHECK(up < lightIdx);
	CHECK(d.passes[up].kind == RgPassKind::compute);
	CHECK(d.passes[up].compute.sizeFrom == std::string{kRtgiDiffuseFullName});
	CHECK(inputIndexOf(d.passes[up], std::string{kRtgiDiffuseName}) != static_cast<size_t>(-1));
	CHECK(inputIndexOf(d.passes[up], std::string{kRtgiDiffuseFullName}) == static_cast<size_t>(-1));
	CHECK(std::ranges::any_of(d.passes[up].outputs, [](const RgPassAttachment& o) {
		return o.attachment == std::string{kRtgiDiffuseFullName}
			&& o.usage == RgUsage::storageImageWrite;
	}));
	// 三张 à-trous 附件：storageImage=true（compute 写）且**不** history（纯逐帧，无 commit）。
	for (const auto name : {kRtgiAtrousAName, kRtgiAtrousBName, kRtgiDiffuseName}) {
		const auto it = std::ranges::find(d.attachments, std::string{name},
			&RgAttachmentDesc::name);
		REQUIRE(it != d.attachments.end());
		CHECK(it->format == std::string{kRtgiSignalFormat});
		CHECK(it->extentScale == kRtgiSignalScale);
		CHECK(it->storageImage == true);
		CHECK_FALSE(it->history);
	}
	// ── 全分辨率上采样那一刀：`rtgi_diffuse_full`（**不带 extentScale** = 跟随渲染网格）──
	// 变异红线：把它写成 extentScale = kRtgiSignalScale（或复用半分辨率名）→ 本条红（症状 =
	// 消费者采全分辨率像素中心坐标落到一张半分辨率图上，GI 整体错位/只覆盖左上四分之一）。
	const auto full = std::ranges::find(d.attachments, std::string{kRtgiDiffuseFullName},
		&RgAttachmentDesc::name);
	REQUIRE(full != d.attachments.end());
	CHECK(full->kind == RgAttachmentKind::offscreen);
	CHECK(full->format == std::string{kRtgiSignalFormat});
	CHECK(full->extentScale == 0.0f);   // 0 = 跟随渲染网格 = 全分辨率
	CHECK(full->storageImage == true);  // upsample 写（eGeneral）+ 消费者采（SRO）
	CHECK_FALSE(full->history);

	// ── 两个消费者各**恰好多一条** rtgi_accum 输入，且**追加在末尾**（既有输入原样在前）──
	// 变异红线：把 push_back 改成 insert(begin()) → 下面"前 before 条逐条相同"当场红
	// （症状 = 下游 taa / velocity / highlight 装饰把 rtgi_accum 认成场景色，整条链挪位）。
	for (const auto& [idx, old] : {std::pair{lightIdx, lightInputsBefore},
		                            std::pair{transIdx, transInputsBefore}}) {
		const auto& p = d.passes[idx];
		REQUIRE(p.inputs.size() == old.size() + 1);
		for (size_t i = 0; i < old.size(); ++i) {
			CHECK(p.inputs[i].attachment == old[i].attachment);
			CHECK(p.inputs[i].usage == old[i].usage);
		}
		const size_t at = inputIndexOf(p, std::string{kRtgiDiffuseFullName});
		CHECK(at == old.size());  // 末尾（= 既有输入全部在前）
		CHECK(p.inputs[at].usage == RgUsage::sampleRead);
		// 🔴 消费者**不再**读 signal / accum / 半分辨率 diffuse（全分辨率上采样那一刀把那条边
		// 从 `rtgi_diffuse` 换到 `rtgi_diffuse_full`——链末端换名、只换一条边，不是新增一条）。
		CHECK(inputIndexOf(p, std::string{kRtgiSignalName}) == static_cast<size_t>(-1));
		CHECK(inputIndexOf(p, std::string{kRtgiAccumName}) == static_cast<size_t>(-1));
		CHECK(inputIndexOf(p, std::string{kRtgiDiffuseName}) == static_cast<size_t>(-1));
	}
	// 整图可编译 = 「读先于写」与布局链自洽（temporal 的 eGeneral 写 → 两个消费者的 SRO 读
	// → commit 的 Tsrc 读），而 `rtgi_hist` 的 history 豁免与"必须被写"两条也同时被验到
	// （删掉 commit blit → expectCompileFail 那条历史规则红，见下面的反向段）。
	// P3a2a：AS 在编译产物里 aspect 空、无 barrier、无 beginRendering 条目；其余附件照常产
	// barrier（阳性锚点，否则"AS 零 barrier"恒真）。
	registerAccelerationStructure(kSceneTlasResourceName);
	const auto compiled = compileRenderGraph(d);
	REQUIRE(compiled.has_value());
	const auto asIt = std::ranges::find(compiled->attachments,
		std::string{kSceneTlasResourceName}, &RgCompiledAttachment::name);
	REQUIRE(asIt != compiled->attachments.end());
	const auto asSlot = static_cast<RgAttachmentSlot>(asIt - compiled->attachments.begin());
	CHECK(compiled->attachments[asSlot].aspect == vk::ImageAspectFlags{});
	CHECK(compiled->attachments[asSlot].resident);  // P3a2c1：图外生产、图内只读透传
	uint32_t totalBarriers = 0;
	for (const auto& p : compiled->passes) {
		totalBarriers += static_cast<uint32_t>(p.barriers.size());
		for (const auto& b : p.barriers)
			CHECK_MESSAGE(b.attachment != asSlot, "AS 附件出现在 barrier 计划里（pass=" << p.name << "）");
		for (const auto& c : p.colors)
			CHECK(c.slot != asSlot);
		const bool depthIsAs = p.depth.has_value() && p.depth->slot == asSlot;
		CHECK_FALSE(depthIsAs);
		const bool blitIsAs = p.blitTarget.has_value() && *p.blitTarget == asSlot;
		CHECK_FALSE(blitIsAs);
	}
	CHECK_MESSAGE(totalBarriers >= 1, "其余附件必须照常产 barrier，否则 AS 零 barrier 断言空真");

	// ── transparent 缺席（自定义图没画透明段）：light 仍接，装饰**不算失败** ──
	// 变异红线：把那条 state 名单写成"两个都必须命中否则 return false" → 本段红
	// （症状 = 自定义图 + rtgi.realtime=true 直接拒启动，而图里其实只有一个消费者）。
	auto d2 = deferredRenderGraphDesc();
	const size_t drop = passIndexOf(d2, "transparent");
	REQUIRE(drop != d2.passes.size());
	d2.passes.erase(d2.passes.begin() + static_cast<long>(drop));
	REQUIRE(decorateRtgiTracePass(d2, /*skyNee=*/false, /*restir=*/false, /*spatial=*/false, /*nrdShape=*/false));
	const size_t light2 = passIndexOf(d2, "light");
	CHECK(inputIndexOf(d2.passes[light2], std::string{kRtgiDiffuseFullName})
		== d2.passes[light2].inputs.size() - 1);
	expectCompileOk(d2);

	// ── 反向对照（阳性锚点的另一半）：**不装饰**时两个消费者都不许有这条边 ──
	// 门关 = 装饰器根本不调（main_graph 的 decorateRtgiTraceOrThrow 判门），本段钉的就是
	// 「门关的图与今天的出厂图逐字相同」在单测这一层的对应物——四枚截图锚量的是像素，
	// 这一条量的是图声明，两者独立。
	auto d3 = deferredRenderGraphDesc();
	CHECK(inputIndexOf(d3.passes[passIndexOf(d3, "light")], std::string{kRtgiDiffuseFullName})
		== static_cast<size_t>(-1));
	CHECK(inputIndexOf(d3.passes[passIndexOf(d3, "transparent")], std::string{kRtgiDiffuseFullName})
		== static_cast<size_t>(-1));
	for (const auto name : {kRtgiSignalName, kRtgiAccumName, kRtgiHistName, kRtgiAccum2Name,
		                    kRtgiHist2Name, kRtgiFixedName, kRtgiFixed2Name, kRtgiAtrousAName,
		                    kRtgiAtrousBName, kRtgiDiffuseName, kRtgiDiffuseFullName,
		                    kSceneTlasResourceName})
		CHECK(std::ranges::find(d3.attachments, std::string{name},
			&RgAttachmentDesc::name) == d3.attachments.end());
	for (const auto name : {kRtgiTracePassName, kRtgiTemporalPassName, kRtgiHistoryFixPassName,
		                    kRtgiCommitPassName, kRtgiCommit2PassName, kRtgiAtrous0PassName,
		                    kRtgiAtrous1PassName, kRtgiAtrous2PassName, kRtgiUpsamplePassName})
		CHECK(passIndexOf(d3, name) == d3.passes.size());
}

TEST_CASE("rtgi 历史附件的**阳性**判据：删掉帧末 rtgi_commit → compile 硬失败且点名历史规则") {
	// 这条是变异自检「把 commit blit 删掉」的常驻化。为什么必须常驻而不是"做一次就扔"：
	// `rtgi_hist` 声明了 history=true，而图对它的唯一约束就是「帧内必须至少有一个 pass 写它」
	// （`render_graph_impl` 的第⑤步）。删掉 blit 后**其余一切照编得过**——temporal 照采、
	// 消费者照吃、画面照动，只是历史永远是未初始化内容。那正是本项目反复登记的
	// 「看起来已完工的半吊子」，而四枚截图锚在门关态对它结构性失明。
	auto d = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(d, /*skyNee=*/false, /*restir=*/false, /*spatial=*/false, /*nrdShape=*/false));
	registerAccelerationStructure(kSceneTlasResourceName);  // P3a2a：scene_tlas 编译前置
	const size_t commitIdx = passIndexOf(d, kRtgiCommitPassName);
	REQUIRE(commitIdx != d.passes.size());
	d.passes.erase(d.passes.begin() + static_cast<long>(commitIdx));
	// 断言**两条**子串：一条点名附件名（带单引号，本文件 `expectCompileFailNaming` 那条纪律）、
	// 一条点名"never written"。只断失败会把「references unknown attachment」之类的别的错误
	// 读成过（断言要能区分正确的拒绝与碰巧的拒绝）。
	const auto r = compileRenderGraph(d);
	INFO(errOf(r));
	CHECK_FALSE(r.has_value());
	if (r.has_value())
		return;
	const std::string& msg = r.error().message;
	CHECK(msg.find("'" + std::string{kRtgiHistName} + "'") != std::string::npos);
	CHECK(msg.find("never written") != std::string::npos);
}

TEST_CASE("rtgi 二阶矩历史附件的**阳性**判据：删掉帧末 rtgi_commit2 → compile 硬拒且点名 'rtgi_hist2'") {
	// 逐字照上面 rtgi_commit 那条（去噪第一刀把它的形态复制到第二条历史）。为什么两条都要常驻：
	// `rtgi_hist2` 同样声明了 history=true，删掉 commit2 后其余一切照编得过——temporal 照采
	// 一份**永远是未初始化内容**的二阶矩历史，方差从第一帧起就是错的，而画面"看着更像收敛了"
	// （未初始化读在多数驱动上 = 全零 ⟹ var = m2−m1² 偏负被 clamp 到 0 ⟹ à-trous 退化成纯空间
	// 均值滤波）。这正是"看起来更好"的静默错，四枚门关锚对它结构性失明。
	auto d = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(d, /*skyNee=*/false, /*restir=*/false, /*spatial=*/false, /*nrdShape=*/false));
	registerAccelerationStructure(kSceneTlasResourceName);  // P3a2a：scene_tlas 编译前置
	const size_t commit2Idx = passIndexOf(d, kRtgiCommit2PassName);
	REQUIRE(commit2Idx != d.passes.size());
	d.passes.erase(d.passes.begin() + static_cast<long>(commit2Idx));
	const auto r = compileRenderGraph(d);
	INFO(errOf(r));
	CHECK_FALSE(r.has_value());
	if (r.has_value())
		return;
	const std::string& msg = r.error().message;
	CHECK(msg.find("'" + std::string{kRtgiHist2Name} + "'") != std::string::npos);
	CHECK(msg.find("never written") != std::string::npos);
}

TEST_CASE("rtgi.sky_nee 的图声明：门开时 skynee 插在 trace 之后且 temporal **换名**吃新 signal；门关时两者都不存在") {
	// 这条量的是**图声明**，与四枚截图锚（量像素）独立。它要挡的两个静默错：
	//   ① 门关却插了 pass —— 出厂默认行为被改，逐位锚会红（那是好事）；
	//   ② 门开插了 pass 但 temporal 仍吃旧的 rtgi_signal —— **一条没人读的边不会报错**，
	//      图照编得过、画面照动，只是水波一点不减。这类「加了东西但没接上」正是四枚锚
	//      结构性失明、只能靠图声明断言抓的形态。
	auto off = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(off, /*skyNee=*/false, /*restir=*/false, /*spatial=*/false, /*nrdShape=*/false));
	CHECK(passIndexOf(off, kRtgiSkyNeePassName) == off.passes.size());
	CHECK(std::ranges::find(off.attachments, std::string{kRtgiSignalNeeName},
		&RgAttachmentDesc::name) == off.attachments.end());
	CHECK(inputIndexOf(off.passes[passIndexOf(off, kRtgiTemporalPassName)],
		std::string{kRtgiSignalName}) != static_cast<size_t>(-1));

	auto on = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(on, /*skyNee=*/true, /*restir=*/false, /*spatial=*/false, /*nrdShape=*/false));
	const size_t traceIdx = passIndexOf(on, kRtgiTracePassName);
	const size_t neeIdx = passIndexOf(on, kRtgiSkyNeePassName);
	REQUIRE(neeIdx == traceIdx + 1);  // 紧跟 trace：它读的 rtgi_signal 就是 trace 刚写的
	CHECK(passIndexOf(on, kRtgiTemporalPassName) == neeIdx + 1);

	// temporal 的 signal 输入**换名**（不是新增一条边）：槽位名不变、吃的附件变。
	const size_t temporalIdx = passIndexOf(on, kRtgiTemporalPassName);
	CHECK(inputIndexOf(on.passes[temporalIdx], std::string{kRtgiSignalName})
		== static_cast<size_t>(-1));
	CHECK(inputIndexOf(on.passes[temporalIdx], std::string{kRtgiSignalNeeName})
		!= static_cast<size_t>(-1));

	// skynee 自己的读写面：写新 signal（storage image 档），读 trace 的 signal + 深度 + 法线。
	const auto& nee = on.passes[neeIdx];
	CHECK(nee.kind == RgPassKind::compute);
	REQUIRE(nee.outputs.size() == 1);
	CHECK(nee.outputs[0].attachment == std::string{kRtgiSignalNeeName});
	CHECK(nee.outputs[0].usage == RgUsage::storageImageWrite);
	CHECK(inputIndexOf(nee, std::string{kRtgiSignalName}) != static_cast<size_t>(-1));
	CHECK(inputIndexOf(nee, std::string{kDepthName}) != static_cast<size_t>(-1));
	CHECK(inputIndexOf(nee, std::string{"gbuffer_normal"}) != static_cast<size_t>(-1));
	// P3a2a：skynee 也真的读 g_tlas（binding 0）⟹ 末尾 asRead（与 trace 同表）。
	CHECK(nee.inputs.back().attachment == std::string{kSceneTlasResourceName});
	CHECK(nee.inputs.back().usage == RgUsage::asRead);
	// dispatch 尺寸来源 = 它自己写的那张图（与 trace 同缩放档，不是跟随全分辨率窗口）。
	CHECK(nee.compute.sizeFrom == std::string{kRtgiSignalNeeName});
	CHECK(nee.compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});

	// 新附件的形态与 rtgi_signal 同档（同格式、同缩放、同为 storage image 输出、非 history）。
	const auto att = std::ranges::find(on.attachments, std::string{kRtgiSignalNeeName},
		&RgAttachmentDesc::name);
	REQUIRE(att != on.attachments.end());
	CHECK(att->kind == RgAttachmentKind::offscreen);
	CHECK(att->format == std::string{kRtgiSignalFormat});  // 不抄字面量：与 signal 同一真相源
	CHECK(att->storageImage == true);
	CHECK(att->history == false);
	const auto signal = std::ranges::find(on.attachments, std::string{kRtgiSignalName},
		&RgAttachmentDesc::name);
	REQUIRE(signal != on.attachments.end());
	CHECK(att->extentScale == signal->extentScale);

	// 阳性锚点的另一半：整图可编译（读先于写、布局链自洽）。
	// 变异红线：把插入位置挪到 light 之后 → 本行红（skynee 读不到本帧 signal，编译期就拒，
	// 说明这条边真的在承重）；只加 pass 不换 temporal 输入名 → 上面那两条换名断言红。
	expectCompileOk(on);
}

// ── ReSTIR GI（门 `rtgi.restir`）的图形态：三条 pass + 十八张图 + 七条历史提交 ────────────────
//
// 与上面 skynee 那条同一条量法（量**图声明**，与逐位截图锚独立）。要挡的静默错按代价排：
//   ① 门关却插了 pass / 落了附件 —— 出厂默认行为被改（四枚逐位锚会红，那是好事）；
//   ② 门开却**留着**对照臂那五张附件 —— 白分配五张半分辨率图 + 每帧两条无人读的 blit，
//      而「附件从未被读」的 warning 只在 checks 里响，不在验收上响；
//   ③ 门开插了三条 pass 但 resolve 写的不是 `rtgi_fixed` —— **一条没人读的边不会报错**；
//   ④ reservoir 少接一张 —— 画面照动、compile 照过、VVL 照静默，只有一个字段是错的；
//   ⑤ 🔴 **第 2 段新增，代价最高的一条**：resolve 的输入接回 **init** 的四张而不是 temporal
//      的四张。它**不会崩、不会 compile 红、不会 VVL 响**，画面与门关 K=4 逐位相同，
//      唯一后果是每帧白跑一条带可见性射线的 pass —— 那正是本项目反复要抓的
//      「看起来已完工的半吊子」。下面「resolve 读 temporal 四张且**不读** init 四张」
//      那组正反双向断言是它唯一的机器判据。
//   ⑥ commit blit 与 temporal 输出**错位配对**（hist1 接 temporal0）—— 症状是
//      "normal/M 通道读到上一帧的 radiance/age"，一整类不报错的垃圾。第 2.5 段起配对由
//      `RgHistoryCommit` 三元组表达（pass 名 + 源 + 目的住同一个元素），错位**在类型上**
//      表达不出来；本用例判的是三元组的**内容**仍是那七对正确的图。
//   ⑦ 🔴 **第 2.5 段新增**：primary 接收面的三张当前图 / 三张历史图**没接上**。
//      它的失效形态与 ⑤ 同族：画面照动、compile 照过、VVL 照静默，只是 temporal 的表面
//      匹配退回"拿当前 G-buffer 当上一帧"—— 而那正是第 2 段实测**结构上失效**的判据
//      （接受率 100%、切机位后也不拒，读数 → `restir_temporal.comp.slang` 文件头）。
//      所以"这三张图在不在图里"不是洁癖，是那条判据有没有在跑的**唯一**机器证据。
//   ⑧ 🔴 **第 3 段新增，与 ⑤ 同族**：resolve 的输入接回 **temporal** 的四张而不是 spatial 的
//      四张。代价比 ⑤ 当年更隐蔽——接回 temporal 只等于"少一层同帧去噪"，画面看着正常、
//      spatial 每帧照跑、GPU 时间照付，VVL 全程静默。判据 = 「resolve 读 spatial 四张」的
//      正向 + 「不读 temporal 四张、不读 init 四张」的反向，三组一起写。
//      同族第二条：spatial **不该有任何跨帧边**（不读 hist、不读接收面历史、不被任何
//      commit blit 碰）。"没有跨帧状态"是本段"结构上不可能产生运动瞬态"这条论证的
//      实现侧根据，多一条跨帧边就把它作废了。
// ⚠ 本用例的"门开"= `restir = true` **且** `restir_spatial = true`（第 3 段那两档一起开）。
// 第 4 刀把 spatial 拆成独立门之后，"restir 开而 spatial 关"（= 出厂实验臂的默认形态）由
// 下面那条 `rtgi.restir_spatial 的门控` 用例单独判，两档各测一遍，不共用断言。
TEST_CASE("rtgi.restir + restir_spatial 的图声明：门开时四条 pass 替换生产段、二十二张图齐、七条历史提交按三元组配对；门关时全不存在") {
	// ── 门关（出厂默认）：ReSTIR 的一切都不在图里 ──
	auto off = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(off, /*skyNee=*/false, /*restir=*/false, /*spatial=*/false, /*nrdShape=*/false));
	CHECK(passIndexOf(off, kRestirInitPassName) == off.passes.size());
	CHECK(passIndexOf(off, kRestirTemporalPassName) == off.passes.size());
	CHECK(passIndexOf(off, kRestirSpatialPassName) == off.passes.size());
	CHECK(passIndexOf(off, kRestirResolvePassName) == off.passes.size());
	for (const auto name : {kRestirReservoir0Name, kRestirReservoir1Name, kRestirReservoir2Name,
				kRestirVarianceName, kRestirTemporal0Name, kRestirTemporal1Name,
				kRestirTemporal2Name, kRestirTemporalMetaName, kRestirHist0Name,
				kRestirHist1Name, kRestirHist2Name, kRestirHistMetaName,
				kRestirSurface0Name, kRestirSurface1Name, kRestirSurface2Name,
				kRestirSurfaceHist0Name, kRestirSurfaceHist1Name, kRestirSurfaceHist2Name,
				kRestirSpatial0Name, kRestirSpatial1Name, kRestirSpatial2Name,
				kRestirSpatialMetaName})
		CHECK(std::ranges::find(off.attachments, std::string{name}, &RgAttachmentDesc::name)
			== off.attachments.end());
	// 🔴 七条历史提交 blit 也不在图里（判据 ⑥ 的反向半边：门关 = 一条都不发，
	// 而不是"发了但写一张不存在的附件"，那条 compile 会红，反倒是好事）。
	for (const auto& c : kRestirCommits)
		CHECK(passIndexOf(off, c.passName) == off.passes.size());
	// 对照臂那三条照在（门关 = 逐字原行为，四枚出厂锚的前提）。
	CHECK(passIndexOf(off, kRtgiTracePassName) != off.passes.size());
	CHECK(passIndexOf(off, kRtgiTemporalPassName) != off.passes.size());
	CHECK(passIndexOf(off, kRtgiHistoryFixPassName) != off.passes.size());
	// 🔴 阳性半边（与下面那条"门开不申报"配对，缺一条就是半边判据）：对照臂**五张都在**。
	// 为什么现在要钉这条：`/readback` 的 debug 白名单收了 `rtgi_signal`（原始入射 L 的读回出口，
	// 理由见 `raw_image.cppm` 白名单头注），而"它到底在不在图里"就是那条臂的语义前提 ——
	// 只钉反向半边时，"对照臂哪天也不申报了"会让那枚白名单条目静默变成永远 404 的死名字。
	for (const auto name : {kRtgiSignalName, kRtgiAccumName, kRtgiAccum2Name, kRtgiHistName,
			 kRtgiHist2Name})
		CHECK(std::ranges::find(off.attachments, std::string{name}, &RgAttachmentDesc::name)
			!= off.attachments.end());

	// ── 门开：生产段换成三条，对照臂那三条一条都不在 ──
	auto on = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(on, /*skyNee=*/false, /*restir=*/true, /*spatial=*/true, /*nrdShape=*/false));
	const size_t initIdx = passIndexOf(on, kRestirInitPassName);
	const size_t temporalIdx = passIndexOf(on, kRestirTemporalPassName);
	const size_t spatialIdx = passIndexOf(on, kRestirSpatialPassName);
	const size_t resolveIdx = passIndexOf(on, kRestirResolvePassName);
	REQUIRE(initIdx != on.passes.size());
	// P3a2a：init 读 g_tlas（binding 0）⟹ 末尾 asRead；restir_temporal 不读 ⟹ 没有这条边。
	CHECK(on.passes[initIdx].inputs.back().attachment == std::string{kSceneTlasResourceName});
	CHECK(on.passes[initIdx].inputs.back().usage == RgUsage::asRead);
	CHECK(inputIndexOf(on.passes[temporalIdx], std::string{kSceneTlasResourceName})
		== static_cast<size_t>(-1));
	// 🔴 四条的**相对顺序**是判据：temporal 读 init 本帧刚写的四张、spatial 读 temporal 本帧
	// 刚写的四张、resolve 读 **spatial** 本帧刚写的四张。顺序反了 = 读前置编译期拒（响亮），
	// 所以这里量的不是"会不会红"，而是"插入基准有没有随生产段条数漂"（写死 `lightIdx + 1`
	// 的那版会把 resolve 插到 temporal 之前，compile 红 —— 但报错点离根因隔了两个函数）。
	REQUIRE(temporalIdx == initIdx + 1);
	REQUIRE(spatialIdx == initIdx + 2);
	REQUIRE(resolveIdx == initIdx + 3);
	CHECK(passIndexOf(on, kRtgiTracePassName) == on.passes.size());
	CHECK(passIndexOf(on, kRtgiTemporalPassName) == on.passes.size());
	CHECK(passIndexOf(on, kRtgiHistoryFixPassName) == on.passes.size());
	CHECK(passIndexOf(on, kRtgiSkyNeePassName) == on.passes.size());

	// 判据 ②：对照臂独有的五张附件**不申报**（写者与读者都被替换掉了）。
	for (const auto name : {kRtgiSignalName, kRtgiAccumName, kRtgiAccum2Name, kRtgiHistName,
			 kRtgiHist2Name})
		CHECK(std::ranges::find(on.attachments, std::string{name}, &RgAttachmentDesc::name)
			== on.attachments.end());
	// 对照臂帧末两条 commit blit 也不发（它们要写的 hist/hist2 在本臂没申报）。
	CHECK(passIndexOf(on, kRtgiCommitPassName) == on.passes.size());
	CHECK(passIndexOf(on, kRtgiCommit2PassName) == on.passes.size());

	// 去噪尾**原样复用**（这是本段读数可归因到「时域复用」一件事上的图侧前提）。
	CHECK(passIndexOf(on, kRtgiAtrous0PassName) == resolveIdx + 1);
	CHECK(passIndexOf(on, kRtgiUpsamplePassName) != on.passes.size());
	for (const auto& stage : kRtgiAtrousStages)
		CHECK(passIndexOf(on, stage.passName) != on.passes.size());

	// ── init 的读写面 ──
	const auto& init = on.passes[initIdx];
	CHECK(init.kind == RgPassKind::compute);
	CHECK(init.state == std::string{kRestirInitPassName});  // state 名 = 注册表条目名
	// 判据 ④：七条 storageImageWrite 输出**齐**（少一条 = 那条通道指到别的图的 storage 槽，
	// 画面照动、compile 照过、VVL 照静默 —— 本行是它唯一的机器判据）。
	// 🔴 第 2.5 段起第 5/6/7 条 = primary 接收面（判据 ⑦）：它们与 reservoir 四张**同一次 dispatch**
	//   写（另开一条 pass 重建 P/N/材质 = 第二个 uv/深度纹素口径），条数断言一并覆盖它们。
	REQUIRE(init.outputs.size() == 7);
	for (size_t i = 0; i < kRestirReservoirNames.size(); ++i) {
		CHECK(init.outputs[i].attachment == std::string{kRestirReservoirNames[i]});
		CHECK(init.outputs[i].usage == RgUsage::storageImageWrite);
	}
	CHECK(init.outputs[3].attachment == std::string{kRestirVarianceName});
	CHECK(init.outputs[3].usage == RgUsage::storageImageWrite);
	for (size_t i = 0; i < kRestirSurfaceImageNames.size(); ++i) {
		CHECK(init.outputs[4 + i].attachment == std::string{kRestirSurfaceImageNames[i]});
		CHECK(init.outputs[4 + i].usage == RgUsage::storageImageWrite);
	}
	CHECK(inputIndexOf(init, std::string{kDepthName}) != static_cast<size_t>(-1));
	CHECK(inputIndexOf(init, std::string{kGBufferNormalName}) != static_cast<size_t>(-1));
	CHECK(init.compute.sizeFrom == std::string{kRestirReservoir0Name});
	CHECK(init.compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});

	// ── temporal 的读写面（第 2 段新增）──
	const auto& temporal = on.passes[temporalIdx];
	CHECK(temporal.kind == RgPassKind::compute);
	CHECK(temporal.state == std::string{kRestirTemporalPassName});
	REQUIRE(temporal.outputs.size() == 4);
	for (size_t i = 0; i < kRestirTemporalImageNames.size(); ++i) {
		CHECK(temporal.outputs[i].attachment == std::string{kRestirTemporalImageNames[i]});
		CHECK(temporal.outputs[i].usage == RgUsage::storageImageWrite);
	}
	// 输入 = depth + normal + init 四张 + hist 四张 + **接收面历史三张** = **13 条**。
	// 🔴 判的是条数而不是"每条都在"：条数少一条的形态是"某张图根本没接"，
	// 而 `inputIndexOf` 逐条查在漏接**同一张**时也会红，两者等价；但条数断言额外能抓
	// "多接一条"（多一条边 = 节点体多一条没映射的描述符，VVL 报布局不符）。
	REQUIRE(temporal.inputs.size() == 13);
	CHECK(inputIndexOf(temporal, std::string{kDepthName}) != static_cast<size_t>(-1));
	CHECK(inputIndexOf(temporal, std::string{kGBufferNormalName}) != static_cast<size_t>(-1));
	for (const auto name : kRestirInitImageNames)
		CHECK(inputIndexOf(temporal, std::string{name}) != static_cast<size_t>(-1));
	for (const auto name : kRestirHistImageNames)
		CHECK(inputIndexOf(temporal, std::string{name}) != static_cast<size_t>(-1));
	// 判据 ⑦：三张接收面历史**必须**是 temporal 的输入（缺了 = 表面匹配/材质判据退化）。
	for (const auto name : kRestirSurfaceHistImageNames)
		CHECK(inputIndexOf(temporal, std::string{name}) != static_cast<size_t>(-1));
	// 🔴 反向半边：temporal 读的是接收面**历史**，不是本帧那三张（读成本帧那三张 = 拿自己
	// 与自己比相似度，距离恒 0、判据恒过 —— 第 2 段那个失效形态的另一种写法，不报错）。
	for (const auto name : kRestirSurfaceImageNames)
		CHECK(inputIndexOf(temporal, std::string{name}) == static_cast<size_t>(-1));
	CHECK(temporal.compute.sizeFrom == std::string{kRestirTemporal0Name});
	CHECK(temporal.compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});

	// 判据 ⑨（第 3 段，被一次真实的插入基准错逼出来的）：**去噪尾整段必须在 light 之前**。
	// 为什么这条最值钱的断言此前不存在：`insertRestirPasses` 的返回值 = 去噪尾的插入基准，
	// 而它的偏移全是**相对原始 lightIdx 的绝对量**（每插一条 pass，light 自己也被推后一格）。
	// 加 spatial 时把返回值从 +3 改成 +4（"最后一条之后一格"的直觉），现场是
	// `light` 读到**本帧还没人写过**的 `rtgi_diffuse_full` ⟹ 图编译期响亮拒绝。
	// 它今天红得起来，是因为**恰好** light 声明了那条输入边；而"resolve 排到 light 之后"
	// 这件事本身（写 fixed 排到读 fixed 之后）图是**不报**的 —— 症状只是 GI 慢一帧。
	// ⟹ 判据按四条 pass 与 upsample / light 的**下标全序**写，不判"存在"。
	{
		const size_t upIdx = passIndexOf(on, kRtgiUpsamplePassName);
		const size_t litIdx = passIndexOf(on, std::string_view{"light"});
		CHECK(upIdx != on.passes.size());
		CHECK(litIdx != on.passes.size());
		CHECK(initIdx < temporalIdx);
		CHECK(temporalIdx < spatialIdx);
		CHECK(spatialIdx < resolveIdx);
		CHECK(resolveIdx < passIndexOf(on, kRtgiAtrous0PassName));
		CHECK(passIndexOf(on, kRtgiAtrous2PassName) < upIdx);
		CHECK(upIdx < litIdx);   // 🔴 这一条就是本次实测红过的那条
	}

	// ── spatial 的读写面（第 3 段新增）──
	const auto& spatial = on.passes[spatialIdx];
	CHECK(spatial.kind == RgPassKind::compute);
	CHECK(spatial.state == std::string{kRestirSpatialPassName});
	REQUIRE(spatial.outputs.size() == 4);
	for (size_t i = 0; i < kRestirSpatialImageNames.size(); ++i) {
		CHECK(spatial.outputs[i].attachment == std::string{kRestirSpatialImageNames[i]});
		CHECK(spatial.outputs[i].usage == RgUsage::storageImageWrite);
	}
	// 输入 = depth + normal + **albedo**（材质相似）+ temporal 四张 + **scene_tlas/asRead**（P3a2a）= **8 条**。
	// 🔴 判条数不判"每条都在"的理由逐字同 temporal 那段（条数断言额外能抓"多接一条"）。
	REQUIRE(spatial.inputs.size() == 8);
	CHECK(spatial.inputs.back().attachment == std::string{kSceneTlasResourceName});
	CHECK(spatial.inputs.back().usage == RgUsage::asRead);
	CHECK(inputIndexOf(spatial, std::string{kDepthName}) != static_cast<size_t>(-1));
	CHECK(inputIndexOf(spatial, std::string{kGBufferNormalName}) != static_cast<size_t>(-1));
	CHECK(inputIndexOf(spatial, std::string{kGBufferAlbedoName}) != static_cast<size_t>(-1));
	for (const auto name : kRestirTemporalImageNames)
		CHECK(inputIndexOf(spatial, std::string{name}) != static_cast<size_t>(-1));
	// 🔴 反向半边 ①：spatial **不读** init 的四张。读了就是"合并的是没过时域的那一份"，
	//   与规格 §6.1 的 pass 顺序相反；本臂（M=0）下两者逐位相同 ⟹ **画面看不出来**，
	//   只有这条断言能看出输入接错了一批。
	for (const auto name : kRestirInitImageNames)
		CHECK(inputIndexOf(spatial, std::string{name}) == static_cast<size_t>(-1));
	// 🔴 反向半边 ②：spatial **不读**任何 hist / 接收面历史 —— 本段没有跨帧状态是它的
	//   存在理由（"spatial 结构上不可能产生运动瞬态"），多一条跨帧边就是打自己脸。
	for (const auto name : kRestirHistImageNames)
		CHECK(inputIndexOf(spatial, std::string{name}) == static_cast<size_t>(-1));
	for (const auto name : kRestirSurfaceHistImageNames)
		CHECK(inputIndexOf(spatial, std::string{name}) == static_cast<size_t>(-1));
	CHECK(spatial.compute.sizeFrom == std::string{kRestirSpatial0Name});
	CHECK(spatial.compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});

	// ── resolve 的读写面（判据 ③：输出必须是**既有的** fixed / fixed2）──
	const auto& resolve = on.passes[resolveIdx];
	REQUIRE(resolve.outputs.size() == 2);
	CHECK(resolve.outputs[0].attachment == std::string{kRtgiFixedName});
	CHECK(resolve.outputs[1].attachment == std::string{kRtgiFixed2Name});
	// 🔴🔴 判据 ⑤ 的正反双向半边（本用例最值钱的两组断言）。第 3 段起正向换成 **spatial**：
	// 正向 = resolve 读 spatial 的四张；反向 = resolve **不读** temporal 的四张；
	// 标准 final MIS 另行正向要求读 init 的四张（本仓的 initial sample reservoir 来源）。
	// 只写正向的话，"三组都接"也能过，而那是同一个静默错的另一种形态（读哪一张由描述符
	// 顺序决定，而节点体的顺序与图声明的顺序是两条独立的路）。
	// ⚠ 第 3 段把"接回上一段"这条错路的**代价**放大了：接回 temporal 只等于"少一层同帧去噪"，
	//   画面看着正常、spatial 每帧照跑、GPU 时间照付 —— 正是本项目反复要抓的
	//   「看起来已完工的半吊子」，而这条反向断言是它唯一的机器判据。
	for (const auto name : kRestirSpatialImageNames)
		CHECK(inputIndexOf(resolve, std::string{name}) != static_cast<size_t>(-1));
	for (const auto name : kRestirTemporalImageNames)
		CHECK(inputIndexOf(resolve, std::string{name}) == static_cast<size_t>(-1));
	// 标准 final MIS：resolve 额外读 init 的四张作为 initial sample reservoir。
	for (const auto name : kRestirInitImageNames)
		CHECK(inputIndexOf(resolve, std::string{name}) != static_cast<size_t>(-1));
	// ⚠ 第 5 刀换向：本 pass **要读** gbuffer_normal（天空亮格 NEE 的 cosθ）。原来这条反向
	// 断言守的是"不多绑一条边"（那时它只做 final shading，色度已在 reservoir.radiance 里）。
	// 现在正向钉它，且**恒在**不按 `rtgi.sky_nee` 分叉 —— 图边与节点体的描述符是两条独立的
	// 路，两边同进同退才不会漂（本仓实测过只改一边的静默错）。
	CHECK(inputIndexOf(resolve, std::string{kGBufferNormalName}) != static_cast<size_t>(-1));
	CHECK(resolve.compute.sizeFrom == std::string{kRtgiFixedName});
	// P3a2a：resolve 真的读 g_tlas（binding 8）⟹ 末尾 asRead。
	CHECK(resolve.inputs.back().attachment == std::string{kSceneTlasResourceName});
	CHECK(resolve.inputs.back().usage == RgUsage::asRead);

	// ── 十八张图的形态：rgba32_sfloat（**不是** rgba16_sfloat）+ 半分辨率 ──
	// 格式判据不是洁癖：weightSum = 1/pdf 能冲到 1e7，fp16 的 65504 上限会**静默夹住**它，
	// 症状是"少数像素的 GI 突然变成常数"，既不崩也不 VVL 响。
	// 🔴 三个 flag 组（storage/history）就是三张表的差别，逐组点名：
	//  · init 四张 + temporal 四张 = compute 写 ⟹ storageImage=true、history=false；
	//  · hist 四张 = 帧末 blit 写 ⟹ storageImage=**false**（多给一枚 STORAGE usage 会被
	//    启动期与逐帧两侧 `checkSpec` 的项数对账报漂移）、history=**true**（跨帧读豁免读前置）。
	for (const auto name : kRestirInitImageNames)
		CHECK(restirAttachmentShape(on, name, /*storage=*/true, /*history=*/false));
	for (const auto name : kRestirTemporalImageNames)
		CHECK(restirAttachmentShape(on, name, /*storage=*/true, /*history=*/false));
	for (const auto name : kRestirHistImageNames)
		CHECK(restirAttachmentShape(on, name, /*storage=*/false, /*history=*/true));
	// 判据 ⑦：接收面三张当前图 = compute 写（storage），三张历史 = 帧末 blit 写（history）。
	// 🔴 规格与 reservoir 那批**逐字相同**是刻意的（同格式同缩放）：漂了就换描述符种类，
	//   启动期与逐帧两侧 `checkSpec` 的项数对账会报 —— 这里判的是"图声明侧"的同一件事。
	for (const auto name : kRestirSurfaceImageNames)
		CHECK(restirAttachmentShape(on, name, /*storage=*/true, /*history=*/false));
	for (const auto name : kRestirSurfaceHistImageNames)
		CHECK(restirAttachmentShape(on, name, /*storage=*/false, /*history=*/true));
	// 判据 ⑧（第 3 段）：spatial 四张 = compute 写（storage），且**一律不是 history**。
	// 🔴 `history=true` 在这里是**错的**：本段没有跨帧状态，给了就等于申报一条"本帧没人写
	//   却要跨帧读"的边，而那条豁免会让"某帧真的漏写"这件事静默通过。
	for (const auto name : kRestirSpatialImageNames)
		CHECK(restirAttachmentShape(on, name, /*storage=*/true, /*history=*/false));

	// ── 判据 ⑥：七条 commit blit 的三元组**内容**逐条对账，且在图末 ──
	// 🔴 期望值**不抄 `restirCommits(true)`**（抄它 = 恒真断言，那张表整个写错也测不出来 ——
	//   正是「单一来源不承重、访问路径必须消费那个来源」那条反的形态）。这里按
	//   "哪张源该进哪张目的"这条**语义**独立写死，表与语义不一致就红。
	constexpr std::array<std::pair<std::string_view, std::string_view>, 7> kWantCommits{{
		{kRestirSpatial0Name, kRestirHist0Name},
		{kRestirSpatial1Name, kRestirHist1Name},
		{kRestirSpatial2Name, kRestirHist2Name},
		{kRestirSpatialMetaName, kRestirHistMetaName},
		{kRestirSurface0Name, kRestirSurfaceHist0Name},
		{kRestirSurface1Name, kRestirSurfaceHist1Name},
		{kRestirSurface2Name, kRestirSurfaceHist2Name}}};
	// 🔴 判据 ⑧ 的另一半（标准 ST-ReSTIR）：spatial 门开时前四条提交的源必须是 **spatial**
	// 四张（下一帧 temporal 读上一帧最终结果；规格 §6.1 的帧末 blit 源），**不许**退回 temporal。退回的症状 = spatial 每帧照跑、画面照动、VVL 照静默，
	// 但跨帧累积又变成 temporal-only —— 正是这条测试要抓的"看起来改了、实际没改"。
	const auto& commits = restirCommits(/*spatial=*/true);
	for (const auto& c : commits)
		CHECK(std::ranges::find(kRestirTemporalImageNames, c.source)
			== kRestirTemporalImageNames.end());
	REQUIRE(commits.size() == kWantCommits.size());
	for (size_t i = 0; i < commits.size(); ++i) {
		const size_t idx = passIndexOf(on, commits[i].passName);
		REQUIRE(idx != on.passes.size());
		const auto& blit = on.passes[idx];
		CHECK(blit.kind == RgPassKind::blit);
		REQUIRE(blit.outputs.size() == 1);
		REQUIRE(blit.inputs.size() == 1);
		// 源 = 本帧写的那张、目的 = 下一帧读的那张（错位 = 通道串味，不报错的垃圾）。
		CHECK(blit.inputs[0].attachment == std::string{kWantCommits[i].first});
		CHECK(blit.outputs[0].attachment == std::string{kWantCommits[i].second});
		CHECK(blit.inputs[0].usage == RgUsage::transferRead);
		CHECK(blit.outputs[0].usage == RgUsage::transferWrite);
		// 提交必须在**去噪尾之后**（本帧所有对 temporal 图的读要先于提交完成）。
		CHECK(idx > passIndexOf(on, kRtgiUpsamplePassName));
		CHECK(idx > temporalIdx);
	}

	// 阳性锚点的另一半：整图可编译（读先于写、布局链自洽、history 附件本帧有写者）。
	// 变异红线：把 resolve 插到 temporal **之前** → 本行红（读前置编译期拒）；
	// 删掉任意一条 commit blit → 本行红（`history=true` 的附件本帧无人写，编译期⑤拒）；
	// 把 resolve 的输出换成一张新附件 → 上面那两条 outputs 断言红，而 à-trous 会读未写的 fixed。
	expectCompileOk(on);
}

TEST_CASE("rtgi.sky_nee 与 rtgi.restir 共存：实验臂不插 rtgi_skynee、不申报 signal_nee，NEE 落在 resolve 内") {
	// ── 本用例钉的是第 5 刀的门控形态 ──
	// 第 1 段起两门互斥，理由是「rtgi_skynee 那条 pass 在实验臂里没有输入也没有输出」——
	// 那条理由到今天仍然成立，成立的是那条 **pass**，不是那件**事**。第 5 刀把同一件事
	//（把太阳格从随机采样里拿掉、改成确定性 NEE）落到 `restir_resolve` 内部。
	// ⟹ 图侧的断言因此是**反向**的：实验臂里那条 pass 与那张附件**都不许在**。
	// 漏掉这条 if 的现场不是崩溃，是"白分配一张半分辨率 RGBA16F + 每帧一条 never-used 警告"
	//（Stage 3 的 spatial 附件实测过同型形态）。
	auto on = deferredRenderGraphDesc();  // 非 const：装饰器原地改图
	REQUIRE(decorateRtgiTracePass(on, /*skyNee=*/true, /*restir=*/true, /*spatial=*/false, /*nrdShape=*/false));
	CHECK(passIndexOf(on, kRtgiSkyNeePassName) == on.passes.size());
	CHECK(std::ranges::find(on.attachments, std::string{kRtgiSignalNeeName},
		&RgAttachmentDesc::name) == on.attachments.end());
	// 对照臂独有的那三张也不许被牵连进来（signal / accum / hist 整条链都被替换掉了）。
	for (const auto name : {kRtgiSignalName, kRtgiAccumName, kRtgiHistName})
		CHECK(std::ranges::find(on.attachments, std::string{name}, &RgAttachmentDesc::name)
			== on.attachments.end());
	// resolve 要读 normal（NEE 的 cosθ），且这条边**不随 skyNee 变**（下面 off 档同样有）。
	const size_t resolveIdx = passIndexOf(on, kRestirResolvePassName);
	REQUIRE(resolveIdx != on.passes.size());
	CHECK(inputIndexOf(on.passes[resolveIdx], std::string{kGBufferNormalName})
		!= static_cast<size_t>(-1));
	CHECK(on.passes[resolveIdx].inputs.size() == 11);  // + final MIS 的 init 四张 + scene_tlas/asRead（P3a2a）
	CHECK(on.passes[resolveIdx].inputs.back().attachment == std::string{kSceneTlasResourceName});
	CHECK(on.passes[resolveIdx].inputs.back().usage == RgUsage::asRead);
	expectCompileOk(on);

	// 对照：skyNee 关时实验臂的图**逐条同**（NEE 是 resolve 内部的事，图形态不随它变）。
	// 🔴 这条"两档图形态相同"是本刀选择"加在 resolve 里而不是新插一条 pass"的直接后果，
	// 也是 A/B 读数可归因的前提：去噪尾与消费者一个字没动。
	auto off = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(off, /*skyNee=*/false, /*restir=*/true, /*spatial=*/false, /*nrdShape=*/false));
	REQUIRE(off.passes.size() == on.passes.size());
	REQUIRE(off.attachments.size() == on.attachments.size());
	for (size_t i = 0; i < on.passes.size(); ++i) {
		CHECK(off.passes[i].name == on.passes[i].name);
		CHECK(off.passes[i].inputs.size() == on.passes[i].inputs.size());
	}
	// 而**对照臂**两档必须不同（那条 pass 与那张附件是对照臂的）—— 反向半边防"两边都关"。
	auto legacyOn = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(legacyOn, /*skyNee=*/true, /*restir=*/false, /*spatial=*/false, /*nrdShape=*/false));
	CHECK(passIndexOf(legacyOn, kRtgiSkyNeePassName) != legacyOn.passes.size());
	CHECK(std::ranges::find(legacyOn.attachments, std::string{kRtgiSignalNeeName},
		&RgAttachmentDesc::name) != legacyOn.attachments.end());
	auto legacyOff = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(legacyOff, /*skyNee=*/false, /*restir=*/false, /*spatial=*/false, /*nrdShape=*/false));
	CHECK(legacyOn.attachments.size() == legacyOff.attachments.size() + 1);
	// 序号比较**各按自己那张图**（门关的图里根本没有那条 pass，`passIndexOf` 返回 size()，
	// 拿两张图的返回值相加是恒假的错判据）。正确形态：在 legacyOn 里它紧跟 trace。
	CHECK(passIndexOf(legacyOn, kRtgiSkyNeePassName)
		== passIndexOf(legacyOn, kRtgiTracePassName) + 1);
	CHECK(passIndexOf(legacyOff, kRtgiSkyNeePassName) == legacyOff.passes.size());
}

TEST_CASE("rtgi.restir_spatial 的门控：门关 = spatial 的 pass 与四张附件都不在，resolve 读 temporal") {
	// ── 本用例存在的全部理由 = 用户实测的满屏黄色大斑块 ──
	// 第 3 段的 spatial 此前**没有自己的门**：`rtgi.restir = true` 就无条件插 restir_spatial、
	// 无条件让 resolve 读它的四张图。开 temporal 的人被动拿到了 spatial，而现场没有任何地方
	// 说过这件事。门的粒度必须与"能被单独否证的那一刀"对齐（第 3 段读数已否证它：
	// 交付面 p99 47.3 LSB vs 不加 spatial 的 6.39 → build/rgl/restir_gi/stage3/stage3.md）。
	const auto spatialNames = {kRestirSpatial0Name, kRestirSpatial1Name,
		kRestirSpatial2Name, kRestirSpatialMetaName};

	// ── 档 A：restir 开、spatial 关（= 出厂实验臂默认）──
	auto a = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(a, /*skyNee=*/false, /*restir=*/true, /*spatial=*/false, /*nrdShape=*/false));
	// ① 三条 pass：init/temporal/resolve 在，spatial **不在**
	CHECK(passIndexOf(a, kRestirInitPassName) != a.passes.size());
	CHECK(passIndexOf(a, kRestirTemporalPassName) != a.passes.size());
	CHECK(passIndexOf(a, kRestirResolvePassName) != a.passes.size());
	CHECK(passIndexOf(a, kRestirSpatialPassName) == a.passes.size());
	// ② 🔴 spatial 的四张附件**一张都不申报**。漏这条的现场不是崩溃，是"白分配四张半分辨率
	//   RGBA32F + 每帧一条 `attachment 'restir_spatial0' is never used by any pass` 警告"
	//  （实测出现过），而警告会被当成门关噪声忽略掉。
	for (const auto name : spatialNames)
		CHECK(std::ranges::find(a.attachments, std::string{name}, &RgAttachmentDesc::name)
			== a.attachments.end());
	// ③ resolve 读 temporal + init 四张，且**不读** spatial 的四张（正反双向，与门开那档同形）。
	{
		const auto& resolve = a.passes[passIndexOf(a, kRestirResolvePassName)];
		// depth + 四张 reservoir 面 + gbuffer_normal（第 5 刀：NEE 项要 cosθ）。
		// 🔴 normal **恒在**，不按 `rtgi.sky_nee` 分叉（节点体的描述符也恒绑）——
		// 图边与描述符是两条独立的路，两边同进同退才不会漂（见 restirResolveImageNames 那段）。
		REQUIRE(resolve.inputs.size() == 11);  // 含 P3a2a 的 scene_tlas/asRead
		CHECK(inputIndexOf(resolve, std::string{kGBufferNormalName}) != static_cast<size_t>(-1));
		for (const auto name : kRestirTemporalImageNames)
			CHECK(inputIndexOf(resolve, std::string{name}) != static_cast<size_t>(-1));
		for (const auto name : kRestirSpatialImageNames)
			CHECK(inputIndexOf(resolve, std::string{name}) == static_cast<size_t>(-1));
		// 标准 final MIS：init 四张也是 resolve 的输入。
		for (const auto name : kRestirInitImageNames)
			CHECK(inputIndexOf(resolve, std::string{name}) != static_cast<size_t>(-1));
		// 第 5 刀换向（见上面那条同名的正向断言）：normal 恒在，两档 `restir_spatial` 都有。
		CHECK(inputIndexOf(resolve, std::string{kGBufferNormalName}) != static_cast<size_t>(-1));
	}
	// ④ 🔴 判据 ⑨ 的门关版：去噪尾整段仍在 light **之前**。
	//   `insertRestirPasses` 的返回值（去噪尾插入基准）随门在 +3 / +4 之间切，切错的症状是
	//   `light` 读到本帧还没人写过的 `rtgi_diffuse_full`（图编译期响亮拒绝，实测红过一次）。
	//   两档各测一遍，是因为"只测门开"会让门关那条分支没人走过。
	{
		const size_t initIdx = passIndexOf(a, kRestirInitPassName);
		const size_t temporalIdx = passIndexOf(a, kRestirTemporalPassName);
		const size_t resolveIdx = passIndexOf(a, kRestirResolvePassName);
		const size_t upIdx = passIndexOf(a, kRtgiUpsamplePassName);
		const size_t litIdx = passIndexOf(a, std::string_view{"light"});
		CHECK(temporalIdx == initIdx + 1);
		CHECK(resolveIdx == initIdx + 2);   // spatial 不在，resolve 紧跟 temporal
		CHECK(upIdx != a.passes.size());
		CHECK(litIdx != a.passes.size());
		CHECK(resolveIdx < passIndexOf(a, kRtgiAtrous0PassName));
		CHECK(passIndexOf(a, kRtgiAtrous2PassName) < upIdx);
		CHECK(upIdx < litIdx);
	}
	// ⑤ 门关不影响别的：七条 commit、接收面六张照旧，且 spatial 关时**不许**从 spatial 提交
	//    （历史源必须是 temporal 四张；这条是上面 spatial 门开那条的镜像半边）。
	for (const auto& c : restirCommits(/*spatial=*/false)) {
		CHECK(passIndexOf(a, c.passName) != a.passes.size());
		CHECK(std::ranges::find(kRestirSpatialImageNames, c.source)
			== kRestirSpatialImageNames.end());
	}
	// ⑥ compile 必须过（"resolve 读 temporal 四张"这条边在图上成立，没有读前置违规）。
	expectCompileOk(a);

	// ── 档 B：restir 开、spatial 开（= 第 3 段原行为，逐字由上面那条主用例覆盖形态）──
	// 这里只钉"两档必须真的不同"这一条：门开时四张附件在、pass 在、resolve 换读 spatial。
	auto b = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(b, /*skyNee=*/false, /*restir=*/true, /*spatial=*/true, /*nrdShape=*/false));
	CHECK(passIndexOf(b, kRestirSpatialPassName) != b.passes.size());
	for (const auto name : spatialNames)
		CHECK(std::ranges::find(b.attachments, std::string{name}, &RgAttachmentDesc::name)
			!= b.attachments.end());
	{
		const auto& resolve = b.passes[passIndexOf(b, kRestirResolvePassName)];
		REQUIRE(resolve.inputs.size() == 11);   // depth + 四张 + normal（第 5 刀）+ scene_tlas/asRead（P3a2a）
		for (const auto name : kRestirSpatialImageNames)
			CHECK(inputIndexOf(resolve, std::string{name}) != static_cast<size_t>(-1));
		for (const auto name : kRestirTemporalImageNames)
			CHECK(inputIndexOf(resolve, std::string{name}) == static_cast<size_t>(-1));
		// 标准 final MIS：init 四张也是 resolve 的输入。
		for (const auto name : kRestirInitImageNames)
			CHECK(inputIndexOf(resolve, std::string{name}) != static_cast<size_t>(-1));
	}
	// 两档的 pass 条数差一条（就是 spatial），附件数差四张。这条"差值"断言防的是
	// "门关只是把 pass 摘了、附件还留着"这种半修。
	CHECK(passIndexOf(b, kRestirResolvePassName) == passIndexOf(a, kRestirResolvePassName) + 1);
	CHECK(b.attachments.size() == a.attachments.size() + spatialNames.size());
	expectCompileOk(b);
}

TEST_CASE("rtgi.restir 门开时 à-trous 的输入边照指 rtgi_fixed（写者换成 resolve 而不是新增附件）") {
	// 这条是上面那条的**反向半边**：确认两条臂共享的 à-trous 一个字没改 —— 它的第 0 轮
	// 读 `rtgi_fixed`，而本臂的写者是 `restir_resolve`。若哪天有人为了"区分两条臂"给实验臂
	// 另起一张 fixed 图，à-trous 就会读一张没人写的图（读前置当场拒 = 好事），或者更糟：
	// 装饰器两条臂各挂一份 à-trous 接线（第二个真相源，加轮次就要改两处）。
	auto on = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(on, /*skyNee=*/false, /*restir=*/true, /*spatial=*/true, /*nrdShape=*/false));
	auto off = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(off, /*skyNee=*/false, /*restir=*/false, /*spatial=*/false, /*nrdShape=*/false));

	for (const auto& stage : kRtgiAtrousStages) {
		const size_t a = passIndexOf(on, stage.passName);
		const size_t b = passIndexOf(off, stage.passName);
		REQUIRE(a != on.passes.size());
		REQUIRE(b != off.passes.size());
		// 两条臂的这条 pass 输入/输出**逐条同**（名字与 usage 都不许变）。
		REQUIRE(on.passes[a].inputs.size() == off.passes[b].inputs.size());
		for (size_t i = 0; i < on.passes[a].inputs.size(); ++i) {
			CHECK(on.passes[a].inputs[i].attachment == off.passes[b].inputs[i].attachment);
			CHECK(on.passes[a].inputs[i].usage == off.passes[b].inputs[i].usage);
		}
		REQUIRE(on.passes[a].outputs.size() == off.passes[b].outputs.size());
		for (size_t i = 0; i < on.passes[a].outputs.size(); ++i)
			CHECK(on.passes[a].outputs[i].attachment == off.passes[b].outputs[i].attachment);
	}
	// 而 fixed 的写者**确实换了**（否则上面"逐条同"就是"两条臂完全没区别"的假绿）。
	const auto writerOf = [](const RgGraphDesc& d, std::string_view att) {
		std::string name;
		for (const auto& p : d.passes)
			for (const auto& o : p.outputs)
				if (o.attachment == std::string{att})
					name = p.name;
		return name;
	};
	CHECK(writerOf(on, kRtgiFixedName) == std::string{kRestirResolvePassName});
	CHECK(writerOf(off, kRtgiFixedName) == std::string{kRtgiHistoryFixPassName});
}

TEST_CASE("rtgi.nrd_shape 的门控：门开 = pack/temporal 在 à-trous 前、unpack 在后、帧末四条 commit，"
	"m1/m2/upsample 换读 nrd 图；门关（含 restir 关）= 表里每一个 nrd 名字一个都不在") {
	// ── 本用例钉的是**图声明**（与逐位截图锚独立），量的是门 `rtgi.nrd_shape` 的同进同退 ──
	// 要挡的静默错按代价排：
	//   ① 门关却插了 pass / 落了附件 —— 出厂默认行为被改（四枚逐位锚会红，那是好事）；
	//   ② 门开插了 pass 但 à-trous 的 m1 **没换名** —— pack/temporal 白跑（写一张没人读的图），
	//      画面与门关逐位相同、compile 照过、VVL 照静默。第二刀起 m1 换的是 **accum**（temporal
	//      的输出）而不是 radiance：只接 pack 不接 temporal 的形态，读到的是一张**没有时域状态**
	//      的图，而图上一条断言都不会红；
	//   ③ 只换了 m1 没换 upsample 的输入（或反之）—— 半边接上，同样不报错；
	//   ④ unpack 插到 upsample **之后** —— upsample 读到上一帧的 unpack 输出（跨帧读不报错，
	//      症状只是慢一帧）。下面用下标全序把它钉死；
	//   ⑤ 第二刀新增：temporal 的**历史闭环**断了 —— `rtgi_nrd_hist` 没被任何 pass 写（编译期⑤
	//      当场拒，响亮），或 commit 的源/目的写反（**不响亮**：accum 变成"本帧无人读"、hist 变成
	//      "本帧无人写"，前者只是 warning、后者才是编译期拒——所以这里按名双向钉死方向）；
	//   ⑥ 第二刀新增：pack 的四张输出少接一张 —— 那条通道指到别的图的 storage 槽，画面照动、
	//      compile 照过、VVL 照静默。按 `kRtgiNrdPackOutputNames` 逐项钉。
	// 蕴含判点（`nrd_shape` 而 `restir` 关 = 拒启动）住在 `decorateRtgiTraceOrThrow`，本用例
	// 同时钉**装饰器自己不依赖那个判点没漏判**：`restir=false + nrdShape=true` 时下面两张表里的
	// 每一个名字也一个都不许在（与 `skyNee && !restir` 那条同一条纪律）。
	// 🔴 十四张附件**逐行连格式一起**钉（第四刀起 nrd 尾有两个格式族：十二张 signal 存 L / guides /
	// 打包后的 diffuse / 两条历史计数（第六刀的 len、M2 的 fast）/ P1 的原始命中距离，
	// 两张 moment 存 **L²+var**）。为什么格式必须由测试钉：图侧附件表与节点体
	// 的 ensure 是两份代码，而 `RenderTargetCache::ensure` 对同名附件的格式失配是**重建**
	// （waitIdle + generation+1），**不报错**——漂了之后每帧重建、换代判据恒失效、时域累积
	// 静默关闭，画面"能动"而没有任何一条运行期判据会响。本用例钉住图侧那一半。
	// 🔴 反向半边同样承重：只写「accum2 是 moment」的话，"十一张全改成 moment"也能过，
	//    而那是把 fp16 够用的图白涨一倍显存。所以格式是**每行一个期望值**，不是一条公共判据。
	struct NrdAttWant { std::string_view name; std::string_view format; bool history; };
	const std::array<NrdAttWant, 14> nrdAtts{{
		{kRtgiNrdRadianceName, kRtgiSignalFormat, false},
		{kRtgiNrdGuides0Name, kRtgiSignalFormat, false},
		{kRtgiNrdGuides1Name, kRtgiSignalFormat, false},
		{kRtgiNrdMotionName, kRtgiSignalFormat, false},
		// P1（真 hitDist）：resolve 写给 pack 的原始米制命中距离。它**不是**尾内产物（写者在隔壁
		// 分区的 `restir_resolve`），但它与尾同进同退 ⟹ 必须进这张表，否则下面那个"门关 = 表里
		// 每个名字一个都不在"的反向半边就漏掉它（而多申报一张正是出厂锚会红的东西）。
		// signal 档（rgba16f）：值域 0..1000 m，fp16 在这个区间的最小相对间隔约 2^-10 ≈ 1 m
		// 处 0.1 m、100 m 处约 0.06 m（尾数 10 bit，相对精度恒定），而它只被归一化一次。
		{kRtgiHitDistName, kRtgiSignalFormat, false},
		{kRtgiNrdAccumName, kRtgiSignalFormat, false},
		// 二阶矩那一档：与它的**源** `rtgi_fixed2` 同格式（fp16 装不下天空的 L²≈1.6e5）。
		{kRtgiNrdAccum2Name, kRtgiMomentFormat, false},
		// 第六刀：慢历史的逐像素帧数（`.r` = A_s，1..12；M2 曾 1..32、M2b 收回）。signal 档就够——fp16 精确表示 2048
		// 以内的全部整数，与 moment 档逐位同而省一半带宽（判据见 `kRtgiNrdLenName` 声明处）。
		{kRtgiNrdLenName, kRtgiSignalFormat, false},
		// M2：快历史（`.rgb` = C_f、`.a` = 它的帧数 A_f，1..6）。同一条"整数逐个精确"的理由，
		// 而 `.rgb` 本来就是 L ⟹ 两半共用 signal 档没有折衷（判据见 `kRtgiNrdFastName` 声明处）。
		// 🔴 反向半边：这一行若被改成 moment，本用例红在格式；若整行被删，红在"缺附件"。
		//    两种都响亮 —— 而**节点体那侧**漂了（仍按 signal 领槽）只有这里会红。
		{kRtgiNrdFastName, kRtgiSignalFormat, false},
		{kRtgiNrdDiffuseName, kRtgiSignalFormat, false},
		{kRtgiNrdHistName, kRtgiSignalFormat, true},
		{kRtgiNrdHist2Name, kRtgiMomentFormat, true},
		{kRtgiNrdHistLenName, kRtgiSignalFormat, true},
		// M2：第四张跨帧历史（写者是帧末 `rtgi_nrd_commit_fast`）。
		{kRtgiNrdHistFastName, kRtgiSignalFormat, true}}};

	const auto nrdPasses = {kRtgiNrdPackPassName, kRtgiNrdTemporalPassName, kRtgiNrdUnpackPassName,
		kRtgiNrdCommitPassName, kRtgiNrdCommit2PassName, kRtgiNrdCommitLenPassName,
		kRtgiNrdCommitFastPassName};
	const auto hasAttachment = [](const RgGraphDesc& d, std::string_view name) {
		return std::ranges::find(d.attachments, std::string{name}, &RgAttachmentDesc::name)
			!= d.attachments.end();
	};
	// 按名查附件格式（查不到给空串 ⟹ 与任何真格式相比都**不等**，让比较它的断言红而不是静默过）。
	const auto attFormatOf = [](const RgGraphDesc& d, std::string_view name) -> std::string_view {
		const auto it = std::ranges::find(d.attachments, std::string{name}, &RgAttachmentDesc::name);
		return it == d.attachments.end() ? std::string_view{} : std::string_view{it->format};
	};

	// ── 档 A：门关（出厂默认，两条臂都关）──
	auto off = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(off, /*skyNee=*/false, /*restir=*/false, /*spatial=*/false,
		/*nrdShape=*/false));
	for (const auto name : nrdPasses)
		CHECK(passIndexOf(off, name) == off.passes.size());
	for (const auto& w : nrdAtts)
		CHECK_FALSE(hasAttachment(off, w.name));
	// 旧尾逐字不变：à-trous 的 m1 仍指 `rtgi_fixed`，upsample 仍读 `rtgi_diffuse`。
	CHECK(inputIndexOf(off.passes[passIndexOf(off, kRtgiAtrous0PassName)],
		std::string{kRtgiFixedName}) != static_cast<size_t>(-1));
	CHECK(inputIndexOf(off.passes[passIndexOf(off, kRtgiUpsamplePassName)],
		std::string{kRtgiDiffuseName}) != static_cast<size_t>(-1));

	// ── 档 B：门开（restir 开 + nrd_shape 开）──
	auto on = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(on, /*skyNee=*/false, /*restir=*/true, /*spatial=*/false,
		/*nrdShape=*/true));
	// pack 现在把速度场声明成输入边（NRD 的 IN_MV 必须读**本帧**速度场）。生产路径的
	// `deriveVelocityField` 在 `rtgi.nrd_shape` 下恒为真，所以这里补上同一次落图；
	// velocity plan 会把 velocity pass 插在 pack 之前（插入点见 `planVelocity`）。
	REQUIRE_FALSE(applyPlanned(on, "velocity").refused());
	const size_t velocityIdx = passIndexOf(on, kVelocityPassName);
	const size_t packIdx = passIndexOf(on, kRtgiNrdPackPassName);
	const size_t temporalIdx = passIndexOf(on, kRtgiNrdTemporalPassName);
	const size_t unpackIdx = passIndexOf(on, kRtgiNrdUnpackPassName);
	const size_t atrous0Idx = passIndexOf(on, kRtgiAtrous0PassName);
	const size_t atrous2Idx = passIndexOf(on, kRtgiAtrous2PassName);
	const size_t upIdx = passIndexOf(on, kRtgiUpsamplePassName);
	const size_t litIdx = passIndexOf(on, std::string_view{"light"});
	const size_t commitIdx = passIndexOf(on, kRtgiNrdCommitPassName);
	const size_t commit2Idx = passIndexOf(on, kRtgiNrdCommit2PassName);
	const size_t commitLenIdx = passIndexOf(on, kRtgiNrdCommitLenPassName);
	const size_t commitFastIdx = passIndexOf(on, kRtgiNrdCommitFastPassName);
	const size_t commitGuides1Idx = passIndexOf(on, kRtgiNrdCommitGuides1PassName);
	for (const auto name : nrdPasses)
		REQUIRE(passIndexOf(on, name) != on.passes.size());
	// 🔴 velocity 边：pass 必须在 pack **之前**（否则 pack 读上一帧的速度场），且因为本装饰器
	// 的插入点是 pack 的下标，两者相邻。附件也存在（没有它 = compile 报 unknown attachment）。
	REQUIRE(velocityIdx != on.passes.size());
	CHECK(velocityIdx + 1 == packIdx);
	// 🔴 判据 ④：位置全序。pack → temporal 紧贴 à-trous 之前（两条的先后也不能换：temporal 的
	// 输入由 pack 本帧刚写）、unpack 在末轮之后 / upsample 之前、commit 在整条图**最末**。
	CHECK(packIdx + 1 == temporalIdx);
	CHECK(temporalIdx + 1 == atrous0Idx);
	CHECK(atrous2Idx + 1 == unpackIdx);
	CHECK(unpackIdx + 1 == upIdx);
	CHECK(upIdx < litIdx);  // 去噪尾整段仍在 light 之前（判据 ⑨ 的门开版）
	// 🔴 五条 commit 在整条图**最末**且相邻（本档 spatial=false 所以 restir 那七条不在）；
	// 每加一条，"最后一条"就换人（第三刀 commit2 → 第六刀 commit_len → M2 commit_fast →
	// 债-215 commit_guides1）。
	// 顺序本身不承重（四条互不依赖），承重的是"四条都在 upsample 之后"——那才是
	// "本帧所有读先于提交"那条纪律。M2 之后还多一条：**也在 atrous0 之后**（快历史的源是
	// temporal 的输出，而 temporal 紧贴 atrous0 之前，所以这条被上一条蕴含；钉它是为了
	// commit 被挪到中段时那条 `> upIdx` 可能仍成立而源边已跑到写者前面）。
	CHECK(commitGuides1Idx == on.passes.size() - 1);
	CHECK(commitFastIdx == on.passes.size() - 2);
	CHECK(commitLenIdx == on.passes.size() - 3);
	CHECK(commit2Idx == on.passes.size() - 4);
	CHECK(commitIdx == on.passes.size() - 5);
	CHECK(commitGuides1Idx > temporalIdx);
	CHECK(commitFastIdx > temporalIdx);
	CHECK(commitIdx > upIdx);
	// 🔴 递归那一刀之后 `commitIdx > atrous0Idx` 才是要守的那条：那条 blit 的**源**是第 0 轮的输出，
	// 排在 atrous0 之前 = 提交的是上一帧的第 0 轮（颜色历史从此慢一帧，画面照动、compile 照过、
	// VVL 照静默，只有长跑的滞后会变大）。`> upIdx` 那条本来也蕴含它，这里按**源的写者**再钉一次，
	// 因为将来 commit 若被挪到中段，`> upIdx` 可能仍然成立而源边已经跑到写者前面。
	CHECK(commitIdx > atrous0Idx);
	// 两档差值的对照档：同样跑 restir 臂、只关 nrd_shape，把生产段的差异剔掉。
	// 速度场两档都装饰（`aa=fsr` 时它恒在；`nrd_shape` 是它的第二来源），否则 +11 那条会被
	// 「多了一张 velocity」污染成 +12。
	auto restirOff = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(restirOff, /*skyNee=*/false, /*restir=*/true, /*spatial=*/false,
		/*nrdShape=*/false));
	REQUIRE_FALSE(applyPlanned(restirOff, "velocity").refused());

	// 十四张附件齐。缩放十四张**全部**同一个 `kRtgiSignalScale`（temporal 逐 texel 读 pack 的四张、
	// à-trous 逐 texel 读 accum、四条 commit 是 1:1 blit ⟹ 缩放不同 = "同一个像素"这个前提
	// 直接不成立）；格式则**按行取期望值**（见上面那张表的注释）。
	// 🔴 判据 ⑤ 的前半：四张历史必须 history=true 而 storageImage=false（写者是帧末四条 blit，
	// 不是 compute；给了 storage 档就是多一枚描述符，启动期与逐帧两侧 `checkSpec` 项数对账报
	// 漂移），而九张 storage 必须反过来。storage/history 的分工与格式是**两个正交自由度**，
	// 所以两者都从同一行取，不给"只改对一半"留空间。
	for (const auto& w : nrdAtts) {
		const auto att = std::ranges::find(on.attachments, std::string{w.name},
			&RgAttachmentDesc::name);
		REQUIRE_MESSAGE(att != on.attachments.end(), "缺附件：");
		CHECK(att->kind == RgAttachmentKind::offscreen);
		CHECK(att->format == std::string{w.format});
		CHECK(att->extentScale == kRtgiSignalScale);
		CHECK(att->storageImage == !w.history);
		CHECK(att->history == w.history);
	}


	// 🔴 P1 判据 ⑦：**resolve 的第三条输出 = `rtgi_hitdist`**（图侧与节点体两侧同源的机器落点）。
	// 少了它 = resolve 写完距离之后与 pack 之间**没有 barrier**，pack 读到上一帧那张图（不响亮：
	// 画面照动、compile 照过、VVL 照静默，只有相机动起来才看得出来）。多了它（门关档）= 附件不在
	// 图里，compile 当场报 `unknown attachment`（响亮）——本用例的门关半边由上面那张表接住。
	{
		const auto& resolve = on.passes[passIndexOf(on, kRestirResolvePassName)];
		REQUIRE(resolve.outputs.size() == 3);
		CHECK(resolve.outputs[0].attachment == std::string{kRtgiFixedName});
		CHECK(resolve.outputs[1].attachment == std::string{kRtgiFixed2Name});
		CHECK(resolve.outputs[2].attachment == std::string{kRtgiHitDistName});
		CHECK(resolve.outputs[2].usage == RgUsage::storageImageWrite);
		// 写者按名反查（本用例没有 `writerOf` 那个 lambda，就地数一遍）：写者必须是 resolve，
		// **不是** pack。"pack 自己算自己写"看着最省事，而它的现场是「一张由采样写入、由 storage
		// 读取的图」+「写者是一条按名取的采样槽」，与本尾所有 signal 附件的口径相反（理由写在
		// `rtgiHitDistName` 的函数头）。
		size_t hitWriters = 0;
		for (const auto& pass : on.passes)
			if (std::ranges::find(pass.outputs, std::string{kRtgiHitDistName},
					&RgPassAttachment::attachment) != pass.outputs.end())
				++hitWriters;
		CHECK(hitWriters == 1);
		CHECK(std::ranges::find(resolve.outputs, std::string{kRtgiHitDistName},
			&RgPassAttachment::attachment) != resolve.outputs.end());
	}
	// 🔴 判据 ⑦ 的反向半边（对照档 = `restir && !nrdShape`，一档**合法**形态）：resolve 只两条
	// 输出、整张图里没有 hitdist 这个名字。只钉正向半边会漏掉"无条件挂边"那种改法——它在门关档
	// 会让图编译失败（实测过：`unknown attachment 'rtgi_hitdist'`），但"图不申报而节点体照样
	// ensure 一张"那种改法**编译得过**，只有这里能挡。
	{
		const auto& resolveOff = restirOff.passes[passIndexOf(restirOff, kRestirResolvePassName)];
		REQUIRE(resolveOff.outputs.size() == 2);
		CHECK(passIndexOf(restirOff, kRtgiNrdPackPassName) == restirOff.passes.size());
		size_t refs = 0;
		for (const auto& att : restirOff.attachments)
			refs += (att.name == std::string{kRtgiHitDistName});
		CHECK(refs == 0);
	}
	// ── pack：一入四出 + 三张全分辨率 G-buffer ──
	{
		const auto& pack = on.passes[packIdx];
		CHECK(pack.kind == RgPassKind::compute);
		CHECK(pack.state == std::string{kRtgiNrdPackPassName});
		// 🔴 判据 ⑥：四张输出**逐项、按名、按序**（名单 = 图侧与节点体共用的那份）。少一张的
		// 现场不是崩溃，是「那条通道指到别的图的 storage 槽」——画面照动、compile 照过、VVL 静默。
		REQUIRE(pack.outputs.size() == kRtgiNrdPackOutputNames.size());
		for (size_t i = 0; i < kRtgiNrdPackOutputNames.size(); ++i) {
			CHECK(pack.outputs[i].attachment == std::string{kRtgiNrdPackOutputNames[i]});
			CHECK(pack.outputs[i].usage == RgUsage::storageImageWrite);
		}
		// 六条输入：depth（load/store 口径）+ normal + metalrough + fixed + velocity + **hitdist**。
		// ⚠ "velocity 排最后 = 最新的一次写"那句从 P1 起不再字面成立：hitdist 是**最后一条**，
		//   它的写者（resolve）反而比 velocity 更早。位序在这里不承重（节点体按变量名烘 mapping），
		//   承重的是**每条读边在不在**，所以下面逐名钉，不钉下标。
		REQUIRE(pack.inputs.size() == 6);
		CHECK(pack.inputs[0].usage == RgUsage::sampleRead);
		CHECK(pack.inputs[0].loadOp == RgLoadOp::load);
		CHECK(pack.inputs[0].storeOp == RgStoreOp::store);
		CHECK(pack.inputs[1].attachment == std::string{kGBufferNormalName});
		CHECK(pack.inputs[2].attachment == std::string{kGBufferMetalRoughName});
		CHECK(pack.inputs[3].attachment == std::string{kRtgiFixedName});
		CHECK(pack.inputs[4].attachment == std::string{kVelocityName});
		CHECK(pack.inputs[4].usage == RgUsage::sampleRead);
		// P1：pack 必须**读**到那张距离图（这条边就是 pack 与 resolve 之间的 barrier 来源）。
		CHECK(inputIndexOf(pack, std::string{kRtgiHitDistName}) != static_cast<size_t>(-1));
		CHECK(pack.inputs[5].usage == RgUsage::sampleRead);
		CHECK(pack.compute.sizeFrom == std::string{kRtgiNrdRadianceName});
		CHECK(pack.compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});
	}
	// ── temporal：读 pack 四张 + 本帧 fixed2 + **四份**历史，写 accum / accum2 / len / fast ──
	{
		const auto& temporal = on.passes[temporalIdx];
		CHECK(temporal.kind == RgPassKind::compute);
		CHECK(temporal.state == std::string{kRtgiNrdTemporalPassName});
		// 🔴 四条输出**逐项、按名、按序**（名单 = 图侧与节点体共用的 `kRtgiNrdTemporalOutputNames`）。
		// 第三刀的全部意义在 accum2、第六刀在 len、M2 在 fast：漏接时画面照动、compile 照过、VVL 照静默，
		// 而读数只显示"p99 没变 / 收敛差不多"——没有任何一条别的断言会红。所以这里按名双向钉。
		REQUIRE(temporal.outputs.size() == kRtgiNrdTemporalOutputNames.size());
		for (size_t i = 0; i < kRtgiNrdTemporalOutputNames.size(); ++i) {
			CHECK(temporal.outputs[i].attachment == std::string{kRtgiNrdTemporalOutputNames[i]});
			CHECK(temporal.outputs[i].usage == RgUsage::storageImageWrite);
		}
		// 🔴 输入序 = pack 的四张（同序）→ 本帧 fixed2 → **四份历史排最后**（跨帧读排在最新写
		// 之后，barrier 链才成立；逐字同 `insertRestirTemporalPass` 那条纪律）。
		// ⚠ 条数与"历史排最后"都由 `kRtgiNrdHistNames.size()` 推出来：第六刀那张 hist_len 一加，
		//   下面那个按名循环自动多钉一条，不需要改这里的字面量（易漂的硬编码只留数量差值那两条）。
		REQUIRE(temporal.inputs.size()
			== kRtgiNrdPackOutputNames.size() + 1 + kRtgiNrdHistNames.size());
		for (size_t i = 0; i < kRtgiNrdPackOutputNames.size(); ++i) {
			CHECK(temporal.inputs[i].attachment == std::string{kRtgiNrdPackOutputNames[i]});
			CHECK(temporal.inputs[i].usage == RgUsage::sampleRead);
		}
		CHECK(temporal.inputs[kRtgiNrdPackOutputNames.size()].attachment
			== std::string{kRtgiFixed2Name});
		for (size_t i = 0; i < kRtgiNrdHistNames.size(); ++i) {
			CHECK(temporal.inputs[kRtgiNrdPackOutputNames.size() + 1 + i].attachment
				== std::string{kRtgiNrdHistNames[i]});
			CHECK(temporal.inputs[kRtgiNrdPackOutputNames.size() + 1 + i].usage
				== RgUsage::sampleRead);
		}
		CHECK(temporal.compute.sizeFrom == std::string{kRtgiNrdAccumName});
		CHECK(temporal.compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});
		// 🔴 本 pass **不读** depth/normal/G-buffer（viewZ 由 pack 交过来）：多一条边不红，只是
		// 多一条 barrier，但"temporal 不认识 G-buffer"这条边界本身就是它的契约。
		CHECK(inputIndexOf(temporal, std::string{kGBufferNormalName})
			== static_cast<size_t>(-1));
	}
	// ── unpack：读 rtgi_diffuse，写 nrd_diffuse（仍是恒等出口）──
	{
		const auto& unpack = on.passes[unpackIdx];
		CHECK(unpack.state == std::string{kRtgiNrdUnpackPassName});
		REQUIRE(unpack.outputs.size() == 1);
		CHECK(unpack.outputs[0].attachment == std::string{kRtgiNrdDiffuseName});
		REQUIRE(unpack.inputs.size() == 1);
		CHECK(unpack.inputs[0].attachment == std::string{kRtgiDiffuseName});
		CHECK(unpack.compute.sizeFrom == std::string{kRtgiNrdDiffuseName});
	}
	// ── 帧末四条 commit：atrous0→hist、accum2→hist2、len→hist_len、fast→hist_fast，
	//    **配对与方向**双向钉死 ──
	// 🔴 源/目的写反不响亮：accum 变成"本帧无人读"（只是 warning，会被当成噪声忽略），
	// hist 变成"本帧无人写"（这条才是编译期⑤拒）。所以这里同时钉 output 与 input。
	// 🔴 第三刀起有**两条**，于是多一类不响亮的错：**交叉错位**（commit 提交 accum→hist 而
	//   commit2 提交 accum→hist2，或两条源相同）。它同样不响亮——两张 hist 里有一张本帧无人写
	//   才会被编译期⑤拒，而"accum2 提交进 hist"这种错**两边都有写者**，compile 照过。
	//   所以按 (pass 名 → 源, 目的) 三元组逐条钉，不给"只钉数量"留空间。
	struct NrdCommitWant { std::string_view pass; std::string_view source; std::string_view dest; };
	const std::array<NrdCommitWant, 4> wantCommits{{
		// 🔴 第一条的**源** = à-trous 第 0 轮的输出（递归历史，2026-11-15
		// `docs/denoiser_mechanism_spec.md` §2）：下一帧 temporal 的颜色历史要读"已经过一轮空间
		// 滤波的那一份"，而不是上一帧的 `rtgi_nrd_accum`。名字与轮次都从 `rtgiNrdRecursionOutName`
		// / `kRtgiNrdRecursionRound` 取（装饰器吃的是同一枚常量），所以这里**不**再写 `kRtgiAtrousAName`
		// 字面量——写死就等于给"两处各数一遍轮次"开第二个真相源。反向半边在下面单独钉。
		{kRtgiNrdCommitPassName, rtgiNrdRecursionOutName(), kRtgiNrdHistName},
		// 矩历史那条**不跟着递归**：源仍是 temporal 自己的未滤波二阶矩输出（SVGF 的矩历史 =
		// 未滤波积分矩；跟着滤就是第四遍踩"两条矩口径不一致"，见 §6.1.0.5/§6.1.0.10）。
		{kRtgiNrdCommit2PassName, kRtgiNrdAccum2Name, kRtgiNrdHist2Name},
		// 第六刀：历史长度那条。它同样吃"源/目的同格式"判据（两端都是 signal），而这条正是
		// `len → hist2`（把整数计数提交进二阶矩历史）那种**不响亮**错位的唯一机器判据。
		{kRtgiNrdCommitLenPassName, kRtgiNrdLenName, kRtgiNrdHistLenName},
		// M2：快历史那条。**源必须是 temporal 自己的输出**而不是任何一张滤过的图 —— 这条不是
		// 照抄上面两条的"顺手"：`docs/denoiser_mechanism_spec.md` §4.1 的界要求来自"最近的原样
		// 估计"，把快历史接成 à-trous 的输出 = 拿模糊当"信号在变"，界永远不响（= 静默退化成
		// 没接 M2）。下面那个"未滤过"循环吃的就是这一条。
		{kRtgiNrdCommitFastPassName, kRtgiNrdFastName, kRtgiNrdHistFastName}}};
	// 🔴 递归那一刀的**反向半边**（正向"源 = 第 0 轮输出"单独不够）：颜色历史的源**不许**再是
	// `rtgi_nrd_accum`，而矩历史的源**不许**是任何一张滤过的图。两条各挡一种"看着对"的接法：
	//  · 源接回 accum = 本刀整体被静默关掉（图合法、格式同、hist 有写者 ⟹ 编译期与 VVL 都不响，
	//    只有读数会回到 before —— 实测见 docs/nrd_shape_plan.md §6.1.0.14 的变异表）；
	//  · 矩历史跟着滤 = 第四刀那一族病的复发（`var = m2 − m1²` 两条矩不同口径）。
	CHECK(std::string{rtgiNrdRecursionOutName()} != std::string{kRtgiNrdAccumName});
	CHECK(wantCommits[0].source != kRtgiNrdAccumName);
	// 🔴 M2 起这条循环吃**三条**（accum2 / len / fast）：慢历史的源**必须**是滤过的那一张（M1
	//   递归），而另外三条历史——矩、慢帧数、快历史——都**必须**是 temporal 自己的未滤输出。
	//   快历史排进这条循环是新判据：它是慢历史裁剪的**界来源**，一旦让它读滤过的图，"界"量的
	//   就变成模糊本身，clamp-to-fast 静默失效（画面上只剩"帽子加长"的坏处）。
	for (const auto& want : {wantCommits[1], wantCommits[2], wantCommits[3]}) {
		const bool momentUnfiltered = want.source != rtgiNrdRecursionOutName()
			&& want.source != kRtgiAtrousBName && want.source != kRtgiDiffuseName;
		CHECK_MESSAGE(momentUnfiltered, want.pass << " 的源不该是任何一张滤过的图（矩/慢帧数/快历史"
			"三条都只吃 temporal 自己的输出；把矩历史接成滤波后 = `var = m2 − m1²` 两条矩再次"
			"分口径 §6.1.0.5 那笔账；把快历史接成滤波后 = 界读的是模糊本身，clamp-to-fast 静默失效）");
	}
	for (const auto& want : wantCommits) {
		const size_t idx = passIndexOf(on, want.pass);
		REQUIRE(idx != on.passes.size());
		const auto& commit = on.passes[idx];
		CHECK(commit.kind == RgPassKind::blit);
		REQUIRE(commit.outputs.size() == 1);
		CHECK(commit.outputs[0].attachment == std::string{want.dest});
		CHECK(commit.outputs[0].usage == RgUsage::transferWrite);
		REQUIRE(commit.inputs.size() == 1);
		CHECK(commit.inputs[0].attachment == std::string{want.source});
		CHECK(commit.inputs[0].usage == RgUsage::transferRead);
		// 🔴 第四刀新增：**源与目的必须同格式**（1:1 blit 的前提）。图侧那条 static_assert 钉的是
		// "附件表没写错"，这条钉的是"编出来的图上真是这样"——不重复：前者防新增一档忘登记，
		// 后者防装饰器把表读错（例如申报循环里串了行）。不同格式的 blit 不是"提交历史"而是
		// **每帧给历史重编码一次**，症状是历史收敛但抖，而 VVL 对同 extent 的格式转换 blit 不管。
		const auto srcFmt = attFormatOf(on, want.source);
		const auto dstFmt = attFormatOf(on, want.dest);
		CHECK_MESSAGE(srcFmt == dstFmt, want.pass << " 两端格式不同：" << want.source << " = "
			<< srcFmt << "，" << want.dest << " = " << dstFmt);
	}

	// 🔴 判据 ②③：三轮 à-trous 的 m1 **与 m2** 全部换名成 temporal 的两条输出（不是只换
	// round 0，也不是换成 radiance / 留着 fixed2）；upsample 的 g_diffuse 换名，
	// 输出 `rtgi_diffuse_full` 不动。
	for (const auto& stage : kRtgiAtrousStages) {
		const auto& atrous = on.passes[passIndexOf(on, stage.passName)];
		// m1 换名（正向）：这条红 = temporal 写了一张没人读的图（判据 ②，本门锚失效的形态）。
		CHECK(inputIndexOf(atrous, std::string{kRtgiNrdAccumName}) != static_cast<size_t>(-1));
		// 🔴 反向半边：m1 **不是** pack 的 radiance（第一刀那个名字今天只剩"temporal 的输入"
		// 这一个身份）。漏这条的话，"接了 pack 没接 temporal"与"两个都接了"在断言上同形。
		CHECK(inputIndexOf(atrous, std::string{kRtgiNrdRadianceName}) == static_cast<size_t>(-1));
		// 🔴 m2 **也换名**（第三刀）：`var = max(0, m2 − m1²)` 要求两条矩同口径，只换 m1 不换 m2
		// 就是本刀要修的病（门开白墙逐像素 p99 0.789→1.598）。正向钉 accum2 在、反向钉 fixed2
		// 不在——只钉正向的话，"两条边都挂"这种过度声明也算过，而那不是本刀要的形状。
		CHECK(inputIndexOf(atrous, std::string{kRtgiNrdAccum2Name}) != static_cast<size_t>(-1));
		CHECK(inputIndexOf(atrous, std::string{kRtgiFixed2Name}) == static_cast<size_t>(-1));
		CHECK(atrous.outputs[0].attachment == std::string{stage.outName});
		// 🔴 输入**条数**：门开比门关**恰多一条**，而多出来的那条必须是 `rtgi_nrd_len`
		// （2026-11-16 σ_l 逐像素尺度那一刀）。这条以前钉的是"两边相等"（门开只换名、不加边），
		// 本刀之后它恒假 —— 改判"恰多一条 + 多的那条是谁"而不是松成 `>=`：只钉条数会让
		// "顺手多挂一条别的边"也过，只钉名字会让"每轮挂两条 len"也过。
		// round 0 的 `g_prev` 仍是 `rtgi_fixed` 而图侧**不重复声明**它（pack 已把它转成 SRO，
		// 此后无人写它）——那条豁免与本刀无关，仍然成立。
		const auto& offAtrous = restirOff.passes[passIndexOf(restirOff, stage.passName)];
		CHECK(atrous.inputs.size() == offAtrous.inputs.size() + 1);
		CHECK(inputIndexOf(atrous, std::string{kRtgiNrdLenName}) != static_cast<size_t>(-1));
		// 反向半边：门关**一条都不许有**（那张附件在门关档根本不申报，发边 = 引用未申报附件）。
		CHECK(inputIndexOf(offAtrous, std::string{kRtgiNrdLenName}) == static_cast<size_t>(-1));
	}
	{
		const auto& up = on.passes[upIdx];
		CHECK(inputIndexOf(up, std::string{kRtgiNrdDiffuseName}) != static_cast<size_t>(-1));
		CHECK(inputIndexOf(up, std::string{kRtgiDiffuseName}) == static_cast<size_t>(-1));
		REQUIRE(up.outputs.size() == 1);
		CHECK(up.outputs[0].attachment == std::string{kRtgiDiffuseFullName});
	}
	// 两档差值：pass 差 **7**（pack/temporal/unpack + 四条 commit）、附件差 **14**
	// （十张 storage + 四张 history）。这条防的是"门关只是把 pass 摘了、附件还留着"那种半修（与
	// `rtgi.restir_spatial` 那条同一条判据方向）。
	// 🔴 差值历史：第一刀 2/2 → 第二刀 4/7 → 第三刀 5/9（多一条 commit2、一张 accum2、一张 hist2）
	// → 第六刀 6/11（多一条 commit_len、一张 len、一张 hist_len）
	// → **M2 7/13**（多一条 commit_fast、一张 fast、一张 hist_fast）。⚠ 这里的 +1/+2 **不是**
	//   "双速历史一定涨两张附件"的必然：快历史若复用 accum2 的存档就不涨，而那条复用被
	//   `kRtgiNrdFastName` 声明处与 M2 锚 ③ 判死（一条是 L²、一条是未滤的 L，且换代判据要同张）。
	//   写死这两个数本身就是判据：门开态的绝对数 = 26 pass / 46 附件
	//   （对照档 restir 开、nrd 关 = 18 pass / 31 附件）。
	// P1 的 `rtgi_hitdist` 让差值 13 → 14、门开绝对数 44 → 45；债-215 的法向历史再加一 pass
	//   一张附件 → 差值 15 / 门开 46，而对照档**一个数都没动** ——
	// 这正是要的形状：尾不在时那张图在图上根本不存在（出厂/legacy/`restir && !nrdShape` 三档
	// 都不多这张附件 = 逐位锚的前提）。
	CHECK(on.passes.size() == restirOff.passes.size() + 8);
	CHECK(on.attachments.size() == restirOff.attachments.size() + 15);
	// 阳性锚点的另一半：整图可编译（读先于写、布局链自洽、history 有写者）。
	// 变异红线：把 unpack 插到 upsample **之后** → 本行红（upsample 读一张本帧没人写过的图 =
	// 读前置编译期拒）；把 commit 的源/目的对调 → 红在 hist 的"history 附件本帧无人写"；
	// 只换 m1 不换 upsample 输入 → 上面那两条换名断言红。
	expectCompileOk(on);

	// ── 反向半边：`restir=false + nrdShape=true` 时全部 nrd 名字**也**一个都不在 ──
	// 蕴含判点在 `decorateRtgiTraceOrThrow`（启动期 throw），本用例不跑它；这里钉的是
	// **装饰器自己**不依赖那条判点：`appendRtgiAttachments` 与 `appendRtgiDenoiseTail` 折的都是
	// `restir && nrdShape`，而对照臂那条 `appendRtgiDenoiseTail` 的实参写死 false。
	// 漏掉这层的现场不是崩溃，是"在对照臂的去噪尾上插三条 pass"——pack 的输入 fixed 有写者、
	// compile 照过、画面照旧，只是那条锚判的是一条没人跑的臂。
	auto legacyNrd = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(legacyNrd, /*skyNee=*/false, /*restir=*/false, /*spatial=*/false,
		/*nrdShape=*/true));
	for (const auto name : nrdPasses)
		CHECK(passIndexOf(legacyNrd, name) == legacyNrd.passes.size());
	for (const auto& w : nrdAtts)
		CHECK_FALSE(hasAttachment(legacyNrd, w.name));
	// 与门关逐字同（不是"少了三条 pass 但附件留着"）：pass 数与附件数都等于出厂态。
	CHECK(legacyNrd.passes.size() == off.passes.size());
	CHECK(legacyNrd.attachments.size() == off.attachments.size());
}

TEST_CASE("债-129 S3-A 新契约（taa）：缺 depth 照插，compile 硬失败且消息点名 'depth'；补齐则成功") {
	// P2-c 第二半（长程计划 §7 T7b1）起入口换成 plan/ops（旧装饰器已删）：这条契约**没有变**——
	// `planTaa` 也不自查「缺输入附件」，借不到前驱写者时引用规范名 `depth`（且**不**发
	// patchStoreOp），判定交回 compileRenderGraph。
	// ① 附件名不在表里 → 照插（旧行为 = return false + main_impl warn + TAA 静默不生效）
	auto d = depthPresenceGraph(MissingAtt::missing, /*withGBuffer=*/false);
	REQUIRE_FALSE(applyPlanned(d, "aa.taa").refused());
	expectCompileFailNaming(d, "pass 'taa'", "unknown attachment 'depth'");
	// ② 名在表里但插入点前无人写 → 走第二条拒绝路径（同样是硬失败，不是降级）
	auto d2 = depthPresenceGraph(MissingAtt::unwritten, /*withGBuffer=*/false);
	REQUIRE_FALSE(applyPlanned(d2, "aa.taa").refused());
	expectCompileFailNaming(d2, "pass 'taa'", "reads 'depth' before any write in the frame");
	// ③ 阳性锚点：附件 + 写者齐备 → compile 必须成功
	auto d3 = depthPresenceGraph(MissingAtt::present, /*withGBuffer=*/false);
	REQUIRE_FALSE(applyPlanned(d3, "aa.taa").refused());
	expectCompileOk(d3);
}

TEST_CASE("债-129 S3-A 新契约（velocity）：缺 depth 照插，compile 硬失败且消息点名 'depth'") {
	// P2-a 起入口换成 plan/ops（旧装饰器已删）：这条契约**没有变**——plan 也不自查「缺输入附件」，
	// 借不到前驱写者时照样引用规范名 `depth`，判定交回 compileRenderGraph。
	auto d = depthPresenceGraph(MissingAtt::missing, /*withGBuffer=*/false);
	REQUIRE_FALSE(applyPlanned(d, "velocity").refused());
	expectCompileFailNaming(d, "pass 'velocity'", "unknown attachment 'depth'");
	auto d2 = depthPresenceGraph(MissingAtt::unwritten, /*withGBuffer=*/false);
	REQUIRE_FALSE(applyPlanned(d2, "velocity").refused());
	expectCompileFailNaming(d2, "pass 'velocity'",
		"reads 'depth' before any write in the frame");
	// ③ 阳性锚点：附件 + 写者齐备 → compile 必须成功
	auto d3 = depthPresenceGraph(MissingAtt::present, /*withGBuffer=*/false);
	REQUIRE_FALSE(applyPlanned(d3, "velocity").refused());
	expectCompileOk(d3);
}

TEST_CASE("债-129 S3-A 新契约（ssr）：缺 depth 照插，compile 硬失败点名 'depth'（报错落在 ssr_trace）") {
	// P2-c 第一半起入口换成 plan/ops（旧装饰器已删）：这条契约**没有变**——`planSsr` 也**不**自查
	// 缺附件，借不到前驱写者时引用规范名 `depth`（且**不**发 patchStoreOp），判定交回 compile。
	// withGBuffer = true：ssr 的「契约表全体存在」那条（现 = `missingRole` / anchor `gbuffer`）按
	// 裁决保留，不给全表则 plan 在 depth 之前就拒了，本组判据空转。
	// ⚠ 报错的 pass 是 **ssr_trace**（trace 才读 depth，apply 不读）——needle 写错成 'ssr'
	//   会一直红，别以为是判据坏了。
	auto d = depthPresenceGraph(MissingAtt::missing, /*withGBuffer=*/true);
	REQUIRE_FALSE(applyPlanned(d, "ssr").refused());
	expectCompileFailNaming(d, "pass 'ssr_trace'", "unknown attachment 'depth'");
	auto d2 = depthPresenceGraph(MissingAtt::unwritten, /*withGBuffer=*/true);
	REQUIRE_FALSE(applyPlanned(d2, "ssr").refused());
	expectCompileFailNaming(d2, "pass 'ssr_trace'",
		"reads 'depth' before any write in the frame");
	// ③ 阳性锚点：契约表 + depth 附件 + depth 写者齐备 → compile 必须成功
	auto d3 = depthPresenceGraph(MissingAtt::present, /*withGBuffer=*/true);
	REQUIRE_FALSE(applyPlanned(d3, "ssr").refused());
	expectCompileOk(d3);
}

TEST_CASE("债-129 S3-A 新契约（ao_apply）：缺 ao 照插，compile 硬失败且消息点名 'ao'（非 ao_applied）") {
	// 🔴 入口 = `applyPlanned`（旧 `decorateAoApplyPass` 已随 §7 T7b2b2 退场）；这条契约**没有变**——
	//   `planAoApply` 同样**不**自查「缺输入附件」，它引用的本来就是常量名 kAoName，判定交回 compile。
	// ① 缺附件 → 照插
	auto d = aoPresenceGraph(MissingAtt::missing);
	REQUIRE_FALSE(applyPlanned(d, "ao_apply").refused());
	expectCompileFailNaming(d, "pass 'ao_apply'", "unknown attachment 'ao'");
	// ② 有 ao 附件但无人写（无 ao pass 的图形态）→ 第二条拒绝路径
	auto d2 = aoPresenceGraph(MissingAtt::unwritten);
	REQUIRE_FALSE(applyPlanned(d2, "ao_apply").refused());
	expectCompileFailNaming(d2, "pass 'ao_apply'",
		"reads 'ao' before any write in the frame");
	// ③ 阳性锚点：ao 附件 + ao pass 齐备 → compile 必须成功
	auto d3 = aoPresenceGraph(MissingAtt::present);
	REQUIRE_FALSE(applyPlanned(d3, "ao_apply").refused());
	expectCompileOk(d3);
}

// ============================================================================
// 债-129 S3：装饰次序契约 = 目录 after/before + checkAdoptionOrder（行为矩阵）
// ============================================================================
//
// 【为什么次序会决定图形态】链上 plan 都锚同一个 `swapchainColorConsumerIndex`（= tonemap）
// 并在它之前插入 ⟹ **锚点是对"当前 desc"求值的**，落图次序直接决定最终落点。把 velocity
// 挪到 ao_apply 之后：ao_apply 先插到 tonemap 前，velocity 再插到（已后移的）tonemap 前
// ⟹ velocity 夹在 ao_apply 与 tonemap 之间、**吃不到时域滤波**。那张图 compile 照样过、
// 无 hazard、无 warning、画面静默错（phase15_plan §3.2 缺口 2 给 ssr 记过的就是那个形态）。
//
// 【判据住哪】装配序住在 `render_graph_assembly_impl.cppm`；次序不变量由目录的 `after`/`before`
// （`aa.taa.after = {ssr, velocity, velocity_skinned}`、`ao_apply.after = {…velocity…}`）
// + `checkAdoptionOrder` 承载，拒绝码 = `orderConflict`（见下面那两条 adopt 用例）。
// §7 T9c（2026-12-08）起旧的内联次序谓词已删除（它曾在链装饰器里硬编码「taa / ao_apply 已在
// 图里 = 太晚」，最后一处问者是 highlight 的旧可逆配方）⟹ 本节只有新轨：
//  - 落图次序用例 = 走 `adoptForTest`，钉 `orderConflict` + 图不被改（velocity / ssr 各一组）；
//  - 拒绝码分流用例 = 次序与锚点两种失败必须落到**不同的码**上。
// 旧谓词的机制沿革 → docs/风格检查规则.md §15.7；链次序矩阵 → tests/test_render_graph_order.cppm。
//
// 🔴 【可达性（2026-10-17 首测，2026-11-10 第四刀改判）】旧版本这里写的是「"velocity 挪到
// taa 之后"**配不出来**」——当时 `velocityField` 只由 `aa="fsr"` 派生，而 `aa` 是三态互斥键
// ⟹ velocity 与 taa 不可能同时在图里。第四刀给速度场加了第二条来源 `rtgi.nrd_shape`
// （`deriveVelocityField`），于是 **`aa="taa"` + `rtgi.nrd_shape=true` 让两枚 pass 第一次
// 可以同时在图里**，下面 ① 那组从 API 层用例升级为**配置可达形态**。
// 真正可达的另一种挪错仍是 **velocity 挪到 ao_apply 之后**（`aa="fsr"` 同时开这两者）。
//
// 【为什么不给 taa 加判据】"taa / ao_apply 必须最后"是**涌现**性质：只要链上每个成员在
// "那两个已在图里"时都拒绝，它就成立——不需要问它们"我是不是太晚了"。覆盖面有两处机器判据：
// 目录申报本身（`after` 漏了谁，`checkAdoptionOrder` 就不知道要拦谁）+
// `tests/test_render_graph_order.cppm` 的行为矩阵（删一条 `after` 边必须红）。
//
// 🔴 【消息内容为什么不在这里断言】启动期包装层（旧的 `decorateVelocityOrThrow`）随 velocity
// 装饰器一起退场了：装配层现在直接把 `RgRefusal` 拼进 throw 消息，而 `rgl_tests` 只链**引擎四库**
// （tests/CMakeLists.txt）——main 模块带 `main()`，链进来与 doctest 的 main 冲突 ⟹ 装配层在单元层
// 结构性不可达。单元层能做、也最该做的是下面那条**拒绝码分流**用例：次序与锚点两种失败必须落到
// **不同的码**上（`orderConflict` vs `missingRole`），因为消息文案就是由这个码生成的——两码相同
// 等于回到"假消息比没消息更坏"的老问题（S3-C 纪律）。
//
// 【变异红线】
//  - 把目录里 `aa.taa.after` 的 `velocity` 删掉 + `ao_apply.after` 的 `velocity` 删掉 → 下面
//    两条 adopt 反向用例当场红（🔴 这就是"次序判据真的在做事"的证明，正确序下它永不触发）。
//    ⚠ 只删一条不会全红：那正是"覆盖面逐档各钉一次"的用法（taa 那一半与 ao_apply 那一半分开钉）。
//    同一手法今天对 ssr 也要各钉一次（上面 ssr 那组的 ①②），因为
//    `aa.taa.after` / `ao_apply.after` 里 `velocity` 与 `ssr` 是**同一张表里的不同格子**，
//    删错一枚的另一半仍然绿。
//  - 把次序判据硬编码回 `planVelocity`（第二份真相源）→ 本组仍绿；红的是目录/plan 的分工裁决
//    与人读的 §4.16（这一条今天没有机器判据，登记在上面那段）。

TEST_CASE("velocity 落图次序（目录判据）：taa / ao_apply 已在图里 → orderConflict 且不动图；装配序阳性配对") {
	// ① taa 在图里 = 把落图次序挪错。用**真实落图入口**造图（先落 taa plan 再 adopt velocity），
	//    比手搓一个"看起来像"的图更硬。⚠ 这张图**没有次序判据也能落图**：锚点 = 读 taa_out 的
	//    tonemap（仍是 sampleRead 色附件）、depth 也在 opaque 之前写好 ⟹ velocity 会插进 taa 与
	//    tonemap 之间 = 正是"吃不到时域滤波"的坏形态。所以本条失败侧观察的是"坏形态没有发生"。
	{
		auto d = depthPresenceGraph(MissingAtt::present, /*withGBuffer=*/false);
		REQUIRE_FALSE(applyPlanned(d, "aa.taa").refused());  // T7b1 起 taa 走 plan/ops
		const size_t attsBefore = d.attachments.size();
		const size_t passesBefore = d.passes.size();
		const auto velRefusal = adoptForTest(d, "velocity");
		CHECK(velRefusal.code == RgRefusalCode::orderConflict);
		CHECK(velRefusal.anchor == "aa.taa");  // 被违反的申报在 taa 那一侧（velocity.after 不含 taa）
		CHECK(d.attachments.size() == attsBefore);  // 失败路径不得留下半成品附件
		CHECK(d.passes.size() == passesBefore);     // 也不得留下半个 pass
	}
	// ② ao_apply 在图里（aa=fsr 形态挪错）：同理，没有判据时 velocity 会插进 ao_apply 与
	//    tonemap 之间（色输入 = ao_applied 那条链上）。这一半与 ① **分开钉**：目录里
	//    `aa.taa.after` 与 `ao_apply.after` 是两条申报，删掉任一条只该红对应那一半。
	{
		auto d = aoPresenceGraph(MissingAtt::present);
		REQUIRE_FALSE(applyPlanned(d, "ao_apply").refused());  // ao_apply 已在图里（§7 T7b2b2 起走 plan/ops）
		const size_t attsBefore = d.attachments.size();
		const size_t passesBefore = d.passes.size();
		const auto velRefusal = adoptForTest(d, "velocity");
		CHECK(velRefusal.code == RgRefusalCode::orderConflict);
		CHECK(velRefusal.anchor == "ao_apply");  // 与 ① 分开钉：这一半的申报在 ao_apply 那一侧
		CHECK(d.attachments.size() == attsBefore);
		CHECK(d.passes.size() == passesBefore);
	}
	// ③ 阳性锚点（**正确次序**）：同一骨架不先跑 taa / ao_apply 就必须落图成功，且落点在
	//    tonemap 之前。这条证明 ①② 确由"图里已有那两个 pass"触发，不是判据写死恒拒；
	//    它同时就是"本刀逐位不变"的单元层形态。
	{
		auto d = depthPresenceGraph(MissingAtt::present, /*withGBuffer=*/false);
		REQUIRE_FALSE(adoptForTest(d, "velocity").refused());
		CHECK(passIndexOf(d, kVelocityPassName) + 1 == passIndexOf(d, "tonemap"));
	}
	// ④ 🔴 涌现性质的正面钉：正确序（velocity **先于** taa）下两者都成功，落点 =
	//    [velocity, taa, tonemap]，整图可编译。与 ① 合起来说明判据"只在挪错时响"——
	//    正确序下零改变（逐位不变的结构性原因，不是"我测了一下没变"）。
	{
		auto d = depthPresenceGraph(MissingAtt::present, /*withGBuffer=*/false);
		REQUIRE_FALSE(adoptForTest(d, "velocity").refused());
		REQUIRE_FALSE(applyPlanned(d, "aa.taa").refused());  // taa 后落（T7b1 起走 plan/ops）
		const size_t velIdx = passIndexOf(d, kVelocityPassName);
		const size_t taaIdx = passIndexOf(d, kTaaPassName);
		const size_t toneIdx = passIndexOf(d, "tonemap");
		CHECK(velIdx + 1 == taaIdx);
		CHECK(taaIdx + 1 == toneIdx);
		const auto g = compileRenderGraph(d);
		INFO(errOf(g));
		CHECK(g.has_value());
	}
	// ⑤ 目录判据按**整枚实现**认（`aa.taa.providesPasses = {taa, taa_commit}`）⟹ 只有
	//    `taa_commit`、没有 `taa` 的畸形图也拦。生产里造不出这种图（commit 只随 taa 一起落），
	//    钉它是为了将来有人**只删 taa 保留 commit** 时知道目录轨会拦。
	{
		auto d = depthPresenceGraph(MissingAtt::present, /*withGBuffer=*/false);
		d.passes.push_back(RgPassDesc{.name = std::string{kTaaCommitPassName},
			.kind = RgPassKind::blit, .state = std::string{kTaaCommitPassName}});
		CHECK(adoptForTest(d, "velocity").code == RgRefusalCode::orderConflict);
	}
}

TEST_CASE("late 图上 velocity / ssr 的 adopt 各钉一次：taa 或 ao_apply 已在图里 → orderConflict") {
	// 目录次序矩阵的完整版在 `tests/test_render_graph_order.cppm`；这条是本文件里的单点对账：
	// 同一张 late 图上，两枚成员各自走 adopt。late = 任一「必须在我之前」的成员已落图
	//（`aa.taa.after` / `ao_apply.after` 都含 velocity 与 ssr，所以两枚成员在两种 late 形态下
	// 都必须被拒）。两枚分开断言：删掉目录里任一条边只该红对应那一半。
	// ⚠ 骨架取 ssr 的 full 档（velocity 不需要 G-buffer，但两边必须**同一张图**才叫对账）。
	auto probe = [](SsrGBufferMode mode, bool withTaa, bool withAoApply) {
		auto base = ssrSkeletonGraph(mode);
		if (withTaa)
			REQUIRE_FALSE(applyPlanned(base, "aa.taa").refused());  // T7b1 起 taa 走 plan/ops
		if (withAoApply) {
			base.attachments.push_back(offscreenAtt("ao"));  // r8_unorm = kAoFormat
			base.passes.insert(base.passes.begin() + 1, RgPassDesc{.name = "ao",
				.kind = RgPassKind::drawLight, .state = "ao", .outputs = {colorOut("ao")},
				.inputs = {sampleIn("depth")}});
			REQUIRE_FALSE(applyPlanned(base, "ao_apply").refused());  // T7b2b2 起 ao_apply 走 plan/ops
		}
		const bool late = withTaa || withAoApply;
		auto dVel = base;
		auto dSsr = base;
		const auto velRefusal = adoptForTest(dVel, "velocity");
		const auto ssrRefusal = adoptForTest(dSsr, "ssr");
		CHECK(velRefusal.refused() == late);
		CHECK(velRefusal.code == (late ? RgRefusalCode::orderConflict : RgRefusalCode::none));
		CHECK(ssrRefusal.refused() == late);
		CHECK(ssrRefusal.code == (late ? RgRefusalCode::orderConflict : RgRefusalCode::none));
		// 拒绝时不得留下半成品（working 副本 + 整体替换）。
		if (late) {
			CHECK(dVel.passes.size() == base.passes.size());
			CHECK(dVel.attachments.size() == base.attachments.size());
			CHECK(dSsr.passes.size() == base.passes.size());
			CHECK(dSsr.attachments.size() == base.attachments.size());
			CHECK(graphShape(dSsr) == graphShape(base));  // 比数数量严：挪一位、多一条输入都红
		}
	};
	for (const auto mode : {SsrGBufferMode::full}) {
		probe(mode, /*withTaa=*/false, /*withAoApply=*/false);  // 装配序：两边都必须成功
		probe(mode, /*withTaa=*/true, /*withAoApply=*/false);
		probe(mode, /*withTaa=*/false, /*withAoApply=*/true);
	}
}

TEST_CASE("velocity 的两种失败落到**不同拒绝码**（次序 vs 锚点未命中）——防假消息") {
	// 🔴 本节段头说过装配层的 throw 消息在单元层不可达。今天消息不是三目选出来的，而是**由拒绝码
	// 生成**的 ⟹ 单元层能钉的最强形态就是：两种失败必须落在两个不同的码上。两个码相同 = 装配层
	// 只能报一条含糊消息（把人支去查 variant，而真正错的是次序），那正是 S3-C 立过纪律的那件事。
	// ① 次序那一半：taa 在图里 → `orderConflict`。
	{
		auto d = depthPresenceGraph(MissingAtt::present, /*withGBuffer=*/false);
		REQUIRE_FALSE(applyPlanned(d, "aa.taa").refused());  // T7b1 起 taa 走 plan/ops
		CHECK(adoptForTest(d, "velocity").code == RgRefusalCode::orderConflict);
	}
	// ② 锚点那一半：blit 上屏变体（offscreen DIAG 路线，transferRead ≠ sampleRead）→ plan 自己
	//    报「没有成片消费者」= `missingRole`。
	{
		RgGraphDesc d;
		d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("scene_rt", "rgba16_sfloat")};
		d.passes = {
			RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
				.drawSource = "opaque", .outputs = {colorOut("scene_rt"), depthOut("depth")}},
			RgPassDesc{.name = "composite", .kind = RgPassKind::blit,
				.outputs = {RgPassAttachment{.attachment = "swapchain",
					.usage = RgUsage::transferWrite}},
				.inputs = {RgPassAttachment{.attachment = "scene_rt",
					.usage = RgUsage::transferRead}}},
		};
		const auto refusal = adoptForTest(d, "velocity");
		CHECK(refusal.code == RgRefusalCode::missingRole);
		// 两码**不同**才是本用例的判据本体（各自"是某个码"的两条断言单独看都可能被
		// "两半都返同一个码"骗过）。
		CHECK(refusal.code != RgRefusalCode::orderConflict);
	}
	// ③ 两半都不命中 = 正确次序下的正常路径：落图成功（防"判据恒真"把 ① 变成一条永真判据
	//    ——那样 ①② 都绿但码选择器其实是个常量）。
	{
		auto d = depthPresenceGraph(MissingAtt::present, /*withGBuffer=*/false);
		CHECK_FALSE(adoptForTest(d, "velocity").refused());
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 10：图事实查询面（债-129 S1a）——「图里有没有 X / X 的槽位是几」的唯一提供者
// ═══════════════════════════════════════════════════════════════════════════
/*
 * ## 为什么值得钉
 *
 * 收口前 6 处消费者各写一份 `find_if(attachments, name==…)`，两份 FSR 判据的条件集已经
 * 漂到不同（装配层 4 条 vs Renderer 3 条，且色输入那半漏了 `ao_applied` 档）。这类代码
 * 坏了不崩、VVL 不抓，症状是「FSR 静默没接」或「画面只是糊」——正是毫秒级纯函数该钉的形状。
 *
 * ## 阳性锚点（变异红线，逐条对应）
 *
 *  - `graphAttachmentSlot` 的 `it == end` 分支改成 `return 0` → 「查不到」用例红；
 *    下标算成常量 0 → 「slot = 声明序」里第 2、3 个附件的断言红（**所以必须查多个不同
 *    下标**，只查第 0 个的测试对这条变异是瞎的）。
 *  - 名字比较改成 `contains` 式前缀匹配 → 「名字是前缀的附件不得命中」红。
 *  - `graphHasPassState` 删掉 `state` 半边比较 → 「同 kind 不同 state = false」红；
 *    删掉 `kind` 半边 → 「同 state 不同 kind = false」红（🔴 对称判据两半边各一条，
 *    只钉一半会被后来人读成"整条已验"）。
 *  - `graphFsrColorInput` 的优先级链去掉 `ao_applied` 档 → 「三档全在取 ao」红
 *    （**这一格就是收口前 `computeFsrUsable` 漏掉的那一档**，变异即历史故障）。
 *  - 去掉 `ssr_applied` 档 → 态 3b 与 16 组合表里含 ssr 的格红（**这一格是 2026-10-16 实测
 *    补上的真漏档**：`initFsr` 原始三档链没有 ssr_applied，装配层四档链有 ⟹ 链头落不到
 *    ssr_applied 时 FSR 读未经 SSR 的成片，静默丢反射。⚠ 该形态作为真实配置已于债-129 S3-A
 *    不可达 —— ao_apply 那时会照插、缺 ao 附件直接被 compile 拒；本档按**纯函数契约**测，
 *    理由与不可达论证见 `render_graph_facts.cppm`）。
 *  - 16 组合表的附件表**按优先级从低到高铺** ⟹ 实现退化成「取第一个存在的附件」时整片红。
 *  - `baseSpace` 恒写 false → 「选 taa_out ⟹ 基空间」红；恒写 true → 另几格红。
 *  - `RgFsrInputs::complete()` 删掉任一半检查 → 对应那条「缺一个输入」用例红
 *    （🔴 三个输入各一条缺位用例，缺一条就是给"删掉那半边"留的空位）。
 *  - 把 FSR 的深度改成按 kind 查 → 「按名查与按 kind 查不同轴」红，逼改的人回答
 *    自定义图上 FSR 可用性变了没有。
 *
 * ## 与测试侧 `slotOf` / `passIndexOf` 的关系（别合并）
 *
 * 本文件早先的 helper `slotOf` 自己扫一遍 attachments，注释明写「不依赖被测代码的查找函数
 * ——否则查找函数坏了就一起瞎」。本组**不**用它做期望值：期望下标全部是声明序字面量。
 */

namespace {

RgCompiledAttachment ca(std::string name, RgAttachmentKind kind) {
	return RgCompiledAttachment{.name = std::move(name), .kind = kind};
}

std::vector<RgCompiledAttachment> attTable(
	std::initializer_list<std::pair<std::string, RgAttachmentKind>> in) {
	std::vector<RgCompiledAttachment> v;
	v.reserve(in.size());
	for (const auto& [name, kind] : in)
		v.push_back(RgCompiledAttachment{.name = name, .kind = kind});
	return v;
}

RgPassPlan compiledPass(std::string name, RgPassKind kind, std::string state) {
	return RgPassPlan{.name = std::move(name), .kind = kind, .state = std::move(state)};
}

}  // namespace

TEST_CASE("graphAttachmentSlot：命中返回声明序下标，未命中返回 nullopt") {
	const auto atts = attTable({{"swapchain", RgAttachmentKind::swapchain},
		{"depth", RgAttachmentKind::depth}, {"scene_hdr", RgAttachmentKind::offscreen},
		{"velocity", RgAttachmentKind::offscreen}});

	// 期望下标 = 声明序字面量（不来自被测码）。查**四个不同下标**：只查 0 号对
	// 「下标算成常量 0」这种变异是瞎的。
	CHECK(graphAttachmentSlot(atts, "swapchain") == 0u);
	CHECK(graphAttachmentSlot(atts, "depth") == 1u);
	CHECK(graphAttachmentSlot(atts, "scene_hdr") == 2u);
	CHECK(graphAttachmentSlot(atts, "velocity") == 3u);

	// 反向：不存在 = nullopt（不是 0，0 是合法槽位）。
	CHECK_FALSE(graphAttachmentSlot(atts, "taa_out").has_value());
	// 反向：前缀命中**不算**命中（钉住整串相等，不是 contains 式实现）。
	CHECK_FALSE(graphAttachmentSlot(atts, "scene").has_value());
	CHECK_FALSE(graphAttachmentSlot(atts, "scene_hdr2").has_value());
	// 反向：空表查什么都空（空集合上的 any_of 恒真是假绿温床，这里显式钉住）。
	const std::vector<RgCompiledAttachment> empty;
	CHECK_FALSE(graphAttachmentSlot(empty, "depth").has_value());
}

TEST_CASE("graphAttachmentSlotByKind：按 kind 命中，多条同 kind 取第一条（与收口前 find_if 逐位同）") {
	const auto atts = attTable({{"swapchain", RgAttachmentKind::swapchain},
		{"depth", RgAttachmentKind::depth}, {"shadow_map", RgAttachmentKind::depthOffscreen},
		{"depth2", RgAttachmentKind::depth}});
	CHECK(graphAttachmentSlotByKind(atts, RgAttachmentKind::swapchain) == 0u);
	CHECK(graphAttachmentSlotByKind(atts, RgAttachmentKind::depth) == 1u);
	// 同 kind 第二条存在，但取**第一条**（收口前 izbPreFrame 的 find_if 就是这个语义）。
	CHECK(graphAttachmentSlotByKind(atts, RgAttachmentKind::depth) != 3u);
	CHECK(graphAttachmentSlotByKind(atts, RgAttachmentKind::depthOffscreen) == 2u);
	// 反向：图里没有的 kind = nullopt。
	CHECK_FALSE(graphAttachmentSlotByKind(atts, RgAttachmentKind::buffer).has_value());
}

TEST_CASE("graphHasPassState：kind 与 state 两半边各钉一条（对称判据）") {
	const std::vector<RgPassPlan> passes = {
		compiledPass("opaque", RgPassKind::drawMesh, "opaque"),
		compiledPass("light", RgPassKind::drawLight, std::string{kDeferredLightState}),
		compiledPass("tonemap", RgPassKind::drawLight, "tonemap")};

	CHECK(graphHasPassState(passes, RgPassKind::drawLight, kDeferredLightState));
	// 🔴 半边一：kind 对、state 不对 → false（删掉 state 比较就红）。
	CHECK_FALSE(graphHasPassState(passes, RgPassKind::drawLight, "no_such_state"));
	// 🔴 半边二：state 对、kind 不对 → false（删掉 kind 比较就红）。
	CHECK_FALSE(graphHasPassState(passes, RgPassKind::drawMesh, kDeferredLightState));

	// graphHasDeferredLight 现在是 graphHasPassState 的薄封装：正/反都要还在。
	CHECK(graphHasDeferredLight(passes));
	const std::vector<RgPassPlan> noLight = {
		compiledPass("opaque", RgPassKind::drawMesh, "opaque")};
	CHECK_FALSE(graphHasDeferredLight(noLight));
	// 同 state 名但 kind 不是 drawLight 的图：不算 deferred 光照（收口前的 any_of 就如此）。
	const std::vector<RgPassPlan> fakeKind = {
		compiledPass("fake", RgPassKind::drawMesh, std::string{kDeferredLightState})};
	CHECK_FALSE(graphHasDeferredLight(fakeKind));
}

TEST_CASE("graphFsrColorInput：ao_applied > taa_out > ssr_applied > scene_hdr 逐档例 + 基空间判定") {
	// 态 1：三档全在 → 取 ao_applied，且**不是**基空间（AO 施加点带抖动）。
	// 🔴 这一格就是收口前 computeFsrUsable 漏掉的那一档（它只判 taa_out || scene_hdr）。
	const auto allThree = attTable({{"swapchain", RgAttachmentKind::swapchain},
		{"scene_hdr", RgAttachmentKind::offscreen}, {"taa_out", RgAttachmentKind::offscreen},
		{"ao_applied", RgAttachmentKind::offscreen}});
	const auto c1 = graphFsrColorInput(allThree);
	REQUIRE(c1.has_value());
	CHECK(c1->slot == 3u);
	CHECK_FALSE(c1->baseSpace);

	// 态 2：无 ao_applied、有 taa_out → 取 taa_out，且**必须**报基空间（FSR 的
	// jitterOffset 取 0 的唯一依据；写错不报错，症状只是糊）。
	const auto taaOnly = attTable({{"scene_hdr", RgAttachmentKind::offscreen},
		{"taa_out", RgAttachmentKind::offscreen}});
	const auto c2 = graphFsrColorInput(taaOnly);
	REQUIRE(c2.has_value());
	CHECK(c2->slot == 1u);
	CHECK(c2->baseSpace);

	// 态 3：只有 scene_hdr → 取它，非基空间。
	const auto hdrOnly = attTable({{"swapchain", RgAttachmentKind::swapchain},
		{"scene_hdr", RgAttachmentKind::offscreen}});
	const auto c3 = graphFsrColorInput(hdrOnly);
	REQUIRE(c3.has_value());
	CHECK(c3->slot == 1u);
	CHECK_FALSE(c3->baseSpace);

	// 态 3b（🔴 2026-10-16 漏档修复的专例）：ssr_applied + scene_hdr，无 ao_applied / taa_out。
	// 修复前这里返回 scene_hdr ⟹ FSR 读**未经 SSR 的成片**，SSR 整条静默丢掉（不崩、不报错、
	// VVL 不抓）。
	// ⚠ **这个组合作为「引擎真实可达形态」已随债-129 S3-A 消失**（原注释写的「= 已退场的
	//   `decorateAoApplyPass` 跳过条件 2 的真实形态」已失效，那条跳过条件被删了）：同样的配置下 ao_apply 现在**照插**
	//   ao 引用，图里没有 ao 附件 ⟹ `compileRenderGraph` 直接拒、**进程起不来**，走不到问 FSR
	//   色输入这一步。论证与「为什么这一档仍然保留」见 `render_graph_facts.cppm` 的实现注释。
	// ⟹ 本用例因此是**纯函数契约**用例（链的相对次序不依赖可达性），不是形态用例；别因为它
	//   "测不到真实配置"就删档 —— 装配层 tonemap 链是四档，两条链必须结构同序。
	const auto ssrOnly = attTable({{"swapchain", RgAttachmentKind::swapchain},
		{"scene_hdr", RgAttachmentKind::offscreen}, {"ssr_applied", RgAttachmentKind::offscreen}});
	const auto c3b = graphFsrColorInput(ssrOnly);
	REQUIRE(c3b.has_value());
	CHECK(c3b->slot == 2u);
	CHECK_FALSE(c3b->baseSpace);  // ssr_applied 由 scene_hdr 合成而来，抖动还在

	// 态 4（反向）：四档全无 → nullopt（= FSR 没有色输入可接）。
	const auto none = attTable({{"swapchain", RgAttachmentKind::swapchain},
		{"depth", RgAttachmentKind::depth}});
	CHECK_FALSE(graphFsrColorInput(none).has_value());
}

TEST_CASE("色输入链 16 组合对账：graphFsrColorInput 必须与装配层 tonemap 链同解") {
	/*
	 * 期望值出处 = 装配层 `assembleHdrAoChain`（main_scene.cppm）那条链的**顺序覆盖**写法
	 * （低优先级先赋、高优先级后覆盖）——那是被测码之外的第二判据，不是抄本函数。
	 *
	 * 🔴 为什么用表而不是让装配层直接吃本函数：那条链要按档**条件领建 RT 堆槽**（门关 =
	 * 堆槽零变化，是逐位性质），改成「先问链头再领对应槽」会动到领建序。所以本表是当前形态下
	 * 能做到的最强判据；真正合一 = S1b 候选收口对象（论证 → render_graph.cppm 接口注释）。
	 *
	 * 变异红线：① 删掉 ssr_applied 档 → mask 含 ssr 而不含 ao/taa 的那些格红；
	 * ② 实现退化成「取表里第一个存在的附件」→ **全部含更高优先级档的格红**（附件表故意按
	 *    优先级**从低到高**铺，见下）；③ baseSpace 恒真/恒假 → 对应格红。
	 */
	const std::string_view tiers[4] = {std::string_view{kAoAppliedName},
		std::string_view{kTaaOutName}, std::string_view{kSsrAppliedName},
		std::string_view{kSceneHdrName}};  // 序 = 优先级高 → 低
	for (int mask = 0; mask < (1 << 4); ++mask) {
		std::vector<RgCompiledAttachment> atts{ca("swapchain", RgAttachmentKind::swapchain)};
		for (size_t t = 4; t-- > 0;)  // 按优先级**从低到高**铺 ⟹ 表序与优先级相反
			if (mask & (1 << t))
				atts.push_back(ca(std::string{tiers[t]}, RgAttachmentKind::offscreen));
		// 期望 = 优先级最高的存在档（= 装配层顺序覆盖的终值）。
		int expected = -1;
		for (size_t t = 0; t < 4; ++t)
			if (mask & (1 << t)) { expected = static_cast<int>(t); break; }
		INFO("mask = " << mask << "（bit0=ao bit1=taa bit2=ssr bit3=hdr）");
		const auto got = graphFsrColorInput(atts);
		if (expected < 0) {
			CHECK_FALSE(got.has_value());
			continue;
		}
		REQUIRE(got.has_value());
		CHECK(atts[got->slot].name == tiers[expected]);
		CHECK(got->baseSpace == (expected == 1));  // 只有 taa_out 在基空间
	}
}

TEST_CASE("graphFsrInputs().complete()：三个输入各配一条「缺它一个」用例（对称判据三半边）") {
	const auto make = [](bool color, bool velocity, bool depth) {
		std::vector<RgCompiledAttachment> a{ca("swapchain", RgAttachmentKind::swapchain)};
		if (color)
			a.push_back(ca("scene_hdr", RgAttachmentKind::offscreen));
		if (velocity)
			a.push_back(ca(std::string{kVelocityName}, RgAttachmentKind::offscreen));
		if (depth)
			a.push_back(ca(std::string{kDepthName}, RgAttachmentKind::depth));
		return a;
	};
	CHECK(graphFsrInputs(make(true, true, true)).complete());
	// 🔴 三半边各一条：删掉 complete() 里任一半检查，对应这条必须红。
	CHECK_FALSE(graphFsrInputs(make(false, true, true)).complete());
	CHECK_FALSE(graphFsrInputs(make(true, false, true)).complete());
	CHECK_FALSE(graphFsrInputs(make(true, true, false)).complete());

	// 齐备时三个槽位都带内容（initFsr 的报错要能指名缺哪个，所以判据带内容不只 bool）。
	const auto full = graphFsrInputs(make(true, true, true));
	REQUIRE(full.complete());
	CHECK(full.color->slot == 1u);
	CHECK(full.velocity == 2u);
	CHECK(full.depth == 3u);
}

TEST_CASE("FSR 深度按**名**查、IZB 深度按 **kind** 查：两条轴刻意不合并") {
	// 手写图里 kind=depth 的附件可以叫别的名字（`kDepthName` 头注释的裁决）。
	const auto atts = attTable({{"swapchain", RgAttachmentKind::swapchain},
		{"zbuf", RgAttachmentKind::depth}, {"scene_hdr", RgAttachmentKind::offscreen},
		{"velocity", RgAttachmentKind::offscreen}});
	// 按 kind 查得到（IZB 那条路走得通）……
	CHECK(graphAttachmentSlotByKind(atts, RgAttachmentKind::depth) == 1u);
	// ……按名查不到（FSR 因此不接）——把 FSR 改成按 kind 查就会让这条红。
	CHECK_FALSE(graphFsrInputs(atts).complete());
	CHECK_FALSE(graphAttachmentSlot(atts, kDepthName).has_value());
}

TEST_CASE("真图对账：出厂 deferred 图不接 FSR（缺 velocity），装饰速度场后接、色输入 = scene_hdr") {
	// 出厂 deferred 图（原出厂 forward 图随刀②.2 删除，本对账换喂出厂内建图）：有色输入
	//（scene_hdr）、有深度，**没有** velocity pass/附件 ⟹ complete() 假。这条把「出厂不接
	// FSR」从"日志里没那行"变成毫秒级判据。
	const auto factory = compileRenderGraph(deferredRenderGraphDesc());
	REQUIRE(factory.has_value());
	const auto fi = graphFsrInputs(factory->attachments);
	REQUIRE(fi.color.has_value());
	CHECK_FALSE(fi.color->baseSpace);  // 出厂没有 taa_out
	CHECK_FALSE(fi.complete());

	// 落上速度场后重编：齐备，且色输入仍是 scene_hdr（速度场不换色输入）。
	RgGraphDesc d = deferredRenderGraphDesc();
	REQUIRE_FALSE(applyPlanned(d, "velocity").refused());
	const auto g = compileRenderGraph(d);
	INFO(errOf(g));
	REQUIRE(g.has_value());
	const auto vi = graphFsrInputs(g->attachments);
	CHECK(vi.complete());
	CHECK(vi.color->slot == slotOf(*g, "scene_hdr"));
	CHECK_FALSE(vi.color->baseSpace);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 11：内建 deferred 图的形状契约（2026-10-18 透明混合管线刀1 起进 just test）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("renderGraphSelfCheck 零失败——且它此前**只在启动期跑**，图形态断言不在测试网里") {
	// 这条 CHECK 的全部价值在**调用位置**：renderGraphSelfCheck 此前唯一的调用点是
	// main_impl（启动期），⟹「deferred 图应该是几段、透明段挂几张色附件、load 是不是 Clear」
	// 这些断言只有**有人真的把引擎跑起来**才会执行。`just test` 毫秒级、无设备，加这一行
	// 就把整批图形态断言搬进每次提交的必经之路。
	// **变异红线**：把 deferredRenderGraphDesc 的 transparent.outputs 里 scene_hdr 的
	// RgLoadOp::load 改成 clear → 本用例红（selfCheckDeferredTransparentPass 第③条）；
	// 把 d.passes 里 transparent 与 aoPass() 换序 → 红（selfCheckStructure 的下标断言 +
	// selfCheckDeferredAoPass 喂到透明段上）。
	CHECK(renderGraphSelfCheck().empty());
}

TEST_CASE("内建 deferred 图 = geometry→ao→light→transparent→tonemap；透明段单附件 + Load + 借深度") {
	// 与上一条**不互为副本**：selfCheck 断的是"图声明与期望形状一致"，本用例断的是
	// 「编译产物里透明段确实长这样」——两条判据出处不同（前者在引擎内、本条在测试内），
	// 只有一条被改坏时另一条仍会红。
	const auto g = compileRenderGraph(deferredRenderGraphDesc());
	REQUIRE(g.has_value());
	INFO(errOf(g));
	REQUIRE(g->passes.size() == 5);
	std::vector<std::string> names;
	for (const auto& p : g->passes)
		names.push_back(p.name);
	// 2026-11-01：ao 提前到 light **之前**（`ao.in_lighting` 要在 light.frag 里只乘 IBL 漫反射；
	// 原来排在 transparent 之后）。相机/透明段语义不变。
	CHECK(names == std::vector<std::string>{"geometry", "ao", "light", "transparent", "tonemap"});

	const auto& tp = g->passes[3];
	CHECK(tp.kind == RgPassKind::drawMesh);
	CHECK(tp.state == "transparent");
	CHECK(tp.drawSource == "transparent");  // 段名错 = segmentSpan 兜底分支照样返回透明段（静默画两遍）
	// 🔴 单色附件 = blend 图元按"单目标"烘焙的前提（5-MRT 条目画进这张 pass 是 VVL 才炸）
	REQUIRE(tp.colors.size() == 1);
	CHECK(tp.colors[0].slot == slotOf(*g, "scene_hdr"));
	CHECK(tp.colors[0].loadOp == vk::AttachmentLoadOp::eLoad);  // Clear = 抹掉已打光成片
	CHECK(tp.colors[0].storeOp == vk::AttachmentStoreOp::eStore);  // 下游 ao/tonemap 还要读
	REQUIRE(tp.depth.has_value());
	CHECK(tp.depth->loadOp == vk::AttachmentLoadOp::eLoad);  // 借 geometry 写的深度，只测不写
	// 反向对照（防"colors.size()==1 对每个 pass 都成立"这种空判据）：opaque 段就是 5 张
	CHECK(g->passes[0].colors.size() == 5);
	// 深度布局链（2026-11-01 新序）：ao 是**第一个**把 depth 转成 ShaderReadOnly 的 pass
	//（它要采深度算遮蔽）；light 不碰深度；透明段在 ao 之后借深度只测不写 ⟹ 必须
	// SRO→DSAO 再转回来（代价换来「直接光不再被 SSAO 压」）。
	const auto depthLayout = [](const RgPassPlan& p, vk::ImageLayout want) {
		return std::ranges::any_of(p.barriers, [want](const RgBarrierPlan& b) {
			return b.aspect == vk::ImageAspectFlagBits::eDepth && b.newLayout == want;
		});
	};
	CHECK_FALSE(depthLayout(g->passes[0], vk::ImageLayout::eShaderReadOnlyOptimal));
	CHECK(depthLayout(g->passes[1], vk::ImageLayout::eShaderReadOnlyOptimal));  // ← ao
	CHECK_FALSE(depthLayout(g->passes[2], vk::ImageLayout::eShaderReadOnlyOptimal));
	CHECK(depthLayout(g->passes[3],
		vk::ImageLayout::eDepthStencilAttachmentOptimal));  // ← 透明段从 SRO 借回深度
}

TEST_CASE("ao.rtao plan 落图：rtao 通道改 pass 身份 + 末尾追加 gbuffer_normal；出口附件名不变；缺件结构化拒绝且不动图") {
	// ⚠ 2026-12-08 长程计划 §7 T6：旧装饰器 `applyRtaoChannel` 已退场，本组改喂
	//   `applyPlanned(d, "ao.rtao")` = `planRtao` + `applyFeaturePlan`（两枚 op：
	//   `replacePassIdentity` + `appendInput`）。形状断言逐条原样保留；「缺件返回 false」升级成
	//   带码的结构化拒绝（`missingAnchor` = 没有 state=ao 的 pass / `missingRole` = 没有
	//   gbuffer_normal），并各配一条「拒绝且整图形状不变」。
	// 【为什么值得单测】两条 AO 通道**互斥**，靠的就是这条编辑改掉的 pass 身份：执行器按
	// `pass.state` 去 registry 查固定全屏条目，state 不改 = 装配建了 `rtao` 条目而图上那条 pass
	// 还查 `ao` = Renderer 构造期 throw（或更坏：装配按 ssao 建条目、图侧却改了 state）。
	// 另一半风险：少一条 gbuffer_normal 的输入边 = 编译器不生成 ColorAttachmentOptimal →
	// ShaderReadOnly 的布局转换 ⟹ 症状只在真机 VVL 上出现（无设备单测抓不到）。第三半：
	// gbuffer_normal 也是**色**附件，而 taa / ao_apply / picking 三处装饰按「首个 sampleRead
	// 色附件」反查场景色 ⟹ 排到 inputs 首位会让下游把法线图当场景色（同 taa plan 那条纪律）。

	// 锚点常量与出口附件名同源：`kAoState` 是 plan 认角色的唯一依据（按 state 不按名字），
	// 而**出口附件名不随通道变**（`/readback` 名单、taa/ao_apply 装饰、tonemap/light 输入都按它
	// 静态绑定；同一时刻只有一条 AO 通道在跑，换名只增加间接层）。这条 CHECK 就是那个决定。
	CHECK(kAoState == kAoName);
	CHECK(kRtaoState != kAoName);

	auto build = [](bool withAoPass, bool withNormal) {
		RgGraphDesc d;
		d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("scene_hdr", "rgba16_sfloat")};
		if (withNormal)
			d.attachments.push_back(
				offscreenAtt(std::string{kGBufferNormalName}, "rg16_snorm"));
		d.attachments.push_back(offscreenAtt("ao"));  // r8_unorm = kAoFormat
		std::vector<RgPassAttachment> geomOut{colorOut("scene_hdr"), depthOut("depth")};
		if (withNormal)
			geomOut.push_back(colorOut(std::string{kGBufferNormalName}));
		d.passes = {RgPassDesc{.name = "geometry", .kind = RgPassKind::drawMesh,
			.state = "opaque", .drawSource = "opaque", .outputs = std::move(geomOut)}};
		if (withAoPass)
			d.passes.push_back(RgPassDesc{.name = "ao", .kind = RgPassKind::drawLight,
				.state = "ao", .outputs = {colorOut("ao")}, .inputs = {sampleIn("depth")}});
		d.passes.push_back(RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight,
			.state = "tonemap", .outputs = {colorOut("swapchain")},
			.inputs = {sampleIn("scene_hdr")}});
		return d;
	};
	auto totalInputs = [](const RgGraphDesc& d) {
		size_t n = 0;
		for (const auto& p : d.passes)
			n += p.inputs.size();
		return n;
	};

	// ── 阳性锚点：改身份 + 追加且追加在末尾 ──
	// 变异红线（M-A / M-B 落在 `planRtao` 的那条 `replacePassIdentity` op 上：newName 与 newState
	// 只填一个，就是这里点名的那两种分裂体；M-C 落在紧随其后的 `appendInput` op 上）：
	//   M-A 只发 newName（`newState` 留空）→ ① 的 state 断言红（执行器按 state 查条目，
	//       少这条 = rtao 条目永远查不到 = 本刀「它真的靠 state 选路」的机器证据）；
	//   M-B 只发 newState（`newName` 留空）→ ① 的 name 断言红（pass 名与 state 分裂，按 name 认
	//       pass 的 findUsage / selfCheck / 动态插拔读错对象）；
	//   M-C 删掉那条 `appendInput` → ③ 红；把它改成插到 inputs 首位 → ③ 的 back() 红
	//       （真机表现 = 下游装饰锚错场景色，画面花）。
	RgGraphDesc d = build(/*withAoPass=*/true, /*withNormal=*/true);
	const size_t inputsBefore = totalInputs(d);
	REQUIRE_FALSE(applyPlanned(d, "ao.rtao").refused());
	CHECK(totalInputs(d) == inputsBefore + 1);
	// ① 身份：state 与 name **都**变成 "rtao"，且图上不再有 state=="ao" 的 pass
	const auto rtao = std::ranges::find(d.passes, std::string{kRtaoState}, &RgPassDesc::state);
	REQUIRE(rtao != d.passes.end());
	CHECK(rtao->name == std::string{kRtaoState});          // M-B 红点
	CHECK(std::ranges::find(d.passes, std::string{kAoState}, &RgPassDesc::state)
		== d.passes.end());                                // M-A 红点
	// ② 出口附件名**仍**是 kAoName（不改名 = 本刀的设计决定，改了就断 /readback 与消费者链）
	REQUIRE(rtao->outputs.size() == 1);
	CHECK(rtao->outputs[0].attachment == std::string{kAoName});
	// ③ 那条输入真的在，且是 sampleRead，且在**末尾**
	REQUIRE_FALSE(rtao->inputs.empty());
	CHECK(rtao->inputs.back().attachment == std::string{kGBufferNormalName});
	CHECK(rtao->inputs.back().usage == RgUsage::sampleRead);
	CHECK(std::ranges::count_if(rtao->inputs, [](const RgPassAttachment& a) {
		return a.attachment == std::string{kGBufferNormalName};
	}) == 1);
	// ④ 整图编译通过（阳性锚点：落图产物自洽，gbuffer_normal 的布局链推得出来）
	const auto g = compileRenderGraph(d);
	INFO(errOf(g));
	REQUIRE(g.has_value());
	// ⑤ 幂等：重复落图不拒绝、不产生第二条同附件输入、也不再改身份
	//（compile 拒「同 pass 引用同一附件两次」；而**第二次必须不拒绝**——落图成功后图上
	// 已经没有 state=="ao" 的 pass，若幂等判据排在锚点搜索之后就会拒，调用方把「已经接好」
	// 读成「图不支持」= 拒启动。旧函数的这条教训在 plan 侧 = `findPassIndexByState(kRtaoState)`
	// 早退（空计划））
	const size_t inputsAfter = totalInputs(d);
	REQUIRE_FALSE(applyPlanned(d, "ao.rtao").refused());
	CHECK(totalInputs(d) == inputsAfter);
	CHECK(std::ranges::count_if(rtao->inputs, [](const RgPassAttachment& a) {
		return a.attachment == std::string{kGBufferNormalName};
	}) == 1);

	// ── 反向用例 1：图里没有 ao pass（自定义图）→ 结构化拒绝且不动图 ──
	// 变异红线：删掉 planRtao 判据 ① 的早退 → 本段红（会对不存在的 pass 改身份/追加输入；
	// 最轻的形态是 `appendInput` 报 missingAnchor，而点名的是 "rtao" 这条**不存在**的 pass =
	// 一条离真因（这张图没有 AO 通道）很远的错误）。
	RgGraphDesc noAo = build(/*withAoPass=*/false, /*withNormal=*/true);
	const auto noAoShape = graphShape(noAo);
	const auto noAoRefusal = applyPlanned(noAo, "ao.rtao");
	CHECK(noAoRefusal.code == RgRefusalCode::missingAnchor);
	CHECK(noAoRefusal.feature == "ao.rtao");
	CHECK(noAoRefusal.anchor == "ao");
	CHECK(graphShape(noAo) == noAoShape);

	// ── 反向用例 2：图里没有 gbuffer_normal（非 deferred 图）→ 结构化拒绝且不动图、不改身份 ──
	// 变异红线：删掉判据 ② → 本段红（追加一条指向不存在附件的输入 = 报「引用不存在的附件」，
	// 那是一条离真因（这张图不是 deferred）很远的错误）。
	RgGraphDesc noNormal = build(/*withAoPass=*/true, /*withNormal=*/false);
	const auto noNormalShape = graphShape(noNormal);
	const auto noNormalRefusal = applyPlanned(noNormal, "ao.rtao");
	CHECK(noNormalRefusal.code == RgRefusalCode::missingRole);
	CHECK(noNormalRefusal.feature == "ao.rtao");
	CHECK(noNormalRefusal.anchor == "gbuffer_normal");
	CHECK(graphShape(noNormal) == noNormalShape);
	// 🔴 身份也不许改（判据不过 = 整条装饰**原子地**不生效；只改一半 = 图上出现一条
	//    state="rtao" 而没有任何条目、也没有 normal 输入边的 pass）
	CHECK(std::ranges::find(noNormal.passes, std::string{kAoState}, &RgPassDesc::state)
		!= noNormal.passes.end());
	CHECK(std::ranges::find(noNormal.passes, std::string{kRtaoState}, &RgPassDesc::state)
		== noNormal.passes.end());
}


// ── P2a（2026-11-18）：自研尾**分通道档**门 `rtgi.nrd_split_tail` 的图声明 ────────────────
// 第 1 步只多一张附件；第 2 步把 specular 那一路整条链接进来（九张附件 + 四条 pass）。
TEST_CASE("rtgi.nrd_split_tail 的门控：门开多两张附件（方差 + viewz），不插新 pass；"
	"两个反向半边各判一次") {
	// 债-204：spec 链整条摘掉后，分通道档只在自研尾内部多申报两张几何/方差附件，
	// 不再插入 spec temporal / 三轮 spec à-trous / wet filter / 四条 spec commit。
	// 这里判的是图声明这一层（just test 无设备能问的全部）：漏一张 = 那条消费边的写者/读者
	// 在图里悬空；多一张 = 出厂档逐位锚被多出来的 RT/barrier 破坏。
	const auto hasAttachment = [](const RgGraphDesc& d, std::string_view name) {
		return std::ranges::find(d.attachments, std::string{name}, &RgAttachmentDesc::name)
			!= d.attachments.end();
	};
	const auto attOf = [](const RgGraphDesc& d, std::string_view name) -> const RgAttachmentDesc* {
		const auto it = std::ranges::find(d.attachments, std::string{name}, &RgAttachmentDesc::name);
		return it == d.attachments.end() ? nullptr : &*it;
	};
	const auto hasOutput = [](const RgPassDesc& p, std::string_view name) {
		return std::ranges::find(p.outputs, std::string{name}, &RgPassAttachment::attachment)
			!= p.outputs.end();
	};
	const auto hasInput = [](const RgPassDesc& p, std::string_view name) {
		return std::ranges::find(p.inputs, std::string{name}, &RgPassAttachment::attachment)
			!= p.inputs.end();
	};

	// ── 档 A：分通道档关（自研尾出厂态）──
	auto off = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(off, /*skyNee=*/false, /*restir=*/true, /*spatial=*/false,
		/*nrdShape=*/true, /*nrdSplitTail=*/false));
	REQUIRE_FALSE(applyPlanned(off, "velocity").refused());
	CHECK_FALSE(hasAttachment(off, kRtgiFixedVarianceName));
	CHECK_FALSE(hasAttachment(off, kRtgiNrdViewZName));
	const auto& resolveOff = off.passes[passIndexOf(off, kRestirResolvePassName)];
	CHECK(resolveOff.outputs.size() == 3);   // fixed / fixed2 / hitdist
	CHECK(hasOutput(resolveOff, kRtgiHitDistName));
	CHECK_FALSE(hasOutput(resolveOff, kRtgiFixedVarianceName));

	// ── 档 B：门开（restir + nrd_shape + split_tail）──
	auto on = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(on, /*skyNee=*/false, /*restir=*/true, /*spatial=*/false,
		/*nrdShape=*/true, /*nrdSplitTail=*/true));
	REQUIRE_FALSE(applyPlanned(on, "velocity").refused());
	REQUIRE(hasAttachment(on, kRtgiFixedVarianceName));
	REQUIRE(hasAttachment(on, kRtgiNrdViewZName));
	// 差集恰好两张，且按名逐个点名（只数条数抓不到"多对一张少对一张"）。
	static constexpr std::array<std::string_view, 2> kExpectedExtra{{
		kRtgiFixedVarianceName, kRtgiNrdViewZName}};
	int extra = 0;
	for (const auto& a : on.attachments) {
		if (hasAttachment(off, a.name))
			continue;
		++extra;
		CHECK_MESSAGE(std::ranges::find(kExpectedExtra, std::string_view{a.name})
			!= kExpectedExtra.end(), "分通道档多出一张不在名单里的附件：" << a.name);
	}
	CHECK_MESSAGE(extra == 2, "分通道档多出的附件条数不是 2：" << extra);
	for (const auto name : kExpectedExtra)
		CHECK_MESSAGE(hasAttachment(on, name), "分通道档少了那张应有的附件：" << name);
	for (const auto& a : off.attachments)
		CHECK_MESSAGE(hasAttachment(on, a.name), "门开档少了一张门关有的附件：" << a.name);
	// 门关档不许有任何 `_spec` 附件（出厂逐位锚的前提）。
	int specOffGate = 0;
	for (const auto& a : off.attachments)
		specOffGate += a.name.find("_spec") != std::string::npos ? 1 : 0;
	CHECK_MESSAGE(specOffGate == 0, "门关档出现了 `_spec` 附件：" << specOffGate);

	// 规格三件套（方差那张）：moment 档 + 半分辨率 + storage + 不 history。
	const auto* moments = attOf(on, kRtgiFixedVarianceName);
	REQUIRE(moments != nullptr);
	CHECK(moments->format == std::string{kRtgiMomentFormat});
	CHECK(moments->extentScale == kRtgiSignalScale);
	CHECK(moments->storageImage);
	CHECK_FALSE(moments->history);
	// viewz 那张：signal 档 + 半分辨率 + storage + 不 history。
	const auto* viewZRow = attOf(on, kRtgiNrdViewZName);
	REQUIRE(viewZRow != nullptr);
	CHECK(viewZRow->format == std::string{kRtgiSignalFormat});
	CHECK(viewZRow->extentScale == kRtgiSignalScale);
	CHECK(viewZRow->storageImage);
	CHECK_FALSE(viewZRow->history);

	// resolve 的第四条（方差）输出边挂在末位、storageImageWrite；门关档没有。
	const auto& resolveOn = on.passes[passIndexOf(on, kRestirResolvePassName)];
	CHECK(resolveOn.outputs.size() == 4);
	CHECK(resolveOn.outputs[3].attachment == std::string{kRtgiFixedVarianceName});
	CHECK(resolveOn.outputs[3].usage == RgUsage::storageImageWrite);
	CHECK_FALSE(hasOutput(resolveOff, kRtgiFixedVarianceName));

	// temporal 的矩源读方差图 + 多一条 viewz 读边；门关档两条都没有。
	const auto& temporalOn = on.passes[passIndexOf(on, kRtgiNrdTemporalPassName)];
	const auto& temporalOff = off.passes[passIndexOf(off, kRtgiNrdTemporalPassName)];
	CHECK(hasInput(temporalOn, kRtgiFixedVarianceName));
	CHECK_FALSE(hasInput(temporalOn, kRtgiFixed2Name));
	CHECK(hasInput(temporalOn, kRtgiNrdViewZName));
	CHECK_FALSE(hasInput(temporalOff, kRtgiNrdViewZName));
	CHECK_FALSE(hasAttachment(off, kRtgiNrdViewZName));

	// pack 门开 = 多写一张 viewz + 多读一张历史；门关那两条不许在。
	const auto& packOn = on.passes[passIndexOf(on, kRtgiNrdPackPassName)];
	const auto& packOff = off.passes[passIndexOf(off, kRtgiNrdPackPassName)];
	CHECK(packOn.outputs.size() == packOff.outputs.size() + 1);
	CHECK(packOn.inputs.size() == packOff.inputs.size() + 1);
	CHECK(hasOutput(packOn, kRtgiNrdViewZName));
	CHECK_FALSE(hasOutput(packOff, kRtgiNrdViewZName));
	CHECK(hasInput(packOn, kRtgiNrdHistName));
	CHECK_FALSE(hasInput(packOff, kRtgiNrdHistName));

	// 不再有 spec pass / spec commit：两档的 pass 条数相同。
	CHECK(on.passes.size() == off.passes.size());
	for (const auto name : {std::string_view{"rtgi_nrd_temporal_spec"},
			std::string_view{"rtgi_atrous0_spec"}, std::string_view{"rtgi_atrous1_spec"},
			std::string_view{"rtgi_atrous2_spec"}, std::string_view{"rtgi_wet_spec_filter"},
			std::string_view{"rtgi_nrd_commit_spec"}}) {
		CHECK_MESSAGE(passIndexOf(on, name) == on.passes.size(), "门开档仍有 spec pass：" << name);
	}
	// unpack 不再有 spec 输入边：门开 = 1 基输入 + 2 材质；门关 = 1（只读 diffuse）。
	const auto& unpackOn = on.passes[passIndexOf(on, kRtgiNrdUnpackPassName)];
	const auto& unpackOff = off.passes[passIndexOf(off, kRtgiNrdUnpackPassName)];
	CHECK(unpackOn.inputs.size() == 3);
	CHECK(unpackOff.inputs.size() == 1);
	CHECK_FALSE(hasInput(unpackOn, kRtgiFixed2Name));
	expectCompileOk(on);

	// ── 反向半边 ①：`nrd_shape` 关而 split_tail 开 ⟹ 附件与边都不在 ──
	auto noShape = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(noShape, /*skyNee=*/false, /*restir=*/true, /*spatial=*/false,
		/*nrdShape=*/false, /*nrdSplitTail=*/true));
	CHECK_FALSE(hasAttachment(noShape, kRtgiFixedVarianceName));
	CHECK_FALSE(hasOutput(noShape.passes[passIndexOf(noShape, kRestirResolvePassName)],
		kRtgiFixedVarianceName));
	expectCompileOk(noShape);

	// ── 反向半边 ②：对照臂（`restir` 关）⟹ 连 resolve 这条 pass 都不在 ──
	auto legacy = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiTracePass(legacy, /*skyNee=*/false, /*restir=*/false, /*spatial=*/false,
		/*nrdShape=*/false, /*nrdSplitTail=*/true));
	CHECK(passIndexOf(legacy, kRestirResolvePassName) == legacy.passes.size());
	CHECK_FALSE(hasAttachment(legacy, kRtgiFixedVarianceName));
	expectCompileOk(legacy);
}

TEST_CASE("rtgi.di 的图声明：门开插 initial→temporal→spatial→final（15 image 附件 + 灯 buffer）+ 四条历史提交") {
	const auto attachOf = [](const RgGraphDesc& d, std::string_view name) {
		return std::ranges::find(d.attachments, std::string{name}, &RgAttachmentDesc::name);
	};
	constexpr std::array<std::string_view, 15> kAllDiAttachments{kRtgiDiRes0Name,
		kRtgiDiRes1Name, kRtgiDiTmpRes0Name, kRtgiDiTmpRes1Name, kRtgiDiSpatialRes0Name,
		kRtgiDiSpatialRes1Name, kRtgiDiShadeRes0Name, kRtgiDiShadeRes1Name, kRtgiDiSurf0Name,
		kRtgiDiSurf1Name, kRtgiDiHistRes0Name, kRtgiDiHistRes1Name, kRtgiDiSurfHist0Name,
		kRtgiDiSurfHist1Name, kRtgiDiOutName};

	// 门关 = plan 根本不 adopt（main_graph 的 adoptRtgiDiOrThrow 判门）⟹ 15 张附件 / 四条 pass /
	// 四条 commit **全都不在**（结构性逐位不变）。
	auto off = deferredRenderGraphDesc();
	for (const auto name : {kRtgiDiInitialPassName, kRtgiDiTemporalPassName,
	         kRtgiDiSpatialPassName, kRtgiDiFinalPassName})
		CHECK(passIndexOf(off, name) == off.passes.size());
	for (const auto name : kAllDiAttachments)
		CHECK(attachOf(off, name) == off.attachments.end());
	// P3a2a：门关时 scene_tlas 也不在（它由装饰器申报，不是 base 图的一部分）。
	CHECK(attachOf(off, kSceneTlasResourceName) == off.attachments.end());
	// P3a2c1：灯 buffer 同理（只有 DI 形状源申报它）。
	CHECK(attachOf(off, kDiLightBufferResourceName) == off.attachments.end());
	for (const auto& c : kRtgiDiCommits)
		CHECK(passIndexOf(off, c.passName) == off.passes.size());

	// 门开：15 张附件 + 四条 pass（initial → temporal → spatial → final → light）+ 四条 commit 在图末。
	auto on = deferredRenderGraphDesc();
	const size_t lightIdx = passIndexOf(on, "light");
	REQUIRE(lightIdx != on.passes.size());
	REQUIRE(decorateRtgiDiPass(on));
	// P3a2a：scene_tlas 由 DI 形状源幂等申报（本图没先跑 trace 形状源，所以是 DI 落的）。
	const auto tlasAtt = attachOf(on, kSceneTlasResourceName);
	REQUIRE(tlasAtt != on.attachments.end());
	CHECK(tlasAtt->kind == RgAttachmentKind::accelerationStructure);
	CHECK(tlasAtt->format == "inherit");
	CHECK(tlasAtt->resident);  // P3a2c1：图外生产、图内只读
	// P3a2c1：DI 灯 buffer = buffer 档 + resident（资源 owner = Resources，图只声明/校验）。
	const auto lightBufAtt = attachOf(on, kDiLightBufferResourceName);
	REQUIRE(lightBufAtt != on.attachments.end());
	CHECK(lightBufAtt->kind == RgAttachmentKind::buffer);
	CHECK(lightBufAtt->resident);
	CHECK(lightBufAtt->format == "inherit");
	CHECK_FALSE(lightBufAtt->history);
	CHECK_FALSE(lightBufAtt->storageImage);
	// 灯 buffer 的读边是 storageRead（不是 sampleRead）⟹ 它永远不能成为 `sampledColorName`
	// 的答案（那个答案驱动 highlight / taa / velocity 的锚点搜索；判错 = 插入点静默挪位）。
	// 这条不是同义反复：它同时钉住 isColorAttachment 的 buffer 分支与 usage 过滤两处。
	for (const auto& pass : on.passes)
		CHECK(sampledColorName(on, pass)
			!= std::optional<std::string>{std::string{kDiLightBufferResourceName}});
	const size_t initialIdx = passIndexOf(on, kRtgiDiInitialPassName);
	const size_t temporalIdx = passIndexOf(on, kRtgiDiTemporalPassName);
	const size_t spatialIdx = passIndexOf(on, kRtgiDiSpatialPassName);
	const size_t finalIdx = passIndexOf(on, kRtgiDiFinalPassName);
	REQUIRE(initialIdx != on.passes.size());
	REQUIRE(temporalIdx != on.passes.size());
	REQUIRE(spatialIdx != on.passes.size());
	REQUIRE(finalIdx != on.passes.size());
	CHECK(initialIdx < temporalIdx);
	CHECK(temporalIdx < spatialIdx);
	CHECK(spatialIdx < finalIdx);
	CHECK(finalIdx < passIndexOf(on, "light"));
	// 附件规格：
	//  · reservoir（initial / tmp / spatial / hist）= moment 档（RGBA32F）；out / surf = signal 档；
	//  · current = storage 写、无历史；hist = history=true 且 **无 storage**（写者是 commit blit）；
	//  · 全部 full-res（extentScale 0）。
	// 十张 reservoir = **rgba32_uint**（位型经帧末 blit 提交必须逐位保持；float 图不承诺）。
	// 🔴 这条断言是"别改回 float 而所有测试照绿"的唯一机器判据。
	for (const auto name : {kRtgiDiRes0Name, kRtgiDiRes1Name, kRtgiDiTmpRes0Name,
	         kRtgiDiTmpRes1Name, kRtgiDiSpatialRes0Name, kRtgiDiSpatialRes1Name,
	         kRtgiDiShadeRes0Name, kRtgiDiShadeRes1Name, kRtgiDiHistRes0Name,
	         kRtgiDiHistRes1Name}) {
		const auto att = attachOf(on, name);
		REQUIRE(att != on.attachments.end());
		CHECK(att->format == std::string{kRtgiDiReservoirFormat});
		CHECK(att->extentScale == 0.0f);
		std::printf("DI reservoir 附件 %s 格式 = %s\n", std::string{name}.c_str(),
			att->format.c_str());
	}
	for (const auto name : {kRtgiDiSurf0Name, kRtgiDiSurf1Name, kRtgiDiSurfHist0Name,
	         kRtgiDiSurfHist1Name, kRtgiDiOutName}) {
		const auto att = attachOf(on, name);
		REQUIRE(att != on.attachments.end());
		CHECK(att->format == std::string{kRtgiSignalFormat});
		CHECK(att->extentScale == 0.0f);
	}
	for (const auto name : {kRtgiDiRes0Name, kRtgiDiRes1Name, kRtgiDiTmpRes0Name,
	         kRtgiDiTmpRes1Name, kRtgiDiSpatialRes0Name, kRtgiDiSpatialRes1Name,
	         kRtgiDiShadeRes0Name, kRtgiDiShadeRes1Name, kRtgiDiSurf0Name, kRtgiDiSurf1Name,
	         kRtgiDiOutName}) {
		const auto att = attachOf(on, name);
		CHECK(att->storageImage == true);
		CHECK(att->history == false);
	}
	for (const auto name : {kRtgiDiHistRes0Name, kRtgiDiHistRes1Name, kRtgiDiSurfHist0Name,
	         kRtgiDiSurfHist1Name}) {
		const auto att = attachOf(on, name);
		CHECK(att->storageImage == false);
		CHECK(att->history == true);
	}
	// initial：输出 4 张（res0/1 + surf0/1），输入 4 条 G-buffer + scene_tlas/asRead（P3a2a）；
	// **不写** tmp/spatial/out。
	const auto& init = on.passes[initialIdx];
	CHECK(init.kind == RgPassKind::compute);
	CHECK(init.state == std::string{kRtgiDiInitialPassName});
	CHECK(init.compute.sizeFrom == std::string{kRtgiDiRes0Name});
	REQUIRE(init.outputs.size() == 4);
	CHECK(init.outputs[0].attachment == std::string{kRtgiDiRes0Name});
	CHECK(init.outputs[1].attachment == std::string{kRtgiDiRes1Name});
	CHECK(init.outputs[2].attachment == std::string{kRtgiDiSurf0Name});
	CHECK(init.outputs[3].attachment == std::string{kRtgiDiSurf1Name});
	for (const auto& o : init.outputs)
		CHECK(o.usage == RgUsage::storageImageWrite);
	REQUIRE(init.inputs.size() == 6);
	for (size_t i = 0; i < 4; ++i)
		CHECK(init.inputs[i].usage == RgUsage::sampleRead);
	// P3a2c1：灯 buffer 的 storageRead 追加在 G-buffer 之后、AS 读边之前。
	CHECK(init.inputs[4].attachment == std::string{kDiLightBufferResourceName});
	CHECK(init.inputs[4].usage == RgUsage::storageRead);
	CHECK(init.inputs.back().attachment == std::string{kSceneTlasResourceName});
	CHECK(init.inputs.back().usage == RgUsage::asRead);
	// temporal：输出 2 张 tmp；输入 = 本帧 reservoir ×2 + 上一帧 reservoir ×2 + G-buffer ×4
	// + 上一帧表面历史 ×2。
	const auto& temp = on.passes[temporalIdx];
	CHECK(temp.kind == RgPassKind::compute);
	CHECK(temp.state == std::string{kRtgiDiTemporalPassName});
	CHECK(temp.compute.sizeFrom == std::string{kRtgiDiTmpRes0Name});
	REQUIRE(temp.outputs.size() == 2);
	CHECK(temp.outputs[0].attachment == std::string{kRtgiDiTmpRes0Name});
	CHECK(temp.outputs[1].attachment == std::string{kRtgiDiTmpRes1Name});
	for (const auto& o : temp.outputs)
		CHECK(o.usage == RgUsage::storageImageWrite);
	REQUIRE(temp.inputs.size() == 11);
	for (size_t i = 0; i + 1 < temp.inputs.size(); ++i)
		CHECK(temp.inputs[i].usage == RgUsage::sampleRead);
	// P3a2c1：temporal 也读灯 buffer（binding 8）；它没有 AS 读边（上一轮 ring 是 P3a2c2）。
	CHECK(temp.inputs.back().attachment == std::string{kDiLightBufferResourceName});
	CHECK(temp.inputs.back().usage == RgUsage::storageRead);
	for (const auto name : {kRtgiDiRes0Name, kRtgiDiRes1Name, kRtgiDiHistRes0Name,
	         kRtgiDiHistRes1Name, kRtgiDiSurfHist0Name, kRtgiDiSurfHist1Name})
		CHECK(inputIndexOf(temp, std::string{name}) != static_cast<size_t>(-1));
	// 反向：temporal 不读 tmp（它是自己的输出）、不读 spatial/out。
	CHECK(inputIndexOf(temp, std::string{kRtgiDiTmpRes0Name}) == static_cast<size_t>(-1));
	CHECK(inputIndexOf(temp, std::string{kRtgiDiSpatialRes0Name}) == static_cast<size_t>(-1));
	CHECK(inputIndexOf(temp, std::string{kRtgiDiOutName}) == static_cast<size_t>(-1));
	// P3a2a 的反向半边：temporal 追的是 previous ring（g_prevTlas0/1），本刀**不**给它接
	// scene_tlas；下一刀 P3a2b 才接。
	CHECK(inputIndexOf(temp, std::string{kSceneTlasResourceName}) == static_cast<size_t>(-1));
	// spatial：输出 2 张 spatial；输入 = temporal 的 tmp ×2 + 4 条 G-buffer（邻居表面/材质）。
	const auto& spat = on.passes[spatialIdx];
	CHECK(spat.kind == RgPassKind::compute);
	CHECK(spat.state == std::string{kRtgiDiSpatialPassName});
	CHECK(spat.compute.sizeFrom == std::string{kRtgiDiSpatialRes0Name});
	REQUIRE(spat.outputs.size() == 2);
	CHECK(spat.outputs[0].attachment == std::string{kRtgiDiSpatialRes0Name});
	CHECK(spat.outputs[1].attachment == std::string{kRtgiDiSpatialRes1Name});
	for (const auto& o : spat.outputs)
		CHECK(o.usage == RgUsage::storageImageWrite);
	REQUIRE(spat.inputs.size() == 8);
	for (size_t i = 0; i + 2 < spat.inputs.size(); ++i)
		CHECK(spat.inputs[i].usage == RgUsage::sampleRead);
	CHECK(spat.inputs[spat.inputs.size() - 2].attachment
		== std::string{kDiLightBufferResourceName});
	CHECK(spat.inputs[spat.inputs.size() - 2].usage == RgUsage::storageRead);
	CHECK(spat.inputs.back().attachment == std::string{kSceneTlasResourceName});
	CHECK(spat.inputs.back().usage == RgUsage::asRead);
	for (const auto name : {kRtgiDiTmpRes0Name, kRtgiDiTmpRes1Name, kDepthName,
	         kGBufferNormalName, kGBufferAlbedoName, kGBufferMetalRoughName})
		CHECK(inputIndexOf(spat, std::string{name}) != static_cast<size_t>(-1));
	// 反向：spatial 不读 out / hist / shade（历史只进 temporal；shade 只由 final 写）。
	for (const auto name : {kRtgiDiOutName, kRtgiDiHistRes0Name, kRtgiDiSurfHist0Name,
	         kRtgiDiShadeRes0Name})
		CHECK(inputIndexOf(spat, std::string{name}) == static_cast<size_t>(-1));
	// final：读 **spatial** ×2 + 4 条 G-buffer；输出 out + **写回的 shade 两张**；不读 tmp。
	const auto& fin = on.passes[finalIdx];
	CHECK(fin.kind == RgPassKind::compute);
	CHECK(fin.state == std::string{kRtgiDiFinalPassName});
	CHECK(fin.compute.sizeFrom == std::string{kRtgiDiOutName});
	REQUIRE(fin.outputs.size() == 3);
	CHECK(fin.outputs[0].attachment == std::string{kRtgiDiOutName});
	CHECK(fin.outputs[1].attachment == std::string{kRtgiDiShadeRes0Name});
	CHECK(fin.outputs[2].attachment == std::string{kRtgiDiShadeRes1Name});
	for (const auto& o : fin.outputs)
		CHECK(o.usage == RgUsage::storageImageWrite);
	REQUIRE(fin.inputs.size() == 8);
	for (size_t i = 0; i + 2 < fin.inputs.size(); ++i)
		CHECK(fin.inputs[i].usage == RgUsage::sampleRead);
	CHECK(fin.inputs[fin.inputs.size() - 2].attachment
		== std::string{kDiLightBufferResourceName});
	CHECK(fin.inputs[fin.inputs.size() - 2].usage == RgUsage::storageRead);
	CHECK(fin.inputs.back().attachment == std::string{kSceneTlasResourceName});
	CHECK(fin.inputs.back().usage == RgUsage::asRead);
	CHECK(inputIndexOf(fin, std::string{kRtgiDiSpatialRes0Name}) != static_cast<size_t>(-1));
	CHECK(inputIndexOf(fin, std::string{kRtgiDiSpatialRes1Name}) != static_cast<size_t>(-1));
	for (const auto name : {kRtgiDiRes0Name, kRtgiDiRes1Name, kRtgiDiTmpRes0Name,
	         kRtgiDiTmpRes1Name})
		CHECK(inputIndexOf(fin, std::string{name}) == static_cast<size_t>(-1));
	// 四条历史提交：reservoir 源 = **final 写回的 shade**（本帧最终，含 final visibility 更新）、
	// 表面源 = 本帧表面。
	// 🔴 提交 spatial 会让 final 的 `StoreVisibility`（age/spatialDistance 归零）永远丢不掉
	//    ⟹ visibility reuse 恒不触发；提交 tmp/initial 则丢 spatial 或时域的贡献。三者都不报错。
	for (const auto& c : kRtgiDiCommits) {
		const size_t ci = passIndexOf(on, c.passName);
		REQUIRE(ci != on.passes.size());
		const auto& blit = on.passes[ci];
		CHECK(blit.kind == RgPassKind::blit);
		REQUIRE(blit.inputs.size() == 1);
		REQUIRE(blit.outputs.size() == 1);
		CHECK(blit.inputs[0].attachment == std::string{c.source});
		CHECK(blit.inputs[0].usage == RgUsage::transferRead);
		CHECK(blit.outputs[0].attachment == std::string{c.destination});
		CHECK(blit.outputs[0].usage == RgUsage::transferWrite);
		CHECK(ci > finalIdx);  // 图末：本帧所有读先于提交
	}
	CHECK(std::ranges::find(kRtgiDiCommits, kRtgiDiShadeRes0Name, &RgHistoryCommit::source)
		!= kRtgiDiCommits.end());  // 源必须是 final 写回的 shade
	for (const auto forbidden : {kRtgiDiRes0Name, kRtgiDiTmpRes0Name, kRtgiDiSpatialRes0Name})
		CHECK(std::ranges::find(kRtgiDiCommits, forbidden, &RgHistoryCommit::source)
			== kRtgiDiCommits.end());
	// ── 消费者边（2026-11-21）：deferred light pass 末尾追加 `rtgi_di_out` 的 sampleRead ──
	// 变异红线：删掉这条 push_back → 本断言红；同时 `expectCompileOk` 会因为
	// final 写（eGeneral）→ light 采（SRO）没有布局依赖而失败（真机上就是采样未转换布局）。
	// 它也是「DI 有消费者」这句话在图侧的唯一机器证据——只检查附件存在证明不了有人读。
	const size_t diLightIdx = passIndexOf(on, "light");
	REQUIRE(diLightIdx != on.passes.size());
	REQUIRE(!on.passes[diLightIdx].inputs.empty());
	CHECK(on.passes[diLightIdx].inputs.back().attachment == std::string{kRtgiDiOutName});
	CHECK(on.passes[diLightIdx].inputs.back().usage == RgUsage::sampleRead);
	expectCompileOk(on);

	// ── 编译产物：灯 buffer = resident buffer ⟹ 不进 barrier / beginRendering、aspect 空 ──
	// 阳性锚点：同图里 image 附件必须照常产 barrier，否则下面的"零 barrier"恒真。
	const auto diCompiled = compileRenderGraph(on);
	REQUIRE(diCompiled.has_value());
	const auto lightBufIt = std::ranges::find(diCompiled->attachments,
		std::string{kDiLightBufferResourceName}, &RgCompiledAttachment::name);
	REQUIRE(lightBufIt != diCompiled->attachments.end());
	const auto lightBufSlot
		= static_cast<RgAttachmentSlot>(lightBufIt - diCompiled->attachments.begin());
	CHECK(lightBufIt->resident);                         // resident 透传
	CHECK(lightBufIt->aspect == vk::ImageAspectFlags{});  // 非 image，无 aspect
	uint32_t diTotalBarriers = 0;
	for (const auto& p : diCompiled->passes) {
		diTotalBarriers += static_cast<uint32_t>(p.barriers.size());
		for (const auto& b : p.barriers)
			CHECK_MESSAGE(b.attachment != lightBufSlot,
				"灯 buffer 出现在 barrier 计划里（pass=" << p.name << "）");
		for (const auto& c : p.colors)
			CHECK(c.slot != lightBufSlot);
		const bool depthIsBuf = p.depth.has_value() && p.depth->slot == lightBufSlot;
		const bool blitIsBuf = p.blitTarget.has_value() && *p.blitTarget == lightBufSlot;
		CHECK_FALSE(depthIsBuf);
		CHECK_FALSE(blitIsBuf);
	}
	CHECK_MESSAGE(diTotalBarriers >= 1, "image 附件必须照常产 barrier，否则上面的断言空真");

	// 幂等：desc 已带灯 buffer 声明时装饰器不再追加（重放 / 两枚形状源先后跑的形态）。
	auto predeclared = deferredRenderGraphDesc();
	predeclared.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kDiLightBufferResourceName},
		.kind = RgAttachmentKind::buffer, .resident = true});
	REQUIRE(decorateRtgiDiPass(predeclared));
	CHECK(std::ranges::count_if(predeclared.attachments, [](const RgAttachmentDesc& a) {
		return a.name == std::string{kDiLightBufferResourceName};
	}) == 1);

	// 跳过条件 1：图里没有 state=light 的 drawLight pass → 返回 false、不改图。
	auto noLight = deferredRenderGraphDesc();
	const size_t li = passIndexOf(noLight, "light");
	REQUIRE(li != noLight.passes.size());
	noLight.passes.erase(noLight.passes.begin() + static_cast<long>(li));
	const size_t passesBefore = noLight.passes.size();
	CHECK_FALSE(decorateRtgiDiPass(noLight));
	CHECK(noLight.passes.size() == passesBefore);

	// 跳过条件 2：G-buffer 契约表不齐 → 返回 false、不改图。
	auto noGb = deferredRenderGraphDesc();
	const auto gbIt = attachOf(noGb, kGBufferAlbedoName);
	REQUIRE(gbIt != noGb.attachments.end());
	noGb.attachments.erase(gbIt);
	const size_t passesBefore2 = noGb.passes.size();
	const size_t attsBefore2 = noGb.attachments.size();
	CHECK_FALSE(decorateRtgiDiPass(noGb));
	CHECK(noGb.passes.size() == passesBefore2);
	CHECK(noGb.attachments.size() == attsBefore2);
}

TEST_CASE("P3a2c2：previous TLAS ring 的图声明按档申报且幂等") {
	const auto attachCount = [](const RgGraphDesc& d, std::string_view name) {
		return std::ranges::count_if(d.attachments,
			[&](const RgAttachmentDesc& a) { return a.name == name; });
	};
	const auto inputCount = [](const RgGraphDesc& d, std::string_view passName,
		std::string_view attName) {
		const auto& p = d.passes[passIndexOf(d, passName)];
		return std::ranges::count_if(p.inputs, [&](const RgPassAttachment& in) {
			return in.attachment == attName;
		});
	};

	// 默认档（dynamic_tlas 关 = previous ring 不分配）：不申报 prev 附件，也不挂 temporal 读边。
	auto staticDesc = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiDiPass(staticDesc));
	CHECK(attachCount(staticDesc, kSceneTlasPrevResourceName) == 0);
	CHECK(inputCount(staticDesc, kRtgiDiTemporalPassName, kSceneTlasPrevResourceName) == 0);

	// dynamic_tlas 档：resident AS 附件 + temporal 恰一条 asRead。
	auto ringDesc = deferredRenderGraphDesc();
	REQUIRE(decorateRtgiDiPass(ringDesc, /*previousTlas=*/true));
	CHECK(attachCount(ringDesc, kSceneTlasPrevResourceName) == 1);
	const auto att = std::ranges::find(ringDesc.attachments,
		std::string{kSceneTlasPrevResourceName}, &RgAttachmentDesc::name);
	REQUIRE(att != ringDesc.attachments.end());
	CHECK(att->kind == RgAttachmentKind::accelerationStructure);
	CHECK(att->resident);  // 图外生产（refit 的 copy 写）、图内只读
	CHECK(att->format == "inherit");
	const auto& temporal = ringDesc.passes[passIndexOf(ringDesc, kRtgiDiTemporalPassName)];
	CHECK(std::ranges::count_if(temporal.inputs, [](const RgPassAttachment& in) {
		return in.attachment == std::string{kSceneTlasPrevResourceName}
			&& in.usage == RgUsage::asRead;
	}) == 1);
	// 反向：temporal 读的是 prev ring，不是主 TLAS（那三枚读者是 initial/spatial/final）。
	CHECK(inputCount(ringDesc, kRtgiDiTemporalPassName, kSceneTlasResourceName) == 0);
	expectCompileOk(ringDesc);

	// 幂等：prev 附件已在 desc 里时不再追加（整条 DI 形状本身不可重入——15 张 image 会重名，
	// 那是既有语义；这里只钉 prev 这一枚的重复检查）。
	auto predeclared = deferredRenderGraphDesc();
	predeclared.attachments.push_back(RgAttachmentDesc{
		.name = std::string{kSceneTlasPrevResourceName},
		.kind = RgAttachmentKind::accelerationStructure, .resident = true});
	REQUIRE(decorateRtgiDiPass(predeclared, /*previousTlas=*/true));
	CHECK(attachCount(predeclared, kSceneTlasPrevResourceName) == 1);
	CHECK(inputCount(predeclared, kRtgiDiTemporalPassName, kSceneTlasPrevResourceName) == 1);
	expectCompileOk(predeclared);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 N：S2c 图外消费者边界布局（债-213）
//
// 被测 = compileRenderGraph(desc, externalConsumers)：图外消费者只声明"读哪个附件、要什么
// 布局"，图在锚点 pass 前补图像布局转换。没有声明 = 没有这条需求；缺锚点/附件 = 编译期拒。
// ═══════════════════════════════════════════════════════════════════════════

/** deferred 骨架的一个最小变体：depth 写后图内没有 depth 读（债-213 复现形态）。 */
RgGraphDesc externalConsumerGraph() {
	RgGraphDesc d;
	d.attachments = {swapchainAtt(), depthAtt(), offscreenAtt("scene_hdr", "rgba16_sfloat")};
	d.passes = {
		RgPassDesc{.name = "geometry", .kind = RgPassKind::drawMesh, .state = "opaque",
			.drawSource = "opaque", .outputs = {colorOut("scene_hdr"), depthOut("depth")}},
		RgPassDesc{.name = "light", .kind = RgPassKind::drawLight, .state = "light",
			.outputs = {colorOut("scene_hdr", RgLoadOp::load)}},
		RgPassDesc{.name = "transparent", .kind = RgPassKind::drawMesh, .state = "transparent",
			.drawSource = "transparent",
			.outputs = {colorOut("scene_hdr", RgLoadOp::load), depthOut("depth", RgLoadOp::load)}},
		RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
			.outputs = {colorOut("swapchain")}, .inputs = {sampleIn("scene_hdr")}},
	};
	return d;
}

/** 与 aa.fsr 同形的图外消费者声明。 */
RgExternalConsumer fsrConsumer() {
	return RgExternalConsumer{
		.name = "fsr_upscale",
		.anchorKind = RgPassKind::drawLight,
		.anchorState = "tonemap",
		.reads = {RgExternalRead{.attachment = "depth"}},
		.readAnchorColorInput = true,
	};
}

/** 编译产物里按名字找 pass；找不到即失败。 */
// 内部链接：同名 helper 在 test_render_graph_feature_compiler 里也有一份。MSVC ABI 的
// mangling 不编码模块归属，模块级 external 符号在 lld-link 下会撞 duplicate symbol。
static size_t compiledPassIndex(const CompiledRenderGraph& g, std::string_view name) {
	for (size_t i = 0; i < g.passes.size(); ++i)
		if (g.passes[i].name == name)
			return i;
	return g.passes.size();
}

TEST_CASE("S2c 阳性：depth 写后图内无 depth 读，consumer 使 tonemap 前有 depth→SRO barrier") {
	const auto g = compileRenderGraph(externalConsumerGraph(), std::vector<RgExternalConsumer>{fsrConsumer()});
	INFO(errOf(g));
	REQUIRE(g.has_value());
	const size_t toneIdx = compiledPassIndex(*g, "tonemap");
	REQUIRE(toneIdx < g->passes.size());
	const auto depthSlot = slotOf(*g, "depth");
	REQUIRE(depthSlot != kRgNoAttachment);

	const auto* depthBarrier = barrierFor(g->passes[toneIdx], depthSlot);
	REQUIRE(depthBarrier != nullptr);  // 阳性锚点：这条 barrier 就是债-213 的修复本体
	CHECK(depthBarrier->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
	CHECK(depthBarrier->dstStage ==
		(vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader));
	CHECK(depthBarrier->dstAccess == vk::AccessFlagBits2::eShaderRead);
	// 锚点色输入（scene_hdr）在同一 pass 也有一条 SRO barrier：证明锚点解析走的是"首个色输入"。
	const auto* colorBarrier = barrierFor(g->passes[toneIdx], slotOf(*g, "scene_hdr"));
	CHECK(colorBarrier != nullptr);
	CHECK(colorBarrier->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
}

TEST_CASE("S2c 反向：同一图不带 consumer → tonemap 前没有 depth SRO barrier") {
	const auto g = compileRenderGraph(externalConsumerGraph());
	REQUIRE(g.has_value());
	const size_t toneIdx = compiledPassIndex(*g, "tonemap");
	REQUIRE(toneIdx < g->passes.size());
	CHECK(barrierFor(g->passes[toneIdx], slotOf(*g, "depth")) == nullptr);
	// 阳性锚点：图本身合法且 tonemap 确有色输入 barrier —— 否则"没有 depth barrier"会恒真。
	CHECK(barrierFor(g->passes[toneIdx], slotOf(*g, "scene_hdr")) != nullptr);
}

TEST_CASE("S2c 幂等：锚点前已有 depth sampleRead → 不再新增 depth barrier") {
	auto d = externalConsumerGraph();
	const size_t toneIdx = passIndexOf(d, "tonemap");
	REQUIRE(toneIdx < d.passes.size());
	d.attachments.push_back(offscreenAtt("velocity", "rg16_sfloat"));
	d.passes.insert(d.passes.begin() + static_cast<long>(toneIdx),
		RgPassDesc{.name = "velocity", .kind = RgPassKind::drawLight, .state = "velocity",
			.outputs = {colorOut("velocity")}, .inputs = {sampleIn("depth")}});

	const auto g = compileRenderGraph(d, std::vector<RgExternalConsumer>{fsrConsumer()});
	INFO(errOf(g));
	REQUIRE(g.has_value());
	const auto depthSlot = slotOf(*g, "depth");
	const size_t velocityIdx = compiledPassIndex(*g, "velocity");
	const size_t newToneIdx = compiledPassIndex(*g, "tonemap");
	REQUIRE(velocityIdx < g->passes.size());
	REQUIRE(newToneIdx < g->passes.size());
	CHECK(barrierFor(g->passes[velocityIdx], depthSlot) != nullptr);  // 图内那条已在
	CHECK(barrierFor(g->passes[newToneIdx], depthSlot) == nullptr);   // 幂等：不重复发
}

TEST_CASE("S2c 拒绝：缺锚点 / 缺附件 / 锚点无色输入，消息点名 consumer + anchor/attachment") {
	{
		auto consumer = fsrConsumer();
		consumer.anchorState = "no_such_state";
		const auto g = compileRenderGraph(externalConsumerGraph(), std::vector<RgExternalConsumer>{consumer});
		REQUIRE_FALSE(g.has_value());
		CHECK(g.error().code == ErrorCode::RenderGraphInvalid);
		CHECK(g.error().message.find("fsr_upscale") != std::string::npos);
		CHECK(g.error().message.find("anchor") != std::string::npos);
	}
	{
		auto consumer = fsrConsumer();
		consumer.reads = {RgExternalRead{.attachment = "no_such_depth"}};
		const auto g = compileRenderGraph(externalConsumerGraph(), std::vector<RgExternalConsumer>{consumer});
		REQUIRE_FALSE(g.has_value());
		CHECK(g.error().code == ErrorCode::RenderGraphInvalid);
		CHECK(g.error().message.find("fsr_upscale") != std::string::npos);
		CHECK(g.error().message.find("no_such_depth") != std::string::npos);
	}
	{
		auto d = externalConsumerGraph();
		const size_t toneIdx = passIndexOf(d, "tonemap");
		REQUIRE(toneIdx < d.passes.size());
		d.passes[toneIdx].inputs.clear();  // anchor pass 没有 sampleRead 色输入
		const auto g = compileRenderGraph(d, std::vector<RgExternalConsumer>{fsrConsumer()});
		REQUIRE_FALSE(g.has_value());
		CHECK(g.error().code == ErrorCode::RenderGraphInvalid);
		CHECK(g.error().message.find("fsr_upscale") != std::string::npos);
		CHECK(g.error().message.find("color input") != std::string::npos);
	}
	{
		// plan-only 红线：图外消费者只能声明图像读，buffer 的 barrier 归归属模块。
		registerBufferAttachment("s2c_ext_buf", [] { return vk::DeviceSize{64}; });
		auto d = externalConsumerGraph();
		d.attachments.push_back(RgAttachmentDesc{.name = "s2c_ext_buf",
			.kind = RgAttachmentKind::buffer});
		auto consumer = fsrConsumer();
		consumer.reads = {RgExternalRead{.attachment = "s2c_ext_buf"}};
		consumer.readAnchorColorInput = false;
		const auto g = compileRenderGraph(d, std::vector<RgExternalConsumer>{consumer});
		REQUIRE_FALSE(g.has_value());
		CHECK(g.error().code == ErrorCode::RenderGraphInvalid);
		CHECK(g.error().message.find("fsr_upscale") != std::string::npos);
		CHECK(g.error().message.find("buffer") != std::string::npos);
	}
}

TEST_CASE("S2c store 完整性：外部读遇到前驱 DontCare 写 → 拒绝；改回 store → 通过且 depth barrier 仍在") {
	// 外部读没有自己的 thisPassUses，不会走 advanceCursors；这条用例钉的是
	// applyExternalReadRequests 必须复用图内读那条 checkPriorWriteStore 判据。
	auto d = externalConsumerGraph();
	const size_t transparentIdx = passIndexOf(d, "transparent");
	REQUIRE(transparentIdx < d.passes.size());
	bool foundDepthWrite = false;
	for (auto& out : d.passes[transparentIdx].outputs)
		if (out.attachment == "depth") {
			out.storeOp = RgStoreOp::dontCare;  // 锚点前最后一条 depth 写丢了内容
			foundDepthWrite = true;
		}
	REQUIRE(foundDepthWrite);

	{
		const auto g = compileRenderGraph(d, std::vector<RgExternalConsumer>{fsrConsumer()});
		REQUIRE_FALSE(g.has_value());
		CHECK(g.error().code == ErrorCode::RenderGraphInvalid);
		CHECK(g.error().message.find("DontCare") != std::string::npos);
		CHECK(g.error().message.find("depth") != std::string::npos);
		// 阳性锚点：同一张图不带 consumer 时仍编得过 —— 拒绝确实来自外部读的 store 判据。
		const auto without = compileRenderGraph(d);
		CHECK(without.has_value());
	}
	{
		for (auto& out : d.passes[transparentIdx].outputs)
			if (out.attachment == "depth")
				out.storeOp = RgStoreOp::store;
		const auto g = compileRenderGraph(d, std::vector<RgExternalConsumer>{fsrConsumer()});
		REQUIRE(g.has_value());
		const size_t toneIdx = compiledPassIndex(*g, "tonemap");
		REQUIRE(toneIdx < g->passes.size());
		const auto* barrier = barrierFor(g->passes[toneIdx], slotOf(*g, "depth"));
		REQUIRE(barrier != nullptr);
		CHECK(barrier->newLayout == vk::ImageLayout::eShaderReadOnlyOptimal);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 N2：P3b 图外内存屏障声明（RgExternalMemoryBarrier，长程计划 §P3）
//
// 被测 = compileRenderGraph(desc, externalConsumers, externalMemoryBarriers)：图外声明
// 「在某 pass 之前发这组全局内存屏障」，编译器把 plan 追加进该 pass 的
// `RgPassPlan::memoryBarriers`。锚点 `beforePass` 必须恰好命中一个 pass。
// ═══════════════════════════════════════════════════════════════════════════

/** 与 AS build→ray query 同形的内存屏障计划（值本身不是重点，测的是透传与锚点）。 */
RgMemoryBarrierPlan asBuildToRayQueryPlan() {
	return RgMemoryBarrierPlan{
		.srcStage = vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
		.srcAccess = vk::AccessFlagBits2::eAccelerationStructureWriteKHR,
		.dstStage = vk::PipelineStageFlagBits2::eComputeShader,
		.dstAccess = vk::AccessFlagBits2::eAccelerationStructureReadKHR,
		.reason = "test: AS build→ray query",
	};
}

TEST_CASE("P3b 外部内存屏障：锚点 pass 前恰好一条，四掩码与 reason 原样透传") {
	const auto g = compileRenderGraph(externalConsumerGraph(), {},
		std::vector<RgExternalMemoryBarrier>{
			{.beforePass = "light", .plan = asBuildToRayQueryPlan()}});
	INFO(errOf(g));
	REQUIRE(g.has_value());
	const size_t lightIdx = compiledPassIndex(*g, "light");
	REQUIRE(lightIdx < g->passes.size());
	REQUIRE(g->passes[lightIdx].memoryBarriers.size() == 1);
	const auto& plan = g->passes[lightIdx].memoryBarriers[0];
	CHECK(plan.srcStage == vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR);
	CHECK(plan.srcAccess == vk::AccessFlagBits2::eAccelerationStructureWriteKHR);
	CHECK(plan.dstStage == vk::PipelineStageFlagBits2::eComputeShader);
	CHECK(plan.dstAccess == vk::AccessFlagBits2::eAccelerationStructureReadKHR);
	CHECK(plan.reason == "test: AS build→ray query");
	// 只落在锚点 pass 上：其余 pass 一条都没有（插错 pass 的变异在这里红）。
	for (size_t i = 0; i < g->passes.size(); ++i)
		if (i != lightIdx)
			CHECK(g->passes[i].memoryBarriers.empty());
}

TEST_CASE("P3b 外部内存屏障：不带声明 = 全图零条（默认参数逐位不变）") {
	const auto g = compileRenderGraph(externalConsumerGraph());
	REQUIRE(g.has_value());
	for (const auto& pass : g->passes)
		CHECK(pass.memoryBarriers.empty());
}

TEST_CASE("P3b 外部内存屏障：锚点缺失 / 命中多个 / 空名 = 编译期拒绝并点名") {
	{
		const auto g = compileRenderGraph(externalConsumerGraph(), {},
			std::vector<RgExternalMemoryBarrier>{
				{.beforePass = "no_such_pass", .plan = asBuildToRayQueryPlan()}});
		REQUIRE_FALSE(g.has_value());
		CHECK(g.error().code == ErrorCode::RenderGraphInvalid);
		CHECK(g.error().message.find("no_such_pass") != std::string::npos);
		CHECK(g.error().message.find("0 passes") != std::string::npos);
	}
	{
		auto d = externalConsumerGraph();
		const size_t toneIdx = passIndexOf(d, "tonemap");
		REQUIRE(toneIdx < d.passes.size());
		d.passes[toneIdx].name = "light";  // 两个同名 pass ⟹ 锚点不再唯一
		const auto g = compileRenderGraph(d, {},
			std::vector<RgExternalMemoryBarrier>{
				{.beforePass = "light", .plan = asBuildToRayQueryPlan()}});
		REQUIRE_FALSE(g.has_value());
		CHECK(g.error().code == ErrorCode::RenderGraphInvalid);
		CHECK(g.error().message.find("'light'") != std::string::npos);
		CHECK(g.error().message.find("2 passes") != std::string::npos);
	}
	{
		const auto g = compileRenderGraph(externalConsumerGraph(), {},
			std::vector<RgExternalMemoryBarrier>{
				{.beforePass = "", .plan = asBuildToRayQueryPlan()}});
		REQUIRE_FALSE(g.has_value());
		CHECK(g.error().code == ErrorCode::RenderGraphInvalid);
		CHECK(g.error().message.find("empty beforePass") != std::string::npos);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 N3：P3b-BUF 图外 buffer 屏障声明（RgExternalBufferBarrier）
//
// 被测 = compileRenderGraph 第四参数：图外声明「在某 pass 之前发这条**带资源名**的
// buffer 屏障」，编译器把 plan 追加进该 pass 的 `RgPassPlan::bufferBarriers`。
// 锚点规则与内存屏障同一条（beforePass 恰好命中一个 pass）；buffer 名不得为空。
// ═══════════════════════════════════════════════════════════════════════════

/** 与 DI 灯 buffer copy→shader read 同形的 buffer 屏障计划（值本身不是重点，测透传与锚点）。 */
RgBufferBarrierPlan diLightCopyToReadPlan() {
	return RgBufferBarrierPlan{
		.buffer = "rtmpExtBarrierBuf",
		.srcStage = vk::PipelineStageFlagBits2::eTransfer,
		.srcAccess = vk::AccessFlagBits2::eTransferWrite,
		.dstStage = vk::PipelineStageFlagBits2::eAllGraphics
			| vk::PipelineStageFlagBits2::eComputeShader,
		.dstAccess = vk::AccessFlagBits2::eShaderRead,
		.reason = "test: copy→shader read",
	};
}

TEST_CASE("P3b-BUF 外部 buffer 屏障：锚点 pass 前恰好一条，五字段原样透传") {
	const auto g = compileRenderGraph(externalConsumerGraph(), {}, {},
		std::vector<RgExternalBufferBarrier>{
			{.beforePass = "light", .plan = diLightCopyToReadPlan()}});
	INFO(errOf(g));
	REQUIRE(g.has_value());
	const size_t lightIdx = compiledPassIndex(*g, "light");
	REQUIRE(lightIdx < g->passes.size());
	REQUIRE(g->passes[lightIdx].bufferBarriers.size() == 1);
	const auto& plan = g->passes[lightIdx].bufferBarriers[0];
	CHECK(plan.buffer == "rtmpExtBarrierBuf");
	CHECK(plan.srcStage == vk::PipelineStageFlagBits2::eTransfer);
	CHECK(plan.srcAccess == vk::AccessFlagBits2::eTransferWrite);
	CHECK(plan.dstStage == (vk::PipelineStageFlagBits2::eAllGraphics
		| vk::PipelineStageFlagBits2::eComputeShader));
	CHECK(plan.dstAccess == vk::AccessFlagBits2::eShaderRead);
	CHECK(plan.reason == "test: copy→shader read");
	// 只落在锚点 pass 上：其余 pass 一条都没有（插错 pass 的变异在这里红）。
	for (size_t i = 0; i < g->passes.size(); ++i)
		if (i != lightIdx)
			CHECK(g->passes[i].bufferBarriers.empty());
}

TEST_CASE("P3b-BUF 外部 buffer 屏障：不带声明 = 全图零条（默认参数逐位不变）") {
	const auto g = compileRenderGraph(externalConsumerGraph());
	REQUIRE(g.has_value());
	for (const auto& pass : g->passes)
		CHECK(pass.bufferBarriers.empty());
}

TEST_CASE("P3b-BUF 外部 buffer 屏障：锚点缺失 / 命中多个 / 空名 / 空 buffer 名 = 编译期拒绝并点名") {
	{
		const auto g = compileRenderGraph(externalConsumerGraph(), {}, {},
			std::vector<RgExternalBufferBarrier>{
				{.beforePass = "no_such_pass", .plan = diLightCopyToReadPlan()}});
		REQUIRE_FALSE(g.has_value());
		CHECK(g.error().code == ErrorCode::RenderGraphInvalid);
		CHECK(g.error().message.find("no_such_pass") != std::string::npos);
		CHECK(g.error().message.find("0 passes") != std::string::npos);
	}
	{
		auto d = externalConsumerGraph();
		const size_t toneIdx = passIndexOf(d, "tonemap");
		REQUIRE(toneIdx < d.passes.size());
		d.passes[toneIdx].name = "light";  // 两个同名 pass ⟹ 锚点不再唯一
		const auto g = compileRenderGraph(d, {}, {},
			std::vector<RgExternalBufferBarrier>{
				{.beforePass = "light", .plan = diLightCopyToReadPlan()}});
		REQUIRE_FALSE(g.has_value());
		CHECK(g.error().code == ErrorCode::RenderGraphInvalid);
		CHECK(g.error().message.find("'light'") != std::string::npos);
		CHECK(g.error().message.find("2 passes") != std::string::npos);
	}
	{
		const auto g = compileRenderGraph(externalConsumerGraph(), {}, {},
			std::vector<RgExternalBufferBarrier>{
				{.beforePass = "", .plan = diLightCopyToReadPlan()}});
		REQUIRE_FALSE(g.has_value());
		CHECK(g.error().code == ErrorCode::RenderGraphInvalid);
		CHECK(g.error().message.find("empty beforePass") != std::string::npos);
	}
	{
		auto plan = diLightCopyToReadPlan();
		plan.buffer.clear();
		const auto g = compileRenderGraph(externalConsumerGraph(), {}, {},
			std::vector<RgExternalBufferBarrier>{{.beforePass = "light", .plan = plan}});
		REQUIRE_FALSE(g.has_value());
		CHECK(g.error().code == ErrorCode::RenderGraphInvalid);
		CHECK(g.error().message.find("empty buffer name") != std::string::npos);
	}
}

}  // namespace RGL
