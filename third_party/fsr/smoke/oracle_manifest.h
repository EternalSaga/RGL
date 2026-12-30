// oracle_manifest.h —— FSR oracle dump 的 **manifest 数据模型 + JSON 写出**（dev-only）。
//
// manifest 是「同一份 raw 采集」的索引与档位规格：imgqa `fsr-oracle` 读它并按
// 每个 `(pass, 资源, 判据)` 的 `tier` 分派 A0/A1/B；B 档必须带 `budget`（本夹具写
// `"budget": null` = 未声明，比较器必须 FAIL，阶段 3 移植前填）。
// 字段清单 = 用户裁决的「每帧 dump 内容」：资源格式/尺寸/数量/mip/别名/history/1×1、
// pass 标签/维度/顺序、六类 clear/discard/reset 动作值、CB 标量快照、frameIndex/
// resourceFrameIndex 相位、设备名与 permutation flags。
#pragma once

#include "oracle_format.h"
#include "oracle_policy.h"

#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace fsroracle {

struct BitField {
    std::string name;
    uint32_t bits = 0;
};

struct ResourceRec {
    int32_t identifierId = 0;
    int32_t internalIndex = -1;
    std::string name;
    std::string identifier;
    int32_t ffxFormat = 0;
    std::string format;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t depth = 0;
    uint32_t mipCount = 0;
    uint32_t usage = 0;
    uint32_t flags = 0;
    bool isShared = false;
};

struct BindingRec {
    std::string slot;
    int32_t srvId = -1;
    int32_t uavId = -1;
};

struct ActionRec {
    int32_t actionClass = 0;
    std::string className;
    int32_t resourceId = 0;
    std::string resourceName;
    float clear[4] = {0, 0, 0, 0};
    bool discarded = false;
    std::string tier = "A0";
};

struct PassBinding {
    uint32_t slot = 0;
    int32_t resourceId = 0;
    std::string resourceName;
};

struct PassRec {
    int32_t ordinal = 0;
    int32_t passEnum = 0;
    std::string label;
    uint32_t dims[3] = {0, 0, 0};
    std::vector<PassBinding> srv;
    std::vector<PassBinding> uav;
};

struct AttachmentRec {
    std::string name;
    std::string file;
    std::string pass;
    std::string resource;
    std::string criterion;
    std::string format;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bytesPerPixel = 0;
    std::string sha256;
    std::string tier = "A1";
};

struct InputRec {
    std::string name;
    std::string format;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bytesPerPixel = 0;
    std::string sha256;
};

struct DeviceFacts {
    std::string name;
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    uint32_t deviceType = 0;
    uint32_t apiVersion = 0;
    uint32_t driverVersion = 0;
    uint32_t vendorIndex = 0;
};

struct PermutationFacts {
    bool hdr = false;
    bool lowResMotionVectors = false;
    bool jitterCancellation = false;
    bool depthInverted = false;
    bool depthInfinite = false;
    bool sharpen = false;
    bool useLut = false;
    bool fp16 = false;
    bool wave64 = false;
    bool canForceWave64 = false;
    uint32_t rawContextFlags = 0;
    uint32_t maxShaderModel = 0;
    uint32_t waveLaneMin = 0;
    uint32_t waveLaneMax = 0;
};

struct Manifest {
    DeviceFacts device;
    PermutationFacts permutation;
    std::string capsOverride = "auto";  ///< 采表所用 dev-only 能力覆盖模式（auto = 真实设备）
    std::string scenario;
    std::string policy;
    std::string tier;
    bool nonBitExact = false;
    uint32_t frame = 0;
    float frameIndex = 0.0f;
    uint32_t resourceFrameIndex = 0;
    bool reset = true;
    bool resetAccumulation = true;
    uint32_t renderW = 0;
    uint32_t renderH = 0;
    uint32_t upscaleW = 0;
    uint32_t upscaleH = 0;
    bool enableSharpening = true;
    std::vector<BitField> dispatchBits;
    std::vector<BitField> constantsBits;
    std::vector<BitField> spdBits;
    std::vector<BitField> rcasBits;
    std::vector<ResourceRec> resources;
    std::vector<ActionRec> actions;
    std::vector<PassRec> passes;
    std::vector<BindingRec> bindings;
    bool isOddFrame = false;
    std::vector<InputRec> inputs;
    std::vector<AttachmentRec> attachments;

