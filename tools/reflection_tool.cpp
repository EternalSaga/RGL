#include <boost/program_options.hpp>
#include <algorithm>
#include <filesystem>
#include <map>
#include <nlohmann/json.hpp>
#include <string_view>

import kdxstd;
import kdxfmt;
import kdxlogger;
import schema_loader;
import validator;
import generator;
#ifdef KDX_TOOLS_WITH_SLANG
import slang_reflect;  // 债-25：Slang C API 面——库缺失时不登记（tools/CMakeLists.txt）
#endif

namespace po = boost::program_options;
namespace fs = std::filesystem;
using json = nlohmann::json;

#ifdef KDX_TOOLS_WITH_SLANG
// SLANG_FLAGS 缺省值：与 kdx/CMakeLists.txt 逐字一致（CMake 恒显式传 --flags 覆盖，
// 此处缺省仅供 CLI 手跑；-fvk-use-scalar-layout 是布局关键，不可省）。
static const std::vector<std::string> kDefaultSlangFlags = {
	"-target", "spirv",
	"-capability", "spvDescriptorHeapEXT",
	"-profile", "sm_6_6+spirv_1_6",
	"-fvk-use-scalar-layout",
	"-no-codegen",
};

// compute-access 两份产物的字符串字面量转义（不含外层引号）。
// 手写而不是 nlohmann::dump：本产物是**已提交文件**且进 SHA1 护栏，格式必须我们自己钉死
// （2 空格缩进 + 每行一条 param + 键序 binding/param/access）才有人读得动 diff；
// dump(2) 的键序是字典序、每个键各占一行，改不动。
static std::string jsonString(std::string_view s)
{
	std::string out;
	out.reserve(s.size() + 2);
	for (const char c : s) {
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\t': out += "\\t"; break;
		case '\r': out += "\\r"; break;
		default: out.push_back(c);
		}
	}
	return out;
}

// compute-bindings 产物里的一个条目：binding 变量名 + `[[vk::binding(N)]]` 的号 + 读写方向。
// 与 JSON 产物同一次遍历产出（见 compute-access 子命令），只是**过滤后**的子集：
// 只含 descriptor-table-slot 型参数。
struct ComputeBindingEntry {
	std::string name;
	uint32_t binding = 0;
	bool writable = false;
	bool readable = false;
};

// SlangResourceAccess 的字符串（accessToString 的产物）→ (writable, readable)。
//
// 🔴 为什么方向要**进 .cppm 产物**而不是让 C++ 侧再去读 JSON：hazard 判据（kdxbase 的
// compute_access_log）与调用点的堆槽在同一个构造期求值，它要的是「这一枚 binding 会不会写」；
// 若那份信息只活在 JSON 里，C++ 侧就得开一份 JSON 或手抄一份方向表——后者正是本刀要杀的
// 「人工申报者与被判者是同一个人」。方向与名字**同源同次生成**才互斥不了。
//
// 编码表（唯一口径，产物头注释同步抄一份，两边由本函数保证一致）：
//   none    → (0, 0)  「不是资源访问型参数」（CB / push constant），判据里直接跳过
//   read    → (0, 1)
//   其余非 unknown 的 UAV 访问（readWrite / write / rasterOrdered / append / consume /
//           feedback）→ writable = 1；readWrite 另带 readable = 1
//   unknown → (0, 0)  与 slang_reflect::accessToString 同一个「承认不知道」的方向：
//           反射拿不到方向时**不猜**，产物里 JSON 那份仍写着 unknown 供人查
//
// ⚠ 除 unknown 外一律「是 UAV 访问就算会写」是**刻意的不对称**：这里少报 = 静默漏一条 barrier
//   （正是本刀的存在理由），多报 = 构造期一条点名两侧的抛（当场可归因、加一行申报即绿）。
//   两种代价不对称 ⟹ 判据往吵的方向偏，与 accessToString「不要凭空造边」的方向不同是**分场景**
//   的：那边造边的代价是白付同步、这边漏边的代价是未定义行为。
static void accessToFlags(const std::string& access, bool& writable, bool& readable)
{
	writable = false;
	readable = false;
	if (access == "read") {
		readable = true;
		return;
	}
	if (access == "readWrite") {
		writable = true;
		readable = true;
		return;
	}
	if (access == "none" || access == "unknown")
		return;  // 见上：none = 非资源访问型；unknown = 承认不知道
	writable = true;  // write / rasterOrdered / append / consume / feedback
}

// shader 文件名 → C++ 标识符片段（`izb_create.comp.slang` → `izb_create_comp`）。
// 非 [A-Za-z0-9_] 一律换成 '_'：产物里的数组名要能编过，而文件名由 shader 目录决定。
static std::string bindingIdentifier(std::string_view shaderFile)
{
	std::string id;
	id.reserve(shaderFile.size());
	for (const char c : shaderFile)
		id.push_back((c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z')
		              || (c >= 'A' && c <= 'Z'))
			? c
			: '_');
	return id;
}

// ── binding 接口表产物（compute-access 的第二份 C++ 产物）的命名族 ─────────────
//
// 同一份模板服务两族，只有 C++ 名字与散文不同：
//   Compute  = 历史形态（rt_gt 那条 STAGE=raygeneration 的产物也沿用它：散文里仍写
//              compute，stage 的权威出处是 cmake/KdxReflection.cmake 的 `STAGE=` 行）。
//   Fragment = 债-185 新增（fragment 入口的 binding 名 → 号）。
//
// 🔴 fragment 为什么必须换一族名字，而不像 rt_gt 那样「同一套名字、另一个模块」：
// rt_gt_bindings_generated 只被 rt_gt_shared.cppm 一个 TU import；fragment 表却要与 compute
// 表在**同一个 TU** 里共存（shader:impl 同时实现两侧查表，tests 同时钉两侧互不歧义）。
// 两个模块 export 同名实体时，一个 TU 同时 import 二者 = 非限定名字查找二义
// （rt_gt 那条「链接后各读各的」只适用于不被同一 TU 同时 import 的场景）。
struct BindingsFamily {
	std::string prefix;       // "Compute" / "TrainingCompute" / "Fragment"
	std::string lowerPrefix;  // "compute" / "trainingCompute" / "fragment"
	bool fragment = false;    // 散文分支（只有两族；rt_gt 沿用 compute 散文）
	std::string typePrefix;   // 类型名中缀："Compute"（基础/训练共用契约类型）/ "Fragment"
	std::string jsonName;     // 同源方向表文件名（散文里点名）
};

static const BindingsFamily kFragmentBindingsFamily{ "Fragment", "fragment", true,
	"Fragment", "fragment_access.json" };

/** 首字母大写（symbol prefix 仅认 [A-Za-z0-9_]，确定性拼接，不猜别的变换）。 */
static std::string capitalizeSymbolPrefix(std::string_view prefix)
{
	std::string out{ prefix };
	if (!out.empty() && out[0] >= 'a' && out[0] <= 'z')
		out[0] = static_cast<char>(out[0] - 'a' + 'A');
	return out;
}

/** compute 族命名族按 symbol prefix 参数化：空 = 内建基础名；"training" = 训练唯一前缀。 */
static BindingsFamily computeBindingsFamilyFor(std::string_view symbolPrefix)
{
	if (symbolPrefix.empty())
		return BindingsFamily{ "Compute", "compute", false, "Compute", "compute_access.json" };
	const std::string cap = capitalizeSymbolPrefix(symbolPrefix);
	return BindingsFamily{ cap + "Compute", std::string{ symbolPrefix } + "Compute", false,
		"Compute", std::string{ symbolPrefix } + "_compute_access.json" };
}

/** compute-push 执行元数据命名族（与 bindings 同一条 symbol prefix 规则）。 */
struct ExecMetaSymbols {
	std::string prefix;       // "Compute" / "TrainingCompute"
	std::string lowerPrefix;  // "compute" / "trainingCompute"
};

static ExecMetaSymbols execMetaSymbolsFor(std::string_view symbolPrefix)
{
	if (symbolPrefix.empty())
		return ExecMetaSymbols{ "Compute", "compute" };
	return ExecMetaSymbols{ capitalizeSymbolPrefix(symbolPrefix) + "Compute",
		std::string{ symbolPrefix } + "Compute" };
}

