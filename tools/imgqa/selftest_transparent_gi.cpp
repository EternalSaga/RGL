// selftest_transparent_gi.cpp —— `transparent-gi`（透明段消费 RTGI）**度量层 + 前置守卫**
// 自检（无引擎）。
//
// 另立 TU 的理由 = 该仪器的改动缝（红度算子 / 颜色阈值闭式 / 区域互斥）与既有仪器不同：
// 之前没有一条判据用**色相比值**。切法先例 = `selftest_cutout.cpp` / `selftest_blend_lit.cpp`
// （一台仪器一个自检 TU，跨 TU 只共享 `selftest.h` 的 Checker）。
//
// ## 这几条钉的是「算子数的是我说的那个量」
//   ① 红度：50% 红 + 50% 白（通道值 = 红块 R 的中性色）的闭式锚点 = 0.5；BGR 通道序
//      （读错通道会把 0.0 读成 1.0）；
//      全黑不产生 NaN；输入类型不对即抛。
//   ② 区域多边形包含：中心在内、外侧不在内、左下角外不在内（与 shadow-cutout 共用同一份
//      点-多边形算子，不在这边抄第二份）；区域均值是「多边形内像素数」而非外接盒。
//   ③ 三条判决线在阈值线两侧各一条：J1 3/4 = 0.75 恰过、0.725 红；J2 0.06 过、0.04 红；
//      J3 1.0 过、0.5 红。
//   ④ 前置抛出：缺靶文件 / 采集尺寸不符 / 场景摆反（负对比）/ 区域相交 / 相机不一致。
//   ⑤ 三条判据已挂号（改名漏挂 = verdictFor 运行期才炸）。
//
// ## 变异红线（哪个变异让我红）
//   · 红度读 B 通道（OpenCV BGR 序写反）→ ① 的 (0,0,255) 锚点从 1.0 变 0.0，红。
//   · 红度分母写成 R 或 R+G → 50% 白 的闭式锚点 0.5 偏离。
//   · 全黑不钳 eps → 0/0 = NaN，`c.chk` 的 `std::isfinite` 断言红。
//   · 阈值比较写成 `>` 而不是 `>=` → J1 的 3/4 边界锚点红。
//   · 区域均值用外接盒分母 → 三角形锚点 20/15 变 20/36（与 cutout 的同一份算子一起红）。
//   · 删掉互斥守卫 → 两个相同屏幕四边形照常通过，交集锚点红。
#include "selftest.h"

#include "cli.h"
#include "imgqa.h"
#include "shadow_cutout_metric.h"  // cutoutPointInPolygon：与 shadow-cutout 的多边形算子同一份
#include "transparent_gi.h"
#include "transparent_gi_metric.h"

#include <opencv2/core.hpp>

#include <array>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

cv::Point2d pt(double x, double y)
{
    return cv::Point2d(x, y);
}

/// 10×10 场，值 = 列下标（用于三角形区域的分母锚点）。
cv::Mat xField(int cols, int rows)
{
    cv::Mat m(rows, cols, CV_64FC1);
    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < cols; ++x)
            m.at<double>(y, x) = static_cast<double>(x);
    return m;
}

const Verdict* findVerdict(const std::vector<Verdict>& vs, const char* name)
{
    for (const auto& v : vs)
        if (v.name == name)
            return &v;
    return nullptr;
}

/// 造一个只有屏幕多边形的靶（互斥守卫只吃 screen；世界角点/相机不参与）。
void addSquare(TransparentGiTarget& t, const char* role, double x0, double y0)
{
    TransparentGiRegion r;
    r.role = role;
    constexpr double kSide = 20.0;
    r.screen = {pt(x0, y0), pt(x0 + kSide, y0), pt(x0 + kSide, y0 + kSide),
        pt(x0, y0 + kSide)};
    t.regions.push_back(std::move(r));
}

}  // namespace

