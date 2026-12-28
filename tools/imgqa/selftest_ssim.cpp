// `imgqa selftest` · **ssim 段**（2026-11-17「门关逐位锚 → 相似度」那一批）。
//
// 被测 = `ssim_metric.cpp` 的口径层（喂合成 `cv::Mat`，一个文件都不碰、不启引擎）。每条锚点
// 都写明「算子坏成什么样这条会红」——反向可失败是这批锚点的入账条件（SSIM 的失效形态全都落在
// [0,1] 里、全都「看起来像相似度」，所以没合成靶就等于没判据）。
//
// ## 四条锚点组各钉什么
//
//   · `testSsimWindowAndIdentity`   = 窗参数守卫 + **恒等必须逐位 1.0**（含带 NaN 的两侧同图）。
//     钉的失效形态：把地板写成「≥0.999999」= 地板自己可调；用 `pow`/不对称表达式算分子分母
//     = 恒等给出 0.99999999，于是「同配置两跑」这条地板永远差一点，而人会去查引擎稳不稳。
//   · `testSsimMonotonicAnchors`    = 模糊单调降 + 加噪单调降 + **灵敏度**（12×12 反色块必须
//     显著掉下去、最差块定位落在那块里）+ **一条自曝短板**：整体亮度 +0.05 的 SSIM 仍 >0.99
//     （实测 0.9981，而局部换结构只有 0.9270 = 同幅度差 70 倍）。
//     最后这条不是凑数：它就是「SSIM 不能当画质判据」的机器表述，写在这里，免得下一个人以为
//     「分数没动 = 画面没变」。
//   · `testSsimMaskAndGuards`       = 前提守卫各一条抛（尺寸/类型/L/掩膜/窗参数）+ 薄窗剔除的
//     **闭式定量**（4×4 掩膜 = 12 进 / 4 剔；2×2 掩膜 = 全剔）+ 全图无效 = NaN（**不是** 0 也
//     **不是** 1）+ 定位读不出 = NaN 且坐标 −1（不回落 0.0）+ 掩膜 0/1 与 0/255 两种写法同数。
//   · `testSsimAlignSurface`        = 最近邻对齐：同尺寸**原样返回**（仪器层据此区分 JSON 里的
//     `align.applied`），不同尺寸出目标尺寸，非正目标抛。
//
// 合成图约定：64×64，底色 0.5 的**结构化**图案（16×16 分块各自带台阶）。常数场会让方差项退化成
// C2 独大 ⟹ 「模糊单调降」在常数图上不成立，那不是 SSIM 坏了，是靶没结构（本层判据全在结构图上测）。
#include "selftest.h"
#include "ssim_metric.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>

#include <opencv2/imgproc.hpp>

namespace Knodax::imgqa {
namespace {

/// 确定性合成亮度图（**不用** `std::rand`：selftest 每次跑必须给同一个数，否则「今天绿」
/// 不携带任何信息，同 `Lcg` 写死种子的纪律）。
cv::Mat syntheticBase(int n = 64)
{
    cv::Mat m(n, n, CV_64F);
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const int cell = (y / 16) * 4 + (x / 16);        // 4×4 个 16×16 分块
            const double step = 0.05 * static_cast<double>(cell);  // 块间台阶
            const double ripple = 0.02 * static_cast<double>((x / 4) % 3 - 1);  // 块内纹理
            m.at<double>(y, x) = 0.5 + step + ripple;
        }
    return m;
}

/// 确定性伪噪声（幅度 = amp，值域 [-amp, amp]）；同一 (x,y) 永远同一个数。
cv::Mat addDeterministicNoise(const cv::Mat& src, double amp)
{
    cv::Mat out = src.clone();
    for (int y = 0; y < src.rows; ++y)
        for (int x = 0; x < src.cols; ++x) {
            const uint64_t h = static_cast<uint64_t>(x + 1) * 73856093ull
                ^ static_cast<uint64_t>(y + 1) * 19349663ull;
            const double unit = static_cast<double>(h % 1001ull) / 1000.0 - 0.5;  // [-0.5,0.5]
            out.at<double>(y, x) += 2.0 * amp * unit;
        }
    return out;
}

/// 盒式模糊（r=核半径）。判据要的是「B 比 A 糊」这条单调性，用哪种模糊不影响结论。
cv::Mat boxBlur(const cv::Mat& src, int r)
{
    cv::Mat out;
    cv::boxFilter(src, out, CV_64F, cv::Size(2 * r + 1, 2 * r + 1));
    return out;
}

/// 把矩形区域反色（灵敏度靶：局部**结构**被换掉，不是整体变暗）。
cv::Mat invertRegion(const cv::Mat& src, cv::Rect roi)
{
    cv::Mat out = src.clone();
    for (int y = roi.y; y < roi.y + roi.height; ++y)
        for (int x = roi.x; x < roi.x + roi.width; ++x)
            out.at<double>(y, x) = 1.0 - out.at<double>(y, x);
    return out;
}

[[nodiscard]] std::string f6(double v)
{
    return std::to_string(v).substr(0, 10);
}

}  // namespace

