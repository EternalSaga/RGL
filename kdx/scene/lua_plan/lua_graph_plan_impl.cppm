module lua_graph_plan:impl;

import lua_graph_plan;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import lua_graph_plan_builder;  // GraphPlan / PassBuilder / AttachmentBuilder / 会话句柄
import lua_graph_plan_bindings;  // 生成的 Borrowable/Method 注册（apigen）
import lua_graph_vocabulary;    // 生成的 rg.name 常量 + 格式词表
import file_io;                 // 文件 IO 唯一出口（整读脚本源）
import kdxstd;
import render_graph;
import render_graph_features;
import render_graph_runtime_plan;  // builtinRuntimeResourcePlan（rg.entry 的单一来源）
import math_view;               // ExtentSpec（prelude 工厂）/ ViewSpecId
import pass_vocabulary;  // kAllPassStates / kComputePassStates（rg.state 的内建单一来源；扩展词表经 render_graph_features 追加）
import lua.embed;
import lua_config;
import lua_roles_generated;

// lua_graph_plan 的实现分区：宿主 State + FFI 类型/方法注册 + `rg` 枚举 prelude。
//
// ## 对象模型（W2b-2）
//
// `graph_new()` 返回 `Borrowed<GraphPlan>`；pass/attachment 都是 `Borrowed` builder，
// 方法返回自身借用句柄可链式调用。Lua 侧不再有 `plan_append_attachment("...", "offscreen")`
// 这种字符串命令流；枚举走 `Scalar<Enum>`，prelude 在**独立 chunk** 里建 `global rg` 常量表，
// 用户脚本从 line 1 开始（错误行号不偏移）。
//
// ## 生命周期 / 错误
//
// GraphPlan 是 evaluate 的栈对象；Borrowed 句柄只活本次调用（lua_cpp epoch 兜底）。
// builder 调用不 abort：未知附件/非法 workgroup = 记一条 invalidEdit 拒绝（首条生效），
// `finish()` 把拒绝原样带出；`refuse` 可覆盖自动拒绝。

namespace Knodax {

/** 单次 plan 求值的指令预算（死循环/恶意脚本的硬闸；S1 负例实测能拦住）。 */
constexpr int64_t kPlanInstructionBudget = 2'000'000;

/** graph_new 的宿主上下文：`plan` 只在一次 evaluate 内非空。 */
struct PlanHostContext {
	GraphPlan* plan = nullptr;
};

namespace {

/** `graph_new()` → `Borrowed<GraphPlan>`（宿主在 evaluate 里创建/持有）。 */
lua::ffi::Borrowed<GraphPlan> ffiGraphNew(PlanHostContext& context) {
	return lua::ffi::Borrowed<GraphPlan>{context.plan};
}

/**
 * 把 Lua 整数包成**已注册的强类型枚举标量**：`rg.*` 常量必须是 Scalar 类型，裸整数
 * 会被 FFI 拒绝（实测 "RgAttachmentKind expected, got number"）。prelude 调这些函数
 * 生成 `rg.kind.*` / `rg.usage.*` 等常量表。
 * @tparam E 已由 `state.Scalar<E>` 注册的枚举
 * @param value 枚举的整数值（prelude 从 C++ 枚举现取，不手抄）
 * @return 强类型枚举值
 */
template <class E>
E wrapEnum(int64_t value) {
	return static_cast<E>(value);
}

/**
 * 词表值的 Lua 键：非标识符字符换成 `_`（`aa.taa` → `aa_taa`），数字开头补 `_`。
 * @param word 原始词表值
 * @return 可作 Lua 表键的标识符
 */
std::string vocabularyKey(std::string_view word) {
	std::string key{word};
	for (char& c : key)
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
				|| (c >= '0' && c <= '9') || c == '_'))
			c = '_';
	if (!key.empty() && key[0] >= '0' && key[0] <= '9')
		key.insert(key.begin(), '_');
	return key;
}

