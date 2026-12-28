// selftest_gi_ab.cpp —— **2AFC 盲选仪**自检的**无盘那半**（纯算子 + 注册表）。
//
// ## 刀切在哪（缝 = 要不要碰文件系统，不是行数找空位）
// 护栏先报的确实是行数（本文件加完 82 条断言后 526 > 500），但真正的边界本来就在那儿：
//   · **本文件** = 只吃内存里的数与注册表：随机化 / 计分闭式 / 作答解析 / 机位表算术 / 挂号。
//     失效形态 = 「**算错数**」——红了不需要怀疑磁盘、权限、临时目录。
//   · `selftest_gi_ab_disk.cpp` = 要落盘或读盘：合成 PNG 的读写、答案键往返、把冻结配置
//     复制到临时目录再改坏它。失效形态 = 「**读错盘 / 拼错图 / 变异没生效**」。
// 两半的排查路径不重叠（同 `shadow_swim_wall_target.cpp` 与 `shadow_swim_wall.cpp` 那条
// 「要不要引擎」的缝，只是这里把「引擎」换成「文件系统」——本工具没有 GPU 也能整条跑完）。
//
// ## 五个检查段
//   · `checkGiAbLcg`       = 随机化必须**可复现**：固定种子 → 钉死的状态序列与洗牌结果；
//                            恰好 6 左；不是恒等排列；同种子复现；换种子换序列；无解与零界各抛。
//   · `checkGiAbScoreMath` = 计分闭式：Wilson 与「同一二次方程的两个根」**两条独立路径**对拍 +
//                            三个钉死读数（6/10/12）；精确 p 的精确分数（1/4096、13/4096、
//                            2510/4096）；对偶下界的定义性核对（另一条路径算尾概率）与
//                            h=n 的闭式 0.05^(1/n)；并排几何 2W+缝；命中真值表。
//   · `checkGiAbAnswers`   = 作答解析的接受与拒绝两侧（合法 / 缺对 / 重复 / 非法字母 / 越界 /
//                            多段 / 非数字 / 空文件），每条都要求 `why` **点名**；
//                            🔴 其中一条专门钉「序号不是数字必须返回 false 而不是抛 stoul」——
//                            异常会穿过 `parseGiAbAnswers` 的契约打断整条 selftest（实测踩过）。
//   · `checkGiAbPoses`     = 机位表两套编码互对账 + **独立第二实现**（long double、另一条弧度
//                            换算路径）+ 「到圆心的距离 == r」这条与公式写法无关的几何不变量。
//   · `checkGiAbRegistration` = 两条判据与两条子命令都挂上了注册表，且**都无 flag**。
//
// 🔴 名字全部是 `check...` 不是 `test...`：它们挂在既有 `testGiGtDirectRangeGate` 体内跑
// （`checkGiGtBistro*` / `checkGiGtProbe*` 的同一条先例），不占 `cmdSelftest` 的路由位——
// `cmdSelftest` 现在正好 120 代码行（工具侧函数上限），再加任何一条 `testXxx(c);` 都出界。
// 挂在 gi-gt 那台而不是新起一台的理由：本仪器是债-175 的**下一步**（数值口径 → 感知口径），
// 而那个测试体已经是「债-175 家族需要 GPU/落盘/配置的那些检查」的宿主。
#include "selftest.h"

#include "cli.h"
#include "gi_ab_math.h"
#include "gi_ab_poses.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

constexpr double kAbs1e9 = 1e-9;
constexpr double kAbs1e12 = 1e-12;

/// 把 12 位布尔序列拼成 "011001110010" 这样的字符串（钉死洗牌结果用，读起来比 vector<bool> 清楚）。
std::string bitsToString(const std::vector<bool>& v)
{
    std::string s;
    for (size_t i = 0; i < v.size(); ++i)
        s += v[i] ? '1' : '0';
    return s;
}

