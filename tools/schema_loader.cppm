module;

#include <algorithm>      // std::ranges::all_of / sort（Lua 表键形态判定）
#include <cmath>          // std::floor / std::fabs（整值归一）

export module schema_loader;
import kdxxjson;
import kdxfmt;

import kdxstd;
import lua.embed;
import lua_roles_generated;

namespace Knodax {

export struct SchemaField {
	std::string name;
	std::string type;
	int rowCount = 0;
	int columnCount = 0;
};

export struct SchemaPushConst {
	std::string name;
	std::vector<SchemaField> fields;
};

export struct SchemaDescSlot {
	std::string name;
	int index = -1;
	std::string shape;
	int heapSlotOffset = -1;
	std::string cppName;
};

// 顶点属性：name + 类型 + 字节偏移。
// 顶点契约的 source of truth 是 schema 声明（slangc 不反射顶点 buffer 结构体，
// 见 git:phase2_plan.md Step 0c）：顶点数组是平铺字节流，shader 按 schema 偏移
// 用 ByteAddressBuffer 逐字段读取，不依赖任何 Slang struct 的内存布局。
export struct SchemaVertexAttr {
	std::string name;
	std::string type;  // packed C++/glm 类型名："float"/"vec2"/"vec3"/"vec4"/"ivec2"/"ivec3"/"ivec4"
	uint32_t offset = 0;
};

export struct SchemaVertexLayout {
	std::string name;  // 生成的 C++ 结构体名（如 "ModelVertex"）
	uint32_t stride = 0;  // 每顶点字节数（= 所有属性 packed 尺寸之和）
	std::vector<SchemaVertexAttr> attributes;
};

// 契约常量（无反射端对应，schema 声明是 source of truth）：
// 生成 .cppm 的 inline constexpr；shader 端字面量必须与 value 一致（靠 shader 头注释指向本值）。
export struct SchemaConstant {
	std::string name;
	uint32_t value = 0;
};

// 契约 enum（材质类别收敛刀 A）：name = 生成物里的 enum class 名（与 shader 侧 enum 同名），
// cases = 有序 (case 名, 值)。schema 声明是 case 值真相源；shader 侧用 static const uint 锚点
// 经反射面 3 对账（不裸写魔数）。
export struct SchemaEnum {
	std::string name;
	std::vector<std::pair<std::string, uint32_t>> cases;
};

// mathOps（阶段 1 第 4 小步，docs/数学视图_规范.md）：Slang 自由函数签名的提取清单 +
// 交叉校验期望值（真相源 = Slang 反射；本表只声明期望签名与归属，写错只会拒绝生成）。
export struct SchemaMathOpParam {
	std::string name;
	std::string type;  // C++/glm 类型名，与 slang_reflect::typeToCppType 输出逐字相同
};

export struct SchemaMathOp {
	std::string name;
	std::string passState;      // 归属 pass 的 state 名（pass_vocabulary 的实际名字）
	std::string sourceModule;   // 函数定义所在的 .slang（仓库相对路径）
	std::string entry;          // findFunctionByName 的查找名（命名空间函数用 ns::fn）
	std::string diff;           // autoBwd / manualAdjoint / nonDiff / autoBwdThinWrapper
	std::string adjointEntry;   // diff == manualAdjoint / autoBwdThinWrapper 时必填，其余必须空
	std::string sourceAnchor;   // 逐字存在于 sourceModule 文本的唯一片段
	// 非可导纯数学 CPU 镜像锚（成对：要么都空、要么都非空；不改变既有 27 条形态）：
	//   mirrorModule = CPU 镜像模块（仓库相对路径，如 kdx/base/render_math/gtao_math.cppm）
	//   mirrorAnchor = 逐字存在于 mirrorModule 文本的唯一 CPU 函数定义签名片段
	std::string mirrorModule;
	std::string mirrorAnchor;
	std::string returnType;     // C++/glm 返回类型
	std::vector<SchemaMathOpParam> params;
	std::vector<std::string> boundaryOpIds;  // 可缺省 = 空
};

export struct Schema {
	std::vector<SchemaPushConst> pushConstants;
	std::vector<SchemaDescSlot> descriptorSlots;
	std::vector<SchemaVertexLayout> vertexLayouts;
	std::vector<SchemaConstant> constants;
	std::vector<SchemaEnum> enums;
	std::vector<SchemaMathOp> mathOps;
};

// 定长数组形态 "T[N]" 的拆解（★1-a2-i：cullPush.planes 在 schema 里写 "vec4[6]"）。
// 成功 = 填出元素类型名与元素数；N 必须是**无溢出**的十进制正整数。非数组形态、缺 `]`、
// 空/非数字/为 0 的 N 一律 false，调用方按「不可映射」报错——🔴 不静默退化成标量类型
// （退化的后果是生成的 C++ 字段比 shader 少 N−1 个元素，而布局 static_assert 照样过）。
// 刻意**不递归**解析多维数组：本项目 slang 侧零使用，递归只会把「写错形态」变成「看着能过」。
inline bool splitArrayAttrType(std::string_view type, std::string_view& outElem, uint32_t& outCount) {
	const size_t open = type.find('[');
	if (open == std::string_view::npos || type.size() < 4 || type.back() != ']')
		return false;
	const std::string_view digits = type.substr(open + 1, type.size() - open - 2);
	if (digits.empty() || digits.size() > 9)  // >9 位不可能是合法数组长度（按溢出防护砍掉）
		return false;
	uint32_t count = 0;
	for (const char ch : digits) {
		if (ch < '0' || ch > '9')
			return false;
		count = count * 10u + static_cast<uint32_t>(ch - '0');
	}
	if (count == 0)
		return false;
	outElem = type.substr(0, open);
	outCount = count;
	return true;
}

// 顶点属性类型的 packed 字节尺寸（C++/glm 约定：vec3=12B 等）。
// 未知类型返回 0，由校验方报错。
export inline uint32_t vertexAttrSize(std::string_view type) {
	if (type == "float") return 4;
	if (type == "vec2") return 8;
	if (type == "vec3") return 12;
	if (type == "vec4") return 16;
	if (type == "ivec2") return 8;
	if (type == "ivec3") return 12;
	if (type == "ivec4") return 16;
	// Phase 10 批 10.2a：整型标量属性（ObjectDraw.totalTriangles/vertexOffset）
	if (type == "int") return 4;
	if (type == "uint") return 4;
	// 定长数组形态 "T[N]"（★1-a2-i）：元素尺寸 × N，元素名仍走上面那张表
	std::string_view elem;
	uint32_t count = 0;
	if (splitArrayAttrType(type, elem, count)) {
		const uint32_t elemSize = vertexAttrSize(elem);
		return elemSize == 0 ? 0 : elemSize * count;
	}
	return 0;
}

// 标量/向量形态的映射表（"T[N]" 的**元素名**也走这张表，见 vertexAttrCppType）。
// 未知类型返回 nullptr。
inline const char* vertexAttrScalarCppType(std::string_view type) {
	if (type == "float") return "float";
	if (type == "vec2") return "glm::vec2";
	if (type == "vec3") return "glm::vec3";
	if (type == "vec4") return "glm::vec4";
	if (type == "ivec2") return "glm::ivec2";
	if (type == "ivec3") return "glm::ivec3";
	if (type == "ivec4") return "glm::ivec4";
	// Phase 10 批 10.2a：与 slang_reflect typeToCppType 的标量名对齐
	if (type == "int") return "int32_t";
	if (type == "uint") return "uint32_t";
	return nullptr;
}

// 顶点属性类型 → 生成代码中的 C++ 类型（未知/不可映射类型返回**空串**，由校验方报错）。
// 三种形态：标量/向量名（"float"/"vec4"/"uint"…）、定长数组 "T[N]"（★1-a2-i 的
// cullPush.planes 写 "vec4[6]"）、**嵌套契约 struct**（批 R §9.4：矩阵惯用法 ObjectMatrix
// 与灯数组 GpuLight 要作为字段嵌进别的契约 struct，schema 里直接写 struct 名，
// 数组形态写 "GpuLight[8]"）。
// 🔴 嵌套名字的合法判据**定死**：只有出现在本次 schema 的 vertexLayouts 名单里
// （contractStructs，调用方从 schema.vertexLayouts 构造）才算合法嵌套类型，否则仍返回
// 空串——拼错的名字必须失败，不能"看起来像个标识符就放行"。默认空集 = 调用方没传名单时
// 嵌套名一律不可映射（失败方向）。
// 数组分支产出的字符串与 slang_reflect.cppm::typeToCppType 的 Kind::Array 分支**逐字符
// 相同**——validateSlangVertexLayout 比的就是这两个字符串，两边各写一份格式 = 迟早漂，
// 改任一侧必须同步另一侧。
export inline std::string vertexAttrCppType(std::string_view type,
	const std::set<std::string>& contractStructs = {},
	const std::set<std::string>& enumNames = {}) {
	if (const char* scalar = vertexAttrScalarCppType(type))
		return scalar;
	if (contractStructs.contains(std::string(type)))
		return std::string(type);
	// 材质类别收敛刀 A：契约 enum 名（如 MaterialClass）与契约 struct 名同形态透传——
	// 合法判据 = 本 schema 的 enums 名单（enumNames），拼错的名字仍返回空串失败。
	if (enumNames.contains(std::string(type)))
		return std::string(type);
	std::string_view elem;
	uint32_t count = 0;
	if (!splitArrayAttrType(type, elem, count))
		return {};
	if (const char* elemType = vertexAttrScalarCppType(elem))
		return fmt::format("std::array<{}, {}>", elemType, count);
	if (contractStructs.contains(std::string(elem)))
		return fmt::format("std::array<{}, {}>", elem, count);
	if (enumNames.contains(std::string(elem)))
		return fmt::format("std::array<{}, {}>", elem, count);
	return {};
}

export inline bool has(const nlohmann::json& obj, std::string_view key) {
	return obj.contains(key);
}

export inline const char* getString(const nlohmann::json& obj, std::string_view key) {
	if (!has(obj, key)) return nullptr;
	return obj[key].get_ref<const std::string&>().c_str();
}

// ─── Lua → nlohmann::json 通用转换（reflection_tool render 的 --lua 入口）──────────
//
// 为什么要有它：`render` 子命令只吃 JSON，而项目的 schema 一律是 Lua（*_schema.lua /
// configs/*.lua，用户拍板「全局风格统一」）。本函数是那两处扩展里的第一处——**扩既有件**，
// 不是新造机制：沙箱、读取路径、报错出口全部照抄下面的 loadSchema。
//
// 🔴 沙箱不是防攻击（schema 是仓库内文件），是让「在 schema 里写函数 / 读环境」这种形态
// **当场报错而不是静默生效**：配置 VM 只装 Lib::None（无 IO / 无 require），而函数 /
// userdata / 协程值本身转不出 JSON ⟹ 下面必须**抛**，绝不许转成 null 或空串（静默降级
// 会让"schema 里写了个函数"变成"该字段读起来是空的"，那是最难归因的一类错）。
//
// 数字：Lua 区分整数与浮点；这里按「值本身是整值」归一为整数（timeout_ms = 2000 必须
// 渲染成 `2000` 而不是 `2000.0`，否则模板产出的 C++ 字面量带小数点、`uint32_t` 字段
// 当场编不过）。
//
// 表：键全为 0..n-1 连续整数 → JSON 数组；全为字符串 → JSON 对象；混合/非连续/其它键类型
// → 抛（JSON 表达不了，静默挑一种 = 给下游一份看起来正常的错形状）。🔴 0-based 是
// luacpp 方言的数组口径，与旧 sol2 的 1..n 不同。

/** 递归深度上限（自引用表的最便宜防线；schema 实际深度 ≤4，留足余量）。 */
inline constexpr int kLuaJsonMaxDepth = 32;

export nlohmann::json luaValueToJson(const lua::embed::LuaValue& value, std::string_view where,
	int depth);

/** 一个 Lua 表 → 数组或对象（判据见 luaValueToJson 的注释）。 */
inline nlohmann::json luaTableToJson(const lua::embed::LuaTable& table, std::string_view where,
	int depth) {
	if (depth > kLuaJsonMaxDepth)
		throw std::runtime_error(fmt::format(
			"{}: 嵌套深度超过 {}——自引用表或写错了层级", where, kLuaJsonMaxDepth));

	const std::vector<std::pair<lua::embed::LuaValue, lua::embed::LuaValue>> items = table.entries();
	if (items.empty())
		return nlohmann::json::object();  // 空表按对象出（nlohmann 的默认形态）

	const bool allInteger = std::ranges::all_of(items, [](const auto& kv) {
		const auto kind = kv.first.kind();
		const std::optional<double> num = kv.first.as_number();
		return (kind == lua::embed::LuaValue::Kind::Integer
			|| kind == lua::embed::LuaValue::Kind::Number)
		    && num && *num == std::floor(*num);
	});
	const bool allString = std::ranges::all_of(items, [](const auto& kv) {
		return kv.first.kind() == lua::embed::LuaValue::Kind::String;
	});
	if (!allInteger && !allString)
		throw std::runtime_error(fmt::format(
			"{}: 表里混了不同形态的键（整数键与字符串键不能同表——JSON 表达不了）", where));

	if (allString) {
		nlohmann::json out = nlohmann::json::object();
		for (const auto& [key, val] : items) {
			const std::string name = key.as_string().value_or(std::string{});
			out[name] = luaValueToJson(val, fmt::format("{}[{}]", where, name), depth + 1);
		}
		return out;
	}

	std::vector<std::pair<double, const lua::embed::LuaValue*>> keys;
	keys.reserve(items.size());
	for (const auto& [key, val] : items)
		keys.emplace_back(key.as_number().value_or(0.0), &val);
	std::ranges::sort(keys, {}, &std::pair<double, const lua::embed::LuaValue*>::first);
	for (size_t i = 0; i < keys.size(); ++i)
		if (keys[i].first != static_cast<double>(i))
			throw std::runtime_error(fmt::format(
				"{}: 整数键必须是 0..n-1 连续（第 {} 个键是 {:g}）——"
				"稀疏数组/非 0 基下标在 JSON 里没有对应形态",
				where, i, keys[i].first));
	nlohmann::json out = nlohmann::json::array();
	for (const auto& [number, val] : keys)
		out.push_back(luaValueToJson(*val, fmt::format("{}[{:g}]", where, number), depth + 1));
	return out;
}

export nlohmann::json luaValueToJson(const lua::embed::LuaValue& value, std::string_view where,
	int depth) {
	switch (value.kind()) {
		case lua::embed::LuaValue::Kind::Nil: return nullptr;
		case lua::embed::LuaValue::Kind::Boolean: return value.as_bool().value_or(false);
		case lua::embed::LuaValue::Kind::Integer:
			return static_cast<int64_t>(value.as_int().value_or(0));
		case lua::embed::LuaValue::Kind::Number: {
			const double num = value.as_number().value_or(0.0);
			if (num == std::floor(num) && std::abs(num) < 9.0e15)
				return static_cast<int64_t>(num);  // 整值归一（见函数头注释）
			return num;
		}
		case lua::embed::LuaValue::Kind::String:
			return value.as_string().value_or(std::string{});
		case lua::embed::LuaValue::Kind::Table:
			return luaTableToJson(*value.as_table(), where, depth);
		// 🔴 这三类一律抛：转成 null/空串 = 「schema 里写了函数」静默变成「该字段是空的」
		case lua::embed::LuaValue::Kind::Function:
			throw std::runtime_error(fmt::format(
				"{}: schema 里写了函数值——能力清单是数据，不是代码（沙箱纪律：函数不落地）", where));
		case lua::embed::LuaValue::Kind::Other:
			throw std::runtime_error(fmt::format(
				"{}: schema 里写了无法转成 JSON 的 Lua 值（userdata / 协程 / 未知类型）", where));
	}
	throw std::runtime_error(fmt::format("{}: 无法转成 JSON 的 Lua 值", where));
}

namespace {

/** 读一份 Lua 源文件（读不到 = 抛；schema_loader 的失败口径是炸，不回落）。 */
std::string readLuaSource(const std::filesystem::path& path) {
	std::ifstream in(path);
	if (!in.is_open())
		throw std::runtime_error(fmt::format("Failed to load Lua: {}: cannot open file",
			path.string()));
	std::string source;
	char buffer[4096];
	while (in.read(buffer, sizeof buffer) || in.gcount() > 0)
		source.append(buffer, static_cast<std::size_t>(in.gcount()));
	return source;
}

}  // namespace

/**
 * 读一份 Lua 文件并把它的返回值转成 `nlohmann::json`（`render --lua` 的输入面）。
 * @param luaPath 相对仓库根的 Lua 文件路径
 * @return 根表的 JSON 形态
 * @throw std::runtime_error 读不到 / 根不是表 / 含函数等不可转换值 / 键形态非法
 */
export nlohmann::json loadLuaToJson(const std::filesystem::path& luaPath) {
	const std::string source = readLuaSource(luaPath);
	const std::string path = luaPath.string();
	lua::embed::State state{lua::embed::Lib::None};
	state.set_header_policy([](std::string_view,
		const lua::header::Header& hdr) -> std::optional<std::string> {
		const auto role = parseLuaRoleTokens(hdr.roles);
		if (role && role->form == LuaRoleForm::schema
			&& (role->domain == LuaRoleDomain::shader || role->domain == LuaRoleDomain::rpc))
			return std::nullopt;
		return "render --lua expects --!role schema shader or schema rpc";
	});
	auto result = state.run_values(source, path);
	if (!result.outcome.ok)
		throw std::runtime_error(fmt::format("Failed to load Lua: {}: {}", path,
			result.outcome.message));
	if (result.values.empty())
		throw std::runtime_error(fmt::format(
			"{}: 没有返回值（schema 文件必须 `return {{ … }}`）", path));
	const lua::embed::LuaValue& root = result.values.front();
	if (!root.is_table())
		throw std::runtime_error(fmt::format(
			"{}: 根不是表（实际是 {}）——schema 文件必须 `return {{ … }}`", path,
			static_cast<int>(root.kind())));
	return luaTableToJson(*root.as_table(), path, 0);
}

export Schema loadSchema(const std::filesystem::path& luaPath) {
	const std::string source = readLuaSource(luaPath);
	const std::string path = luaPath.string();
	lua::embed::State state{lua::embed::Lib::None};
	state.set_header_policy([](std::string_view,
		const lua::header::Header& hdr) -> std::optional<std::string> {
		return luaRoleMismatchReason(kLuaRoleSchemaShader, hdr.roles);
	});
	auto result = state.run_values(source, path);
	if (!result.outcome.ok)
		throw std::runtime_error(fmt::format("Failed to load schema: {}: {}", path,
			result.outcome.message));
	if (result.values.empty() || !result.values.front().is_table())
		throw std::runtime_error(fmt::format("Failed to load schema: {}: 根不是表", path));
	const lua::embed::LuaTable rootTable = *result.values.front().as_table();

	Schema schema;

	if (const auto pcArray = rootTable.get("pushConstants").as_table()) {
		for (std::size_t i = 0; i < pcArray->length(); ++i) {
			const auto pcItem = pcArray->get(static_cast<std::int64_t>(i)).as_table();
			if (!pcItem)
				throw std::runtime_error(fmt::format("{}: pushConstants[{}] 不是表", path, i));
			SchemaPushConst pc;
			if (const auto name = pcItem->get("name").as_string())
				pc.name = *name;

			if (const auto fieldsArray = pcItem->get("fields").as_table()) {
				for (std::size_t fi = 0; fi < fieldsArray->length(); ++fi) {
					const auto fObj = fieldsArray->get(static_cast<std::int64_t>(fi)).as_table();
					if (!fObj)
						throw std::runtime_error(fmt::format(
							"{}: pushConstants[{}].fields[{}] 不是表", path, i, fi));
					SchemaField f;
					if (const auto fname = fObj->get("name").as_string())
						f.name = *fname;
					if (const auto ftype = fObj->get("type").as_string())
						f.type = *ftype;
					if (const auto rc = fObj->get("rowCount").as_int())
						f.rowCount = static_cast<int>(*rc);
					if (const auto cc = fObj->get("columnCount").as_int())
						f.columnCount = static_cast<int>(*cc);
					pc.fields.push_back(std::move(f));
				}
			}
			schema.pushConstants.push_back(std::move(pc));
		}
	}

	if (const auto dsArray = rootTable.get("descriptorSlots").as_table()) {
		for (std::size_t i = 0; i < dsArray->length(); ++i) {
			const auto dsItem = dsArray->get(static_cast<std::int64_t>(i)).as_table();
			if (!dsItem)
				throw std::runtime_error(fmt::format("{}: descriptorSlots[{}] 不是表", path, i));
			SchemaDescSlot ds;
			if (const auto name = dsItem->get("name").as_string())
				ds.name = *name;
			if (const auto idx = dsItem->get("index").as_int())
				ds.index = static_cast<int>(*idx);
			if (const auto shape = dsItem->get("shape").as_string())
				ds.shape = *shape;
			if (const auto hs = dsItem->get("heapSlotOffset").as_int())
				ds.heapSlotOffset = static_cast<int>(*hs);
			if (const auto cppName = dsItem->get("cppName").as_string())
				ds.cppName = *cppName;
			schema.descriptorSlots.push_back(std::move(ds));
		}
	}

	if (const auto vlArray = rootTable.get("vertexLayouts").as_table()) {
		for (std::size_t i = 0; i < vlArray->length(); ++i) {
			const auto vlItem = vlArray->get(static_cast<std::int64_t>(i)).as_table();
			if (!vlItem)
				throw std::runtime_error(fmt::format("{}: vertexLayouts[{}] 不是表", path, i));
			SchemaVertexLayout vl;
			if (const auto name = vlItem->get("name").as_string())
				vl.name = *name;
			if (const auto stride = vlItem->get("stride").as_int())
				vl.stride = static_cast<uint32_t>(*stride);
			if (const auto attrsArray = vlItem->get("attributes").as_table()) {
				for (std::size_t ai = 0; ai < attrsArray->length(); ++ai) {
					const auto attrObj = attrsArray->get(static_cast<std::int64_t>(ai)).as_table();
					if (!attrObj)
						throw std::runtime_error(fmt::format(
							"{}: vertexLayouts[{}].attributes[{}] 不是表", path, i, ai));
					SchemaVertexAttr attr;
					if (const auto aname = attrObj->get("name").as_string())
						attr.name = *aname;
					if (const auto atype = attrObj->get("type").as_string())
						attr.type = *atype;
					if (const auto aoff = attrObj->get("offset").as_int())
						attr.offset = static_cast<uint32_t>(*aoff);
					vl.attributes.push_back(std::move(attr));
				}
			}
			schema.vertexLayouts.push_back(std::move(vl));
		}
	}

	if (const auto ctArray = rootTable.get("constants").as_table()) {
		for (std::size_t i = 0; i < ctArray->length(); ++i) {
			const auto ctItem = ctArray->get(static_cast<std::int64_t>(i)).as_table();
			if (!ctItem)
				throw std::runtime_error(fmt::format("{}: constants[{}] 不是表", path, i));
			SchemaConstant ct;
			if (const auto ctName = ctItem->get("name").as_string())
				ct.name = *ctName;
			if (const auto ctValue = ctItem->get("value").as_int())
				ct.value = static_cast<uint32_t>(*ctValue);
			schema.constants.push_back(std::move(ct));
		}
	}

	// enums（材质类别收敛刀 A）：name = enum class 名，cases = 有序数组 {name, value}。
	// case 值由 schema 声明 = C++ 侧真相源；shader 侧 static const uint 锚点靠反射面 3 对账。
	if (const auto enArray = rootTable.get("enums").as_table()) {
		for (std::size_t i = 0; i < enArray->length(); ++i) {
			const auto enItem = enArray->get(static_cast<std::int64_t>(i)).as_table();
			if (!enItem)
				throw std::runtime_error(fmt::format("{}: enums[{}] 不是表", path, i));
			SchemaEnum se;
			if (const auto nm = enItem->get("name").as_string())
				se.name = *nm;
			if (const auto casesArr = enItem->get("cases").as_table()) {
				for (std::size_t ci = 0; ci < casesArr->length(); ++ci) {
					const auto c = casesArr->get(static_cast<std::int64_t>(ci)).as_table();
					if (!c)
						throw std::runtime_error(fmt::format("{}: enums[{}].cases[{}] 不是表", path, i, ci));
					std::string cn;
					uint32_t cv = 0;
					if (const auto n = c->get("name").as_string()) cn = *n;
					if (const auto v = c->get("value").as_int()) cv = static_cast<uint32_t>(*v);
					se.cases.emplace_back(std::move(cn), cv);
				}
			}
			schema.enums.push_back(std::move(se));
		}
	}

	// mathOps（阶段 1 第 4 小步）：自由函数签名校验清单。缺省 = 空（不影响既有 16 份 schema）；
	// 形态不合法一律抛（带 schema 路径 + 下标），不静默产出一份看起来正常的清单。
	const lua::embed::LuaValue mathOpsValue = rootTable.get("mathOps");
	if (!mathOpsValue.is_nil() && !mathOpsValue.is_table())
		throw std::runtime_error(fmt::format("{}: mathOps 不是数组（不是表）", path));
	if (const auto moArray = mathOpsValue.as_table()) {
		for (std::size_t i = 0; i < moArray->length(); ++i) {
			const auto moItem = moArray->get(static_cast<std::int64_t>(i)).as_table();
			if (!moItem)
				throw std::runtime_error(fmt::format("{}: mathOps[{}] 不是表", path, i));
			SchemaMathOp mo;
			if (const auto nm = moItem->get("name").as_string())
				mo.name = *nm;
			if (const auto v = moItem->get("passState").as_string())
				mo.passState = *v;
			if (const auto v = moItem->get("sourceModule").as_string())
				mo.sourceModule = *v;
			if (const auto v = moItem->get("entry").as_string())
				mo.entry = *v;
			if (const auto v = moItem->get("diff").as_string())
				mo.diff = *v;
			if (const auto v = moItem->get("adjointEntry").as_string())
				mo.adjointEntry = *v;
			if (const auto v = moItem->get("sourceAnchor").as_string())
				mo.sourceAnchor = *v;
			if (const auto v = moItem->get("mirrorModule").as_string())
				mo.mirrorModule = *v;
			if (const auto v = moItem->get("mirrorAnchor").as_string())
				mo.mirrorAnchor = *v;
			if (const auto v = moItem->get("returnType").as_string())
				mo.returnType = *v;
			const lua::embed::LuaValue paramsValue = moItem->get("params");
			if (!paramsValue.is_nil() && !paramsValue.is_table())
				throw std::runtime_error(fmt::format(
					"{}: mathOps[{}].params 不是数组（不是表）", path, i));
			if (const auto pa = paramsValue.as_table()) {
				for (std::size_t pi = 0; pi < pa->length(); ++pi) {
					const auto pObj = pa->get(static_cast<std::int64_t>(pi)).as_table();
					if (!pObj)
						throw std::runtime_error(fmt::format(
							"{}: mathOps[{}].params[{}] 不是表", path, i, pi));
					SchemaMathOpParam p;
					if (const auto pn = pObj->get("name").as_string())
						p.name = *pn;
					if (const auto pt = pObj->get("type").as_string())
						p.type = *pt;
					mo.params.push_back(std::move(p));
				}
			}
			const lua::embed::LuaValue boValue = moItem->get("boundaryOpIds");
			if (!boValue.is_nil() && !boValue.is_table())
				throw std::runtime_error(fmt::format(
					"{}: mathOps[{}].boundaryOpIds 不是数组（不是表）", path, i));
			if (const auto bo = boValue.as_table()) {
				for (std::size_t bi = 0; bi < bo->length(); ++bi) {
					const auto bStr = bo->get(static_cast<std::int64_t>(bi)).as_string();
					if (!bStr)
						throw std::runtime_error(fmt::format(
							"{}: mathOps[{}].boundaryOpIds[{}] 不是字符串", path, i, bi));
					mo.boundaryOpIds.push_back(*bStr);
				}
			}
			schema.mathOps.push_back(std::move(mo));
		}
	}

	return schema;
}

}  // namespace Knodax
