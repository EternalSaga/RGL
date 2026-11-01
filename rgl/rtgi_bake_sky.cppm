module;
#include <fmt/format.h>  // 失败消息（第三方头，GMF）
#include <glm/glm.hpp>   // glm::vec3（表结构的纯类型）
export module rtgi_bake:sky;

import rtgi_bake;  // 分区 impl——clang 不给隐式 import 主接口
import rlstd;
import rlvk;      // vk::DeviceSize（字节数）
import rllogger;  // 天空表汇总行
import env_sh;         // buildIcoSkyTable / icoSkyTableFilled（均匀多面体表）
import image_codec;    // decodeHdr
import rtgi_probe_grid_types_generated;  // RtgiSkyBaseFace / RtgiSkyCell / RtgiProbeGridPlaneTexel

namespace RGL {

/**
 * 债-172 的天空表数据（一次性备好、由 `prepare` 上传）。
 *
 * 拆成独立分区的理由 = 失效形态不同：这里坏在"表/解码/覆盖"（纯 CPU，单测够得着），
 * `prepare` 坏在"GPU 资源装配"。混在一起时 `prepare` 已到 205 行 / 复杂度 25（护栏点名）。
 */
export struct SkyTableData {
    std::vector<RtgiSkyBaseFace> base;   ///< 20 × 三边平面
    std::vector<RtgiSkyCell> cells;      ///< 20·4^level × 三边平面 + 面均值
    std::vector<RtgiProbeGridPlaneTexel> unocc;  ///< 9 × 未遮挡天空 SH（减法契约第一项）
};

/**
 * 建表：解码 env HDR → 均匀多面体天空表 → 契约 struct；同时给出未遮挡天空的精确 SH9。
 * @param hdrPath 环境 HDR（CWD 相对；空 = 调用方已在上游拦住）
 * @return 数据；失败 = 人类可读原因（解码失败 / 覆盖有洞）
 */
export std::expected<SkyTableData, std::string> buildSkyTableData(const std::string& hdrPath) {
    // 自己解码（同 rt_gt_sky）：烘焙与 env cubemap
    // 两条路互不依赖产物，改一条不会静默改另一条的输入。盒子边长 16 ⟹ 4K env 上
    // 256×128 个分箱归 1280 个面（每面 ~25 个分箱），逐块面积加权 ⟹ 能量由构造守恒。
    auto skySrc = decodeHdr(hdrPath);
    if (!skySrc)
        return std::unexpected(fmt::format("rtgi: 天空表 HDR 解码失败：{}", hdrPath));
    const auto skyTable = buildIcoSkyTable(*skySrc, 16u);
    if (!icoSkyTableFilled(skyTable))
        return std::unexpected(fmt::format(
            "rtgi: 天空表覆盖不完整（missBins={}，{}×{} 面）——定位/几何坏了，"
            "不许带病烘焙（miss 会静默退化成 0）", skyTable.missBins, kSkyTableCells,
            kSkyTableCellsPerBase));
    if (auto* logger = RLLogger::getInstance(); logger) {
        double solid = 0.0, energy = 0.0;
        float maxMean = 0.0f;
        for (uint32_t i = 0; i < kSkyTableCells; ++i) {
            solid += skyTable.cellSolid[i];
            const float lum = 0.2126f * skyTable.cellMean[i].x + 0.7152f * skyTable.cellMean[i].y
                + 0.0722f * skyTable.cellMean[i].z;
            energy += static_cast<double>(lum) * skyTable.cellSolid[i];
            maxMean = std::max(maxMean, lum);
        }
        logger->info("rtgi: 天空表 {} 面 / missBins {} / ΣΩ {:.6f}（4π={:.6f}）/ 平均辐亮度 {:.5f}"
            " / 最大面均值 {:.1f}", kSkyTableCells, skyTable.missBins, solid,
            4.0 * 3.14159265358979323846, energy / 12.566370614, maxMean);
    }
    // 未遮挡天空的 SH9 = **精确**等距柱状投影（不经过天空表）：减法契约的第一项，逐探针共享、
    // 无采样噪声。天空表的表示误差只留在第二项（被遮挡部分）。
    const auto unoccSH = projectRadianceSH9(*skySrc);
    std::vector<RtgiProbeGridPlaneTexel> skyUnocc(kGridPlaneCount);
    for (uint32_t l = 0; l < kGridPlaneCount; ++l)
        skyUnocc[l] = RtgiProbeGridPlaneTexel{.r = unoccSH[l].x, .g = unoccSH[l].y,
            .b = unoccSH[l].z, .a = 0.0f};
    std::vector<RtgiSkyBaseFace> skyBase(kSkyTableBaseFaces);
    for (uint32_t b = 0; b < kSkyTableBaseFaces; ++b) {
        const auto& pl = skyTable.base[b];
        skyBase[b] = RtgiSkyBaseFace{
            .p0x = pl.p0.x, .p0y = pl.p0.y, .p0z = pl.p0.z,
            .p1x = pl.p1.x, .p1y = pl.p1.y, .p1z = pl.p1.z,
            .p2x = pl.p2.x, .p2y = pl.p2.y, .p2z = pl.p2.z};
    }
    std::vector<RtgiSkyCell> skyCells(kSkyTableCells);
    for (uint32_t i = 0; i < kSkyTableCells; ++i) {
        const auto& pl = skyTable.cells[i];
        const auto& m = skyTable.cellMean[i];
        skyCells[i] = RtgiSkyCell{
            .p0x = pl.p0.x, .p0y = pl.p0.y, .p0z = pl.p0.z,
            .p1x = pl.p1.x, .p1y = pl.p1.y, .p1z = pl.p1.z,
            .p2x = pl.p2.x, .p2y = pl.p2.y, .p2z = pl.p2.z,
            .meanR = m.x, .meanG = m.y, .meanB = m.z};
    }
    return SkyTableData{.base = std::move(skyBase), .cells = std::move(skyCells),
        .unocc = std::move(skyUnocc)};
}

}  // namespace RGL
