// seq_metrics_io.cpp —— 容器/清单 IO 层实现（职责与 fail-fast 口径 → `seq_metrics_io.h`）。
#include "seq_metrics_io.h"

#include "imgqa_io.h"  // readTextFile / readBinaryFile（工具侧唯一读写口径）

#include <cstdio>
#include <stdexcept>
#include <utility>

#include <nlohmann/json.hpp>

import raw_image;  // parseRawImageHeader / kRawImageHeaderBytes（容器解析唯一出处）

namespace Knodax::imgqa {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

[[noreturn]] void bad(const std::string& what)
{
    throw std::runtime_error("seq-metrics: " + what);
}

const json& member(const json& j, const char* key, const std::string& ctx)
{
    if (!j.is_object() || !j.contains(key))
        bad(ctx + " 缺字段 `" + key + "`");
    return j.at(key);
}

std::string strMember(const json& j, const char* key, const std::string& ctx)
{
    const json& v = member(j, key, ctx);
    if (!v.is_string() || v.get<std::string>().empty())
        bad(ctx + " 字段 `" + key + "` 必须是非空字符串");
    return v.get<std::string>();
}

int64_t intMember(const json& j, const char* key, const std::string& ctx)
{
    const json& v = member(j, key, ctx);
    if (!v.is_number_integer())
        bad(ctx + " 字段 `" + key + "` 必须是整数");
    return v.get<int64_t>();
}

std::pair<uint32_t, uint32_t> sizeMember(const json& j, const char* key,
    const std::string& ctx)
{
    const json& v = member(j, key, ctx);
    if (!v.is_array() || v.size() != 2 || !v[0].is_number_integer()
        || !v[1].is_number_integer())
        bad(ctx + " 字段 `" + key + "` 必须是 [w,h] 两整数");
    const auto w = v[0].get<int64_t>();
    const auto h = v[1].get<int64_t>();
    if (w <= 0 || h <= 0 || w > 65535 || h > 65535)
        bad(ctx + " 字段 `" + key + "` 尺寸非法");
    return {static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
}

std::pair<uint32_t, uint32_t> whMember(const json& j, const std::string& ctx)
{
    const auto w = intMember(j, "width", ctx);
    const auto h = intMember(j, "height", ctx);
    if (w <= 0 || h <= 0 || w > 65535 || h > 65535)
        bad(ctx + " 字段 width/height 尺寸非法");
    return {static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
}

struct RawFile {
    Knodax::RawImageHeader header;
    std::vector<uint8_t> bytes;
};

RawFile readRawFile(const fs::path& path, const std::string& what)
{
    const std::string prefix = "seq-metrics: 缺文件/读不到 " + what + ": ";
    RawFile out;
    out.bytes = readBinaryFile(path, prefix.c_str());
    const auto header = Knodax::parseRawImageHeader(out.bytes);
    if (!header)
        bad(what + " raw 容器解析失败: " + path.string()
            + "（magic / 头布局 / payloadBytes / 文件长度任一不符）");
    out.header = *header;
    return out;
}

void requireHeader(const RawFile& raw, uint32_t w, uint32_t h, const std::string& format,
    const std::string& what)
{
    if (raw.header.width != w || raw.header.height != h)
        bad(what + " 尺寸 " + std::to_string(raw.header.width) + "x"
            + std::to_string(raw.header.height) + " ≠ 期望 " + std::to_string(w) + "x"
            + std::to_string(h));
    if (raw.header.formatTag != format)
        bad(what + " 格式 `" + raw.header.formatTag + "` ≠ 期望 `" + format + "`");
}

std::span<const uint8_t> payloadOf(const RawFile& raw)
{
    return std::span<const uint8_t>(raw.bytes.data() + Knodax::kRawImageHeaderBytes,
        raw.header.payloadBytes);
}

std::string rawName(const char* stem, int idx, const char* suffix)
{
    char buf[64];
    std::snprintf(buf, sizeof buf, "%s%04d%s", stem, idx, suffix);
    return buf;
}

fs::path findOptionalFrame(const fs::path& dir, const std::string& first,
    const std::string& second, const std::string& what, int idx)
{
    const fs::path a = dir / first;
    if (fs::exists(a))
        return a;
    const fs::path b = dir / second;
    if (fs::exists(b))
        return b;
    bad(what + " 缺帧 idx=" + std::to_string(idx) + "（试过 " + a.string() + " / "
        + b.string() + "）");
}

SeqFrameRef parseFrameRef(const json& fr, int i, const SeqManifest& man)
{
    const std::string ctx = "manifest.frames[" + std::to_string(i) + "]";
    if (!fr.is_object())
        bad(ctx + " 不是对象");
    if (intMember(fr, "idx", ctx) != i)
        bad(ctx + " idx 不等于下标（缺帧/错序）");
    SeqFrameRef ref;
    ref.idx = i;
    ref.phase = strMember(fr, "phase", ctx);
    ref.stepIndex = static_cast<int>(intMember(fr, "stepIndex", ctx));
    const json& gt = member(fr, "gt", ctx);
    ref.gtFile = strMember(gt, "file", ctx + ".gt");
    const auto gtSz = whMember(gt, ctx + ".gt");
    if (gtSz.first != man.outW || gtSz.second != man.outH)
        bad(ctx + ".gt 尺寸 ≠ resolution.output");
    const json& inputs = member(fr, "inputs", ctx);
    const json& vel = member(inputs, "velocity", ctx + ".inputs");
    ref.velFile = strMember(vel, "file", ctx + ".inputs.velocity");
    const auto velSz = whMember(vel, ctx + ".inputs.velocity");
    if (velSz.first != man.renderW || velSz.second != man.renderH)
        bad(ctx + ".inputs.velocity 尺寸 ≠ resolution.render");
    const json& depth = member(inputs, "depth", ctx + ".inputs");
    ref.depthFile = strMember(depth, "file", ctx + ".inputs.depth");
    const auto depSz = whMember(depth, ctx + ".inputs.depth");
    if (depSz.first != man.renderW || depSz.second != man.renderH)
        bad(ctx + ".inputs.depth 尺寸 ≠ resolution.render");
    return ref;
}

}  // namespace

SeqManifest seqLoadManifest(const fs::path& seqDir)
{
    const fs::path mpath = seqDir / "manifest.json";
    const std::string text = readTextFile(mpath, "seq-metrics: 读不到 manifest: ");
    json root;
    try {
        root = json::parse(text);
    } catch (const std::exception& e) {
        bad("manifest 不是合法 JSON: " + mpath.string() + "（" + e.what() + "）");
    }
    if (!root.is_object())
        bad("manifest 顶层不是对象: " + mpath.string());
    if (strMember(root, "schema", "manifest") != "gt-dynamic-seq-v1")
        bad("schema ≠ gt-dynamic-seq-v1（本命令只吃 1B 动态配对序列）");
    const json& timing = member(root, "timing", "manifest");
    SeqManifest man;
    const auto warm = intMember(timing, "warmup", "manifest.timing");
    const auto win = intMember(timing, "window", "manifest.timing");
    if (warm < 0 || win < 0)
        bad("timing.warmup/window 为负数");
    man.warmup = static_cast<int>(warm);
    man.window = static_cast<int>(win);
    const json& res = member(root, "resolution", "manifest");
    const auto outSz = sizeMember(res, "output", "manifest.resolution");
    const auto renderSz = sizeMember(res, "render", "manifest.resolution");
    man.outW = outSz.first;
    man.outH = outSz.second;
    man.renderW = renderSz.first;
    man.renderH = renderSz.second;
    const json& frames = member(root, "frames", "manifest");
    if (!frames.is_array() || static_cast<int64_t>(frames.size()) != warm + win)
        bad("manifest.frames 条数 ≠ warmup+window=" + std::to_string(warm + win)
            + "（缺帧/不连续）");
    for (size_t i = 0; i < frames.size(); ++i)
        man.frames.push_back(parseFrameRef(frames[i], static_cast<int>(i), man));
    return man;
}

SeqImage seqLoadGt(const fs::path& seqDir, const SeqFrameRef& ref, const SeqManifest& man)
{
    const fs::path path = seqDir / ref.gtFile;
    const std::string what = "GT 帧 " + std::to_string(ref.idx);
    RawFile raw = readRawFile(path, what);
    const std::string fmt = raw.header.formatTag;
    if (fmt != "rgba32_sfloat" && fmt != "rgba16_sfloat")
        bad(what + " 格式 `" + fmt + "` 不是 rgba32_sfloat/rgba16_sfloat");
    requireHeader(raw, man.outW, man.outH, fmt, what);
    return seqDecodeImage(payloadOf(raw), man.outW, man.outH, fmt, what + " (" + path.string() + ")");
}

SeqImage seqLoadPred(const fs::path& predDir, int idx, uint32_t width, uint32_t height)
{
    const fs::path path = findOptionalFrame(predDir, rawName("frame_", idx, ".bin"),
        rawName("", idx, ".bin"), "预测帧", idx);
    const std::string what = "预测帧 " + std::to_string(idx);
    RawFile raw = readRawFile(path, what);
    const std::string fmt = raw.header.formatTag;
    if (fmt != "rgba32_sfloat" && fmt != "rgba16_sfloat")
        bad(what + " 格式 `" + fmt + "` 不是 rgba32_sfloat/rgba16_sfloat");
    requireHeader(raw, width, height, fmt, what);
    return seqDecodeImage(payloadOf(raw), width, height, fmt, what + " (" + path.string() + ")");
}

cv::Mat seqLoadMask(const fs::path& maskDir, int idx, uint32_t width, uint32_t height)
{
    const fs::path path = findOptionalFrame(maskDir, rawName("mask_", idx, ".bin"),
        rawName("", idx, ".bin"), "mask 帧", idx);
    const std::string what = "mask 帧 " + std::to_string(idx);
    RawFile raw = readRawFile(path, what);
    requireHeader(raw, width, height, "r8_unorm", what);
    return seqDecodeMask(payloadOf(raw), width, height, what + " (" + path.string() + ")");
}

SeqImage seqLoadVelocity(const fs::path& seqDir, const SeqFrameRef& ref, const SeqManifest& man)
{
    const fs::path path = seqDir / ref.velFile;
    const std::string what = "velocity 帧 " + std::to_string(ref.idx);
    RawFile raw = readRawFile(path, what);
    requireHeader(raw, man.renderW, man.renderH, "rgba16_sfloat", what);
    return seqDecodeImage(payloadOf(raw), man.renderW, man.renderH, "rgba16_sfloat",
        what + " (" + path.string() + ")");
}

std::vector<float> seqLoadDepth(const fs::path& seqDir, const SeqFrameRef& ref,
    const SeqManifest& man)
{
    const fs::path path = seqDir / ref.depthFile;
    const std::string what = "depth 帧 " + std::to_string(ref.idx);
    RawFile raw = readRawFile(path, what);
    requireHeader(raw, man.renderW, man.renderH, "d32_sfloat", what);
    return seqDecodeDepth(payloadOf(raw), man.renderW, man.renderH,
        what + " (" + path.string() + ")");
}

}  // namespace Knodax::imgqa