/**
 * 拼一个词表键：vocabularyKey(值)，合法标识符键直接写、否则写 `["..."]`。
 * @param out 正在拼的 Lua 源
 * @param word 词表值
 */
void appendVocabularyKey(std::string& out, std::string_view word) {
	const std::string key = vocabularyKey(word);
	const bool identifier = !key.empty() && !(key[0] >= '0' && key[0] <= '9')
		&& std::ranges::all_of(key, [](char c) {
			   return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
				   || (c >= '0' && c <= '9') || c == '_';
		   });
	if (identifier) {
		out += key;
	} else {
		out += "[\"";
		out += key;
		out += "\"]";
	}
}

/**
 * 拼一个词表项：键 = vocabularyKey(值)，值保持原文。
 * 合法标识符键用点访问（`aa_taa = "aa.taa"`），否则用 `["..."]`。
 * @param out 正在拼的 Lua 源
 * @param word 词表值
 */
void appendVocabularyEntry(std::string& out, std::string_view word) {
	appendVocabularyKey(out, word);
	out += " = \"";
	out += word;
	out += "\"";
}

/**
 * 把一张字符串词表拼成 Lua 表项：`label = { key = "value", ... }`。
 * 键见 vocabularyKey（`aa.taa` → `aa_taa`），值保持原文。
 * @param out 正在拼的 Lua 源
 * @param label 表名（name/state/format/feature/draw）
 * @param words 词表（顺序保留；重复值由调用方去重）
 */
void appendStringVocabulary(std::string& out, std::string_view label,
	std::span<const std::string_view> words) {
	out += "  ";
	out += label;
	out += " = {";
	bool first = true;
	for (std::string_view word : words) {
		if (!first)
			out += ", ";
		first = false;
		appendVocabularyEntry(out, word);
	}
	out += "},\n";
}

/** ExtentSpec 工厂（Lua `rg.extent.*` 的落地；16B 不透明 Aggregate，不暴露字段）。 */
/** `rg.extent.render(scale)` 工厂：render 基准 ExtentSpec。 */
ExtentSpec ffiExtentRender(double scale) {
	ExtentSpec spec{};
	spec.kind = ExtentKind::render;
	spec.scale = static_cast<float>(scale);
	return spec;
}

/** `rg.extent.swapchain(scale)` 工厂：swapchain 基准 ExtentSpec。 */
ExtentSpec ffiExtentSwapchain(double scale) {
	ExtentSpec spec{};
	spec.kind = ExtentKind::swapchain;
	spec.scale = static_cast<float>(scale);
	return spec;
}

/** `rg.extent.scaled(base, scale)` 工厂：非 fixed 档按比例缩放，fixed 原样返回。 */
ExtentSpec ffiExtentScaled(ExtentSpec base, double scale) {
	if (base.kind != ExtentKind::fixed)
		base.scale = base.scale * static_cast<float>(scale);
	return base;
}

/** `rg.extent.fixed(w, h)` 工厂：独立固定分辨率（非正值留 0 由校验器拒绝）。 */
ExtentSpec ffiExtentFixed(int64_t width, int64_t height) {
	ExtentSpec spec{};
	spec.kind = ExtentKind::fixed;
	spec.scale = 1.0f;
	spec.width = width > 0 ? static_cast<uint32_t>(width) : 0u;
	spec.height = height > 0 ? static_cast<uint32_t>(height) : 0u;
	return spec;
}

/** 把 (name, enum value) 词表拼成 Lua 枚举表（值 = wrapEnum 后的强类型 Scalar）。 */
void appendEnumValueVocabulary(std::string& out, std::string_view label,
	std::string_view wrapName, auto&& vocabulary) {
	out += "  ";
	out += label;
	out += " = {";
	bool first = true;
	for (const auto& entry : vocabulary) {
		if (!first)
			out += ", ";
		first = false;
		appendVocabularyKey(out, entry.first);
		out += " = ";
		out += wrapName;
		out += "(";
		out += std::to_string(static_cast<int64_t>(entry.second));
		out += ")";
	}
	out += "},\n";
}

