#ifndef KDX_IMGQA_RAWDIFF_H
#define KDX_IMGQA_RAWDIFF_H
// rawdiff.h —— `imgqa rawdiff` 的**跨 TU 面**（类型 + 纯判据函数声明）。
//
// ## 这台判据防的是哪一个真实缺陷（债-199，git:docs/denoiser_replay_plan.md §8.10/§8.11）
//
// 截图锚只比 8-bit PNG/SSIM：实测「raw 面 15 个半分辨率 texel × 1 个 fp16 ULP」而两张 PNG 锚
// 照样逐位命中。同时同构建同落帧的 raw 面自己也会抖（0–187 格、≤3e-4，P4c/P5a 实测），
// 所以判据不能是固定名单里的「零容差」，必须**自校准地板**：每枚附件用两臂各自的同构建两跑
// 当分类器与地板，再判跨臂差异。
//
// ## 分层的缝（照 readback_metric.cpp 的先例）
//
//   · 纯判据层（rawdiff_metric.cpp）：容器字节 → 逐 texel 差 / 位模式 ULP / 浮点线性差 → 分类
//     与地板裁决。不碰引擎、不碰磁盘、不碰 OpenCV；`imgqa selftest` 用 encodeRawImage 合成的
//     容器直接打它（六个场景全在这一层可复现）。
//   · 仪器层（rawdiff.cpp）：读四份 manifest.json / 四组 .bin、跑前置、装配行、出 JSON、退码。
//     它只做「磁盘 → 判据的输入」与「判据的输出 → 人/机读」，不重写任何判据算术。
//
// ## 口径（唯一真相源 = rawdiff_metric.cpp 头注 + tools/imgqa/data/judgments.lua）
//
//   A1 `rawdiff-cross-arm` —— 一枚附件一行：deterministic（两臂同构建对都逐位相同 ⟹ 跨臂必须
//      逐位相同，且 signMismatch / nonFiniteMismatch 都为 0）/ jittery（地板 = 两臂同构建对五项
//      逐项最大，跨臂五项都 ≤ 地板）。任一 FAIL
//      ⟹ 退出码 1；前置不满足 ⟹ 抛（不出 PASS）。
//
// 🔴 本文件不重抄 manifest 契约：字段校验与文案口径照 `readback.cpp`（version/frame/renderOrigin/
//   camera/attachments 与 attachments[i] 的 name/file/png/format/width/height/bytesPerPixel）。
// 🔴 容器解析只走 `raw_image::parseRawImageHeader`，本层不抄头偏移。
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Knodax::imgqa {

/// 一枚已解析的 raw 容器（payload 从 64 字节头后切出；头字段是解析结果，不抄偏移）。
struct RawDiffLayer {
    std::string name;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bytesPerPixel = 0;
    std::string formatTag;
    std::vector<uint8_t> payload;
};

/// manifest 里一枚附件的元数据（判据只消费这几项；字段口径 = readback.cpp 的 parseManifestEntry）。
struct RawDiffAttachmentMeta {
    std::string name;
    std::string file;      ///< 相对运行目录的 .bin 文件名（仪器层拼路径用，判据不碰）
    std::string format;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bytesPerPixel = 0;
};

/// 一份 manifest 的判据事实（顺序 = 四个目录 a1/a2/b1/b2）。
struct RawDiffManifestFacts {
    uint32_t frame = 0;
    std::vector<RawDiffAttachmentMeta> attachments;
};

/// 四次运行的目录标签（错误文案点名用，与命令 flag 同字）。
inline constexpr std::array<const char*, 4> kRawDiffDirLabels{"--a1", "--a2", "--b1", "--b2"};

// ── 纯判据层（rawdiff_metric.cpp；selftest 用合成字节直打，不启引擎、不读盘）────────────

/// 格式 tag → 标量字节数（ULP 按标量取位模式）；0 = 未知格式（调用方拒）。
[[nodiscard]] uint32_t rawdiffScalarBytes(const std::string& tag);
/// 该格式的最大线性差（maxAbs）有没有意义：只有浮点格式才解码，整数格式留 0 并打印 n/a。
[[nodiscard]] bool rawdiffIsFloatFormat(const std::string& tag);

/// IEEE binary32 位模式 → float（memcpy，不做任何数值变换）。
/// ⚠ half 的解码**不在这里**：全仓唯一实现 = `half_bits.{h,cpp}`（与 `raw_view` 同一份，
///   纯判据层也能吃：那一头只有 `<cstdint>` + `<bit>`）。本层原有的第二实现（`ldexp` 算术、
///   NaN 塌成 quiet_NaN）已合并过去；穷举 65536 位模式实测非 NaN 分歧 0。
[[nodiscard]] float rawdiffFloatBitsToFloat(uint32_t bits);

/// 两次同帧同附件的读数（在三对不同运行上各算一次：a1↔a2 / b1↔b2 / a1↔b1）。
struct RawDiffMetrics {
    int64_t cellsDiff = 0;          ///< 逐 texel：任一字节不同即算 1 格
    uint64_t maxUlp = 0;            ///< 位模式整数差的最大值（同符号有限值）
    double maxAbs = 0.0;            ///< 浮点格式解码后的线性差最大值（整数格式恒 0 = 不适用）
    int64_t signMismatch = 0;       ///< 符号位不同（+0 vs −0 也算），单独一档并点名
    int64_t nonFiniteMismatch = 0;  ///< NaN/Inf 参与，单独一档并点名
};

/// 逐 texel + 逐标量比对两张同格式同尺寸的层。尺寸/格式不符 = 抛（前置在仪器层已查，这里是
/// 防御：判据自己不许在错位字节上出数）。
[[nodiscard]] RawDiffMetrics rawdiffCompare(const RawDiffLayer& a, const RawDiffLayer& b);

enum class RawDiffClass { Deterministic, Jittery };

struct RawDiffVerdict {
    RawDiffClass cls = RawDiffClass::Deterministic;
    RawDiffMetrics armA;   ///< a1↔a2
    RawDiffMetrics armB;   ///< b1↔b2
    RawDiffMetrics floor;  ///< jittery 时 = 两臂五项逐项最大；deterministic 时全 0
    RawDiffMetrics cross;  ///< a1↔b1
    bool pass = false;
    std::string why;       ///< FAIL 的点名归因；PASS 时是简短通过理由
};

/// 分类与裁决本体（纯函数）：两臂同构建对都逐位相同 → deterministic（跨臂必须逐位相同）；
/// 否则 jittery（地板五项都 0 却分类成 jittery = 自相矛盾，抛）。特殊档 signMismatch /
/// nonFiniteMismatch 与三个常规读数同权参与两个分支的判决。
[[nodiscard]] RawDiffVerdict rawdiffJudge(const RawDiffMetrics& armA, const RawDiffMetrics& armB,
    const RawDiffMetrics& cross);

/// 前置对账（纯函数，selftest 直接喂四份事实）：① 四份 frame 必须相等（P5b 的坑：不同落帧
/// 会被读成"逐位相同"）；② 四份附件集合相等；③ selected 在四份里都在（缺 = 点名目录与附件）；
/// ④ 每枚 selected 的 width/height/format/bytesPerPixel 四份一致（第四份不一致也要抛）。
/// @return 空串 = 通过；非空 = 可直接进异常的归因文案。
[[nodiscard]] std::string rawdiffPreconditionError(
    const std::array<RawDiffManifestFacts, 4>& runs, const std::vector<std::string>& selected);

/// 一行判定表（stdout 与 --json 共用的口径）：`[i] name fmt WxH cls ... PASS/FAIL ...`。
[[nodiscard]] std::string rawdiffRowText(const std::string& name, const std::string& format,
    uint32_t width, uint32_t height, const RawDiffVerdict& v);

// ── 仪器层（rawdiff.cpp）─────────────────────────────────────────────────────────────────

/// `imgqa rawdiff` 命令本体。四个目录 = 两臂各自的同构建两跑；空 attachmentsCsv = 四份清单并集。
/// @throws std::runtime_error 前置不满足 / 读盘失败 / 容器非法（一律 rc=3，不出 PASS）
/// @return 0 = 全部 PASS；1 = 任一 FAIL
int cmdRawdiff(const std::string& a1, const std::string& a2, const std::string& b1,
    const std::string& b2, const std::string& attachmentsCsv, const std::string& jsonPath);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_RAWDIFF_H