/// Wilson 的**独立第二实现**：把区间当成「二次方程 (Dp−A)² = B² 的两个根」解求根公式，
/// 与 `giAbWilson` 的闭式表达式是两条不同的算式路径（抄一遍同式不叫对拍）。
std::array<double, 2> wilsonByQuadraticRoots(double hits, double total)
{
    const double z2 = kGiAbZ95 * kGiAbZ95;
    const double ph = hits / total;
    const double D = 1.0 + z2 / total;
    const double A = ph + z2 / (2.0 * total);
    const double B2 = z2 * (ph * (1.0 - ph) / total + z2 / (4.0 * total * total));
    const double a = D * D;
    const double b = -2.0 * A * D;
    const double c = A * A - B2;
    const double disc = std::sqrt(std::max(0.0, b * b - 4.0 * a * c));
    return {(-b - disc) / (2.0 * a), (-b + disc) / (2.0 * a)};
}

/// 独立第二实现的二项上尾：自己的帕斯卡三角 + 自己的 pow，用来核对被测二分的**定义性**
/// （`P(X ≥ h | n, lo) = 0.05`）。与被测的 `binomExact` / `binomUpperTail` 不共享实现。
double tailAt(double p, int n, int h)
{
    unsigned long long c[13][13] = {};
    for (int i = 0; i <= n; ++i) {
        c[i][0] = c[i][i] = 1ULL;
        for (int k = 1; k < i; ++k)
            c[i][k] = c[i - 1][k - 1] + c[i - 1][k];
    }
    double sum = 0.0;
    for (int k = h; k <= n; ++k)
        sum += static_cast<double>(c[n][k]) * std::pow(p, k) * std::pow(1.0 - p, n - k);
    return sum;
}

/// 一份 12 行的合法作答（`i` 奇数答 L、偶数答 R）。
std::string legalAnswers()
{
    std::ostringstream o;
    for (uint32_t i = 1; i <= kGiAbPoseCount; ++i)
        o << i << ' ' << (i % 2 == 1 ? "L" : "R") << "\n";
    return o.str();
}

/// 去掉前 `lines` 行（造「缺对」与「分段拼接」的用例时，切点必须落在行边界上——
/// 按字符数 erase 会切出「R」这种半行，测的就不是缺对而是非法行了。实测踩过。）
std::string dropLines(const std::string& text, size_t lines)
{
    size_t pos = 0;
    for (size_t i = 0; i < lines; ++i) {
        const size_t nl = text.find('\n', pos);
        if (nl == std::string::npos)
            return {};
        pos = nl + 1;
    }
    return text.substr(pos);
}

std::vector<char> answerBuffer()
{
    return std::vector<char>(kGiAbPoseCount, '\0');
}

/// 解析并期望成功（失败时把 `why` 当附加信息打出来，红了直接看见原因）。
bool parsesOk(const std::string& text, std::vector<char>& sides, std::string& why)
{
    return parseGiAbAnswers(text, kGiAbPoseCount, sides, why);
}

}  // namespace

// ── 随机化 ────────────────────────────────────────────────────────────────────

void checkGiAbLcg(Checker& c)
{
    // 固定种子 → 已知状态序列（数值 = 本实现首跑实测；改乘数/增量/种子都会红）。
    GiAbLcg lcg(kGiAbSeed);
    const uint64_t want[6] = {8698342337073351243ULL, 11238199105770816894ULL,
        5343603950864628341ULL, 3128030275040482016ULL, 12679907336268182191ULL,
        5828687836466215698ULL};
    bool same = true;
    for (const uint64_t w : want)
        same = same && lcg.next() == w;
    c.chk("gi-ab LCG：固定种子 → 钉死的 6 个状态（MMIX 参数 + 写死种子）", same);

    const std::string first = bitsToString(giAbBalancedLeft(kGiAbSeed, 12, 6));
    const std::string again = bitsToString(giAbBalancedLeft(kGiAbSeed, 12, 6));
    c.chk("gi-ab 洗牌：同种子复现同一序列（答案键与配对图必须同一次随机化）", first == again, first);
    c.chk("gi-ab 洗牌：恰好 6 左（失衡 = 「猜多数」不经过眼睛就能拿高分）",
        std::count(first.begin(), first.end(), '1') == 6, first);
    c.chk("gi-ab 洗牌：不是恒等排列（111111000000 = 根本没洗）", first != "111111000000", first);
    c.chk("gi-ab 洗牌：本量具的洗牌结果被钉死（换种子 = 换一套题，要故意才改）",
        first == "011001110010", first);
    c.chk("gi-ab 洗牌：另一枚种子给出不同序列（洗牌真的吃种子）",
        bitsToString(giAbBalancedLeft(kGiAbSeed + 1, 12, 6)) != first);
    c.chk("gi-ab 洗牌：leftTrue > count 抛（无解不是「少给几个」）",
        throwsStd([] { (void)giAbBalancedLeft(kGiAbSeed, 12, 13); }));
    GiAbLcg z(kGiAbSeed);
    c.chk("gi-ab LCG.below(0) 抛（静默返回 0 会把洗牌变成恒等）", throwsStd([&z] { z.below(0); }));
}