/** 拼一段门牌词表：`key = wrapper(值)`（NamedViewSpecId 视图词表用）。 */
template <class Entry>
void appendHandleVocabulary(std::string& out, bool& first, const std::vector<Entry>& entries,
	std::string_view wrapper) {
	for (const Entry& entry : entries) {
		if (!first)
			out += ", ";
		first = false;
		appendVocabularyKey(out, entry.name);
		out += " = ";
		out += wrapper;
		out += "(";
		out += std::to_string(static_cast<int64_t>(static_cast<uint32_t>(entry.id)));
		out += ")";
	}
}

/** 把一段字符串词表按出现序并入 out（已存在不重复加）。 */
template <class Range>
void appendUniqueWords(std::vector<std::string_view>& out, const Range& words) {
	for (const auto& word : words) {
		const std::string_view view{word};
		if (std::ranges::find(out, view) == out.end())
			out.push_back(view);
	}
}

/** 收集 rg.state：StateKit 全量 + 内建 compute 词表 + 已注册扩展词表（去重保值）。 */
std::vector<std::string_view> collectPreludeStates() {
	std::vector<std::string_view> out;
	for (const RgStateName& entry : kAllPassStates)
		if (std::ranges::find(out, entry.name) == out.end())
			out.push_back(entry.name);
	appendUniqueWords(out, kComputePassStates);
	appendUniqueWords(out, graphExtensionComputePassStates());
	return out;
}

/** 收集 rg.name：生成的内建常量 + 扩展名字 + 全部 state（去重保值）。 */
std::vector<std::string_view> collectPreludeNames(
	const std::vector<std::string_view>& states) {
	std::vector<std::string_view> out;
	appendUniqueWords(out, kRgNameVocabulary);
	appendUniqueWords(out, graphExtensionVocabularyNames());
	appendUniqueWords(out, states);
	return out;
}

/** 收集 rg.feature：生成的内建特性 id + 已注册扩展声明 id（去重保值）。 */
std::vector<std::string_view> collectPreludeFeatures() {
	std::vector<std::string_view> out;
	appendUniqueWords(out, kRgFeatureVocabulary);
	appendUniqueWords(out, graphExtensionVocabularyFeatureIds());
	return out;
}

/** 收集 rg.entry：已规划的 fullscreen 条目变体名（base 条目 = 空 entryState，不重复列）。 */
std::vector<std::string> collectPreludeEntries() {
	const RgRuntimeResourcePlan entryPlan = builtinRuntimeResourcePlan();
	std::vector<std::string> out;
	for (const RgEntryVariant& variant : entryPlan.entryVariants)
		if (std::ranges::find(out, variant.stateName) == out.end())
			out.push_back(variant.stateName);
	return out;
}

