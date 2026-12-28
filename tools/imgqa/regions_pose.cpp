//
// regions_pose.cpp —— `regions_pose.h` 的实现。口径（三条承重）在头注，本文件只有读法与文案。
//
#include "regions_pose.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

#include "cli.h"  // UsageError（预设名找不到 = 用法错 rc=2，不是运行时失败 rc=3）
#include "temporal_residual.h"  // kBistroCams / bistroCamNames（机位预设的唯一来源）

namespace fs = std::filesystem;
namespace Knodax::imgqa {
namespace {

using nlohmann::json;

/// 读一份 JSON 文件（manifest）。读不到 / 不是对象 = 抛，文案点名文件本身。
json readJsonFile(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到 manifest: " + path);
    const json j = json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        throw std::runtime_error("manifest 不是一份 JSON 对象: " + path);
    return j;
}

/// 三元素向量。缺字段 / 长度不对 / 非数 = 抛并点名键（"读不懂就回落"在这里是禁区）。
std::array<double, 3> readVec3(const json& obj, const char* key, const std::string& file)
{
    if (!obj.contains(key) || !obj.at(key).is_array() || obj.at(key).size() != 3)
        throw std::runtime_error("manifest 的 `" + std::string(key)
            + "` 不是三元素数组 —— 位姿不可信，拒绝猜: " + file);
    std::array<double, 3> out{};
    for (int i = 0; i < 3; ++i) {
        const json& v = obj.at(key).at(static_cast<size_t>(i));
        if (!v.is_number())
            throw std::runtime_error("manifest 的 `" + std::string(key) + "` 第 "
                + std::to_string(i + 1) + " 个不是数: " + file);
        out[i] = v.get<double>();
    }
    return out;
}

double maxAbsDiff(const std::array<double, 3>& a, const std::array<double, 3>& b)
{
    return std::max({ std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2]) });
}

/// `frame<N>` 形态的目录名（`all_frame64` 这种带前缀的不算：`frame` 必须在行首）。
bool looksLikeFrameDir(const std::string& name)
{
    if (name.rfind("frame", 0) != 0 || name.size() == 5)
        return false;
    for (size_t i = 5; i < name.size(); ++i)
        if (!std::isdigit(static_cast<unsigned char>(name[i])))
            return false;
    return true;
}

/**
 * manifest 所在目录 → 产物名里的 `<tag>`。规则 = **manifest 自己住的那个目录名**，只有当它是
 * `frame<N>` 这种「帧号目录」（不是机位名）时才上跳一级。两种臂目录形制都覆盖：
 * `…/poses/A/manifest.json` → `A` ｜ `…/A/wet/frame64/manifest.json` → `wet`。
 * 旧实现写死「上跳两级」，在前一种形制下取到的是 `poses`（一个不是机位的名字）——不报错，
 * 只是所有产物都叫 `poses_*`，跨机位对账时才发现两份产物同名。
 */
std::string tagFromManifestDir(const std::string& manifestFile)
{
    fs::path dir = fs::path(manifestFile).parent_path();
    std::string name = dir.filename().string();
    if (looksLikeFrameDir(name)) {
        dir = dir.parent_path();
        name = dir.filename().string();
    }
    return name.empty() ? std::string("pose") : name;
}

/// 机位预设名 → 表里那一枚（找不到 = nullptr，由调用侧抛并点名可选名单）。
const BistroCam* findCam(const std::string& name)
{
    for (const auto& c : kBistroCams)
        if (name == c.name)
            return &c;
    return nullptr;
}

}  // namespace

RegionPose regionPoseFromManifest(const std::string& arg)
{
    std::string file = arg;
    if (fs::is_directory(arg))
        file = (fs::path(arg) / "manifest.json").string();
    const json j = readJsonFile(file);
    if (!j.contains("camera") || !j.at("camera").is_object())
        throw std::runtime_error("manifest 里没有 `camera` 块，无法按同一位姿重采集 —— "
                                 "请改用 `--camera <预设名>`，或换一份带 camera 的 manifest: "
                                 + file);
    RegionPose p;
    p.position = readVec3(j.at("camera"), "position", file);
    p.target = readVec3(j.at("camera"), "target", file);
    if (!j.at("camera").contains("fovDegrees") || !j.at("camera").at("fovDegrees").is_number())
        throw std::runtime_error("manifest 的 `camera.fovDegrees` 缺失或非数 —— 视野不同 = 取景"
                                 "不同 = 区域清单不可比: " + file);
    p.fovDegrees = j.at("camera").at("fovDegrees").get<double>();
    if (j.contains("frame") && j.at("frame").is_number_integer())
        p.frame = j.at("frame").get<int64_t>();
    p.source = file;
    p.tagHint = tagFromManifestDir(file);
    return p;
}

RegionPose regionPoseFromPreset(const std::string& name, int64_t frame)
{
    const BistroCam* c = findCam(name);
    if (c == nullptr)
        throw UsageError("机位预设不存在: " + name + "（可选 " + bistroCamNames() + "）");
    RegionPose p;
    p.position = c->position;
    p.target = c->target;
    p.fovDegrees = c->fov;
    p.source = std::string("kBistroCams:") + c->name;
    p.tagHint = c->name;
    p.frame = frame;
    return p;
}

void requireEchoedPose(const EngineCamPos& echo, const RegionPose& pose, const char* who)
{
    const double dp = maxAbsDiff(echo.position, pose.position);
    const double dt = maxAbsDiff(echo.target, pose.target);
    if (dp > kPoseEchoTolM || dt > kPoseEchoTolM)
        throw std::runtime_error(std::string(who) + "：引擎回显的机位与请求差 dp="
            + std::to_string(dp) + " dt=" + std::to_string(dt) + " m（容差 "
            + std::to_string(kPoseEchoTolM)
            + "）：机位没落上去，产物与 manifest 的取景不是同一幅");
}

}  // namespace Knodax::imgqa