// ── 计分闭式 ──────────────────────────────────────────────────────────────────

void checkGiAbScoreMath(Checker& c)
{
    // Wilson：两条独立路径对拍（闭式表达式 vs 求根公式）。
    for (double h : {0.0, 3.0, 6.0, 10.0, 11.0, 12.0}) {
        const auto w = giAbWilson(h, 12.0);
        const auto q = wilsonByQuadraticRoots(h, 12.0);
        c.chk("gi-ab Wilson：闭式与二次方程求根两条路径一致",
            std::abs(w[0] - q[0]) < kAbs1e12 && std::abs(w[1] - q[1]) < kAbs1e12,
            std::to_string(h));
        c.chk("gi-ab Wilson：端点落在 [0,1] 且下界 ≤ 命中率 ≤ 上界",
            w[0] >= -1e-15 && w[1] <= 1.0 + 1e-15 && w[0] <= h / 12.0 + 1e-12
                && h / 12.0 <= w[1] + 1e-12,
            std::to_string(h));
    }
    const auto w6 = giAbWilson(6.0, 12.0);
    c.chk("gi-ab Wilson：6/12 端点钉死（p̂=0.5 时区间对 0.5 对称）",
        std::abs(w6[0] - 0.253781597633706) < kAbs1e12
            && std::abs(w6[1] - 0.746218402366294) < kAbs1e12,
        std::to_string(w6[0]) + "/" + std::to_string(w6[1]));
    const auto w10 = giAbWilson(10.0, 12.0);
    c.chk("gi-ab Wilson：10/12 下界 0.5520（任务单参照的「约 0.55」）",
        std::abs(w10[0] - 0.55196913774702649) < kAbs1e12, std::to_string(w10[0]));
    const auto w12 = giAbWilson(12.0, 12.0);
    c.chk("gi-ab Wilson：12/12 = [0.75751, 1]（**不是** 0.05^(1/12)=0.77908，两个数问的不是"
          "同一件事：前者是得分区间下端，后者是精确检验的临界 p）",
        std::abs(w12[0] - 0.75750599334475888) < kAbs1e12 && std::abs(w12[1] - 1.0) < kAbs1e12,
        std::to_string(w12[0]));

    // 精确 p：整数分子 / 2^n，全部是**精确分数**（不是「≈」）。
    c.chk("gi-ab 精确 p：12/12 == 1/4096", giAbExactBinomialP(12.0, 12.0) == 1.0 / 4096.0);
    c.chk("gi-ab 精确 p：11/12 == 13/4096（C(12,11)+C(12,12) = 12+1）",
        giAbExactBinomialP(11.0, 12.0) == 13.0 / 4096.0);
    c.chk("gi-ab 精确 p：6/12 == 2510/4096 = 0.6128（含 h 的上尾 ⟹ **不是** 0.5）",
        giAbExactBinomialP(6.0, 12.0) == 2510.0 / 4096.0);
    c.chk("gi-ab 精确 p：0/12 == 1（一次没中也算「≥ 0」）",
        giAbExactBinomialP(0.0, 12.0) == 1.0);
    bool mono = true;
    for (double h = 1.0; h <= 12.0; ++h)
        mono = mono && giAbExactBinomialP(h, 12.0) <= giAbExactBinomialP(h - 1.0, 12.0);
    c.chk("gi-ab 精确 p：对 h 单调不增", mono);
    c.chk("gi-ab 精确 p：hits > total 抛", throwsStd([] { (void)giAbExactBinomialP(13.0, 12.0); }));
    c.chk("gi-ab 精确 p：n > 60 抛（2^61 起 uint64 装不下分母，不装「还是精确值」）",
        throwsStd([] { (void)giAbExactBinomialP(61.0, 61.0); }));

    // 对偶下界：h=n 的闭式 + 单调 + 零命中 + 定义性核对。
    const double lo12 = giAbExactOneSidedLower(12.0, 12.0);
    c.chk("gi-ab 对偶下界：12/12 == 0.05^(1/12)（P(X≥n|p)=p^n 的闭式）",
        std::abs(lo12 - std::pow(0.05, 1.0 / 12.0)) < 1e-12, std::to_string(lo12));
    c.chk("gi-ab 对偶下界：闭式的定义性核对 lo^12 == 0.05",
        std::abs(std::pow(lo12, 12.0) - 0.05) < 1e-12, std::to_string(std::pow(lo12, 12.0)));
    c.chk("gi-ab 对偶下界：0/12 == 0（零命中没有任何下界信息）",
        giAbExactOneSidedLower(0.0, 12.0) == 0.0);
    c.chk("gi-ab 对偶下界：对 h 单调不减",
        giAbExactOneSidedLower(10.0, 12.0) > giAbExactOneSidedLower(9.0, 12.0)
            && giAbExactOneSidedLower(12.0, 12.0) > giAbExactOneSidedLower(11.0, 12.0));
    // 定义性核对（比钉一个数强）：下界的**定义**就是 `P(X ≥ h | n, lo) = 0.05`。
    // 尾概率在这里用另一条路径算（帕斯卡三角自己的组合数表），与被测的二分/累加不共享实现。
    for (int h = 9; h <= 12; ++h) {
        const double lo = giAbExactOneSidedLower(static_cast<double>(h), 12.0);
        const double tail = tailAt(lo, 12, h);
        c.chk("gi-ab 对偶下界：定义性核对 P(X≥h | 12, lo) = 0.05（二分的收敛证据）",
            std::abs(tail - 0.05) < 1e-9,
            "h=" + std::to_string(h) + " lo=" + std::to_string(lo) + " tail=" + std::to_string(tail));
    }

    // 并排几何 + 命中判据真值表。
    c.chk("gi-ab 并排宽度 == 2W + 缝宽（4）", giAbPairCanvasWidth(1280) == 2564
        && kGiAbSeamPx == 4 && giAbPairCanvasWidth(640) == 2 * 640 + kGiAbSeamPx);
    c.chk("gi-ab 命中真值表：GT 在左 ⟹ 答 L 中；GT 在右 ⟹ 答 R 中",
        giAbAnswerHits(true, 'L') && !giAbAnswerHits(true, 'R') && giAbAnswerHits(false, 'R')
            && !giAbAnswerHits(false, 'L'));

    // 表格补白按**显示列**（中文 2 列 / ASCII 1 列）：`%-Ns` 数的是字节，中文表头会与数据错开。
    c.chk("gi-ab 补白：ASCII 按 1 列", giAbPadCells("pair", 6) == "pair  ");
    c.chk("gi-ab 补白：两个汉字算 2 列（字节 6、显示 4 ⟹ 只补 2 个空格）",
        giAbPadCells("你答", 6) == "你答  ");
    c.chk("gi-ab 补白：中英混排「真值(GT 在)」= 11 列（括号与空格各 1、汉字各 2）",
        giAbPadCells("真值(GT 在)", 13) == "真值(GT 在)  ");
    c.chk("gi-ab 补白：✓ 按 1 列（当 2 列会把整张表往右推，正是本函数要修的错）",
        giAbPadCells("✓", 4) == "✓   ");
    c.chk("gi-ab 补白：已经够宽就原样返回（不截断，宁可撑开也不许把读数切掉）",
        giAbPadCells("差异像素占比", 3) == "差异像素占比" && giAbPadCells("", 3) == "   ");
}

