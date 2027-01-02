module;
#include <doctest/doctest.h>
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

/**
 * test_upscale_plan_lua —— 阶段 3A：自家上采样前向 plan 生产 owner 迁到 Lua 的验收
 * （纯 CPU，零设备）。
 *
 * ## 被测
 *
 *  · `kdx/data/plans/upscale_own_plan.lua`（`aa.fsr` 的生产唯一 owner，经真
 *    `LuaPlanProvider` 装载）；
 *  · 与 C++ 测试 oracle `planUpscaleOwn` 在真 deferred 图（含 velocity）上的形状对拍；
 *  · 拒绝面同码（幂等 / 与 vendor 黑盒互斥 / 缺 tonemap/色输入/depth/velocity）；
 *  · 生产静态表不再有 `aa.fsr → planUpscaleOwn`（一个特性只能一个 owner；装载失败不回落）；
 *  · catalog provides 与真装配（assembleGraph + Lua provider）不回归；交付图不含训练/反向节点；
 *  · 反锚变异：从生产脚本派生「改错 usage / 改错锚 / 删关键节点」三份脚本，对拍必须判不等
 *    （证明上面的等价判据真的能红）。
 *
 * ## 变异红线（哪个变异让红）
 *  · Lua plan 少/多一枚附件、pass 顺序/边/usage/锚点与 oracle 漂 → 组 1 的 op/摘要/diff 红；
 *  · Lua plan 拒绝码改一处 → 组 2 同码断言红；
 *  · 静态表仍留着 aa.fsr → 组 3「无 provider 解析为空」红；
 *  · catalog provides 少报/多报 → 组 3 逐项断言红；
 *  · 对应判据不敏感（等价函数恒真）→ 组 4 三个变异用例自己红。
 */
export module test_upscale_plan_lua;

import kdxstd;
import file_io;
import kdxvk;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_feature_compiler;
import render_graph_assembly;
import render_graph_editor_service;  // rgActiveGraphHash / rgAttachmentTableHash / rgDiffGraphs
import lua_plan_provider;
import lua_graph_plan;
import runtime_config;
import shadow_config;
import pass_vocabulary;
import upscale_tables;
import vkerror;

