//
// selftest_region_crops.cpp —— 「**把一块区域画给人看**」这一族画法的闭式自检
// （被测对象 = `region_crops.{h,cpp}`：开窗 / 压暗 / 放大 / 色带 / 色标 / 三联拼图 / 差分与量程 /
// 图名 / `--crop-rows` 解析）。
//
// ## 为什么另立一枚 TU（缝 = 被测对象，不是「哪个文件有空位」）
//
// `selftest_region_motion.cpp` 钉的是**读数**（阶梯配对、三列怎么折进掩膜、地板门、JSON 形状），
// 本文件钉的是**画法**（同一批读数怎么变成一张能让人核对的图）。两族的改动原因不同：换一档量程
// 或换一条色带 ⟹ 只有本文件该红；改聚合口径 ⟹ 只有那边该红。挤在一起时（实测
// `selftest_region_motion.cpp` 589 代码行 > 500）改一条腿要翻另一条腿的 fixture。生产代码侧的
// 同一条缝 = `region_crops.*` ↔ `region_motion.*`；因此**图名单**那一族（`selectMotionCropRows`
// 住在 `region_motion.cpp`）留在原文件，不跟过来。
//
// ## 这批为什么值得把画法钉死（不是装饰）
//
// 上一批的滞后差分图被用户否掉：「像湿面地面的二值化放大，无法分辨到底好不好」。两条成因都在画法上
// —— ① 灰度 + 跨图统一量程 0.02 ⟹ 最脏的整片削顶、最安静的整片黑；② 差分图旁边没有它的两个输入
// ⟹ 亮斑对不回是哪块结构。所以下面每条断言都对着一件具体的事：色带端点逐位、亮度单调、与参照 LUT
// 对拍、「拿 max 当量程」这个反例必须红、色标真的画在图里、拼图尺寸逐位、标签真的落到像素上、
// 非有限像素不许当 0 画成黑。
#include "selftest.h"

#include "region_bands.h"
#include "region_crops.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>  // applyColorMap（只给色带对拍当参照物，产品路径不调它）