/// `transparent-gi` 度量层：红度算子 / 区域多边形 / 三条判决线两侧 / 前置守卫 / 挂号。
/// 期望全部来自闭式，不启引擎、不读图。
void testTransparentGi(Checker& c)
{
    // ── ① 红度算子：50% 红 (255,0,0) + 50% 白 (255,255,255) ⟹ 恰 0.5 ─────────────
    // 为什么中性取**白**而不是中灰：算子 R/(R+G+B) 是非线性的——(255,0,0) 与 (128,128,128)
    // 各半给 (191.5,64,64) ⟹ 红度 0.60；只有中性色的每个通道都等于红块的 R（=255）才得到
    // 恰 0.5。这是闭式锚点，不是把「灰」偷换成「白」：本靶的中性参照是接近白的中性条。
    c.chk("transparent-gi 红度：50% 红 + 50% 白（通道值 = 红块 R 的中性色）⟹ 0.5",
        std::abs(transparentGiRednessRgb(255.0, 127.5, 127.5) - 0.5) < 1e-12);
    c.chk("transparent-gi 红度：纯红 = 1", std::abs(transparentGiRednessRgb(255.0, 0.0, 0.0) - 1.0) < 1e-12);
    c.chk("transparent-gi 红度：纯白 = 1/3",
        std::abs(transparentGiRednessRgb(255.0, 255.0, 255.0) - 1.0 / 3.0) < 1e-12);
    c.chk("transparent-gi 红度：全黑 = 0（eps 挡住 0/0，不是 NaN）",
        transparentGiRednessRgb(0.0, 0.0, 0.0) == 0.0);
    c.chk("transparent-gi 红度：负通道即抛",
        throwsStd([] { (void)transparentGiRednessRgb(-1.0, 0.0, 0.0); }));
    {
        // OpenCV 的通道序是 BGR：第一像素纯红、第二像素纯蓝。读反了会给 (0,1)。
        cv::Mat bgr(1, 2, CV_8UC3);
        bgr.at<cv::Vec3b>(0, 0) = cv::Vec3b(0, 0, 255);    // B=0,G=0,R=255
        bgr.at<cv::Vec3b>(0, 1) = cv::Vec3b(255, 0, 0);    // B=255,G=0,R=0
        const cv::Mat f = transparentGiRedness(bgr);
        c.chk("transparent-gi 红度：BGR 序读 R 通道（纯红=1、纯蓝=0）",
            f.at<double>(0, 0) == 1.0 && f.at<double>(0, 1) == 0.0);
        c.chk("transparent-gi 红度：非 CV_8UC3 输入即抛",
            throwsStd([&] { (void)transparentGiRedness(cv::Mat(2, 2, CV_64FC1)); }));
    }

    // ── ② 区域多边形：中心在内 / 外侧不在内 / 边界不算内；均值分母是多边形内像素数 ──
    const std::vector<cv::Point2d> square{pt(2.0, 2.0), pt(7.0, 2.0), pt(7.0, 7.0),
        pt(2.0, 7.0)};
    c.chk("transparent-gi 区域：中心 (4.5,4.5) 在多边形内", cutoutPointInPolygon(square, 4.5, 4.5));
    c.chk("transparent-gi 区域：(1.5,4.5) 不在多边形内", !cutoutPointInPolygon(square, 1.5, 4.5));
    c.chk("transparent-gi 区域：左下角外 (2.0,1.9) 不在多边形内", !cutoutPointInPolygon(square, 2.0, 1.9));
    {
        const std::vector<cv::Point2d> tri{pt(0.0, 0.0), pt(6.0, 0.0), pt(0.0, 6.0)};
        c.chk("transparent-gi 区域均值：三角形内 sum(x)/15 = 20/15（分母不是 bbox）",
            std::abs(transparentGiRegionMean(xField(10, 10), tri) - 20.0 / 15.0) < 1e-12);
        c.chk("transparent-gi 区域均值：常数场 0.4 → 恰 0.4",
            std::abs(transparentGiRegionMean(cv::Mat(10, 10, CV_64FC1, cv::Scalar(0.4)),
                         square) - 0.4) < 1e-12);
        c.chk("transparent-gi 区域均值：多边形内 0 像素即抛（0/0 的「没有信号」是假绿）",
            throwsStd([] {
                (void)transparentGiRegionMean(xField(10, 10),
                    {pt(20.0, 20.0), pt(24.0, 20.0), pt(24.0, 24.0), pt(20.0, 24.0)});
            }));
    }

    // ── ③ 三条判决线：阈值线两侧各一条 ───────────────────────────────────────────
    {
        std::vector<Verdict> vs;
        pushTransparentGiConsumedVerdict(vs, 3.0, 4.0, 0.5);  // 3/4 = 0.75 恰过
        const Verdict* v = findVerdict(vs, "transparent-gi-consumed");
        c.chk("transparent-gi J1：比值 = 0.75 恰过（>= 不是 >）", v != nullptr && v->ok);
        vs.clear();
        pushTransparentGiConsumedVerdict(vs, 2.9, 4.0, 0.5);  // 0.725 红
        v = findVerdict(vs, "transparent-gi-consumed");
        c.chk("transparent-gi J1：比值 = 0.725 红", v != nullptr && !v->ok);
    }
    {
        std::vector<Verdict> vs;
        pushTransparentGiContrastVerdict(vs, 0.56, 0.55, 0.50);  // 差 0.06 / 0.05
        const Verdict* v = findVerdict(vs, "transparent-gi-scene-contrast");
        c.chk("transparent-gi J2：ref−neutral = 0.06 过", v != nullptr && v->ok);
        vs.clear();
        pushTransparentGiContrastVerdict(vs, 0.54, 0.55, 0.50);  // 差 0.04（blend 红）
        v = findVerdict(vs, "transparent-gi-scene-contrast");
        c.chk("transparent-gi J2：ref_blend−neutral = 0.04 红（一条不够即红）",
            v != nullptr && !v->ok);
    }
    {
        std::vector<Verdict> vs;
        pushTransparentGiOpaqueVerdict(vs, 1.0, 1.0);
        const Verdict* v = findVerdict(vs, "transparent-gi-opaque-twin");
        c.chk("transparent-gi J3：OPAQUE 比值 = 1.0 过", v != nullptr && v->ok);
        vs.clear();
        pushTransparentGiOpaqueVerdict(vs, 0.5, 1.0);
        v = findVerdict(vs, "transparent-gi-opaque-twin");
        c.chk("transparent-gi J3：OPAQUE 比值 = 0.5 红", v != nullptr && !v->ok);
    }

}

