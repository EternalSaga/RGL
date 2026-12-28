#ifndef KDX_IMGQA_SHADOW_CUTOUT_H
#define KDX_IMGQA_SHADOW_CUTOUT_H
// shadow-cutout 仪器内部头 —— 跨 TU 面（类型 + 声明 + 量具常数）的唯一出处；
// 缺陷论证与三条判决线为什么这样分在 `shadow_cutout.cpp` 头注释，本文件不重述。
//
// 分 TU（护栏：单文件 < 500 代码行 / 单函数 < 120）：
//   · shadow_cutout.cpp          = 臂表 + 冻结配置副本 + 采集 + 回显对账 + 前置自检 + 入口
//   · shadow_cutout_target.cpp   = manifest `measure` 块（落区/卡片/相机）+ 屏幕投影 +
//                                  四边形互斥守卫（区域来自几何，不在 C++ 重抄几何常量）
//   · shadow_cutout_texture.cpp  = 内嵌 baseColor 贴图的读取 + alpha 覆盖率对账
//   · shadow_cutout_judge.cpp    = 三条判决线（比值主判据 / OPAQUE 阳性锚点 / 干净性）
//   · shadow_cutout_metric.*     = 纯度量层（`imgqa selftest` 闭式直测的唯一一层）
#include "imgqa.h"
#include "shadow_cutout_metric.h"  // CutoutOutsideStat（判决线的读数形状）
#include "shadow_kernel_metric.h"  // Projector / makeProjector / projectPoint3：投影口径唯一出处

#include <opencv2/core.hpp>

#include <array>
#include <cstddef>
#include <string>
#include <vector>

namespace Knodax::imgqa {

// ── 量具常数（改动 = 改判据；阈值理由 = shadow_cutout.cpp 头注 + tools/imgqa/data/judgments.lua）────
/// 主判据容差：f 的 20%（见头注「三条判决线」的推导：PCF 边缘带 + 两臂纹素对齐差）。
inline constexpr double kCutoutRatioTol = 0.10;
/// OPAQUE 阳性锚点：完全遮挡的 cov 在本仓其它仪器实测 0.6–0.9，0.35 只当「影子存在」的地板。
inline constexpr double kCutoutOpaqueFloor = 0.35;
/// 「这次测量没有意义」的地板（前置自检，抛 rc=3）：covOpaque 低于它 = 分母太黑，比值无解释。
inline constexpr double kCutoutMeasureFloor = 0.05;
/// 干净性上限：落区外膨胀 8 px 后的补集里 cov 的最大允许值（2% ≈ 2–3 个 sRGB 码字的线性当量）。
inline constexpr double kCutoutCleanMaxCov = 0.02;
/// 落区外膨胀像素数：吸收 PCF 边缘带（~1–2 texel）与 normal offset（1.5 texel）的屏幕当量。
inline constexpr int kCutoutCleanMarginPx = 8;
inline constexpr const char* kCutoutGlbStem = "shadow_cutout";
inline constexpr int kCutoutWidth = 1280;   ///< 采集宽（== manifest measure.captureSize[0]）
inline constexpr int kCutoutHeight = 720;   ///< 采集高
inline constexpr int kCutoutDelayFrames = 8;  ///< 截图帧号（RPC `/shot` 的帧号字段）

/// 臂序（= cutoutArms() 表序 = 采集数组下标）。
enum CutoutArmIdx : std::size_t {
    kCutoutArmNone = 0,  ///< mode=none：覆盖度分母参照
    kCutoutArmCsm,       ///< mode=csm：被测（MASK 的阴影必须做 alpha-test）
    kCutoutArmCount,
};

/// 一臂 = shadow.lua 的整份内容 + 引擎回显里**必须**出现的证据串。
struct CutoutArm {
    std::string name;
    std::string wantMode;   ///< 路线行必须含 `shadow: mode=<wantMode>`
    std::string shadowLua;  ///< 本臂 shadow.lua 的整份内容（写进副本，不碰冻结目录）
};

/// 一个落区/卡片：世界 4 角点由 manifest 给，屏幕多边形由投影算子给。
struct CutoutQuad {
    std::string role;   ///< "mask" / "opaque"
    std::string alphaMode;  ///< 落区才有："MASK"/"OPAQUE"；卡片为空
    std::array<std::array<double, 3>, 4> corners{};
    std::array<double, 3> cardCenter{};
    std::vector<cv::Point2d> screen;  ///< projectCutoutTarget 填
    cv::Rect bounds{};                ///< projectCutoutTarget 填
};

struct CutoutTarget {
    std::vector<CutoutQuad> regions;  ///< 地面落区（manifest measure.shadowRegions）
    std::vector<CutoutQuad> cards;    ///< 卡片自身（manifest measure.cards）
    std::array<double, 3> lightDir{};
    double alphaCoverage = 0.0;  ///< 贴图不透明占比（= 主判据的 f）
    double cardHalfSize = 0.0;
    double height = 0.0;
    int textureWidth = 0;
    int textureHeight = 0;
    int captureWidth = 0;
    int captureHeight = 0;
    Engine::Camera camera;
};

// ── shadow_cutout_target.cpp ────────────────────────────────────────────────────
/// 读靶：缺 `.glb` / `.manifest.json` = 抛（不 SKIP）；形状不对 = 抛（拒绝猜）。
[[nodiscard]] CutoutTarget loadCutoutTarget();
/// 世界 4 角点 → 屏幕四边形 + 外接盒；任一角点投到相机背后/屏外 = 抛（区域来自几何的前提破了）。
void projectCutoutTarget(CutoutTarget& t, const Projector& proj);
/// 落区之间、落区与任一卡片之间屏幕四边形必须不交（相交 = 覆盖度互相污染）。相交 = 抛。
void requireCutoutScreenDisjoint(const CutoutTarget& t);
/// 按 role 取落区/卡片；角色缺失 = 抛。
[[nodiscard]] const CutoutQuad& cutoutRegion(const CutoutTarget& t, const std::string& role);
[[nodiscard]] const CutoutQuad& cutoutCard(const CutoutTarget& t, const std::string& role);

// ── shadow_cutout_texture.cpp ──────────────────────────────────────────────────
/// 解 GLB 里 MASK 材质引用的内嵌 baseColor PNG，返回 A 通道覆盖率；与 manifest 记的
/// alphaCoverage / 贴图尺寸不符 = 抛（生成器漂了，本轮读数无解释）。
[[nodiscard]] double requireCutoutTextureAgreement(const CutoutTarget& t);

// ── shadow_cutout_judge.cpp ────────────────────────────────────────────────────
/// 主判据 `shadow-cutout-mask-ratio`：covMask / covOpaque ∈ [f − tol, f + tol]。
void pushCutoutRatioVerdict(std::vector<Verdict>& vs, double covMask, double covOpaque,
    double alphaCoverage);
/// 阳性锚点 `shadow-cutout-opaque-anchor`：covOpaque ≥ 0.35（否则比值是 0/0 的假绿）。
void pushCutoutOpaqueAnchorVerdict(std::vector<Verdict>& vs, double covOpaque);
/// 干净性 `shadow-cutout-clean`：落区外（膨胀后的补集）没有偏离阈值的 cov，且区域内确有影。
void pushCutoutCleanVerdict(std::vector<Verdict>& vs, const CutoutOutsideStat& outside,
    double covMask, double covOpaque);

[[nodiscard]] std::string cutoutFixed4(double v);
[[nodiscard]] std::string cutoutFixed3(double v);

}  // namespace Knodax::imgqa
#endif