/** 枚举 prelude：`global rg = { kind={...}, pass={...}, ... }`（独立 chunk，不偏移用户行号）。 */
std::string makeEnumPrelude() {
	const auto v = [](auto value) { return std::to_string(static_cast<int>(value)); };
	const auto kind = [&](RgAttachmentKind e) { return "rg_kind(" + v(e) + ")"; };
	const auto pass = [&](RgPassKind e) { return "rg_pass(" + v(e) + ")"; };
	const auto usage = [&](RgUsage e) { return "rg_usage(" + v(e) + ")"; };
	const auto load = [&](RgLoadOp e) { return "rg_load(" + v(e) + ")"; };
	const auto store = [&](RgStoreOp e) { return "rg_store(" + v(e) + ")"; };
	const auto refusal = [&](RgRefusalCode e) { return "rg_refusal(" + v(e) + ")"; };
	const auto lookup = [&](PlanLookupError e) { return "rg_lookup(" + v(e) + ")"; };
	const auto extentBase = [&](RgAttachmentExtentBase e) {
		return "rg_extent_base(" + v(e) + ")";
	};
	std::string s;
	s.reserve(5200);
	s += "global rg = {\n";
	s += "  kind = { swapchain=" + kind(RgAttachmentKind::swapchain) + ", depth="
		+ kind(RgAttachmentKind::depth) + ", offscreen=" + kind(RgAttachmentKind::offscreen)
		+ ", depthOffscreen=" + kind(RgAttachmentKind::depthOffscreen) + ", buffer="
		+ kind(RgAttachmentKind::buffer) + ", accelerationStructure="
		+ kind(RgAttachmentKind::accelerationStructure) + " },\n";
	s += "  extentBase = { render=" + extentBase(RgAttachmentExtentBase::render)
		+ ", swapchain=" + extentBase(RgAttachmentExtentBase::swapchain) + " },\n";
	s += "  pass = { drawMesh=" + pass(RgPassKind::drawMesh) + ", blit="
		+ pass(RgPassKind::blit) + ", drawLight=" + pass(RgPassKind::drawLight) + ", compute="
		+ pass(RgPassKind::compute) + ", graphics=" + pass(RgPassKind::graphics) + " },\n";
	s += "  usage = { colorWrite=" + usage(RgUsage::colorWrite) + ", depthWrite="
		+ usage(RgUsage::depthWrite) + ", sampleRead=" + usage(RgUsage::sampleRead)
		+ ", transferRead=" + usage(RgUsage::transferRead) + ", transferWrite="
		+ usage(RgUsage::transferWrite) + ", storageRead=" + usage(RgUsage::storageRead)
		+ ", storageWrite=" + usage(RgUsage::storageWrite) + ", storageImageRead="
		+ usage(RgUsage::storageImageRead) + ", storageImageWrite="
		+ usage(RgUsage::storageImageWrite) + ", storageImageReadWrite="
		+ usage(RgUsage::storageImageReadWrite) + ", asRead=" + usage(RgUsage::asRead)
		+ ", asBuildWrite=" + usage(RgUsage::asBuildWrite) + ", asCopyWrite="
		+ usage(RgUsage::asCopyWrite) + " },\n";
	s += "  load = { clear=" + load(RgLoadOp::clear) + ", load=" + load(RgLoadOp::load)
		+ " },\n";
	s += "  store = { store=" + store(RgStoreOp::store) + ", dontCare="
		+ store(RgStoreOp::dontCare) + " },\n";
	s += "  refusal = { none=" + refusal(RgRefusalCode::none) + ", invalidEdit="
		+ refusal(RgRefusalCode::invalidEdit) + ", missingAnchor="
		+ refusal(RgRefusalCode::missingAnchor) + ", missingRole="
		+ refusal(RgRefusalCode::missingRole) + ", nameCollision="
		+ refusal(RgRefusalCode::nameCollision) + ", orderConflict="
		+ refusal(RgRefusalCode::orderConflict) + ", providesMismatch="
		+ refusal(RgRefusalCode::providesMismatch) + " },\n";
	s += "  lookup = { notFound=" + lookup(PlanLookupError::notFound) + " },\n";
	// rg.view：math_view_catalog 的门牌词表（名字现取目录，不手抄）。
	s += "  view = {";
	{
		bool first = true;
		appendHandleVocabulary(s, first, graphPlanImageViewSpecIds(), "rg_view_spec");
		appendHandleVocabulary(s, first, graphPlanBufferViewSpecIds(), "rg_view_spec");
	}
	s += "},\n";
	// rg.extent：ExtentSpec 工厂（不透明 Aggregate，不暴露字段）。
	s += "  extent = {\n";
	s += "    render = function(scale) return rg_extent_render(scale or 1.0) end,\n";
	s += "    swapchain = function(scale) return rg_extent_swapchain(scale or 1.0) end,\n";
	s += "    scaled = function(base, scale) return rg_extent_scaled(base, scale) end,\n";
	s += "    fixed = function(w, h) return rg_extent_fixed(w, h) end,\n";
	s += "  },\n";
	// rg.name / rg.state / rg.format：全部来自 C++ 单一来源。name = k*Name 常量 +
	// state 名（pass 名与 state 同源）+ 已注册扩展词表；state = pass 词表 + 扩展词表；
	// format = 格式词表；feature = 内置目录 id + 扩展声明 id。
	const std::vector<std::string_view> states = collectPreludeStates();
	const std::vector<std::string_view> names = collectPreludeNames(states);
	const std::vector<std::string_view> features = collectPreludeFeatures();
	const std::vector<std::string> entryNames = collectPreludeEntries();
	std::vector<std::string_view> entries;
	entries.reserve(entryNames.size());
	for (const std::string& name : entryNames)
		entries.push_back(name);
	appendStringVocabulary(s, "name", names);
	appendStringVocabulary(s, "state", states);
	appendStringVocabulary(s, "entry", entries);
	appendEnumValueVocabulary(s, "image_format", "rg_image_format", kRgImageFormatVocabulary);
	appendEnumValueVocabulary(s, "depth_format", "rg_depth_format", kRgDepthFormatVocabulary);
	appendStringVocabulary(s, "feature", features);
	appendStringVocabulary(s, "draw", kRgDrawVocabulary);
	s += "}\n";
	return s;
}

