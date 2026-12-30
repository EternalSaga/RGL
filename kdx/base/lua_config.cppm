module;

// luacpp 的 lua.embed 是配置层唯一的 VM 入口（姊妹项目 third_party/lua_cpp）。
// 本模块是它的**宿主侧薄壳**：VM 求值后经 `lua.data_embed::from_embed` 深拷贝成
// `lua.data` 的自持纯数据值树，于是 State 在装载函数返回时即可析构，
// 配置模块拿到的句柄不依赖 VM 的生命周期，也不再在这里手写一份值树/拷贝递归。
//
// 🔴 0-based 方言：Lua 数组下标从 0 起（luacpp DIALECT）。所有 `t[i]` 读数按 0 起，
// 与 sol2 时代的 1 起下标**不可混用**。

export module lua_config;

import kdxstd;
import file_io;  // 文件 IO 唯一出口（本模块只吃文本，读盘留在 file_io）
import lua.embed;
import lua.header;
import lua.data;
import lua.data_embed;
import lua_roles_generated;

namespace Knodax {

namespace detail {
using Node = lua::data::Value;
using NodePtr = std::shared_ptr<const Node>;
}  // namespace detail

/** Lua 配置值的类型（纯数据面：nil / boolean / number / string / table）。 */
export enum class LuaType { Nil, Boolean, Number, String, Table };

/** 类型名（错误消息用；不 switch 全枚举——-Wcovered-switch-default 红线）。 */
export std::string_view luaTypeName(LuaType type) {
	if (type == LuaType::Nil)
		return "nil";
	if (type == LuaType::Boolean)
		return "boolean";
	if (type == LuaType::Number)
		return "number";
	if (type == LuaType::String)
		return "string";
	if (type == LuaType::Table)
		return "table";
	return "other";
}

/**
 * 一个 Lua 值。默认构造 = nil（缺键）；所有转换在类型不符时返回 nullopt，不抛异常。
 * 句柄只持 `lua.data` 值树节点的共享所有权 ⟹ 活过装载函数、活过 VM 析构都安全；
 * 整数与浮点在本层合并成 `Number`（类型判定仍保留 lua.data 的原始 tag）。
 */
export class LuaValue {
  public:
	/** 默认构造 = nil（缺键）。 */
	LuaValue() = default;

	/** 值类型（nil / boolean / number / string / table）。 */
	LuaType get_type() const;
	/** 非 nil 即有效（缺键的默认构造 = nil）。 */
	bool valid() const { return get_type() != LuaType::Nil; }

	/** 布尔值；非 boolean = nullopt（不静默转换）。 */
	std::optional<bool> asBool() const;
	/** 浮点数；非 number = nullopt。 */
	std::optional<float> asFloat() const;
	/** 双精度数；非 number = nullopt。 */
	std::optional<double> asDouble() const;
	/** 32 位整数；非 number / 带小数 / 越界 = nullopt。 */
	std::optional<int> asInt() const;
	/** 32 位无符号整数；非 number / 带小数 / 越界 = nullopt。 */
	std::optional<uint32_t> asUint32() const;
	/** 字符串；非 string = nullopt。 */
	std::optional<std::string> asString() const;

	/** 从值树根节点构造（内部装载面；外部通常拿不到 NodePtr）。 */
	explicit LuaValue(detail::NodePtr node)
		: owner(std::move(node)), value(owner.get()) {}
	/** 从值树节点视图构造（保持根所有权，不深拷贝子树）。 */
	LuaValue(detail::NodePtr root, const detail::Node* node)
		: owner(std::move(root)), value(node) {}
	/** 内部值树句柄（供 LuaTable 工厂使用；外部代码不要依赖）。 */
	detail::NodePtr nodeHandle() const { return owner; }
	/** 内部节点指针（供同模块的查询使用；外部通常拿不到 Node 定义）。 */
	const detail::Node* nodePointer() const { return value; }

  private:
	detail::NodePtr owner;
	const detail::Node* value = nullptr;
};

/**
 * Lua 表句柄。**原始访问**（不做 `__index`/`__newindex`）：配置层只读数据。
 * 缺键 / 非表值一律返回 nil（`LuaValue{}`），调用方按「缺字段 = 不改」处理。
 * 下标是 **0-based**（luacpp 方言）。
 */
export class LuaTable {
  public:
	/** 默认构造 = invalid（缺表 / 非表）。 */
	LuaTable() = default;
	/** 表句柄指到一张真实表（缺键 / 非表 = 默认构造的 invalid）。 */
	bool valid() const { return table != nullptr; }

