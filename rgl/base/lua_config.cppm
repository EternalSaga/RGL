module;

// luacpp 的 lua.embed 是配置层唯一的 VM 入口（姊妹项目 third_party/lua_cpp）。
// 本模块是它的**宿主侧薄壳**：把一次 `run_values` 的结果复制成 RGL 自己的值树，
// 于是 State 在装载函数返回时即可析构，配置模块拿到的句柄不依赖 VM 的生命周期。
//
// 🔴 0-based 方言：Lua 数组下标从 0 起（luacpp DIALECT）。所有 `t[i]` 读数按 0 起，
// 与 sol2 时代的 1 起下标**不可混用**。

export module lua_config;

import rlstd;
import lua.embed;

namespace RGL {

namespace detail {
struct Node;
using NodePtr = std::shared_ptr<const Node>;
}  // namespace detail

/** Lua 值类型（吸气自 sol::type 的可用面；整数/浮点合并成 Number，与 sol2 口径一致）。 */
export enum class LuaType { Nil, Boolean, Number, String, Table, Function, Other };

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
	if (type == LuaType::Function)
		return "function";
	return "other";
}

/**
 * 一个 Lua 值。默认构造 = nil（缺键）；所有转换在类型不符时返回 nullopt，不抛异常。
 * 句柄自持值树的一份共享所有权 ⟹ 活过装载函数、活过 VM 析构都安全。
 */
export class LuaValue {
  public:
	/** 默认构造 = nil（缺键）。 */
	LuaValue() = default;

	/** 值类型（nil / boolean / number / string / table / function / other）。 */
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

	/** 从值树节点构造（内部装载面；外部通常拿不到 NodePtr）。 */
	explicit LuaValue(detail::NodePtr node) : node(std::move(node)) {}
	/** 内部值树句柄（供 LuaTable 工厂使用；外部代码不要依赖）。 */
	detail::NodePtr nodeHandle() const { return node; }

  private:
	detail::NodePtr node;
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
	bool valid() const { return node != nullptr; }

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
	/** 全部 (key, value) 对，`pairs` 顺序（原始遍历）。 */
	std::vector<std::pair<LuaValue, LuaValue>> entries() const;

	/** 从值树节点构造（内部装载面；外部通常拿不到 NodePtr）。 */
	explicit LuaTable(detail::NodePtr node) : node(std::move(node)) {}
	/** 内部值树句柄（供同模块的复制/查询使用；外部代码不要依赖）。 */
	detail::NodePtr nodeHandle() const { return node; }

  private:
	detail::NodePtr node;
};

/** 非表值 → invalid 表（配置层「可缺省表」的等价物）。 */
export inline LuaTable asTable(const LuaValue& value) { return LuaTable::fromValue(value); }

namespace detail {

/** 自有值树节点：配置装载后 VM 可析构，句柄只持这里的共享所有权。 */
struct Node {
	LuaType type = LuaType::Nil;
	bool boolean = false;
	bool isInteger = false;
	double number = 0.0;
	std::string string;
	size_t length = 0;
	std::vector<std::pair<NodePtr, NodePtr>> entries;
	/// 数组部分 0..length-1 的 O(1) 索引（与 entries 共享节点，不重复拷贝）。
	std::vector<NodePtr> array;
};

/** 递归复制 embed 值 → 自有值树（装载函数返回前调用，VM 之后可析构）。 */
NodePtr copyValue(const lua::embed::LuaValue& value) {
	auto node = std::make_shared<Node>();
	switch (value.kind()) {
		case lua::embed::LuaValue::Kind::Nil:
			node->type = LuaType::Nil;
			break;
		case lua::embed::LuaValue::Kind::Boolean:
			node->type = LuaType::Boolean;
			node->boolean = value.as_bool().value_or(false);
			break;
		case lua::embed::LuaValue::Kind::Integer:
			node->type = LuaType::Number;
			node->isInteger = true;
			node->number = static_cast<double>(value.as_int().value_or(0));
			break;
		case lua::embed::LuaValue::Kind::Number:
			node->type = LuaType::Number;
			node->number = value.as_number().value_or(0.0);
			break;
		case lua::embed::LuaValue::Kind::String:
			node->type = LuaType::String;
			node->string = value.as_string().value_or(std::string{});
			break;
		case lua::embed::LuaValue::Kind::Table: {
			node->type = LuaType::Table;
			const std::optional<lua::embed::LuaTable> table = value.as_table();
			if (!table)
				break;
			node->length = table->length();
			const auto pairs = table->entries();
			// 数组索引容量不超过实际条目数：稀疏大下标（#t 可能很大）不触发巨额分配。
			node->array.resize(std::min(node->length, pairs.size()));
			node->entries.reserve(pairs.size());
			for (const auto& [key, item] : pairs) {
				NodePtr keyNode = copyValue(key);
				NodePtr valueNode = copyValue(item);
				// 0-based 数组键（Lua integer 子类）填进数组索引：大 RLE 表逐下标读
				// 从 O(n) 线性扫描降到 O(1)，否则整列解析退化成二次。
				if (keyNode->type == LuaType::Number && keyNode->isInteger
					&& keyNode->number >= 0.0
					&& keyNode->number < static_cast<double>(node->length)) {
					const auto index = static_cast<size_t>(keyNode->number);
					if (index < node->array.size())
						node->array[index] = valueNode;
				}
				node->entries.emplace_back(std::move(keyNode), std::move(valueNode));
			}
			break;
		}
		case lua::embed::LuaValue::Kind::Function:
			node->type = LuaType::Function;
			break;
		case lua::embed::LuaValue::Kind::Other:
			node->type = LuaType::Other;
			break;
	}
	return node;
}

}  // namespace detail