// ── 作答解析 ──────────────────────────────────────────────────────────────────

void checkGiAbAnswers(Checker& c)
{
    std::vector<char> sides = answerBuffer();
    std::string why;
    c.chk("gi-ab 作答：12 行合法输入被接受", parsesOk(legalAnswers(), sides, why), why);
    c.chk("gi-ab 作答：逐对落到正确的下标上（1 L / 2 R / … / 12 R）",
        sides.size() == kGiAbPoseCount && sides[0] == 'L' && sides[1] == 'R' && sides[11] == 'R');

    std::string lower = legalAnswers();
    for (auto& ch : lower)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    c.chk("gi-ab 作答：大小写不敏感", parsesOk(lower, sides, why), why);
    // 头部两行带空白与空行（覆盖 1、2 两对），尾部从第 3 对起 —— 拼起来仍是完整 12 行。
    c.chk("gi-ab 作答：空行与行尾空白跳过（不算缺对也不算非法行）",
        parsesOk("\n  1 L  \n\n\t2 R\t\n" + dropLines(legalAnswers(), 2), sides, why), why);

    const std::string missing = dropLines(legalAnswers(), 1);  // 去掉「1 L」那一行
    why.clear();
    c.chk("gi-ab 作答：缺对必须拒（分母悄悄变了 = 命中率与 CI 一起错）",
        !parseGiAbAnswers(missing, kGiAbPoseCount, sides, why));
    c.chk("gi-ab 作答：缺对要点名是哪一对", why.find("缺对") != std::string::npos
        && why.find("第 1 对") != std::string::npos, why);

    std::string dup = legalAnswers();
    dup += "3 L\n";
    why.clear();
    c.chk("gi-ab 作答：重复作答必须拒", !parseGiAbAnswers(dup, kGiAbPoseCount, sides, why));
    c.chk("gi-ab 作答：重复要点名是第几对", why.find("答了两次") != std::string::npos
        && why.find("3") != std::string::npos, why);

    const std::string tail = dropLines(legalAnswers(), 1);
    const std::string badLetter = "1 X\n" + tail;
    why.clear();
    c.chk("gi-ab 作答：非法字母必须拒", !parseGiAbAnswers(badLetter, kGiAbPoseCount, sides, why));
    c.chk("gi-ab 作答：非法字母要点名第几行", why.find("第 1 行") != std::string::npos
        && why.find("X") != std::string::npos, why);

    c.chk("gi-ab 作答：序号越界（0 与 13）都拒",
        !parseGiAbAnswers("0 L\n" + tail, kGiAbPoseCount, sides, why)
            && !parseGiAbAnswers("13 L\n" + tail, kGiAbPoseCount, sides, why));
    c.chk("gi-ab 作答：一行三段拒（「1 L 因为好看」不是合法行）",
        !parseGiAbAnswers("1 L 因为\n" + tail, kGiAbPoseCount, sides, why));
    c.chk("gi-ab 作答：序号不是数字拒（**返回 false 而不是抛 stoul**——异常会打断整条自检）",
        !parseGiAbAnswers("a L\n" + tail, kGiAbPoseCount, sides, why)
            && why.find("第 1 行") != std::string::npos,
        why);
    c.chk("gi-ab 作答：空文件 = 12 对全缺，必须拒而不是「0 命中率」",
        !parseGiAbAnswers("", kGiAbPoseCount, sides, why) && why.find("缺对") != std::string::npos,
        why);
}

