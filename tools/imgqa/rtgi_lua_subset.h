#ifndef RGL_IMGQA_RTGI_LUA_SUBSET_H
#define RGL_IMGQA_RTGI_LUA_SUBSET_H
// rtgi_lua_subset.h —— **lua 表字面量子集**解析器（`rtgi_scene_facts` 与配置门位读取共用）。
//
// 输入只有数字 / 字符串 / 布尔 / 嵌套表 / `--` 行注释；子集外的东西（函数调用、`[==[`、
// 多行注释）出现即抛。解析器与「场景事实如何装配」是两条失效形态（前者坏在读不懂却静默读成
// 缺省值，后者坏在把读对的表装配错），故分 TU；本文件只导出 `LuaValue` 与 `parseLuaFile`。
#include <string>
#include <vector>

namespace RGL::imgqa {

struct LuaValue {
    enum class Kind { Bool, Number, String, Table } kind = Kind::Table;
    bool boolean = false;
    double number = 0.0;
    std::string str;
    // 命名字段（**保序**：entities 的声明序 = objectSlot 的领取序，乱序 = 排错实例）。
    // ⚠ 两条平行向量而不是 vector<pair<string, LuaValue>>：std::pair **不支持**不完整类型
    // （LuaValue 此刻正在定义），libstdc++ 的 type_traits 当场炸（实测）；std::vector 自
    // C++17 起条件支持，items 同构可用。
    std::vector<std::string> names;
    std::vector<LuaValue> vals;
    /// 位置项（`{ 1, 2, 3 }` 数组部分；与命名字段分开存，`{ a=1, {2} }` 两种都可能有）。
    std::vector<LuaValue> items;

    const LuaValue* find(const std::string& name) const
    {
        for (size_t i = 0; i < names.size(); ++i)
            if (names[i] == name)
                return &vals[i];
        return nullptr;
    }
};

/// 读一份 lua 文件并解析顶层 `return { ... }`。文件读不到 / 子集外的语法 = 抛。
[[nodiscard]] LuaValue parseLuaFile(const std::string& path);

}  // namespace RGL::imgqa

#endif  // RGL_IMGQA_RTGI_LUA_SUBSET_H