// 文件头散文：两族各自一份（表体同源，散文按族说人话）。
static std::string bindingsCppmHeader(const BindingsFamily& family)
{
	std::string t = "// Auto-generated by reflection_tool (compute-access) — DO NOT EDIT\n"
		"//\n";
	if (!family.fragment) {
		t += "// " + family.lowerPrefix + " shader 的 **binding 变量名 → binding 号** 接口表。真相源 = 各 .comp.slang 里的\n"
			"// `[[vk::binding(N)]]` 声明（构建期 Slang 反射）；与同一次遍历产出的 " + family.jsonName + " 同源\n"
			"// ⟹ 两份产物不可能互不一致。新鲜度 = kdx/generated/reflection_manifest.txt 的 SHA1 守卫。\n"
			"//\n"
			"// 消费者 = kdx/shader.cppm 的 makeMappedCompute：调用点按**名字**声明「哪个堆槽喂给哪个\n"
			"// binding」，号在此查表。存在的理由 = 杀掉「手抄 binding 号」这条静默错——shader 改号而 C++\n"
			"// 不动时没有任何东西会响（无编译错、无反射校验、无 VVL 报错），只是往错的堆槽读数据。\n"
			"//\n"
			"// 类型（RgComputeBinding / RgComputeShaderBindings）来自中性契约模块\n"
			"// `compute_access_log`（基础/训练两批 disjoint 生成物共用同一类型身份；该模块同时承载 access log 与 binding 表值类型）。\n";
	} else {
		t += "// fragment shader 的 **binding 变量名 → binding 号** 接口表。真相源 = 各 .frag.slang 里的\n"
			"// `[[vk::binding(N)]]` 声明（构建期 Slang 反射）；与同一次遍历产出的 fragment_access.json 同源\n"
			"// ⟹ 两份产物不可能互不一致。新鲜度 = kdx/generated/reflection_manifest.txt 的 SHA1 守卫。\n"
			"//\n"
			"// 消费者 = kdx/shader.cppm 的 resolveFragmentBinding（调用点 = shader_registry_fullscreen.cppm\n"
			"// 的 addRtaoEntry）：条目按**名字**声明「哪个堆槽喂给哪个 binding」，号在此查表。存在的理由 =\n"
			"// 杀掉「手抄 binding 号」这条错（债-185：RTAO 的 6/7 曾是手抄号，shader 改号而 C++ 不动时\n"
			"// 无编译错、无反射校验，只是启动期 VUID-11292 才炸）。\n";
	}
	t += "//\n"
		"// 收录范围 = 全部 descriptor-table-slot 型全局参数；`[[vk::push_constant]]` 不入表\n"
		"// （descriptor heap 下 push data 由 vkCmdPushDataEXT 自动供给，没有映射条目可映射）。\n"
		"//\n"
		"// ## 方向（writable / readable）的编码表 —— 真相源 = 同一次遍历的 getResourceAccess()\n"
		"//   none    → 两个都 false   「不是资源访问型参数」（CB / push constant），判据里跳过\n"
		"//   read    → readable\n"
		"//   readWrite → 两个都 true\n"
		"//   其余非 unknown 的 UAV 访问（write / rasterOrdered / append / consume / feedback）\n"
		"//             → writable（「是 UAV 访问就算会写」：这里漏报 = 静默漏 barrier，多报 =\n"
		"//             构造期一条可归因的抛，两种代价不对称 ⟹ 判据往吵的方向偏）\n"
		"//   unknown → 两个都 false   与 slang_reflect::accessToString 同一个「承认不知道」方向\n";
	if (!family.fragment) {
		t += "// 消费者 = kdx/compute_access_log.cppm 的 hazard 判据（同槽 + 至少一方写 = 需要 barrier）\n"
			"// 与 tests/test_compute_hazard.cppm 的双源对账（人工申报的 hazard 表拿它互锁）。\n";
	} else {
		t += "// fragment 侧暂无方向列的消费者（没有 compute 那样的图外 hazard 对账）；方向与 JSON 同源\n"
			"// 保留，将来接同步对账时不必回头重跑反射。\n";
	}
	return t;
}

// 表体（struct + 逐 shader 数组 + 总表 + 两条查询函数）的唯一实现：两族只有名字不同。
//
// 手写模板而不是 inja：与 JSON 产物同一个理由——已提交文件 + SHA1 护栏，格式必须自己钉死
// 才有人读得动 diff。两个产物**同源同次生成**（同一次编译遍历、同一份 byShader）⟹ 结构上
// 不可能互不一致，这是"扩展现有子命令而不是新加一条管线"买到的东西。
//
// 排序 = 调用方给的 map 序（shader 名字典序）+ 表内 binding 升序，两边都已在 compute-access
// 里排好；本函数只负责照抄成文本，不再排第二次（排两次 = 两份可能漂的口径）。
static std::string bindingsTableBody(const BindingsFamily& family,
	const std::map<std::string, std::vector<ComputeBindingEntry>>& byShader)
{
	const std::string p{ family.prefix };
	const std::string lp{ family.lowerPrefix };
	const std::string tp{ family.typePrefix };
	std::string t;
	if (family.fragment) {
		// fragment 族保持原样：仍在此定义类型（与 compute 契约类型分家，不引入契约 import）
		t = "\n\t// 一枚 binding：shader 里的 binding 变量名 + 它的 `[[vk::binding(N)]]` 号 + 读写方向\n"
			"\t// （方向的编码表见本文件头；两个 bool 编码三态，none = 两个都 false）。\n"
			"\texport struct Rg" + tp + "Binding {\n"
			"\t\tstd::string_view name;\n"
			"\t\tuint32_t binding;\n"
			"\t\tbool writable;\n"
			"\t\tbool readable;\n"
			"\t};\n";
	} else {
		// compute 族：类型来自 compute_access_log（基础/训练共用一份类型身份）
		t = "\n\t// 一枚 binding / 一张表的类型来自 compute_access_log（不在此重复定义）。\n";
	}
	for (const auto& [shader, rows] : byShader) {
		if (rows.empty())
			continue;  // 无 binding 的 shader 只在下面总表里留一条空 span，不开一个空数组
		t += "\n\t// " + shader + "（" + std::to_string(rows.size()) + " 个 descriptor-table-slot 参数）\n";
		t += "\tinline constexpr std::array<Rg" + tp + "Binding, " + std::to_string(rows.size())
			+ "> k" + p + "Bindings_" + bindingIdentifier(shader) + "{{\n";
		for (const auto& r : rows)
			t += "\t\t{\"" + jsonString(r.name) + "\", " + std::to_string(r.binding)
				+ ", " + (r.writable ? "true" : "false") + ", " + (r.readable ? "true" : "false")
				+ "},\n";
		t += "\t}};\n";
	}
	if (family.fragment) {
		t += "\n\t// 一张表 = shader 文件名（basename，与 SPV 同名只差后缀）+ 它的 binding 表。\n"
			"\tstruct Rg" + tp + "ShaderBindings {\n"
			"\t\tstd::string_view shader;\n"
			"\t\tstd::span<const Rg" + tp + "Binding> bindings;\n"
			"\t};\n";
	} else {
		t += "\n\t// 一张表 = shader 文件名（basename，与 SPV 同名只差后缀）+ 它的 binding 表\n"
			"\t// （RgComputeShaderBindings 来自 compute_access_log）。\n";
	}
	t += "\n\t// 全部 " + lp + " 的接口表，按 shader 名升序（确定性排序：产物是已提交文件，\n"
		"\t// 假 diff 教人跳过 diff，护栏就废了）。\n"
		"\tinline constexpr std::array<Rg" + tp + "ShaderBindings, " + std::to_string(byShader.size())
		+ "> k" + p + "BindingTables{{\n";
	for (const auto& [shader, rows] : byShader) {
		t += "\t\t{\"" + jsonString(shader) + "\", ";
		// 空表直接给空 span（上面没为它开数组），非空才引用那个 constexpr 数组
		t += rows.empty()
			? "std::span<const Rg" + tp + "Binding>{}"
			: "std::span<const Rg" + tp + "Binding>(k" + p + "Bindings_" + bindingIdentifier(shader) + ")";
		t += "},\n";
	}
	t += "\t}};\n"
		"\n\t// shader 名清单由表派生（不给名字单开一份可能漂的副本）。\n"
		"\tinline constexpr auto k" + p + "ShaderNames = [] {\n"
		"\t\tstd::array<std::string_view, k" + p + "BindingTables.size()> names{};\n"
		"\t\tfor (unsigned i = 0; i < names.size(); ++i)\n"
		"\t\t\tnames[i] = k" + p + "BindingTables[i].shader;\n"
		"\t\treturn names;\n"
		"\t}();\n"
		"\n\t// 一枚 shader 的全部 binding 条目；shader 不在表里 = 空 span（调用方负责报错并列出\n"
		"\t// " + lp + "ShaderNames()）。线性扫：表长 = " + lp + " 枚数";
	if (!family.fragment)
		t += "（个位数），且只在 shader object\n"
			"\t// 创建期查一次（🔴 不是每帧路径——见 shader.cppm 的构造期红线）。\n";
	else
		t += "，且只在管线条目装配期\n"
			"\t// 查一次（🔴 不是每帧路径）。\n";
	t += "\texport inline std::span<const Rg" + tp + "Binding> " + lp + "Bindings(std::string_view shader) {\n"
		"\t\tfor (const auto& entry : k" + p + "BindingTables)\n"
		"\t\t\tif (entry.shader == shader)\n"
		"\t\t\t\treturn entry.bindings;\n"
		"\t\treturn {};\n"
		"\t}\n"
		"\n\t// 表里有哪些 shader（报错时列清单用）。\n"
		"\texport inline std::span<const std::string_view> " + lp + "ShaderNames() {\n"
		"\t\treturn k" + p + "ShaderNames;\n"
		"\t}\n";
	if (!family.fragment)
		t += "\n\t// 全部表行（编译器注册表 / 运行时扩展表消费；表序 = shader 名升序）。\n"
			"\texport inline std::span<const Rg" + tp + "ShaderBindings> " + lp
			+ "BindingTableRows() {\n"
			"\t\treturn k" + p + "BindingTables;\n"
			"\t}\n";
	return t;
}

// binding 接口表产物的全文 = 族散文 + 模块声明 + 共享表体。
static std::string generateBindingsCppm(const BindingsFamily& family, const std::string& moduleName,
	const std::map<std::string, std::vector<ComputeBindingEntry>>& byShader)
{
	std::string out = bindingsCppmHeader(family) + "export module " + moduleName + ";\n"
		"\n";
	if (!family.fragment)
		out += "export import compute_access_log;\n"
			"\n";
	out += "import kdxstd;\n"
		"\n"
		"namespace Knodax {\n" + bindingsTableBody(family, byShader) + "\n}  // namespace Knodax\n";
	return out;
}

// ── mathops 子命令（阶段 1 第 4 小步，docs/数学视图_规范.md）：Slang 自由函数签名产物 ──
//
// 三段各自独立职责（schema 字段规则 / 反射候选对账 / 确定性 JSON 序列化），拆成静态
// helper 而不是塞进 main 的 if 分支：每段都能单独读、单独改，main 里只剩流程顺序。
struct MathOpResolvedRow {
	const Knodax::SchemaMathOp* op = nullptr;
	Knodax::SlangFunction fn;
};