namespace Knodax::imgqa {
namespace {

void checkCropDrawing(Checker& c)
{
    // 窗口 = bbox 外扩 8（两侧都扩：(10,10,4,4) → (2,2,20,20)）。写成只扩右下也会「看着像」，
    // 而跨臂比图时左右两块上下文不一样 = 两张图不同窗，而 JSON 里的 window 会跟着一起骗人。
    cv::Mat mask = cv::Mat::zeros(64, 64, CV_8UC1);
    mask(cv::Rect(10, 10, 4, 4)).setTo(255);
    const cv::Rect win = cropWindow(mask, cv::Size(64, 64));
    c.chk("裁剪窗口 = 掩膜 bbox 两侧各外扩 8 px（(10,10,4,4) → (2,2,20,20)）",
        win == cv::Rect(2, 2, 20, 20), std::to_string(win.x) + "," + std::to_string(win.y) + ","
            + std::to_string(win.width) + "x" + std::to_string(win.height));
    // 掩膜贴左边界：x0 夹到 0（不许越界：OpenCV 的 ROI 越界是崩，不是补黑）
    cv::Mat edge = cv::Mat::zeros(16, 16, CV_8UC1);
    edge(cv::Rect(0, 0, 2, 2)).setTo(255);
    c.chk("裁剪窗口：掩膜贴画面边界时夹回来（(0,0,2,2) → (0,0,10,10)，不是 (−8,−8,…)）",
        cropWindow(edge, cv::Size(16, 16)) == cv::Rect(0, 0, 10, 10));
    c.chk("空掩膜出图 = 抛（没有掩膜就没有「这块是区域」，压暗整幅是冒充判据图的灰图）",
        throwsStd([&] { (void)cropWindow(cv::Mat(), cv::Size(16, 16)); }));
    // 压暗方向（🔴 阳性锚点：反了就变成「把要看的那块压暗」，图上看着更像噪声而指标没意见）
    cv::Mat bgr(64, 64, CV_8UC3, cv::Scalar(200, 200, 200));
    const cv::Mat dimmed = dimOutsideMask(bgr, mask, kCropOutsideFactor);
    c.chk("压暗：区域内原亮度不动（200），区域外压到 25%（200→50）",
        dimmed.at<cv::Vec3b>(11, 11)[0] == 200 && dimmed.at<cv::Vec3b>(0, 0)[0] == 50,
        std::to_string(dimmed.at<cv::Vec3b>(0, 0)[0]));
    cv::Mat flipped;
    cv::bitwise_not(mask, flipped);
    const cv::Mat dimmedFlip = dimOutsideMask(bgr, flipped, kCropOutsideFactor);
    c.chk("同一张图给**反掩膜** ⟹ 区域内变 50、区域外仍 200（方向反了会红，而不是看着都像噪声）",
        dimmedFlip.at<cv::Vec3b>(11, 11)[0] == 50 && dimmedFlip.at<cv::Vec3b>(0, 0)[0] == 200);
    c.chk("区域外系数 >1 = 抛（那是把区域外**提亮**，另一种图）",
        throwsStd([&] { (void)dimOutsideMask(bgr, mask, 1.5); }));
    const cv::Mat big = upscaleNearest(dimmed(cv::Rect(0, 0, 4, 4)));
    c.chk("放大 = 2× 最近邻（4×4 → 8×8 且值原样，不插值 = 不造出图里没有的过渡）",
        big.rows == 8 && big.cols == 8 && big.at<cv::Vec3b>(7, 7)[0] == 50);
    // 图名里的**腿**（dolly / truck）不是装饰：两本的行号、区域名、band 全一样，只有位移方向
    // 不同。truck 批的图挂着 `dollyNN` 的名字，事后按文件名拼读数就会把横移当推拉。
    c.chk("图名（dolly 腿）= <arm>_<cam>_dolly<slot 两位>_<region>_<band>_x2.png",
        motionCropName("N2", "A", 16, "pavement_wet", bandName(Band::Far), "dolly")
            == "N2_A_dolly16_pavement_wet_far_x2.png",
        motionCropName("N2", "A", 16, "pavement_wet", bandName(Band::Far), "dolly"));
    c.chk("图名（truck 腿）= 同一处但行号前缀是 truck（两条腿的图不会互相冒充）",
        motionCropName("N2", "A", 16, "pavement_wet", bandName(Band::Far), "truck")
            == "N2_A_truck16_pavement_wet_far_x2.png",
        motionCropName("N2", "A", 16, "pavement_wet", bandName(Band::Far), "truck"));
    c.chk("图名（反向）：腿名空 = 回落 dolly（旧调用方逐位不变），不是拼出 `_16_` 那种缺前缀的名",
        motionCropName("N2", "A", 16, "pavement_wet", bandName(Band::Far), "")
            == "N2_A_dolly16_pavement_wet_far_x2.png");
    std::string why;
    const std::vector<int> slots = parseCropSlots("24,0,16,0", why);
    c.chk("--crop-rows 解析：乱序 + 重复 → 升序去重（24,0,16,0 → 0,16,24）且不出声",
        why.empty() && slots == std::vector<int> { 0, 16, 24 }, why);
    c.chk("--crop-rows 空串 = 「不出图」这个合法状态（空清单 + 不出声），不是非法",
        parseCropSlots("", why).empty() && why.empty());
    c.chk("--crop-rows 写坏（空段 / 负号）= 拒跑并出声（静默少一个位置 = 图名单进 JSON 却是缺的）",
        parseCropSlots("0,,16", why).empty() && !why.empty()
            && parseCropSlots("0,-1", why).empty() && !why.empty(),
        why);
}


// ── 滞后差值图（`lag` 唯一能被肉眼核对的形态）：线性域相减 + 按图取分位的量程 ──
//
// 为什么要有这类图：`lag` 的定义是「同一位姿、进场那张 vs 出场那张」的差，**单帧图里不存在**
// 这个东西。所以肉眼能核对的只有噪点（火点列）与糊（DCR 列），滞后列此前只能靠读数。

// ── 上色这一族（`region_crops.cpp` 的色带 / 色标 / 拼图）──
//
// 上一批的差分图被否掉，两条成因都在**画法**上而不是判据上：① 灰度 + 跨图统一量程 ⟹ 最脏的整片
// 削顶、最安静的整片黑；② 差分图旁边没有它的两个输入 ⟹ 亮斑对不回是哪块结构。下面拆成
// `checkColorbandOps`（色带本体）与 `checkColorPanelOps`（上色 / 色标 / 拼图）两条，
// 各 15 以内认知复杂度，改动原因也不同（换色带 vs 换画法排版）。
/// 调试用：把 BGR 三元组写成 "r,g,b"（对拍失败时要能一眼看出是不是通道翻了）。
std::string colorTriple(const cv::Vec3b& v)
{
    return std::to_string(v[2]) + "," + std::to_string(v[1]) + "," + std::to_string(v[0]);
}

/**
 * 色带本体（`viridisBgr`）：端点逐位、亮度单调、与参照 LUT 逐格对拍。
 *
 * 三条各堵一种坏法：锚点抄错 / 通道顺序翻（端点红）、锚点顺序写反或插值符号错（单调红）、
 * 色带整个换掉却没人说（与参照 LUT 对拍红）。上一批的图"看不懂"，一半成因是灰度把量程压成
 * 两档，所以这条口径现在有机判据，不再靠看图的人的意见。
 */
void checkColorbandOps(Checker& c)
{
    const cv::Vec3b dark = viridisBgr(0.0);
    const cv::Vec3b bright = viridisBgr(1.0);
    c.chk("viridis 端点逐位 = 公开取值（0 → RGB(68,1,84)，1 → RGB(253,231,37)）",
        dark[2] == 68 && dark[1] == 1 && dark[0] == 84 && bright[2] == 253 && bright[1] == 231
            && bright[0] == 37,
        std::to_string(dark[2]) + "," + std::to_string(dark[1]) + "," + std::to_string(dark[0])
            + " → " + std::to_string(bright[2]) + "," + std::to_string(bright[1]) + ","
            + std::to_string(bright[0]));
    bool mono = true;
    double prev = -1.0;
    for (int i = 0; i <= 255; ++i) {
        const cv::Vec3b b = viridisBgr(static_cast<double>(i) / 255.0);
        const double luma = 0.299 * b[2] + 0.587 * b[1] + 0.114 * b[0];
        if (luma < prev - 1e-9)
            mono = false;
        prev = luma;
    }
    c.chk("色带亮度单调不减（0…255 全格扫过）：这条就是「灰度二值化」被换掉的理由 —— 同一段量程"
          "在灰度里挤成一团，在色带上是连续可分的",
        mono);
    cv::Mat ramp(1, 256, CV_8UC1);
    for (int i = 0; i < 256; ++i)
        ramp.at<uint8_t>(0, i) = static_cast<uint8_t>(i);
    cv::Mat ref;
    cv::applyColorMap(ramp, ref, cv::COLORMAP_VIRIDIS);  // 只当**参照物**（产品路径不调 OpenCV 的 LUT）
    int worst = 0;
    for (int i = 0; i < 256; ++i)
        for (int ch = 0; ch < 3; ++ch)
            worst = std::max(worst,
                std::abs(static_cast<int>(ref.at<cv::Vec3b>(0, i)[ch])
                    - static_cast<int>(viridisBgr(static_cast<double>(i) / 255.0)[ch])));
    c.chk("自算 9 锚点插值 vs 本 OpenCV 自带 VIRIDIS LUT：逐格对拍，偏差必须小到人眼分不出色相档"
          "（锚点抄错 / 插值写反就会在这里红）",
        worst <= 12, "worst=" + std::to_string(worst) + "/255 ｜ i=0 参照 "
            + colorTriple(ref.at<cv::Vec3b>(0, 0)) + " 自算 " + colorTriple(viridisBgr(0.0))
            + " ｜ i=64 参照 " + colorTriple(ref.at<cv::Vec3b>(0, 64)) + " 自算 "
            + colorTriple(viridisBgr(64.0 / 255.0)) + " ｜ i=128 参照 "
            + colorTriple(ref.at<cv::Vec3b>(0, 128)) + " 自算 "
            + colorTriple(viridisBgr(128.0 / 255.0)) + " ｜ i=192 参照 "
            + colorTriple(ref.at<cv::Vec3b>(0, 192)) + " 自算 "
            + colorTriple(viridisBgr(192.0 / 255.0)) + " ｜ i=255 参照 "
            + colorTriple(ref.at<cv::Vec3b>(0, 255)) + " 自算 "
            + colorTriple(viridisBgr(1.0)));
}

/**
 * 上色 / 色标 / 三联拼图：非有限不许当 0、色标必须画在图里、拼图尺寸逐位、标签真的落墨、
 * 窄窗口截断不崩。（量程本身怎么挑在 `checkLagDiffOps`。）
 */
void checkColorPanelOps(Checker& c)
{
    const cv::Vec3b dark = viridisBgr(0.0);
    const cv::Vec3b bright = viridisBgr(1.0);

    cv::Mat d(24, 24, CV_32FC1);
    for (int y = 0; y < d.rows; ++y)
        for (int x = 0; x < d.cols; ++x)
            d.at<float>(y, x) = static_cast<float>(x) / static_cast<float>(d.cols - 1);
    d.at<float>(12, 12) = std::numeric_limits<float>::quiet_NaN();  // 两端留给"该是多少"的断言
    const cv::Mat col = colorizeLinear(d, 1.0);
    c.chk("colorizeLinear：0 → 色带起点、1.0 → 色带末点、**NaN → 品红**（黑在这类图上已经是「没变化」"
          "的含义，与「没数据」不能撞同一个颜色）",
        col.type() == CV_8UC3 && col.at<cv::Vec3b>(0, 0) == dark
            && col.at<cv::Vec3b>(23, 23) == bright && col.at<cv::Vec3b>(12, 12)[0] == kNonFiniteB
            && col.at<cv::Vec3b>(12, 12)[1] == kNonFiniteG && col.at<cv::Vec3b>(12, 12)[2] == kNonFiniteR,
        "起点 " + colorTriple(col.at<cv::Vec3b>(0, 0)) + " 末点 " + colorTriple(col.at<cv::Vec3b>(23, 23))
            + " NaN " + colorTriple(col.at<cv::Vec3b>(12, 12)));
    c.chk("色带图喂非法量程 = 抛（自适应的是**取值规则**，不是「可以没有刻度」）",
        throwsStd([&] { (void)colorizeLinear(d, 0.0); }));
    const cv::Mat panel = grayPanelFromLinear(d, 1.0);
    c.chk("三联图的左右两格 = 灰度（B=G=R，不额外引入「这是什么色带」的疑问），NaN 同样品红",
        panel.at<cv::Vec3b>(5, 5)[0] == panel.at<cv::Vec3b>(5, 5)[1]
            && panel.at<cv::Vec3b>(5, 5)[1] == panel.at<cv::Vec3b>(5, 5)[2]
            && panel.at<cv::Vec3b>(12, 12)[1] == kNonFiniteG);
    const cv::Mat bar = appendColorbar(col, 0.5, "viridis 0 ... 0.5");
    c.chk("色标**画在图里**：宽度不变、高度 += 色条 + 文字块、渐变两端 = 色带两端"
          "（拿到 PNG 就能自证刻度，不必回头翻 JSON）",
        bar.cols == col.cols && bar.rows == col.rows + kColorbarBarPx + kColorbarTextPx
            && bar.at<cv::Vec3b>(col.rows, 0) == dark && bar.at<cv::Vec3b>(col.rows, bar.cols - 1) == bright,
        std::to_string(bar.rows) + " vs " + std::to_string(col.rows));
    c.chk("色标喂非法量程 = 抛", throwsStd([&] { (void)appendColorbar(col, 0.0, "x"); }));
    // 窄窗口（竖长的栏杆 / 枝条形区域）：色标说明比图本身还宽。溢出=丢信息，崩=丢整张图。
    const cv::Mat narrow = colorizeLinear(cv::Mat(8, 20, CV_32FC1, cv::Scalar(0.5f)), 1.0);
    const cv::Mat narrowBar = appendColorbar(narrow, 1.0,
        "viridis 0 ... p99 = 0.06925  linear luma  |d| = out f1314 - in f1250");
    c.chk("窄窗口的色标：文字按宽度截断（不崩、不越界），色条仍占满整幅宽度（刻度至少还在）",
        narrowBar.cols == narrow.cols && narrowBar.rows == narrow.rows + kColorbarBarPx + kColorbarTextPx
            && viridisBgr(0.0) == narrowBar.at<cv::Vec3b>(narrow.rows, 0)
            && viridisBgr(1.0) == narrowBar.at<cv::Vec3b>(narrow.rows, narrow.cols - 1));
    const cv::Mat trip = hstackPanels({ panel, panel, col });
    c.chk("三联拼图 = 三格并排 + 两条分隔条（宽 = 3w + 2·gap，高不变）",
        trip.cols == 3 * d.cols + 2 * kPanelGapPx && trip.rows == d.rows,
        std::to_string(trip.cols) + "x" + std::to_string(trip.rows));
    c.chk("面板高度不齐 = 抛（基线对不齐的并排图会自己造出一条「接缝」）",
        throwsStd([&] {
            (void)hstackPanels({ panel, grayPanelFromLinear(cv::Mat(8, 8, CV_32FC1, cv::Scalar(0.f)), 1.0) });
        }));
    cv::Mat lab = panel.clone();
    const cv::Mat before = lab.clone();
    drawPanelLabel(lab, "in f1250 luma 0...0.8");
    // `Mat::!=` 在多通道上返回**同通道数**的 CV_8U（不是单通道掩膜）⟹ countNonZero 会当场断言
    // （实跑撞到过一次）。逐通道求和既绕过这点，也比"看一个通道"更严。
    const cv::Scalar changed = cv::sum(lab != before);
    c.chk("面板标签真的落到了像素上（putText 静默失败 / 字体没有这些字形时，三联图就没有任何"
          "「哪格是谁」的说明 —— 这条是那个失效形态的阳性锚点）",
        changed[0] + changed[1] + changed[2] > 0.0,
        std::to_string(static_cast<int>(changed[0] + changed[1] + changed[2])));
    c.chk("空面板清单 = 抛（拼出一张空图会被读成「这块区域没画出东西」）",
        throwsStd([&] { (void)hstackPanels({}); }));
}

void checkLagDiffOps(Checker& c)
{
    // 线性域相减（🔴 不许用 PNG：两套映射之差实测 68 LSB，而同位姿往返残差 0.12 LSB）
    cv::Mat a(4, 4, CV_32FC1, cv::Scalar(0.1f));
    cv::Mat b(4, 4, CV_32FC1, cv::Scalar(0.075f));
    const cv::Mat d = absDiffLinear(a, b);
    c.chk("|出场 − 进场| 在线性域算（0.1 − 0.075 = 0.025，CV_32FC1），尺寸对不上 = 抛",
        d.depth() == CV_32F && std::abs(d.at<float>(2, 2) - 0.025f) < 1e-8f
            && throwsStd([&] { (void)absDiffLinear(a, cv::Mat(5, 4, CV_32FC1, cv::Scalar(0.f))); }),
        std::to_string(d.at<float>(0, 0)));
    c.chk("差值图喂字节域（CV_64FC1）= 抛：那说明相减的两端不是同一个来源",
        throwsStd([&] {
            (void)absDiffLinear(cv::Mat(4, 4, CV_64FC1), cv::Mat(4, 4, CV_64FC1));
        }));
    // 量程：**按图取分位**（p99 看结构 / p50 看中位数量级），数值逐张画进色标并落清单。
    // 上一批用的是跨图统一的 0.02，实跑的结论是「看不懂」：湿面（mean|Δ| 0.0247、max 80）整片
    // 削顶成白、安静区域整片黑。这两条断言就是那段结论的机器版本。
    cv::Mat v(2, 2, CV_32FC1, cv::Scalar(0.0f));
    v.at<float>(0, 1) = 0.02f;   // = 该区域的 p99（本轮要当量程）
    v.at<float>(1, 0) = 0.002f;  // = 量程的 1/10（中位量级）
    v.at<float>(1, 1) = 80.0f;   // = 单颗火点（max，本批实测湿面就是这个量级）
    const cv::Mat gray = grayFromLinear(v, 0.02);
    c.chk("量程取 p99：量程处 = 255、1/10 量程 = 26、火点只削自己那一格（图不是整片白）",
        gray.type() == CV_8UC1 && gray.at<uint8_t>(0, 0) == 0 && gray.at<uint8_t>(0, 1) == 255
            && gray.at<uint8_t>(1, 1) == 255 && gray.at<uint8_t>(1, 0) == 26,
        std::to_string(gray.at<uint8_t>(1, 0)));
    const cv::Mat byMax = grayFromLinear(v, 80.0);
    c.chk("反例（上一批的成因）：拿 max 当量程 ⟹ 0.02 与 0.002 全落进 0 = 整片黑 ⟹ 「变没变」读不出来",
        byMax.at<uint8_t>(0, 1) == 0 && byMax.at<uint8_t>(1, 0) == 0,
        std::to_string(byMax.at<uint8_t>(0, 1)) + "/" + std::to_string(byMax.at<uint8_t>(1, 0)));
    std::string why;
    c.chk("pickScaleLinear：分位是正有限数就用它、**不换档**（why 必须留空）",
        std::abs(pickScaleLinear(0.02, 80.0, why) - 0.02) < 1e-15 && why.empty(), why);
    c.chk("分位不是正数而 max > 0 ⟹ 退到 max，并把换档理由交出来（退化不许静默）",
        std::abs(pickScaleLinear(0.0, 80.0, why) - 80.0) < 1e-15 && !why.empty(), why);
    c.chk("样本全为 0（两帧逐像素相同）⟹ 兜底量程 + 理由：图整片最暗是「没有变化」这个真值，"
          "不是画不出来",
        pickScaleLinear(0.0, 0.0, why) == kScaleFallbackLinear && !why.empty(), why);
    c.chk("NaN 分位也撑不出非法量程（返回值必须可用作除数）",
        std::isfinite(pickScaleLinear(std::numeric_limits<double>::quiet_NaN(), 0.5, why))
            && !why.empty());
    // 掩膜内的 |Δ| 统计（喂给表用的同一把描述统计）
    cv::Mat src(4, 4, CV_32FC1, cv::Scalar(0.02f));
    src.at<float>(0, 0) = std::numeric_limits<float>::quiet_NaN();
    cv::Mat mask = cv::Mat::zeros(4, 4, CV_8UC1);
    mask(cv::Rect(0, 0, 2, 2)).setTo(255);
    const std::vector<double> vals = maskedFiniteValues(src, mask);
    c.chk("掩膜内取值只收掩膜内、且非有限剔除并如实（4 格里 1 格是 NaN ⟹ 3 个样本）",
        vals.size() == 3, std::to_string(vals.size()));
    c.chk("滞后图命名：不带 slot（它属于位姿对而不是一行），**量程档写进文件名**（跨批引用的句柄）",
        motionLagDiffName("N0", "A", "pavement_wet", bandName(Band::Near), "p99")
                == "N0_A_lagdiff_p99_pavement_wet_near_x2.png"
            && motionLagDiffName("N0", "A", "pavement_wet", bandName(Band::Near), "p50")
                == "N0_A_lagdiff_p50_pavement_wet_near_x2.png",
        motionLagDiffName("N0", "A", "pavement_wet", bandName(Band::Near), "p50"));
    c.chk("三联图与交付外观图各自把「回答哪个问题」写进名字（lagtriplet = 变了的那块原来是哪块；"
          "beauty = 糊不糊噪不噪）",
        motionLagTripletName("N0", "A", "foliage", bandName(Band::Far))
                == "N0_A_lagtriplet_foliage_far_x2.png"
            && beautyCropName("N0", "A", "foliage", bandName(Band::Far))
                == "N0_A_beauty_foliage_far_x2.png",
        beautyCropName("N0", "A", "foliage", bandName(Band::Far)));
}

}  // namespace

void checkRegionCropsAll(Checker& c)
{
    checkCropDrawing(c);
    checkColorbandOps(c);   // 色带本体（先钉尺子）
    checkColorPanelOps(c);  // 上色 / 色标 / 三联拼图（再钉画法）
    checkLagDiffOps(c);
}

}  // namespace Knodax::imgqa
