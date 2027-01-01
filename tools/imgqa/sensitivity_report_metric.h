#ifndef KDX_IMGQA_SENSITIVITY_REPORT_METRIC_H
#define KDX_IMGQA_SENSITIVITY_REPORT_METRIC_H
// sensitivity_report_metric.h —— `imgqa sensitivity-report` 的**纯解码 / 逐像素统计层**。
//
// ## 这条缝（判据 = 职责边界）
//
// 本层只回答「一枚 KDXRAW01 浮点附件的 payload 解成什么数值、统计量是多少」：输入是内存里的
// 字节 + 格式串 + 宽高，输出是纯读数结构；**不碰磁盘、不解析 manifest/state、不写 JSON、
// 不认 CLI**。仪器层（`sensitivity_report_cmd.cpp`）做读盘 / JSON / 出表 / 退出码。
// `imgqa selftest` 用合成字节直接打本层（闭式值），不启引擎、不读盘。
//
// ## 支持格式与跳过口径
//
// 支持 `rgba16_sfloat`（4×half）、`rgba32_sfloat`（4×float）、`r16_sfloat`（1×half）、
// `r32_sfloat`（1×float）。其余格式（`r8_unorm` / `rg16_snorm` / `d32_sfloat` 等固定三项与
// 既有附件）**不是**本层的分析对象：`analyzeFloatAttachment` 返回 `std::nullopt`（仪器层跳过、
// 不抛）。已知格式但 payload 长度与格式/宽高不符 = 抛（容器契约破坏，rc=3）。
//
// ## 统计口径（固定、写死）
//
//  - `pixels` = width×height；`channels` = 格式通道数（1 或 4）。
//  - **非有限像素**：该像素任一通道为 NaN/±Inf ⟹ 计入 `nonFinitePixels`（按像素计一次），
//    整像素**不计入** l1/l2/max/nonzero（注释：一粒 NaN 不该污染整图范数）。
//  - `nonzeroPixels`：有限像素里任一通道 != 0 的像素数。
//  - `l1Norm` = Σ|v|（仅有限通道）；`l2Norm` = sqrt(Σv²)；`maxAbs` = max|v|；
//    `meanAbs` = l1Norm / 有限通道数（无有限通道时 = 0，**固定为 0 不写 null**）。
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace Knodax::imgqa {

/// 单枚浮点附件的逐像素统计读数（固定字段；无有限像素时 norm/max/mean 固定为 0）。
struct SensitivityAttachmentStats {
    int channels = 0;             ///< 1 或 4
    int64_t pixels = 0;           ///< width×height
    int64_t nonFinitePixels = 0;  ///< 任一通道非有限的像素数（不计入后续范数）
    int64_t nonzeroPixels = 0;    ///< 有限像素中任一通道 != 0 的像素数
    double l1Norm = 0.0;          ///< Σ|v|（有限通道）
    double l2Norm = 0.0;          ///< sqrt(Σv²)（有限通道）
    double maxAbs = 0.0;          ///< max|v|（有限通道）
    double meanAbs = 0.0;         ///< l1Norm / 有限通道数（无有限通道 = 0）
};

/// 该格式串是否属于本命令分析的浮点档（rgba16/32_sfloat、r16/32_sfloat）。
[[nodiscard]] bool isFloatAttachmentFormat(const std::string& tag);

/// 浮点档的通道数（1 或 4）；未知格式 = 0。
[[nodiscard]] int floatAttachmentChannels(const std::string& tag);

/// 解码并统计一枚浮点附件（行紧凑、小端；half 解码复用全仓唯一 `halfBitsToFloat`）。
/// 未知格式返回 nullopt（调用方跳过）；已知格式但 payload 长度不符抛 std::runtime_error。
[[nodiscard]] std::optional<SensitivityAttachmentStats> analyzeFloatAttachment(
    const std::string& format, std::span<const uint8_t> payload, uint32_t width,
    uint32_t height, const std::string& what);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_SENSITIVITY_REPORT_METRIC_H
