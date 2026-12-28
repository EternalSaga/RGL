// gi_ab_score.cpp —— `imgqa gi-ab-score`：2AFC 盲选的**算分端**（不起引擎）。
//
// ## 它只算数，不判好坏
// 输入 = 人写的 `answers.txt` + 出题端写的 `key.json`；输出 = 逐对命中、命中率、Wilson 95%
// 置信区间、精确单侧二项 p 值。**没有「通过/不通过」**：n=12 的 2AFC 只能给出一个区间，
// 任何「h ≥ 9 即绿」都是把人的判断偷换成工具的判断，而那条线没人推过。参照线（10/12、12/12
// 的下界）由**同一个函数现算**后打印——抄字面量就是一条会漂的副本。
//
// ## 为什么同时给两个下界（它们问的不是同一件事）
//  · **Wilson score 区间**：报告口径（任务单钦定）。12/12 → 0.7575。
//  · **精确单侧检验的对偶下界**：满足 `P(X ≥ h | n, lo) = 0.05` 的 lo，与下面那个 p 值是同一
//    套检验的两面（h=n 时有闭式 `0.05^(1/n)` = 0.7791）。
// 只印一个，另一个会被读成"算错了"；两个都印并写明口径，才是可讨论的读数。
//
// ## p 值的定义与一个反直觉点（打印里也写，别只写在注释）
// `p = P(X ≥ h | n, 1/2)`（**含 h 的上尾**）。离散分布下 h = n/2 时它**不是** 0.5：
// 6/12 → 2510/4096 = 0.6128（因为 `P(X ≥ 6)` 与 `P(X ≤ 6)` 都把「恰好 6」那一格算进去了）。
// 拿 p=0.5 当"瞎猜的刻度"会得出「6/12 显著优于瞎猜」的反面结论，所以这里钉死定义并打印它。
//
// ## 工具**永不写** answers.txt
// 写了就等于工具自己造答案。本命令只读它；缺文件/缺对/重复/非法字母一律 rc=3 并点名。
#include "gi_ab_artifact.h"
#include "gi_ab_math.h"
#include "gi_ab_poses.h"
#include "imgqa.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

/// 一份算分输入（答案键 + 人的作答）。
struct GiAbScoreInput {
    GiAbKeyFile key;
    std::vector<char> answers;  ///< 'L'/'R'，下标 = 配对号 − 1
};

