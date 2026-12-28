// selftest_capture_attachments.cpp —— 「**采集名单装配**」这一层的闭式自检
// （`regions_instrument.cpp` 的 `parseStateAttachments` / `planCaptureAttachments` /
//   `motionSubdir` / `requireMotionKnown` / `joinNames`）。
//
// 缝 = 被测层（不是行数余量）：
//   · `selftest_region_geom.cpp`   = 量尺层（half 位模式 / 距离口径 / 带通三分位）；
//   · `selftest_region_table.cpp`  = 表装配层（行建不建、三档口径、JSON 形状）；
//   · 本文件                        = **采之前的决策**——「我要的档 ∩ 图里实际有的」怎么裁、
//                                     缺的那一枚该跳还是该抛。它坏了不影响任何算术，
//                                     只影响「产物里到底有没有那样东西」——
//                                     而那正是本项目反复点名的「看着完整的空表」的入口。
//
// ## 为什么这一层必须自己有一组判据（两个洞叠出来的）
//
//   洞 1：motion 每行只落交付面一枚，`--attachments` 只喂静态那条路 ⟹ 运动档永远搭不出
//         ①②③ 四级阶梯（问「方斑在哪一级出现」没有原料）。
//   洞 2（历史成因）：vendor 外部尾臂（2026-11-20 已删除）的图里**没有** `rtgi_diffuse`，
//         而采集侧把阶梯三枚当不可覆盖的必请求项 ⟹ 整次 `/readback` 被回读层 404。
//         旋钮删了，**机制与判据留着**：任何"默认档在某编译图里缺席"的形态（自定义图 /
//         无 rtgi 的图）都走同一条处置，这条网不能跟着一起拆。
//   两条的正确处置是**同一条逻辑**（默认档缺 = 响亮跳过；点过名的缺 = 抛），所以它俩共用
//   planner，也就共用这一组判据。这里钉不住，就只能靠起引擎去撞 404 —— 那种判据永远
//   不会成为常驻判据。
//
// 入口 `checkCaptureAttachmentsAll` 挂在 `checkRegionsAll` 体内（同族仪器相邻；
// `cmdSelftest` 已正好 120 代码行上限，先例 = `checkRegionTableAll`）。全部闭式：字符串进、
// 名单出，**不读盘、不启引擎**。
//
// ## 变异红线（哪条变异让我红）
//   · planner 把「默认档缺」也改成抛 → `缺档图形态` 红（仪器又量不了任何缺档图了）；
//   · planner 把「点名的缺」也改成跳过 → `点名缺 = 抛` 两条各红一次；
//   · planner 去掉格式对账 → `格式与登记表不符 = 抛` 红；
//   · `parseStateAttachments` 缺段时改成返回空清单 → `缺 capabilities = 抛` 红
//     （空清单会让 planner 把所有档判成「图里没有」，采出一份空臂而 stdout 上全是解释）；
//   · `motionSubdir("")` 给个默认目录 → `空串 = 抛` 红；
//   · `requireMotionKnown` 放回只认 dolly → `truck 是合法值` 红。
//
#include <stdexcept>
#include <string>
#include <vector>

#include "regions_instrument.h"
#include "selftest.h"

namespace Knodax::imgqa {
namespace {

[[noreturn]] void fail(const std::string& what)
{
    throw std::runtime_error("selftest capture-attachments：" + what);
}

/// 合成一份 `GET /state` 的 capabilities 段（只写 planner 吃的那几格：name / format / extent）。
std::string stateJson(const std::vector<std::string>& names, const std::vector<std::string>& formats,
    uint32_t width = 1280, uint32_t height = 720)
{
    if (names.size() != formats.size())
        fail("夹具写坏了：names 与 formats 长度不等");
    std::string items;
    for (size_t i = 0; i < names.size(); ++i) {
        if (!items.empty())
            items += ",";
        items += R"({"name":")" + names[i] + R"(","kind":"offscreen","format":")" + formats[i]
            + R"(","width":)" + std::to_string(width) + R"(,"height":)" + std::to_string(height)
            + "}";
    }
    return R"({"frame":256,"capabilities":{"attachments":[)" + items + "]}}";
}

/// 编译图 = 出厂尾（denoise_shape）臂实际有的那几枚（实机 `/state` 的形状，不是猜的）。
std::vector<GraphAttachmentInfo> tailGraph()
{
    return parseStateAttachments(stateJson({ "ao", "gbuffer_position", "gbuffer_normal",
                                                 "rtgi_fixed", "rtgi_fixed2", "rtgi_diffuse",
                                                 "rtgi_diffuse_full", "rtgi_hitdist" },
        { "r8_unorm", "rgba32_sfloat", "rg16_snorm", "rgba16_sfloat", "rgba32_sfloat",
            "rgba16_sfloat", "rgba16_sfloat", "rgba16_sfloat" }));
}