void testSsimWindowAndIdentity(Checker& c)
{
    // ① 窗本身：奇数尺寸、σ 有限正数、和归一、左右对称。「窗宽当半径」是这台仪器最容易写错的
    //   一处（11×11 与 σ=1.5 是配对的一档），所以三条都在参数面上挡，不留到数值上去猜。
    const cv::Mat k1 = ssimGaussianKernel1d(kSsimWindowSize, kSsimSigma);
    c.chk("高斯窗是 11×1（kSsimWindowSize 是奇数且核长等于它）",
        k1.total() == static_cast<size_t>(kSsimWindowSize), std::to_string(k1.total()));
    double sum = 0.0, asym = 0.0;
    for (int i = 0; i < kSsimWindowSize; ++i) {
        sum += k1.at<double>(0, i);
        asym = std::max(asym, std::abs(k1.at<double>(0, i) - k1.at<double>(0, kSsimWindowSize - 1 - i)));
    }
    c.chk("一维高斯核权重和归一（|Σ−1|<1e-12）", std::abs(sum - 1.0) < 1e-12, f6(sum));
    c.chk("一维高斯核左右对称", asym < 1e-15, f6(asym));
    const cv::Mat w2 = ssimGaussianWindow(kSsimWindowSize, kSsimSigma);
    double wsum = 0.0;
    for (int y = 0; y < w2.rows; ++y)
        for (int x = 0; x < w2.cols; ++x)
            wsum += w2.at<double>(y, x);
    c.chk("二维窗 = 一维外积且和为 1", w2.rows == kSsimWindowSize && w2.cols == kSsimWindowSize
        && std::abs(wsum - 1.0) < 1e-12, f6(wsum));
    c.chk("偶数窗宽必须抛（窗宽不是半径）", throwsStd([] { (void)ssimGaussianKernel1d(10, 1.5); }));
    c.chk("σ≤0 / 非有限 σ 必须抛",
        throwsStd([] { (void)ssimGaussianKernel1d(11, 0.0); })
            && throwsStd([] { (void)ssimGaussianKernel1d(11, std::numeric_limits<double>::quiet_NaN()); }));

    // ② **恒等逐位 = 1.0**。判据用 `== 1.0` 而不是容差：地板读数（同配置两跑）读的就是
    //   「还是不是同一张图」这句话，容差会让地板自己漂移（→ ssim_metric.h 头注释第 1 条）。
    const cv::Mat a = syntheticBase();
    const SsimStat same = ssimStat(a, a.clone(), cv::Mat(), 1.0);
    c.chk("恒等 SSIM **逐位** = 1.0（不是 ≈1）", same.ssim == 1.0, f6(same.ssim));
    c.chk("恒等时逐格分布 p01/p50 也逐位 = 1.0", same.mapP01 == 1.0 && same.mapP50 == 1.0,
        f6(same.mapP01) + "/" + f6(same.mapP50));
    c.chk("恒等时最差块也逐位 = 1.0（否则定位面会在地板上出声）", same.worstBlock == 1.0,
        f6(same.worstBlock));
    // 恒等时唯一的剔除 = **四角**（与图尺寸无关，只要图不小于窗）：角格的窗内权重是闭式的
    //   (w0+w1+w2+w3+w4+w5)² = 0.38985 < 0.5（w 见 ssimGaussianKernel1d 的归一化核），而边上的
    //   格是 (w0+…+w5+w5')×1 = 0.999×1 ⟹ 只有四角掉出半数。这条同时钉住 kSsimMinWindowWeight=0.5
    //   与「边界 = 零权 + 按图内有效权重重归一」这条口径：写成 BORDER_REFLECT 时角权会是 1.0，
    //   这条立刻从 4 变成 0 —— 而那种实现的读数照样落在 [0,1]、照样「像是对的」。
    c.chk("恒等时只剔四角（invalidPx=0 且 thinWindowPx=4，闭式 0.38985<0.5）",
        same.invalidPx == 0 && same.thinWindowPx == 4,
        std::to_string(same.invalidPx) + "/" + std::to_string(same.thinWindowPx));

    // ③ 带 NaN 的同一张图：剔除后两侧仍然逐位相同 ⟹ 仍然恰 1.0，且**计数如实**。
    cv::Mat nans = a.clone();
    int marked = 0;
    for (int y = 0; y < nans.rows; y += 7)
        for (int x = 0; x < nans.cols; x += 5) {
            nans.at<double>(y, x) = std::numeric_limits<double>::quiet_NaN();
            ++marked;
        }
    const SsimStat sameNaN = ssimStat(nans, nans.clone(), cv::Mat(), 1.0);
    c.chk("含 NaN 的同一张图：SSIM 仍逐位 1.0（NaN 不进 SSIM，只进计数）",
        sameNaN.ssim == 1.0 && sameNaN.invalidPx == marked,
        f6(sameNaN.ssim) + " invalid=" + std::to_string(sameNaN.invalidPx));
    c.chk("NaN 的污染半径被剔除：参与格数 = 总数 − 非有限数",
        sameNaN.pixels == static_cast<int64_t>(nans.total()) - sameNaN.invalidPx
            - sameNaN.thinWindowPx,
        std::to_string(sameNaN.pixels));
}

