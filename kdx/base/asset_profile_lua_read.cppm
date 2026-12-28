module;
#include <fmt/format.h>
/**
 * asset_profile:lua_read —— sidecar 装载器的**通用 Lua 值读取层**（自 :impl 拆出，纯搬移）。
 *
 * ## 这条缝的判据（职责边界，不是文件余量）
 * 本分区只答一件事：**一张 LuaTable 里的一个键，怎么变成 C++ 的强类型值 / 可归因错误**——
 * 缺失判据、类型白话名、错误构造器，以及 number / 计数 / 段表 / 必填串 / 可选串五枚读取器。
 * 它不认识任何 sidecar 段（asset / materials / pack / scene）、不认识 AssetProfile、不读键表；
 * 那些是「哪个段有哪些键、键之间什么关系」的判据，住在 :impl 与 :material。
 * 失效形态因此不同轴：本分区错了 = 所有段的错误消息/类型判据一起漂（一处错、全 loader 假绿）；
 * 段解析错了 = 只有那一段的键被误读。
 * 触发点 = W-A2 给 materials 条目加显式语义字段（现为 render_mode / wet_film）时 :impl 实测 476/500 代码行
 * （现算），新语法约 70 行 ⟹ 必撞红线；先例 = render_list:object_tables（按职责拆而非压行数）。
 *
 * ## 为什么要拆成独立分区而不是继续塞进 :impl
 * 五个段解析器（:impl 的 asset/pack/scene/materials 循环 + :material 的条目语法）都消费同一批
 * 读取器；把它们留在 :impl 会让 :material 反向 import :impl（成环），复制一份则错误口径双源。
 * 拆成 :lua_read 后依赖单向：:impl → :lua_read、:material → :lua_read。
 *
 * ## 可见性
 * 非匿名 namespace（`namespace Knodax`）里的非导出实体 = **module 链接**，同模块的其它分区
 * `import :lua_read;` 后可见（先例 = render_list:object_tables 的跨分区 module 链接）。
 * 模块外消费者一个都看不见（不是 export）。
 */
module asset_profile:lua_read;

import asset_profile;  // 分区必须显式 import 主接口（clang 不给隐式；同 :impl 先例）
import kdxstd;
import vkerror;
import lua_config;

namespace Knodax {

/** 键缺失判据：缺键 = Nil（LuaValue 默认构造）。 */
bool isMissingKind(LuaType t) { return t == LuaType::Nil; }

/** LuaType 的白话名（错误消息用；不 switch 全枚举——-Wcovered-switch-default 红线）。 */
std::string_view luaKindName(LuaType t) {
	if (isMissingKind(t))
		return "nil（键缺失）";
	if (t == LuaType::Boolean)
		return "boolean";
	if (t == LuaType::Number)
		return "number";
	if (t == LuaType::String)
		return "string";
	if (t == LuaType::Table)
		return "table";
	return "other";
}

/** 类型错误（启动错误口径：点名键、期望类型、实得类型；不静默回落）。 */
Error typeError(std::string_view key, std::string_view want, LuaType got) {
	return Error{ErrorCode::ConfigLoadFailed,
		fmt::format("asset profile: 键 '{}' 应为 {}，实得 {}", key, want, luaKindName(got))};
}

/** 必填违例（段/条目/分量形态错 = 启动错误，键名带路径便于归因）。 */
Error shapeError(std::string_view what, std::string_view detail) {
	return Error{ErrorCode::ConfigLoadFailed,
		fmt::format("asset profile: {} {}", what, detail)};
}

/** 可选数字键：键不在 = 缺失（nullopt）；非 number = 类型错（只认 number；数字串/表/布尔在此拦下并点名）。keyPath = 错误消息里的**全路径**（段内键要点名到
 *  `段.键`，只报裸键名在 asset/pack 两段里不可归因），缺省 = 裸键名（顶层键）。 */
std::expected<std::optional<double>, Error> readNumOpt(const LuaTable& t, const char* key,
	std::string_view keyPath = {}) {
	const LuaType ty = t[key].get_type();
	if (isMissingKind(ty))
		return {std::nullopt};
	if (ty != LuaType::Number)
		return std::unexpected(typeError(keyPath.empty() ? std::string_view(key) : keyPath, "number", ty));
	return {t[key].asDouble()};
}

/** 可选计数键（对账键专用值域）：[0, 2^32) 内的整数。1591.5 / -1 / NaN 都是登记错误，
 *  不是"差不多"——截断入库 = 对账键自己先漂（弱点②的天花板管不到形态错）。 */
std::expected<std::optional<uint32_t>, Error> readCountOpt(const LuaTable& t, const char* key,
	std::string_view keyPath = {}) {
	auto num = readNumOpt(t, key, keyPath);
	if (!num)
		return std::unexpected(num.error());
	if (!*num)
		return {std::nullopt};
	const double d = **num;
	if (!(d >= 0.0 && d <= 4294967295.0) || d != static_cast<double>(static_cast<uint64_t>(d)))
		return std::unexpected(shapeError(keyPath.empty() ? std::string(key) : std::string(keyPath),
			fmt::format("计数键须为 [0, 2^32) 整数，实得 {}", d)));
	return {static_cast<uint32_t>(d)};
}

/** 段表读取：键不在 = 缺段（nullopt）；非表 = 类型错点名。 */
std::expected<std::optional<LuaTable>, Error> readSection(const LuaTable& root, const char* key,
	std::string_view keyPath = {}) {
	const LuaType ty = root[key].get_type();
	if (isMissingKind(ty))
		return {std::nullopt};
	if (ty != LuaType::Table)
		return std::unexpected(typeError(keyPath.empty() ? std::string_view(key) : keyPath, "table", ty));
	return {asTable(root[key])};
}

/** 必填字符串键：缺失/非串/空串都点名（materials 条目的 name/style 无缺省语义可言）。 */
std::expected<std::string, Error> readStrReq(const LuaTable& t, std::string_view keyPath, const char* key) {
	const LuaType ty = t[key].get_type();
	if (ty != LuaType::String)
		return std::unexpected(typeError(keyPath, "string", ty));
	std::string v = t[key].asString().value_or(std::string{});
	if (v.empty())
		return std::unexpected(shapeError(keyPath, "不得为空串"));
	return v;
}

/** 可选非空字符串键：缺 = nullopt；非 string = 类型错；空串 = 形态错。
 *  与 readStrReq 的唯一差别是"缺失合法"，其余判据逐字相同（空串同样拒绝：组标志没有
 *  「空组」语义，写成 "" 等于登记了一个所有模型都能撞上的组名）。 */
std::expected<std::optional<std::string>, Error> readStrOpt(const LuaTable& t, const char* key,
	std::string_view keyPath) {
	const LuaType ty = t[key].get_type();
	if (isMissingKind(ty))
		return {std::nullopt};
	if (ty != LuaType::String)
		return std::unexpected(typeError(keyPath, "string", ty));
	std::string v = t[key].asString().value_or(std::string{});
	if (v.empty())
		return std::unexpected(shapeError(keyPath, "不得为空串"));
	return {std::move(v)};
}

}  // namespace Knodax
