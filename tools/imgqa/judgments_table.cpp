// 判据契约表 —— **数据在 `tools/imgqa/data/judgments.lua`，本文件只是装载器**。
//
// ## 为什么判据表不再住 C++
//
// 这批条目的本质是**数据**：一个名字、一个族、一段容差理由、一串 bug/变异出处。它此前住在
// 26 个 `judgments_table*.cpp` 里（表体 3652 非空行），为了同时满足「单文件 < 500 代码行」与
// 「单函数 < 120 代码行」两条工具侧护栏，被拆成按仪器切的多个 TU。后果有三条：
//   · 改一段判据理由 = 重编一个 2.5 秒的 TU；全量 imgqa 构建为这批纯文本付 ~61 秒 CPU
//     （本机 2026-11-12 实测，26 个 `.o` 的 `end−start` 之和）；
//   · 拆文件把「这条判据的出处指针」与实现搬散了，`tools/checks` 的 §1.8 专门为此加了一条
//     对账（`judgments_pointer_checks`）；
//   · 新增一条判据要先想「塞哪个 TU、会不会撞行数」，而不是「它属于哪台仪器」。
//
// 数据档化之后：**改判据零重编**，顺序 = 数组顺序（`imgqa check` 的打印序），出处指针仍由
// §1.8 对账（扫描面已扩到 `tools/imgqa/data/judgments.lua`）。
//
// ## 为什么用 lua_cpp 而不是自己再写一个 Lua 表解析器
//
// 这个仓已经有过一次教训：`rtgi_lua_subset.cpp` 手写了一套「lua 表字面量子集」，只为读三份
// 纯数据配置；它读不懂长注释、函数调用、`[==[`，出现就抛。判据表如果也走那条路，就是**第二
// 份 Lua 方言**。本文件直接 import `lua_config`（它背后是 luacpp 的 `lua.embed`，配置层的唯一
// VM 入口）——一份解析器、一份 0-based 下标口径、一份错误消息形态。
//
// ## 数据档 schema（装载器当场校验，坏档 = 点名到「第 N 条 + 哪个键」）
//
// ```lua
// return {
//   { name = "visibility", family = "foundation",
//     why = "无容差：...", guards = { "qa_scenes.py：..." } },
//   ...
// }
// ```
// - 根 = **非空数组**（顺序 == `imgqa check` 打印序；不要写命名字段包一层）。
// - `name`：非空字符串，全局唯一（重复 = 装载期抛；`verdictFor` 的查表按名字）。
// - `family`：`foundation` / `temporal_static` / `temporal_motion` / `attachment`。
// - `why`：非空字符串（>20 字符的**内容**判据仍由 `imgqa selftest` 管——那是判据不是 schema）。
// - `guards`：字符串数组（至少一条仍由 `imgqa selftest` 管）。
// - 未知键 = 抛（拼错 `gurds` 不许静默变成空 guards）。
//
// `registeredJudgments()` 仍是**唯一入口**：调用点（`verdictFor` / `check` / selftest）一行不改。
#include "imgqa.h"

#include <cstddef>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

import lua_config;
import lua_roles_generated;

