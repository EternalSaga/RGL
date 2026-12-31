module;
/**
 * test_upscale_param_registry —— 阶段 2 自家上采样参数注册表契约（kdxbase，零设备；`just test`）。
 *
 * ## 被测契约
 *  1. 唯一性/形状：名字唯一、分量数 1..3、默认值落在合法域、域上下界有序；
 *  2. 首期训练集合精确 = 5 旋钮 + sharpness；enableSharpening 是宿主硬门（非首期）；
 *     5 旋钮存储 = pushConstant，sharpness = rcasConfigPush，其余 = shaderConstant；
 *  3. 默认值单一来源对账：5 旋钮 == `FsrTuning{}` == `UpscaleTunables{}`，
 *     sharpness/enableSharpening == `UpscaleTunables{}`；
 *     5 旋钮合法域 == `docs/FSR纳入自身_规范.md §4` 的解析期域；
 *  4. shader 常量/内联数值对账：`sourceFile` 含 `sourceAnchor`（源码声明/表达式未漂），
 *     `valueFormula` 用注册表自身求值（支持数字/标识符/四则/float2/float3）== 默认值；
 *  5. 完整性：`upscale_common.slang` 每个 `static const ... k*` 名字都在注册表里；
 *     计划点名的候选常量（kDisocclusion*、kThinFeature* 等）逐一在册；
 *  6. 域判定函数：边界内/越界/NaN/Inf 正反例；
 *  7. 阶段 3B-2b-3 反向完备性声明：首期 6 项（集合恰 = 5 旋钮 + sharpness）各声明
 *     前向消费 pass / adjoint pass / seed 链 / readout 语义字段槽 / 结构性零口径；
 *     结构性零清单恰 = {reactiveness_scale, accumulation_added_per_frame}；
 *     enableSharpening 不在首期/不在 dParams/无完备性声明；readout[6..8]（rcasConfigGrad[1..3]）
 *     与 readout[9..11] padding 无首期参数映射；校验器纯函数正反锚。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   M1. 删/改任一 shader 常量名或数值 → 组 4 源码锚/公式对账红；
 *   M2. 5 旋钮默认值另抄一份数字（与 FsrTuning/UpscaleTunables 不同）→ 组 3 红；
 *   M3. 新增首期训练项或把 enableSharpening 标成 true → 组 2 集合断言红；
 *   M4. 注册表漏掉 upscale_common 新增常量 → 组 5 完整性红；
 *   M5. 域判定不拒 NaN/Inf 或边界差一 → 组 6 正反例红；
 *   M6. 删首期完备性声明/漏 adjoint pass/重复 gradFieldIndex/漏结构性零 reason/
 *       把非首期参数标 firstPhase/改错前向或 seed 链 → 组 7 校验器必判红（正反锚实测）；
 *   M7. gradFieldIndex 与 readout 语义槽错位 → 组 7 distinct 标记值对账红。
 */
#include <doctest/doctest.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

export module test_upscale_param_registry;

import kdxstd;
import runtime_config;
import file_io;
import upscale_types;
import upscale_params;
import upscale_trainable_params;  // 阶段 3B-1：UpscaleTrainableParams（反射生成契约）
import upscale_param_registry;

namespace Knodax {
namespace {

struct FormulaResult {
	std::array<double, 3> value{0.0, 0.0, 0.0};
	int count = 1;
	bool ok = true;
	std::string error;
};

struct FormulaParser {
	std::string_view src;
	std::size_t pos = 0;
	std::span<const UpscaleParamSpec> specs;

	void skipWs() {
		while (pos < src.size() && (src[pos] == ' ' || src[pos] == '\t'))
			++pos;
	}

	bool eat(char c) {
		skipWs();
		if (pos < src.size() && src[pos] == c) {
			++pos;
			return true;
		}
		return false;
	}

	FormulaResult parseResult() {
		FormulaResult r = parseExpr();
		skipWs();
		if (pos != src.size() && r.ok) {
			r.ok = false;
			r.error = "trailing chars: " + std::string(src.substr(pos));
		}
		return r;
	}

	FormulaResult parseExpr() {
		FormulaResult lhs = parseTerm();
		while (lhs.ok) {
			skipWs();
			if (pos >= src.size() || (src[pos] != '+' && src[pos] != '-')) break;
			const char op = src[pos++];
			FormulaResult rhs = parseTerm();
			if (!rhs.ok) return rhs;
			for (int i = 0; i < std::max(lhs.count, rhs.count); ++i) {
				const double a = lhs.value[std::min(i, lhs.count - 1)];
				const double b = rhs.value[std::min(i, rhs.count - 1)];
				lhs.value[i] = op == '+' ? a + b : a - b;
			}
			lhs.count = std::max(lhs.count, rhs.count);
		}
		return lhs;
	}

	FormulaResult parseTerm() {
		FormulaResult lhs = parseFactor();
		while (lhs.ok) {
			skipWs();
			if (pos >= src.size() || (src[pos] != '*' && src[pos] != '/')) break;
			const char op = src[pos++];
			FormulaResult rhs = parseFactor();
			if (!rhs.ok) return rhs;
			for (int i = 0; i < std::max(lhs.count, rhs.count); ++i) {
				const double a = lhs.value[std::min(i, lhs.count - 1)];
				const double b = rhs.value[std::min(i, rhs.count - 1)];
				lhs.value[i] = op == '*' ? a * b : a / b;
			}
			lhs.count = std::max(lhs.count, rhs.count);
		}
		return lhs;
	}

