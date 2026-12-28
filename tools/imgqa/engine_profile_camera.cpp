// 场景档机位写入与生效场景档解析（从 engine_profile.cpp 拆出：加完 HDR/场景档兼容后 514
// 代码行 > 500 行护栏）。语义仍属「配置语义」层：只认识 scene.lua / playground.lua /
// scenes/<name>.lua 的结构，不 fork、不碰 RPC。

#include "engine_profile_camera.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <regex>
#include <sstream>
#include <stdexcept>

#include "engine_lua_edit.h"
#include "imgqa_io.h"  // 文件读写唯一口径层（readTextFile / writeTextFile）

namespace Knodax::imgqa {
namespace {

/// 读一份可选文件（缺文件 = false；真读失败以外的存在性判断只用于交付配置的可选清单）。
bool readOptionalText(const std::string& path, std::string& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    out.assign(std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{});
    return true;
}

/// 引号内的一个字符（含转义对）追加到 out；返回下一个下标，闭合时清 quote。
size_t appendQuotedChar(const std::string& src, size_t i, char& quote, std::string& out)
{
    const char c = src[i];
    out += c;
    if (c == '\\' && i + 1 < src.size()) {
        out += src[i + 1];
        return i + 2;
    }
    if (c == quote)
        quote = 0;
    return i + 1;
}

/// 跳过 `--` 行注释（保留换行以便跨行结构仍可匹配）。
size_t skipLineComment(const std::string& src, size_t i, std::string& out)
{
    while (i < src.size() && src[i] != '\n')
        ++i;
    if (i < src.size())
        out += '\n';
    return i + 1;
}

/// 去掉 Lua 行注释（尊重引号与反斜杠转义），只留换行以便跨行结构仍可正则匹配。
std::string stripLuaComments(const std::string& src)
{
    std::string out;
    out.reserve(src.size());
    char quote = 0;
    size_t i = 0;
    while (i < src.size()) {
        const char c = src[i];
        if (quote != 0) {
            i = appendQuotedChar(src, i, quote, out);
        } else if (c == '"' || c == '\'') {
            quote = c;
            out += c;
            ++i;
        } else if (c == '-' && i + 1 < src.size() && src[i + 1] == '-') {
            i = skipLineComment(src, i, out);
        } else {
            out += c;
            ++i;
        }
    }
    return out;
}

std::string escapeRegex(const std::string& s)
{
    static const std::regex special(R"([.^$|()*+?{}\[\]\\])");
    return std::regex_replace(s, special, "\\$&");
}

std::string unquote(std::string text)
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    text.erase(0, first);
    if (text.size() >= 2 && (text.front() == '"' || text.front() == '\'')
        && text.back() == text.front())
        return text.substr(1, text.size() - 2);
    return text;
}

/// 档名校验（空名 / 路径分隔符 / 自带 .lua 后缀都会读到另一个文件）。
void requireSceneProfileName(const std::string& name, const std::string& where)
{
    if (name.empty() || name.find('/') != std::string::npos
        || name.find('\\') != std::string::npos || name.ends_with(".lua"))
        throw std::runtime_error(where + " 的 `scene_profile` = \"" + name
            + "\" 不是合法档名（引擎拼的是 scenes/<name>.lua："
              "空名 / 路径分隔符 / 自带 .lua 后缀都会读错文件）");
}

/// subsystems.lua 是否声明了 `shader_playground`（忽略注释后的 `name = "..."` 条目）。
bool declaresShaderPlayground(const std::string& subsystemsLua)
{
    const std::string clean = stripLuaComments(subsystemsLua);
    static const std::regex re(R"rx(\bname\s*=\s*"shader_playground")rx");
    std::istringstream in(clean);
    for (std::string line; std::getline(in, line);)
        if (std::regex_search(line, re))
            return true;
    return false;
}

/// 取 `profiles = { ... }` 里选中 profile 的 `scene_profile`（文本层；引擎侧有严格解析，
/// 这里按同一键名/档名规则抽同名键，报错时点名 playground.lua 与 profile 名）。
std::string playgroundSceneProfile(const std::string& playgroundLua)
{
    const std::string selected = unquote(topLevelValueOf(playgroundLua, "profile",
        "playground.lua"));
    if (selected.empty())
        throw std::runtime_error("playground.lua 的 `profile` 必须是非空字符串");
    const std::string profiles = stripLuaComments(
        topLevelValueOf(playgroundLua, "profiles", "playground.lua"));
    const std::regex entry(R"rx((?:^|[\n,{])[ \t]*)rx" + escapeRegex(selected)
        + R"rx([ \t]*=[ \t]*\{)rx");
    std::smatch m;
    if (!std::regex_search(profiles, m, entry))
        throw std::runtime_error("playground.lua 的 profiles 里找不到 profile \"" + selected
            + "\"（profile 拼错或该档没定义）");
    const size_t open = static_cast<size_t>(m.position(0) + m.length(0)) - 1;
    size_t depth = 0;
    size_t close = std::string::npos;
    for (size_t i = open; i < profiles.size(); ++i) {
        if (profiles[i] == '{')
            ++depth;
        else if (profiles[i] == '}' && --depth == 0) {
            close = i;
            break;
        }
    }
    if (close == std::string::npos)
        throw std::runtime_error("playground.lua 的 profiles." + selected + " 表没有收尾");
    const std::string body = profiles.substr(open + 1, close - open - 1);
    static const std::regex spRe(R"rx(\bscene_profile\s*=\s*"([^"]*)")rx");
    std::smatch sp;
    if (!std::regex_search(body, sp, spRe))
        throw std::runtime_error("playground.lua 的 profiles." + selected
            + " 缺 `scene_profile`（子表必填）");
    const std::string name = sp[1].str();
    requireSceneProfileName(name, "playground.lua profiles." + selected);
    return name;
}

}  // namespace

std::string deliverySceneProfileName(const std::string& sceneLua)
{
    const std::string clean = stripLuaComments(sceneLua);
    std::istringstream in(clean);
    std::string line;
    static const std::regex re(R"rx(\bscene_profile\s*=\s*"([^"]+)")rx");
    while (std::getline(in, line)) {
        std::smatch m;
        if (!std::regex_search(line, m, re))
            continue;
        const std::string name = m[1].str();
        requireSceneProfileName(name, "scene.lua");
        return name;
    }
    return {};
}

std::string deliveryEffectiveSceneProfileName(const std::string& configDir)
{
    std::string subsystems;
    if (readOptionalText(configDir + "/subsystems.lua", subsystems)
        && declaresShaderPlayground(subsystems)) {
        std::string playground;
        if (!readOptionalText(configDir + "/playground.lua", playground))
            throw std::runtime_error("交付配置声明了 shader_playground，但读不到 playground.lua: "
                + configDir + "/playground.lua");
        return playgroundSceneProfile(playground);
    }
    return deliverySceneProfileName(readTextFile(configDir + "/scene.lua"));
}

void writeCameraIntoSceneProfile(const std::string& outDir, const std::string& pos,
    const std::string& target)
{
    const std::string profile = deliveryEffectiveSceneProfileName(outDir);
    if (profile.empty())
        throw std::runtime_error("camera.lua 没有未注释的 position，且生效配置没有 "
            "scene_profile（scene.lua 与 playground.lua 都没有）⟹ 不知道机位该写哪");
    const std::string profilePath = outDir + "/scenes/" + profile + ".lua";
    std::string sceneProfile = readTextFile(profilePath);
    subLuaLine(sceneProfile, "position", pos, profilePath);
    subLuaLine(sceneProfile, "target", target, profilePath);
    writeTextFile(profilePath, sceneProfile);
}

}  // namespace Knodax::imgqa
