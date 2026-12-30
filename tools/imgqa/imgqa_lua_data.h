#ifndef KDX_IMGQA_LUA_DATA_H
#define KDX_IMGQA_LUA_DATA_H
// imgqa_lua_data.h —— imgqa 的**数据档读取**（`rtgi_scene_facts` / `gi_ab_capture` 共用）。
//
// ## 这是什么、为什么不再是「lua 子集解析器」
//
// 旧实现（`rtgi_lua_subset.{h,cpp}`）手写了一套「lua 表字面量子集」：数字 / 字符串 / 布尔 /
// 嵌套表 / `--` 行注释；函数调用、长注释、`[==[` 出现即抛。它只为读三份纯数据配置，代价是
// **第二份 Lua 方言**：同一个仓里有两套「什么算合法 lua」的判据，其中一套还会在遇到没见过的
// 语法时把坏数据读成缺省值。
//
// 2026-11-12 起改为 **luacpp 的 `lua.embed`（经 `lua_config` 薄壳，值树由
// `lua.data_embed::from_embed` 深拷贝到 `lua.data`）**：一份解析器、一份 0-based 口径、
// 一份错误消息形态。本文件仍导出同一个 `LuaValue` 树，因为消费方要的是
// 「命名字段 + **保序**的位置项」这两件事，而不是某个具体解析器的类型：
//   · `names` / `vals`：命名字段（`find` 按名字查；**顺序不承重**）；
//   · `items`：位置项（**顺序承重**：`entities` 的声明序 = objectSlot 的领取序）。
//
// ## 边界（与旧实现相同，不因为 parser 变强而放宽）
//
// 数据档里**只允许**数字 / 字符串 / 布尔 / 表；函数、userdata、线程、`nil` 根都不是数据，
// 出现即抛。消费方仍然逐个键做严格类型检查（`needNum` / `needStr` / `readVec3`），
// 「读不懂就回落缺省」这条最坏的失效形态没有被放宽。
#include <string>
#include <vector>

namespace Knodax::imgqa {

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

/// imgqa 消费的数据档角色（只列本工具实际加载的几类；运行期按基础元组校验 --!role）。
enum class LuaDataRole {
    ConfigEngine,  ///< 引擎/运行时配置（runtime / scene / camera / diagnostics 等）
    ConfigScene,   ///< 场景档（scenes/<name>.lua）
    ConfigRender,  ///< 程序化预设（允许 experimental config render 前缀）
    TableQa,       ///< imgqa 判据/区域数据表
};

/// 读一份 lua 文件并取顶层返回值（必须是表），按期望角色校验 `--!role` 头。
/// 文件读不到 / 角色错配或缺失 / 语法错 / 数据档里出现函数等非数据类型 = 抛
/// （消息带文件与 lua_cpp 给的 chunk 位置）。
[[nodiscard]] LuaValue parseLuaFile(const std::string& path, LuaDataRole role);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_LUA_DATA_H
