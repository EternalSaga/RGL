// imgqa_lua_data.cpp —— 数据档读取的实现（接口与边界 → imgqa_lua_data.h）。
//
// 解析器 = `lua_config`（背后是 luacpp 的 `lua.embed`，配置层唯一 VM 入口）。本文件只做一件事：
// 把 `LuaTable` 的**命名字段 + 位置项**复制成 imgqa 的 `LuaValue` 树。为什么还要这层复制：
//   · `LuaTable` 是宿主句柄，活过一次 `State` 才安全；`LuaValue` 树是纯值，生命周期简单；
//   · 消费方的 `find()` / `items` 顺序契约保持不变，改动面只在解析器。
//
// 🔴 不因为 parser 变强而放宽数据面：函数 / userdata / 线程 / nil 根 / 数组洞仍然抛。
// 「读不懂就回落缺省」是这类数据档最贵的失效，边界要留在消费方与这里两处。
#include "imgqa_lua_data.h"

#include <cstddef>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>

import lua_config;

namespace RGL::imgqa {
namespace {

/// 嵌套深度帽：数据档是手写配置，正常深度 < 10；这里挡的是畸形/恶意输入把宿主栈打穿。
constexpr int kMaxDepth = 64;

[[noreturn]] void badData(const std::string& file, const std::string& msg)
{
    throw std::runtime_error(file + ": 数据档不允许 " + msg);
}

LuaValue convertValue(const RGL::LuaValue& v, const std::string& file, int depth);

LuaValue convertTable(const RGL::LuaTable& table, const std::string& file, int depth)
{
    if (depth > kMaxDepth)
        badData(file, "超过 " + std::to_string(kMaxDepth) + " 层嵌套");

    LuaValue out;
    out.kind = LuaValue::Kind::Table;
    // 位置项：`#t` 的 0-based 面；顺序承重（entities 声明序 = objectSlot 序）。
    out.items.reserve(table.size());
    for (std::size_t i = 0; i < table.size(); ++i) {
        const RGL::LuaValue item = table[static_cast<int>(i)];
        out.items.push_back(convertValue(item, file, depth + 1));
    }
    // 命名字段：`entries()` 会同时带出整数键；整数键已由上面的 array 面覆盖，重复即跳。
    for (const auto& [key, value] : table.entries()) {
        if (const auto index = key.asInt()) {
            if (*index >= 0 && static_cast<std::size_t>(*index) < table.size())
                continue;
            badData(file, "非连续数组下标（位置项必须从 0 连续铺满）");
        }
        const auto name = key.asString();
        if (!name)
            badData(file, "非字符串 / 非整数的表键");
        out.names.push_back(*name);
        out.vals.push_back(convertValue(value, file, depth + 1));
    }
    return out;
}

LuaValue convertValue(const RGL::LuaValue& v, const std::string& file, int depth)
{
    if (depth > kMaxDepth)
        badData(file, "超过 " + std::to_string(kMaxDepth) + " 层嵌套");

    LuaValue out;
    switch (v.get_type()) {
    case RGL::LuaType::Nil:
        badData(file, "nil（数据档只允许数字 / 字符串 / 布尔 / 表）");
    case RGL::LuaType::Boolean:
        out.kind = LuaValue::Kind::Bool;
        out.boolean = v.asBool().value_or(false);
        return out;
    case RGL::LuaType::Number:
        out.kind = LuaValue::Kind::Number;
        out.number = v.asDouble().value_or(0.0);
        return out;
    case RGL::LuaType::String:
        out.kind = LuaValue::Kind::String;
        out.str = v.asString().value_or(std::string{});
        return out;
    case RGL::LuaType::Table:
        return convertTable(RGL::asTable(v), file, depth);
    case RGL::LuaType::Function:
        badData(file, "函数（数据档只允许数字 / 字符串 / 布尔 / 表）");
    case RGL::LuaType::Other:
        badData(file, "userdata / 线程 / 其他非数据类型");
    }
    badData(file, "未知值类型");
}

std::string readFileOrThrow(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到数据档: " + path);
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

}  // namespace

LuaValue parseLuaFile(const std::string& path)
{
    const std::string source = readFileOrThrow(path);
    auto root = parseLuaConfig(source, path);
    if (!root)
        throw std::runtime_error(path + ": lua 解析失败 —— " + root.error());
    return convertTable(*root, path, 0);
}

}  // namespace RGL::imgqa
