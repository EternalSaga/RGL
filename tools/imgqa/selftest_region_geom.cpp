// selftest_region_geom.cpp —— 「按区域算画质」这条链的**量尺层**闭式自检
// （`raw_view.{h,cpp}` 字节→数值 + `region_bands.{h,cpp}` 距离带与掩膜降采样）。
//
// 为什么与表装配层分文件（缝 = 被测层，不是行数余量；被 500 行护栏逼出刀）：量尺坏了 ⟹ 表里
// 每一个数都是假的；表装配坏了 ⟹ 数是真的但行错位、JSON 少一格。两族的判据形态完全不同
// （前者逐位对拍闭式，后者建行规则与口径原文）。全文 → `selftest_region_geom_fixture.h` 头注。
//
// 入口 `checkRegionGeomAll` 挂在 `checkRegionsAll` 体内、`checkRegionTableAll` 之前
// （`cmdSelftest` 已正好 120 代码行上限，先例 = `checkGiAbAll` / `checkRtgiMotionAll`）。
// 全部闭式：合成字节与合成图直打算子，**不读盘、不启引擎**——算子坏了读数就是假的，先钉算子。
//
// ## 变异红线（改哪一行 → 哪一条红）
//   · half 解码丢次正规分支（`exp==0` 直接给 ±0）→ `checkHalfDecode` 的 `2^-24`、最大次正规、
//     `2^-14` 三枚闭式锚全红 + 与 OpenCV 的全量对拍在 1023 个次正规位模式上红；
//   · half 解码把 NaN 的尾数位抹成 0 → **只有**「NaN 的尾数非零」这一条红（与 OpenCV 的对拍
//     查不到：两边都当 NaN）。写下来不装看见：这一格刻意与全量对拍分成两条；
//   · 距离场漏加 `renderOrigin` → `checkLumaAndDistance` 的闭式 `sqrt(18)` 红（真机上它只把
//     所有距离平移一个常量，三档照样分得开、表看着完全正常 ⟹ 这是本层最阴的一条）；
//   · 三分位改用本仓 `floor(q·n)` 名次口径 → `checkBandTertiles` 红（切点变 0.2/0.5，六个像素
//     的归属翻两格）——这条同时是 `region_bands.h` 第 1 条「那两把尺子都不合用」的收据；
//   · 档位归属从 `d < p33` 改成 `d <= p33` → `checkBandBoundary` 与 `checkBandCounts` 同时红
//     （后者：1344/1344/1408 → 1408/1344/1344，总数不变而归属漂）；
//   · 降采样规则从 `hits*2 >= area` 改成严格 `>` → `checkMaskDownsample` 的「恰 2⁄4 也算命中」红；
//   · 降采样把边界格面积写死成 4（不截断）→ `checkMaskDownsample` 的 5×5 末圈红（实际面积 1）。
#include "selftest.h"

#include "selftest_region_geom_fixture.h"

