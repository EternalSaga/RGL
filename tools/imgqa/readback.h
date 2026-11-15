#ifndef RGL_IMGQA_READBACK_H
#define RGL_IMGQA_READBACK_H
// readback 仪器内部头 —— 跨 TU 面（类型 + 声明 + 量具常数）的唯一出处。
//
// ## 这台仪器防的是哪一个真实缺陷
//
// `/readback` 把同帧的 `ao` / `gbuffer_position` / `gbuffer_normal` 以 raw 容器 + 同帧
// 8-bit PNG 落到磁盘。引擎侧写得对**不代表**工具侧读得对：头偏移抄错、staging 偏移串道、
// PNG 与 .bin 来自不同帧、某附件读的是未初始化内存——这四种失效都能让「看起来有文件、
// 数值也像那么回事」的读数出现。本仪器把「三份文件来自同一帧、PNG 只是原字节的投影」
// 变成四条常驻判据。
//
// ## 分层的缝（照 transparent_gi 的拆法）
//
//   · 纯判据层（本文件的函数声明，实现 = readback.cpp 的非匿名函数）：
//     `parseReadbackLayer` / `checkReadbackContainer` / `compareReadbackProjection` /
//     `readbackAoStats` / `readbackBinsIdentical` / 三个投影算子。
//     这一层**不碰引擎、不碰 OpenCV**，`imgqa selftest` 用合成字节直接打。
//   · 仪器层（readback.cpp 的匿名 namespace）：冻结配置自检 + Engine 会话 + RPC + 读盘 +
//     四条 Verdict + 台账。
//
// ## 判据（阈值理由 → tools/imgqa/data/judgments.lua）
//
//   J1 `readback-container`   —— 容器头 / 尺寸三方对账 / 名字与顺序 == kRawReadbackAttachments
//   J2 `readback-projection`  —— 工具侧独立投影逐像素 == 同帧 PNG（主判据）
//   J3 `readback-ao-alive`    —— AO 原始字节 distinct ≥ 16、min ≤ 64、max ≥ 192（阳性锚点）
//   J4 `readback-repeatable`  —— 同进程第二次 /readback 的三份 .bin 与第一次逐字节相同
//
// ## 附件名单与「可选追加项」的边界（2026-11-15，`/readback` 加了 attachments 字段之后）
//
// `/readback` 现在能点名几枚 **debug 附件**（白名单 = `raw_image::kRawReadbackOptionalAttachments`：
// rtgi_fixed / rtgi_fixed2 / rtgi_nrd_radiance / rtgi_nrd_accum / rtgi_diffuse /
// rtgi_diffuse_full），它们**只会追加在固定三项与条件项之后**。本仪器**不发**该字段 ⟹
// 产物恒为固定三项（工厂配置下 DDGI 不在图里），四条判据的下标定位与条数断言
// （`requireBundleFiles` / `requireManifestDocument` 都按 `kRawReadbackAttachments.size()` 数）
// **一字未改仍然成立**。
//
// 🔴 若将来要让本仪器也点 debug 附件：**J1–J4 只校验固定三项，新增项不参与判据**
// （它们没有工具侧的独立投影实现，混进来只会把 J2 的对拍面稀释成"两边同式同源"那种假绿）。
// 那批附件的口径页在采集侧：PNG 用的是**声明了尺度的 log2 拉伸**（不是交付外观档），
// 尺度与裁顶底/NaN 计数随图落在 `manifest.attachments[i].pngViz`；判据只准读 `.bin`。
//
// **无 flag 是设计**：配置目录、输出目录、帧号、阈值都是量具的组成部分，能调 = 能调绿。
#include "imgqa.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace RGL::imgqa {

// ── 量具常数（改动 = 改判据；阈值理由 = tools/imgqa/data/judgments.lua）──────────────
/// 冻结配置目录（qa/configs/proc_scene 的副本，三处差异写在目录内各文件头注）。
inline constexpr const char* kReadbackConfigDir = "qa/configs/readback";
/// 仪器输出根（相对引擎 CWD = build/rgl）。每次起跑前整棵删除，防止陈旧文件冒充新鲜产物。
inline constexpr const char* kReadbackOutRoot = "readback_qa";
/// 两次请求的输出子目录（顺序 = J4 的两个臂；都在 kReadbackOutRoot 下）。
inline constexpr const char* kReadbackRun1Dir = "readback_qa/r1";
inline constexpr const char* kReadbackRun2Dir = "readback_qa/r2";
/// J3：AO 原始字节的不同取值数下限。
inline constexpr int kReadbackAoDistinctFloor = 16;
/// J3：AO 最小值必须 ≤ 它（接触区 < 0.5 的宽版本；开放区恒 255）。
inline constexpr int kReadbackAoMinCeiling = 64;
/// J3：AO 最大值必须 ≥ 它（开放区 = 1.0 → 字节 255；留 63 档余量）。
inline constexpr int kReadbackAoMaxFloor = 192;