	/** 字符串键原始读（0-based 方言与键类型无关）；缺键 = nil。 */
	LuaValue operator[](std::string_view key) const;
	/** 字符串字面量入口（避免 `t["k"]` 选中 bool/指针重载）。 */
	LuaValue operator[](const char* key) const {
		return (*this)[std::string_view(key)];
	}
	/** 整数键原始读（**0-based**；缺键 = nil）。 */
	LuaValue operator[](int index) const;
	/** 键存在且是表 → 该表；否则 invalid（等价 sol2 的「有效表」判据）。 */
	LuaTable getTable(std::string_view key) const;
	/** 整数键版本（**0-based**）；非表 = invalid。 */
	LuaTable getTable(int index) const;

	/** 非表值 → invalid 表（配置层「可缺省表」的等价物）。 */
	static LuaTable fromValue(const LuaValue& value);

	/** 数组长度 `#t`（0-based 方言的边界；非数组表 = 0）。 */
	size_t size() const;
	/** 全部 (key, value) 对：先数组位置项，再显式映射项（保插入序）。 */
	std::vector<std::pair<LuaValue, LuaValue>> entries() const;

	/** 从值树根节点构造（内部装载面；外部通常拿不到 NodePtr）。 */
	explicit LuaTable(detail::NodePtr node)
		: owner(std::move(node)),
		  table(owner && owner->is_table() ? owner->as_table().value_or(nullptr) : nullptr) {}
	/** 从值树表节点视图构造（保持根所有权，不深拷贝子树）。 */
	LuaTable(detail::NodePtr root, const lua::data::Table* tableNode)
		: owner(std::move(root)), table(tableNode) {}
	/** 内部值树句柄（供同模块的复制/查询使用；外部代码不要依赖）。 */
	detail::NodePtr nodeHandle() const { return owner; }