/// 编译图 = **缺一档**的形态：图里没有 à-trous 的 `rtgi_diffuse`（洞 2 的成因；该形状
/// 取自 vendor 外部臂删除前的实机 `/state`，机制不绑那台旋钮）。
std::vector<GraphAttachmentInfo> partialGraph()
{
    return parseStateAttachments(stateJson({ "ao", "gbuffer_position", "gbuffer_normal",
                                                 "rtgi_fixed", "rtgi_fixed2", "rtgi_diffuse_full",
                                                 "rtgi_denoise_radiance" },
        { "r8_unorm", "rgba32_sfloat", "rg16_snorm", "rgba16_sfloat", "rgba32_sfloat",
            "rgba16_sfloat", "rgba16_sfloat" }));
}

void checkStateParsing(Checker& c)
{
    const std::vector<GraphAttachmentInfo> graph = tailGraph();
    c.chk("/state 解析：条目数 = 回包条目数；每格的 name / kind / format / extent 都读到",
        graph.size() == 8 && graph[3].name == "rtgi_fixed" && graph[3].kind == "offscreen"
            && graph[3].format == "rgba16_sfloat" && graph[3].width == 1280u
            && graph[3].height == 720u,
        "size=" + std::to_string(graph.size()));
    // bpp 由**容器那张表**推（`rawImageFormatBytes`），不在工具侧抄第二份：16f→8、32f→16，
    // 而 `rg16_snorm`（法线）与 `r8_unorm`（AO）也必须算对——落盘预算吃它。
    c.chk("/state 解析：bpp 由格式的**唯一表**推（16f=8 / 32f=16 / rg16_snorm=4 / r8_unorm=1）",
        graph[0].bpp == 1u && graph[1].bpp == 16u && graph[2].bpp == 4u && graph[3].bpp == 8u
            && graph[4].bpp == 16u,
        "ao=" + std::to_string(graph[0].bpp) + " pos=" + std::to_string(graph[1].bpp)
            + " nrm=" + std::to_string(graph[2].bpp) + " fixed=" + std::to_string(graph[3].bpp)
            + " fixed2=" + std::to_string(graph[4].bpp));
    // 反向：缺 capabilities 段**不许**退化成空清单（空清单 = planner 把所有档判成「图里没有」）
    c.chk("缺 `capabilities.attachments` = 抛并说清「工具与引擎版本不匹配」，不返回空清单",
        throwsStd([] { (void)parseStateAttachments(R"({"frame":1})"); }));
    c.chk("回包不是合法 JSON = 抛（同一条理由：宁可不出数，也不出「图里什么都没有」）",
        throwsStd([] { (void)parseStateAttachments("{not json"); }));
    c.chk("条目缺 `name` = 抛（别猜它是谁：猜错就是拿 A 的产物当 B 的读数）",
        throwsStd([] {
            (void)parseStateAttachments(
                R"({"capabilities":{"attachments":[{"format":"rgba16_sfloat","width":2,"height":2}]}})");
        }));
    // 认识不了的格式给 bpp=0（不是「猜一个」）；调用侧（落盘预算）据此跳过它
    const std::vector<GraphAttachmentInfo> odd
        = parseStateAttachments(stateJson({ "weird" }, { "b8g8r8a8_unorm" }));
    c.chk("容器不认识的格式 → bpp=0（**不猜**），解析本身不抛",
        odd.size() == 1u && odd[0].bpp == 0u);
}

void checkPlanDefaultTiers(Checker& c)
{
    const std::vector<GraphAttachmentInfo> graph = tailGraph();
    // 默认档（--tiers 空 = 阶梯前三枚）全在场 ⟹ requested 就是那三枚、顺序 = 档位顺序
    const AttachmentPlan full = planCaptureAttachments({}, {}, graph);
    c.chk("默认档全在场：requested = rtgi_fixed rtgi_diffuse rtgi_diffuse_full（顺序 = 档位序）、无跳过",
        full.requested == std::vector<std::string> { "rtgi_fixed", "rtgi_diffuse",
                                                "rtgi_diffuse_full" }
            && full.skippedDefault.empty(),
        joinNames(full.requested, ' '));
    // 🔴 洞 2 的正面处置：图里没有那一档 = 该图的**正常形态**，不许因此拒跑，
    //    也不许静默少采 —— 它必须落在 skippedDefault 里（调用侧据此打一行响的 + 写进台账）。
    const AttachmentPlan ext = planCaptureAttachments({}, {}, partialGraph());
    c.chk("缺档图（图里没有 `rtgi_diffuse`）：跳过而不是拒跑，且**记进 skippedDefault**（可出声可回溯）",
        ext.requested == std::vector<std::string> { "rtgi_fixed", "rtgi_diffuse_full" }
            && ext.skippedDefault == std::vector<std::string> { "rtgi_diffuse" },
        joinNames(ext.requested, ' ') + " / skip " + joinNames(ext.skippedDefault, ' '));
    c.chk("--attachments 追加图里有的那枚（`rtgi_hitdist`）：排在档位之后，不影响默认档",
        [&] {
            const AttachmentPlan p
                = planCaptureAttachments({}, { "rtgi_hitdist" }, tailGraph());
            return p.requested == std::vector<std::string> { "rtgi_fixed", "rtgi_diffuse",
                       "rtgi_diffuse_full", "rtgi_hitdist" }
                && p.skippedDefault.empty();
        }(),
        joinNames(planCaptureAttachments({}, { "rtgi_hitdist" }, tailGraph()).requested, ' '));
}

