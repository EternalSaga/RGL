// selftest_ao_gt.cpp —— `ao-gt`（逐像素 SSAO AO vs GT 天空可见度）**纯判据层 + 挂号**自检。
//
// 另立 TU 的理由与 `selftest_readback.cpp` 同一条：这台仪器的改动缝（oct 解码 / 三线性 /
// 逐探针 AO 比值 / 分布统计 / 覆盖守卫）与既有仪器不同——之前没有一条判据拿「G-buffer 的
// 世界位置 + 法线」去寻址 GT 探针网格。跨 TU 只共享 `selftest.h` 的 Checker。
//
// ## 这几条钉的是「判据函数数的是我说的那个量」
//   ① oct 解码与编码闭式互逆（8 个方向，逐分量 1e-6）——折叠乘子写反会当场红。
//   ② 三线性：网格节点 1 个权重 1 / 单元中心 8 个 1/8 / 越界落在边界节点（权重用反会红）。
//   ③ 逐探针 AO：cells==unocc ⟹ 恰 1；unocc 的 l0 乘 2 ⟹ 恰 0.5；方向性 SH 场随法线单调。
//   ④ 分布统计：9 个已知 diff 的 p50/p95/mean 手算值 + 覆盖守卫剔除全零 unocc。
//   ⑤ **变异红线**：cells 与 unocc 对调 ⟹ 比值 >1 被 clamp 到 1 ⟹ GT AO 无变化 ⟹
//      `aoGtBothAlive` 必须红（纯函数层直接判，不启引擎）。
//   ⑥ 两条判据已挂号 + 子命令进 CLI 注册表且无 flag。
#include "selftest.h"

#include "ao_gt.h"
#include "cli.h"
#include "imgqa.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

std::array<double, 3> unit(double x, double y, double z)
{
    const double len = std::sqrt(x * x + y * y + z * z);
    return {x / len, y / len, z / len};
}

/// 造一枚 SH cell：`c0` = 常数项（三通道同值），`c1y` = l1 的 y 分量。
std::vector<float> makeCell(float c0, float c1y)
{
    std::vector<float> cell(27, 0.0f);
    for (int ch = 0; ch < 3; ++ch) {
        cell[static_cast<size_t>(ch)] = c0;         // l=0
        cell[static_cast<size_t>(3 + ch)] = c1y;    // l=1 的 y
    }
    return cell;
}

double probeAo(const std::vector<float>& occ, const std::vector<float>& unocc,
    const double n[3])
{
    double ao = 0.0;
    double mean = 0.0;
    if (!aoGtProbeAo(occ.data(), unocc.data(), n, ao, mean))
        return std::nan("");
    return ao;
}

}  // namespace

void testAoGtOct(Checker& c)
{
    // 8 个方向（立方体角），归一化后编码 → 解码。走浮点核：int16 会混入 1/32767 量化，
    // 1e-6 的判据就不可证（int16 版本的量化另由 readback J2 的投影锚钉住）。
    const double dirs[8][3] = {{1, 1, 1}, {1, 1, -1}, {1, -1, 1}, {1, -1, -1}, {-1, 1, 1},
        {-1, 1, -1}, {-1, -1, 1}, {-1, -1, -1}};
    for (size_t i = 0; i < 8; ++i) {
        const auto n = unit(dirs[i][0], dirs[i][1], dirs[i][2]);
        double e[2];
        octEncode(n.data(), e);
        double back[3];
        octDecodeD(e, back);
        const double err = std::max({std::abs(back[0] - n[0]), std::abs(back[1] - n[1]),
            std::abs(back[2] - n[2])});
        c.chk("ao-gt oct：编码→解码逐分量 ≤ 1e-6", err <= 1e-6,
            "dir " + std::to_string(i) + " err=" + std::to_string(err));
    }
    // 赤道带 z ≈ 0⁻：折叠乘子写成 −signNotZero 会把法线翻到对角象限（scene.slang 记录过
    // 这次勘误）。取 e=(0.6,-0.6)，解码后 x/y 符号必须保持。
    double back[3];
    const double e[2] = {0.6, -0.6};
    octDecodeD(e, back);
    c.chk("ao-gt oct：z<0 半区折叠保持 x/y 符号（−signNotZero 写反会红）",
        back[0] > 0.0 && back[1] < 0.0,
        std::to_string(back[0]) + "," + std::to_string(back[1]));
}

