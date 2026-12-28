// rtgi_grid_gt_sky.cpp —— `rtgi-grid` 的 **GT 天空项独立可见性参考**（刀 6-C；纯函数）。
//
// 缝按**被测对象**切：本 TU 判的是"GT 的探针天空项**看得见哪些方向**"，吃的是 GT 落盘的
// 采样表（方向 + 已加权 contrib）与探针坐标，用 `rtgiExpectHit` 的盒/理想球解析追交判可见性；
// `rtgi_grid_sh.cpp` 判的是"常数辐亮度面项的球面多边形精确积分"。两者共用 `rtgiExpectHit`
// 与 SH 基，但失效形态不同：前者坏在"可见性判据/采样表口径"，后者坏在"球面矩/裁剪"。
//
// ## 为什么这条能把求积噪声消掉
// 两侧（GPU 天空 pass 与本参考）吃**同一张采样表**（同一批方向、同一份 1/(R·pdf) 权重），
// 所以 1024 条方向的求积误差在差里**逐项相消**，剩下的只有：
//   · 可见性（Vulkan TLAS 的网格相交 vs 本文件的解析盒/理想球）；
//   · float32 串行累加 vs double（紧容差盖住）；
//   · 理想球 vs 内接网格的**缝隙带**（只进上界，不进点值——同烘焙侧 gapBandBias 的纪律）。
// 求积误差本身（R=1024 时 max 5.36% of c0）由无遮挡臂对 `projectRadianceSH9` 单独量，
// 不由本判据负责。
//
// ## 变异红线
// 把 `guaranteed` 的早退去掉（"被挡住"也当天）⟹ 判据 6786/6912 格红、最大偏差/容差 1663×
// （实测，2026-10-31）。恒返回零的参考会红在"盒挡住的方向不计入"那条 selftest 上。

#include "rtgi_grid.h"

#include <cmath>
#include <vector>

namespace Knodax::imgqa {
namespace {

/// 一条样本的解析可见性分类（盒/球候选 → 三态）。
enum class SkyVis : uint8_t {
    kBlocked,  ///< 存在确定的命中候选（网格必中 ⟹ 天空被挡）
    kGap,      ///< 只有理想球的缝隙带候选（内接网格打不打得中未定）
    kVisible,  ///< 一个候选都没有（天空可见）
};

SkyVis classifySkySample(const RtgiExpected& exp)
{
    bool gap = false;
    for (const auto& cand : exp.cands) {
        if (!cand.uncertain)
            return SkyVis::kBlocked;
        gap = true;
    }
    return gap ? SkyVis::kGap : SkyVis::kVisible;
}

/// 可见样本累加 `contrib·Y_l`（重放的内层；拆出来只为把认知复杂度压回阈值）。
void addVisibleSkySample(RtgiGtSkyRef& out, const RtgiGtSkySample& s)
{
    ++out.missSamples;
    for (int l = 0; l < 9; ++l) {
        const double y = rtgiSh9Basis(l, s.dir);
        for (int ch = 0; ch < 3; ++ch)
            out.c[l][ch] += s.contrib[ch] * y;
    }
}

/// 缝隙带样本只进可推导上界（|contrib|·max|Y_l|），不进点值。
void addGapSkySample(RtgiGtSkyRef& out, const RtgiGtSkySample& s)
{
    ++out.gapSamples;
    for (int l = 0; l < 9; ++l) {
        const double ymax = rtgiSh9MaxAbs(l);
        for (int ch = 0; ch < 3; ++ch)
            out.gapBound[l][ch] += std::abs(s.contrib[ch]) * ymax;
    }
}

}  // namespace

RtgiGtSkyRef rtgiGridGtSkyReference(const double probePos[3],
    const std::vector<RtgiGtSkySample>& samples, const std::vector<RtgiInstanceGeom>& geom,
    double tMax)
{
    RtgiGtSkyRef out;
    for (const auto& s : samples) {
        RtgiRay ray;
        // 探针坐标与方向在引擎侧都是 float32（probes.bin / samples.bin 的原始精度），
        // 这里收窄是**逐位还原同一批射线**，不是再舍入一次。
        ray.ox = static_cast<float>(probePos[0]);
        ray.oy = static_cast<float>(probePos[1]);
        ray.oz = static_cast<float>(probePos[2]);
        ray.dx = static_cast<float>(s.dir[0]);
        ray.dy = static_cast<float>(s.dir[1]);
        ray.dz = static_cast<float>(s.dir[2]);
        switch (classifySkySample(rtgiExpectHit(ray, geom, tMax))) {
        case SkyVis::kBlocked:
            break;  // 确定被几何挡住：天空项作废（与 GT 的 miss 判据同义）
        case SkyVis::kGap:
            addGapSkySample(out, s);
            break;
        case SkyVis::kVisible:
            addVisibleSkySample(out, s);
            break;
        }
    }
    return out;
}

}  // namespace Knodax::imgqa