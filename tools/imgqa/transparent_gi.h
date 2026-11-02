#ifndef RGL_IMGQA_TRANSPARENT_GI_H
#define RGL_IMGQA_TRANSPARENT_GI_H
// transparent-gi 仪器内部头 —— 跨 TU 面（类型 + 声明 + 量具常数）的唯一出处。
// 缺陷论证与三条判决线为什么这样分在 `transparent_gi.cpp` 头注释，本文件不重述。
//
// 分 TU（护栏：单文件 < 500 代码行 / 单函数 < 120）：
//   · transparent_gi.cpp        = 冻结配置副本 + 采集 + 回显/形态自检 + 入口
//   · transparent_gi_target.cpp = manifest `measure` 块（五组区域角点 + 红块）+ 投影 +
//                                 四边形/红块互斥守卫 + 三个可单测的前置守卫
//   · transparent_gi_judge.cpp  = 三条判决线（比值主判据 / 场景对比锚点 / OPAQUE 对照）
//   · transparent_gi_metric.*   = 纯度量层（红度算子，`imgqa selftest` 闭式直测的唯一一层）
#include "imgqa.h"

#include <opencv2/core.hpp>

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace RGL::imgqa {

struct Projector;  // shadow_kernel_metric.h：投影口径唯一出处（本头只持引用，不重复定义）

// ── 量具常数（改动 = 改判据；阈值理由 = `transparent_gi.cpp` 头注 + judgments_table_transparent_gi.cpp）──
/// 主判据下限：两个闭式假设 1.0（吃 GI）与 1−alpha = 0.5（只吃 IBL）的**中点**。
/// 这不是实测倒推——见透明混合的 over 合成式与本靶 `measure.alpha`。
inline constexpr double kTransparentGiRatioFloor = 0.75;
/// 阳性锚点下限：redness(ref) − redness(neutral) 的差（红色弹射确实存在的证据）。
inline constexpr double kTransparentGiContrastFloor = 0.05;
/// 「这次测量没有意义」的地板：区域红度低于它 = 分子/分母接近 0/0，比值无解释（前置抛 rc=3）。
inline constexpr double kTransparentGiRednessFloor = 0.02;
inline constexpr const char* kTransparentGiGlbStem = "transparent_gi";
inline constexpr int kTransparentGiWidth = 1280;   ///< 采集宽（== manifest measure.captureSize[0]）
inline constexpr int kTransparentGiHeight = 720;   ///< 采集高
inline constexpr int kTransparentGiDelayFrames = 8;  ///< 截图帧号（llm_shot.delay_frames）

/// 一个测量区：世界 4 角点由 manifest 给，屏幕多边形由投影算子给。
struct TransparentGiRegion {
    std::string role;   ///< "pane_blend" / "pane_opaque" / "ref_blend" / "ref_opaque" / "neutral"
    std::array<std::array<double, 3>, 4> corners{};
    std::vector<cv::Point2d> screen;  ///< projectTransparentGiTarget 填
    cv::Rect bounds{};                ///< projectTransparentGiTarget 填
};

struct TransparentGiTarget {
    std::vector<TransparentGiRegion> regions;
    std::array<std::array<double, 3>, 4> redCorners{};  ///< 红块正面（世界角点，供互斥守卫）
    std::vector<cv::Point2d> redScreen;                 ///< projectTransparentGiTarget 填（全在画内时）
    cv::Rect redBounds{};                               ///< projectTransparentGiTarget 填
    bool redInFrame = false;  ///< 红块四个角是否全在画内；false = 全在画外/相机背后（无屏幕 footprint）
    std::array<double, 3> redCenter{};                  ///< 供自检打印
    double alpha = 0.0;                                 ///< manifest measure.alpha
    int captureWidth = 0;
    int captureHeight = 0;
    Engine::Camera camera;                              ///< manifest cameras.transparent_gi
};

// ── transparent_gi_target.cpp ────────────────────────────────────────────────────
/// 输入文件前置守卫：缺 `.glb` / `.manifest.json` = 抛（消息给生成命令）。
/// 独立成函数是为了让 `imgqa selftest` 能用不存在的 stem 直测这一条（不启引擎）。
void requireTransparentGiTargetFiles(const std::filesystem::path& dir,
    const std::string& stem);
/// 读靶：缺 `.glb` / `.manifest.json` = 抛（不 SKIP）；形状不对 = 抛（拒绝猜）。
[[nodiscard]] TransparentGiTarget loadTransparentGiTarget();
/// 世界 4 角点 → 屏幕四边形 + 外接盒；任一角点投到相机背后/屏外 = 抛（区域来自几何的前提破了）。
void projectTransparentGiTarget(TransparentGiTarget& t, const Projector& proj);
/// 五个区域 + 红块正面屏幕四边形必须**两两不交**（相交 = 区域互相污染/被红块遮挡）。相交 = 抛。
/// 红块**完全在画外/相机背后**时没有屏幕 footprint（本靶的设计），此时只校验五个区域互斥。
void requireTransparentGiScreenDisjoint(const TransparentGiTarget& t);
/// 按 role 取区域；角色缺失 = 抛。
[[nodiscard]] const TransparentGiRegion& transparentGiRegion(const TransparentGiTarget& t,
    const std::string& role);

/// 前置守卫（可单测，全部抛 = rc 3）：
/// 采集尺寸三方对账（实际 PNG / 钉死常量 / manifest）；不一致 = 抛。
void requireTransparentGiCaptureSize(int cols, int rows, int manifestWidth,
    int manifestHeight);
/// `redness(ref) − redness(neutral)` 为负 = 场景摆反了（红块没在 ref 附近），抛。
void requireTransparentGiContrastPositive(double refBlend, double refOpaque, double neutral);
/// camera.lua ↔ manifest 机位对账；不一致 = 抛（区域会框到别的几何上而比值照旧可能成立）。
void requireTransparentGiCameraAgreement(const Engine::Camera& manifest,
    const Engine::Camera& actual);

// ── transparent_gi_judge.cpp ────────────────────────────────────────────────────
/// 主判据 `transparent-gi-consumed`：redness(pane_blend)/redness(ref_blend) ≥ 0.75。
void pushTransparentGiConsumedVerdict(std::vector<Verdict>& vs, double paneBlend,
    double refBlend, double alpha);
/// 阳性锚点 `transparent-gi-scene-contrast`：两条 ref 都比 neutral 高 ≥ 0.05。
void pushTransparentGiContrastVerdict(std::vector<Verdict>& vs, double refBlend,
    double refOpaque, double neutral);
/// 不透明对照 `transparent-gi-opaque-twin`：redness(pane_opaque)/redness(ref_opaque) ≥ 0.75。
void pushTransparentGiOpaqueVerdict(std::vector<Verdict>& vs, double paneOpaque,
    double refOpaque);

[[nodiscard]] std::string transparentGiFixed4(double v);
[[nodiscard]] std::string transparentGiFixed3(double v);

}  // namespace RGL::imgqa
#endif