void testSsimMonotonicAnchors(Checker& c)
{
    const cv::Mat a = syntheticBase();
    const SsimStat b1 = ssimStat(a, boxBlur(a, 1), cv::Mat(), 1.0);
    const SsimStat b2 = ssimStat(a, boxBlur(a, 2), cv::Mat(), 1.0);
    // 钉「单调」而不是钉绝对值：SSIM 的绝对数依赖图案，而「糊得越多分越低」与图案无关。
    c.chk("盒式模糊：r=1 的分 **严格高于** r=2（单调降）", b1.ssim > b2.ssim,
        f6(b1.ssim) + " vs " + f6(b2.ssim));
    c.chk("盒式模糊：两档都 **严格低于** 1（糊了就不是同一张图）",
        b1.ssim < 1.0 && b2.ssim < 1.0, f6(b1.ssim) + "/" + f6(b2.ssim));

    const double lsb = 1.0 / 255.0;  // 8-bit 一个量化步长（PNG 侧的天然单位）
    const SsimStat n1 = ssimStat(a, addDeterministicNoise(a, lsb), cv::Mat(), 1.0);
    const SsimStat n4 = ssimStat(a, addDeterministicNoise(a, 4.0 * lsb), cv::Mat(), 1.0);
    const SsimStat n16 = ssimStat(a, addDeterministicNoise(a, 16.0 * lsb), cv::Mat(), 1.0);
    c.chk("加噪：±1LSB < 恒等 且 ±4LSB < ±1LSB < ±16LSB 单调降",
        n1.ssim < 1.0 && n4.ssim < n1.ssim && n16.ssim < n4.ssim,
        f6(n1.ssim) + " / " + f6(n4.ssim) + " / " + f6(n16.ssim));

    // 灵敏度锚点：**局部结构**被换掉必须显著掉下去。这条是「SSIM 不是恒 1 的废尺子」的正面
    // 证据（实机那一对见报告：varm 湿面 vs N0）。失效形态 = 分子分母少一项、窗太宽被抹平。
    const cv::Rect roi(20, 12, 12, 12);
    const SsimStat block = ssimStat(a, invertRegion(a, roi), cv::Mat(), 1.0);
    c.chk("12×12 反色块：SSIM 显著 < 1（<0.995，尺子有牙）", block.ssim < 0.995, f6(block.ssim));
    c.chk("12×12 反色块：逐格 p01 比 p50 低得多（局部性没被全图均值抹平）",
        block.mapP01 < block.mapP50 - 0.05, f6(block.mapP01) + "/" + f6(block.mapP50));
    const bool located = block.worstX <= roi.x + roi.width
        && block.worstX + block.worstSize >= roi.x
        && block.worstY <= roi.y + roi.height
        && block.worstY + block.worstSize >= roi.y;
    c.chk("12×12 反色块：最差块定位落在该块附近（±一个块）", located,
        std::to_string(block.worstX) + "," + std::to_string(block.worstY));

    // ⚠ 自曝短板（**故意**留一条「看不见」的锚点）。实测：整体亮度 +0.05（= 12.8 个 LSB，肉眼
    //   可见）SSIM = 0.9980882279；同一张图上 12×12 反色块 = 0.9270052798。同一个量级的「变亮」
    //   与「换结构」，分数差 70 倍 —— 因为 SSIM 只比局部统计量的比值，整体抬亮度时方差项不变。
    //   这条把「不能当画质判据」钉成机器事实；把它改成 `chk(< 0.99)` 就是改判据性质
    //   （`imgqa refuse ssim` 的原文理由），要画质判据请走 probe / attribution。
    cv::Mat shifted;
    cv::add(a, 0.05, shifted);
    const SsimStat sh = ssimStat(a, shifted, cv::Mat(), 1.0);
    c.chk("整体亮度 +0.05 时 SSIM **仍然** >0.99（看不见整体变暗 ⟹ 不作画质判据）",
        sh.ssim > 0.99, f6(sh.ssim));
    c.chk("同幅度下「整体变亮」的分远高于「局部换结构」（0.998 vs 0.927 = 尺子只量结构）",
        sh.ssim > block.ssim + 0.05, f6(sh.ssim) + " vs " + f6(block.ssim));
}