namespace Knodax::imgqa {

namespace {

/// 数据档路径（相对工程根；`KDX_ROOT` 可覆盖 `projectRoot()`，与其余数据档同一条惯例）。
constexpr std::string_view kJudgmentDataRelative = "tools/imgqa/data/judgments.lua";

std::string readWholeFile(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("判据数据档打不开: " + path);
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

[[noreturn]] void badEntry(std::size_t index, const std::string& what)
{
    throw std::runtime_error("判据数据档: 第 " + std::to_string(index) + " 条: " + what);
}

/// `entry[key]` 且要求在场（缺键 / 显式 nil 都是 nil 句柄，不可分——这正是 schema 要禁止的）。
LuaValue need(const LuaTable& table, std::string_view key, std::size_t index)
{
    LuaValue v = table[key];
    if (!v.valid())
        badEntry(index, "缺键 " + std::string(key));
    return v;
}

std::string needString(const LuaTable& table, std::string_view key, std::size_t index)
{
    const LuaValue v = need(table, key, index);
    const auto s = v.asString();
    if (!s)
        badEntry(index, "键 " + std::string(key) + " 不是字符串");
    return *s;
}

JudgmentFamily parseFamily(const std::string& s, std::size_t index)
{
    if (s == "foundation")
        return JudgmentFamily::Foundation;
    if (s == "temporal_static")
        return JudgmentFamily::TemporalStatic;
    if (s == "temporal_motion")
        return JudgmentFamily::TemporalMotion;
    if (s == "attachment")
        return JudgmentFamily::Attachment;
    badEntry(index, "family = \"" + s
            + "\" 非法（合法 = foundation / temporal_static / temporal_motion / attachment）");
}

/// 未知键 = 抛。`entries()` 会把整数键也带出来；本档的条目只许字符串键。
void rejectUnknownKeys(const LuaTable& entry, std::size_t index)
{
    for (const auto& [key, value] : entry.entries()) {
        (void)value;
        const auto name = key.asString();
        if (!name)
            badEntry(index, "条目里有非字符串键（schema 只认 name/family/why/guards）");
        if (*name == "name" || *name == "family" || *name == "why" || *name == "guards")
            continue;
        badEntry(index, "未知键 \"" + *name + "\"（合法 = name/family/why/guards）");
    }
}

std::vector<std::string> readGuards(const LuaTable& entry, std::size_t index)
{
    const LuaTable guards = entry.getTable("guards");
    if (!guards.valid())
        badEntry(index, "键 guards 不是表");
    std::vector<std::string> out;
    out.reserve(guards.size());
    for (std::size_t i = 0; i < guards.size(); ++i) {
        const auto s = guards[static_cast<int>(i)].asString();
        if (!s)
            badEntry(index, "guards[" + std::to_string(i) + "] 不是字符串");
        out.push_back(*s);
    }
    return out;
}

std::vector<JudgmentInfo> loadJudgments(const std::string& path)
{
    const std::string source = readWholeFile(path);
    auto rootResult = parseLuaConfig(source, path, kLuaRoleTableQa);
    if (!rootResult)
        throw std::runtime_error("判据数据档解析失败（" + path + "）: " + rootResult.error());

    const LuaTable root = *rootResult;
    if (root.size() == 0)
        throw std::runtime_error("判据数据档根必须是非空数组（每条一个 { name=..., ... }）");

    std::vector<JudgmentInfo> out;
    out.reserve(root.size());
    std::set<std::string> seen;
    for (std::size_t i = 0; i < root.size(); ++i) {
        const LuaTable entry = root.getTable(static_cast<int>(i));
        if (!entry.valid())
            badEntry(i, "元素不是表");
        rejectUnknownKeys(entry, i);

        JudgmentInfo info;
        info.name = needString(entry, "name", i);
        if (info.name.empty())
            badEntry(i, "name 为空");
        if (!seen.insert(info.name).second)
            badEntry(i, "判据名 \"" + info.name + "\" 重复（verdictFor 按名字查表，重复 = 静默取第一条）");
        info.family = parseFamily(needString(entry, "family", i), i);
        info.whyTol = needString(entry, "why", i);
        if (info.whyTol.empty())
            badEntry(i, "why 为空（容差理由是判据契约的一部分）");
        info.guards = readGuards(entry, i);
        out.push_back(std::move(info));
    }
    return out;
}

}  // namespace

const std::vector<JudgmentInfo>& registeredJudgments()
{
    static const std::vector<JudgmentInfo> kAll = [] {
        return loadJudgments(projectRoot() + "/" + std::string(kJudgmentDataRelative));
    }();
    return kAll;
}

const char* judgmentFamilyTitle(JudgmentFamily family)
{
    switch (family) {
        case JudgmentFamily::Foundation:
            return "地基（可见集 / 闭式解 / 确定性 / 影响域 / 影场不变量）";
        case JudgmentFamily::TemporalStatic:
            return "静止机位 + jitter 的时域机制";
        case JudgmentFamily::TemporalMotion:
            return "运动 / 残余 / 鬼影尾长 / feedback";
        case JudgmentFamily::Attachment:
            return "附件消费域（IZB / AO）";
    }
    return "?";
}

const char* judgmentFamilyCondition(JudgmentFamily family)
{
    switch (family) {
        case JudgmentFamily::Foundation:
            // 与机位是否运动无关——这一族是其余两族的求值域与算子来源。
            return "与机位运动无关：区域 = objectID 反解出的可见集，预测 = 闭式解，比较算子 = "
                   "逐位相同或集合相等（无容差的那几条正是本工具的牙）。";
        case JudgmentFamily::TemporalStatic:
            // 成立条件写死在这里：S 组之所以能拿比值对拍闭式，全靠平均视点恒定。
            return "成立条件 = **平均视点恒定**，唯一变化是 jitter 的采样相位。此时消融组与默认组"
                   "输入统计完全相同，比值才是时域累积本身的增益（可拿一阶 IIR / sqrt(N) 闭式对拍）。"
                   "视点一旦真的移动，这个前提就没了 ⟹ 比值口径换到下一族，别跨族比数。";
        case JudgmentFamily::TemporalMotion:
            return "视点或场景**真的在动**（相机帧驱动 yaw / spin），或长窗档（α=0.01）把运动项摊进"
                   "≈100 帧窗。"
                   "运动项是正确影像、TAA 压不掉 ⟹ 本族不用「静止两组比值」那套口径，改用相位折叠、"
                   "闭式 ρ*、尾长与事件计数；同一台机器上两族的数不可互换解释。";
        case JudgmentFamily::Attachment:
            return "判的是「这张附件被谁消费、消费域对不对」（IZB 消费域、AO 场与交付颗粒），"
                   "与 TAA 的时域比值口径无关。";
    }
    return "?";
}

}  // namespace Knodax::imgqa