// ── 机位表 ────────────────────────────────────────────────────────────────────

void checkGiAbPoses(Checker& c)
{
    const auto& poses = giAbPoses();
    c.chk("gi-ab 机位表：恰好 12 条（= 配对图张数 = 答案行数）", poses.size() == kGiAbPoseCount,
        std::to_string(poses.size()));
    c.chk("gi-ab 机位表：fov 写死 45（与 camera.lua 对账，RPC 必带）", kGiAbFovDegrees == 45.0);

    // 独立第二实现：long double + 另一条弧度换算路径（÷180 再 ×π，而不是 ×(π/180)）。
    const long double pi = std::acos(-1.0L);
    const std::array<long double, 3> center
        = {0.14L, 0.12L, 0.02L};  // 与 kGiAbSceneCenter 同一事实的第二次书写（对账用）
    const double wantAz[12] = {10, 70, 130, 190, 250, 310, 40, 100, 160, 220, 280, 340};
    bool orbitOk = true;
    bool targetOk = true;
    bool radiusOk = true;
    bool azOk = true;
    double worst = 0.0;
    for (size_t i = 0; i < poses.size(); ++i) {
        const GiAbPose& p = poses[i];
        const long double rad = static_cast<long double>(p.azDeg) / 180.0L * pi;
        const long double x = center[0] + static_cast<long double>(p.radius) * std::cos(rad);
        const long double z = center[2] + static_cast<long double>(p.radius) * std::sin(rad);
        worst = std::max(worst, static_cast<double>(
                          std::max(std::abs(x - p.position[0]), std::abs(z - p.position[2]))));
        orbitOk = orbitOk && std::abs(x - p.position[0]) < kAbs1e9 && p.position[1] == p.y
            && std::abs(z - p.position[2]) < kAbs1e9;
        targetOk = targetOk && std::abs(p.target[0] - kGiAbSceneCenter[0]) < kAbs1e9
            && p.target[1] == p.targetY
            && std::abs(p.target[2] - kGiAbSceneCenter[2]) < kAbs1e9;
        // 与公式无关的几何不变量：相机到圆心（xz 平面）的距离必须恰是 r。
        const double dx = p.position[0] - kGiAbSceneCenter[0];
        const double dz = p.position[2] - kGiAbSceneCenter[2];
        radiusOk = radiusOk && std::abs(std::sqrt(dx * dx + dz * dz) - p.radius) < kAbs1e9;
        azOk = azOk && p.azDeg == wantAz[i];
    }
    c.chk("gi-ab 机位表：每条 position 与 orbit 公式一致（±1e-9，两套独立编码互对账）", orbitOk,
        "最大偏差 " + std::to_string(worst));
    c.chk("gi-ab 机位表：target = (C.x, targetY, C.z)（12 条都盯着场景中心的铅垂线）", targetOk);
    c.chk("gi-ab 机位表：相机到场景中心的水平距离 == radius（与公式写法无关的不变量）", radiusOk);
    c.chk("gi-ab 机位表：方位角序列被钉死（10/70/…/340，改取景要连表一起改）", azOk);
    std::vector<std::array<double, 3>> uniq;
    for (const auto& p : poses)
        uniq.push_back(p.position);
    std::sort(uniq.begin(), uniq.end());
    c.chk("gi-ab 机位表：12 个机位两两不同（重复机位 = 12 对里有重复题）",
        std::unique(uniq.begin(), uniq.end()) == uniq.end());
    c.chk("gi-ab 机位表：giAbOrbit 与写死的圆心一致（改圆心必须连表一起改）",
        std::abs(giAbOrbit(0.0, 1.0, 0.0)[0] - (kGiAbSceneCenter[0] + 1.0)) < kAbs1e12
            && giAbOrbit(0.0, 1.0, 0.0)[1] == 0.0
            && std::abs(giAbOrbit(0.0, 1.0, 0.0)[2] - kGiAbSceneCenter[2]) < kAbs1e12);
}