void testAoGtTrilinear(Checker& c)
{
    ProbeGrid g;
    for (int a = 0; a < 3; ++a) {
        g.aabbMin[a] = 0.0;
        g.aabbMax[a] = 3.0;
        g.res[a] = 4;
    }
    {
        // 探针取格单元中心：AABB [0,3] / res=4 ⇒ 中心 0.375,1.125,1.875,2.625。
        const double p[3] = {1.125, 1.875, 2.625};  // 恰在格心 (1,2,3)
        const auto t = trilinearAt(p, g);
        double sum = 0.0;
        int node = -1;
        for (int i = 0; i < 8; ++i) {
            sum += t.w[i];
            if (t.w[i] == 1.0)
                node = i;
        }
        c.chk("ao-gt 三线性：格心权重恰为 1 个 1 / 7 个 0",
            sum == 1.0 && node >= 0 && t.idx[node][0] == 1 && t.idx[node][1] == 2
                && t.idx[node][2] == 3);
    }
    {
        const double p[3] = {1.5, 1.5, 1.5};  // 单元中心
        const auto t = trilinearAt(p, g);
        bool allEighth = true;
        for (int i = 0; i < 8; ++i)
            allEighth = allEighth && std::abs(t.w[i] - 0.125) < 1e-12
                && t.idx[i][0] >= 1 && t.idx[i][0] <= 2;
        c.chk("ao-gt 三线性：单元中心 = 8 个 1/8", allEighth);
    }
    {
        const double lo[3] = {-5.0, -5.0, -5.0};
        const auto t = trilinearAt(lo, g);
        c.chk("ao-gt 三线性：越界低位钳到边界节点", t.w[0] == 1.0 && t.idx[0][0] == 0
                && t.idx[0][1] == 0 && t.idx[0][2] == 0);
    }
    {
        const double hi[3] = {99.0, 99.0, 99.0};
        const auto t = trilinearAt(hi, g);
        c.chk("ao-gt 三线性：越界高位钳到边界节点", t.w[7] == 1.0 && t.idx[7][0] == 3
                && t.idx[7][1] == 3 && t.idx[7][2] == 3);
    }
}

void testAoGtProbeAo(Checker& c)
{
    const auto occ1 = makeCell(1.0f, 0.0f);
    const auto unocc1 = makeCell(1.0f, 0.0f);
    const auto nUpArr = unit(0, 1, 0);
    const double* nUp = nUpArr.data();
    c.chk("ao-gt 探针 AO：cells == unocc ⟹ 恰 1", std::abs(probeAo(occ1, unocc1, nUp) - 1.0) < 1e-12);

    const auto unocc2 = makeCell(2.0f, 0.0f);
    c.chk("ao-gt 探针 AO：unocc 的 l0 乘 2 ⟹ 恰 0.5",
        std::abs(probeAo(occ1, unocc2, nUp) - 0.5) < 1e-12);

    const auto zero = std::vector<float>(27, 0.0f);
    double ao = 0.0, mean = 0.0;
    c.chk("ao-gt 覆盖守卫：E_unocc RGB 均值 ≤ 1e-6 ⟹ 探针不可用（不拿比值当读数）",
        !aoGtProbeAo(occ1.data(), zero.data(), nUp, ao, mean));

    auto nanCell = occ1;
    nanCell[0] = std::nanf("");
    c.chk("ao-gt 探针 AO：辐照度出现 NaN ⟹ 不可用",
        !aoGtProbeAo(nanCell.data(), unocc1.data(), nUp, ao, mean));

    // 方向性 SH 场：unocc 比 occ 多一份「+y 方向的非负辐亮度」，比值随 n.y 增大而下降。
    const auto occ = makeCell(1.0f, 0.0f);
    const auto unocc = makeCell(1.0f, 0.5f);
    double prev = 2.0;
    bool mono = true;
    for (int i = 0; i < 21; ++i) {
        const double ny = -1.0 + 0.1 * static_cast<double>(i);
        const auto n = unit(std::sqrt(std::max(0.0, 1.0 - ny * ny)), ny, 0.0);
        const double a = probeAo(occ, unocc, n.data());
        mono = mono && std::isfinite(a) && a <= prev + 1e-12;
        prev = a;
    }
    c.chk("ao-gt 探针 AO：方向性 SH 场 ⟹ 随法线单调（不插值 SH 再相除）", mono);
}