void testSsimMaskAndGuards(Checker& c)
{
    const cv::Mat a = syntheticBase();
    c.chk("尺寸不符必须抛（错位输入 = 最贵的假绿）",
        throwsStd([&] { (void)ssimStat(a, syntheticBase(32), cv::Mat(), 1.0); }));
    cv::Mat f32;
    a.convertTo(f32, CV_32F);
    c.chk("非 CV_64FC1 必须抛（不许静默按字节图算）",
        throwsStd([&] { (void)ssimStat(f32, f32.clone(), cv::Mat(), 1.0); }));
    c.chk("L≤0 / NaN 的 L 必须抛（C1/C2 全靠 L）",
        throwsStd([&] { (void)ssimStat(a, a.clone(), cv::Mat(), 0.0); })
            && throwsStd([&] { (void)ssimStat(a, a.clone(), cv::Mat(),
                   std::numeric_limits<double>::quiet_NaN()); }));
    cv::Mat badMask = cv::Mat::ones(8, 8, CV_8UC1);
    c.chk("掩膜尺寸/类型不符必须抛",
        throwsStd([&] { (void)ssimStat(a, a.clone(), badMask, 1.0); }));

    // 全图无效 = **没有读数**：NaN + pixels 0。0.0 会被读成「完全不像」，1.0 会被读成「完全
    // 一样」，两个都是谎（同 region_metric 的「NaN + 计数如实」纪律）。
    cv::Mat allBad = cv::Mat::zeros(a.size(), CV_8UC1);
    const SsimStat none = ssimStat(a, a.clone(), allBad, 1.0);
    c.chk("掩膜全 0 ⟹ SSIM = NaN 且 pixels = 0（量不出既不是 0.0 也不是 1.0）",
        std::isnan(none.ssim) && none.pixels == 0, std::to_string(none.pixels));

    // 薄窗剔除的**定量**锚点（不是「>0」这种空话）。掩膜 = 左上 4×4 时，逐格窗内权重是闭式的：
    //   中心两格 (0.80139² = 0.64222) ✓｜四条边 (0.80139×0.62405 = 0.50037) ✓｜四角
    //   (0.62405² = 0.38985) ✗ ⟹ 16 格里 12 格进均值、4 格算薄窗。
    // 钉这一条是因为「窗宽当半径」「边界用 reflect」都会让 12/4 变成别的数，而 SSIM 本身
    // 仍然落在 [0,1]、看不出异常。
    cv::Mat q4 = cv::Mat::zeros(a.size(), CV_8UC1);
    q4(cv::Rect(0, 0, 4, 4)).setTo(255);
    const SsimStat w4 = ssimStat(a, a.clone(), q4, 1.0);
    c.chk("掩膜 4×4 @角：16 格中 12 格进均值、4 格薄窗剔除（闭式 0.64222/0.50037/0.38985）",
        w4.pixels == 12 && w4.thinWindowPx == 4 && w4.invalidPx == static_cast<int64_t>(a.total()) - 16
            && w4.ssim == 1.0,
        std::to_string(w4.pixels) + "/" + std::to_string(w4.thinWindowPx));
    // 同形状的掩膜**贴角**与**贴中**必须同数、且都有限。这条钉的是实测炸过的第二处：`wsum`
    // 是卷积算出来的，全正的核也能为 0 与**负数**（贴角那档实测 1725 格为负、最小 −2.6e-16），
    // 直接 `conv / wsum` 就在远处造出 ±inf/NaN，再顺着下一个 11×11 的窗毒回**合格格**
    // ⟹ 恒等图读出 −nan。症状和图的内容有关（贴角炸、贴中不炸），所以最容易被当成"这张图有问题"。
    cv::Mat q4m = cv::Mat::zeros(a.size(), CV_8UC1);
    q4m(cv::Rect(20, 20, 4, 4)).setTo(255);
    const SsimStat w4m = ssimStat(a, a.clone(), q4m, 1.0);
    c.chk("同形状掩膜贴角 / 贴中：计数相同且读数有限（wsum 出 0/负数时的除数守卫）",
        w4m.pixels == w4.pixels && w4m.thinWindowPx == w4.thinWindowPx && std::isfinite(w4m.ssim)
            && std::isfinite(w4.ssim) && w4m.ssim == 1.0 && w4.ssim == 1.0,
        std::to_string(w4m.pixels) + " " + f6(w4m.ssim) + " vs " + f6(w4.ssim));

    // 「有合格格、但没有合格块」的**第二个**出口（与上面 pixels=0 的早退不同代码路径）：
    // 12 个合格格全落在同一个 8×8 块里 ⟹ 面积 12 < 32 ⟹ 定位仍然读不出。
    c.chk("有合格格而无合格块 ⟹ pixels>0 而 worstBlock = NaN 且坐标 −1",
        w4m.pixels == 12 && std::isnan(w4m.worstBlock) && w4m.worstSize == -1,
        std::to_string(w4m.pixels) + " " + f6(w4m.worstBlock));

    // 2×2 掩膜 ⟹ 最大窗权 (w0+w1)² = 0.22963 < 0.5 ⟹ **一格都不进**均值 ⟹ 既不出 SSIM 也不出
    // 定位：此时 invalidPx = total − 4 是「掩膜剔掉的」，薄窗计数才是本层的出口。
    cv::Mat q2 = cv::Mat::zeros(a.size(), CV_8UC1);
    q2(cv::Rect(0, 0, 2, 2)).setTo(255);
    const SsimStat w2 = ssimStat(a, a.clone(), q2, 1.0);
    c.chk("掩膜 2×2 @角 ⟹ pixels=0 且 thinWindowPx=4（0.22963<0.5，一格不进）",
        w2.pixels == 0 && w2.thinWindowPx == 4 && std::isnan(w2.ssim),
        std::to_string(w2.pixels) + "/" + std::to_string(w2.thinWindowPx));
    // 定位读不出时**必须**是 NaN + 坐标 −1：struct 默认的 0.0 会被读成「这块完全不像」= 假红
    // （与「量不出既不是 0.0 也不是 1.0」同一条纪律，只是这次落在定位面上）。
    c.chk("无合格块时 worstBlock = NaN 且坐标 −1（不回落 0.0 = 「完全不像」的谎）",
        std::isnan(w2.worstBlock) && w2.worstX == -1 && w2.worstSize == -1,
        f6(w2.worstBlock) + " @(" + std::to_string(w2.worstX) + "," + std::to_string(w2.worstY)
            + ")");

    // 掩膜写法约定（0/1 与 0/255）必须给同一个数。**这条是实测炸出来的反向锚点**：ones() 给
    // 1、compare() 给 255，两者混进 bitwise_and/not 后 setTo(NaN, 掩膜) 会把整幅刷成 NaN ⟹ 恒等
    // 读出 NaN。算子若再退回去做位运算，本条立刻红（而不是只在真实截图上莫名 NaN）。
    cv::Mat hi = cv::Mat::zeros(a.size(), CV_8UC1);
    hi(cv::Rect(0, 0, 32, 32)).setTo(255);
    cv::Mat lo = cv::Mat::zeros(a.size(), CV_8UC1);
    lo(cv::Rect(0, 0, 32, 32)).setTo(1);
    const SsimStat mHi = ssimStat(a, boxBlur(a, 1), hi, 1.0);
    const SsimStat mLo = ssimStat(a, boxBlur(a, 1), lo, 1.0);
    c.chk("掩膜 0/1 与 0/255 两种写法同数且为有限（位运算约定漂移的阳性锚点）",
        std::isfinite(mHi.ssim) && mHi.ssim == mLo.ssim && mHi.pixels == mLo.pixels,
        f6(mHi.ssim) + "/" + f6(mLo.ssim));
    // 空掩膜与「全 1 掩膜」必须给同一个数：掩膜是可选路径，不是第二条判据。
    cv::Mat ones = cv::Mat::ones(a.size(), CV_8UC1);
    const SsimStat withMask = ssimStat(a, boxBlur(a, 1), ones, 1.0);
    const SsimStat noMask = ssimStat(a, boxBlur(a, 1), cv::Mat(), 1.0);
    c.chk("空掩膜 == 全 1 掩膜（掩膜是可选路径，不是第二条判据）",
        withMask.ssim == noMask.ssim, f6(withMask.ssim) + "/" + f6(noMask.ssim));

    // 恒等对 L 不敏感（两侧同图时分子分母逐项相等，与 C1/C2 取什么无关）；**有差**时对 L 敏感
    // ⟹ 所以 L 必须落盘。两条一起钉，缺前一条的话「L 选错」在地板上就会莫名变红。
    const SsimStat idLo = ssimStat(a, a.clone(), cv::Mat(), 1.0);
    const SsimStat idHi = ssimStat(a, a.clone(), cv::Mat(), 400.0);
    const SsimStat blLo = ssimStat(a, boxBlur(a, 2), cv::Mat(), 1.0);
    const SsimStat blHi = ssimStat(a, boxBlur(a, 2), cv::Mat(), 400.0);
    c.chk("恒等对 L 不敏感（L=1 与 L=400 都逐位 1.0）", idLo.ssim == 1.0 && idHi.ssim == 1.0,
        f6(idHi.ssim));
    c.chk("有差时对 L 敏感（L 不落盘则读数不可复现 ⟹ JSON 必须写 L 与取法）",
        blLo.ssim != blHi.ssim, f6(blLo.ssim) + "/" + f6(blHi.ssim));
}

