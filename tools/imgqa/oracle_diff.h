#ifndef KDX_IMGQA_ORACLE_DIFF_H
#define KDX_IMGQA_ORACLE_DIFF_H
// oracle_diff.h —— `imgqa fsr-oracle` 的**跨 TU 面**（类型 + 纯判据函数声明）。
//
// ## 这台量具防的是什么（阶段 2：docs/FSR纳入自身_plan.md §4.2）
// 自家 Slang 逐 pass 移植要用 vendor 的逐 pass dump 当 oracle。dump 的每一条
// `(pass × 资源 × 判据)` 在 manifest 里带档位标签：
//   · **A0 结构/离散逐位**：资源 manifest、dispatch 维度与顺序、clear/discard/reset 值、
//     frameIndex/resourceFrameIndex 相位、LUT/默认/1×1 常量。跨实现/跨设备都应相等。
//   · **A1 同表达式浮点逐位**：同设备/同 permutation/同输入/同运算顺序下 raw 逐字节相等；
//     纯空间每帧 reset 档作硬判据（manifest `nonBitExact=false`）；`nonBitExact=true`
//     （时域 smoke 档）只报读数、不判 FAIL。
//   · **B 容差档**：近似函数被可微/解析实现替换后的前向数值。**预算必须显式声明在清单里**
//     （`budget` 缺字段 / null = FAIL，不给默认宽容差）。阶段 3 只允许显式记录
//     `downgradedFrom`+`downgradeReason` 后把 A1 降档到 B。
//
// 分层的缝（照 rawdiff 先例）：纯判据层（oracle_diff_metric.cpp）不碰磁盘/引擎，selftest
// 用合成字节直打；仪器层（oracle_diff.cpp）只做 manifest/raw 读盘、前置对账、出表/JSON/退码。
// 容器解析只走 `raw_image::parseRawImageHeader`，本层不抄 64 字节头偏移。
#include <cstdint>
#include <string>
#include <vector>

namespace Knodax::imgqa {

/// 一枚已解析的 raw 层（manifest 元数据 + payload）。
struct OracleLayer {
    std::string name;
    std::string pass;
    std::string resource;
    std::string criterion;
    std::string format;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bytesPerPixel = 0;
    std::string tier;
    bool informationalOnly = false;  ///< 时域 smoke 档：只报读数，不进 rc
    std::string downgradedFrom;      ///< 显式降档来源（只允许 "A1"）
    std::string downgradeReason;     ///< 非空 = 已记录降档理由
    std::string budgetError;         ///< 非空 = 预算缺失/非法（B 档据此 FAIL）
    bool hasBudget = false;
    double budgetMaxAbs = 0.0;
    double budgetMaxUlp = 0.0;
    double budgetDiffPixelRatio = 0.0;
    bool hasBudgetEnergyRatio = false;
    double budgetEnergyRatio = 0.0;
    bool hasBudgetCentroidPx = false;
    double budgetCentroidPx = 0.0;
    std::vector<uint8_t> payload;
};

/// manifest 的 A0 结构面（逐节 canonical JSON；两边必须逐节相等）。
struct OracleFacts {
    std::string schema;
    std::string scenario;
    std::string policy;
    std::string tier;
    std::string deviceName;
    std::string permutationJson;
    bool nonBitExact = false;
    uint32_t frame = 0;
    std::vector<std::pair<std::string, std::string>> structuralSections;
    std::vector<OracleLayer> layers;
};

/// 两跑同格式同尺寸 raw 的读数（A0/A1 看 cellsDiff/字节相等，B 看三项 + 能量/质心）。
struct OracleMetrics {
    int64_t cellsDiff = 0;         ///< 逐 texel：任一字节不同即算 1 格
    double diffPixelRatio = 0.0;   ///< cellsDiff / (width*height)
    uint64_t maxUlp = 0;           ///< 同符号有限值位模式整数差最大值（浮点格式）
    double maxAbs = 0.0;           ///< 浮点解码后的线性差最大值（整数格式 = 0 / 不适用）
    int64_t signMismatch = 0;
    int64_t nonFiniteMismatch = 0;
    double energyRatio = 1.0;      ///< Σ|b| / Σ|a|（浮点面；常量场与全 0 场有守卫）
    double centroidPx = 0.0;       ///< |v| 加权质心位移（像素）
};

/// 单枚附件的裁决（纯函数输出）。
struct OracleVerdict {
    bool pass = false;
    bool informational = false;
    bool skipped = false;  ///< cand 标 UNVERIFIED（未实现 pass）：不参与 PASS 判据，只报 SKIP
    std::string tierUsed;
    OracleMetrics metrics;
    std::string why;
};

/// 格式 tag → 标量字节数（0 = 未知）。
[[nodiscard]] uint32_t oracleScalarBytes(const std::string& tag);
/// 该格式是否是浮点（maxAbs/ULP 才有意义）。
[[nodiscard]] bool oracleIsFloatFormat(const std::string& tag);

/// 逐 texel + 逐标量比对两枚同格式同尺寸层；尺寸/格式不符 = 抛。
[[nodiscard]] OracleMetrics oracleCompareLayers(const OracleLayer& a, const OracleLayer& b);

/// 前置对账（纯函数）：schema/scenario/非逐位档/设备/permutation 一致 + 附件集合与几何一致。
/// `structureOnly=true`（A0 结构面对拍）跳过设备/permutation 一致（A0 跨设备成立），
/// 其余前置逐条不变。
/// @return 空串 = 通过；非空 = 可直接进异常的归因文案。
[[nodiscard]] std::string oraclePreconditionError(const OracleFacts& ref, const OracleFacts& cand,
    bool structureOnly = false);

/// A0 结构面逐节对账：返回空串 = 相等；非空 = 第一条不等节的点名。
[[nodiscard]] std::string oracleStructuralDiff(const OracleFacts& ref, const OracleFacts& cand);

/// 单枚附件按档分派裁决（A0/A1 逐位；B 容差 + 强制预算；显式 A1→B 降档需理由）。
/// cand 层标 `UNVERIFIED`（未实现 pass 的诚实占位）时返回 `skipped=true` 且 `pass=false`：
/// 它**不得被算作 PASS 判据**（命令行把它们计 SKIP、不进 rc；且全部层都 UNVERIFIED 时
/// 没有已验证层 = 整体 FAIL）。
[[nodiscard]] OracleVerdict oracleJudge(const OracleFacts& ref, const OracleLayer& ra,
    const OracleFacts& cand, const OracleLayer& ca);

/// 单行判定表文本。
[[nodiscard]] std::string oracleRowText(const OracleLayer& refLayer, const OracleVerdict& v);

// ── 仪器层（oracle_diff.cpp）────────────────────────────────────────────────────────────
/// `imgqa fsr-oracle` 命令本体：读两份 dump 目录、前置对账、按档分派、出表/JSON/退码。
/// `structureOnly=true` = **A0 结构面模式**：只判 manifest 结构节（resources/actions/
/// passes/pingPong/constantsBits/spdBits/rcasBits/dispatchBits/inputs/frame-phase），
/// 逐附件 raw 判据全部标 SKIP（不进 rc）；用于阶段 3 切片 1 的占位内容（tier 标 UNVERIFIED）。
/// 默认 false = 既有 A0/A1/B 逐档判据逐字不变。
/// @throws std::runtime_error 前置不满足 / 读盘失败 / manifest 非法（一律 rc=3）
/// @return 0 = 全部 PASS；1 = 任一 FAIL
int cmdFsrOracle(const std::string& refDir, const std::string& candDir,
    const std::string& jsonPath, bool structureOnly);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_ORACLE_DIFF_H
