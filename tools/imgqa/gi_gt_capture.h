#ifndef RGL_IMGQA_GI_GT_CAPTURE_H
#define RGL_IMGQA_GI_GT_CAPTURE_H
// gi_gt_capture.h —— `gi-gt` 两段（proc / bistro）**共用的采集生命周期件**。
//
// ## 为什么抽出来
// proc 段原本自带的读盘 / manifest 解析 / 陈旧产物删除，bistro 段逐字需要同一份。复制一份
// 就是第二份真相：同一次 `/readback` 的容器自洽、同一组 cells 文件名、同一条「起跑前删」纪律
// 会在两条臂上各自漂，而两边读数看起来仍可比（AGENTS 哲学第 1 条）。所以这里只留
// **输入字节 → 类型化容器**与**输出根的清理**，不含任何判据/统计。
#include "imgqa.h"
#include "readback.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace RGL::imgqa {

/// 读文本文件；读不到 = 抛（点名文件与仪器）。
[[nodiscard]] std::string readGiGtFileText(const std::filesystem::path& path);

/// 读二进制文件；读不到 = 抛。
[[nodiscard]] std::vector<uint8_t> readGiGtFileBytes(const std::filesystem::path& path);

/// `GET /state` → 渲染尺寸（readback 容器三方对账的分母）。
[[nodiscard]] ReadbackFrameSize parseGiGtStateSize(const std::string& body);

/// manifest → `renderOrigin` + 三附件元数据（字段名 = 引擎侧写死的键）。
[[nodiscard]] std::array<double, 3> parseGiGtManifestOrigin(const std::string& body,
    std::vector<ReadbackManifestEntry>& entries);

/// `/readback` 回包的三组路径必须存在且条数正确。
void requireGiGtBundleFiles(const ReadbackBundle& bundle);

/// 读一份产物 bin；读不到 = 抛，消息带 `what`（归因方向）。
[[nodiscard]] std::vector<uint8_t> readGiGtBin(const std::filesystem::path& path,
    const char* what);

/// 起跑前删除：四份 cells / GT 天空两件 / 探针 / golden 方向表 / GT 天空采样表与探针坐标，
/// 以及 `outRoot` 整棵（陈旧文件能长得和新鲜产物一模一样）。直接臂产物由 bistro 段另行删除。
void clearGiGtStaleArtifacts(uint32_t raysHigh, const char* outRoot);

/// 统一格式（proc / bistro 两段打印逐字同口径）。
[[nodiscard]] std::string giGtFixed2(double v);
[[nodiscard]] std::string giGtFixed4(double v);
[[nodiscard]] std::string giGtPct(double v);

}  // namespace RGL::imgqa

#endif  // RGL_IMGQA_GI_GT_CAPTURE_H