// schema 字段校验（确定性：按 mathOps 顺序逐条点名第 i 条，失败项全列后再返回）。
// 判据口径 → docs/数学视图_规范.md §3 MathOpSpec。
static bool validateMathOpsSchema(const Knodax::Schema& schema)
{
	auto* logger = Knodax::KDXLogger::getInstance();
	bool ok = true;
	std::set<std::string> names;
	for (std::size_t i = 0; i < schema.mathOps.size(); ++i) {
		const Knodax::SchemaMathOp& op = schema.mathOps[i];
		const std::string where = "mathOps[" + std::to_string(i) + "] '" + op.name + "'";
		const auto require = [&](const std::string& value, const char* field) {
			if (!value.empty())
				return;
			logger->error("[FAIL] {}: {} 为空", where, field);
			ok = false;
		};
		require(op.name, "name");
		require(op.passState, "passState");
		require(op.sourceModule, "sourceModule");
		require(op.entry, "entry");
		require(op.sourceAnchor, "sourceAnchor");
		require(op.returnType, "returnType");
		// CPU 镜像锚必须成对：只填一半 = 声明自相矛盾（有镜像文件却无锚 / 有锚却不知镜像谁）。
		if (op.mirrorModule.empty() != op.mirrorAnchor.empty()) {
			logger->error("[FAIL] {}: mirrorModule/mirrorAnchor 必须成对（要么都空、要么都非空）"
				"——当前 mirrorModule='{}' mirrorAnchor='{}'", where, op.mirrorModule,
				op.mirrorAnchor);
			ok = false;
		}
		if (op.diff != "autoBwd" && op.diff != "manualAdjoint" && op.diff != "nonDiff"
			&& op.diff != "autoBwdThinWrapper") {
			logger->error("[FAIL] {}: diff='{}' 非法（合法值：autoBwd / manualAdjoint / "
				"nonDiff / autoBwdThinWrapper）", where, op.diff);
			ok = false;
		}
		// diff == manualAdjoint / autoBwdThinWrapper ⇔ adjointEntry 非空（两个方向都要拦：
		// 漏填 adjointEntry = 找不到反向/薄包装入口；autoBwd/nonDiff 填了 = 无主孤儿）。
		const bool diffRequiresEntry = op.diff == "manualAdjoint"
			|| op.diff == "autoBwdThinWrapper";
		if (diffRequiresEntry && op.adjointEntry.empty()) {
			logger->error("[FAIL] {}: diff={} 但 adjointEntry 为空", where, op.diff);
			ok = false;
		}
		if (!diffRequiresEntry && !op.adjointEntry.empty()) {
			logger->error("[FAIL] {}: diff='{}' 但 adjointEntry='{}' 非空（只有 manualAdjoint / "
				"autoBwdThinWrapper 可填）", where, op.diff, op.adjointEntry);
			ok = false;
		}
		for (std::size_t pi = 0; pi < op.params.size(); ++pi) {
			const Knodax::SchemaMathOpParam& p = op.params[pi];
			const std::string pwhere = where + " params[" + std::to_string(pi) + "]";
			if (p.name.empty()) {
				logger->error("[FAIL] {}: name 为空", pwhere);
				ok = false;
			}
			if (p.type.empty()) {
				logger->error("[FAIL] {}: type 为空", pwhere);
				ok = false;
			}
		}
		if (!op.name.empty() && !names.insert(op.name).second) {
			logger->error("[FAIL] {}: name 重复（schema 内必须唯一）", where);
			ok = false;
		}
	}
	return ok;
}

// 反射候选的参数清单文本：`(p:type, ...)`（诊断与 [PASS] 共用一份格式）。
static std::string mathOpParamListText(const Knodax::SlangFunction& fn)
{
	std::string s = "(";
	for (std::size_t i = 0; i < fn.params.size(); ++i) {
		if (i > 0)
			s += ", ";
		s += fn.params[i].name + ": "
			+ (fn.params[i].cppType.empty() ? std::string("<unmappable>") : fn.params[i].cppType);
	}
	s += ")";
	return s;
}

// 一条反射候选的诊断签名文本：`name(p:type, ...) -> ret`（匹配失败时打印给归因用）。
static std::string mathOpSignatureText(const Knodax::SlangFunction& fn)
{
	return fn.name + mathOpParamListText(fn) + " -> "
		+ (fn.returnCppType.empty() ? std::string("<unmappable>") : fn.returnCppType);
}

// schema 期望签名 ↔ 反射候选匹配（返回类型 + 参数数量 + 逐项 name/type 全等）。
// 重载靠它选唯一；非重载不符也必须失败（不静默放行）。
static bool mathOpMatches(const Knodax::SchemaMathOp& op, const Knodax::SlangFunction& fn)
{
	if (fn.returnCppType != op.returnType || fn.params.size() != op.params.size())
		return false;
	for (std::size_t i = 0; i < op.params.size(); ++i)
		if (fn.params[i].name != op.params[i].name || fn.params[i].cppType != op.params[i].type)
			return false;
	return true;
}

// 确定性 JSON 文本（手写不走 inja/dump：产物入库 + 进 SHA1 护栏，键序/缩进/换行自己钉死；
// schema 顺序、参数顺序、boundaryOpIds 顺序原样沿用，无时间戳/无绝对路径）。
static std::string mathOpsProductText(const std::vector<MathOpResolvedRow>& rows)
{
	std::string t = "{\n"
		"  \"note\": \"mathOps 自由函数签名；真相源 = Slang 反射 + schema，schema 输入 = "
		"kdx/shaders/math_ops_schema.lua；产物勿手改（生成物，入库，SHA1 护栏）\",\n"
		"  \"ops\": [\n";
	for (std::size_t i = 0; i < rows.size(); ++i) {
		const Knodax::SchemaMathOp& op = *rows[i].op;
		const Knodax::SlangFunction& fn = rows[i].fn;
		t += "    {\n";
		t += "      \"name\": \"" + jsonString(op.name) + "\",\n";
		t += "      \"passState\": \"" + jsonString(op.passState) + "\",\n";
		t += "      \"sourceModule\": \"" + jsonString(op.sourceModule) + "\",\n";
		t += "      \"entry\": \"" + jsonString(op.entry) + "\",\n";
		t += "      \"diff\": \"" + jsonString(op.diff) + "\",\n";
		t += "      \"adjointEntry\": \"" + jsonString(op.adjointEntry) + "\",\n";
		t += "      \"sourceAnchor\": \"" + jsonString(op.sourceAnchor) + "\",\n";
		// 镜像锚只在非空时落地（成对约束已在上游校验）：既有 27 条无镜像 op 的 JSON 形态逐字节不变。
		if (!op.mirrorModule.empty()) {
			t += "      \"mirrorModule\": \"" + jsonString(op.mirrorModule) + "\",\n";
			t += "      \"mirrorAnchor\": \"" + jsonString(op.mirrorAnchor) + "\",\n";
		}
		t += "      \"returnType\": \"" + jsonString(fn.returnCppType) + "\",\n";
		t += std::string("      \"differentiable\": ") + (fn.differentiable ? "true" : "false")
			+ ",\n";
		t += std::string("      \"noDiff\": ") + (fn.noDiff ? "true" : "false") + ",\n";
		t += "      \"params\": [";
		for (std::size_t pi = 0; pi < fn.params.size(); ++pi) {
			const Knodax::SlangFunctionParam& p = fn.params[pi];
			t += (pi ? ",\n" : "\n") + std::string("        {\"name\": \"")
				+ jsonString(p.name) + "\", \"type\": \"" + jsonString(p.cppType)
				+ "\", \"out\": " + (p.out ? "true" : "false")
				+ ", \"inOut\": " + (p.inOut ? "true" : "false") + "}";
		}
		t += fn.params.empty() ? "],\n" : "\n      ],\n";
		t += "      \"boundaryOpIds\": [";
		for (std::size_t bi = 0; bi < op.boundaryOpIds.size(); ++bi)
			t += (bi ? ", \"" : "\"") + jsonString(op.boundaryOpIds[bi]) + "\"";
		t += "]\n";
		t += i + 1 == rows.size() ? "    }\n" : "    },\n";
	}
	t += "  ]\n}\n";
	return t;
}

// ── compute-push 执行元数据（同一次编译遍历的第二/第三份产物）──────────────────────
//
// 第一份产物仍住 types_cppm.inja + generateCppmFromSlang（push struct + static_assert 双锁）；
// 本段同源产出机器可读的执行元数据：
//   · cppm（kdxbase 生成物模块）：shader 键 → entry/stage/threadGroup/pushStruct/push 字段表；
//   · JSON：同一份数据的 Python 对账面（checker 读它）。
// 字段类型 kind 是反射 cppType 的封闭映射（训练反向用到的 uint32/float/ivec2/vec2/vec4 全覆盖；
// 其余落 other，绝不猜成已知类型——猜错 = 生成物按错布局写字节而 assert 不响）。
// padding 标记 = 字段名以 `_pad` 开头（显式 padding 字段；零填充规则由编译器写字节时清零）。

struct ComputePushFieldMeta {
	std::string name;
	uint32_t offset = 0;
	uint32_t size = 0;
	std::string kind;      // JSON / 对账口径
	std::string enumKind;  // generated C++ enum 成员名
	bool padding = false;
};

struct ComputeShaderExecMetaRow {
	std::string shader;
	std::string entry;
	std::string stage;
	bool hasThreadGroup = false;
	std::array<uint32_t, 3> threadGroup{0u, 0u, 0u};
	std::string pushStruct;
	uint32_t pushSize = 0;
	std::vector<ComputePushFieldMeta> pushFields;
};

