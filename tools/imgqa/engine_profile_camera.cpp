// 场景档机位写入（从 engine_profile.cpp 拆出：加完 HDR/场景档兼容后 514 代码行 > 500 行护栏）。
// 语义仍属「配置语义」层：只认识 scene.lua/scenes/<name>.lua 的结构，不 fork、不碰 RPC。

#include "engine_profile_camera.h"

#include <fstream>
#include <regex>
#include <sstream>
#include <stdexcept>

#include "engine_lua_edit.h"

namespace RGL::imgqa {
namespace {

std::string readText(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到文件: " + path);
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

void writeText(const std::string& path, const std::string& text)
{
    std::ofstream out(path, std::ios::binary);
    if (!out)
        throw std::runtime_error("写不进文件: " + path);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

/// 从 `scene.lua` 文本抽 `scene_profile = "<name>"` 的值（未注释行）。
std::string deliverySceneProfileName(const std::string& sceneLua)
{
    std::istringstream in(sceneLua);
    std::string line;
    static const std::regex re(R"rx(\bscene_profile\s*=\s*"([^"]+)")rx");
    while (std::getline(in, line)) {
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line.compare(first, 2, "--") == 0)
            continue;
        std::smatch m;
        if (std::regex_search(line, m, re))
            return m[1].str();
    }
    return {};
}

}  // namespace

void writeCameraIntoSceneProfile(const std::string& outDir, const std::string& pos,
    const std::string& target)
{
    const std::string scenePath = outDir + "/scene.lua";
    const std::string profile = deliverySceneProfileName(readText(scenePath));
    if (profile.empty())
        throw std::runtime_error("camera.lua 没有未注释的 position，且 scene.lua 没有 "
            "scene_profile ⟹ 不知道机位该写哪");
    const std::string profilePath = outDir + "/scenes/" + profile + ".lua";
    std::string sceneProfile = readText(profilePath);
    subLuaLine(sceneProfile, "position", pos, profilePath);
    subLuaLine(sceneProfile, "target", target, profilePath);
    writeText(profilePath, sceneProfile);
}

}  // namespace RGL::imgqa