    std::string toJson() const
    {
        std::ostringstream o;
        o << "{\n";
        o << "  \"schema\": \"fsr-oracle-v1\",\n";
        o << "  \"capsOverride\": " << jsonStr(capsOverride) << ",\n";
        o << "  \"device\": {\"name\": " << jsonStr(device.name)
          << ", \"vendorId\": " << device.vendorId << ", \"deviceId\": " << device.deviceId
          << ", \"deviceType\": " << device.deviceType << ", \"apiVersion\": " << device.apiVersion
          << ", \"driverVersion\": " << device.driverVersion
          << ", \"vendorIndex\": " << device.vendorIndex << "},\n";
        o << "  \"permutation\": {\"hdr\": " << jsBool(permutation.hdr)
          << ", \"lowResMotionVectors\": " << jsBool(permutation.lowResMotionVectors)
          << ", \"jitterCancellation\": " << jsBool(permutation.jitterCancellation)
          << ", \"depthInverted\": " << jsBool(permutation.depthInverted)
          << ", \"depthInfinite\": " << jsBool(permutation.depthInfinite)
          << ", \"sharpen\": " << jsBool(permutation.sharpen)
          << ", \"useLut\": " << jsBool(permutation.useLut)
          << ", \"fp16\": " << jsBool(permutation.fp16)
          << ", \"wave64\": " << jsBool(permutation.wave64)
          << ", \"canForceWave64\": " << jsBool(permutation.canForceWave64)
          << ", \"rawContextFlags\": " << permutation.rawContextFlags
          << ", \"maxShaderModel\": " << permutation.maxShaderModel
          << ", \"waveLaneMin\": " << permutation.waveLaneMin
          << ", \"waveLaneMax\": " << permutation.waveLaneMax << "},\n";
        o << "  \"scenario\": " << jsonStr(scenario) << ",\n";
        o << "  \"policy\": " << jsonStr(policy) << ",\n";
        o << "  \"tier\": " << jsonStr(tier) << ",\n";
        o << "  \"sectionTiers\": {\"resources\": \"A0\", \"actions\": \"A0\", "
             "\"passes\": \"A0\", \"pingPong\": \"A0\", \"constantsBits\": \"A0\", "
             "\"spdBits\": \"A0\", \"rcasBits\": \"A0\", \"dispatchBits\": \"A0\", "
             "\"inputs\": \"A0\", \"frame-phase\": \"A0\"},\n";
        o << "  \"nonBitExact\": " << jsBool(nonBitExact) << ",\n";
        o << "  \"frame\": " << frame << ",\n";
        o << "  \"frameIndex\": " << numFmt(frameIndex)
          << ", \"frameIndexBits\": " << jsonStr(floatBitsHex(frameIndex)) << ",\n";
        o << "  \"resourceFrameIndex\": " << resourceFrameIndex << ",\n";
        o << "  \"reset\": " << jsBool(reset)
          << ", \"resetAccumulation\": " << jsBool(resetAccumulation)
          << ", \"enableSharpening\": " << jsBool(enableSharpening) << ",\n";
        o << "  \"renderSize\": [" << renderW << ", " << renderH << "],\n";
        o << "  \"upscaleSize\": [" << upscaleW << ", " << upscaleH << "],\n";
        writeBits(o, "dispatchBits", dispatchBits);
        writeBits(o, "constantsBits", constantsBits);
        writeBits(o, "spdBits", spdBits);
        writeBits(o, "rcasBits", rcasBits);
        writeResources(o);
        writeActions(o);
        writePasses(o);
        writeBindings(o);
        writeInputs(o);
        writeAttachments(o);
        o << "}\n";
        return o.str();
    }

private:
    static const char* jsBool(bool b) { return b ? "true" : "false"; }

    static void writeBits(std::ostringstream& o, const char* key, const std::vector<BitField>& v)
    {
        o << "  \"" << key << "\": {";
        for (size_t i = 0; i < v.size(); ++i)
            o << (i ? ", " : "") << jsonStr(v[i].name) << ": " << jsonStr(hex32(v[i].bits));
        o << "},\n";
    }

    void writeResources(std::ostringstream& o) const
    {
        o << "  \"resources\": [\n";
        for (size_t i = 0; i < resources.size(); ++i) {
            const auto& r = resources[i];
            const bool aliasable = (r.flags & 1u) != 0;  // FFX_RESOURCE_FLAGS_ALIASABLE
            const bool history = r.name.find("Accumulation") != std::string::npos
                || r.name.find("Luma") != std::string::npos
                || r.name.find("InternalUpscaled") != std::string::npos;
            o << "    {\"name\": " << jsonStr(r.name) << ", \"identifierId\": " << r.identifierId
              << ", \"identifier\": " << jsonStr(r.identifier)
              << ", \"ffxFormat\": " << r.ffxFormat << ", \"format\": " << jsonStr(r.format)
              << ", \"width\": " << r.width
              << ", \"height\": " << r.height << ", \"depth\": " << r.depth
              << ", \"mipCount\": " << r.mipCount << ", \"usage\": " << r.usage
              << ", \"flags\": " << r.flags << ", \"aliasable\": " << jsBool(aliasable)
              << ", \"history\": " << jsBool(history)
              << ", \"oneByOne\": " << jsBool(r.width == 1 && r.height == 1)
              << ", \"shared\": " << jsBool(r.isShared)
              << ", \"criterion\": \"descriptor\", \"tier\": \"A0\"}"
              << (i + 1 == resources.size() ? "" : ",") << "\n";
        }
        o << "  ],\n";
    }