void checkPlanExplicitFailures(Checker& c)
{
    // 🔴 点过名的缺 = 抛。三种「点过名」分开钉：`--tiers` 整张换掉、`--tiers` 里点名本图没有
    //    的 `rtgi_denoise_radiance`、`--attachments` 追加 —— 静默少采一枚 = 出一张看着完整的表。
    c.chk("`--tiers` 点名的档图里没有 = 抛（给了名单 = 每一枚都算点过名，少一枚就不出表）",
        throwsStd([&] { (void)planCaptureAttachments(
                            { "rtgi_fixed", "rtgi_diffuse" }, {}, partialGraph()); }));
    c.chk("`--attachments` 点名本图没有的 `rtgi_denoise_radiance` = 抛（给了名字就算点过名）",
        throwsStd([&] {
            (void)planCaptureAttachments({}, { "rtgi_denoise_radiance" }, tailGraph());
        }));
    c.chk("抛出的文案点名「是哪一枚」+「该去哪问」（不写死一张门表，给的是指向）",
        [&] {
            try {
                (void)planCaptureAttachments({}, { "rtgi_denoise_radiance" }, tailGraph());
            } catch (const std::exception& e) {
                const std::string msg = e.what();
                return msg.find("rtgi_denoise_radiance") != std::string::npos
                    && msg.find("capabilities.attachments") != std::string::npos;
            }
            return false;
        }());
    // 格式对账：图里报的与登记表声明的不符 = 抛（这正是「注释说 16f 其实是 32f」那类错的形态）
    c.chk("图里 `rtgi_fixed2` 报 rgba16_sfloat 而登记表声明 rgba32_sfloat = 抛（不许「看着也是浮点」）",
        throwsStd([&] {
            (void)planCaptureAttachments({ "rtgi_fixed2" }, {},
                parseStateAttachments(stateJson({ "rtgi_fixed2" }, { "rgba16_sfloat" })));
        }));
    c.chk("格式对账（阳性半边）：声明与实际一致 = 过，并且这一档真的进 requested",
        planCaptureAttachments({ "rtgi_fixed2" }, {}, tailGraph()).requested
            == std::vector<std::string> { "rtgi_fixed2" });
    // 不在登记表的档（`rtgi_hitdist` 故意不进阶梯表）：只按「图里有没有」判，不做格式对账
    c.chk("登记表外的档（`rtgi_hitdist`）：格式不符也不判（它不归登记表管），只按在场与否决定",
        planCaptureAttachments({}, { "rtgi_hitdist" },
            parseStateAttachments(stateJson({ "rtgi_hitdist" }, { "rgba32_sfloat" })))
                .requested.size()
            == 1u);
    c.chk("空清单 / 只有 extras 也必须先有图：编译图为空 = 抛（没有清单就没有「该跳过」的依据）",
        throwsStd([&] { (void)planCaptureAttachments({}, {}, {}); }));
}