static void pushFieldKindOf(const std::string& cppType, std::string& kind,
	std::string& enumKind)
{
	if (cppType == "int32_t") { kind = "int32"; enumKind = "Int32"; return; }
	if (cppType == "uint32_t") { kind = "uint32"; enumKind = "Uint32"; return; }
	if (cppType == "float") { kind = "float"; enumKind = "Float"; return; }
	if (cppType == "bool") { kind = "bool"; enumKind = "Bool"; return; }
	if (cppType == "glm::ivec2") { kind = "ivec2"; enumKind = "Ivec2"; return; }
	if (cppType == "glm::ivec3") { kind = "ivec3"; enumKind = "Ivec3"; return; }
	if (cppType == "glm::ivec4") { kind = "ivec4"; enumKind = "Ivec4"; return; }
	if (cppType == "glm::vec2") { kind = "vec2"; enumKind = "Vec2"; return; }
	if (cppType == "glm::vec3") { kind = "vec3"; enumKind = "Vec3"; return; }
	if (cppType == "glm::vec4") { kind = "vec4"; enumKind = "Vec4"; return; }
	if (cppType == "glm::mat4") { kind = "mat4"; enumKind = "Mat4"; return; }
	kind = "other";
	enumKind = "Other";
}

static bool isPaddingFieldName(const std::string& name)
{
	return name.rfind("_pad", 0) == 0 || name.rfind("pad_", 0) == 0;
}

#endif

static void printUsage() {
	auto* logger = Knodax::KDXLogger::getInstance();
	logger->info("Usage:");
	logger->info("  reflection_tool validate  --json <path> --schema <path>");
	logger->info("  reflection_tool generate  --json <path> --schema <path> --output <path> --module-name <name> --template <path>");
	logger->info("  reflection_tool render     --json <path> | --lua <path>  --output <path> --template <path> [--output-json <path>]");
	logger->info("  reflection_tool slang      --shader <path> [--shader <path>...] --schema <path> --output <path> --module-name <name> --template <path> [--flags <a b c ...>]");
	logger->info("  reflection_tool compute-access --shader <path> [--shader <path>...] --output <path> [--output-cppm <path> --module-name <name>] [--symbol-prefix <p>] [--flags <a b c ...>] [--include <path>]");
	logger->info("  reflection_tool compute-push --shader <path> [--shader <path>...] --output <path> --module-name <name> --template <path> [--output-metadata <cppm> --metadata-module-name <name> --metadata-template <inja>] [--output-metadata-json <json>] [--symbol-prefix <p>] [--flags <a b c ...>] [--include <path>]");
	logger->info("  reflection_tool mathops    --shader <path> [--shader <path>...] --schema <path> --output <path> [--flags <a b c ...>] [--include <path>]");
}