inline LuaType LuaValue::get_type() const {
	return node ? node->type : LuaType::Nil;
}

inline std::optional<bool> LuaValue::asBool() const {
	if (get_type() != LuaType::Boolean)
		return std::nullopt;
	return node->boolean;
}

inline std::optional<float> LuaValue::asFloat() const {
	if (const auto number = asDouble())
		return static_cast<float>(*number);
	return std::nullopt;
}

inline std::optional<double> LuaValue::asDouble() const {
	if (get_type() != LuaType::Number)
		return std::nullopt;
	return node->number;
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
	return node->string;
}

inline LuaValue LuaTable::operator[](std::string_view key) const {
	if (!node)
		return {};
	for (const auto& [k, value] : node->entries)
		if (k->type == LuaType::String && k->string == key)
			return LuaValue(value);
	return {};
}

inline LuaValue LuaTable::operator[](int index) const {
	if (!node)
		return {};
	// 连续数组键的常规路径：拷贝时已建好索引，逐下标读 O(1)。
	if (index >= 0) {
		const auto at = static_cast<size_t>(index);
		if (at < node->array.size())
			return node->array[at] ? LuaValue(node->array[at]) : LuaValue{};
	}
	// 负下标/数组边界外（稀疏表）保留原始扫描语义。
	const double key = static_cast<double>(index);
	for (const auto& [k, value] : node->entries)
		if (k->type == LuaType::Number && k->isInteger && k->number == key)
			return LuaValue(value);
	return {};
}

inline LuaTable LuaTable::fromValue(const LuaValue& value) {
	if (value.get_type() != LuaType::Table)
		return {};
	return LuaTable(value.nodeHandle());
}

inline LuaTable LuaTable::getTable(std::string_view key) const {
	return fromValue((*this)[key]);
}

inline LuaTable LuaTable::getTable(int index) const { return fromValue((*this)[index]); }

inline size_t LuaTable::size() const { return node ? node->length : 0; }

inline std::vector<std::pair<LuaValue, LuaValue>> LuaTable::entries() const {
	std::vector<std::pair<LuaValue, LuaValue>> out;
	if (!node)
		return out;
	out.reserve(node->entries.size());
	for (const auto& [key, value] : node->entries)
		out.emplace_back(LuaValue(key), LuaValue(value));
	return out;
}

/** 配置源码解析的资源上限；0 = 不设该上限（默认档保持既有调用方零变化）。 */
export struct LuaParseLimits {
	size_t maxSourceBytes = 0;      ///< 源码字节数上限；0 = 不限
	int64_t maxInstructions = 0;    ///< 指令预算；0 = 不限
	size_t maxMemoryBytes = 0;      ///< VM 堆上限；0 = 不限
};

/**
 * 带显式资源上限的配置解析（只给需要把不可信/巨型文本挡在 VM 外的调用方用）。
 * 超限一律走值通道并点名是哪一种上限，不把预算/内存耗尽混成普通语法错。
 * @param source Lua 源码文本
 * @param chunkName 错误消息里的 chunk 名
 * @param limits 源码字节/指令预算/堆上限；0 = 该项不限
 * @return 根表；语法错或超限 = 可读错误串
 */
export std::expected<LuaTable, std::string> parseLuaConfigWithLimits(std::string_view source,
	std::string_view chunkName, const LuaParseLimits& limits) {
	if (limits.maxSourceBytes > 0 && source.size() > limits.maxSourceBytes)
		return std::unexpected(std::string(chunkName) + ": 配置源码长度 "
			+ std::to_string(source.size()) + " 字节超过上限 "
			+ std::to_string(limits.maxSourceBytes) + " 字节");
	// Lib::None：配置是**纯数据**，不需要任何标准库，也不给脚本任何 IO/OS 面。
	lua::embed::State state{lua::embed::Lib::None};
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
	return LuaTable(detail::copyValue(root));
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

/** 读一份 Lua 配置文件并执行（文件读失败 = 错误，不回落默认值）。 */
export std::expected<LuaTable, std::string> loadLuaConfigFile(std::string_view path) {
	std::ifstream in{std::string(path)};
	if (!in.is_open())
		return std::unexpected("cannot open file");
	std::string source;
	char buffer[4096];
	while (in.read(buffer, sizeof buffer) || in.gcount() > 0)
		source.append(buffer, static_cast<size_t>(in.gcount()));
	return parseLuaConfig(source, path);
}

}  // namespace RGL
