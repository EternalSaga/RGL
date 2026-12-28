#pragma once
//
// engine_lua_edit.h —— 交付配置 lua 文本的**编辑原语**（实现 = `engine_lua_edit.cpp`）
//
//   为什么拆这一刀：这十五枚原语是「在一份 lua 文本里把一个键的值换掉」的纯文本操作，它们不
//   认识 `ProfileOpts`、不认识 shadow.lua / scene.lua，也不读写盘；而消费它们的是「把 ProfileOpts
//   翻译成 lua 覆写」的配置语义层（`engine_profile.cpp`）。两条改动缝本来就不同——定位判据/容差
//   漂了改这里，加一个诊断键改那里。文件代码行护栏（500）把这条缝逼了出来。
//
//   为什么只有这九枚进头：`valueSpanAt` / `scalarSpanTo` / `hitAtTopLevel` / `hitInsideTable` /
//   `isKeyHit` / `findKeyHits` 只被本 TU 的覆写器消费，留在 `engine_lua_edit.cpp` 的匿名
//   namespace 里——**跨 TU 暴露面 = 真被用到的面**，多暴露一枚就多一处以后不敢删的契约。
//   （`bracesBalanced` 是例外中的例外：它给的是 `engine_profile.cpp` 的生成期语法护栏，
//   判据本体住文本层、读盘与点名住配置层。）
//
//   行为契约（逐条都有注释在实现处展开，这里只挂号）：覆写目标定位失败一律**抛**，绝不静默
//   不替换——「配置看起来写了、判据看起来在跑、实际跑在出厂值上」是这类仪器最坏的失效。
//
#include "imgqa.h"

#include <array>
#include <cstddef>
#include <string>