std::string readWholeText(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("gi-ab-score: 读不到 " + path
            + "\n  作答格式：一行一对「<序号> <L|R>」（如 `1 L`），共 "
            + std::to_string(kGiAbPoseCount) + " 行；写完后跑 `just imgqa gi-ab-score`");
    return {std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

GiAbScoreInput loadScoreInput()
{
    GiAbScoreInput in;
    in.key = giAbReadKey(giAbKeyPath());
    std::string why;
    if (!parseGiAbAnswers(readWholeText(giAbAnswersPath()),
            static_cast<uint32_t>(in.key.pairs.size()), in.answers, why))
        throw std::runtime_error("gi-ab-score: 作答不合格——" + why);
    return in;
}

/// 真值侧的中文（答完之后才打印，出题时不打印）。
const char* sideCn(bool gtOnLeft)
{
    return gtOnLeft ? "左" : "右";
}

void printRules()
{
    const auto w10 = giAbWilson(10.0, kGiAbPoseCount);
    const auto w12 = giAbWilson(12.0, kGiAbPoseCount);
    const double lo12 = giAbExactOneSidedLower(12.0, kGiAbPoseCount);
    std::printf(
        "\n  口径：报告 = 命中率 + 95%% 置信区间，**不给通过/不通过阈值**（判据由人答，工具只算数）。\n"
        "        参照（同一函数现算，不是阈值）：n=%u 时 10/%u 的 Wilson 下界 %.4f、12/%u 的 %.4f；\n"
        "        精确单侧检验的对偶下界在 12/%u 是 %.4f（= 0.05^(1/%u)，与上面那个数**不是**同一件\n"
        "        事：Wilson 是得分区间的下端，对偶下界是精确检验的临界 p——只印一个必然被读成\n"
        "        「另一个算错了」，故两个都给）。命中率落在哪都只说明「这双眼睛在这 %u 对上的表现」，\n"
        "        不说明画质合格与否。\n",
        kGiAbPoseCount, kGiAbPoseCount, w10[0], kGiAbPoseCount, w12[0], kGiAbPoseCount, lo12,
        kGiAbPoseCount, kGiAbPoseCount);
}

/// 表头与数据行**共用**一份列宽（显示列而不是字节，见 `giAbPadCells`）：两处各写一遍宽度
/// 是「看起来对齐」与「真的对齐」的区别，改一列忘改另一列就静默错位。
struct GiAbColumns {
    static constexpr int pair = 6;
    static constexpr int pose = 6;
    static constexpr int answer = 6;
    static constexpr int truth = 13;
    static constexpr int hit = 6;
    static constexpr int diff = 15;
    static constexpr int lsb = 8;
};

std::string tableHeader()
{
    return "  " + giAbPadCells("pair", GiAbColumns::pair)
        + giAbPadCells("pose", GiAbColumns::pose) + giAbPadCells("你答", GiAbColumns::answer)
        + giAbPadCells("真值(GT 在)", GiAbColumns::truth) + giAbPadCells("命中", GiAbColumns::hit)
        + giAbPadCells("差异像素占比", GiAbColumns::diff)
        + giAbPadCells("最大LSB", GiAbColumns::lsb);
}

void printRow(const GiAbKeyEntry& e, char answer)
{
    const bool hit = giAbAnswerHits(e.gtOnLeft, answer);
    char pct[32];
    std::snprintf(pct, sizeof pct, "%.4f%%", 100.0 * e.diff.diffFraction);
    char num[16];
    std::printf("  %s", giAbPadCells(std::to_string(e.pair), GiAbColumns::pair).c_str());
    std::printf("%s", giAbPadCells(std::to_string(e.pose), GiAbColumns::pose).c_str());
    std::printf("%s", giAbPadCells(std::string(1, answer), GiAbColumns::answer).c_str());
    std::printf("%s", giAbPadCells(sideCn(e.gtOnLeft), GiAbColumns::truth).c_str());
    std::printf("%s", giAbPadCells(hit ? "✓" : "✗", GiAbColumns::hit).c_str());
    std::printf("%s", giAbPadCells(pct, GiAbColumns::diff).c_str());
    std::snprintf(num, sizeof num, "%d", e.diff.maxLsb);
    std::printf("%s\n", num);
}

void printScoreTable(const GiAbScoreInput& in)
{
    std::printf("\n%s\n", tableHeader().c_str());
    for (size_t i = 0; i < in.key.pairs.size(); ++i)
        printRow(in.key.pairs[i], in.answers[i]);
}

/// 打印总分：命中率 + 两个下界 + 精确 p。全部现算，无阈值。
void printScore(double hits, double total)
{
    const auto ci = giAbWilson(hits, total);
    const double lower = giAbExactOneSidedLower(hits, total);
    const double p = giAbExactBinomialP(hits, total);
    std::printf("\n  命中 %.0f/%.0f = %.4f%%\n", hits, total, 100.0 * hits / total);
    std::printf("  Wilson 95%% 置信区间 = [%.4f, %.4f]\n", ci[0], ci[1]);
    std::printf("  精确单侧 95%% 下界   = [%.4f, 1.0000]（对偶于下面的 p；h=n 时闭式 0.05^(1/n)）\n",
        lower);
    std::printf("  精确单侧二项 p = P(X ≥ %.0f | %.0f, 0.5) = %.6f（H0: p=0.5 = 瞎猜也能对；"
        "含 h 的上尾，故 6/12 → 0.6128 而不是 0.5）\n", hits, total, p);
}

}  // namespace

int cmdGiAbScore()
{
    std::printf("gi-ab-score —— 2AFC 盲选算分（判据由人答，这里只算数）\n");
    std::printf("  答案键 = %s\n  作答   = %s\n", giAbKeyPath().c_str(), giAbAnswersPath().c_str());
    const GiAbScoreInput in = loadScoreInput();
    printRules();
    printScoreTable(in);
    const double hits = static_cast<double>(std::count_if(in.key.pairs.begin(),
        in.key.pairs.end(), [&in](const GiAbKeyEntry& e) {
            return giAbAnswerHits(e.gtOnLeft, in.answers[e.pair - 1]);
        }));
    printScore(hits, static_cast<double>(in.key.pairs.size()));
    std::printf("\n  按机位的差异统计（最后一列）来自 key.json，用来讨论「哪几对本来就可辨」——\n"
        "  差异像素多 ≠ 可辨；它只是把命中率的来源拆开给人看。\n");

    logCall("gi-ab-score", {{"answers", giAbAnswersPath()},
        {"n", std::to_string(in.key.pairs.size())},
        {"hits", std::to_string(static_cast<int>(hits))},
        {"rate", std::to_string(hits / static_cast<double>(in.key.pairs.size()))}},
        {});
    return 0;
}

}  // namespace Knodax::imgqa