    void writeActions(std::ostringstream& o) const
    {
        o << "  \"actions\": [\n";
        for (size_t i = 0; i < actions.size(); ++i) {
            const auto& a = actions[i];
            o << "    {\"class\": " << a.actionClass << ", \"className\": " << jsonStr(a.className)
              << ", \"resourceId\": " << a.resourceId
              << ", \"resource\": " << jsonStr(a.resourceName)
              << ", \"discarded\": " << jsBool(a.discarded) << ", \"tier\": " << jsonStr(a.tier)
              << ", \"clearValue\": [" << numFmt(a.clear[0]) << ", " << numFmt(a.clear[1]) << ", "
              << numFmt(a.clear[2]) << ", " << numFmt(a.clear[3]) << "]"
              << ", \"clearValueBits\": [" << jsonStr(floatBitsHex(a.clear[0])) << ", "
              << jsonStr(floatBitsHex(a.clear[1])) << ", " << jsonStr(floatBitsHex(a.clear[2]))
              << ", " << jsonStr(floatBitsHex(a.clear[3])) << "]}"
              << (i + 1 == actions.size() ? "" : ",") << "\n";
        }
        o << "  ],\n";
    }

    void writePasses(std::ostringstream& o) const
    {
        o << "  \"passes\": [\n";
        for (size_t i = 0; i < passes.size(); ++i) {
            const auto& p = passes[i];
            o << "    {\"ordinal\": " << p.ordinal << ", \"label\": " << jsonStr(p.label)
              << ", \"passEnum\": " << p.passEnum << ", \"dispatch\": [" << p.dims[0] << ", "
              << p.dims[1] << ", " << p.dims[2] << "], \"srv\": [";
            for (size_t j = 0; j < p.srv.size(); ++j)
                o << (j ? ", " : "") << "{\"slot\": " << p.srv[j].slot
                  << ", \"resourceId\": " << p.srv[j].resourceId << ", \"resource\": "
                  << jsonStr(p.srv[j].resourceName) << "}";
            o << "], \"uav\": [";
            for (size_t j = 0; j < p.uav.size(); ++j)
                o << (j ? ", " : "") << "{\"slot\": " << p.uav[j].slot
                  << ", \"resourceId\": " << p.uav[j].resourceId << ", \"resource\": "
                  << jsonStr(p.uav[j].resourceName) << "}";
            o << "], \"criterion\": \"dispatch\", \"tier\": \"A0\"}"
              << (i + 1 == passes.size() ? "" : ",") << "\n";
        }
        o << "  ],\n";
    }

    void writeBindings(std::ostringstream& o) const
    {
        o << "  \"pingPong\": {\"isOddFrame\": " << jsBool(isOddFrame)
          << ", \"resourceFrameIndex\": " << resourceFrameIndex << ", \"slots\": {";
        for (size_t i = 0; i < bindings.size(); ++i) {
            const auto& b = bindings[i];
            o << (i ? ", " : "") << jsonStr(b.slot) << ": {\"srvId\": " << b.srvId
              << ", \"uavId\": " << b.uavId << "}";
        }
        o << "}},\n";
    }

    void writeInputs(std::ostringstream& o) const
    {
        o << "  \"inputs\": [\n";
        for (size_t i = 0; i < inputs.size(); ++i) {
            const auto& in = inputs[i];
            o << "    {\"name\": " << jsonStr(in.name) << ", \"format\": " << jsonStr(in.format)
              << ", \"width\": " << in.width << ", \"height\": " << in.height
              << ", \"bytesPerPixel\": " << in.bytesPerPixel
              << ", \"sha256\": " << jsonStr(in.sha256) << "}"
              << (i + 1 == inputs.size() ? "" : ",") << "\n";
        }
        o << "  ],\n";
    }

    void writeAttachments(std::ostringstream& o) const
    {
        o << "  \"attachments\": [\n";
        for (size_t i = 0; i < attachments.size(); ++i) {
            const auto& a = attachments[i];
            o << "    {\"name\": " << jsonStr(a.name) << ", \"file\": " << jsonStr(a.file)
              << ", \"pass\": " << jsonStr(a.pass) << ", \"resource\": " << jsonStr(a.resource)
              << ", \"criterion\": " << jsonStr(a.criterion)
              << ", \"format\": " << jsonStr(a.format) << ", \"width\": " << a.width
              << ", \"height\": " << a.height << ", \"bytesPerPixel\": " << a.bytesPerPixel
              << ", \"sha256\": " << jsonStr(a.sha256) << ", \"tier\": " << jsonStr(a.tier)
              << ", \"budget\": null}" << (i + 1 == attachments.size() ? "" : ",") << "\n";
        }
        o << "  ]\n";
    }
};

}  // namespace fsroracle