void checkPlanDedupAndOrder(Checker& c)
{
    // 两份同名产物会写同一个 `.bin`（引擎侧也会 400 点名）⟹ 名单里只准出现一次
    const AttachmentPlan dup = planCaptureAttachments(
        { "rtgi_fixed", "rtgi_diffuse_full" }, { "rtgi_fixed", "rtgi_diffuse_full" }, tailGraph());
    c.chk("`--tiers` 与 `--attachments` 点了同一枚 = 只请求一次（两份产物不许写同一个文件名）",
        dup.requested == std::vector<std::string> { "rtgi_fixed", "rtgi_diffuse_full" },
        joinNames(dup.requested, ' '));
    // 顺序承重：requested 的顺序 = 引擎落盘与 manifest 里逐条按名取的前提之外的**第二**重保险，
    // 但 stdout / 台账与账本都按这个顺序打印，两处不一致会让「对照两臂」变成对照两个顺序。
    const AttachmentPlan ord
        = planCaptureAttachments({ "rtgi_diffuse_full", "rtgi_fixed" }, { "rtgi_hitdist" }, tailGraph());
    c.chk("顺序 = 给的档位顺序，然后是指名追加的顺序（不排序：表与台账按同一顺序读）",
        ord.requested == std::vector<std::string> { "rtgi_diffuse_full", "rtgi_fixed",
                                                "rtgi_hitdist" },
        joinNames(ord.requested, ' '));
    // 反向用例自己也要能被区分：「点了名而图里没有」与「默认档而图里没有」是两条路，
    // 把前者也走成跳过，就是洞 2 的另一种复发（这次是用户明确要的那枚被悄悄吞掉）。
    const std::vector<GraphAttachmentInfo> onlyFixed
        = parseStateAttachments(stateJson({ "rtgi_fixed" }, { "rgba16_sfloat" }));
    c.chk("同一枚在 `--tiers` 与 `--attachments` 都点过名而图里没有 = 仍抛（不去重成「没点过」）",
        throwsStd([&] {
            (void)planCaptureAttachments({ "rtgi_diffuse" }, { "rtgi_diffuse" }, onlyFixed);
        }));
    c.chk("默认档全缺（图里只有 `rtgi_fixed`）= 两枚都进 skippedDefault，不抛、仍采那一枚",
        [&] {
            const AttachmentPlan p = planCaptureAttachments({}, {}, onlyFixed);
            return p.requested == std::vector<std::string> { "rtgi_fixed" }
                && p.skippedDefault == std::vector<std::string> { "rtgi_diffuse",
                       "rtgi_diffuse_full" };
        }(),
        joinNames(planCaptureAttachments({}, {}, onlyFixed).skippedDefault, ' '));
}

void checkMotionVocabulary(Checker& c)
{
    c.chk("`--motion` 认得 dolly / truck / 空（truck 不认 = 用户报的主症状量不了）",
        !throwsStd([] { requireMotionKnown("dolly"); })
            && !throwsStd([] { requireMotionKnown("truck"); })
            && !throwsStd([] { requireMotionKnown(""); }));
    c.chk("`--motion` 打错的值必须抛（静默当静态 = 用另一条腿的口径出一张表）",
        throwsStd([] { requireMotionKnown("doly"); })
            && throwsStd([] { requireMotionKnown("Truck"); }));
    c.chk("产物子目录：dolly → `dolly`、truck → `truck`（采集与出表共用一支笔）",
        motionSubdir("dolly") == "dolly" && motionSubdir("truck") == "truck");
    c.chk("motionSubdir(\"\") = 抛（静态腿没有运动子目录；给默认值就是把「哪条腿」藏起来）",
        throwsStd([] { (void)motionSubdir(""); }));
    // 🔴 账本的腿与请求的腿核对。**这条不是实跑踩出来的**：实跑踩到的是另一种形态
    // （dolly 目录下根本没有账本 ⟹ 报「读不到 rows.json」也算响亮），而真正危险的形态是
    // 两本的账本都在、只有方向不同 —— 那种错只有函数级判据能守。
    c.chk("账本腿一致（truck 对 truck）= 过而**不出声**（警告混进别的批里也是噪声）",
        [&] {
            const std::string out = captureStdout(
                [&] { requireLedgerLeg("truck", "truck", "/x/truck/rows.json"); });
            return out.empty();
        }());
    c.chk("账本腿不一致（truck 的账本按 dolly 出表）= 抛并点名两边",
        throwsStd([] { (void)requireLedgerLeg("truck", "dolly", "/x/truck/rows.json"); })
            && throwsStd([] { (void)requireLedgerLeg("dolly", "truck", "/x/dolly/rows.json"); }));
    c.chk("账本没有 `motion` 字段（早于 truck 档的产物）：请求 dolly → 出声放行；请求 truck → 抛",
        [&] {
            const std::string out = captureStdout(
                [&] { (void)requireLedgerLeg("", "dolly", "/x/rows.json"); });
            return out.find("按 `dolly` 读") != std::string::npos;
        }() && throwsStd([] { (void)requireLedgerLeg("", "truck", "/x/rows.json"); }));
    c.chk("joinNames：逗号/空格各一种拼法、空表 → 空串（台账与 stdout 共用同一份拼法）",
        joinNames({ "a", "b" }, ',') == "a,b" && joinNames({}, ',').empty());
}

}  // namespace

void checkCaptureAttachmentsAll(Checker& c)
{
    checkStateParsing(c);
    checkPlanDefaultTiers(c);
    checkPlanExplicitFailures(c);
    checkPlanDedupAndOrder(c);
    checkMotionVocabulary(c);
}

}  // namespace Knodax::imgqa