  private:
	detail::NodePtr owner;
	const lua::data::Table* table = nullptr;
};

/** 非表值 → invalid 表（配置层「可缺省表」的等价物）。 */
export inline LuaTable asTable(const LuaValue& value) { return LuaTable::fromValue(value); }

namespace detail {

/** 键节点从值树里独立出来：entries() 返回的 key 不依赖 Lookup 时的临时节点。 */
NodePtr copyKeyNode(const lua::data::Key& key) {
	using Kind = lua::data::Key::Kind;
	switch (key.kind()) {
		case Kind::Boolean:
			return std::make_shared<const Node>(Node::boolean(key.boolean_value()));
		case Kind::Integer:
			return std::make_shared<const Node>(Node::integer(key.integer_value()));
		case Kind::Number:
			return std::make_shared<const Node>(Node::number(key.number_value()));
		case Kind::String:
			return std::make_shared<const Node>(Node::string(key.string_value()));
	}
	return nullptr;
}

}  // namespace detail

inline LuaType LuaValue::get_type() const {
	if (value == nullptr || value->is_nil())
		return LuaType::Nil;
	switch (value->kind()) {
		case lua::data::ValueKind::Nil:
			return LuaType::Nil;
		case lua::data::ValueKind::Bool:
			return LuaType::Boolean;
		case lua::data::ValueKind::Integer:
		case lua::data::ValueKind::Number:
			return LuaType::Number;
		case lua::data::ValueKind::String:
			return LuaType::String;
		case lua::data::ValueKind::Table:
			return LuaType::Table;
	}
	return LuaType::Nil;
}

inline std::optional<bool> LuaValue::asBool() const {
	if (get_type() != LuaType::Boolean)
		return std::nullopt;
	return value->as_bool().value_or(false);
}

inline std::optional<float> LuaValue::asFloat() const {
	if (const auto number = asDouble())
		return static_cast<float>(*number);
	return std::nullopt;
}

inline std::optional<double> LuaValue::asDouble() const {
	if (value == nullptr)
		return std::nullopt;
	if (value->kind() == lua::data::ValueKind::Integer)
		return static_cast<double>(value->as_integer().value_or(0));
	if (value->kind() == lua::data::ValueKind::Number)
		return value->as_number().value_or(0.0);
	return std::nullopt;
}

inline std::optional<int> LuaValue::asInt() const {
	const auto number = asDouble();
	if (!number || *number != std::floor(*number))
		return std::nullopt;
	if (*number < static_cast<double>(std::numeric_limits<int>::min()) ||
		*number > static_cast<double>(std::numeric_limits<int>::max()))
		return std::nullopt;
	return static_cast<int>(*number);
}

inline std::optional<uint32_t> LuaValue::asUint32() const {
	const auto number = asDouble();
	if (!number || *number != std::floor(*number) || *number < 0.0 ||
		*number > static_cast<double>(std::numeric_limits<uint32_t>::max()))
		return std::nullopt;
	return static_cast<uint32_t>(*number);
}

inline std::optional<std::string> LuaValue::asString() const {
	if (get_type() != LuaType::String)
		return std::nullopt;
	return std::string{value->as_string().value_or(std::string_view{})};
}

inline LuaValue LuaTable::operator[](std::string_view key) const {
	if (table == nullptr)
		return {};
	return LuaValue(owner, table->find(key));
}

inline LuaValue LuaTable::operator[](int index) const {
	if (table == nullptr)
		return {};
	return LuaValue(owner, table->find(index));
}

inline LuaTable LuaTable::fromValue(const LuaValue& value) {
	if (value.get_type() != LuaType::Table || value.nodePointer() == nullptr)
		return {};
	return LuaTable(value.nodeHandle(),
		value.nodePointer()->as_table().value_or(nullptr));
}

inline LuaTable LuaTable::getTable(std::string_view key) const {
	return fromValue((*this)[key]);
}

inline LuaTable LuaTable::getTable(int index) const { return fromValue((*this)[index]); }

inline size_t LuaTable::size() const { return table ? table->length() : 0; }

inline std::vector<std::pair<LuaValue, LuaValue>> LuaTable::entries() const {
	std::vector<std::pair<LuaValue, LuaValue>> out;
	if (table == nullptr || !owner)
		return out;
	const auto& array = table->array();
	const auto& map = table->entries();
	out.reserve(array.size() + map.size());
	for (size_t i = 0; i < array.size(); ++i) {
		auto keyNode = std::make_shared<const detail::Node>(
			detail::Node::integer(static_cast<int64_t>(i)));
		out.emplace_back(LuaValue(keyNode, keyNode.get()),
			LuaValue(owner, &array[i]));
	}
	for (const auto& entry : map) {
		auto keyNode = detail::copyKeyNode(entry.key);
		out.emplace_back(LuaValue(keyNode, keyNode.get()),
			LuaValue(owner, &entry.value));
	}
	return out;
}

/** 配置源码解析的资源上限；0 = 不设该上限（默认档保持既有调用方零变化）。 */
export struct LuaParseLimits {
	size_t maxSourceBytes = 0;      ///< 源码字节数上限；0 = 不限
	int64_t maxInstructions = 0;    ///< 指令预算；0 = 不限
	size_t maxMemoryBytes = 0;      ///< VM 堆上限；0 = 不限
};

/**
 * 给一台 State 安装角色头策略：按基础 `(form, domain)` 校验 `--!role`
 * （允许正交 `experimental` 前缀），不匹配在解析 AST 前拒绝。
 * @param state 目标 State
 * @param expected 宿主期望的基础角色（生成物常量如 kLuaRoleScriptPhysics）
 * @param exemptChunk 放行的内部 chunk 名（空 = 无例外，如渲染图 prelude）
 */
export void requireLuaRole(lua::embed::State& state, const LuaRole& expected,
	std::string_view exemptChunk = {}) {
	state.set_header_policy([expected, exemptChunk](std::string_view chunkName,
		const lua::header::Header& header) -> std::optional<std::string> {
		if (!exemptChunk.empty() && chunkName == exemptChunk)
			return std::nullopt;
		return luaRoleMismatchReason(expected, header.roles);
	});
}

namespace detail {

/**
 * 配置源码解析的共享实现：建立纯数据 State，按需安装角色策略后执行。
 * @param source Lua 源码文本
 * @param chunkName 错误消息里的 chunk 名
 * @param limits 源码字节/指令/内存上限；0 = 该项不限
 * @param expected 期望角色；nullptr = 兼容旧入口，不校验 `--!role`
 * @return 根表；语法错/角色不匹配/超限/无返回值 = 可读错误串
 */
std::expected<LuaTable, std::string> parseLuaConfigWithRole(std::string_view source,
	std::string_view chunkName, const LuaParseLimits& limits, const LuaRole* expected) {
	if (limits.maxSourceBytes > 0 && source.size() > limits.maxSourceBytes)
		return std::unexpected(std::string(chunkName) + ": 配置源码长度 "
			+ std::to_string(source.size()) + " 字节超过上限 "
			+ std::to_string(limits.maxSourceBytes) + " 字节");
	// Lib::None：配置是**纯数据**，不需要任何标准库，也不给脚本任何 IO/OS 面。
	lua::embed::State state{lua::embed::Lib::None};
	if (expected != nullptr)
		requireLuaRole(state, *expected);
	if (limits.maxInstructions > 0)
		state.set_budget(limits.maxInstructions);
	if (limits.maxMemoryBytes > 0)
		state.set_memory_limit(limits.maxMemoryBytes);
	lua::embed::RunResult result = state.run_values(source, chunkName);
	if (!result.outcome.ok) {
		if (result.outcome.over_budget)
			return std::unexpected(std::string(chunkName) + ": 解析超过指令预算 "
				+ std::to_string(limits.maxInstructions) + " 条指令");
		if (result.outcome.over_memory)
			return std::unexpected(std::string(chunkName) + ": 解析超过内存上限 "
				+ std::to_string(limits.maxMemoryBytes) + " 字节");
		return std::unexpected(result.outcome.message);
	}
	if (result.values.empty())
		return std::unexpected("配置没有返回值（必须 `return { … }`）");
	const lua::embed::LuaValue& root = result.values.front();
	if (!root.is_table())
		return std::unexpected("根须 return 一张表（同 scene.lua 形态）");
	auto converted = lua::data::from_embed(root);
	if (!converted)
		return std::unexpected(std::string(chunkName) + ": " + converted.error().message);
	auto owner = std::make_shared<const detail::Node>(std::move(*converted));
	const lua::data::Table* tableNode = owner->as_table().value_or(nullptr);
	return LuaTable(owner, tableNode);
}

}  // namespace detail

/**
 * 带显式资源上限的配置解析（只给需要把不可信/巨型文本挡在 VM 外的调用方用）。
 * 超限一律走值通道并点名是哪一种上限，不把预算/内存耗尽混成普通语法错。
 * 求值仍是完整 Lua（配置档允许表达式）；返回值经 `lua.data_embed::from_embed`
 * 深拷贝到自持纯数据值树，函数/userdata 等不可表示值明确报错不静默丢弃。
 * @param source Lua 源码文本
 * @param chunkName 错误消息里的 chunk 名
 * @param limits 源码字节/指令预算/堆上限；0 = 该项不限
 * @return 根表；语法错或超限 = 可读错误串
 */
export std::expected<LuaTable, std::string> parseLuaConfigWithLimits(std::string_view source,
	std::string_view chunkName, const LuaParseLimits& limits) {
	return detail::parseLuaConfigWithRole(source, chunkName, limits, nullptr);
}

/** 带期望角色校验的配置解析（按基础 form/domain 匹配，允许 experimental 前缀）。 */
export std::expected<LuaTable, std::string> parseLuaConfigWithLimits(std::string_view source,
	std::string_view chunkName, const LuaParseLimits& limits, const LuaRole& expected) {
	return detail::parseLuaConfigWithRole(source, chunkName, limits, &expected);
}

/**
 * 执行一段配置源码并取其返回值（必须恰有一张表）。
 * 错误对象一律是值通道（不抛异常），消息带 chunk 名。
 * 资源上限走 `parseLuaConfigWithLimits`；本入口等价于不限上限的默认档。
 */
export std::expected<LuaTable, std::string> parseLuaConfig(std::string_view source,
	std::string_view chunkName) {
	return parseLuaConfigWithLimits(source, chunkName, LuaParseLimits{});
}

/** 带期望角色校验的配置源码入口。 */
export std::expected<LuaTable, std::string> parseLuaConfig(std::string_view source,
	std::string_view chunkName, const LuaRole& expected) {
	return parseLuaConfigWithLimits(source, chunkName, LuaParseLimits{}, expected);
}

/** 读一份 Lua 配置文件并执行（文件读失败 = 错误，不回落默认值）。 */
export std::expected<LuaTable, std::string> loadLuaConfigFile(std::string_view path) {
	auto source = file_io::readText(path);
	if (!source)
		return std::unexpected("cannot open file");
	return parseLuaConfig(*source, path);
}

/** 读一份带期望角色校验的 Lua 配置文件（生产文件加载入口统一用这个）。 */
export std::expected<LuaTable, std::string> loadLuaConfigFile(std::string_view path,
	const LuaRole& expected) {
	auto source = file_io::readText(path);
	if (!source)
		return std::unexpected("cannot open file");
	return parseLuaConfig(*source, path, expected);
}

}  // namespace Knodax