namespace Knodax {
namespace {

/** 生产 Lua plan 的源树路径（测试 target 有 KDX_MODULE_SRC_DIR，同 water/vfx）。 */
std::string upscalePlanPath() {
#ifdef KDX_MODULE_SRC_DIR
	return std::string{KDX_MODULE_SRC_DIR} + "/data/plans/upscale_own_plan.lua";
#else
	return "kdx/data/plans/upscale_own_plan.lua";
#endif
}

/** 临时 Lua 档（原样写入文本；析构删除）。 */
class TempLuaFile {
  public:
	TempLuaFile(std::string_view tag, std::string_view body)
		: path_(std::filesystem::temp_directory_path()
			/ ("kdx_upscale_plan_" + std::string{tag} + ".lua")) {
		REQUIRE_MESSAGE(Knodax::file_io::writeText(path_, body), "写临时脚本失败");
	}
	TempLuaFile(const TempLuaFile&) = delete;
	TempLuaFile& operator=(const TempLuaFile&) = delete;
	~TempLuaFile() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

/** 测试基准图：内建 deferred 图 + velocity（与 test_upscale_own_graph 同形）。 */
RgGraphDesc baseWithVelocity() {
	RgGraphDesc desc = deferredRenderGraphDesc();
	const RgFeaturePlanFn fn = featurePlanFunction("velocity");
	REQUIRE_MESSAGE(static_cast<bool>(fn), "静态表里没有 velocity plan");
	const RgRefusal applied = applyFeaturePlan(desc, fn(desc, RgPlanInput{}));
	REQUIRE_MESSAGE(!applied.refused(), applied.message);
	return desc;
}

/** 装载真生产脚本的 provider（失败 = REQUIRE 红；shared_ptr 与装配 context 同形）。 */
std::shared_ptr<LuaPlanProvider> loadProductionProvider() {
	auto provider = std::make_shared<LuaPlanProvider>();
	std::string error;
	REQUIRE_MESSAGE(provider->load("aa.fsr", upscalePlanPath(), error), error);
	return provider;
}

/** 从 provider 取 aa.fsr 的 plan 函数。 */
RgFeaturePlanFn resolveOwn(const LuaPlanProvider& provider) {
	auto fn = provider.resolve("aa.fsr");
	REQUIRE_MESSAGE(static_cast<bool>(fn), "provider 未解析出 aa.fsr plan");
	return fn;
}

/** 一条 op 逐字段相同（字段清单 = `:model` 的访问器，不抄第二份）。 */
void checkSameOp(const RgEditOp& a, const RgEditOp& b, size_t i) {
	CHECK_MESSAGE(a.kind == b.kind, "op[" << i << "] kind");
	visitAttachmentFields(a.attachment, b.attachment,
		[&](std::string_view field, const auto& x, const auto& y) {
			CHECK_MESSAGE(x == y, "op[" << i << "] attachment." << field);
		});
	visitPassFields(a.pass, b.pass,
		[&](std::string_view field, const auto& x, const auto& y) {
			CHECK_MESSAGE(x == y, "op[" << i << "] pass." << field);
		});
	REQUIRE_MESSAGE(a.pass.outputs.size() == b.pass.outputs.size(),
		"op[" << i << "] outputs size");
	for (size_t j = 0; j < a.pass.outputs.size(); ++j)
		visitPassAttachmentFields(a.pass.outputs[j], b.pass.outputs[j],
			[&](std::string_view field, const auto& x, const auto& y) {
				CHECK_MESSAGE(x == y, "op[" << i << "] outputs[" << j << "]." << field);
			});
	REQUIRE_MESSAGE(a.pass.inputs.size() == b.pass.inputs.size(),
		"op[" << i << "] inputs size");
	for (size_t j = 0; j < a.pass.inputs.size(); ++j)
		visitPassAttachmentFields(a.pass.inputs[j], b.pass.inputs[j],
			[&](std::string_view field, const auto& x, const auto& y) {
				CHECK_MESSAGE(x == y, "op[" << i << "] inputs[" << j << "]." << field);
			});
	CHECK_MESSAGE(a.anchor == b.anchor, "op[" << i << "] anchor");
	CHECK_MESSAGE(a.targetPass == b.targetPass, "op[" << i << "] targetPass");
	CHECK_MESSAGE(a.fromAttachment == b.fromAttachment, "op[" << i << "] fromAttachment");
	CHECK_MESSAGE(a.toAttachment == b.toAttachment, "op[" << i << "] toAttachment");
	CHECK_MESSAGE(a.usage == b.usage, "op[" << i << "] usage");
	CHECK_MESSAGE(a.storeOp == b.storeOp, "op[" << i << "] storeOp");
}

/** diff 三段 + 名字增删 + 两枚摘要全部无差异。 */
bool noDiff(const RgGraphDiff& diff) {
	return diff.appearedPasses.empty() && diff.disappearedPasses.empty()
		&& diff.appearedAttachments.empty() && diff.disappearedAttachments.empty()
		&& diff.redirectChanges.empty() && diff.storeOpChanges.empty()
		&& diff.reservedChanges.empty()
		&& diff.activeGraphHashBefore == diff.activeGraphHashAfter
		&& diff.attachmentTableHashBefore == diff.attachmentTableHashAfter;
}

/** 两份 plan 的拒绝面同码（消息/feature 不做字面比较——Lua 侧固定标 lua_graph_plan）。 */
bool sameRefusal(const RgFeaturePlan& a, const RgFeaturePlan& b) {
	if (a.refusal.refused() != b.refusal.refused())
		return false;
	return !a.refusal.refused() || a.refusal.code == b.refusal.code;
}

/**
 * Lua plan 与 C++ oracle 形状等价（op 逐字段 + 落图摘要/diff + 拒绝码）。
 * 反锚变异用例直接拿它当判据（必须返回 false = 红）。
 */
bool plansEquivalent(const RgGraphDesc& base, const RgFeaturePlan& luaPlan,
	const RgFeaturePlan& cppPlan) {
	if (!sameRefusal(luaPlan, cppPlan))
		return false;
	if (luaPlan.refusal.refused())
		return true;
	if (luaPlan.ops.size() != cppPlan.ops.size())
		return false;
	for (size_t i = 0; i < luaPlan.ops.size(); ++i) {
		const RgEditOp& a = luaPlan.ops[i];
		const RgEditOp& b = cppPlan.ops[i];
		if (a.kind != b.kind || a.anchor != b.anchor || a.targetPass != b.targetPass
			|| a.fromAttachment != b.fromAttachment || a.toAttachment != b.toAttachment
			|| a.usage != b.usage || a.storeOp != b.storeOp)
			return false;
		if (a.attachment.name != b.attachment.name
			|| a.attachment.kind != b.attachment.kind
			|| a.attachment.format != b.attachment.format
			|| a.attachment.extent != b.attachment.extent
			|| a.attachment.extentScale != b.attachment.extentScale
			|| a.attachment.extentBase != b.attachment.extentBase
			|| a.attachment.history != b.attachment.history
			|| a.attachment.storageImage != b.attachment.storageImage
			|| a.attachment.reserved != b.attachment.reserved
			|| a.attachment.resident != b.attachment.resident
			|| a.attachment.mipLevels != b.attachment.mipLevels
			|| a.attachment.usage != b.attachment.usage
			|| a.attachment.descriptors.size() != b.attachment.descriptors.size())
			return false;
		for (size_t k = 0; k < a.attachment.descriptors.size(); ++k) {
			const auto& da = a.attachment.descriptors[k];
			const auto& db = b.attachment.descriptors[k];
			if (da.mipLevel != db.mipLevel || da.mipCount != db.mipCount
				|| da.type != db.type || da.layout != db.layout)
				return false;
		}
		if (a.pass.name != b.pass.name || a.pass.kind != b.pass.kind
			|| a.pass.state != b.pass.state || a.pass.compute.dispatch != b.pass.compute.dispatch
			|| a.pass.compute.workgroup != b.pass.compute.workgroup
			|| a.pass.outputs.size() != b.pass.outputs.size()
			|| a.pass.inputs.size() != b.pass.inputs.size())
			return false;
		for (size_t k = 0; k < a.pass.outputs.size(); ++k) {
			const auto& oa = a.pass.outputs[k];
			const auto& ob = b.pass.outputs[k];
			if (oa.attachment != ob.attachment || oa.usage != ob.usage
				|| oa.loadOp != ob.loadOp || oa.storeOp != ob.storeOp)
				return false;
		}
		for (size_t k = 0; k < a.pass.inputs.size(); ++k) {
			const auto& ia = a.pass.inputs[k];
			const auto& ib = b.pass.inputs[k];
			if (ia.attachment != ib.attachment || ia.usage != ib.usage
				|| ia.loadOp != ib.loadOp || ia.storeOp != ib.storeOp)
				return false;
		}
	}
	RgGraphDesc luaGraph = base;
	RgGraphDesc cppGraph = base;
	const RgRefusal luaApplied = applyFeaturePlan(luaGraph, luaPlan);
	const RgRefusal cppApplied = applyFeaturePlan(cppGraph, cppPlan);
	if (luaApplied.refused() != cppApplied.refused())
		return false;
	if (luaApplied.refused())
		return luaApplied.code == cppApplied.code;
	if (rgActiveGraphHash(luaGraph) != rgActiveGraphHash(cppGraph))
		return false;
	if (rgAttachmentTableHash(luaGraph) != rgAttachmentTableHash(cppGraph))
		return false;
	return noDiff(rgDiffGraphs(luaGraph, cppGraph, "lua", "cpp"));
}

/** 读生产脚本源文本。 */
std::string productionPlanText() {
	auto text = Knodax::file_io::readText(upscalePlanPath());
	REQUIRE_MESSAGE(text.has_value(), "读不到 " << upscalePlanPath());
	return *text;
}

/** 把一段文本里唯一的 old 换成 replacement（找不到 = REQUIRE 红，防变异静默失效）。 */
std::string replaceOnce(std::string text, std::string_view old, std::string_view replacement) {
	const size_t at = text.find(old);
	REQUIRE_MESSAGE(at != std::string::npos,
		"变异锚点不在生产脚本里（脚本改了？）：" << std::string{old});
	text.replace(at, old.size(), replacement);
	return text;
}

/** 全能力快照（本文件不考能力门，只考形状/装配）。 */
RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/** 合法基准 runtime（restir/denoise 显式关，同各装配夹具）。 */
RuntimeConfig legalBaseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiDenoiseShape = false;
	runtime.rtgiDenoiseSplitTail = false;
	return runtime;
}

/** 自家 upscale 8 pass 的 state 名单（顺序 = vendor 调度序；测试侧字面量，独立于被测码）。 */
constexpr std::array<std::string_view, 8> kOwnPassStates{{
	"upscale_prepare_inputs", "upscale_luma_pyramid", "upscale_shading_change_pyramid",
	"upscale_shading_change", "upscale_prepare_reactivity", "upscale_luma_instability",
	"upscale_accumulate_sharpen", "upscale_rcas"}};

const RgPassDesc* findPassByName(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& pass : desc.passes)
		if (pass.name == name)
			return &pass;
	return nullptr;
}

const RgAttachmentDesc* findAttachmentByName(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& attachment : desc.attachments)
		if (attachment.name == name)
			return &attachment;
	return nullptr;
}

