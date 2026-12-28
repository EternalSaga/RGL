// rtgi_grid_inject.cpp —— `rtgi-grid` 的**反半注入器**（RTGI 批 2 刀 5，§1.11.3 的"必须红"半边）。
//
// 在落盘 cells 的**字节**上注入错值（不走引擎——那是改被测方），断言判据必须红且红在
// "哪个探针、哪个系数"。刀 4b-1 的实测教训照收：只钉正半时把容差放宽成固定大数 ⟹ 正半
// 该红不红（PASS）；注入器坏了会一路绿灯 ⟹ 每条注入自带"字节确实改了 + 判据恰红在预期
// 格 + 归因点名系数/通道"的三重断言，外加一条"恒等注入必须被识破"的常驻自检。
//
// 四条注入各抓一类做坏：
//  · CoeffBump   —— 单系数挪出容差：判据逐格比较真的在比这一格（不是只比聚合量）。
//  · DcSignFlip  —— DC 翻号：l=0 的**符号**承重（"取绝对值比"这类做坏会在这里红）。
//  · ProbeZero   —— 整探针置零：判据是逐探针的，不是"网格平均一下差不多就行"。
//  · ProbeSwap   —— 两探针互换：格点序承重（x/y/z 换序、row-major 写反这类"网格整体看着
//     像对的"的形态，只有逐格对拍抓得到——刀 4b-1「对账伙伴模块判据必须钉序/映射」的同族）。
//
// 🔴 注入幅度 = 40×`rtgiGridTightTol`（rtgi_grid.h 里的**唯一**容差公式，比较算子与注入器
// 共用同一份）。两边各写一遍就会漂，而"注入 40×tol 必然越界"这条性质完全依赖同一个数；
// 选格的门槛（"这一格够不够大，值得注入"）也从同一个 tol 推，不写 0.01 这类场景常数。

#include "rtgi_grid.h"

#include <cmath>
#include <cstring>
#include <stdexcept>