namespace Knodax::imgqa {

/// 文本里**有没有**一条未注释的 `key =` 行（判据与 `subLuaLine` 同一个）。调用侧据此在
/// 「原地替换真键」与「插一行」之间选路——见 `applyCameraLua`：`frame_yaw` 在交付配置里是
/// 真键（插行 = Lua 同名键后者覆盖前者 = 静默失效），在合成模板里至今只有注释示例
/// （不插 = 抛）。两种形态都存在，所以两条分支都必需。
bool hasLuaKeyLine(const std::string& text, const std::string& key);

/**
 * 文本里**有没有**一个**顶层**的 `key =` 键（与 `overrideTopLevelValue` / `topLevelValueOf`
 * **同一套**定位判据 = `findKeyHits` 的顶层口径）。
 *
 * 为什么要有它而不是复用 `hasLuaKeyLine`：那枚是「行首第一个 token 就是 key」的行口径，
 * 与覆写器的「顶层 + 键名不得是更长标识符的前缀」不是同一个判据。调用侧拿它决定
 * 「原地替换」还是「追加到表尾」时，两条路必须问同一个问题——否则会出现
 * 「在场性判据说有、覆写器说命中 0 处 ⟹ 抛」或反过来「判据说没有 ⟹ 追加出重复键」。
 * 先例 = `applyCameraLua` 的 frame_yaw 两条分支都必需。
 */
bool hasTopLevelKey(const std::string& text, const std::string& key);

/// 把 `key = value` **追加到 return 表末尾**（最后一个 `}` 之前）。键已存在 = 抛（位置是语义：
/// Lua 同名键后者赢，表尾追加才生效；两份同名键 = 让文档顺序决定生效哪份）。
void appendTopLevelKey(std::string& text, const std::string& file, const std::string& key,
    const std::string& value);

/// 替换 lua 里第一条以 `key` 开头的未注释行的整行值（行尾注释一并丢掉）。找不到 = 抛。
void subLuaLine(std::string& text, const std::string& key, const std::string& value,
    const std::string& where);

/// 把 `key = <旧值>,` 一行的**值**换成新值（只认第一处）。找不到 = 抛。
void replaceValue(std::string& text, const std::string& file, const std::string& key,
    const std::string& newValue);

/// 限定在某个表内改写 `key = 值`（`env.intensity` 这种）。表或键不在 = 抛。
void replaceValueInBlock(std::string& text, const std::string& file, const std::string& block,
    const std::string& key, const std::string& newValue);

/// 把表值键 `key = { a, b }` 整体改写为 `key = { newContent }`（`newContent` **不含花括号**）。
void replaceTableValue(std::string& text, const std::string& file, const std::string& key,
    const std::string& newContent);

/// 在**第一条未注释的 `key = ...` 行**之后插入若干行（不碰原行）。找不到 = 抛。
void insertAfterKey(std::string& text, const std::string& file, const std::string& key,
    const std::string& block);

/// **顶层**键整值替换（标量与表值都吃）。命中数 != 1 / 形状不认识 = 抛。
void overrideTopLevelValue(std::string& text, const std::string& file, const std::string& key,
    const std::string& newValue);

/// 读回**顶层键当前的值文本**（去空白），供覆写器写后自检用。
std::string topLevelValueOf(const std::string& text, const std::string& key,
    const std::string& file);

/**
 * 某个表的跨度内 `key =` 未注释出现次数（**文本口径**）。
 *
 * 为什么需要它而不是数解析后的表：**lua 语义会把同名键折叠成最后一条**，所以「源里写了两枚
 * `direct_gt`」在 `LuaTable` 上根本不可见。2AFC 的 `gi-ab` 正是靠「冻结配置 + 工具注入 = 两枚
 * 同名键」这条守卫拒绝「哪一臂没有唯一答案」的图；换成真 lua 解析器后必须把这条判据留在**文本
 * 层**，否则它会静默变成恒 0。
 *
 * 口径与覆写器同一套：表头 = 字面量 `table = {`，跨度按花括号配对，`--` 行注释里的命中不算。
 * 表或键不在 = 0（调用侧本来就要处理「缺省」）。不递归进嵌套表（本用例的键不在嵌套表里）。
 */
std::size_t countTableKeyHits(const std::string& text, const std::string& table,
    const std::string& key, const std::string& file);

/**
 * lua 的 `{ a, b, c }` 文本 → 三元数组（`topLevelValueOf` 的下游读法，两台仪器共用）。
 *
 * 为什么进头而不是各抄一份：`blend-sort` 与 `blend-lit` 都要拿 camera.lua 的 position/target
 * 与 manifest 对账（不一致就拒跑），解析规则是同一份。两处各写一遍 = 两个「什么形态算合法
 * 三元组」的判据，而它们可以在同一天各自漂一点而都不报错。
 * 解析失败一律**抛**——形状守卫与 manifest 侧同一条口径（「本命令拒绝猜」）。
 */
[[nodiscard]] std::array<double, 3> parseLuaVec3(const std::string& text, const std::string& what);

/// **限定在某个表的括号跨度内**整值替换（表头允许任意空白）。表/键不在或不唯一 = 抛。
void overrideValueInTable(std::string& text, const std::string& file, const std::string& table,
    const std::string& key, const std::string& newValue);

/**
 * 表内覆写的「缺席就写进去」版：判据逐字同 `overrideValueInTable`（表跨度 / 注释排除 /
 * 命中不唯一即抛），只有"键未命中"这一支不同 —— 抛变成插进表体，整张表缺席则在 return
 * 表尾追加 `table = { key = value }`。
 *
 * 存在的理由 = 2026-11-21 场景默认下沉：出厂 `configs/scene.lua` 不再逐条写
 * `environment.intensity` / `ao.strength`（它们变成资产 sidecar 的 `scene` **默认值**），
 * 而 imgqa 的 envIntensity / aoStrength 覆写门要表达的正是「这次运行**显式**用这个值」
 * ⟹ 该把它写进全局配置（引擎据此置对应的 `*Overridden` ⟹ 该覆盖单元压过 sidecar；
 * `environment.intensity` 是独立单元，只写它**不压**天空来源 → `docs/场景配置下沉_plan.md` §2），
 * 不是回去改 sidecar。规则 → `docs/场景配置下沉_plan.md`。
 */
void forceValueInTable(std::string& text, const std::string& file, const std::string& table,
    const std::string& key, const std::string& newValue);

/// 花括号是否配对（跳过 `--` 行注释后计数）。生成期语法护栏的判据本体，见实现处注释。
[[nodiscard]] bool bracesBalanced(const std::string& src);

}  // namespace Knodax::imgqa