void testSsimAlignSurface(Checker& c)
{
    const cv::Mat a = syntheticBase(64);
    const cv::Mat same = ssimAlignNearest(a, cv::Size(64, 64));
    c.chk("同尺寸「对齐」原样返回（仪器层据此记 align.applied=false）",
        same.size() == a.size() && same.data == a.data, std::to_string(same.cols));
    const cv::Mat half = ssimAlignNearest(a, cv::Size(32, 32));
    c.chk("最近邻对齐到目标网格（尺寸 = 目标）", half.rows == 32 && half.cols == 32,
        std::to_string(half.rows));
    // ⚠ 靶必须带**非周期**成分：`a` 本身的纹理是 4 像素周期 ⟹ 2× 最近邻抽稀再放大回来**恰好**
    //   复原（实测 1.0000000000），那不是算子坏了，是靶挑错了（这条一开始就是这么写红的）。
    //   换成叠加了逐像素伪噪声的同源图后：实测 0.9754993808。
    const cv::Mat noisy = addDeterministicNoise(a, 0.01);
    // 最近邻不做平均 ⟹ 抽稀后的图与原图**必然**不同（若这里给出 1.0，说明有人把对齐写成了
    // 恒等返回，跨 extent 比较就会「永远绿」）。
    cv::Mat halfUp;
    cv::resize(ssimAlignNearest(noisy, cv::Size(32, 32)), halfUp, cv::Size(64, 64), 0.0, 0.0,
        cv::INTER_NEAREST);
    const SsimStat al = ssimStat(noisy, halfUp, cv::Mat(), 1.0);
    c.chk("2× 抽稀再放大回来 ≠ 原图（对齐不是恒等；否则跨 extent 比较永远绿）",
        al.ssim < 1.0, f6(al.ssim));
    c.chk("非正目标尺寸必须抛",
        throwsStd([&] { (void)ssimAlignNearest(a, cv::Size(0, 32)); }));
}

}  // namespace Knodax::imgqa