/** 注册整份 FFI 面（类型先于方法；同一台 State 只注册一次）。 */
void registerPlanFfi(lua::embed::State& state, PlanHostContext& context) {
	// 枚举/聚合体 + Borrowable + Method 全部由 apigen 从 tools/lua_graph_plan_api.hpp 生成
	// （手写 Scalar/Method 行 = 0；改 API = 改头文件 + just lua-graph-api）。生成的 types
	// 段先注册 Scalar/Aggregate，再注册 Borrowable/Method（注册期解析类型 id 的顺序承重）。
	registerGraphPlanBindings(state);

	// prelude 的 `rg.*` 常量走这些包装器：返回已注册 Scalar 类型，裸整数会被 FFI 拒绝。
	state.Extern("rg_kind", &wrapEnum<RgAttachmentKind>);
	state.Extern("rg_pass", &wrapEnum<RgPassKind>);
	state.Extern("rg_usage", &wrapEnum<RgUsage>);
	state.Extern("rg_load", &wrapEnum<RgLoadOp>);
	state.Extern("rg_store", &wrapEnum<RgStoreOp>);
	state.Extern("rg_refusal", &wrapEnum<RgRefusalCode>);
	state.Extern("rg_lookup", &wrapEnum<PlanLookupError>);
	state.Extern("rg_extent_base", &wrapEnum<RgAttachmentExtentBase>);
	state.Extern("rg_image_format", &wrapEnum<ImageFormat>);
	state.Extern("rg_depth_format", &wrapEnum<DepthFormat>);
	state.Extern("rg_view_spec", &wrapEnum<ViewSpecId>);
	state.Extern("rg_extent_render", &ffiExtentRender);
	state.Extern("rg_extent_swapchain", &ffiExtentSwapchain);
	state.Extern("rg_extent_scaled", &ffiExtentScaled);
	state.Extern("rg_extent_fixed", &ffiExtentFixed);

	state.Extern("graph_new", context, &ffiGraphNew);

}

}  // namespace

/**
 * 宿主的实现体：State + plan 函数句柄 + extern context。
 *
 * 成员序承重（同 physics_script）：context 先声明 ⟹ 最后析构，State 的 __gc 终结器
 * 仍能读到宿主指针；plan 句柄排在 state 之后 ⟹ 先于 State 释放。
 */
struct LuaGraphPlanHost::Impl {
	PlanHostContext context;
	std::unique_ptr<lua::embed::State> state;
	lua::embed::LuaFunction plan;