	FormulaResult parseFactor() {
		skipWs();
		FormulaResult r;
		if (pos >= src.size()) {
			r.ok = false; r.error = "unexpected end";
			return r;
		}
		if (src[pos] == '-') {
			++pos;
			r = parseFactor();
			for (int i = 0; i < r.count; ++i) r.value[i] = -r.value[i];
			return r;
		}
		if (src[pos] == '+') {
			++pos;
			return parseFactor();
		}
		if (src[pos] == '(') {
			++pos;
			r = parseExpr();
			if (!eat(')')) { r.ok = false; r.error = "missing )"; }
			return r;
		}
		if (std::isdigit(static_cast<unsigned char>(src[pos]))) {
			const char* begin = src.data() + pos;
			char* end = nullptr;
			if (src[pos] == '0' && pos + 1 < src.size()
				&& (src[pos + 1] == 'x' || src[pos + 1] == 'X')) {
				const long v = std::strtol(begin, &end, 16);
				r.value[0] = static_cast<double>(v);
			} else {
				r.value[0] = std::strtod(begin, &end);
			}
			if (end == begin) { r.ok = false; r.error = "bad number"; return r; }
			pos += static_cast<std::size_t>(end - begin);
			return r;
		}
		// identifier / floatN(...)
		const std::size_t start = pos;
		while (pos < src.size()
			&& (std::isalnum(static_cast<unsigned char>(src[pos])) || src[pos] == '_'))
			++pos;
		if (pos == start) { r.ok = false; r.error = "unexpected char"; return r; }
		const std::string_view ident = src.substr(start, pos - start);
		if (ident == "float2" || ident == "float3") {
			const int want = ident == "float2" ? 2 : 3;
			if (!eat('(')) { r.ok = false; r.error = "missing ("; return r; }
			r.value = {0.0, 0.0, 0.0};
			r.count = want;
			for (int i = 0; i < want; ++i) {
				FormulaResult c = parseExpr();
				if (!c.ok) return c;
				r.value[i] = c.value[0];
				if (i + 1 < want && !eat(',')) {
					r.ok = false; r.error = "missing ,";
					return r;
				}
			}
			if (!eat(')')) { r.ok = false; r.error = "missing )"; }
			return r;
		}
		return lookup(ident);
	}

