// gi_ab_math.cpp —— 2AFC 纯算子层的实现（缝与红线 → gi_ab_math.h）。
#include "gi_ab_math.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <sstream>
#include <stdexcept>

namespace Knodax::imgqa {
namespace {

// Knuth MMIX 的 LCG 参数（64 位回绕 = 模 2^64，无符号溢出是**定义行为**，不是 UB）。
constexpr uint64_t kLcgMul = 6364136223846793005ULL;
constexpr uint64_t kLcgInc = 1442695040888963407ULL;

/// C(n, k) 的精确整数值（递推 C(n,k) = C(n,k−1)·(n−k+1)/k，每步整除）。
/// n ≤ 60 时最大 C(60,30) = 1.18e17 < 2^64；调用侧的 n 上限由 `giAbExactBinomialP` 把。
uint64_t binomExact(uint32_t n, uint32_t k)
{
    if (k > n)
        return 0;
    uint64_t acc = 1;
    for (uint32_t i = 1; i <= k; ++i)
        acc = acc * (n - i + 1) / i;
    return acc;
}

/// `P(X ≥ h | n, p)`（一般 p 的上尾，二项展开逐项求和）。n ≤ 60、p ∈ [0,1]。
/// 与 `giAbExactBinomialP` 的**p=1/2 整数版**不是同一条路：那条要精确到最后一位（自检钉
/// 精确分数），这条只要单调 + 单根可定位（给二分用），两者互为独立核对。
double binomUpperTail(double p, uint32_t n, uint32_t h)
{
    const double q = 1.0 - p;
    double sum = 0.0;
    for (uint32_t k = h; k <= n; ++k)
        sum += static_cast<double>(binomExact(n, k)) * std::pow(p, static_cast<double>(k))
            * std::pow(q, static_cast<double>(n - k));
    return sum;
}

std::string trimBoth(const std::string& s)
{
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
        return {};
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

/// 一行 → (1 基序号, 'L'|'R')。任何不成立写 `why`（**带行号与原文**）并返回 false。
bool answerToken(const std::string& trimmed, size_t lineno, uint32_t count, uint32_t& index,
    char& side, std::string& why)
{
    std::istringstream ss(trimmed);
    std::string a;
    std::string b;
    if (!(ss >> a >> b) || !(ss >> std::ws).eof()) {
        why = "第 " + std::to_string(lineno) + " 行 `" + trimmed
            + "` 不是「<序号> <L|R>」两段（多一段/少一段都算）";
        return false;
    }
    // 🔴 先验「全是数字」再转，而不是 `std::stoul` 包 try：本函数的契约是**返回 false + 点名**
    //   （调用侧据此 rc=3），异常穿出去就变成 main 的兜底 catch，报的是「stoul」这种指错人的话
    //   （实测：作答写「a L」时整条 selftest 被一条未捕获的 invalid_argument 打断）。
    if (a.find_first_not_of("0123456789") != std::string::npos) {
        why = "第 " + std::to_string(lineno) + " 行的序号 `" + a + "` 不是 1.."
            + std::to_string(count) + " 的整数";
        return false;
    }
    const unsigned long raw = std::stoul(a);
    if (raw == 0 || raw > count) {
        why = "第 " + std::to_string(lineno) + " 行的序号 `" + a + "` 不是 1.."
            + std::to_string(count) + " 的整数";
        return false;
    }
    const char up = static_cast<char>(std::toupper(static_cast<unsigned char>(b[0])));
    if (b.size() != 1 || (up != 'L' && up != 'R')) {
        why = "第 " + std::to_string(lineno) + " 行的答案 `" + b + "` 不是 L 或 R（大小写不敏感）";
        return false;
    }
    index = static_cast<uint32_t>(raw);
    side = up;
    return true;
}

/// 每一对都必须有答案：缺哪几对逐对点名（分母悄悄变了 = 命中率与 CI 一起错）。
bool requireAllAnswered(const std::vector<char>& sides, std::string& why)
{
    std::string missing;
    for (size_t i = 0; i < sides.size(); ++i)
        if (sides[i] == '\0')
            missing += (missing.empty() ? "" : ", ") + std::to_string(i + 1);
    if (missing.empty())
        return true;
    why = "缺对：第 " + missing + " 对没有答案（共需 " + std::to_string(sides.size())
        + " 行，一行一对，缺哪对补哪对）";
    return false;
}

/// 二分求 `P(X ≥ h | n, p) = alpha` 的根。上尾对 p 严格单调（0<h≤n 时从 0 增到 1）⟹ 唯一根。
double bisectLowerTail(double alpha, uint32_t n, uint32_t h)
{
    double lo = 0.0;
    double hi = 1.0;
    for (int it = 0; it < 200 && hi - lo > 1e-16; ++it) {
        const double mid = 0.5 * (lo + hi);
        if (binomUpperTail(mid, n, h) < alpha)
            lo = mid;
        else
            hi = mid;
    }
    return 0.5 * (lo + hi);
}

}  // namespace

uint64_t GiAbLcg::next()
{
    state_ = state_ * kLcgMul + kLcgInc;
    return state_;
}

uint32_t GiAbLcg::below(uint32_t bound)
{
    if (bound == 0)
        throw std::runtime_error("gi-ab: LCG.below(0) 无定义（返回 0 会把洗牌变成恒等）");
    // 高 32 位：LCG 的低比特周期短，理由见头注。
    return static_cast<uint32_t>(next() >> 32) % bound;
}

std::vector<bool> giAbBalancedLeft(uint64_t seed, uint32_t count, uint32_t leftTrue)
{
    if (leftTrue > count)
        throw std::runtime_error("gi-ab: 要 " + std::to_string(leftTrue) + " 左 > 机位数 "
            + std::to_string(count) + "（平衡随机化无解，不是「少给几个」）");
    std::vector<bool> gtLeft(count, false);
    for (uint32_t i = 0; i < leftTrue; ++i)
        gtLeft[i] = true;
    GiAbLcg lcg(seed);
    // Fisher–Yates（从尾到头，每步在 [0, i] 里取一个）：唯一「每个排列等概率」的原地洗法。
    // ⚠ 三步交换而不是 `std::swap`：`vector<bool>` 的元素是代理引用（`_Bit_reference`），
    //   不是 `bool&`，`std::swap` 两条重载都吃不到（实测编译错误）。代理引用还会把
    //   `auto x = v[i]` 变成代理对象，故这里连读都显式落成 `bool`。
    for (uint32_t i = count; i > 1; --i) {
        const uint32_t j = lcg.below(i);
        const bool tail = gtLeft[i - 1];
        const bool pick = gtLeft[j];
        gtLeft[i - 1] = pick;
        gtLeft[j] = tail;
    }
    return gtLeft;
}

std::array<double, 2> giAbWilson(double hits, double total)
{
    if (!(total > 0.0))
        throw std::runtime_error("gi-ab: Wilson 区间的总数必须 > 0");
    if (hits < 0.0 || hits > total)
        throw std::runtime_error("gi-ab: 命中数 " + std::to_string(hits) + " 不在 [0, "
            + std::to_string(total) + "]");
    const double z2 = kGiAbZ95 * kGiAbZ95;
    const double ph = hits / total;
    const double denom = 1.0 + z2 / total;
    const double center = (ph + z2 / (2.0 * total)) / denom;
    const double half = kGiAbZ95 / denom
        * std::sqrt(ph * (1.0 - ph) / total + z2 / (4.0 * total * total));
    return {center - half, center + half};
}

double giAbExactBinomialP(double hits, double total)
{
    if (!(total > 0.0) || total != std::floor(total))
        throw std::runtime_error("gi-ab: 二项检验的总数必须是正整数");
    if (hits < 0.0 || hits > total || hits != std::floor(hits))
        throw std::runtime_error("gi-ab: 命中数必须是 [0, 总数] 内的整数");
    const auto n = static_cast<uint32_t>(total);
    const auto h = static_cast<uint32_t>(hits);
    if (n > 60)
        throw std::runtime_error("gi-ab: 精确二项只做到 n ≤ 60（2^61 起 uint64 装不下分母，"
            "再往上「还是精确值」就只剩注释在说了）");
    uint64_t num = 0;
    for (uint32_t k = h; k <= n; ++k)
        num += binomExact(n, k);
    // 分母 = 2^n：ldexp 给精确的 2 的幂，除法在 n ≤ 60 时对分子（< 2^n）也是精确的。
    return static_cast<double>(num) / std::ldexp(1.0, static_cast<int>(n));
}

double giAbExactOneSidedLower(double hits, double total)
{
    if (!(total > 0.0) || total != std::floor(total))
        throw std::runtime_error("gi-ab: 对偶下界的总数必须是正整数");
    if (hits < 0.0 || hits > total || hits != std::floor(hits))
        throw std::runtime_error("gi-ab: 对偶下界的命中数必须是 [0, 总数] 内的整数");
    const auto n = static_cast<uint32_t>(total);
    const auto h = static_cast<uint32_t>(hits);
    if (h == 0)
        return 0.0;  // 零命中 ⟹ 单侧检验没有任何下界信息，0 是唯一诚实的答案
    if (n > 60)
        throw std::runtime_error("gi-ab: 对偶下界同样只做到 n ≤ 60（与精确 p 值同一条界）");
    return bisectLowerTail(1.0 - kGiAbConfidence, n, h);
}

int giAbPairCanvasWidth(int sideWidth)
{
    return 2 * sideWidth + kGiAbSeamPx;
}

bool parseGiAbAnswers(const std::string& text, uint32_t count, std::vector<char>& sides,
    std::string& why)
{
    sides.assign(count, '\0');
    std::istringstream in(text);
    std::string line;
    for (size_t lineno = 1; std::getline(in, line); ++lineno) {
        const std::string trimmed = trimBoth(line);
        if (trimmed.empty())
            continue;
        uint32_t index = 0;
        char side = '\0';
        if (!answerToken(trimmed, lineno, count, index, side, why))
            return false;
        if (sides[index - 1] != '\0') {
            why = "第 " + std::to_string(index) + " 对答了两次（先 " + sides[index - 1]
                + "，又 " + side + "）——一行一对，改哪对改哪行";
            return false;
        }
        sides[index - 1] = side;
    }
    return requireAllAnswered(sides, why);
}

bool giAbAnswerHits(bool gtOnLeft, char answer)
{
    return (answer == 'L') == gtOnLeft;
}

namespace {

/// UTF-8 首字节 → 该码点的字节数（非法首字节按 1 处理：宁可少算宽度也不许越界读）。
size_t utf8SequenceLength(unsigned char b)
{
    if (b < 0x80)
        return 1;
    if ((b & 0xE0) == 0xC0)
        return 2;
    if ((b & 0xF0) == 0xE0)
        return 3;
    if ((b & 0xF8) == 0xF0)
        return 4;
    return 1;
}

/// 码点 → 终端显示列数（East Asian Wide/Fullwidth = 2，其余 1）。
/// 区段表取常用的一份：CJK 与标点（含「」）、假名、韩文、全角形式、私用区外的扩展 A/B。
/// ⚠ 刻意**不含** U+2700 段（✓ ✗ 这些 dingbat 在多数终端占 1 列）与 U+2190 段（⟹ 同理）——
///   把它们当 2 列会把表格往右推，正是本函数要修的那个错。
int displayCells(uint32_t cp)
{
    const bool wide = (cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0x303E)
        || (cp >= 0x3041 && cp <= 0x33FF) || (cp >= 0x3400 && cp <= 0x4DBF)
        || (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0xA000 && cp <= 0xA4CF)
        || (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF)
        || (cp >= 0xFE30 && cp <= 0xFE4F) || (cp >= 0xFF00 && cp <= 0xFF60)
        || (cp >= 0xFFE0 && cp <= 0xFFE6) || cp >= 0x20000;
    return wide ? 2 : 1;
}

/// 逐个 UTF-8 码点求显示列宽之和。
int displayWidth(const std::string& text)
{
    int cells = 0;
    for (size_t i = 0; i < text.size();) {
        const auto b = static_cast<unsigned char>(text[i]);
        const size_t len = utf8SequenceLength(b);
        uint32_t cp = b & (0xFFu >> (len < 5 ? len + 1 : 0));
        for (size_t k = 1; k < len && i + k < text.size(); ++k)
            cp = (cp << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3Fu);
        cells += displayCells(cp);
        i += len;
    }
    return cells;
}

}  // namespace

std::string giAbPadCells(const std::string& text, int cells)
{
    const int w = displayWidth(text);
    return w >= cells ? text : text + std::string(static_cast<size_t>(cells - w), ' ');
}

}  // namespace Knodax::imgqa
