#ifndef KDX_IMGQA_SEQ_METRICS_IO_H
#define KDX_IMGQA_SEQ_METRICS_IO_H
// seq_metrics_io.h —— `seq-metrics` 的**容器/清单 IO 层**（读 gt-dynamic-seq-v1 数据集）。
//
// 这条缝（判据 = 职责边界）：本层只回答「manifest/KDXRAW01 文件 → 已解码数值 / 尺寸格式
// 校验」，不做任何误差算术（那些在 seq_metrics.*），也不做汇总/JSON/打印（在
// seq_metrics_cmd.cpp）。所有缺失/尺寸/格式/非有限错误都在这里 fail-fast 抛出（rc=3）。
//
// 输入目录布局（gt-dynamic-seq-v1，见 tools/gt_dynamic_seq.py）：
//   <seq>/manifest.json
//   <seq>/frames/<idx>/gt/gt_scene_hdr.bin          rgba32_sfloat（也接受 rgba16_sfloat）
//   <seq>/frames/<idx>/inputs/{velocity,depth}.bin  rgba16_sfloat / d32_sfloat
// 预测帧目录（可选，阶段 2/3 训练输出入口）：
//   <pred>/frame_<idx:04d>.bin 或 <pred>/<idx:04d>.bin   rgba16_sfloat / rgba32_sfloat
// 可选掩膜目录：<mask>/mask_<idx:04d>.bin 或 <mask>/<idx:04d>.bin（KDXRAW01 r8_unorm）。
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "seq_metrics.h"

namespace Knodax::imgqa {

/// manifest 里一帧的路径/几何事实（只留本仪器消费的字段；校验在加载期完成）。
struct SeqFrameRef {
    int idx = 0;
    std::string phase;
    int stepIndex = 0;
    std::string gtFile;
    std::string velFile;
    std::string depthFile;
};

/// manifest 的序列级事实（warmup/window/分辨率 + 逐帧引用）。
struct SeqManifest {
    int warmup = 0;
    int window = 0;
    uint32_t outW = 0;
    uint32_t outH = 0;
    uint32_t renderW = 0;
    uint32_t renderH = 0;
    std::vector<SeqFrameRef> frames;
};

/// 读并校验 `<seq>/manifest.json`（schema == gt-dynamic-seq-v1；缺字段/缺帧/错尺寸/错格式 = 抛）。
[[nodiscard]] SeqManifest seqLoadManifest(const std::filesystem::path& seqDir);

/// 读当前帧 GT（按 frame ref 的相对路径；容器尺寸/格式与 manifest 对账，非有限 = 抛）。
[[nodiscard]] SeqImage seqLoadGt(const std::filesystem::path& seqDir,
    const SeqFrameRef& ref, const SeqManifest& man);

/// 读可选预测帧（frame_<idx:04d>.bin 或 <idx:04d>.bin；尺寸 = 输出分辨率，非有限 = 抛）。
[[nodiscard]] SeqImage seqLoadPred(const std::filesystem::path& predDir, int idx,
    uint32_t width, uint32_t height);

/// 读可选逐帧 mask（r8_unorm；非零 = 有效）；`maskDir` 空 = 不调用。
[[nodiscard]] cv::Mat seqLoadMask(const std::filesystem::path& maskDir, int idx,
    uint32_t width, uint32_t height);

/// 读当前帧速度（rgba16_sfloat；`.xy` prev−cur render 像素、`.z` 有效位）。
[[nodiscard]] SeqImage seqLoadVelocity(const std::filesystem::path& seqDir,
    const SeqFrameRef& ref, const SeqManifest& man);

/// 读当前帧 depth（d32_sfloat；天空判据由调用方给阈值）。非有限 = 抛。
[[nodiscard]] std::vector<float> seqLoadDepth(const std::filesystem::path& seqDir,
    const SeqFrameRef& ref, const SeqManifest& man);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_SEQ_METRICS_IO_H