	FormulaResult lookup(std::string_view name) {
		FormulaResult r;
		for (const auto& spec : specs) {
			if (spec.name != name) continue;
			if (spec.valueFormula.empty()) {
				r.count = spec.componentCount;
				r.value = spec.defaultValue;
				return r;
			}
			FormulaParser nested{spec.valueFormula, 0, specs};
			r = nested.parseResult();
			if (!r.ok) r.error = std::string(name) + ": " + r.error;
			return r;
		}
		r.ok = false;
		r.error = "unknown identifier: " + std::string(name);
		return r;
	}
};

bool readFile(const std::string& rel, std::string& out) {
	const std::filesystem::path root
		= std::filesystem::path(KDX_SHADER_SRC_DIR).parent_path().parent_path();
	if (auto text = file_io::readText(root / rel)) {
		out = std::move(*text);
		return true;
	}
	return false;
}

double fieldOf(const UpscaleTunables& t, std::string_view name) {
	if (name == "sharpness") return t.sharpness;
	if (name == "enableSharpening") return t.enableSharpening ? 1.0 : 0.0;
	if (name == "velocity_factor") return t.velocityFactor;
	if (name == "reactiveness_scale") return t.reactivenessScale;
	if (name == "shading_change_scale") return t.shadingChangeScale;
	if (name == "accumulation_added_per_frame") return t.accumulationAddedPerFrame;
	if (name == "min_disocclusion_accumulation") return t.minDisocclusionAccumulation;
	return std::numeric_limits<double>::quiet_NaN();
}

/** 一条反向完备性声明的独立期望（来源 = 3B-2b-3 矩阵 / 训练图事实 / readout 布局，不抄注册表）。 */
struct ExpectedBackward {
	std::string_view name;
	std::string_view forwardPass;
	std::string_view adjointPass;
	std::array<std::string_view, 2> seedPasses{};  ///< 空串 = 未用槽
	uint8_t gradFieldIndex;
	UpscaleStructuralZeroKind structuralZero;
};

constexpr std::array<ExpectedBackward, 6> kExpectedBackward{{
	{"velocity_factor", "upscale_accumulate_sharpen", "training_accum_adjoint",
		{"training_rcas_adjoint"}, 0u, UpscaleStructuralZeroKind::none},
	{"reactiveness_scale", "upscale_prepare_reactivity", "training_reactivity_adjoint",
		{"training_accum_lr_adjoint", "training_instability_adjoint"}, 1u,
		UpscaleStructuralZeroKind::defaultZeroInput},
	{"shading_change_scale", "upscale_prepare_reactivity", "training_reactivity_adjoint",
		{"training_accum_lr_adjoint", "training_instability_adjoint"}, 2u,
		UpscaleStructuralZeroKind::none},
	{"accumulation_added_per_frame", "upscale_prepare_reactivity", "training_reactivity_adjoint",
		{"training_accum_lr_adjoint", "training_instability_adjoint"}, 3u,
		UpscaleStructuralZeroKind::k1NextFrameOnly},
	{"min_disocclusion_accumulation", "upscale_prepare_reactivity", "training_reactivity_adjoint",
		{"training_accum_lr_adjoint", "training_instability_adjoint"}, 4u,
		UpscaleStructuralZeroKind::none},
	{"sharpness", "upscale_rcas", "training_rcas_adjoint", {"training_loss"}, 5u,
		UpscaleStructuralZeroKind::none},
}};

/** 空串 = 未用槽；紧凑取出非空清单。 */
template <std::size_t N>
std::vector<std::string_view> passList(const std::array<std::string_view, N>& list) {
	std::vector<std::string_view> out;
	for (std::string_view n : list)
		if (!n.empty()) out.push_back(n);
	return out;
}

/** 槽位必须紧凑（空串之后不得再有名字；否则「未用槽」语义被破坏）。 */
template <std::size_t N>
bool passListContiguous(const std::array<std::string_view, N>& list) {
	bool sawEmpty = false;
	for (std::string_view n : list) {
		if (n.empty()) {
			sawEmpty = true;
		} else if (sawEmpty) {
			return false;
		}
	}
	return true;
}

bool startsWith(std::string_view s, std::string_view prefix) {
	return s.rfind(prefix, 0) == 0;
}

const UpscaleParamSpec* findSpecIn(std::span<const UpscaleParamSpec> specs, std::string_view name) {
	for (const auto& s : specs)
		if (s.name == name) return &s;
	return nullptr;
}

const UpscaleBackwardCompletenessSpec* findBackwardIn(
	std::span<const UpscaleBackwardCompletenessSpec> backward, std::string_view name) {
	for (const auto& b : backward)
		if (b.name == name) return &b;
	return nullptr;
}

/**
 * 反向完备性校验器（纯函数：接参数表 + 完备性声明表或其变异副本）。
 * @return 第一条不合格原因；空串 = 合格
 */
std::string backwardCompletenessIssue(std::span<const UpscaleParamSpec> specs,
	std::span<const UpscaleBackwardCompletenessSpec> backward) {
	if (backward.empty()) return "反向完备性声明表为空";
	// 1. 集合一致：声明表 ↔ firstPhaseTrainable（双向一一对应；非首期不得有条目）。
	std::size_t firstPhaseCount = 0;
	for (const auto& s : specs)
		if (s.firstPhaseTrainable) ++firstPhaseCount;
	if (backward.size() != firstPhaseCount)
		return "完备性声明数 " + std::to_string(backward.size()) + " != 首期训练参数数 "
			+ std::to_string(firstPhaseCount);
	for (const auto& s : specs) {
		const bool inBackward = findBackwardIn(backward, s.name) != nullptr;
		if (s.firstPhaseTrainable && !inBackward)
			return "首期参数缺反向完备性声明: " + std::string{s.name};
		if (!s.firstPhaseTrainable && inBackward)
			return "非首期参数出现在反向完备性声明表: " + std::string{s.name};
	}
	// 2. 逐项形状/命名域/唯一性/字段覆盖。
	std::array<bool, 12> fieldUsed{};
	for (std::size_t i = 0; i < backward.size(); ++i) {
		const auto& b = backward[i];
		if (findSpecIn(specs, b.name) == nullptr)
			return "完备性声明引用未知参数: " + std::string{b.name};
		for (std::size_t j = 0; j < i; ++j)
			if (backward[j].name == b.name)
				return "完备性声明重复参数: " + std::string{b.name};
		if (!passListContiguous(b.forwardPasses) || !passListContiguous(b.adjointPasses)
			|| !passListContiguous(b.adjointSeedPasses))
			return "pass 名单槽位有洞: " + std::string{b.name};
		const auto fwd = passList(b.forwardPasses);
		if (fwd.empty()) return "参数缺前向消费 pass: " + std::string{b.name};
		for (std::string_view p : fwd)
			if (!startsWith(p, "upscale_")) return "前向 pass 名非 upscale_*: " + std::string{p};
		const auto adj = passList(b.adjointPasses);
		if (adj.empty()) return "参数缺 adjoint pass: " + std::string{b.name};
		for (std::string_view p : adj)
			if (!startsWith(p, "training_")) return "adjoint pass 名非 training_*: " + std::string{p};
		for (std::string_view p : passList(b.adjointSeedPasses))
			if (!startsWith(p, "training_")) return "seed 链 pass 名非 training_*: " + std::string{p};
		if (b.gradFieldIndex == kUpscaleGradFieldUnset || b.gradFieldIndex >= fieldUsed.size())
			return "gradFieldIndex 未声明/越界: " + std::string{b.name};
		if (fieldUsed[b.gradFieldIndex])
			return "gradFieldIndex 重复: " + std::to_string(b.gradFieldIndex);
		fieldUsed[b.gradFieldIndex] = true;
		if (b.structuralZero != UpscaleStructuralZeroKind::none && b.reason.empty())
			return "结构性零缺 reason: " + std::string{b.name};
	}
	for (std::size_t i = 0; i < firstPhaseCount; ++i)
		if (!fieldUsed[i]) return "gradFieldIndex 未覆盖槽 " + std::to_string(i);
	// 3. 与独立期望矩阵逐项对账（前向/反向/seed 链/字段/结构性零）。
	for (const auto& e : kExpectedBackward) {
		const auto* b = findBackwardIn(backward, e.name);
		if (b == nullptr) return "独立期望参数缺声明: " + std::string{e.name};
		const auto fwd = passList(b->forwardPasses);
		if (fwd.size() != 1u || fwd[0] != e.forwardPass)
			return "前向消费 pass 不符: " + std::string{e.name};
		const auto adj = passList(b->adjointPasses);
		if (adj.size() != 1u || adj[0] != e.adjointPass)
			return "adjoint pass 不符: " + std::string{e.name};
		const auto seed = passList(b->adjointSeedPasses);
		const auto wantSeed = passList(e.seedPasses);
		if (seed != wantSeed) return "seed 链 pass 不符: " + std::string{e.name};
		if (b->gradFieldIndex != e.gradFieldIndex)
			return "gradFieldIndex 不符: " + std::string{e.name};
		if (b->structuralZero != e.structuralZero)
			return "结构性零口径不符: " + std::string{e.name};
	}
	return {};
}

}  // namespace

TEST_CASE("参数注册表：形状/唯一性/域/首期训练集合与存储归属") {
	const auto specs = upscaleParamSpecs();
	CHECK(specs.size() >= 70u);
	const std::array<std::string_view, 6> kFirstPhase{"velocity_factor",
		"reactiveness_scale", "shading_change_scale", "accumulation_added_per_frame",
		"min_disocclusion_accumulation", "sharpness"};
	for (std::size_t i = 0; i < specs.size(); ++i) {
		const auto& s = specs[i];
		CHECK_FALSE(s.name.empty());
		CHECK(s.componentCount >= 1u);
		CHECK(s.componentCount <= 3u);
		CHECK(s.domainMin <= s.domainMax);
		CHECK_FALSE(s.sourceFile.empty());
		CHECK_FALSE(s.sourceAnchor.empty());
		CHECK_FALSE(s.storageDetail.empty());
		for (std::size_t j = 0; j < specs.size(); ++j)
			if (j != i) CHECK(specs[j].name != s.name);
		for (uint8_t c = 0; c < s.componentCount; ++c) {
			const double v = s.defaultValue[c];
			CHECK(std::isfinite(v));
			CHECK(v >= s.domainMin);
			CHECK(v <= s.domainMax);
			CHECK(upscaleParamInDomain(s, v));
		}
		const bool inFirst = std::find(kFirstPhase.begin(), kFirstPhase.end(), s.name)
			!= kFirstPhase.end();
		CHECK(s.firstPhaseTrainable == inFirst);
		if (s.name == "enableSharpening") {
			CHECK(s.storage == UpscaleParamStorage::hostDispatch);
			CHECK(s.diffClass == UpscaleParamDiffClass::hardGate);
		}
	}
	// 存储归属（阶段 3B-1）：首期 6 项 = GPU 参数缓冲（UpscaleTrainableParams），其余 = shaderConstant。
	for (std::string_view n : {"velocity_factor", "reactiveness_scale", "shading_change_scale",
			 "accumulation_added_per_frame", "min_disocclusion_accumulation"}) {
		const auto* s = findUpscaleParam(n);
		REQUIRE(s != nullptr);
		CHECK(s->storage == UpscaleParamStorage::trainableParamBuffer);
		CHECK(s->diffClass == UpscaleParamDiffClass::smooth);
	}
	{
		const auto* s = findUpscaleParam("sharpness");
		REQUIRE(s != nullptr);
		CHECK(s->storage == UpscaleParamStorage::trainableParamBuffer);
		CHECK(s->diffClass == UpscaleParamDiffClass::smooth);
		// sharpness 的默认值/域不变；存储位置说明里点明主机 exp2 单源 + 链式法则。
		CHECK(s->sourceFile == "kdx/shaders/upscale_params.slang");
		CHECK(s->storageDetail.find("链式法则") != std::string_view::npos);
	}
	CHECK(findUpscaleParam("no_such_param") == nullptr);
}

TEST_CASE("参数注册表：参数缓冲契约单源（UpscaleTrainableParams 字段偏移/默认值/首期集合）") {
	// 独立期望值：shader 字段声明序 + scalar layout 手算（不抄生成物）：
	// 5×float @0/4/8/12/16 + uint[4] rcasConfig @20，总 36B。
	static_assert(sizeof(UpscaleTrainableParams) == 36u);
	static_assert(offsetof(UpscaleTrainableParams, velocityFactor) == 0u);
	static_assert(offsetof(UpscaleTrainableParams, reactivenessScale) == 4u);
	static_assert(offsetof(UpscaleTrainableParams, shadingChangeScale) == 8u);
	static_assert(offsetof(UpscaleTrainableParams, accumulationAddedPerFrame) == 12u);
	static_assert(offsetof(UpscaleTrainableParams, minDisocclusionAccumulation) == 16u);
	static_assert(offsetof(UpscaleTrainableParams, rcasConfig) == 20u);
	CHECK(sizeof(UpscaleTrainableParams) == 36u);
	CHECK(upscaleTrainableParamsBytes() == 36u);

	// 首期 6 项逐一映射到参数缓冲字段：默认值 == UpscaleTunables == FsrTuning（单一来源）。
	const UpscaleTrainableParams p = upscaleTrainableParamsFromTunables(UpscaleTunables{});
	const UpscaleTunables t{};
	const FsrTuning ft{};
	CHECK(p.velocityFactor == t.velocityFactor);
	CHECK(p.velocityFactor == ft.velocityFactor);
	CHECK(p.reactivenessScale == t.reactivenessScale);
	CHECK(p.reactivenessScale == ft.reactivenessScale);
	CHECK(p.shadingChangeScale == t.shadingChangeScale);
	CHECK(p.shadingChangeScale == ft.shadingChangeScale);
	CHECK(p.accumulationAddedPerFrame == t.accumulationAddedPerFrame);
	CHECK(p.accumulationAddedPerFrame == ft.accumulationAddedPerFrame);
	CHECK(p.minDisocclusionAccumulation == t.minDisocclusionAccumulation);
	CHECK(p.minDisocclusionAccumulation == ft.minDisocclusionAccumulation);
	// sharpness 路径 = 主机 upscaleRcasConfig（exp2 单源）的 4 个 uint32，不另算一份。
	const UpscaleRcasConstants rcas = upscaleRcasConfig(t.sharpness);
	for (size_t i = 0; i < 4u; ++i)
		CHECK(p.rcasConfig[i] == rcas.rcasConfig[i]);

	// 注册表首期 6 项与参数缓冲字段一一对应（存储/源码锚迁移；enableSharpening 不在缓冲）。
	std::array<std::string_view, 6> kFirstBufferNames{
		"velocity_factor", "reactiveness_scale", "shading_change_scale",
		"accumulation_added_per_frame", "min_disocclusion_accumulation", "sharpness"};
	for (std::string_view n : kFirstBufferNames) {
		const auto* s = findUpscaleParam(n);
		REQUIRE(s != nullptr);
		CHECK(s->firstPhaseTrainable);
		CHECK(s->storage == UpscaleParamStorage::trainableParamBuffer);
		CHECK(s->sourceFile == "kdx/shaders/upscale_params.slang");
	}
	const auto* en = findUpscaleParam("enableSharpening");
	REQUIRE(en != nullptr);
	CHECK(en->storage == UpscaleParamStorage::hostDispatch);
	// 契约文本里不得出现 enableSharpening（宿主硬门不进缓冲）。
	std::string paramsSrc;
	REQUIRE(readFile("kdx/shaders/upscale_params.slang", paramsSrc));
	const size_t structStart = paramsSrc.find("struct UpscaleTrainableParams");
	REQUIRE(structStart != std::string::npos);
	const size_t structEnd = paramsSrc.find("};", structStart);
	REQUIRE(structEnd != std::string::npos);
	CHECK(paramsSrc.substr(structStart, structEnd - structStart).find("enableSharpening")
		== std::string::npos);
}

TEST_CASE("参数注册表：5 旋钮 + sharpness 默认/域对账 UpscaleTunables 与 FsrTuning") {
	const UpscaleTunables t{};
	const FsrTuning ft{};
	const auto* vf = findUpscaleParam("velocity_factor");
	const auto* rs = findUpscaleParam("reactiveness_scale");
	const auto* sc = findUpscaleParam("shading_change_scale");
	const auto* ap = findUpscaleParam("accumulation_added_per_frame");
	const auto* md = findUpscaleParam("min_disocclusion_accumulation");
	const auto* sh = findUpscaleParam("sharpness");
	const auto* en = findUpscaleParam("enableSharpening");
	REQUIRE(vf != nullptr); REQUIRE(rs != nullptr); REQUIRE(sc != nullptr);
	REQUIRE(ap != nullptr); REQUIRE(md != nullptr); REQUIRE(sh != nullptr);
	REQUIRE(en != nullptr);
	CHECK(vf->defaultValue[0] == static_cast<double>(t.velocityFactor));
	CHECK(vf->defaultValue[0] == static_cast<double>(ft.velocityFactor));
	CHECK(rs->defaultValue[0] == static_cast<double>(t.reactivenessScale));
	CHECK(rs->defaultValue[0] == static_cast<double>(ft.reactivenessScale));
	CHECK(sc->defaultValue[0] == static_cast<double>(t.shadingChangeScale));
	CHECK(sc->defaultValue[0] == static_cast<double>(ft.shadingChangeScale));
	CHECK(ap->defaultValue[0] == static_cast<double>(t.accumulationAddedPerFrame));
	CHECK(ap->defaultValue[0] == static_cast<double>(ft.accumulationAddedPerFrame));
	CHECK(md->defaultValue[0] == static_cast<double>(t.minDisocclusionAccumulation));
	CHECK(md->defaultValue[0] == static_cast<double>(ft.minDisocclusionAccumulation));
	CHECK(sh->defaultValue[0] == static_cast<double>(t.sharpness));
	CHECK(en->defaultValue[0] == static_cast<double>(t.enableSharpening ? 1.0 : 0.0));
	// 解析期合法域（docs/FSR纳入自身_规范.md §4）逐条钉死。
	CHECK(vf->domainMin == 0.0); CHECK(vf->domainMax == 1.0);
	CHECK(rs->domainMin == 0.0);
	CHECK(std::isinf(rs->domainMax));
	CHECK(rs->domainMax > 0.0);
	CHECK(sc->domainMin == 0.0);
	CHECK(std::isinf(sc->domainMax));
	CHECK(sc->domainMax > 0.0);
	CHECK(ap->domainMin == 0.0); CHECK(ap->domainMax == 1.0);
	CHECK(md->domainMin == -1.0); CHECK(md->domainMax == 1.0);
	CHECK(sh->domainMin == 0.0); CHECK(sh->domainMax == 1.0);
	CHECK(en->domainMin == 0.0); CHECK(en->domainMax == 1.0);
	// 与 UpscaleTunables 的字段集一一对应（不多不少）。
	for (const auto& s : upscaleParamSpecs()) {
		if (!s.firstPhaseTrainable && s.name != "enableSharpening") continue;
		CHECK_FALSE(std::isnan(fieldOf(t, s.name)));
		CHECK(s.defaultValue[0] == fieldOf(t, s.name));
	}
}

TEST_CASE("参数注册表：源码锚存在 + 公式数值对账（shader 常量/内联数值）") {
	const auto specs = upscaleParamSpecs();
	for (const auto& s : specs) {
		std::string src;
		REQUIRE_MESSAGE(readFile(std::string(s.sourceFile), src),
			"读不到源码 " << s.sourceFile);
		CHECK_MESSAGE(src.find(s.sourceAnchor) != std::string::npos,
			"源码锚漂了: " << s.name << " @ " << s.sourceFile << " 找 " << s.sourceAnchor);
		if (s.valueFormula.empty()) continue;  // 旋钮：默认由 UpscaleTunables/FsrTuning 对账
		FormulaParser parser{s.valueFormula, 0, specs};
		const FormulaResult r = parser.parseResult();
		CHECK_MESSAGE(r.ok, "公式求值失败: " << s.name << " = " << s.valueFormula
			<< " (" << r.error << ")");
		if (!r.ok) continue;
		CHECK_MESSAGE(r.count == s.componentCount,
			"分量数不符: " << s.name << " 公式 " << r.count << " vs 注册 " << s.componentCount);
		for (int c = 0; c < static_cast<int>(s.componentCount); ++c) {
			const double want = s.defaultValue[c];
			const double got = r.value[std::min(c, r.count - 1)];
			const double tol = 1e-9 * std::max(1.0, std::abs(want));
			CHECK_MESSAGE(std::abs(got - want) <= tol,
				"默认值不对账: " << s.name << "[" << c << "] 注册=" << want
				<< " 公式=" << got << " (" << s.valueFormula << ")");
		}
	}
}

TEST_CASE("参数注册表：upscale_common 全部 static const k* 在册 + 计划点名候选在册") {
	// 完整：common 里的具名常量逐个在册。
	std::string common;
	REQUIRE(readFile("kdx/shaders/upscale_common.slang", common));
	std::istringstream iss(common);
	std::string line;
	int parsedConstants = 0;
	while (std::getline(iss, line)) {
		const std::size_t decl = line.find("static const ");
		if (decl == std::string::npos) continue;
		const std::size_t eq = line.find('=', decl);
		if (eq == std::string::npos) continue;
		const std::string left = line.substr(decl + 13, eq - (decl + 13));
		const std::size_t nameStart = left.find("k");
		if (nameStart == std::string::npos) continue;
		std::string name;
		for (std::size_t i = nameStart; i < left.size(); ++i) {
			const unsigned char c = static_cast<unsigned char>(left[i]);
			if (std::isalnum(c) || left[i] == '_') name += left[i];
			else break;
		}
		if (name.empty() || name.rfind("k", 0) != 0) continue;
		++parsedConstants;
		CHECK_MESSAGE(findUpscaleParam(name) != nullptr,
			"upscale_common 常量未登记: " << name);
	}
	CHECK(parsedConstants >= 40);
	// 计划点名的候选常量（存在于源码的逐一在册；不存在的不抄）。
	for (std::string_view n : {"kDisocclusionDepthSeparationKsep",
			 "kThinFeatureLumaSimilarityThreshold", "kThinFeatureLockMinStrength",
			 "kAccumulationQuantizeScale", "kMotionDivergenceVelocitySaturation",
			 "kLumaInstabilityVelocitySaturation", "kLumaInstabilityAccumulationThreshold",
			 "kRgbToLumaWeights", "kReconstructedDepthMvMinPx",
			 "kReconstructedDepthMvMaxPx", "kReconstructedDepthMvDepthScaleMeters",
			 "kShadingChangeSamplePow", "kLowVelocityAccumulation"}) {
		CHECK_MESSAGE(findUpscaleParam(n) != nullptr, "计划点名常量未登记: " << n);
	}
	// 计划里没有对应源码名字的（kDisocclusion 其它/不存在项）不得臆造：
	for (std::string_view n : {"kDisocclusionThreshold", "kThinFeatureRidgeThreshold"})
		CHECK(findUpscaleParam(n) == nullptr);
}

TEST_CASE("参数注册表：合法域判定正反例（边界/越界/NaN/Inf）") {
	const auto* vf = findUpscaleParam("velocity_factor");
	const auto* rs = findUpscaleParam("reactiveness_scale");
	const auto* md = findUpscaleParam("min_disocclusion_accumulation");
	REQUIRE(vf != nullptr); REQUIRE(rs != nullptr); REQUIRE(md != nullptr);
	CHECK(upscaleParamInDomain(*vf, 0.0));
	CHECK(upscaleParamInDomain(*vf, 1.0));
	CHECK_FALSE(upscaleParamInDomain(*vf, -1e-9));
	CHECK_FALSE(upscaleParamInDomain(*vf, 1.0 + 1e-9));
	CHECK_FALSE(upscaleParamInDomain(*vf, std::numeric_limits<double>::quiet_NaN()));
	CHECK_FALSE(upscaleParamInDomain(*vf, std::numeric_limits<double>::infinity()));
	CHECK(upscaleParamInDomain(*rs, 1e9));
	CHECK_FALSE(upscaleParamInDomain(*rs, -1e-9));
	CHECK(upscaleParamInDomain(*md, -1.0));
	CHECK(upscaleParamInDomain(*md, 1.0));
	CHECK_FALSE(upscaleParamInDomain(*md, -1.0 - 1e-9));
	CHECK_FALSE(upscaleParamInDomain(*md, 1.0 + 1e-9));
}

TEST_CASE("参数注册表：阶段 3B-2b-3 反向完备性声明（首期 6 项）+ 校验器正反锚 + readout 槽位") {
	const auto specs = upscaleParamSpecs();
	const auto backward = upscaleBackwardCompletenessSpecs();
	// 阳性锚：真表必须通过纯函数校验器。
	const std::string issue = backwardCompletenessIssue(specs, backward);
	CHECK_MESSAGE(issue.empty(), "真表不合格: " << issue);
	REQUIRE(backward.size() == 6u);
	// 结构性零清单恰 = {reactiveness_scale, accumulation_added_per_frame}。
	std::vector<std::string_view> structuralZeroNames;
	for (const auto& b : backward)
		if (b.structuralZero != UpscaleStructuralZeroKind::none)
			structuralZeroNames.push_back(b.name);
	CHECK(structuralZeroNames.size() == 2u);
	CHECK(std::find(structuralZeroNames.begin(), structuralZeroNames.end(), "reactiveness_scale")
		!= structuralZeroNames.end());
	CHECK(std::find(structuralZeroNames.begin(), structuralZeroNames.end(),
		"accumulation_added_per_frame") != structuralZeroNames.end());
	// 结构零/条件零 reason 对账（口径见 docs/上采样可微训练_plan.md 3B-2b-2c/2d 与 §3.4）。
	const auto* react = findUpscaleBackwardCompleteness("reactiveness_scale");
	REQUIRE(react != nullptr);
	CHECK(react->structuralZero == UpscaleStructuralZeroKind::defaultZeroInput);
	CHECK(react->reason.find("default_reactivity_mask") != std::string_view::npos);
	const auto* added = findUpscaleBackwardCompleteness("accumulation_added_per_frame");
	REQUIRE(added != nullptr);
	CHECK(added->structuralZero == UpscaleStructuralZeroKind::k1NextFrameOnly);
	CHECK(added->reason.find("下一帧") != std::string_view::npos);
	const auto* minDis = findUpscaleBackwardCompleteness("min_disocclusion_accumulation");
	REQUIRE(minDis != nullptr);
	CHECK(minDis->structuralZero == UpscaleStructuralZeroKind::none);  // 条件零，不列恒零
	CHECK(minDis->reason.find("disocclusion") != std::string_view::npos);
	// enableSharpening：宿主硬门/非首期/不产生 dParams 梯度 ⟹ 无完备性声明。
	const auto* en = findUpscaleParam("enableSharpening");
	REQUIRE(en != nullptr);
	CHECK_FALSE(en->firstPhaseTrainable);
	CHECK(en->storage == UpscaleParamStorage::hostDispatch);
	CHECK(en->diffClass == UpscaleParamDiffClass::hardGate);
	CHECK(findUpscaleBackwardCompleteness("enableSharpening") == nullptr);
	CHECK(findUpscaleBackwardCompleteness("kLowVelocityAccumulation") == nullptr);
	// readout 槽位：distinct 标记值 → 每个首期参数的 gradFieldIndex 恰指向其语义字段。
	UpscaleTrainableParamGrads g{};
	g.velocityFactor = 1.0f;
	g.reactivenessScale = 2.0f;
	g.shadingChangeScale = 3.0f;
	g.accumulationAddedPerFrame = 4.0f;
	g.minDisocclusionAccumulation = 5.0f;
	g.rcasConfigGrad[0] = 6.0f;
	g.rcasConfigGrad[1] = 7.0f;
	g.rcasConfigGrad[2] = 8.0f;
	g.rcasConfigGrad[3] = 9.0f;
	const std::array<float, 12> readout = upscaleTrainableParamGradsToReadout(g);
	CHECK(readout[9] == 0.0f);   // padding 0
	CHECK(readout[10] == 0.0f);
	CHECK(readout[11] == 0.0f);
	std::array<bool, 12> claimed{};
	for (const auto& b : backward) {
		REQUIRE(b.gradFieldIndex < 6u);  // rcasConfigGrad[1..3]（readout 6..8）不映射首期参数
		claimed[b.gradFieldIndex] = true;
		CHECK_MESSAGE(readout[b.gradFieldIndex] == static_cast<float>(b.gradFieldIndex + 1u),
			"gradFieldIndex 指向的 readout 槽不是该参数语义字段: " << b.name);
	}
	for (uint8_t i = 0; i < 6u; ++i)
		CHECK(claimed[i]);
	CHECK(readout[6] == 7.0f);  // rcasConfigGrad[1..3] 有槽但恒无首期参数映射
	CHECK(readout[7] == 8.0f);
	CHECK(readout[8] == 9.0f);

	// ── 校验器正反锚（变异副本；每条必须判红）────────────────────────────────
	CHECK_FALSE(backwardCompletenessIssue(specs, {}).empty());
	{
		std::vector<UpscaleBackwardCompletenessSpec> missing(backward.begin(), backward.end());
		missing.erase(missing.begin() + 5);  // 删 sharpness 声明
		const std::string m = backwardCompletenessIssue(specs, missing);
		CHECK_FALSE(m.empty());
		CHECK(m.find("声明数") != std::string::npos);
	}
	{
		std::vector<UpscaleParamSpec> missingSpec(specs.begin(), specs.end());
		const auto it = std::find_if(missingSpec.begin(), missingSpec.end(),
			[](const UpscaleParamSpec& s) { return s.name == "sharpness"; });
		REQUIRE(it != missingSpec.end());
		missingSpec.erase(it);  // 删参数本身（完备性表还在）
		const std::string m = backwardCompletenessIssue(missingSpec, backward);
		CHECK_FALSE(m.empty());
		CHECK(m.find("首期") != std::string::npos);
	}
	{
		std::vector<UpscaleBackwardCompletenessSpec> mutated(backward.begin(), backward.end());
		for (auto& b : mutated)
			if (b.name == "velocity_factor") b.adjointPasses[0] = {};
		const std::string m = backwardCompletenessIssue(specs, mutated);
		CHECK_FALSE(m.empty());
		CHECK(m.find("adjoint") != std::string::npos);
	}
	{
		std::vector<UpscaleBackwardCompletenessSpec> mutated(backward.begin(), backward.end());
		for (auto& b : mutated)
			if (b.name == "sharpness") b.gradFieldIndex = 0u;  // 与 velocity_factor 重复
		const std::string m = backwardCompletenessIssue(specs, mutated);
		CHECK_FALSE(m.empty());
		CHECK(m.find("gradFieldIndex") != std::string::npos);
	}
	{
		std::vector<UpscaleBackwardCompletenessSpec> mutated(backward.begin(), backward.end());
		for (auto& b : mutated)
			if (b.name == "reactiveness_scale") b.reason = {};  // 结构零声明缺 reason
		const std::string m = backwardCompletenessIssue(specs, mutated);
		CHECK_FALSE(m.empty());
		CHECK(m.find("reason") != std::string::npos);
	}
	{
		std::vector<UpscaleBackwardCompletenessSpec> mutated(backward.begin(), backward.end());
		for (auto& b : mutated) {
			if (b.name != "reactiveness_scale") continue;
			b.structuralZero = UpscaleStructuralZeroKind::none;  // 把结构零抹成 none
			b.reason = {};
		}
		const std::string m = backwardCompletenessIssue(specs, mutated);
		CHECK_FALSE(m.empty());
		CHECK(m.find("结构性零") != std::string::npos);
	}
	{
		std::vector<UpscaleParamSpec> mutated(specs.begin(), specs.end());
		for (auto& s : mutated)
			if (s.name == "kLowVelocityAccumulation") s.firstPhaseTrainable = true;
		const std::string m = backwardCompletenessIssue(mutated, backward);
		CHECK_FALSE(m.empty());
		CHECK(m.find("首期") != std::string::npos);
	}
	{
		std::vector<UpscaleBackwardCompletenessSpec> mutated(backward.begin(), backward.end());
		for (auto& b : mutated)
			if (b.name == "velocity_factor") b.forwardPasses[0] = "upscale_rcas";
		const std::string m = backwardCompletenessIssue(specs, mutated);
		CHECK_FALSE(m.empty());
		CHECK(m.find("前向消费 pass") != std::string::npos);
	}
	{
		std::vector<UpscaleBackwardCompletenessSpec> mutated(backward.begin(), backward.end());
		for (auto& b : mutated)
			if (b.name == "sharpness") b.adjointSeedPasses[0] = "training_loss_bogus";
		const std::string m = backwardCompletenessIssue(specs, mutated);
		CHECK_FALSE(m.empty());
		CHECK(m.find("seed 链") != std::string::npos);
	}
	{
		std::vector<UpscaleBackwardCompletenessSpec> mutated(backward.begin(), backward.end());
		for (auto& b : mutated)
			if (b.name == "velocity_factor") b.forwardPasses = {std::string_view{}, "upscale_rcas"};
		const std::string m = backwardCompletenessIssue(specs, mutated);
		CHECK_FALSE(m.empty());
		CHECK(m.find("槽位有洞") != std::string::npos);
	}
}

}  // namespace Knodax