#include "raw_view.h"
#include "readback.h"
#include "region_bands.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {
namespace {

const double kNaN = kRegionTestNaN;

// ── ① half 解码（`raw_view.h` 口径第 1 条）──────────────────────────────────────

void checkHalfDecode(Checker& c)
{
    c.chk("half：0x3C00 = 1.0", halfBitsToFloat(0x3C00u) == 1.0f);
    c.chk("half：0x8000 = −0（符号位留着，与 +0 分得开）",
        halfBitsToFloat(0x8000u) == 0.0f && std::signbit(halfBitsToFloat(0x8000u)));
    c.chk("half：0x0001 = 最小次正规 2^-24（丢次正规分支就归零）",
        halfBitsToFloat(0x0001u) == 1.0f / 16777216.0f);
    c.chk("half：0x03FF = 最大次正规 1023·2^-24（比 2^-14 小 1024 倍：两枚锚点分得开这两档）",
        halfBitsToFloat(0x03FFu) == 1023.0f / 16777216.0f);
    c.chk("half：0x0400 = 最小正规 2^-14", halfBitsToFloat(0x0400u) == 1.0f / 16384.0f);
    c.chk("half：0x7BFF = 最大有限 65504", halfBitsToFloat(0x7BFFu) == 65504.0f);
    c.chk("half：0xC404 = −4.015625（符号/指数/尾数三处都吃到；真值由 Python struct('<e') 对拍）",
        halfBitsToFloat(0xC404u) == -4.015625f);
    c.chk("half：0x7C00 / 0xFC00 = ±Inf（不饱和成最大有限值）",
        halfBitsToFloat(0x7C00u) == std::numeric_limits<float>::infinity()
            && halfBitsToFloat(0xFC00u) == -std::numeric_limits<float>::infinity());
    const uint32_t nanBits = std::bit_cast<uint32_t>(halfBitsToFloat(0x7E00u));
    c.chk("half：0x7E00 → NaN 且尾数位非零（与 OpenCV 的全量对拍查不到这一格，刻意分成两条）",
        std::isnan(halfBitsToFloat(0x7E00u)) && (nanBits & 0x7F800000u) == 0x7F800000u
            && (nanBits & 0x007FFFFFu) != 0,
        "bits=0x" + std::to_string(nanBits));
    // 与 OpenCV 的独立实现全量对拍：`convertFp16` 吃的正是「CV_16S 装 half 位模式」这一形态
    // （本仓 `.bin` 里的 rgba16_sfloat 也是按位模式搬进来的），输出 CV_32F。
    std::vector<uint16_t> all(1u << 16);
    for (size_t i = 0; i < all.size(); ++i)
        all[i] = static_cast<uint16_t>(i);
    cv::Mat src(static_cast<int>(all.size()), 1, CV_16SC1, all.data());
    cv::Mat dst;
    cv::convertFp16(src, dst);
    int mismatch = 0;
    for (size_t i = 0; i < all.size(); ++i) {
        const float mine = halfBitsToFloat(all[i]);
        const float theirs = dst.at<float>(static_cast<int>(i), 0);
        if (std::isnan(mine) && std::isnan(theirs))
            continue;
        if (std::bit_cast<uint32_t>(mine) != std::bit_cast<uint32_t>(theirs))
            ++mismatch;
    }
    c.chk("half：与 OpenCV convertFp16 全 65536 个位模式逐位相同（两份独立实现）",
        mismatch == 0, "mismatch=" + std::to_string(mismatch));
}

// ── ② luma 权重与距离口径（`raw_view.h` 口径第 2、3 条）──────────────────────────

void checkLumaAndDistance(Checker& c)
{
    const cv::Mat white = rawViewLuma(makeRgba16Pixel(0x3C00, 0x3C00, 0x3C00, 0));
    c.chk("luma：RGB 全 1.0（alpha=0 不参与）→ 恰 1.0（Rec.709 权重和 = 1）",
        std::abs(white.at<float>(0, 0) - 1.0f) < 1e-7f);
    const float red = rawViewLuma(makeRgba16Pixel(0x3C00, 0, 0, 0x3C00)).at<float>(0, 0);
    const float green = rawViewLuma(makeRgba16Pixel(0, 0x3C00, 0, 0)).at<float>(0, 0);
    const float blue = rawViewLuma(makeRgba16Pixel(0, 0, 0x3C00, 0)).at<float>(0, 0);
    c.chk("luma：单色按权重（R 0.2126 / G 0.7152 / B 0.0722；通道序反了会差 3 倍）",
        std::abs(red - 0.2126f) < 1e-6f && std::abs(green - 0.7152f) < 1e-6f
            && std::abs(blue - 0.0722f) < 1e-6f);
    c.chk("luma：格式不是两种浮点档之一 = 抛（把 ao 当 GI 链尾是最省事的错法）",
        throwsStd([] { (void)rawViewLuma(makeLayer("ao", "r8_unorm", 1, 1, 1, { 255 })); }));
    // 🔴 `gbuffer_normal` 是 rg16_snorm：4 字节、看着像两个 half，**只有格式串能把它挡住**。
    //   这条不是凑数：`rawViewLuma` 现在吃两种格式，「字节数对得上就解」是它最容易被顺手写坏的方向。
    c.chk("luma：rg16_snorm（法线图）= 抛，哪怕字节数看着像",
        throwsStd([] {
            (void)rawViewLuma(makeLayer("gbuffer_normal", "rg16_snorm", 1, 1, 4, { 0, 0, 0, 0 }));
        }));
    c.chk("luma：payload 比 w*h*bpp 短 = 抛（不拿半张图出数）",
        throwsStd([] { (void)rawViewLuma(makeLayer("x", "rgba16_sfloat", 2, 1, 8, { 0 })); }));

    // 像素 0：相对坐标 (3,0,0) + 渲染原点 (1,1,1) = 绝对 (4,1,1)，相机在原点 ⟹ d = sqrt(18)。
    std::vector<uint8_t> pos;
    pushFloat(pos, 3.0f);
    pushFloat(pos, 0.0f);
    pushFloat(pos, 0.0f);
    pushFloat(pos, 0.0f);
    pushFloat(pos, std::numeric_limits<float>::quiet_NaN());
    pushFloat(pos, 1.0f);
    pushFloat(pos, 1.0f);
    pushFloat(pos, 0.0f);
    const ReadbackLayer posLayer
        = makeLayer("gbuffer_position", "rgba32_sfloat", 2, 1, 16, pos);
    int64_t invalid = -1;
    const cv::Mat dist
        = rawViewDistanceField(posLayer, { 0.0, 0.0, 0.0 }, { 1.0, 1.0, 1.0 }, invalid);
    c.chk("距离：欧氏且**先加 renderOrigin**（漏加就变 3.0 而不是 sqrt(18)≈4.2426407）",
        std::abs(dist.at<float>(0, 0) - std::sqrt(18.0f)) < 1e-5f);
    c.chk("距离：非有限位置的格给 NaN 且 invalidPx 如实（不给 0 当读数）",
        invalid == 1 && std::isnan(dist.at<float>(0, 1)));
    c.chk("距离：分位样本只收有限那 1 格", rawViewFiniteDistances(dist).size() == 1);
    c.chk("距离：格式不是 rgba32_sfloat = 抛",
        throwsStd([] {
            int64_t bad = 0;
            (void)rawViewDistanceField(
                makeLayer("x", "rgba16_sfloat", 1, 1, 8, { 0 }), { 0, 0, 0 }, { 0, 0, 0 }, bad);
        }));
    cv::Mat luma(1, 2, CV_32FC1);
    luma.at<float>(0, 0) = 1.0f;
    luma.at<float>(0, 1) = std::numeric_limits<float>::quiet_NaN();
    const cv::Mat onlyFinite = (cv::Mat_<uint8_t>(1, 2) << 255, 0);
    c.chk("mean_luma：NaN 不进分子也不进分母（全屏掩膜与只取有限格都得 1.0）",
        rawViewMeanLuma(luma, cv::Mat()) == 1.0 && rawViewMeanLuma(luma, onlyFinite) == 1.0);
    c.chk("mean_luma：掩膜把有限格全挡掉 → NaN（不是 0）",
        std::isnan(rawViewMeanLuma(luma, cv::Mat::zeros(1, 2, CV_8UC1))));
    c.chk("mean_luma：非有限计数如实", rawViewCountNonFinite(luma) == 1);
    c.chk("mean_luma：掩膜尺寸与图不符 = 抛",
        throwsStd([] { (void)rawViewMeanLuma(cv::Mat(2, 2, CV_32FC1), cv::Mat::ones(3, 3, CV_8UC1)); }));
}

// ── ③ 距离带：三分位 / 边界 / 覆盖档 ─────────────────────────────────────────────

// ── ②b 浮点附件的两条格式档 + R 通道统计（读回通路批，2026-11-18）──────────────────
//
// 加这一组的理由不是「多测几个函数」：`rtgi_fixed2`（rgba32_sfloat）在登记表里躺了很久，而
// `rawViewLuma` 只吃 rgba16f ⟹ **那一站从没跑通过**（旧注释还写着「其余四枚全是 rgba16f」）。
// 所以这里既钉「32f 能解」，也钉「32f 与 16f 读出来是同一个数」（跨格式可比 = 阶梯能把
// `rtgi_fixed` → `rtgi_fixed2` → `rtgi_diffuse_full` 串成一条链的前提）。

/// 单像素 rgba32_sfloat 附件（4 个 float，小端）。
inline ReadbackLayer makeRgba32Pixel(float r, float g, float b, float a)
{
    std::vector<uint8_t> bytes;
    pushFloat(bytes, r);
    pushFloat(bytes, g);
    pushFloat(bytes, b);
    pushFloat(bytes, a);
    return makeLayer("rtgi_fixed2", "rgba32_sfloat", 1, 1, 16, bytes);
}

void checkFloatFormatsAndFieldStats(Checker& c)
{
    const cv::Mat white = rawViewLuma(makeRgba32Pixel(1.0f, 1.0f, 1.0f, 0.0f));
    c.chk("luma32：RGB 全 1.0 → 恰 1.0（同一套 Rec.709 权重、alpha 不参与）",
        std::abs(white.at<float>(0, 0) - 1.0f) < 1e-7f);
    const float red32 = rawViewLuma(makeRgba32Pixel(1.0f, 0.0f, 0.0f, 0.0f)).at<float>(0, 0);
    const float red16 = rawViewLuma(makeRgba16Pixel(0x3C00, 0, 0, 0)).at<float>(0, 0);
    c.chk("luma32/16：同一个数在两种容器里逐位同解（阶梯跨格式可比的前提）",
        std::abs(red32 - red16) < 1e-7f && std::abs(red32 - 0.2126f) < 1e-6f);
    c.chk("luma32：payload 与 w*h*16 不符 = 抛（半张图不出数）",
        throwsStd([] { (void)rawViewLuma(makeLayer("x", "rgba32_sfloat", 2, 1, 16, { 0 })); }));

    // R = {0, 0.5, 2.0, NaN}：nonZero 含 NaN（写过就算），distinct 只数有限值
    std::vector<uint8_t> bytes;
    for (const float v : {0.0f, 0.5f, 2.0f, std::numeric_limits<float>::quiet_NaN()}) {
        pushFloat(bytes, v);   // R
        pushFloat(bytes, 0.0f);
        pushFloat(bytes, 0.0f);
        pushFloat(bytes, 0.0f);
    }
    const RawFieldStats st = rawViewFieldStats(makeLayer("rtgi_hitdist", "rgba32_sfloat",
        4, 1, 16, bytes));
    // ⚠ 口径写死在这里（第一版我把期望写成「distinct 只数非零」，被自检当场抓到）：
    //   `distinct` / `mean` / `p50` 吃的是**全部有限样本**（0 是一个合法值，不是「没有样本」），
    //   只有 `nonZero` 单独数「写过没写过」。这两件事必须分开数：`nonZero=0` 说「没人写这张图」，
    //   `distinct=1` 说「写了但写的是常数」——把 0 从 distinct 里剔掉，第二种形态就读不出来了。
    c.chk("R 场统计：pixels=4 / nonZero=3（NaN 算写过了）/ distinct=3（0 也是一个值）/ nonFinite=1",
        st.pixels == 4 && st.nonZero == 3 && st.distinct == 3 && st.nonFinite == 1,
        "pixels=" + std::to_string(st.pixels) + " nonZero=" + std::to_string(st.nonZero)
            + " distinct=" + std::to_string(st.distinct)
            + " nonFinite=" + std::to_string(st.nonFinite));
    c.chk("R 场统计：mean=(0+0.5+2)/3、p50=0.5、maxAbs=2（NaN 不进统计，也不被当 0）",
        std::abs(st.mean - 2.5 / 3.0) < 1e-6 && std::abs(st.p50 - 0.5) < 1e-12
            && std::abs(st.maxAbs - 2.0) < 1e-12,
        "mean=" + std::to_string(st.mean) + " p50=" + std::to_string(st.p50));

    // 全零 = 「这张图没人写」 的形状（阳性锚点的反向半边，实跑用它判附件到底有没有被写）
    std::vector<uint8_t> zeros(16 * 8u, 0u);
    const RawFieldStats z = rawViewFieldStats(
        makeLayer("rtgi_hitdist", "rgba32_sfloat", 8, 1, 16, zeros));
    c.chk("R 场统计：整张全零 → nonZero=0、distinct=1、p50=0（『没写』与『写常数』要能分开）",
        z.nonZero == 0 && z.distinct == 1 && z.p50 == 0.0);

    // 闭式分位：1..100 的 R 场（下标口径与 percentileOf 同一条：p50=50、p99=99）
    std::vector<uint8_t> many;
    for (int i = 1; i <= 100; ++i) {
        pushFloat(many, static_cast<float>(i));
        pushFloat(many, 0.0f);
        pushFloat(many, 0.0f);
        pushFloat(many, 0.0f);
    }
    const RawFieldStats h = rawViewFieldStats(
        makeLayer("rtgi_hitdist", "rgba32_sfloat", 100, 1, 16, many));
    c.chk("R 场统计：1..100 → p50=50 p99=99 maxAbs=100 distinct=100（分位下标闭式）",
        h.p50 == 50.0 && h.p99 == 99.0 && h.maxAbs == 100.0 && h.distinct == 100,
        "p50=" + std::to_string(h.p50) + " p99=" + std::to_string(h.p99)
            + " distinct=" + std::to_string(h.distinct));

    // 🔴 半分辨率 hitdist 是 rgba16f：次正规与最大有限值都**不许**被吞（文件头承重口径 1）
    std::vector<uint8_t> hb;
    for (const uint16_t bits : {0x0001u, 0x7BFFu, 0x0000u}) {   // 2^-24 / 65504 / 0
        pushHalf(hb, bits);
        pushHalf(hb, 0u);
        pushHalf(hb, 0u);
        pushHalf(hb, 0u);
    }
    const RawFieldStats hs = rawViewFieldStats(
        makeLayer("rtgi_hitdist", "rgba16_sfloat", 3, 1, 8, hb));
    c.chk("R 场统计（16f）：2^-24 的次正规与 65504 都算 nonZero、distinct=3、maxAbs=65504",
        hs.nonZero == 2 && hs.distinct == 3 && hs.maxAbs == 65504.0,
        "nonZero=" + std::to_string(hs.nonZero) + " distinct=" + std::to_string(hs.distinct)
            + " maxAbs=" + std::to_string(hs.maxAbs));
    c.chk("R 场统计：非浮点格式 = 抛（拿 ao 当距离场读没有意义）",
        throwsStd([] { (void)rawViewFieldStats(makeLayer("ao", "r8_unorm", 1, 1, 1, { 7 })); }));
    // 🔴 通道是**参数**不是两个函数：`rtgi_hitdist` 的米制在 `.x`、`rtgi_fixed2` 的归一化
    //   hitDist 在 `.a`，「这两枚是不是同一件事」必须用同一族统计去对。合成一张 R≠A 的图，
    //   读 A 却拿到 R 的值当场就红（写死通道 0 的实现通不过这条）。
    std::vector<uint8_t> ra;
    for (const float v : {1.0f, 2.0f}) {
        pushFloat(ra, 7.0f);   // R 恒 7（若实现忽略通道，读 A 会得到 7 而不是下面这组数）
        pushFloat(ra, 0.0f);
        pushFloat(ra, 0.0f);
        pushFloat(ra, v);      // A = {1, 2}
    }
    const RawFieldStats chA = rawViewFieldStats(makeLayer("rtgi_fixed2", "rgba32_sfloat", 2, 1, 16, ra), 3);
    const RawFieldStats chR = rawViewFieldStats(makeLayer("rtgi_fixed2", "rgba32_sfloat", 2, 1, 16, ra), 0);
    c.chk("通道参数被吃：读 A 得 p50=1 / maxAbs=2，读 R 得 distinct=1 / maxAbs=7（不是同一个通道）",
        chA.p50 == 1.0 && chA.maxAbs == 2.0 && chR.distinct == 1 && chR.maxAbs == 7.0,
        "A p50=" + std::to_string(chA.p50) + " R maxAbs=" + std::to_string(chR.maxAbs));
    c.chk("通道越界 = 抛（-1 与 4 都不是 rgba 的通道号）",
        throwsStd([&] { (void)rawViewFieldStats(makeRgba32Pixel(1, 2, 3, 4), -1); })
            && throwsStd([&] { (void)rawViewFieldStats(makeRgba32Pixel(1, 2, 3, 4), 4); }));
}

void checkBandTertiles(Checker& c)
{
    const BandCuts cuts = tertileCuts({ 0.1, 0.2, 0.3, 0.4, 0.5, 0.6 });
    c.chk("三分位：有限样本数 6", cuts.samples == 6);
    // 口径出处 = `region_bands.h` 第 1 条：type-7 名次线性插值。**不是**本仓已有的两把尺子
    // （`floor(q·n)` 给 0.2/0.5、`round(q(n−1))` 给 0.3/0.4，各把归属翻一格）。
    // 切点用**精确**的 1/3 与 2/3（写成 0.33/0.67 会得到 0.265/0.435，那是另一把尺子）：
    // h33 = (1/3)·5 = 1.666… ⟹ 0.2 + (2/3)·0.1 = 0.2666667；h67 = (2/3)·5 = 3.333… ⟹ 0.4333333。
    c.chk("三分位：p33 = 0.2+⅔·0.1 = 0.2666667（换成 floor(q·n) 就是 0.2 ⟹ 归属翻两格）",
        std::abs(cuts.p33 - (0.2 + (2.0 / 3.0) * 0.1)) < 1e-12, "p33=" + std::to_string(cuts.p33));
    c.chk("三分位：p67 = 0.4+⅓·0.1 = 0.4333333",
        std::abs(cuts.p67 - (0.4 + (1.0 / 3.0) * 0.1)) < 1e-12, "p67=" + std::to_string(cuts.p67));
    const std::array<Band, 6> expect
        { Band::Near, Band::Near, Band::Mid, Band::Mid, Band::Far, Band::Far };
    bool allOk = true;
    for (int i = 0; i < 6; ++i)
        allOk = allOk && bandOfDistance(0.1 * (i + 1), cuts) == expect[i];
    c.chk("三分位：6 个像素的归属逐条钉（0.1/0.2→near ｜ 0.3/0.4→mid ｜ 0.5/0.6→far）", allOk);

    const cv::Mat field = sixPixelField();
    const int nearPx = cv::countNonZero(bandMask(field, cuts, Band::Near));
    const int midPx = cv::countNonZero(bandMask(field, cuts, Band::Mid));
    const int farPx = cv::countNonZero(bandMask(field, cuts, Band::Far));
    c.chk("bandMask：档位数三枚且名字固定（表与 JSON 的 `band` 字段吃它）",
        allBands().size() == 3 && std::string(bandName(Band::Near)) == "near"
            && std::string(bandName(Band::Mid)) == "mid"
            && std::string(bandName(Band::Far)) == "far");
    c.chk("bandMask：6 个像素切成 2/2/2", nearPx == 2 && midPx == 2 && farPx == 2,
        std::to_string(nearPx) + "/" + std::to_string(midPx) + "/" + std::to_string(farPx));
    c.chk("bandMask：三档相加 = 全像素（压线只归一处：既不相交也不漏）",
        nearPx + midPx + farPx == 6);
    c.chk("bandMask：距离场不是 CV_32FC1 = 抛",
        throwsStd([] { (void)bandMask(cv::Mat(1, 6, CV_64FC1), BandCuts {}, Band::Near); }));
}

void checkBandBoundary(Checker& c)
{
    std::string why;
    const auto over = parseBandThresholds("0.2,0.4", why);
    c.chk("`--band-thresholds 0.2,0.4` 解析成功、标 overridden、切点照给的原值",
        over.has_value() && over->overridden && over->p33 == 0.2 && over->p67 == 0.4, why);
    c.chk("覆盖档：d = 0.2（恰等于下切点）归 **mid**，不是 near",
        bandOfDistance(0.2, *over) == Band::Mid);
    c.chk("覆盖档：d = 0.4（恰等于上切点）归 **far**，不是 mid",
        bandOfDistance(0.4, *over) == Band::Far);
    c.chk("覆盖档：d = 0.1999999 仍归 near（边界只翻压线那一格）",
        bandOfDistance(0.1999999, *over) == Band::Near);
    c.chk("覆盖档：单像素判定与掩膜是同一条路（mid 恰 0.2/0.3 两格）",
        cv::countNonZero(bandMask(sixPixelField(), *over, Band::Mid)) == 2);
    c.chk("`--band-thresholds` 四条非法各拒：a≥b ｜ 少一段 ｜ 非数 ｜ 多一段",
        !parseBandThresholds("0.4,0.2", why).has_value()
            && !parseBandThresholds("0.3", why).has_value()
            && !parseBandThresholds("abc,0.2", why).has_value()
            && !parseBandThresholds("0.1,0.2,0.3", why).has_value());
    c.chk("非法覆盖档的文案点名收到的原文（不是只说「参数不合法」）",
        why.find("0.1,0.2,0.3") != std::string::npos, why);
    const BandCuts none = tertileCuts({});
    c.chk("三分位：无样本 → 两个 NaN + samples = 0（不给 0 当切点）",
        std::isnan(none.p33) && std::isnan(none.p67) && none.samples == 0);
    const BandCuts one = tertileCuts({ kNaN, 0.5 });
    // 只有一个有限样本 ⟹ 两切点同值 ⟹ **mid 恒空**（三档退化成两档），而 near/far 仍按
    // 「小于 / 不小于」切开：sixPixelField 的 0.1…0.4 → near(4)，0.5、0.6 → far(2)。
    c.chk("三分位：只有一个有限样本 → 两切点同值 ⟹ mid 恒空、near/far = 4/2（退化看得见）",
        one.p33 == 0.5 && one.p67 == 0.5
            && cv::countNonZero(bandMask(sixPixelField(), one, Band::Near)) == 4
            && cv::countNonZero(bandMask(sixPixelField(), one, Band::Mid)) == 0
            && cv::countNonZero(bandMask(sixPixelField(), one, Band::Far)) == 2);
    cv::Mat withNan = sixPixelField();
    withNan.at<float>(0, 3) = std::numeric_limits<float>::quiet_NaN();
    const BandCuts cuts = tertileCuts(rawViewFiniteDistances(withNan));
    int covered = 0;
    for (const Band band : allBands())
        covered += cv::countNonZero(bandMask(withNan, cuts, band));
    c.chk("bandMask：距离为 NaN 的格不属于任何档（总命中 5，不是 6）", covered == 5);
}

void checkBandCounts(Checker& c)
{
    // 名次 1364 / 2729 分别落在第 21 / 42 列 ⟹ 两个切点 = 那两列自己的值（插值两端同值）
    // ⟹ 归属边界正好压在第 21 / 42 列上，「等于阈值算更远」在这里显形。
    const cv::Mat field = rampField(64);
    const BandCuts cuts = tertileCuts(rawViewFiniteDistances(field));
    c.chk("连续场：切点 = 第 21 / 42 列自己的值（压线可复现，不靠浮点运气）",
        std::abs(cuts.p33 - static_cast<double>(field.at<float>(0, 21))) < 1e-9
            && std::abs(cuts.p67 - static_cast<double>(field.at<float>(0, 42))) < 1e-9,
        "p33=" + std::to_string(cuts.p33) + " p67=" + std::to_string(cuts.p67));
    const int nearPx = cv::countNonZero(bandMask(field, cuts, Band::Near));
    const int midPx = cv::countNonZero(bandMask(field, cuts, Band::Mid));
    const int farPx = cv::countNonZero(bandMask(field, cuts, Band::Far));
    c.chk("连续场：near = 第 0–20 列 = 21×64 = 1344（第 21 列被划给 mid）", nearPx == 1344,
        std::to_string(nearPx));
    c.chk("连续场：mid = 第 21–41 列 = 21×64 = 1344", midPx == 1344, std::to_string(midPx));
    c.chk("连续场：far = 第 42–63 列 = 22×64 = 1408（第 42 列被划给 far）", farPx == 1408,
        std::to_string(farPx));
    c.chk("连续场：三档相加 = 全帧 4096（⚠ 这条**查不到**归属漂，前三条才是判据）",
        nearPx + midPx + farPx == 4096);
}

// ── ④ 掩膜降采样 ────────────────────────────────────────────────────────────────

void checkMaskDownsample(Checker& c)
{
    c.chk("降采样：4×4 全选 → 2×2 四格全命中",
        cv::countNonZero(downsampleMaskHalf(mask4x4ByQuarters({ 4, 4, 4, 4 }))) == 4);
    c.chk("降采样：每格 3⁄4 选 → 四格全命中",
        cv::countNonZero(downsampleMaskHalf(mask4x4ByQuarters({ 3, 3, 3, 3 }))) == 4);
    c.chk("降采样：每格 1⁄4 选 → 四格全不命中（「任一像素」规则会把掩膜膨胀一圈）",
        cv::countNonZero(downsampleMaskHalf(mask4x4ByQuarters({ 1, 1, 1, 1 }))) == 0);
    const cv::Mat mixed = downsampleMaskHalf(mask4x4ByQuarters({ 4, 3, 2, 1 }));
    c.chk("降采样：逐格钉（4⁄4→1 ｜ 3⁄4→1 ｜ 2⁄4→1 ｜ 1⁄4→0；2⁄4 = 恰 50% 也算命中）",
        mixed.at<uint8_t>(0, 0) != 0 && mixed.at<uint8_t>(0, 1) != 0
            && mixed.at<uint8_t>(1, 0) != 0 && mixed.at<uint8_t>(1, 1) == 0);
    cv::Mat odd = cv::Mat::zeros(5, 5, CV_8UC1);
    odd.at<uint8_t>(4, 4) = 255;  // 末圈只剩 1 格，面积是 1 而不是 4
    const cv::Mat oddOut = downsampleMaskHalf(odd);
    c.chk("降采样：奇数尺寸末圈按**截断面积**（1/1 → 命中；写死面积 4 = 白送一半权重）",
        oddOut.rows == 3 && oddOut.cols == 3 && oddOut.at<uint8_t>(2, 2) != 0
            && cv::countNonZero(oddOut) == 1);
    c.chk("降采样：输出尺寸 = 向上取整的一半（5×5 → 3×3，不丢末圈）",
        downsampleMaskHalf(cv::Mat::ones(5, 5, CV_8UC1)).size() == cv::Size(3, 3));
    c.chk("降采样：非 CV_8UC1 的掩膜 = 抛",
        throwsStd([] { (void)downsampleMaskHalf(cv::Mat::zeros(4, 4, CV_16UC1)); }));
}

}  // namespace

void checkRegionGeomAll(Checker& c)
{
    checkHalfDecode(c);
    checkLumaAndDistance(c);
    checkFloatFormatsAndFieldStats(c);
    checkBandTertiles(c);
    checkBandBoundary(c);
    checkBandCounts(c);
    checkMaskDownsample(c);
}

}  // namespace Knodax::imgqa