namespace Knodax::imgqa {
namespace {

/// 从字节流读一个 float32（小端；x86-64/ARM 均 LE，同 rtgi_hits.h 的读盘口径）。
float readF32(const std::vector<uint8_t>& b, size_t byte)
{
    float v = 0.0f;
    std::memcpy(&v, b.data() + byte, 4);
    return v;
}

void writeF32(std::vector<uint8_t>& b, size_t byte, float v)
{
    std::memcpy(b.data() + byte, &v, 4);
}

/// 一条 cell 里 |值| 最大的分量下标（0..26）；同值取最靠前者（确定性，无随机）。
size_t maxAbsField(const std::vector<uint8_t>& b, size_t probe)
{
    size_t best = 0;
    double bestAbs = -1.0;
    for (size_t f = 0; f < kGridCellFloats; ++f) {
        const double a = std::abs(readF32(b, probe * kGridCellBytes + f * 4));
        if (a > bestAbs) {
            bestAbs = a;
            best = f;
        }
    }
    return best;
}

/// 一条 cell 的最大 |分量|（选格门槛的量尺）。
double maxAbsValue(const std::vector<uint8_t>& b, size_t probe)
{
    return std::abs(readF32(b, probe * kGridCellBytes + maxAbsField(b, probe)));
}

/// 选格 = 光栅序第一条满足谓词的探针（确定性）。找不到 = 抛（场景不满足反半前提是大声失败，
/// 不静默跳过——"注入器没靶"若被读成"反半过了"，本批的判据成对就只剩一半）。
size_t pickProbe(const std::vector<uint8_t>& bytes, double minMax, const char* what)
{
    const size_t probeCount = bytes.size() / kGridCellBytes;
    for (size_t p = 0; p < probeCount; ++p)
        if (maxAbsValue(bytes, p) > minMax)
            return p;
    throw std::runtime_error(std::string("rtgi-grid: 反半找不到可注入的探针（") + what
        + "）——场景不满足反半前提，大声失败不静默跳过");
}

}  // namespace

RtgiGridInjection rtgiGridInject(RtgiGridInjectKind kind, const std::vector<uint8_t>& cellsBytes,
    uint32_t probeCount, double raysPerProbe, double maxRadiance)
{
    if (cellsBytes.size() != static_cast<size_t>(probeCount) * kGridCellBytes)
        throw std::runtime_error("rtgi-grid: 注入器收到的 cells 长度与探针数互推失败");
    const double tol = rtgiGridTightTol(raysPerProbe, maxRadiance);
    const double minTarget = 40.0 * tol;  // 注入幅度与"这一格够大"的门槛同一个推导量
    RtgiGridInjection inj;
    inj.bytes = cellsBytes;
    switch (kind) {
        case RtgiGridInjectKind::CoeffBump: {
            const size_t p = pickProbe(cellsBytes, minTarget, "CoeffBump：全零网格");
            // 挑该探针**最大**的系数分量挪 +40×tol（挪最大者 ⟹ 方向不会与真值相消）。
            const size_t f = maxAbsField(cellsBytes, p);
            writeF32(inj.bytes, p * kGridCellBytes + f * 4,
                static_cast<float>(readF32(cellsBytes, p * kGridCellBytes + f * 4)
                    + minTarget));
            inj.probes = {static_cast<uint32_t>(p)};
            inj.coeff = static_cast<int>(f / 3);
            inj.channel = static_cast<int>(f % 3);
            break;
        }
        case RtgiGridInjectKind::DcSignFlip: {
            const size_t p = pickProbe(cellsBytes, minTarget, "DcSignFlip：没有 |DC-r| 够大的探针");
            writeF32(inj.bytes, p * kGridCellBytes,
                -readF32(cellsBytes, p * kGridCellBytes));  // c0r 翻号
            inj.probes = {static_cast<uint32_t>(p)};
            inj.coeff = 0;
            inj.channel = 0;
            break;
        }
        case RtgiGridInjectKind::ProbeZero: {
            const size_t p = pickProbe(cellsBytes, minTarget, "ProbeZero：全零网格");
            for (uint32_t f = 0; f < kGridCellFloats; ++f)
                writeF32(inj.bytes, p * kGridCellBytes + f * 4, 0.0f);
            inj.probes = {static_cast<uint32_t>(p)};
            inj.coeff = -1;  // 不限首个红系数（整格 27 个分量全被抹）
            inj.channel = -1;
            break;
        }
        case RtgiGridInjectKind::ProbeSwap: {
            // 取 L∞ 差**最大**的一对（不是"第一对字节不同"）：差只比容差大一点点的话，
            // 互换后 |cell_b − fromGpu_a| 可能落回容差内 ⟹ 反半"该红不红"是假红，
            // 而真值 = 这对探针本来就几乎相同、互换不构成错。差最大 ⟹ 判据红得有意义。
            size_t bestA = 0, bestB = 0;
            double bestDiff = -1.0;
            for (size_t a = 0; a < probeCount; ++a)
                for (size_t b = a + 1; b < probeCount; ++b) {
                    double d = 0.0;
                    for (size_t f = 0; f < kGridCellFloats; ++f)
                        d = std::max(d, std::abs(static_cast<double>(
                                  readF32(cellsBytes, a * kGridCellBytes + f * 4))
                            - static_cast<double>(readF32(cellsBytes, b * kGridCellBytes + f * 4))));
                    if (d > bestDiff) {
                        bestDiff = d;
                        bestA = a;
                        bestB = b;
                    }
                }
            if (bestDiff <= minTarget)
                throw std::runtime_error(
                    "rtgi-grid: 反半找不到差 > 40×容差的两枚探针（ProbeSwap，最大差 "
                    + std::to_string(bestDiff) + "，容差 " + std::to_string(tol)
                    + "）——网格退化，大声失败");
            uint8_t tmp[kGridCellBytes];
            std::memcpy(tmp, inj.bytes.data() + bestA * kGridCellBytes, kGridCellBytes);
            std::memcpy(inj.bytes.data() + bestA * kGridCellBytes,
                inj.bytes.data() + bestB * kGridCellBytes, kGridCellBytes);
            std::memcpy(inj.bytes.data() + bestB * kGridCellBytes, tmp, kGridCellBytes);
            inj.probes = {static_cast<uint32_t>(bestA), static_cast<uint32_t>(bestB)};
            inj.coeff = -1;
            inj.channel = -1;
            break;
        }
    }
    return inj;
}

bool rtgiGridInjectionChanged(const RtgiGridInjection& inj,
    const std::vector<uint8_t>& originalBytes)
{
    return inj.bytes != originalBytes;
}

}  // namespace Knodax::imgqa
