#pragma once
//
// firefly_metric.h —— **火点指标**的纯度量层：用 G-buffer 掩膜把画面按材质启发式切成
// （材质类 × 法线朝向）的格，再量每一格里的「局部孤立高亮」像素。
//
// ## 这台量具补的是哪一格
//
// 既有 `region_metric::fireflyMetric` 是**绝对阈值**计数（线性 luma > 1/2/4/16），它
// 只在 RTGI 半分辨率 raw 面（曝光前）成立：交付 PNG 经过曝光 3.25 + ACES + sRGB 后，
// 一片夜景里的一颗橙色反光 luma 只有 0.1 量级，永远不会越过那四档（实测本机位火点
// 像素 sRGB (170,105,13) → 线性 luma ≈ 0.017/0.187 两个域都够不着 1）。
// 本层换的是**局部对比**口径：中心相对「同一表面邻域的线性 luma 中位」高出多少倍，
// 而不是一个跟曝光/曲线全局耦合的绝对值 —— 这样同一颗火点在曝光档变化下仍然被读到，
// 也不需要为某张图现调全局阈值。
//
// ## 为什么必须用 G-buffer 掩膜（而不是直接扫全图）
//
// 夜景里有大量**合法**的 6× 局部对比：灯芯、亮边、树叶透光、剪影边。直接按
// `luma > 6× 邻域中位` 扫全图会把它们全部算成火点（本机位实测 >1700 颗）。三条 G-buffer
// 掩膜挡住它们，而且是**材质语义**上的挡，不是调阈值：
//   1. **材质类**（`gbuffer_emissive.a` 的 MaterialClass tag）：光源类/Unlit/植被不是
//      PBR 着色噪声的候选（`pbr.slang` 植被镜面恒 0），不进入火点判定；只计入分母列。
//   2. **自身发光**（`gbuffer_emissive.rgb` 的线性 luma）：发光像素（灯罩/窗）是合法
//      光源，不判火点（否则灯芯本身就是最大的「火点」）。
//   3. **同表面邻域**：背景中位只收「材质类相同 + 金属档相同 + 法线同向（`n·n_c ≥ 0.95`）
//      + 共面（沿中心法线的深度差 ≤ 0.2% 相机距离）」的邻域像素；剪影边/跨材质边凑不够
//      支持数（`minSupport = 16`）就**不出数**（不把「邻域跨到了天空/墙」读成孤立）。
//
// ## 候选域（材质启发式：GGX × 法线方向）
//
// 火点判定只跑在**GGX 光滑域**的 PBR 非自发光像素上（`roughness ≤ 0.40`，与
// `SsrTuning::roughCutoff` 默认同值，= SSR 可作用的镜面域，F0 = lerp(0.04, albedo, metallic)
// 即 GGX 镜面权重底色）。matte 表面（roughness > 0.40）的「高对比亮块」实测是石墙/木纹
// 的亮面细节（不是火点）——它们只进分母对照，不进火点判定；自发光/非 PBR 同理由排除。
//
// ## 材质启发式分格（GGX / 法线方向）
//
// 行 = 7 个由 G-buffer 导出的材质格：
//   · `ggx-metal` / `ggx-dielectric`：`roughness ≤ 0.40`（与 `SsrTuning::roughCutoff` 默认
//     同值，= SSR 可作用的光滑域）× `metallic ≥ 0.5`；`F0 = lerp(0.04, albedo, metallic)`
//     （GGX 镜面权重的底色来源）。
//   · `matte-metal` / `matte-dielectric`：`roughness > 0.40` × metallic 档。
//   · `vegetation` / `light` / `unlit`：MaterialClass tag 直接映射。
// 列 = 法线朝向：`facing`（`n·v ≥ 0.5`，入射角 ≤ 60°）vs `grazing`（`< 0.5`）。
// 同一颗火点落在哪一格直接回答「它是什么材质/什么法线方向」，而不是只看全图总数。
//
// ## 火点指标（全部字段单调越坏）
//
//   · `fireflyPixels` = 满足「PBR 非自发光 + 同表面支持数够 + `L > 6× 局部中位` +
//     `L > 0.01`（线性；约 sRGB 26/255，滤掉 8-bit 量化/数值噪声）」的像素数；
//   · `clusters` = 8 邻接连通簇数；
//   · 细长条簇（长宽比 >4，含 1px 宽 × >4px 的长线；墙缝/窗棂/贴图边线）按**簇**剔除：
//     那是几何/贴图边线不是孤立火点，且它会在面积口径里冒充几十颗「火点像素」
//     （本机位 439 簇里大半是它）。
//   · `clusters` = 8 邻接连通簇数；`peakContrast` / `peakLuma` = 保留簇里的最大对比倍率 /
//     最大线性 luma；
//   · 逐格统计 + 最大的几簇（带质心/峰值坐标、金属/粗糙度/n·v/F0 均值，供定位与回归）。
//
// 对比倍率 6.0 沿用债-138（`git:docs/还债实测数据.md` §3.4）的「孤立比 > 6」口径；局部窗
// 半径 8（17×17）比本机位该火点簇（约 12×10 px）宽一圈，簇中心附近仍有 ≥ 一半同表面
// 背景像素。这些量是**量具定义**，不做成 CLI flag（可调 = 可被调绿）。
//
// ## 变异红线（改哪个 → 哪条红）
//
//   · 同表面判定去掉 `n·n_c` → 剪影/跨面用例红（单像素亮物体贴着异面暗背景会被算火点）；
//   · 背景中位改成背景均值 → 一枚 3×3 火点把均值拉高，`L > 6×均值` 判据自己红（闭式用例）；
//   · `L > ratio*bg` 的严格大于改成 `>=` → 边界锚点红；
//   · 自发光/非 PBR 排除删掉 → 灯芯/植被用例红；
//   · 金属档/粗糙度/朝向分格写错 → 分格用例红（metal+glossy 被读进 dielectric 格）。

