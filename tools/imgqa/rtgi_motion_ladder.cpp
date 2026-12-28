// rtgi_motion_ladder.cpp —— `imgqa rtgi-motion` 的**逐级采集面清单 + 逐级汇总表**。
//
// ## 为什么这是一条缝（职责边界，不是「哪个文件有空位」）
//
// `rtgi_motion.cpp` 判的是「**一面之内**的事」：一次引擎会话怎么起、两臂怎么对齐、这一面的
// 逐帧表怎么摆。本 TU 只管两件与「一面」无关的事：
//   ① `--ladder` 那串面名 → 一张采集面清单（纯字符串口径，selftest 闭式直测）；
//   ② 把 N 个面的一跑**并成一张横表**（哪一级开始出现差异 = 本轮 A 的主产出）。
// 两者的改动原因完全不同：①改的是「允许写哪些面名、空值算不算交付面」，②改的是「表要哪几列、
// 比值按谁除谁」。挤在采集 TU 里时，②的每一次改列都会把采集的 diff 淹掉 —— 同一条缝的先例
// = `rtgi_dolly_report.cpp`（出表）与 `rtgi_dolly.cpp`（采集）那一刀。
//
// ## 逐级表为什么必须**同一台仪器、同一张锚点表**跑出来
//
// 激励 = `camera.lua` 的帧号纯函数、锚点 = `kBurstAnchorBase + warm`、burst 内帧号连续 ⟹
// 「同一个绝对帧号上的同一台相机」在 N 个面之间成立。换面 = 换 `/shotburst` 的 `attachment`
// 字段，**不改渲染**，所以各级的帧序列逐帧同相。反过来，若这里改成「一次会话里连采多面」，
// 就要在引擎侧新开一条多附件同帧回读的路（改渲染图/RPC），那是另一件事，本命令不做。
//
// 🔴 表里**没有任何画质阈值**：比值只说明「差异从哪一级开始出现」，好坏不归本命令判。
// 两臂生产段不同时（对照臂 vs ReSTIR 臂），链上各面的比值受**口径**污染（同名附件装的是不同
// 的量：入射 L vs 出射 radiance）—— 那段归因由 `rtgi_motion.cpp::printDomainCaveat` 打成
// 独立一段（事实来源 = 引擎日志），本表在标题上直接标出来，免得读者只扫表就下结论。
#include "rtgi_motion.h"

#include <algorithm>
#include <sstream>
#include <string>
#include <vector>