int main(int argc, char* argv[]) {
	Knodax::KDXLogger::initialize(LOG_CONFIG_PATH);
	auto* logger = Knodax::KDXLogger::getInstance();
	logger->debug("reflection_tool started");

	try {
		std::string command;
		std::string jsonPath, schemaPath, outputPath, moduleName, templatePath, slangFlagsStr;
		std::string outputCppmPath;  // compute-access 的第二份产物（binding 名 → 号 的接口表）
		// compute-push 的执行元数据两份同源产物（cppm 给 C++、JSON 给 Python 对账）
		std::string outputMetadataPath;
		std::string metadataModuleName;
		std::string outputMetadataJsonPath;
		std::string metadataTemplatePath;
		// compute-access / compute-push 的符号命名族前缀（空 = 内建基础名；"training" = 训练表）。
		// 纯确定性拼接（前缀首字母大写 + "Compute"）；两次调用各传 disjoint shader 名单。
		std::string symbolPrefix;
		std::string luaPath;         // render 的 Lua 输入（与 --json 二选一，见 render 分支）
		std::string outputJsonPath;  // render 的第二份产物（给非 C++ 客户端读的 JSON）
		std::vector<std::string> shaderPaths, includePaths;

		po::options_description desc("Options");
		desc.add_options()
			("help,h", "produce help message")
			("json,j", po::value<std::string>(&jsonPath), "path to slangc reflection JSON")
			("schema,s", po::value<std::string>(&schemaPath), "path to Lua schema file")
			("output,o", po::value<std::string>(&outputPath), "output .cppm file path")
			("module-name,m", po::value<std::string>(&moduleName), "C++ module name for generated .cppm")
			("template,t", po::value<std::string>(&templatePath), "path to inja template file")
			("shader", po::value<std::vector<std::string>>(&shaderPaths), "slang source file(s) for 'slang' command (repeatable)")
			("flags", po::value<std::string>(&slangFlagsStr), "space-separated slang compiler flags for 'slang' (SLANG_FLAGS; boost 不吞 dash 参数故用单串 split)")
			("include,I", po::value<std::vector<std::string>>(&includePaths), "slang search path(s) for 'slang' (repeatable; -I)")
			("output-cppm", po::value<std::string>(&outputCppmPath), "second output of 'compute-access': the binding-name -> binding-number interface table (.cppm); requires --module-name")
			("output-metadata", po::value<std::string>(&outputMetadataPath), "compute-push exec metadata (.cppm): entry/stage/threadGroup/push fields")
			("metadata-module-name", po::value<std::string>(&metadataModuleName), "module name for --output-metadata")
			("metadata-template", po::value<std::string>(&metadataTemplatePath), "inja template for --output-metadata")
			("output-metadata-json", po::value<std::string>(&outputMetadataJsonPath), "compute-push exec metadata (JSON, Python checker face)")
			("symbol-prefix", po::value<std::string>(&symbolPrefix), "symbol prefix for compute-access/compute-push generated names (empty = built-in Compute names; e.g. 'training' -> TrainingCompute/kTrainingCompute*/trainingCompute*)")
			// render 的 Lua 输入面（docs/rpc_单源_plan.md §2）：项目的 schema 一律是 Lua，
			// 而 render 原来只吃 JSON。--lua 与 --json 二选一，转换在 schema_loader 里做。
			("lua", po::value<std::string>(&luaPath), "Lua source for 'render' (mutually exclusive with --json; the Lua table is converted to JSON first)")
			// render 的第二份产物（§2）：Python 客户端没有标准库 Lua 解析器 ⟹ 同一次生成
			// 顺手产一份 JSON。它是**生成物**，不是第二真相源。
			("output-json", po::value<std::string>(&outputJsonPath), "second output of 'render': the input data serialized as JSON (for non-C++ consumers)")
			;

		if (argc < 2) {
			printUsage();
			return 1;
		}

		command = argv[1];
		int cmdArgc = argc - 1;
		char* cmdArgv[1024];
		std::ranges::copy_n(argv + 1, cmdArgc, cmdArgv);

		po::variables_map vm;
		po::store(po::command_line_parser(cmdArgc, cmdArgv).options(desc).run(), vm);
		po::notify(vm);

		if (vm.count("help")) {
			printUsage();
			return 0;
		}

		// slang 子命令不消费 JSON（直接链接 libslang.so 查 API）
		if (command == "slang") {
#ifdef KDX_TOOLS_WITH_SLANG
			if (shaderPaths.empty()) {
				logger->error("--shader is required for 'slang'");
				return 1;
			}
			if (vm["schema"].empty() || outputPath.empty() || moduleName.empty() || templatePath.empty()) {
				logger->error("'slang' requires --schema --output --module-name --template");
				return 1;
			}
			// flags：--flags 单串 split（缺省 = kDefaultSlangFlags）；-I 搜索路径追加
			std::vector<std::string> flags;
			if (slangFlagsStr.empty()) {
				flags = kDefaultSlangFlags;
			} else {
				std::string remaining = slangFlagsStr;
				size_t pos;
				while ((pos = remaining.find(' ')) != std::string::npos) {
					flags.push_back(remaining.substr(0, pos));
					remaining.erase(0, pos + 1);
				}
				if (!remaining.empty())
					flags.push_back(remaining);
			}
			for (const auto& inc : includePaths) {
				flags.push_back("-I");
				flags.push_back(inc);
			}
			Knodax::Schema schema = Knodax::loadSchema(schemaPath);
			Knodax::SlangContext ctx;
			std::string diag;
			if (!ctx.compile(shaderPaths, flags, diag)) {
				logger->error("[FAIL] slang compile: {}", diag);
				return 1;
			}
			logger->info("[OK] slang compile succeeded, querying API");
			// 按 schema 顺序查询 + 交叉校验（vertexLayouts 先，pushConstants 后）
			std::vector<Knodax::SlangStruct> structs;
			bool ok = true;
			// 批 R：嵌套契约 struct 名的合法判据 = 本 schema 的 vertexLayouts 名单
			// （vertexAttrCppType / validateSlangVertexLayout 与 generateCppmFromSlang 同源）
			std::set<std::string> contractStructs;
			for (const auto& vl : schema.vertexLayouts)
				if (!vl.name.empty())
					contractStructs.insert(vl.name);
			// 材质类别收敛刀 A：契约 enum 名合法判据 = 本 schema 的 enums 名单。
			std::set<std::string> contractEnums;
			for (const auto& en : schema.enums)
				if (!en.name.empty())
					contractEnums.insert(en.name);
			for (const auto& vl : schema.vertexLayouts) {
				if (vl.name.empty()) continue;
				auto api = ctx.queryStruct(vl.name);
				if (!api) {
					logger->error("[FAIL] vertexLayout '{}': struct not found in shader", vl.name);
					ok = false;
					continue;
				}
				if (!Knodax::validateSlangVertexLayout(*api, vl, contractStructs, contractEnums)) ok = false;
				else {
					logger->info("[PASS] vertexLayout '{}' matches API (size={} fields={})",
						vl.name, api->size, api->fields.size());
					structs.push_back(std::move(*api));
				}
			}
			for (const auto& pc : schema.pushConstants) {
				if (pc.name.empty()) continue;
				auto api = ctx.queryPushConst(pc.name);
				if (!api) {
					logger->error("[FAIL] pushConst '{}': not found / not a constant buffer", pc.name);
					ok = false;
					continue;
				}
				if (!Knodax::validateSlangPushConst(*api, pc)) ok = false;
				else {
					logger->info("[PASS] pushConst '{}' -> struct '{}' matches API (size={})",
						pc.name, api->name, api->size);
					structs.push_back(std::move(*api));
				}
			}
			if (!ok) {
				logger->error("[FAIL] slang cross-validation failed");
				return 1;
			}
			std::optional<std::string> cppm = Knodax::generateCppmFromSlang(structs, schema, templatePath, moduleName);
			if (!cppm) {
				logger->error("[FAIL] Generation aborted");
				return 1;
			}
			std::ofstream out(outputPath);
			if (!out.is_open()) {
				logger->error("Cannot open output file: {}", outputPath);
				return 1;
			}
			out << *cppm;
			logger->info("[OK] Generated {} (slang API path)", outputPath);
			return 0;
#else
			// 债-25：configure 未找到 Slang C API 库时的可归因出口（编译面已剔除 slang_reflect）
			logger->error("'slang' 子命令不可用：本构建未链接 Slang C API（configure 时未找到 "
				"slang.h + libslang-compiler.so/libslang.so，见 tools/CMakeLists.txt 的 WARNING）。"
				"装系统 slang dev 包、删去 SLANGC_DIR 覆盖回退 FetchContent，或 "
				"-DKDX_SLANG_SYSTEM=OFF 后重新 just config，再 just reflect（债-25）");
			return 1;
#endif
		}

		// compute-access 子命令：compute entry 的 binding 表，**一次编译遍历出两份产物**。
		//   ① --output       = 已提交 JSON（kdx/generated/compute_access.json）：binding + 参数名 +
		//                       读写方向，消费者 = B2-2 的图外依赖图（方向表）。
		//   ② --output-cppm  = 已提交 .cppm（kdx/generated/compute_bindings_generated.cppm）：
		//                       binding **变量名 → 号** 的接口表，消费者 = kdx/shader.cppm 的
		//                       makeMappedCompute（调用点从此不再手抄 binding 号）。
		// 🔴 两份产物**同源同次生成**是这条子命令的形状决定的，不要拆成两条管线：拆了就是给
		// 将来留一对可能互不一致的口径（同一张 binding 表查两次，各自可能漏一枚 shader）。
		// 曾配过一条 checks 基线规则，经复核不合格已撤（单源 + 评论文件 ≠ 双相对账，
		// 判据 → git:docs/compute_调研.md §7.12）。别因为"没有消费者"就删它：产物是九枚 compute 的
		// binding 表第一次成为已提交的机器可读事实，新鲜度由 reflection_manifest 的 SHA1 守卫守。
		// 立论 → git:docs/compute_调研.md §7.10/§7.11：图外 compute 的同步对账要回答「这个 dispatch
		// 会写哪些资源」，而人工申报的申报者与被判者是同一个人 ⟹ 需要一条独立机器来源。
		if (command == "compute-access") {
#ifdef KDX_TOOLS_WITH_SLANG
			if (shaderPaths.empty()) {
				logger->error("--shader is required for 'compute-access'");
				return 1;
			}
			if (outputPath.empty()) {
				logger->error("--output is required for 'compute-access'");
				return 1;
			}
			// flags：--flags 单串 split（缺省 = kDefaultSlangFlags）；-I 搜索路径追加
			std::vector<std::string> flags;
			if (slangFlagsStr.empty()) {
				flags = kDefaultSlangFlags;
			} else {
				std::string remaining = slangFlagsStr;
				size_t pos;
				while ((pos = remaining.find(' ')) != std::string::npos) {
					flags.push_back(remaining.substr(0, pos));
					remaining.erase(0, pos + 1);
				}
				if (!remaining.empty())
					flags.push_back(remaining);
			}
			for (const auto& inc : includePaths) {
				flags.push_back("-I");
				flags.push_back(inc);
			}
			// 入口名回写进产物：它由 --flags 决定（CMake 传 -entry main）。写死 "main" 的话，
			// 改了 flags 产物会**谎报入口**——方向表谎报入口比少一条更难查。
			std::string entry = "main";
			// stage 同理由 flags 取（CMake 传 -stage <x>）：它决定接口表产物的命名族。
			// 只认 fragment 一族；其余（compute / raygeneration）沿用 compute 散文与名字
			// （rt_gt 那枚是历史形态，改它只会制造与债-185 无关的 diff）。
			std::string stage = "compute";
			for (size_t i = 0; i + 1 < flags.size(); ++i) {
				if (flags[i] == "-entry")
					entry = flags[i + 1];
				else if (flags[i] == "-stage")
					stage = flags[i + 1];
			}
			if (!symbolPrefix.empty()) {
				const bool validFirst = (symbolPrefix[0] >= 'A' && symbolPrefix[0] <= 'Z')
					|| (symbolPrefix[0] >= 'a' && symbolPrefix[0] <= 'z')
					|| symbolPrefix[0] == '_';
				bool valid = validFirst;
				for (const char c : symbolPrefix)
					if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z')
						  || (c >= 'A' && c <= 'Z') || c == '_'))
						valid = false;
				if (!valid) {
					logger->error("[FAIL] compute-access：--symbol-prefix '{}' 不是合法 C++ 标识符前缀"
						"（只认 [A-Za-z_][A-Za-z0-9_]*）", symbolPrefix);
					return 1;
				}
			}
			if (stage == "fragment" && !symbolPrefix.empty()) {
				logger->error("'compute-access'：fragment 族没有 symbol prefix 参数（保持原命名族）");
				return 1;
			}
			const BindingsFamily bindingsFamily = stage == "fragment"
				? kFragmentBindingsFamily : computeBindingsFamilyFor(symbolPrefix);
			struct ParamRow {
				uint32_t binding = 0;
				std::string param;
				std::string access;
				// 是否 descriptor-table-slot 型（= compute-bindings 产物的收录判据；
				// push constant 为假——它没有映射条目可映射）
				bool tableSlot = false;
			};
			// 一个 shader 一个 SlangContext：那个类禁止 compile 两次（第二次直接 error），
			// 而方向表要覆盖全部 compute 入口。std::map 的键序 = shader 名字典序（产物排序
			// 的一半在这里免费拿到，另一半是 params 显式 sort）。
			std::map<std::string, std::vector<ParamRow>> byShader;
			for (const auto& shader : shaderPaths) {
				Knodax::SlangContext ctx;
				std::string diag;
				// 🔴 错误必须归因到具体文件：多 shader 一次调用只转述 diag 的话，人会去改
				// 最后动过的那一枚——诊断指错文件 = 让人靠猜决定改哪个 shader。
				if (!ctx.compile(std::vector<std::string>{ shader }, flags, diag)) {
					logger->error("[FAIL] compute-access 编译 {} 失败：{}", shader, diag);
					return 1;
				}
				const std::string base = fs::path(shader).filename().string();
				// basename 是产物的键（绝对路径进产物 = 产物不可移植，换机器/换 worktree 全
				// 量假 diff）。同名输入会让键互相覆盖 = 产物静默少一枚 shader。
				if (byShader.contains(base)) {
					logger->error("[FAIL] compute-access：{} 与既有输入 basename 同名（{}）"
						"——产物的 shader 键会互相覆盖，去掉重复输入", shader, base);
					return 1;
				}
				auto& rows = byShader[base];
				for (const auto& g : ctx.queryGlobalParams())
					rows.push_back(ParamRow{ g.binding, g.name, g.access, g.descriptorTableSlot });
				// 🔴 确定性排序：产物是**已提交文件**且进 SHA1 护栏，不排序 = 每次 just
				// reflect 都可能产生与语义无关的假 diff（假 diff 教人跳过 diff，护栏就废了）。
				std::ranges::sort(rows, [](const ParamRow& a, const ParamRow& b) {
					return a.binding != b.binding ? a.binding < b.binding : a.param < b.param;
				});
				logger->info("[OK] compute-access {}: {} 个 global 参数", base, rows.size());
			}
			// 全部 shader 编译成功才落笔：半途失败留下半份产物 = 下一轮 checks 拿它当真相。
			std::string text = "{\n"
				"  \"note\": \"" + std::string{ bindingsFamily.lowerPrefix }
					+ " entry point 的 binding 读写方向；真相源 = Slang 反射，勿手改\",\n"
				"  \"shaders\": [\n";
			for (auto it = byShader.begin(); it != byShader.end(); ++it) {
				text += "    {\n      \"shader\": \"" + jsonString(it->first)
					+ "\",\n      \"entry\": \"" + jsonString(entry)
					+ "\",\n      \"params\": [";
				for (size_t i = 0; i < it->second.size(); ++i)
					text += (i ? ",\n" : "\n") + std::string("        {\"binding\": ")
						+ std::to_string(it->second[i].binding) + ", \"param\": \""
						+ jsonString(it->second[i].param) + "\", \"access\": \""
						+ jsonString(it->second[i].access) + "\"}";
				text += it->second.empty() ? "]\n    }" : "\n      ]\n    }";
				text += std::next(it) == byShader.end() ? "\n" : ",\n";
			}
			text += "  ]\n}\n";
			std::ofstream out(outputPath);
			if (!out.is_open()) {
				logger->error("Cannot open output file: {}", outputPath);
				return 1;
			}
			out << text;
			logger->info("[OK] Generated {} ({} 枚 {} shader)", outputPath, byShader.size(),
				bindingsFamily.lowerPrefix);
			// 第二份产物 = binding 名 → 号 的接口表（.cppm）。🔴 **同一次遍历、同一份 byShader**
			// 里产出：两份产物结构上不可能互不一致（"名字键"与"方向表"讲的是同一张 binding 表，
			// 分成两条管线各查一次 = 给将来留一对可能漂的口径）。
			//
			// 收录判据 = tableSlot（push constant 不收，理由见 ParamRow）；表内顺序沿用上面已排好的
			// binding 升序，shader 顺序沿用 map 的键序（= 文件名字典序）。
			if (!outputCppmPath.empty()) {
				if (moduleName.empty()) {
					logger->error("'compute-access' 给了 --output-cppm 就必须给 --module-name");
					return 1;
				}
				std::map<std::string, std::vector<ComputeBindingEntry>> slots;
				for (const auto& [shader, rows] : byShader) {
					// 🔴 先建键再填条目：一枚 shader 即使**一个 table-slot 参数都没有**也要留在表里
					// （表 = 管线名单的镜像）。否则"表少一枚"有两种成因（管线漏登记 / 恰好无 binding），
					// 覆盖锚点就分不清，而消费端还会对一枚合法 shader 抛"不在表里"。
					auto& dst = slots[shader];
					for (const auto& r : rows)
						if (r.tableSlot) {
							ComputeBindingEntry entry{ r.param, r.binding };
							accessToFlags(r.access, entry.writable, entry.readable);
							dst.push_back(std::move(entry));
						}
				}
				// 数组名由文件名消毒而来：两个不同文件名撞成同一个标识符 = 产物重复定义
				// （编译期才炸、且错误指向生成物）。现在拦，别留给下游。
				std::map<std::string, std::string> seenId;
				for (const auto& [shader, rows] : slots) {
					const std::string id = bindingIdentifier(shader);
					if (auto it = seenId.find(id); it != seenId.end()) {
						logger->error("[FAIL] compute-access：文件名 {} 与 {} 消毒成同一个标识符 {}"
							"——产物会出现重复定义，改名或去掉一枚",
							shader, it->second, id);
						return 1;
					}
					seenId[id] = shader;
				}
				std::ofstream outCppm(outputCppmPath);
				if (!outCppm.is_open()) {
					logger->error("Cannot open output file: {}", outputCppmPath);
					return 1;
				}
				outCppm << generateBindingsCppm(bindingsFamily, moduleName, slots);
				logger->info("[OK] Generated {} ({} 枚 shader 的 binding 名表)", outputCppmPath,
					slots.size());
			}
			return 0;
#else
			// 与 'slang' 子命令同一个可归因出口：静默产出空产物 = 规则侧拿一份**看起来正常**
			// 的方向表去对账，比直接失败危险得多（假绿的入口往往是"看起来成功"的工具）。
			logger->error("'compute-access' 子命令不可用：本构建未链接 Slang C API（configure "
				"时未找到 slang.h + libslang-compiler.so/libslang.so，见 tools/CMakeLists.txt 的 "
				"WARNING）。装系统 slang dev 包或 -DKDX_SLANG_SYSTEM=OFF 后重新 just config 再 "
				"just reflect（债-25）");
			return 1;
#endif
		}

		// compute-push 子命令：从 compute shader 反射 push constant 的 C++ struct（产 .cppm）。
		//
		// 🔴 **本管线没有 schema，也不该有**（git:docs/compute_调研.md §7.12 定案：双相对账成立的
		// 前提 = 两个来源各自携带对方推不出的信息）。图形侧 6 份 *_schema.lua 配得上存在，是因为
		// 它带 heapSlotOffset（运行期堆槽 = reservedSlots() + offset，C++ 侧分配策略，shader 里
		// 根本没有）；而 compute push 的 schema 只能写 stride/offset/字段名——**全部是从 shader
		// 手抄的派生信息**，按那条判据它不是真第二来源。本管线的提取清单是**隐式**的：「给定这些
		// shader，每个的 push constant」，所以参数里只有 shader 名单。
		//
		// 修的现实：八枚 compute 的 push 契约在 C++ 侧手写镜像 struct，而它们那几条
		// `static_assert(offsetof(...))` **量的是手抄的 C++ struct、不是 shader** ⟹ shader 把两个
		// uint 换序而 C++ 没动时三条 assert 全过（关于 C++ 侧的同义反复）。本产物让布局第一次
		// 有出处：字段名/偏移/尺寸 = 编译器实查真值，改 shader 字段名 = 产品代码编译失败。
		if (command == "compute-push") {
#ifdef KDX_TOOLS_WITH_SLANG
			if (shaderPaths.empty()) {
				logger->error("--shader is required for 'compute-push'");
				return 1;
			}
			if (outputPath.empty() || moduleName.empty() || templatePath.empty()) {
				logger->error("'compute-push' requires --output --module-name --template");
				return 1;
			}
			// flags：--flags 单串 split（缺省 = kDefaultSlangFlags）；-I 搜索路径追加
			std::vector<std::string> flags;
			if (slangFlagsStr.empty()) {
				flags = kDefaultSlangFlags;
			} else {
				std::string remaining = slangFlagsStr;
				size_t pos;
				while ((pos = remaining.find(' ')) != std::string::npos) {
					flags.push_back(remaining.substr(0, pos));
					remaining.erase(0, pos + 1);
				}
				if (!remaining.empty())
					flags.push_back(remaining);
			}
			for (const auto& inc : includePaths) {
				flags.push_back("-I");
				flags.push_back(inc);
			}
			// 入口名来自 --flags（CMake 不传 -entry 时缺省 main；显式传了按传的，避免产物谎报入口）。
			std::string entryName = "main";
			for (size_t i = 0; i + 1 < flags.size(); ++i)
				if (flags[i] == "-entry")
					entryName = flags[i + 1];
			// 一枚 shader 一个 SlangContext（与 compute-access 同形）：八枚 compute 全都声明
			// 全局 `push` 与 `main`，塞进同一次编译请求必炸（conflicting declaration /
			// function 'main' already has a body / ambiguous reference to 'push'）。
			//
			// std::map 的键序 = 类型名字典序 ⟹ 确定性排序的一半免费拿到（另一半是字段按 offset
			// 显式 sort）。产物是**已提交文件**且进 SHA1 护栏，不排序 = 每次 just reflect 都可能
			// 产生与语义无关的假 diff。
			std::map<std::string, Knodax::SlangStruct> byType;
			std::map<std::string, ComputeShaderExecMetaRow> execMeta;
			for (const auto& shader : shaderPaths) {
				Knodax::SlangContext ctx;
				std::string diag;
				// 🔴 错误必须归因到具体文件（compute-access 同款）：多 shader 一次调用只转述
				// diag 的话，人会去改最后动过的那一枚。
				if (!ctx.compile(std::vector<std::string>{ shader }, flags, diag)) {
					logger->error("[FAIL] compute-push 编译 {} 失败：{}", shader, diag);
					return 1;
				}
				const std::string base = fs::path(shader).filename().string();
				// 🔴 selectivity 自检（先于一切提取）：判别子必须**恰好**命中 1 个全局参数。
				//   · 命中 0 = 这枚 shader 没有 push constant，或判别子失效；
				//   · 命中 >1 = 判别子过宽，会把 sceneHeader 这类真 ConstantBuffer 一起捞进产物
				//     = 生成一份 shader 里根本不存在的布局。
				// 两种都不是"少一个 struct"的小事，而是产物整体不再等于「shader 的 push 契约」
				// ⟹ 直接失败并点名实测命中数，绝不静默产出一份看起来正常的产物（假绿的入口
				// 往往是"看起来成功"的工具）。
				const std::vector<std::string> names = ctx.queryPushConstParamNames();
				if (names.size() != 1) {
					std::string seen;
					for (const auto& n : names) {
						if (!seen.empty())
							seen += ", ";
						seen += n;
					}
					logger->error("[FAIL] compute-push {}：判别子命中 {} 个 push constant 参数"
						"（应为恰好 1 个；命中名：{}）",
						base, names.size(), names.empty() ? std::string("<无>") : seen);
					return 1;
				}
				auto api = ctx.queryPushConst(names[0]);
				if (!api) {
					logger->error("[FAIL] compute-push {}：push 参数 '{}' 的元素不是 struct"
						"（queryPushConst 拒收）", base, names[0]);
					return 1;
				}
				// 字段按 offset 升序：反射的字段序本就等于声明序，显式排一次是为了让"产物按
				// offset 单调可读"成为不依赖 slang 版本迭代序的性质。
				std::ranges::sort(api->fields, [](const Knodax::SlangField& a, const Knodax::SlangField& b) {
					return a.offset < b.offset;
				});
				logger->info("[OK] compute-push {}: push '{}' -> struct '{}' (size={} {} 字段)",
					base, names[0], api->name, api->size, api->fields.size());
				// 执行元数据（同一次编译遍历的第二/第三份产物）：入口/stage/threadGroup + push 字段表。
				auto ep = ctx.queryEntryPoint(entryName);
				if (!ep) {
					logger->error("[FAIL] compute-push {}：反射不到入口点 '{}'（flags 的 -entry "
						"与实际入口不一致？）——拒绝产出缺入口的元数据", base, entryName);
					return 1;
				}
				if (ep->computeStage && !ep->hasThreadGroup) {
					logger->error("[FAIL] compute-push {}：入口 '{}' 是 compute stage 但反射不到 "
						"非零 [numthreads] 三轴（dims={},{},{}）——拒绝留默认值",
						base, ep->name, ep->threadGroup[0], ep->threadGroup[1], ep->threadGroup[2]);
					return 1;
				}
				ComputeShaderExecMetaRow meta;
				meta.shader = base;
				meta.entry = ep->name;
				meta.stage = ep->stage;
				meta.hasThreadGroup = ep->computeStage && ep->hasThreadGroup;
				meta.threadGroup = ep->threadGroup;
				meta.pushStruct = api->name;
				meta.pushSize = api->size;
				for (const auto& f : api->fields) {
					ComputePushFieldMeta fm;
					fm.name = f.name;
					fm.offset = f.offset;
					fm.size = f.size;
					pushFieldKindOf(f.cppType, fm.kind, fm.enumKind);
					fm.padding = isPaddingFieldName(f.name);
					meta.pushFields.push_back(std::move(fm));
				}
				if (!execMeta.emplace(base, std::move(meta)).second) {
					logger->error("[FAIL] compute-push {}：执行元数据 shader 键重复", base);
					return 1;
				}
				// 同名 struct 撞车 = 产物里两份同名定义（编译期才炸，且错误指向生成物）。
				// 现在不拦，将来加第二枚同 push 类型的 shader 时会拿到一份编不过的产物。
				if (!byType.emplace(api->name, *api).second) {
					logger->error("[FAIL] compute-push {}：struct 名 '{}' 已被前面的输入产出"
						"——产物会出现重复定义，去掉重复输入", base, api->name);
					return 1;
				}
			}
			// 全部 shader 成功才落笔：半途失败留下半份产物 = 下一轮拿它当真相。
			// 生成走**现成模板 + 现成 generator 路径**（types_cppm.inja + generateCppmFromSlang），
			// 空 Schema = 无 slots/constants：本产物只有 struct，没有堆槽与契约常量。
			std::vector<Knodax::SlangStruct> structs;
			structs.reserve(byType.size());
			for (auto& [name, s] : byType)
				structs.push_back(std::move(s));
			std::optional<std::string> cppm =
				Knodax::generateCppmFromSlang(structs, Knodax::Schema{}, templatePath, moduleName);
			if (!cppm) {
				logger->error("[FAIL] compute-push 生成中止（见 [FAIL] 条目）");
				return 1;
			}
			std::ofstream out(outputPath);
			if (!out.is_open()) {
				logger->error("Cannot open output file: {}", outputPath);
				return 1;
			}
			out << *cppm;
			logger->info("[OK] Generated {} ({} 个 push struct)", outputPath, byType.size());
			// 执行元数据两份同源产物（cppm + JSON）：都不传 = 仅产 push struct（既有行为）。
			if (outputMetadataPath.empty() && outputMetadataJsonPath.empty())
				return 0;
			if (!outputMetadataPath.empty()
				&& (metadataModuleName.empty() || metadataTemplatePath.empty())) {
				logger->error("'compute-push' 给了 --output-metadata 就必须给 "
					"--metadata-module-name 与 --metadata-template");
				return 1;
			}
			// symbol prefix 合法性（与 compute-access 同一条：只认标识符片段，纯确定性拼接）。
			if (!symbolPrefix.empty()) {
				const bool validFirst = (symbolPrefix[0] >= 'A' && symbolPrefix[0] <= 'Z')
					|| (symbolPrefix[0] >= 'a' && symbolPrefix[0] <= 'z')
					|| symbolPrefix[0] == '_';
				bool valid = validFirst;
				for (const char c : symbolPrefix)
					if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z')
						  || (c >= 'A' && c <= 'Z') || c == '_'))
						valid = false;
				if (!valid) {
					logger->error("[FAIL] compute-push：--symbol-prefix '{}' 不是合法 C++ 标识符前缀"
						"（只认 [A-Za-z_][A-Za-z0-9_]*）", symbolPrefix);
					return 1;
				}
			}
			const ExecMetaSymbols execSymbols = execMetaSymbolsFor(symbolPrefix);
			const std::string metadataJsonName = outputMetadataJsonPath.empty()
				? fs::path(outputMetadataPath).filename().string()
				: fs::path(outputMetadataJsonPath).filename().string();
			json metaData;
			metaData["module_name"] = metadataModuleName;
			metaData["exec_prefix"] = execSymbols.prefix;
			metaData["exec_lower_prefix"] = execSymbols.lowerPrefix;
			metaData["push_types_module"] = moduleName;
			metaData["metadata_json_name"] = metadataJsonName;
			metaData["shaders"] = json::array();
			json metaJson;
			metaJson["note"] = "compute push/entry/threadGroup 执行元数据；真相源 = Slang 反射"
				"（同一次 compute-push 编译遍历），勿手改";
			metaJson["shaders"] = json::array();
			for (const auto& [base, meta] : execMeta) {
				json fieldsObj = json::array();
				json fieldsJson = json::array();
				for (const auto& f : meta.pushFields) {
					fieldsObj.push_back(json{
						{"name", f.name},
						{"offset", f.offset},
						{"size", f.size},
						{"kind", f.kind},
						{"enumKind", f.enumKind},
						{"padding", f.padding},
					});
					fieldsJson.push_back(json{
						{"name", f.name},
						{"offset", f.offset},
						{"size", f.size},
						{"typeKind", f.kind},
						{"padding", f.padding},
					});
				}
				metaData["shaders"].push_back(json{
					{"shader", meta.shader},
					{"cid", bindingIdentifier(meta.shader)},
					{"entry", meta.entry},
					{"stage", meta.stage},
					{"hasThreadGroup", meta.hasThreadGroup},
					{"threadGroup", json::array({meta.threadGroup[0], meta.threadGroup[1],
						meta.threadGroup[2]})},
					{"threadGroupX", meta.threadGroup[0]},
					{"threadGroupY", meta.threadGroup[1]},
					{"threadGroupZ", meta.threadGroup[2]},
					{"pushStruct", meta.pushStruct},
					{"pushSize", meta.pushSize},
					{"pushFields", fieldsObj},
				});
				metaJson["shaders"].push_back(json{
					{"shader", meta.shader},
					{"entry", meta.entry},
					{"stage", meta.stage},
					{"hasThreadGroup", meta.hasThreadGroup},
					{"threadGroup", json::array({meta.threadGroup[0], meta.threadGroup[1],
						meta.threadGroup[2]})},
					{"pushStruct", meta.pushStruct},
					{"pushSize", meta.pushSize},
					{"pushFields", fieldsJson},
				});
			}
			if (!outputMetadataPath.empty()) {
				std::string text
					= Knodax::renderTemplate(metaData, metadataTemplatePath);
				std::ofstream metaOut(outputMetadataPath);
				if (!metaOut.is_open()) {
					logger->error("Cannot open metadata output file: {}", outputMetadataPath);
					return 1;
				}
				metaOut << text;
				logger->info("[OK] Generated {} ({} 枚 shader 执行元数据)",
					outputMetadataPath, execMeta.size());
			}
			if (!outputMetadataJsonPath.empty()) {
				std::ofstream metaJsonOut(outputMetadataJsonPath);
				if (!metaJsonOut.is_open()) {
					logger->error("Cannot open metadata JSON output file: {}",
						outputMetadataJsonPath);
					return 1;
				}
				metaJsonOut << metaJson.dump(2) << "\n";
				logger->info("[OK] Generated {} ({} 枚 shader 执行元数据 JSON)",
					outputMetadataJsonPath, execMeta.size());
			}
			return 0;