/// `transparent-gi` **前置守卫 + 挂号**（与度量层切开：这一半测的是「这次测量有没有意义」，
/// 不是红度算得对不对；拆函数的缝 = 护栏的单函数 120 行）。
void testTransparentGiGuards(Checker& c)
{
    // ── ④ 前置守卫：缺靶 / 尺寸 / 摆反 / 相交 / 相机，各一条抛 ──────────────────
    {
        const std::filesystem::path models
            = std::filesystem::path(projectRoot()) / "build/kdx/models";
        c.chk("transparent-gi 前置：缺靶文件即抛（消息给生成命令）",
            throwsStd([&] { requireTransparentGiTargetFiles(models, "transparent_gi_selftest_missing"); }));
        c.chk("transparent-gi 前置：采集尺寸与 manifest 不符即抛",
            throwsStd([] { requireTransparentGiCaptureSize(1279, 720, 1280, 720); }));
        c.chk("transparent-gi 前置：manifest 画幅与钉死常量不符即抛",
            throwsStd([] { requireTransparentGiCaptureSize(1280, 720, 640, 360); }));
        c.chk("transparent-gi 前置：redness(ref) − redness(neutral) 为负即抛（场景摆反）",
            throwsStd([] { requireTransparentGiContrastPositive(0.30, 0.40, 0.50); }));

        TransparentGiTarget ok;
        addSquare(ok, "a", 0.0, 0.0);
        addSquare(ok, "b", 100.0, 0.0);
        addSquare(ok, "c", 0.0, 100.0);
        addSquare(ok, "d", 100.0, 100.0);
        addSquare(ok, "e", 200.0, 0.0);
        ok.redScreen = {pt(200.0, 200.0), pt(220.0, 200.0), pt(220.0, 220.0),
            pt(200.0, 220.0)};
        ok.redInFrame = true;
        c.chk("transparent-gi 前置：五个区域 + 红块互不重叠时通过",
            !throwsStd([&] { requireTransparentGiScreenDisjoint(ok); }));

        TransparentGiTarget dup = ok;
        dup.regions[1].screen = dup.regions[0].screen;
        c.chk("transparent-gi 前置：两个区域屏幕四边形相交即抛",
            throwsStd([&] { requireTransparentGiScreenDisjoint(dup); }));
        TransparentGiTarget redHit = ok;
        redHit.redScreen = redHit.regions[2].screen;
        c.chk("transparent-gi 前置：区域与红块屏幕四边形相交即抛",
            throwsStd([&] { requireTransparentGiScreenDisjoint(redHit); }));
    }
    {
        Engine::Camera a;
        a.position = {0.0, 1.0, 6.0};
        a.target = {0.0, 1.0, 0.0};
        a.fovDegrees = 45.0;
        Engine::Camera b = a;
        c.chk("transparent-gi 前置：相机与 manifest 一致时通过",
            !throwsStd([&] { requireTransparentGiCameraAgreement(a, b); }));
        b.target = {0.0, 1.0, 0.1};
        c.chk("transparent-gi 前置：相机与 manifest 不一致即抛（区域会框错几何）",
            throwsStd([&] { requireTransparentGiCameraAgreement(a, b); }));
    }

    // ── ⑤ 三条判据必须挂号 + 子命令必须进 CLI 注册表 ───────────────────────────
    for (const char* name : {"transparent-gi-consumed", "transparent-gi-scene-contrast",
             "transparent-gi-opaque-twin"}) {
        bool found = false;
        for (const auto& j : registeredJudgments())
            found = found || std::string(j.name) == name;
        c.chk("transparent-gi 判据已挂号进注册表", found, name);
    }
    c.chk("transparent-gi 子命令已进 CLI 注册表", findSubcommand("transparent-gi") != nullptr);
}

}  // namespace Knodax::imgqa