#include <array>
#include <cstdint>
#include <limits>
#include <vector>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {

/// 由 G-buffer 导出的材质格（行）。顺序即打印顺序；`Count` 仅作数组长度。
enum class FireflyMaterialClass : int {
    GgxMetal = 0,       ///< PBR × metallic≥0.5 × roughness≤0.40
    GgxDielectric = 1,  ///< PBR × metallic<0.5  × roughness≤0.40
    MatteMetal = 2,     ///< PBR × metallic≥0.5 × roughness>0.40
    MatteDielectric = 3,///< PBR × metallic<0.5  × roughness>0.40
    Vegetation = 4,     ///< MaterialClass tag = 1
    Light = 5,          ///< MaterialClass tag = 2
    Unlit = 6,          ///< MaterialClass tag = 3
    Count = 7,
};

/// 一个材质格的名字（打印/JSON 用）。
[[nodiscard]] const char* fireflyMaterialClassName(FireflyMaterialClass c);


/// 量具定义参数（默认值 = 交付口径；单测可改窗口/支持数等合成尺度）。
struct FireflyParams {
    int windowRadius = 8;          ///< 局部邻域半径（像素；窗 = (2r+1)²）
    double contrastRatio = 6.0;    ///< 火点判据：中心 luma > 本倍数 × 邻域中位（债-138 口径）
    double minLuma = 0.01;         ///< 线性 luma 绝对地板（≈ sRGB 26/255）
    double sameNormalDot = 0.95;   ///< 同表面：法线点积下限
    double samePlaneFrac = 0.002;  ///< 同表面：沿中心法线深度差 ≤ 本值 × 相机距离
    int minSupport = 16;           ///< 同表面邻域样本下限（不足 = 不出数）
    double ssrRoughCutoff = 0.40;  ///< 光滑域/粗糙域分界（同 SsrTuning::roughCutoff 默认）
    double facingNoV = 0.5;        ///< 法线朝向分列：n·v ≥ 本值 = facing
};


/// G-buffer 材质格分类（材质类 tag × GGX 光滑/粗糙域 × 金属档）；firefly 与
/// `motion-noise` 共用这一份，避免两条访问路径各抄一遍阈值。
[[nodiscard]] FireflyMaterialClass fireflyClassOf(uint8_t materialClass, double metal,
    double rough, const FireflyParams& params = {});

/// 一帧的 G-buffer / 线性 luma 视图（全部同尺寸 CV_32FC1/3/1 或 8U，由命令层解码好）。
struct FireflyViews {
    cv::Mat luma;          ///< CV_32FC1 线性域 Rec.709 luma
    cv::Mat albedoRgb;     ///< CV_32FC3 线性 albedo（sRGB 已解码）
    cv::Mat metal;         ///< CV_32FC1 metallic [0,1]
    cv::Mat rough;         ///< CV_32FC1 roughness [0,1]
    cv::Mat normal;        ///< CV_32FC3 世界法线（单位向量）
    cv::Mat worldPos;      ///< CV_32FC3 世界位置（已加 renderOrigin）
    cv::Mat emissiveLuma;  ///< CV_32FC1 线性自发光 luma
    cv::Mat valid;         ///< CV_8UC1 非零 = 写了 deferred G-buffer
    cv::Mat materialClass; ///< CV_8UC1 MaterialClass tag（0 Pbr / 1 Veg / 2 Light / 3 Unlit）
    double camPos[3] = {0.0, 0.0, 0.0};  ///< 相机世界位置（算 n·v 用）
};

/// 一个材质格（行）× 朝向（列）的读数。空格 = 全 NaN + 0 计数（不拿 0 冒充读数）。
struct FireflyBin {
    int64_t pixels = 0;
    int64_t fireflyPixels = 0;
    double peakContrast = std::numeric_limits<double>::quiet_NaN();
    double peakLuma = std::numeric_limits<double>::quiet_NaN();
};

/// 一个火点连通簇（8 邻接）的定位读数。
struct FireflyCluster {
    int64_t pixels = 0;
    int bboxX0 = 0;
    int bboxY0 = 0;
    int bboxX1 = 0;
    int bboxY1 = 0;
    int peakX = 0;
    int peakY = 0;
    double peakContrast = std::numeric_limits<double>::quiet_NaN();
    double peakLuma = std::numeric_limits<double>::quiet_NaN();
    double meanMetal = std::numeric_limits<double>::quiet_NaN();
    double meanRough = std::numeric_limits<double>::quiet_NaN();
    double meanNoV = std::numeric_limits<double>::quiet_NaN();
    double meanF0 = std::numeric_limits<double>::quiet_NaN();  ///< F0 线性 luma 均值（GGX 权重底色）
};

/// 整帧火点读数（行 = 7 材质格，列 = 2 朝向：facing / grazing）。
struct FireflyReport {
    /// bins[class * 2 + (facing ? 0 : 1)]（facing = 0，grazing = 1）。
    std::array<FireflyBin, static_cast<size_t>(FireflyMaterialClass::Count) * 2> bins{};
    std::vector<FireflyCluster> clusters;  ///< 按像素数降序（同分按峰值对比降序）
    int64_t fireflyPixels = 0;
    double peakContrast = std::numeric_limits<double>::quiet_NaN();
    double peakLuma = std::numeric_limits<double>::quiet_NaN();
};

/// 计算一帧火点读数。输入层尺寸/类型不符或 `camPos` 非有限 = 抛。
[[nodiscard]] FireflyReport computeFirefly(const FireflyViews& views,
    const FireflyParams& params = {});

}  // namespace Knodax::imgqa