#else
			// 与 slang / compute-access 同一个可归因出口：静默产出空产物 = 消费者按一份
			// "看起来正常"的布局发字段（假绿）。
			logger->error("'compute-push' 子命令不可用：本构建未链接 Slang C API（configure "
				"时未找到 slang.h + libslang-compiler.so/libslang.so，见 tools/CMakeLists.txt 的 "
				"WARNING）。装系统 slang dev 包或 -DKDX_SLANG_SYSTEM=OFF 后重新 just config 再 "
				"just reflect（债-25）");
			return 1;
#endif
		}

		// mathops 子命令（阶段 1 第 4 小步，docs/数学视图_规范.md）：Slang 自由函数签名
		// 校验产物（JSON；入库 + 进 SHA1 护栏）。schema.mathOps 段 = 提取清单 + 交叉
		// 校验期望值，真相源 = 指定 shader 的 import 闭包在 Slang 反射里的自由函数签名。
		// 🔴 不静默产空：schema.mathOps 为空 = exit 1（空产物会让下游拿一份"看起来正常"
		// 的清单去对账——假绿的入口往往是"看起来成功"的工具）。
		if (command == "mathops") {
#ifdef KDX_TOOLS_WITH_SLANG
			if (shaderPaths.empty()) {
				logger->error("[FAIL] mathops 需要至少 1 个 --shader");
				return 1;
			}
			if (schemaPath.empty()) {
				logger->error("--schema is required for 'mathops'");
				return 1;
			}
			if (outputPath.empty()) {
				logger->error("--output is required for 'mathops'");
				return 1;
			}
			Knodax::Schema schema = Knodax::loadSchema(schemaPath);
			if (schema.mathOps.empty()) {
				logger->error("[FAIL] schema.mathOps 为空，拒绝生成空产物（schema: {}）",
					schemaPath);
				return 1;
			}
			if (!validateMathOpsSchema(schema)) {
				logger->error("[FAIL] mathOps schema 校验失败（{} 条 mathOp）",
					schema.mathOps.size());
				return 1;
			}
			// flags：--flags 单串 split（缺省 = kDefaultSlangFlags，含 -no-codegen）；-I 追加
			std::vector<std::string> flags;
			if (slangFlagsStr.empty()) {
				flags = kDefaultSlangFlags;
			} else {
				std::string remaining = slangFlagsStr;
				size_t pos;
				while ((pos = remaining.find(' ')) != std::string::npos) {
					flags.push_back(remaining.substr(0, pos));
					remaining.erase(0, pos + 1);
				}
				if (!remaining.empty())
					flags.push_back(remaining);
			}
			for (const auto& inc : includePaths) {
				flags.push_back("-I");
				flags.push_back(inc);
			}
			// 一枚 shader 一台 SlangContext（同 compute-push 先例）：mathOps 覆盖多个 import
			// 闭包（accumulate_sharpen + rcas），一次编译多个入口会共享全局符号；逐 shader 编译
			// 后按 op 跨上下文查名。
			std::vector<std::unique_ptr<Knodax::SlangContext>> contexts;
			for (const auto& shader : shaderPaths) {
				auto ctx = std::make_unique<Knodax::SlangContext>();
				std::string diag;
				if (!ctx->compile(std::vector<std::string>{ shader }, flags, diag)) {
					logger->error("[FAIL] mathops 编译 {} 失败：{}", shader, diag);
					return 1;
				}
				contexts.push_back(std::move(ctx));
			}
			// 全部 op 校验通过才落笔（半途失败留下半份产物 = 下一轮拿它当真相）。
			std::vector<MathOpResolvedRow> rows;
			for (const auto& op : schema.mathOps) {
				bool foundAny = false;
				// 同一函数可能同时被多个编译单元 import（如 upscale_common 的
				// upscaleRgbToLuma）⟹ 同样签名的多次命中 = 同一个函数，按唯一签名去重；
				// 跨 shader 出现**不同**签名 = 真歧义，必须拒绝。
				std::optional<Knodax::SlangFunction> matched;
				std::string matchedSignature;
				std::string seen;
				for (const auto& ctx : contexts) {
					auto funcs = ctx->queryFunctions(op.entry);
					if (!funcs)
						continue;
					foundAny = true;
					// 候选级拒绝：泛型函数 / out·inout 参数（mathOps 只收纯值非泛型函数）。
					for (const auto& cand : *funcs) {
						if (cand.generic) {
							logger->error("[FAIL] mathOp '{}' entry '{}': 泛型函数不支持"
								"（候选：{}）", op.name, op.entry, mathOpSignatureText(cand));
							return 1;
						}
						for (const auto& p : cand.params) {
							if (!p.out && !p.inOut)
								continue;
							logger->error("[FAIL] mathOp '{}' entry '{}': 含 out/inout 参数"
								"（mathOps 只收纯值参数）（候选：{}）",
								op.name, op.entry, mathOpSignatureText(cand));
							return 1;
						}
						const std::string sig = mathOpSignatureText(cand);
						if (!seen.empty())
							seen += "; ";
						seen += sig;
						if (!mathOpMatches(op, cand))
							continue;
						if (!matched) {
							matched = cand;
							matchedSignature = sig;
						} else if (sig != matchedSignature) {
							logger->error("[FAIL] mathOp '{}' entry '{}' 歧义：跨 shader 反射到"
								"两个不同签名（{} 与 {}）", op.name, op.entry,
								matchedSignature, sig);
							return 1;
						}
					}
				}
				if (!foundAny) {
					logger->error("[FAIL] mathOp '{}' function '{}' not found in compiled "
						"reflection", op.name, op.entry);
					return 1;
				}
				if (!matched) {
					logger->error("[FAIL] mathOp '{}' entry '{}' 签名不匹配：schema 期望 "
						"({} params) -> {}；反射到：{}", op.name, op.entry, op.params.size(),
						op.returnType, seen);
					return 1;
				}
				logger->info("[PASS] mathOp '{}' entry '{}' {} -> {}", op.name, op.entry,
					mathOpParamListText(*matched), matched->returnCppType);
				rows.push_back(MathOpResolvedRow{ &op, *matched });
			}
			std::ofstream out(outputPath);
			if (!out.is_open()) {
				logger->error("Cannot open output file: {}", outputPath);
				return 1;
			}
			out << mathOpsProductText(rows);
			logger->info("[OK] Generated {} ({} 条 mathOp 签名)", outputPath, rows.size());
			return 0;
#else
			logger->error("'mathops' 子命令不可用：本构建未链接 Slang C API（configure 时未找到 "
				"slang.h + libslang-compiler.so/libslang.so，见 tools/CMakeLists.txt 的 WARNING）。"
				"装系统 slang dev 包或 -DKDX_SLANG_SYSTEM=OFF 后重新 just config 再 just reflect"
				"（债-25）");
			return 1;
#endif
		}

		// validate / generate 走 JSON 路径；render 两种输入都收（--json 或 --lua）。
		// 🔴 --lua 与 --json 互斥而不是"后者覆盖前者"：同一份数据有两个来源时，改哪个都"看起来生效"，
		// 那正是本管线要杀掉的形态。
		if (!luaPath.empty() && !jsonPath.empty()) {
			logger->error("'render' 的 --lua 与 --json 互斥（一次生成只准有一个输入）");
			return 1;
		}
		if (!luaPath.empty() && command != "render") {
			logger->error("--lua 目前只服务 'render' 子命令（{} 走的是 slang 反射 / JSON 输入面）", command);
			return 1;
		}
		if (command == "render" && luaPath.empty() && jsonPath.empty()) {
			logger->error("'render' 需要 --json 或 --lua 之一作为输入");
			return 1;
		}
		json reflection = json::object();
		if (command == "render" && !luaPath.empty()) {
			if (!fs::exists(luaPath)) {
				logger->error("Lua source not found: {}", luaPath);
				return 1;
			}
			reflection = Knodax::loadLuaToJson(luaPath);
			logger->debug("Loaded Lua source: {}", luaPath);
		} else {
			if (jsonPath.empty() || !fs::exists(jsonPath)) {
				logger->error("Reflection JSON not found: {}", jsonPath);
				return 1;
			}
			std::ifstream jsonFile(jsonPath);
			reflection = json::parse(jsonFile);
			// 用 contains 兜住：`reflection["parameters"]` 对非 const json 是**插入**语义，
			// 一条 debug 日志会把 "parameters": null 写进 render --lua 的 JSON 产物里。
			if (reflection.contains("parameters"))
				logger->debug("Loaded reflection JSON: {} parameters", reflection["parameters"].size());
		}

		if (command == "validate") {
			if (vm["schema"].empty()) {
				logger->error("--schema is required for 'validate'");
				return 1;
			}
			auto schema = Knodax::loadSchema(schemaPath);
			bool ok = Knodax::validateSchema(reflection, schema);
			if (ok) {
				logger->info("[PASS] Schema validation passed");
				return 0;
			} else {
				logger->error("[FAIL] Schema validation failed");
				return 1;
			}

		} else if (command == "generate") {
			if (outputPath.empty()) {
				logger->error("--output is required for 'generate'");
				return 1;
			}
			if (moduleName.empty()) {
				logger->error("--module-name is required for 'generate'");
				return 1;
			}
			if (templatePath.empty()) {
				logger->error("--template is required for 'generate'");
				return 1;
			}

			// schema 必传：缺省 = 跳过校验直接生成（不安全模式，旧实现静默放行；
			// CMake 恒传 --schema，仅 CLI 误用会踩）
			if (vm["schema"].empty()) {
				logger->error("--schema is required for 'generate' (skips validation otherwise)");
				return 1;
			}
			Knodax::Schema schema = Knodax::loadSchema(schemaPath);
			if (!Knodax::validateSchema(reflection, schema)) {
				logger->error("[FAIL] Schema validation failed before generation");
				return 1;
			}
			logger->info("[PASS] Schema validation passed, generating .cppm");

			std::optional<std::string> cppm = Knodax::generateCppm(reflection, schema, templatePath, moduleName);
			if (!cppm) {
				logger->error("[FAIL] Generation aborted by layout validation — see [FAIL] entries");
				return 1;
			}
			std::ofstream out(outputPath);
			if (!out.is_open()) {
				logger->error("Cannot open output file: {}", outputPath);
				return 1;
			}
			out << *cppm;
			logger->info("[OK] Generated {}", outputPath);
			return 0;

		} else if (command == "render") {
			if (outputPath.empty()) {
				logger->error("--output is required for 'render'");
				return 1;
			}
			if (templatePath.empty()) {
				logger->error("--template is required for 'render'");
				return 1;
			}

			std::string cppm = Knodax::renderTemplate(reflection, templatePath);
			std::ofstream out(outputPath);
			if (!out.is_open()) {
				logger->error("Cannot open output file: {}", outputPath);
				return 1;
			}
			out << cppm;
			logger->info("[OK] Rendered {}", outputPath);
			// 第二份产物：同一份输入数据序列化成 JSON（docs/rpc_单源_plan.md §2）。
			// 与 .cppm **同一次生成** ⟹ 结构上不可能互不一致（不一致只可能是有人手改其中一份，
			// 那由 rules_rpc 面 1 逐条对账兜）。dump(2) 的键序 = 字典序（nlohmann 的 map 后端），
			// 每次生成逐字节相同 ⟹ 进 SHA1 护栏不会自己制造噪声。
			if (!outputJsonPath.empty()) {
				std::ofstream jsonOut(outputJsonPath);
				if (!jsonOut.is_open()) {
					logger->error("Cannot open output JSON file: {}", outputJsonPath);
					return 1;
				}
				jsonOut << reflection.dump(2) << "\n";
				logger->info("[OK] Rendered {}", outputJsonPath);
			}
			return 0;

		} else {
			logger->error("Unknown command: {}", command);
			printUsage();
			return 1;
		}

	} catch (const po::error& e) {
		logger->error("Error: {}", e.what());
		printUsage();
		return 1;
	} catch (const std::exception& e) {
		logger->error("Error: {}", e.what());
		return 1;
	}
}
