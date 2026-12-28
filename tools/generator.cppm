module;

#include <inja/inja.hpp>
#include <nlohmann/json.hpp>
#include <fmt/format.h>

export module generator;

import kdxstd;
import kdxlogger;
import schema_loader;
#ifdef KDX_TOOLS_WITH_SLANG
import slang_reflect;  // 债-25：Slang C API 面——库缺失时本模块不登记（tools/CMakeLists.txt）
#endif

namespace Knodax {

// Scalar block layout 的 size/alignment 查询表（C/C++ 自然布局规则）：
// 用于给生成的 C++ 结构体计算字段偏移并校验总尺寸。
// 本项目所有 shader 经 -fvk-use-scalar-layout 编译（CMake 统一策略，见
// kdx/CMakeLists.txt 头注释），push constant 用 scalar 布局——
// 与 C 自然布局一致（所有类型对齐 4），故生成的 C++ struct（glm 自然对齐 4）
// 与 shader 逐字段偏移天然吻合，无需 padding 字段（DrawArgs = 96B，无 _padN）。
// standardLayoutInfo 的对齐恒为 4（scalar 对齐）；offset 计算/尾 padding 逻辑保留
// 作结构校验（scalar 下不会触发，若触发 = 布局假设被破坏，static_assert 兜底）。
// 注意：若某日取消 scalar 策略改回 GLSL 标准布局（vec4 对齐 16 / vec2 对齐 8），
// 本表与 padding 逻辑须同步改回（历史版本见 git：standardLayoutInfo 原为标准布局表）。
static bool standardLayoutInfo(const std::string& cppType, size_t& outSize, size_t& outAlign) {
	// scalar 布局：所有类型对齐 4（C 自然对齐）
	outAlign = 4;
	if (cppType == "float" || cppType == "int32_t" || cppType == "uint32_t") {
		outSize = 4;
		return true;
	}
	if (cppType == "glm::vec2" || cppType == "glm::ivec2") {
		outSize = 8;
		return true;
	}
	if (cppType == "glm::vec3" || cppType == "glm::ivec3") {
		outSize = 12;
		return true;
	}
	if (cppType == "glm::vec4" || cppType == "glm::ivec4") {
		outSize = 16;
		return true;
	}
	if (cppType == "glm::mat2") {
		outSize = 16;
		return true;
	}
	if (cppType == "glm::mat3") {
		outSize = 32;
		return true;
	}
	if (cppType == "glm::mat4") {
		outSize = 64;
		return true;
	}
	return false;
}

static std::string toCppType(const nlohmann::json& fieldType) {
	if (!has(fieldType, "kind")) return "void";
	const char* kind = getString(fieldType, "kind");
	if (!kind) return "void";

	if (std::strcmp(kind, "matrix") == 0) {
		int rc = has(fieldType, "rowCount") ? fieldType["rowCount"].get<int>() : 0;
		int cc = has(fieldType, "columnCount") ? fieldType["columnCount"].get<int>() : 0;
		if (rc == cc) {
			return fmt::format("glm::mat{}", rc);
		}
		return fmt::format("glm::mat{}x{}", rc, cc);
	}
	if (std::strcmp(kind, "vector") == 0) {
		int dim = has(fieldType, "elementCount") ? fieldType["elementCount"].get<int>() : 0;
		const nlohmann::json& elem = fieldType["elementType"];
		const char* st = has(elem, "scalarType") ? getString(elem, "scalarType") : "float32";
		std::string prefix;
		if (std::strcmp(st, "int32") == 0) prefix = "i";
		if (std::strcmp(st, "uint32") == 0) prefix = "u";
		return fmt::format("glm::{}vec{}", prefix, dim);
	}
	if (std::strcmp(kind, "scalar") == 0) {
		const char* st = has(fieldType, "scalarType") ? getString(fieldType, "scalarType") : "float32";
		if (std::strcmp(st, "float32") == 0) return "float";
		if (std::strcmp(st, "int32") == 0) return "int32_t";
		if (std::strcmp(st, "uint32") == 0) return "uint32_t";
		if (std::strcmp(st, "bool") == 0) return "bool";
	}
	return "void";
}

// 返回 nullopt = 致命校验失败（布局漂移/类型不可映射），调用方必须中止（exit 1）。
// 逐字段校验真值 = 反射 JSON 的 binding.offset/binding.size（slangc 按其实际所用
// flag 计算的偏移——即"shader 端真实布局"）：与 standardLayoutInfo 计算值交叉比对，
// 不等 = scalar flag 策略被破坏（如某处 slangc 调用丢 -fvk-use-scalar-layout）或
// 布局表失同步。旧实现只用总尺寸 static_assert 兜底：SPV 侧单点丢 flag 时总尺寸
// 恰好一致的场景（字段调换 + padding 抵消）零检测，此处逐字段堵死。
export std::optional<std::string> generateCppm(const nlohmann::json& reflection,
	const Schema& schema,
	const std::string& templatePath,
	const std::string& moduleName) {
	auto* logger = KDXLogger::getInstance();
	logger->debug("Generating .cppm module '{}' from template '{}'", moduleName, templatePath);

	nlohmann::json data;
	data["module_name"] = moduleName;
	data["structs"] = nlohmann::json::array();
	data["slots"] = nlohmann::json::array();
	data["constants"] = nlohmann::json::array();

	auto& params = reflection["parameters"];
	std::set<std::string> emittedStructs;
	bool fatal = false;

	for (const auto& p : params) {
		if (!has(p, "name") || !has(p, "binding") || !has(p, "type")) continue;
		std::string name = p["name"];
		const nlohmann::json& binding = p["binding"];
		const char* kind = getString(binding, "kind");
		if (!kind) continue;

		if (std::strcmp(kind, "pushConstantBuffer") == 0) {
			const nlohmann::json& type = p["type"];
			const nlohmann::json* elemType = nullptr;
			if (has(type, "elementType")) elemType = &type["elementType"];
			if (!elemType || !has(*elemType, "name")) continue;

			std::string structName = (*elemType)["name"].get<std::string>();
			if (emittedStructs.count(structName)) continue;
			emittedStructs.insert(structName);

			size_t totalSize = 0;
			if (has(type, "elementVarLayout") &&
				has(type["elementVarLayout"], "binding") &&
				has(type["elementVarLayout"]["binding"], "size")) {
				totalSize = type["elementVarLayout"]["binding"]["size"].get<size_t>();
			} else if (has(type, "containerVarLayout") &&
					   has(type["containerVarLayout"], "binding") &&
					   has(type["containerVarLayout"]["binding"], "size")) {
				totalSize = type["containerVarLayout"]["binding"]["size"].get<size_t>();
			}

			nlohmann::json structObj;
			structObj["name"] = structName;
			structObj["fields"] = nlohmann::json::array();
			structObj["size"] = totalSize;

			if (has(*elemType, "fields")) {
				const nlohmann::json& fields = (*elemType)["fields"];
				// 逐字段双端校验：反射 binding.offset/size（slangc 按其实际 flag 算的
				// 真值）vs standardLayoutInfo 计算值。真值缺失（老版反射 JSON）时跳过
				// 比对仅生成（向后兼容），存在则必须一致，否则致命（flag/表漂移）。
				size_t cursor = 0;
				size_t structAlign = 4;
				int padCount = 0;
				for (const auto& f : fields) {
					if (!has(f, "name") || !has(f, "type")) continue;
					const std::string cppType = toCppType(f["type"]);
					size_t fieldSize = 0, fieldAlign = 0;
					if (!standardLayoutInfo(cppType, fieldSize, fieldAlign)) {
						logger->error("[FAIL] {} field '{}' has unmappable type '{}'", structName, f["name"].get<std::string>(), cppType);
						fatal = true;
						continue;
					}
					const size_t offset = (cursor + fieldAlign - 1) / fieldAlign * fieldAlign;
					if (offset > cursor) {
						// padding 用 uint8_t 数组（对齐 1，任意字节数，不会引入额外 padding）
						nlohmann::json padObj;
						padObj["name"] = fmt::format("_pad{}[{}]", padCount++, offset - cursor);
						padObj["cpp_type"] = "uint8_t";
						padObj["offset"] = nullptr;  // 模板真值判断用（无反射真值）
						structObj["fields"].push_back(padObj);
						cursor = offset;
					}
					nlohmann::json fieldObj;
					fieldObj["name"] = f["name"].get<std::string>();
					fieldObj["cpp_type"] = cppType;
					fieldObj["offset"] = nullptr;  // 恒输出（模板真值判断；老版反射 JSON 无 binding.offset）
					// 反射真值存在则逐字段交叉校验 + 钉进生成物（offsetof static_assert）
					if (has(f, "binding") && has(f["binding"], "offset")) {
						const size_t reflOffset = f["binding"]["offset"].get<size_t>();
						if (reflOffset != offset) {
							logger->error("[FAIL] {} field '{}': computed offset {} != reflection offset {} "
								"(scalar layout flag mismatch between reflection and layout table?)",
								structName, f["name"].get<std::string>(), offset, reflOffset);
							fatal = true;
						}
						if (has(f["binding"], "size") &&
							f["binding"]["size"].get<size_t>() != fieldSize) {
							logger->error("[FAIL] {} field '{}': computed size {} != reflection size {}",
								structName, f["name"].get<std::string>(), fieldSize,
								f["binding"]["size"].get<size_t>());
							fatal = true;
						}
						fieldObj["offset"] = reflOffset;
					}
					structObj["fields"].push_back(fieldObj);
					cursor += fieldSize;
					structAlign = std::max(structAlign, fieldAlign);
				}
				// 总尺寸向上取整到结构体对齐（标准布局规则）。尾 padding 用 uint8_t 数组
				// 填精确字节差（对齐 1，不引入额外 padding）——glm 的自然对齐是 4，
				// 单个 uint32_t 只填 4B：C++ sizeof 按自然对齐 4 上取整，差 >4B 时
				// 与反射总尺寸不符（如 DrawArgs 112B：cursor 104 需 8B 尾 padding）。
				if (totalSize > 0) {
					const size_t padded = (cursor + structAlign - 1) / structAlign * structAlign;
					if (padded > cursor) {
						nlohmann::json padObj;
						padObj["name"] = fmt::format("_pad{}[{}]", padCount++, padded - cursor);
						padObj["cpp_type"] = "uint8_t";
						padObj["offset"] = nullptr;  // 模板真值判断用（无反射真值）
						structObj["fields"].push_back(padObj);
					}
					if (padded != totalSize) {
						logger->error("[FAIL] {} standard layout size {} != reflection size {}", structName, padded, totalSize);
						fatal = true;
					}
				}
			}

			data["structs"].push_back(structObj);
			logger->debug("Generated struct '{}' with {} fields, size={}", structName, structObj["fields"].size(), totalSize);

		} else if (std::strcmp(kind, "descriptorTableSlot") == 0) {
			for (const auto& ds : schema.descriptorSlots) {
				if (ds.name == name) {
					// 运行时槽（无 heapSlotOffset，如 Phase 3 纹理/采样器）不生成 C++ 常量
					if (ds.heapSlotOffset >= 0) {
						nlohmann::json slotObj;
						slotObj["cpp_name"] = ds.cppName;
						slotObj["heap_slot_offset"] = ds.heapSlotOffset;
						data["slots"].push_back(slotObj);
						logger->debug("Generated slot '{}' -> {} = {}", name, ds.cppName, ds.heapSlotOffset);
					} else {
						logger->debug("Slot '{}' is runtime-allocated (no constant generated)", name);
					}
					break;
				}
			}
		}
	}

	// vertexLayouts：反射端无对应数据，直接由 schema 声明生成（契约 source of truth）。
	// 生成的结构体按 packed 布局声明，模板中 static_assert(sizeof == stride) 兜底。
	for (const auto& vl : schema.vertexLayouts) {
		if (vl.name.empty()) continue;
		nlohmann::json structObj;
		structObj["name"] = vl.name;
		structObj["fields"] = nlohmann::json::array();
		structObj["size"] = vl.stride;
			for (const auto& attr : vl.attributes) {
				const std::string cppType = vertexAttrCppType(attr.type);
				if (cppType.empty()) continue;
				nlohmann::json fieldObj;
				fieldObj["name"] = attr.name;
				fieldObj["cpp_type"] = cppType;
				fieldObj["offset"] = nullptr;  // 顶点布局无反射端真值（schema 声明），仅总尺寸 static_assert
				structObj["fields"].push_back(fieldObj);
			}
		data["structs"].push_back(structObj);
		logger->debug("Generated vertex struct '{}' with {} fields, stride={}", vl.name, structObj["fields"].size(), vl.stride);
	}

	// constants：反射端无对应数据，直接由 schema 声明生成（契约 source of truth）。
	for (const auto& ct : schema.constants) {
		if (ct.name.empty()) continue;
		nlohmann::json constObj;
		constObj["cpp_name"] = ct.name;
		constObj["value"] = ct.value;
		data["constants"].push_back(constObj);
		logger->debug("Generated constant '{}' = {}", ct.name, ct.value);
	}

	if (fatal) {
		logger->error("Generation aborted: layout validation failed (see [FAIL] entries above)");
		return std::nullopt;
	}

	inja::Environment env;
	std::string result = env.render_file(templatePath, data);
	logger->debug("inja template rendered, {} bytes", result.size());
	return result;
}

/**
 * `cpp_escape` 模板回调：把一份**原始**文本转成可放进 C++ 双引号字面量的内容。
 *
 * 为什么要有它：模板此前只会把 schema 里的字符串**原样**写进 `"…"`，于是清单文件必须自带
 * 一条「不许含 `"` 与 `\`」的口径（`kdx/rpc_schema.lua` 头部就写着）——写进去生成物编不过
 * （构建期红，不是静默错，这条没错），但它把「文案里能不能有引号」变成了**人记得住的规矩**。
 * RPC 的错误文案是行为契约的一部分（`tests/test_burst_protocol.cppm` 逐条钉），而现成的文案里
 * 就有 `mode must be "trackball" or "fps"` 这种带引号的串 ⟹ 与其给契约文案开一条"必须改写"的
 * 例外，不如让转义这一步机器化。
 *
 * 只转 `\`、`"`、换行/回车/制表符（生成物里唯一可能出现的控制字符）；其余字节原样出，
 * 中文文案因此保持可读。
 * @param raw 原始文本（JSON 字符串）
 * @return 转义后的内容（**不含**外层引号）
 */
inline std::string cppEscape(std::string_view raw) {
	std::string out;
	out.reserve(raw.size() + 8);
	for (const char ch : raw) {
		switch (ch) {
		case '\\': out += "\\\\"; break;
		case '"': out += "\\\""; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default: out.push_back(ch); break;
		}
	}
	return out;
}

/**
 * 渲染一份 inja 模板（数据 → 文本）。所有 `render` 子命令的产物都出自这里。
 * 注册的回调：`cpp_escape(s)`（见 `cppEscape`）。
 * @param data 模板数据（schema 的 JSON 形态）
 * @param templatePath 模板文件路径
 * @return 渲染结果
 */
export std::string renderTemplate(const nlohmann::json& data,
	const std::string& templatePath) {
	auto* logger = KDXLogger::getInstance();
	logger->debug("Rendering template '{}'", templatePath);
	inja::Environment env;
	// 🔴 关掉 inja 的**行语句**（默认 `##` 开头 = 模板指令）。本仓模板里唯一会撞上它的是
	// markdown 产物（rpc_schema_md.inja 的 `## 标题`——行首 `##` 会被当语句解析，报
	// "expected statement"）。没有任何模板用行语句写指令（要用早该红过），关掉只会解禁
	// 行首 `##`，不会改变既有模板的渲染结果。
	env.set_line_statement("");
	env.add_callback("cpp_escape", 1, [](inja::Arguments& args) -> nlohmann::json {
		return cppEscape(args.at(0)->get<std::string>());
	});
	return env.render_file(templatePath, data);
}

// ─── Slang C API 反射生成（替代 JSON 中间层，见 git:docs/archive/slang_api_reflection_research.md）───
// 交叉校验：API 实查布局（编译器真值）vs schema 声明（期望值）。不等 = 漂移，致命。
// 债-25：整段住 KDX_TOOLS_WITH_SLANG 条件编译面（Slang C API 库缺失时 slang_reflect
// 不登记，本段随之退出——validate/generate/render 三个 JSON 子命令不受影响）。
#ifdef KDX_TOOLS_WITH_SLANG

// vertexLayout 交叉校验：size==stride + 逐属性 name/offset/cppType 一致。
// contractStructs = 本次 schema 的 vertexLayouts 名单（嵌套契约 struct 名的合法判据，
// 见 schema_loader.cppm::vertexAttrCppType）——嵌套字段**不跳过**：f.cppType（反射直出的
// struct 名）与期望（同名）走同一条逐字段比对，批 R 的嵌套支持靠这条天然覆盖。
export bool validateSlangVertexLayout(const SlangStruct& api, const SchemaVertexLayout& vl,
	const std::set<std::string>& contractStructs = {},
	const std::set<std::string>& enumNames = {}) {
	auto* logger = KDXLogger::getInstance();
	if (api.name != vl.name) {
		logger->error("[FAIL] vertexLayout '{}': API struct name '{}'", vl.name, api.name);
		return false;
	}
	if (api.size != vl.stride) {
		logger->error("[FAIL] vertexLayout '{}': API size {} != schema stride {}", vl.name, api.size, vl.stride);
		return false;
	}
	if (api.fields.size() != vl.attributes.size()) {
		logger->error("[FAIL] vertexLayout '{}': API field count {} != schema attribute count {}",
			vl.name, api.fields.size(), vl.attributes.size());
		return false;
	}
	for (size_t i = 0; i < vl.attributes.size(); i++) {
		const auto& attr = vl.attributes[i];
		const std::string expected = vertexAttrCppType(attr.type, contractStructs, enumNames);
		if (expected.empty()) {
			logger->error("[FAIL] vertexLayout '{}' attr '{}': unmappable schema type '{}' "
				"(嵌套契约 struct 名必须出现在本 schema 的 vertexLayouts 名单里，enum 名必须在 enums 名单里)",
				vl.name, attr.name, attr.type);
			return false;
		}
		const auto& f = api.fields[i];
		if (f.name != attr.name || f.offset != attr.offset || f.cppType != expected) {
			logger->error(
				"[FAIL] vertexLayout '{}' attr[{}]: API ({} off={} type={}) != schema ({} off={} type={})",
				vl.name, i, f.name, f.offset, f.cppType, attr.name, attr.offset, expected);
			return false;
		}
	}
	return true;
}

// push constant 交叉校验：字段名集合一致（偏移/尺寸取 API 真值，不校验 schema 侧偏移）
export bool validateSlangPushConst(const SlangStruct& api, const SchemaPushConst& pc) {
	auto* logger = KDXLogger::getInstance();
	if (api.fields.size() != pc.fields.size()) {
		logger->error("[FAIL] pushConst '{}': API field count {} != schema field count {}",
			pc.name, api.fields.size(), pc.fields.size());
		return false;
	}
	for (const auto& sf : pc.fields) {
		bool found = false;
		for (const auto& af : api.fields) {
			if (af.name == sf.name) { found = true; break; }
		}
		if (!found) {
			logger->error("[FAIL] pushConst '{}': schema field '{}' not in API struct '{}'",
				pc.name, sf.name, api.name);
			return false;
		}
	}
	return true;
}

// 从字段 cppType 字符串提取**契约 struct 依赖名**（批 R 发射顺序校验用）：
// "std::array<X, N>" 取 X（与 typeToCppType/vertexAttrCppType 的数组格式同源），裸名取
// 自身；带 "::" 的限定名（glm::vec4 等）返回空串——契约 struct 名 = shader struct 名，
// 恒无命名空间限定，命中限定名必非依赖。是否真是依赖由调用方对照 vertexLayouts 名单判。
static std::string contractDepOfCppType(const std::string& cppType) {
	constexpr std::string_view arrPrefix = "std::array<";
	if (cppType.rfind(arrPrefix, 0) == 0) {
		const size_t comma = cppType.find(',');
		if (comma == std::string::npos || comma <= arrPrefix.size())
			return {};
		std::string elem = cppType.substr(arrPrefix.size(), comma - arrPrefix.size());
		while (!elem.empty() && elem.back() == ' ')  // "std::array<GpuLight, 8>" → "GpuLight"
			elem.pop_back();
		return elem;
	}
	if (cppType.find("::") != std::string::npos)
		return {};
	return cppType;
}

// 由 API 实查 struct 生成 .cppm（复用 types_cppm.inja 模板）。structs 顺序 = 调用方
// 按 schema（vertexLayouts + pushConstants）查询的顺序；slots/constants 仍取 schema。
// 与 JSON 路径的差异：逐字段 offset 用 API 真值（offsetof static_assert 全开，更严）。
export std::optional<std::string> generateCppmFromSlang(const std::vector<SlangStruct>& structs,
	const Schema& schema,
	const std::string& templatePath,
	const std::string& moduleName) {
	auto* logger = KDXLogger::getInstance();
	logger->debug("Generating .cppm '{}' from {} API-queried structs", moduleName, structs.size());

	// 🔴 批 R（§9.4 推论）：**被依赖的契约 struct 必须先发射**——生成物是单文件、字段按
	// 名引用同文件类型，C++ 里"用在声明前"= 编译错误，而错误指向生成物而非 schema，
	// 改 schema 的人无从定位。此处提前拦截并点名：发射顺序 = schema vertexLayouts 书写
	// 顺序（reflection_tool 按该顺序查询入列），所以这条实际约束的是 schema 的书写顺序。
	// 合法判据与 vertexAttrCppType 同源：契约名 = 本 schema 的 vertexLayouts 名单。
	std::set<std::string> contractNames;
	for (const auto& vl : schema.vertexLayouts)
		if (!vl.name.empty())
			contractNames.insert(vl.name);
	std::set<std::string> emitted;
	for (const auto& s : structs) {
		for (const auto& f : s.fields) {
			const std::string dep = contractDepOfCppType(f.cppType);
			if (dep.empty() || !contractNames.contains(dep) || emitted.contains(dep))
				continue;
			logger->error("[FAIL] struct '{}' 字段 '{}' 引用契约 struct '{}'，但此刻它还没被发射——"
				"把 '{}' 排在引用它的 '{}' 之前（发射顺序 = schema vertexLayouts 书写顺序）",
				s.name, f.name, dep, dep, s.name);
			return std::nullopt;
		}
		emitted.insert(s.name);
	}

	nlohmann::json data;
	data["module_name"] = moduleName;
	data["structs"] = nlohmann::json::array();
	data["slots"] = nlohmann::json::array();
	data["constants"] = nlohmann::json::array();
	data["enums"] = nlohmann::json::array();

	for (const auto& se : schema.enums) {
		nlohmann::json enumObj;
		enumObj["name"] = se.name;
		enumObj["cases"] = nlohmann::json::array();
		for (const auto& [cn, cv] : se.cases) {
			nlohmann::json c;
			c["name"] = cn;
			c["value"] = cv;
			enumObj["cases"].push_back(std::move(c));
		}
		data["enums"].push_back(std::move(enumObj));
	}

	for (const auto& s : structs) {
		nlohmann::json structObj;
		structObj["name"] = s.name;
		structObj["size"] = s.size;
		structObj["fields"] = nlohmann::json::array();
		for (const auto& f : s.fields) {
			nlohmann::json fieldObj;
			fieldObj["name"] = f.name;
			fieldObj["cpp_type"] = f.cppType;
			fieldObj["offset"] = f.offset;  // API 真值 → 模板发 offsetof static_assert
			structObj["fields"].push_back(std::move(fieldObj));
		}
		data["structs"].push_back(std::move(structObj));
	}

	for (const auto& ds : schema.descriptorSlots) {
		if (ds.heapSlotOffset >= 0) {
			nlohmann::json slotObj;
			slotObj["cpp_name"] = ds.cppName;
			slotObj["heap_slot_offset"] = ds.heapSlotOffset;
			data["slots"].push_back(std::move(slotObj));
		}
	}

	for (const auto& ct : schema.constants) {
		nlohmann::json constObj;
		constObj["cpp_name"] = ct.name;
		constObj["value"] = ct.value;
		data["constants"].push_back(std::move(constObj));
	}

	inja::Environment env;
	std::string result = env.render_file(templatePath, data);
	logger->debug("inja rendered (slang API path), {} bytes", result.size());
	return result;
}
#endif  // KDX_TOOLS_WITH_SLANG

}  // namespace Knodax