/// 一个附件的 raw 容器（payload 已从 64 字节头后面切出；头字段是解析结果，不抄偏移）。
struct ReadbackLayer {
    std::string name;              ///< 附件名（顺序契约 = kRawReadbackAttachments）
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bytesPerPixel = 0;
    std::string formatTag;
    uint64_t payloadBytes = 0;
    uint64_t fileBytes = 0;        ///< 磁盘文件总字节（应 == 64 + payloadBytes）
    std::vector<uint8_t> payload;  ///< 行紧凑、top-down 原始像素
};

/// manifest `attachments[i]` 的元数据（只取判据用到的字段）。
struct ReadbackManifestEntry {
    std::string name;
    std::string format;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bytesPerPixel = 0;
};

/// manifest 的机位之外、判据要的帧尺寸（来源 = `/state` 的 renderWidth/renderHeight）。
struct ReadbackFrameSize {
    uint32_t width = 0;
    uint32_t height = 0;
};

/// 同帧 PNG 的 RGBA8 像素（引擎 writePng 恒写 RGBA，A 通道保留 255）。
struct ReadbackPng {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;  ///< width*height*4，行紧凑
};

/// J2 的逐像素比对结果。
struct ReadbackProjection {
    bool exact = false;   ///< 所有比较通道逐字节相等
    int maxDiff = 0;      ///< 各通道绝对差的最大值（0 = exact）
    int64_t compared = 0; ///< 比较的通道数（= 像素数 × 4）
};

/// J3 的 AO 分布读数。
struct ReadbackAoStats {
    int distinct = 0;
    int min = 0;
    int max = 0;
    double mean = 0.0;
};

/// 一次 `/readback` 的回包（判据只消费这三组路径 + 帧号）。
struct ReadbackBundle {
    uint32_t frame = 0;
    std::vector<std::string> files;  ///< 三个 .bin 的绝对路径，顺序 = 附件名单
    std::vector<std::string> pngs;   ///< 三个 .png 的绝对路径，同序
    std::string manifest;            ///< manifest.json 绝对路径
};

// ── 纯判据层（readback.cpp；selftest 用合成字节直打，不启引擎）────────────────────

/// 格式 tag ↔ 每像素字节数（容器契约；`parseRawImageHeader` 只校验 bpp 在合法集合里，
/// 交叉一致性由 J1 钉）。未知格式 = 0。公开是为了让 selftest 用同一份映射造合成容器。
[[nodiscard]] uint32_t readbackFormatBpp(const std::string& tag);

/// 解析一个 raw 容器（必须是 raw_image 的同一份解析器；不抄头偏移）。
/// 磁盘内容非法 = 抛（消息点名文件与「头偏移抄错/文件截断」两种最可能）。
[[nodiscard]] ReadbackLayer parseReadbackLayer(std::span<const uint8_t> bytes,
    const std::string& name);

/// J1 的纯函数本体：容器契约 + 尺寸三方对账 + 附件名字与顺序。
/// @param layers 三个已解析的容器（顺序 = 回包顺序）
/// @param entries manifest 的 attachments（同序）
/// @param render `/state` 的渲染尺寸
/// @param why 失败时写入可归因说明（成功不动）
/// @return true = 全部契约成立
[[nodiscard]] bool checkReadbackContainer(const std::vector<ReadbackLayer>& layers,
    const std::vector<ReadbackManifestEntry>& entries, ReadbackFrameSize render,
    std::string& why);

/// J2 的三个投影算子（**工具侧独立第二实现**，照 `capture_sink_impl.cppm` 的口径重写，
/// 不 import 引擎）。公式必须与那边同式不同源：两侧一致才有对拍意义。
[[nodiscard]] uint8_t readbackProjectAoByte(uint8_t raw);
[[nodiscard]] uint8_t readbackProjectPositionByte(float value);
[[nodiscard]] uint8_t readbackProjectNormalByte(int16_t value);

/// J2 的纯函数本体：把 payload 按格式投影成 8-bit，与同帧 PNG 逐像素比较。
/// 比较**四个通道**：ao 要求 R/G/B == raw 且 A == 255；position 要求 RGB 投影且 A == 255；
/// normal 要求 RG 投影且 B/A == 255。格式不由名字猜（吃容器 formatTag），未知格式 = 抛。
[[nodiscard]] ReadbackProjection compareReadbackProjection(const ReadbackLayer& layer,
    const ReadbackPng& png);

/// J3 的分布读数（distinct / min / max / mean）。
[[nodiscard]] ReadbackAoStats readbackAoStats(const ReadbackLayer& layer);
/// J3 的判据本体：distinct ≥ 16 且 min ≤ 64 且 max ≥ 192。
[[nodiscard]] bool readbackAoAlive(const ReadbackAoStats& stats);
/// J3 的**范围**半边（min/max）。单独暴露是给 selftest 说明「四个锚点值满足范围，
/// 但 distinct 是另一条独立条件」——两条同时成立才算 J3 绿。
[[nodiscard]] bool readbackAoRangeAlive(const ReadbackAoStats& stats);

/// J4 的纯函数本体：两份容器字节逐字节相同（含头）。
[[nodiscard]] bool readbackBinsIdentical(std::span<const uint8_t> a,
    std::span<const uint8_t> b);

}  // namespace RGL::imgqa

#endif  // RGL_IMGQA_READBACK_H