// ── 挂号完整性 ────────────────────────────────────────────────────────────────

void checkGiAbRegistration(Checker& c)
{
    for (const char* name : {"gi-ab-pairs", "gi-ab-arms"}) {
        bool found = false;
        for (const auto& j : registeredJudgments())
            found = found || std::string(j.name) == name;
        c.chk("gi-ab 判据已挂号进注册表（`imgqa check` 才列得出来）", found, name);
    }
    for (const char* cmd : {"gi-ab", "gi-ab-score"}) {
        const SubcommandSpec* spec = findSubcommand(cmd);
        c.chk("gi-ab 子命令在 CLI 注册表里", spec != nullptr, cmd);
        // 无 flag 是设计：配置目录、机位表、种子、阈值都是量具的组成部分（可调 = 可被调绿）。
        c.chk("gi-ab 子命令仍无 flag", spec != nullptr && spec->flags.empty(), cmd);
    }
}

void checkGiAbAll(Checker& c)
{
    checkGiAbLcg(c);
    checkGiAbScoreMath(c);
    checkGiAbAnswers(c);
    checkGiAbPoses(c);
    checkGiAbRegistration(c);
    // 要落盘/读盘的那两半（交付物往返 + 冻结配置语义的读盘变异）在另一个 TU，见本文件头注
    // 「刀切在哪」。顺序 = 打印顺序：先算子后磁盘，红了先怀疑数而不是先怀疑盘。
    checkGiAbDiskAll(c);
}

}  // namespace Knodax::imgqa