	/**
	 * 新建一台已注册 plan FFI 的 State（每次 load 一台；重复注册会因短名重复 abort）。
	 * 期望角色由调用方按用途传入（feature / base / stylized），prelude chunk 仍豁免。
	 */
	[[nodiscard]] std::unique_ptr<lua::embed::State> makeState(const LuaRole& expectedRole) {
		auto fresh = std::make_unique<lua::embed::State>(lua::embed::Lib::External);
		requireLuaRole(*fresh, expectedRole, "@rg_prelude");
		registerPlanFfi(*fresh, context);
		return fresh;
	}
};

LuaGraphPlanHost::LuaGraphPlanHost() : impl(std::make_unique<Impl>()) {}

LuaGraphPlanHost::~LuaGraphPlanHost() = default;

LuaGraphPlanHost::LuaGraphPlanHost(LuaGraphPlanHost&& other) noexcept = default;

LuaGraphPlanHost& LuaGraphPlanHost::operator=(LuaGraphPlanHost&& other) noexcept = default;

bool LuaGraphPlanHost::load(std::string_view path, const LuaRole& expectedRole,
	std::string& error) {
	error.clear();
	if (!impl) {
		error = "lua graph plan host is not initialized";
		return false;
	}
	auto source = file_io::readText(path);
	if (!source) {
		error = "cannot open lua script '" + std::string{path} + "'";
		return false;
	}
	// 候选 State 先装角色策略、再解析（顶层零副作用）⟹ 失败时旧脚本原样保留。
	auto candidate = impl->makeState(expectedRole);
	candidate->set_budget(kPlanInstructionBudget);
	// 枚举常量表走**独立 chunk**（global rg），用户脚本行号仍从 1 开始。
	const std::string prelude = makeEnumPrelude();
	const auto preludeResult = candidate->run(prelude, "@rg_prelude");
	if (!preludeResult.ok) {
		error = "lua graph plan prelude failed: " + preludeResult.message;
		return false;
	}
	const std::string chunk = "@" + std::string{path};
	auto result = candidate->run_values(*source, chunk);
	if (!result.outcome.ok) {
		error = result.outcome.message;
		if (result.outcome.over_budget)
			error += " (instruction budget exhausted)";
		return false;
	}
	if (result.values.empty() || !result.values.front().is_table()) {
		error = "script must `return { plan = function() ... end }`";
		return false;
	}
	const auto entry = *result.values.front().as_table();
	const auto planValue = entry.get("plan");
	const auto planFunction = planValue.as_function();
	if (!planFunction) {
		error = "script entry table is missing function 'plan'";
		return false;
	}
	// 换入：先把旧句柄的根放掉，再销毁旧 State，最后钉住新句柄。
	impl->plan = {};
	impl->state = std::move(candidate);
	impl->plan = *planFunction;
	return true;
}

RgFeaturePlan LuaGraphPlanHost::evaluate(const RgGraphDesc& base, const RgPlanInput& input,
	std::string& error) {
	error.clear();
	if (!impl || !impl->state || !impl->plan.valid()) {
		error = "lua graph plan host is not loaded";
		RgFeaturePlan refused;
		refused.refusal.code = RgRefusalCode::invalidEdit;
		refused.refusal.feature = "lua_graph_plan";
		refused.refusal.message = error;
		return refused;
	}
	GraphPlan plan{base, input};
	impl->context.plan = &plan;
	impl->state->set_budget(kPlanInstructionBudget);
	const auto result = impl->state->call(impl->plan);
	impl->context.plan = nullptr;
	if (!result.outcome.ok) {
		error = result.outcome.message;
		if (result.outcome.over_budget)
			error += " (instruction budget exhausted)";
		plan.refuse(RgRefusalCode::invalidEdit, error);
	}
	return plan.finish();
}

}  // namespace Knodax