void testAoGtStats(Checker& c)
{
    const std::vector<double> ssao{0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9};
    const std::vector<double> gt(ssao.size(), 0.0);
    const AoGtStats s = aoGtCompare(ssao, gt);
    c.chk("ao-gt 统计：9 个 diff 的 mean = 0.5", std::abs(s.diffMean - 0.5) < 1e-12);
    c.chk("ao-gt 统计：9 个 diff 的 p50 = 0.5（截断下标 0.5·8=4）",
        std::abs(s.diffP50 - 0.5) < 1e-12);
    c.chk("ao-gt 统计：9 个 diff 的 p95 = 0.8（截断下标 0.95·8=7）",
        std::abs(s.diffP95 - 0.8) < 1e-12);
    c.chk("ao-gt 统计：|.|mean = 0.5、|.|p95 = 0.8",
        std::abs(s.absDiffMean - 0.5) < 1e-12 && std::abs(s.absDiffP95 - 0.8) < 1e-12);
    c.chk("ao-gt 统计：SSAO/GT 均值与遮挡量互补",
        std::abs(s.ssaoMean - 0.5) < 1e-12 && std::abs(s.gtMean) < 1e-12
            && std::abs(s.ssaoOcclusionMean - 0.5) < 1e-12
            && std::abs(s.gtOcclusionMean - 1.0) < 1e-12);
    c.chk("ao-gt 统计：SSAO AO < 0.50 的桶恰 4 px（0.1..0.4）",
        s.buckets.size() == kAoGtBucketThresholds.size()
            && s.buckets[3].threshold == 0.50 && s.buckets[3].count == 4);
    c.chk("ao-gt 统计：空集 → 抛（不许读成 0）", throwsStd([&] {
        (void)aoGtCompare({}, {});
    }));
}

void testAoGtMutationAndRegistration(Checker& c)
{
    // 变异红线（纯函数层）：occ = unocc − 一份非负方向性辐亮度 ⟹ 原比值 ≤1 且有变化；
    // 对调后比值 = 1/原比值 ≥1，被 clamp 到 1 ⟹ GT AO 恒 1 ⟹ J2 必须红。
    const auto cells = makeCell(1.0f, 0.0f);
    const auto unocc = makeCell(2.0f, 0.5f);
    const size_t n = 21;
    std::vector<double> gtOrig(n), gtSwap(n), ssao(n, 0.5);
    for (size_t i = 0; i < n; ++i) {
        const double ny = -1.0 + 2.0 * static_cast<double>(i) / static_cast<double>(n - 1);
        const auto dir = unit(std::sqrt(std::max(0.0, 1.0 - ny * ny)), ny, 0.0);
        gtOrig[i] = probeAo(cells, unocc, dir.data());
        gtSwap[i] = probeAo(unocc, cells, dir.data());
    }
    bool swapAllOne = true;
    for (double v : gtSwap)
        swapAllOne = swapAllOne && std::abs(v - 1.0) < 1e-12;
    c.chk("ao-gt 变异：cells/unocc 对调 ⟹ 比值 >1 全被 clamp 到 1（GT AO 恒 1）", swapAllOne);

    const AoGtStats orig = aoGtCompare(ssao, gtOrig);
    const AoGtStats swapped = aoGtCompare(ssao, gtSwap);
    c.chk("ao-gt 变异：原场 GT AO 的 p95−p5 ≥ 0.1（阳性侧有变化）",
        orig.gtP95 - orig.gtP5 >= kAoGtGtSpreadFloor);
    c.chk("ao-gt 变异：对调后 GT AO 的 p95−p5 ≈ 0（J2 的「GT 有变化」必须红）",
        swapped.gtP95 - swapped.gtP5 < 1e-9);

    std::string why;
    const bool origAlive = aoGtBothAlive(0, 255, n, orig, why);
    c.chk("ao-gt J2：阳性侧（SSAO 有开有遮挡 + GT 有变化 + 全覆盖）→ 绿", origAlive, why);
    const bool swapAlive = aoGtBothAlive(0, 255, n, swapped, why);
    c.chk("ao-gt J2：对调侧 → 红（变异红线）", !swapAlive, why);
    c.chk("ao-gt J2：SSAO 全开（max < 192）→ 红",
        !aoGtBothAlive(0, 100, n, orig, why));
    c.chk("ao-gt J2：SSAO 全遮挡（min > 64）→ 红",
        !aoGtBothAlive(200, 255, n, orig, why));
    c.chk("ao-gt J2：可比像素 < 90% → 红",
        !aoGtBothAlive(0, 255, n * 2, orig, why));

    for (const char* name : {"ao-gt-inputs", "ao-gt-both-alive"}) {
        bool found = false;
        for (const auto& j : registeredJudgments())
            found = found || std::string(j.name) == name;
        c.chk("ao-gt 判据已挂号进注册表", found, name);
    }
    const SubcommandSpec* spec = findSubcommand("ao-gt");
    c.chk("ao-gt 子命令已进 CLI 注册表", spec != nullptr);
    c.chk("ao-gt 无 flag（配置/输出/阈值都是量具的组成部分）",
        spec != nullptr && spec->flags.empty());
}

}  // namespace Knodax::imgqa
