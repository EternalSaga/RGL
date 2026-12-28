#pragma once
//
// material_mask.h —— 按**材质 / 隐藏组**把 objectID 图切成掩膜，并在掩膜上读 G-buffer
// 材质通道（albedo / metalrough / emissive）与线性场景色（scene_hdr 或交付 PNG）的统计。
//
// ## 这条缝在哪
//
// `material-check` 的输入有三类：glb 的 primitive 身份（`material_attribution.cpp` 已有一份
// objectID → 材质名解析，本层只消费它的 `GlbPrim`）、objectID 图（`decodeObjectId` 的产物）、
// 以及 G-buffer/场景色 raw 层。本层只做**纯矩阵算术**：掩膜怎么从身份集合来、掩膜上的通道
// 统计与 A/B 配对差怎么算。它不读盘、不启引擎、不认识任何具体材质名。
//
// ## 三条口径（改动任一 = 换量具，必须同步验收文档）
//
//   1. **G-buffer 存在判据 = `gbuffer_albedo.a > 0`**。deferred_geometry 对每个被画的不透明
//      像素写 `outAlbedo = float4(albedo, 1.0)`，G-buffer clear 是全零（见 render_graph_builtin
//      的 GB 清黑注释）⟹ alpha 通道是「这格是否写了 deferred G-buffer」的可靠判据。透射材质
//      按计划路由到透明段后不写 G-buffer，其 baseline 掩膜内 `gbufPx` 应跌到 0（若背后另有
//      不透明几何写 G-buffer，则该格出现的是背后几何的材质，不再属于本材质掩膜）。
//   2. **统计域在前端口径上明确**：albedo 是 `rgba8_srgb`，先逐通道 sRGB 解码再平均（与
//      `gbuffer_contract` 的语义一致）；metal/rough 是 `rgba8_unorm` 的 `.r/.g / 255`（线性）；
//      emissive/scene 是线性浮点域。**不把 sRGB 字节当线性量平均**，那会让亮部系统性偏亮。
//   3. **空掩膜给 NaN + 0 像素，不给 0**：0 是合法读数（全黑/无粗糙度），不能顶替「这一材质
//      在本帧没有像素」；判据要能区分「材质被隐藏/路由走」与「材质全是 0」。
//
// ## 变异红线声明（改哪个 → 哪条红）
//
//   · `selectorMask` 忘了 `oidSlot(oid)` 的 **−1**（objectID = objectSlot + 1）→ 掩膜命中错位，
//     selftest 的「objectID 2 归到 prims[1]」用例红；
//   · G-buffer 存在判据从 `albedo.a > 0` 改成 `any albedo != 0` → 黑色 albedo 的材质从 gbufPx
//     消失，selftest 的「全黑 albedo + alpha=255 仍计 G-buffer」用例红；
//   · sRGB 不刷新直接平均 → 合成 0.5 字节的 albedo 均值 = 0.5 而非 0.2140，selftest 的闭式
//     锚点红；
//   · `pairedLumaDiff` 把掩膜外像素算进分母 → 同 mask 外改变的合成用例红；
//   · 空掩膜返回 0 均值 → selftest 的 NaN 断言红。
//
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "material_attribution.h"

namespace Knodax::imgqa {

/// 选择掩膜的条件：material 精确匹配 + hideGroup 精确匹配（空串 = 不限）。
/// 两者都空 = 全部有 objectID 的像素（不合法，由调用方拒绝）。
struct MaterialSelector {
    std::string material;
    std::string hideGroup;

    /// 表里的显示名（`material`、`group:<name>` 或 `material+group`）。
    [[nodiscard]] std::string label() const;
};

/// objectID（CV_32SC1，0 = 背景）→ 8UC1 掩膜（255 = 命中）。
/// objectID 的语义 = `objectSlot + 1`（`material_attribution.h` 的 `oidInRange`/`oidSlot`）；
/// 越界 id 不进任何选择器（不是「当成无名材质」）。
[[nodiscard]] cv::Mat selectorMask(const cv::Mat& ids, const std::vector<GlbPrim>& prims,
    const MaterialSelector& selector);

/// 一帧的 G-buffer / 场景色输入（空 Mat = 该层本帧没采/没有，对应列输出 NaN）。
struct MaterialLayerViews {
    cv::Mat albedoRgba8;      ///< CV_8UC4 原始字节（R,G,B,A）；A = G-buffer 存在
    cv::Mat metalRoughRgba8;  ///< CV_8UC4 原始字节（.r=metallic .g=roughness）
    cv::Mat emissiveLuma;     ///< CV_32FC1 线性域 luma（可选）
    cv::Mat sceneLuma;        ///< CV_32FC1 线性域 luma（可选）
};

/// 掩膜上的一行材质读数。空掩膜/无 G-buffer 像素/无该层时对应字段为 NaN + 计数为 0。
struct MaterialMaskStats {
    int64_t pixels = 0;          ///< 选择器命中的 objectID 像素数
    int64_t gbufPixels = 0;      ///< 其中写入了 deferred G-buffer（albedo.a > 0）的像素数
    double gbufFraction = 0.0;   ///< gbufPixels / pixels（pixels=0 → 0）
    double albedoR = std::numeric_limits<double>::quiet_NaN();  ///< 线性均值（G-buffer 像素上）
    double albedoG = std::numeric_limits<double>::quiet_NaN();
    double albedoB = std::numeric_limits<double>::quiet_NaN();
    double metallicMean = std::numeric_limits<double>::quiet_NaN();
    double roughnessMean = std::numeric_limits<double>::quiet_NaN();
    double roughnessMin = std::numeric_limits<double>::quiet_NaN();
    double roughnessMax = std::numeric_limits<double>::quiet_NaN();
    double emissiveMean = std::numeric_limits<double>::quiet_NaN();  ///< 线性 luma 均值
    double emissiveP95 = std::numeric_limits<double>::quiet_NaN();   ///< 线性 luma p95
    double sceneMean = std::numeric_limits<double>::quiet_NaN();     ///< scene_hdr/PNG 线性 luma 均值
    double sceneP95 = std::numeric_limits<double>::quiet_NaN();
};

/// 掩膜上的通道统计（口径见文件头三条；层尺寸与 mask 不符 = 抛）。
[[nodiscard]] MaterialMaskStats summarizeMask(const cv::Mat& mask, const MaterialLayerViews& layers);

/// 两张线性 luma 图在掩膜上的配对差（只统计 mask 内；非有限值不计入像素/分母）。
struct PairedDiff {
    int64_t pixels = 0;          ///< 掩膜内参与比较的有效像素数
    int64_t changed = 0;         ///< |a-b| > eps 的像素数
    double changedFraction = 0.0;///< changed / pixels（pixels=0 → 0）
    double meanAbsDiff = std::numeric_limits<double>::quiet_NaN();  ///< 掩膜内 |a-b| 均值
};

/// 掩膜内逐像素比较（不改输入；两图必须 CV_32FC1 同尺寸，mask 8UC1 同尺寸）。
[[nodiscard]] PairedDiff pairedLumaDiff(const cv::Mat& a, const cv::Mat& b, const cv::Mat& mask,
    double eps = 1e-9);

/// 多个掩膜按位或（都 8UC1 同尺寸；空列表 = 空 Mat）。
[[nodiscard]] cv::Mat unionMask(const std::vector<cv::Mat>& masks);

}  // namespace Knodax::imgqa