namespace Knodax::imgqa {

std::vector<std::string> rtgiMotionSplitFaces(const std::string& spec)
{
    std::vector<std::string> out;
    std::istringstream in(spec);
    std::string item;
    while (std::getline(in, item, ',')) {
        const auto first = item.find_first_not_of(" \t");
        if (first == std::string::npos)
            continue;  // 空段（写成人手抖的 `a,,b` / 尾随逗号）跳过，不编出一个空面名
        const auto last = item.find_last_not_of(" \t");
        out.push_back(item.substr(first, last - first + 1));
    }
    return out;
}

std::vector<std::string> rtgiMotionLadderLevels(const std::string& ladderSpec)
{
    // `delivery` / `swapchain` 是交付面的两个别名，清单里出现多次只算一次（同一面跑两遍 =
    // 白付两次引擎进程，而表里会出现两条同名行，读者以为是两级）。
    std::vector<std::string> levels = rtgiMotionSplitFaces(ladderSpec);
    for (auto& name : levels)
        if (rtgiIsDeliveryFace(name))
            name = kRtgiDeliveryFaceCli;
    std::vector<std::string> uniq;
    for (const auto& name : levels)
        if (std::find(uniq.begin(), uniq.end(), name) == uniq.end())
            uniq.push_back(name);
    return uniq;
}

std::string rtgiMotionLevelDir(size_t index, const std::string& attachment)
{
    return std::to_string(index + 1) + "_" + attachment;
}

void printRtgiMotionLadderTable(
    RtgiMotionReport& r, const std::vector<RtgiMotionLevelResult>& levels)
{
    if (levels.size() < 2)
        return;  // 单面跑没有「逐级」可言，表不打印（而不是打一张只有一行的表冒充逐级表）
    r.print("\n══ 逐级汇总（同一台仪器、同一张锚点表，每面各一跑；B/A = 臂 B ÷ 臂 A）══\n");
    r.print("  🔴 表里的亮度比值只在**两臂同域**时可读；两臂生产段不同（对照臂 vs ReSTIR 臂）时，"
            "同名\n     附件装的是不同的量（入射 L vs 已乘 BRDF 的出射 radiance），比值只说明口径差。"
            "上面那段\n     「两臂不同域」是本行的解释开关，别跳过它。\n");
    r.print("  采集面               | 采到 | meanA   meanB   B/A   | p50A   p50B    B/A   | "
            "p95A   p95B    B/A\n");
    const auto ratio = [](const double a, const double b) {
        return a > 0.0 ? b / a : kRtgiMotionNaN;
    };
    for (size_t i = 0; i < levels.size(); ++i) {
        const RtgiMotionLevelResult& lv = levels[i];
        if (!lv.collected || lv.distA.frames == 0 || lv.distB.frames == 0) {
            r.print("  %2zu. %-18s |  **缺**  | —— 这一面至少一臂没采到"
                    "（原因见上面那段采集失败原文；目录 %s）\n",
                i + 1, lv.attachment.c_str(), rtgiMotionLevelDir(i, lv.attachment).c_str());
            continue;
        }
        r.print("  %2zu. %-18s | %4lld | %7s %7s %5s | %6s %6s %5s | %6s %6s %5s\n", i + 1,
            lv.attachment.c_str(), static_cast<long long>(lv.distA.frames),
            rtgiMotionNum(lv.distA.mean, 2).c_str(), rtgiMotionNum(lv.distB.mean, 2).c_str(),
            rtgiMotionNum(ratio(lv.distA.mean, lv.distB.mean), 3).c_str(),
            rtgiMotionNum(lv.distA.p50, 2).c_str(), rtgiMotionNum(lv.distB.p50, 2).c_str(),
            rtgiMotionNum(ratio(lv.distA.p50, lv.distB.p50), 3).c_str(),
            rtgiMotionNum(lv.distA.p95, 2).c_str(), rtgiMotionNum(lv.distB.p95, 2).c_str(),
            rtgiMotionNum(ratio(lv.distA.p95, lv.distB.p95), 3).c_str());
    }
    r.print("  采集面               | 削顶A%%  削顶B%%  压黑A%%  压黑B%% | 尖峰max/med A  B  | "
            "≥1.8× 本底帧数 A  B\n");
    for (size_t i = 0; i < levels.size(); ++i) {
        const RtgiMotionLevelResult& lv = levels[i];
        if (!lv.collected)
            continue;
        const auto spikes = [](const RtgiSpikeProminence& p) {
            return p.spikes < 0 ? std::string("—") : std::to_string(p.spikes);
        };
        r.print("  %2zu. %-18s | %6s %7s %7s %7s | %13s %8s | %14s %2s\n", i + 1,
            lv.attachment.c_str(),
            rtgiMotionNum(100.0 * lv.distA.clipHi, 2).c_str(),
            rtgiMotionNum(100.0 * lv.distB.clipHi, 2).c_str(),
            rtgiMotionNum(100.0 * lv.distA.clipLo, 2).c_str(),
            rtgiMotionNum(100.0 * lv.distB.clipLo, 2).c_str(),
            rtgiMotionNum(lv.spikeA.prominence, 3).c_str(),
            rtgiMotionNum(lv.spikeB.prominence, 3).c_str(), spikes(lv.spikeA).c_str(),
            spikes(lv.spikeB).c_str());
    }
    // 🔴 边宽与尖峰**并排**：只有尖峰那一行，「把画面糊掉」也能拿一个漂亮的时域读数；
    // 加上边宽才能分辨「变稳了」与「糊了」。两列同看，单独看任何一列都能骗人。
    r.print("  采集面               | 边宽px(10–90%% 中位) A   B   | 可测条数 A/B（全列不适用时"
            "两格都是「—」）\n");
    for (size_t i = 0; i < levels.size(); ++i) {
        const RtgiMotionLevelResult& lv = levels[i];
        if (!lv.collected)
            continue;
        const auto count = [](const RtgiMotionSharpSeries& s) {
            return s.profiles == 0 ? std::string("—")
                                   : std::to_string(s.measuredPx) + "/" + std::to_string(s.profiles);
        };
        r.print("  %2zu. %-18s | %20s %6s | %12s %12s\n", i + 1, lv.attachment.c_str(),
            rtgiMotionNum(lv.sharpA.crossP50, 3).c_str(),
            rtgiMotionNum(lv.sharpB.crossP50, 3).c_str(), count(lv.sharpA).c_str(),
            count(lv.sharpB).c_str());
    }
}

}  // namespace Knodax::imgqa