bool hasSampleRead(const RgPassDesc& pass, std::string_view attachment) {
	return std::ranges::any_of(pass.inputs, [&](const RgPassAttachment& in) {
		return in.attachment == attachment && in.usage == RgUsage::sampleRead;
	});
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：Lua plan 与 C++ oracle 在真 deferred 图上逐项等价
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("阶段 3A/3B-1：upscale_own_plan.lua 与 planUpscaleOwn 落图逐项等价（23 图 + 1 buffer/8 pass/边/redirect）") {
	auto provider = loadProductionProvider();
	const RgFeaturePlanFn luaFn = resolveOwn(*provider);
	const RgGraphDesc base = baseWithVelocity();
	const RgPlanInput input{};
	const RgFeaturePlan luaPlan = luaFn(base, input);
	const RgFeaturePlan cppPlan = planUpscaleOwn(base, input);
	REQUIRE_MESSAGE(!luaPlan.refusal.refused(), luaPlan.refusal.message);
	REQUIRE_MESSAGE(!cppPlan.refusal.refused(), cppPlan.refusal.message);
	// 24 appendAttachment（23 图 + 1 参数缓冲）+ 8 insertPassBefore + 1 redirectInput = 33 ops。
	REQUIRE(luaPlan.ops.size() == 33u);
	REQUIRE(cppPlan.ops.size() == 33u);
	for (size_t i = 0; i < luaPlan.ops.size(); ++i)
		checkSameOp(luaPlan.ops[i], cppPlan.ops[i], i);

	RgGraphDesc luaGraph = base;
	RgGraphDesc cppGraph = base;
	const RgRefusal luaApplied = applyFeaturePlan(luaGraph, luaPlan);
	const RgRefusal cppApplied = applyFeaturePlan(cppGraph, cppPlan);
	REQUIRE_MESSAGE(!luaApplied.refused(), luaApplied.message);
	REQUIRE_MESSAGE(!cppApplied.refused(), cppApplied.message);
	CHECK(rgActiveGraphHash(luaGraph) == rgActiveGraphHash(cppGraph));
	CHECK(rgAttachmentTableHash(luaGraph) == rgAttachmentTableHash(cppGraph));
	CHECK(noDiff(rgDiffGraphs(luaGraph, cppGraph, "lua", "cpp")));
	CHECK(plansEquivalent(base, luaPlan, cppPlan));

	// 8 pass 顺序：紧贴 tonemap 之前、按 vendor 调度序。
	const size_t tonemapAt = std::ranges::find_if(luaGraph.passes,
		[](const RgPassDesc& p) { return p.name == "tonemap"; }) - luaGraph.passes.begin();
	REQUIRE(tonemapAt >= 8u);
	for (size_t i = 0; i < 8u; ++i) {
		const RgPassDesc& p = luaGraph.passes[tonemapAt - 8u + i];
		INFO("pass[" << i << "] = " << p.name);
		CHECK(p.name == std::string{kOwnPassStates[i]});
		CHECK(p.state == std::string{kOwnPassStates[i]});
		CHECK(p.kind == RgPassKind::compute);
		CHECK(p.compute.dispatch == RgComputeDispatch::bodyOwned);
		// 采样/写边 load/store 与 oracle 同形（load/store），全部 storeOp=store。
		for (const auto& in : p.inputs) {
			CHECK(in.loadOp == RgLoadOp::load);
			CHECK(in.storeOp == RgStoreOp::store);
		}
		for (const auto& out : p.outputs) {
			CHECK(out.loadOp == RgLoadOp::load);
			CHECK(out.storeOp == RgStoreOp::store);
		}
	}

	// 23 枚附件全在，SPD_MIPS 描述符链逐项与 oracle 相同（8 per-mip storage + 全 mip sampled）。
	size_t ownAttachmentCount = 0;
	for (const auto& want : upscaleOwnAttachmentDescs()) {
		const auto* luaAtt = findAttachmentByName(luaGraph, want.desc.name);
		const auto* cppAtt = findAttachmentByName(cppGraph, want.desc.name);
		INFO("attachment " << want.desc.name);
		REQUIRE(luaAtt != nullptr);
		REQUIRE(cppAtt != nullptr);
		++ownAttachmentCount;
		CHECK(luaAtt->kind == RgAttachmentKind::offscreen);
		CHECK(luaAtt->format == cppAtt->format);
		CHECK(luaAtt->extent == cppAtt->extent);
		CHECK(luaAtt->extentScale == cppAtt->extentScale);
		CHECK(luaAtt->extentBase == cppAtt->extentBase);
		CHECK(luaAtt->mipLevels == cppAtt->mipLevels);
		CHECK(luaAtt->history == cppAtt->history);
		CHECK(luaAtt->storageImage == cppAtt->storageImage);
		CHECK(luaAtt->reserved == cppAtt->reserved);
		CHECK(luaAtt->resident == cppAtt->resident);
		CHECK(luaAtt->usage == cppAtt->usage);
		REQUIRE(luaAtt->descriptors.size() == cppAtt->descriptors.size());
		for (size_t k = 0; k < luaAtt->descriptors.size(); ++k) {
			CHECK(luaAtt->descriptors[k].mipLevel == cppAtt->descriptors[k].mipLevel);
			CHECK(luaAtt->descriptors[k].mipCount == cppAtt->descriptors[k].mipCount);
			CHECK(luaAtt->descriptors[k].type == cppAtt->descriptors[k].type);
			CHECK(luaAtt->descriptors[k].layout == cppAtt->descriptors[k].layout);
		}
	}
	CHECK(ownAttachmentCount == 23u);
	// 阶段 3B-1：第 24 枚 = 参数缓冲（buffer 档 resident，format=inherit），两侧同形。
	{
		const auto* luaAtt = findAttachmentByName(luaGraph, kUpscaleParamBufferName);
		const auto* cppAtt = findAttachmentByName(cppGraph, kUpscaleParamBufferName);
		REQUIRE(luaAtt != nullptr);
		REQUIRE(cppAtt != nullptr);
		CHECK(luaAtt->kind == RgAttachmentKind::buffer);
		CHECK(cppAtt->kind == RgAttachmentKind::buffer);
		CHECK(luaAtt->format == "inherit");
		CHECK(cppAtt->format == "inherit");
		CHECK(luaAtt->resident);
		CHECK(cppAtt->resident);
		CHECK(luaAtt->descriptors.empty());
		CHECK(cppAtt->descriptors.empty());
		// 参数缓冲 storageRead 边只在 3 个消费 pass。
		for (std::string_view state : {kUpscalePrepareReactivityState,
			     kUpscaleAccumulateSharpenState, kUpscaleRcasState}) {
			const auto& p = *findPassByName(luaGraph, state);
			const bool has = std::ranges::any_of(p.inputs, [&](const RgPassAttachment& in) {
				return in.attachment == kUpscaleParamBufferName
					&& in.usage == RgUsage::storageRead;
			});
			CHECK_MESSAGE(has, "pass " << state << " 缺参数缓冲 storageRead 边");
		}
	}

	// ping-pong union：3 组各两枚槽在 outputs 侧 = storageImageReadWrite。
	for (std::string_view rwName : {kUpscaleAccumulation1Name, kUpscaleAccumulation2Name,
		     kUpscaleLumaHistory1Name, kUpscaleLumaHistory2Name,
		     kUpscaleInternalUpscaled1Name, kUpscaleInternalUpscaled2Name}) {
		const auto& pass = *findPassByName(
			luaGraph, rwName == kUpscaleAccumulation1Name
				       || rwName == kUpscaleAccumulation2Name
				? kUpscalePrepareReactivityState
				: (rwName == kUpscaleLumaHistory1Name
						  || rwName == kUpscaleLumaHistory2Name
					  ? kUpscaleLumaInstabilityState
					  : kUpscaleAccumulateSharpenState));
		const auto it = std::ranges::find_if(pass.outputs, [&](const RgPassAttachment& o) {
			return o.attachment == rwName && o.usage == RgUsage::storageImageReadWrite;
		});
		CHECK_MESSAGE(it != pass.outputs.end(), "缺 readWrite output：" << rwName);
	}

	// tonemap redirect：旧色输入（scene_hdr）被换成 upscale_out（sampleRead）。
	const RgPassDesc* tonemap = findPassByName(luaGraph, kTonemapState);
	REQUIRE(tonemap != nullptr);
	CHECK(hasSampleRead(*tonemap, kUpscaleOutName));
	CHECK_FALSE(hasSampleRead(*tonemap, kSceneHdrName));

	// 两边都能编译且零警告。
	const auto luaCompiled = compileRenderGraph(luaGraph);
	const auto cppCompiled = compileRenderGraph(cppGraph);
	REQUIRE_MESSAGE(luaCompiled.has_value(), luaCompiled.error().describe());
	REQUIRE_MESSAGE(cppCompiled.has_value(), cppCompiled.error().describe());
	CHECK(luaCompiled->warnings.empty());
	CHECK(cppCompiled->warnings.empty());
}

TEST_CASE("阶段 3A：幂等 + 拒绝面同码（互斥/缺 tonemap/色输入/depth/velocity）") {
	auto provider = loadProductionProvider();
	const RgFeaturePlanFn luaFn = resolveOwn(*provider);
	const auto evalBoth = [&](const RgGraphDesc& base) {
		const RgFeaturePlan luaPlan = luaFn(base, RgPlanInput{});
		const RgFeaturePlan cppPlan = planUpscaleOwn(base, RgPlanInput{});
		CHECK(sameRefusal(luaPlan, cppPlan));
		return std::pair{luaPlan, cppPlan};
	};

	// 幂等：已应用的图上两边都 = 空 ops、不拒绝。
	{
		const RgGraphDesc base = baseWithVelocity();
		RgGraphDesc applied = base;
		REQUIRE_FALSE(applyFeaturePlan(applied, planUpscaleOwn(base, RgPlanInput{})).refused());
		const auto [luaPlan, cppPlan] = evalBoth(applied);
		CHECK_FALSE(luaPlan.refusal.refused());
		CHECK_FALSE(cppPlan.refusal.refused());
		CHECK(luaPlan.ops.empty());
		CHECK(cppPlan.ops.empty());
	}

	// 与 vendor 黑盒互斥：先落 vendor planUpscale → 两边 orderConflict。
	{
		const RgGraphDesc base = baseWithVelocity();
		RgGraphDesc vendor = base;
		const RgFeaturePlan vendorPlan = planUpscale(base, RgPlanInput{});
		REQUIRE_FALSE(vendorPlan.refusal.refused());
		REQUIRE_FALSE(applyFeaturePlan(vendor, vendorPlan).refused());
		const auto [luaPlan, cppPlan] = evalBoth(vendor);
		CHECK(luaPlan.refusal.code == RgRefusalCode::orderConflict);
		CHECK(cppPlan.refusal.code == RgRefusalCode::orderConflict);
	}

	// 缺 tonemap → missingAnchor。
	{
		RgGraphDesc base = baseWithVelocity();
		std::erase_if(base.passes,
			[](const RgPassDesc& p) { return p.name == std::string{kTonemapState}; });
		const auto [luaPlan, cppPlan] = evalBoth(base);
		CHECK(luaPlan.refusal.code == RgRefusalCode::missingAnchor);
		CHECK(cppPlan.refusal.code == RgRefusalCode::missingAnchor);
	}

	// 缺 tonemap 色输入 → missingRole。
	{
		RgGraphDesc base = baseWithVelocity();
		for (auto& pass : base.passes) {
			if (pass.name != kTonemapState)
				continue;
			std::erase_if(pass.inputs, [&](const RgPassAttachment& in) {
				if (in.usage != RgUsage::sampleRead)
					return false;
				const auto* att = findAttachmentByName(base, in.attachment);
				return att != nullptr
					&& (att->kind == RgAttachmentKind::offscreen
						|| att->kind == RgAttachmentKind::swapchain);
			});
		}
		const auto [luaPlan, cppPlan] = evalBoth(base);
		CHECK(luaPlan.refusal.code == RgRefusalCode::missingRole);
		CHECK(cppPlan.refusal.code == RgRefusalCode::missingRole);
	}

	// 缺 depth → missingRole。
	{
		RgGraphDesc base = baseWithVelocity();
		std::erase_if(base.attachments, [](const RgAttachmentDesc& a) {
			return a.name == std::string{kDepthName};
		});
		const auto [luaPlan, cppPlan] = evalBoth(base);
		CHECK(luaPlan.refusal.code == RgRefusalCode::missingRole);
		CHECK(cppPlan.refusal.code == RgRefusalCode::missingRole);
	}

	// 缺 velocity → missingRole（未落 velocity 的 deferred 图）。
	{
		const RgGraphDesc base = deferredRenderGraphDesc();
		const auto [luaPlan, cppPlan] = evalBoth(base);
		CHECK(luaPlan.refusal.code == RgRefusalCode::missingRole);
		CHECK(cppPlan.refusal.code == RgRefusalCode::missingRole);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：owner 唯一 + catalog provides + 真装配；交付图无训练/反向节点
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("阶段 3A：aa.fsr 生产静态表已移除（无 provider 解析为空；坏 provider 不回落 C++）") {
	// 一个特性只能一个 owner：静态表不再有 aa.fsr → planUpscaleOwn。
	CHECK_FALSE(featurePlanFunction("aa.fsr"));
	// 外部 provider 装载失败（resolve 未命中）也不回落 C++（main 在装载失败时拒启动）。
	LuaPlanProvider broken;
	std::string error;
	CHECK_FALSE(broken.load("aa.fsr", "/nonexistent/upscale_own_plan.lua", error));
	CHECK_FALSE(error.empty());
	CHECK_FALSE(broken.resolve("aa.fsr"));
	CHECK_FALSE(featurePlanFunction("aa.fsr", &broken));
}

TEST_CASE("阶段 3A：catalog provides 不回归且真装配走 Lua provider；交付图不含训练/反向节点") {
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgImplementationDesc* impl = catalog.implementation("aa.fsr");
	REQUIRE(impl != nullptr);
	// providesPasses = 8 条自家 pass（逐项顺序对账）。
	REQUIRE(impl->providesPasses.size() == 8u);
	for (size_t i = 0; i < 8u; ++i)
		CHECK(impl->providesPasses[i] == std::string{kOwnPassStates[i]});
	// providesAttachments = 24 枚（23 图与 upscaleOwnAttachmentDescs 同集 + 参数缓冲）。
	CHECK(impl->providesAttachments.size() == 24u);
	CHECK(std::ranges::find(impl->providesAttachments, std::string{kUpscaleOutName})
		!= impl->providesAttachments.end());
	CHECK(std::ranges::find(impl->providesAttachments, std::string{kUpscaleParamBufferName})
		!= impl->providesAttachments.end());
	for (const auto& want : upscaleOwnAttachmentDescs())
		CHECK(std::ranges::find(impl->providesAttachments, want.desc.name)
			!= impl->providesAttachments.end());

	// 真装配：catalog + builtinIntent + Lua provider（与 main 的装配同形）。
	auto provider = loadProductionProvider();
	RuntimeConfig runtime = legalBaseRuntime();
	runtime.aa = AaMode::fsr;
	runtime.velocityField = true;
	const RgGraphAssemblyContext context{.basePlanProvider = std::make_shared<LuaBasePlanProvider>(),
		.catalog = builtinFeatureCatalog(), .capability = allCapabilities(),
		.runtime = runtime, .shadow = ShadowConfig{}, .diagnosticsPicking = false,
		.planProvider = provider};
	auto assembled = assembleGraph(context, builtinIntent(runtime, ShadowConfig{}), false, {});
	REQUIRE_MESSAGE(assembled.has_value(), assembled.error().message);
	const RgGraphDesc& desc = assembled->desc;
	CHECK(std::ranges::find(assembled->applied, std::string{"aa.fsr"}) != assembled->applied.end());
	// 8 条 pass + 23 图附件 + 参数缓冲都在（按名查）。
	for (std::string_view state : kOwnPassStates) {
		const auto* pass = findPassByName(desc, state);
		REQUIRE_MESSAGE(pass != nullptr, "装配图缺 pass " << state);
		CHECK(pass->kind == RgPassKind::compute);
	}
	for (const auto& want : upscaleOwnAttachmentDescs())
		REQUIRE_MESSAGE(findAttachmentByName(desc, want.desc.name) != nullptr,
			"装配图缺附件 " << want.desc.name);
	const auto* paramsAtt = findAttachmentByName(desc, kUpscaleParamBufferName);
	REQUIRE_MESSAGE(paramsAtt != nullptr, "装配图缺参数缓冲");
	CHECK(paramsAtt->kind == RgAttachmentKind::buffer);
	// 图发 buffer 屏障：首个 storageRead 读者（prepare_reactivity）前一条 hostWrite→computeRead。
	{
		const std::string_view reader = [&] {
			for (const auto& p : desc.passes)
				for (const auto& in : p.inputs)
					if (in.attachment == std::string{kUpscaleParamBufferName}
						&& in.usage == RgUsage::storageRead)
						return std::string_view{p.name};
			return std::string_view{};
		}();
		REQUIRE(reader == kUpscalePrepareReactivityState);
		for (const auto& p : assembled->graph.passes) {
			if (p.name == reader) {
				REQUIRE(p.bufferBarriers.size() == 1u);
				CHECK(p.bufferBarriers[0].buffer == std::string{kUpscaleParamBufferName});
			} else {
				CHECK(p.bufferBarriers.empty());
			}
		}
	}
	// 交付图结构上不含训练/反向节点（阶段 3A 红线：前向图只有前向 8 pass）。
	for (const auto& pass : desc.passes) {
		INFO("pass " << pass.name << " / state " << pass.state);
		CHECK(pass.name.find("train") == std::string::npos);
		CHECK(pass.name.find("loss") == std::string::npos);
		CHECK(pass.name.find("bwd") == std::string::npos);
		CHECK(pass.name.find("reverse") == std::string::npos);
		CHECK(pass.name.find("adjoint") == std::string::npos);
		CHECK(pass.state.find("train") == std::string::npos);
		CHECK(pass.state.find("loss") == std::string::npos);
		CHECK(pass.state.find("bwd") == std::string::npos);
		CHECK(pass.state.find("reverse") == std::string::npos);
		CHECK(pass.state.find("adjoint") == std::string::npos);
	}
	for (const auto& att : desc.attachments) {
		INFO("attachment " << att.name);
		CHECK(att.name.find("train") == std::string::npos);
		CHECK(att.name.find("loss") == std::string::npos);
		CHECK(att.name.find("bwd") == std::string::npos);
		CHECK(att.name.find("reverse") == std::string::npos);
		CHECK(att.name.find("adjoint") == std::string::npos);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：反锚变异（改错 usage / 改错锚 / 删关键节点必须被判不等）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("阶段 3A 反锚：生产脚本变异后与 C++ oracle 判不等") {
	const std::string source = productionPlanText();
	const RgGraphDesc base = baseWithVelocity();
	const RgFeaturePlan cppPlan = planUpscaleOwn(base, RgPlanInput{});

	// 阳性锚点：未变异的生产脚本本身与 oracle 等价（否则下面三条变异判不等没有意义）。
	{
		TempLuaFile pristine{"pristine", source};
		LuaPlanProvider provider;
		std::string error;
		REQUIRE_MESSAGE(provider.load("aa.fsr", pristine.pathStr(), error), error);
		const RgFeaturePlan luaPlan = resolveOwn(provider)(base, RgPlanInput{});
		CHECK_MESSAGE(plansEquivalent(base, luaPlan, cppPlan),
			"未变异的生产脚本必须与 C++ oracle 等价");
	}

	const auto luaPlanFrom = [&](std::string_view tag, std::string_view mutated) {
		TempLuaFile script{tag, mutated};
		LuaPlanProvider provider;
		std::string error;
		REQUIRE_MESSAGE(provider.load("aa.fsr", script.pathStr(), error), error);
		return resolveOwn(provider)(base, RgPlanInput{});
	};

	// M1 改错 usage：tonemap redirect 的 usage 从 sampleRead 改成 storageImageRead。
	{
		const std::string mutated = replaceOnce(source,
			"g:redirect_input(rg.name.tonemap, old, rg.name.upscale_out, rg.usage.sampleRead)",
			"g:redirect_input(rg.name.tonemap, old, rg.name.upscale_out, "
			"rg.usage.storageImageRead)");
		const RgFeaturePlan luaPlan = luaPlanFrom("mut_usage", mutated);
		CHECK_FALSE(luaPlan.refusal.refused());  // 变异不是靠 plan 拒绝「蒙红」
		CHECK_FALSE(plansEquivalent(base, luaPlan, cppPlan));
	}

	// M2 改错锚：rcas 从 tonemap 前插到 light 前（次序/位置漂）。
	{
		const std::string mutated = replaceOnce(source,
			"srv(p, rg.name.upscale_internal_upscaled_2)\n"
			"    p:input(rg.name.upscale_param_buffer, rg.usage.storageRead)\n"
			"    g:insert_before(p, rg.name.tonemap)",
			"srv(p, rg.name.upscale_internal_upscaled_2)\n"
			"    p:input(rg.name.upscale_param_buffer, rg.usage.storageRead)\n"
			"    g:insert_before(p, rg.name.light)");
		const RgFeaturePlan luaPlan = luaPlanFrom("mut_anchor", mutated);
		CHECK_FALSE(luaPlan.refusal.refused());
		CHECK_FALSE(plansEquivalent(base, luaPlan, cppPlan));
	}

	// M3 删关键节点：删掉 rcas 的 insert（8 → 7 条 pass、upscale_out 无写者）。
	{
		const std::string mutated = replaceOnce(source,
			"srv(p, rg.name.upscale_internal_upscaled_2)\n"
			"    p:input(rg.name.upscale_param_buffer, rg.usage.storageRead)\n"
			"    g:insert_before(p, rg.name.tonemap)",
			"srv(p, rg.name.upscale_internal_upscaled_2)\n"
			"    p:input(rg.name.upscale_param_buffer, rg.usage.storageRead)");
		const RgFeaturePlan luaPlan = luaPlanFrom("mut_delete", mutated);
		CHECK_FALSE(luaPlan.refusal.refused());
		CHECK_FALSE(plansEquivalent(base, luaPlan, cppPlan));
	}
}

}  // namespace Knodax
