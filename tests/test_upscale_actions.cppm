module;
/**
 * test_upscale_actions —— 阶段 3 小步 D：自家上采样**清值决策 + pass 元数据契约**离线验收
 * （kdxbase / kdxscene，零设备；`just test`）。
 *
 * ## 被测契约（四组）
 *
 *  1. clear 决策表：首帧 even / 续帧 odd / reset / depthInverted / 同目标去重，逐条对
 *     `upscale_tables` 的 15 动作与 vendor 调度序期望（含 reconstructedDepth 的 r32_uint
 *     清值走 uint32 位模式路径）；
 *  2. discard 清单：discardAliasable 5 枚来自动作表（无 GPU 命令）；
 *  3. 状态机扩展对齐：`upscaleParitySlots` 奇偶 srv/uav / extent 变化重建上下文后
 *     firstExecution/resourceFrameIndex/frameIndex/reset 归零（与 `upscale_params` 黄金同源）；
 *  4. 8 pass 元数据：state 名（pass_vocabulary）↔ 表 `stateName` ↔ shader 文件 ↔
 *     `computeBindings` 行序/方向/条数，且每个逻辑绑定都解析到资源表里的物理资源。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   M1. 清值动作挂错 owning pass / 漏 actionTriggered 条件 → 组 1 用例红。
 *   M2. reconstructedDepth 用 float 清值路径或位模式不算 1.0f → 组 1 kind/uint 断言红。
 *   M3. accumulator resetClear 忽略 parity（不解析 srv 侧）→ 组 1 odd/reset 用例红。
 *   M4. 去重逻辑删掉 → 首帧 prepareReactivity 多出一条 accumulation1 → size 断言红。
 *   M5. `spdMipsLevel*` 别名解析改成不同 id / 漏掉 → 组 4 / test_upscale_params 红。
 *   M6. 表里 stateName/shaderFile 与 pass_vocabulary/生成物名漂 → 组 4 逐项断言红。
 */
#include <doctest/doctest.h>
#include <array>
#include <bit>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

export module test_upscale_actions;

import kdxstd;
import upscale_types;
import upscale_params;
import upscale_tables;
import upscale_actions;
import pass_vocabulary;
import compute_bindings_generated;

namespace Knodax {
namespace {

uint32_t bits(float v) { return std::bit_cast<uint32_t>(v); }

const UpscaleClearOp* opFor(const std::vector<UpscaleClearOp>& ops, UpscaleBinding target) {
	for (const auto& op : ops)
		if (op.target == target)
			return &op;
	return nullptr;
}

}  // namespace

TEST_CASE("clear 决策：首帧 even（四动作类 + 去重 + 整数格式 uint32 路径）") {
	const UpscaleParitySlots even = upscaleParitySlots(false);
	// prepare_inputs：首帧清 luma1/luma2（float 0）+ 每帧清 reconstructedDepth（1.0 → uint 位模式）
	const auto prep = upscaleClearOpsForPass(UpscalePass::prepareInputs, even,
		/*firstExecution=*/true, /*resetAccumulation=*/true, /*depthInverted=*/false);
	REQUIRE(prep.size() == 3u);
	CHECK(prep[0].target == UpscaleBinding::luma1);
	CHECK(prep[0].kind == UpscaleClearValueKind::float32);
	CHECK(bits(prep[0].floatValue[0]) == 0u);
	CHECK(prep[1].target == UpscaleBinding::luma2);
	CHECK(prep[1].kind == UpscaleClearValueKind::float32);
	REQUIRE(prep[2].target == UpscaleBinding::reconstructedPrevNearestDepth);
	CHECK(prep[2].kind == UpscaleClearValueKind::uint32);
	CHECK(prep[2].uintValue[0] == bits(1.0f));  // 0x3f800000（vendor 清值字节、规范 uint 路径）
	CHECK(bits(prep[2].floatValue[0]) == bits(1.0f));

	// prepare_reactivity：首帧清 accum1/2；resetClear 的 accumulation → srv 侧（even=accum1）
	// 与 firstExecutionClear 同目标同值 → 去重后只剩 2 条。
	const auto react = upscaleClearOpsForPass(UpscalePass::prepareReactivity, even, true, true, false);
	REQUIRE(react.size() == 2u);
	CHECK(react[0].target == UpscaleBinding::accumulation1);
	CHECK(react[1].target == UpscaleBinding::accumulation2);
	CHECK(react[0].kind == UpscaleClearValueKind::float32);
	CHECK(bits(react[0].floatValue[0]) == 0u);

	// luma_pyramid：resetClear spdMips(0) + frameInfo({-1,1,0,0})、每帧 spdAtomicCount(uint 0)、
	// 每帧 spdMips(0) 与 resetClear 去重 → 3 条。
	const auto luma = upscaleClearOpsForPass(UpscalePass::lumaPyramid, even, true, true, false);
	REQUIRE(luma.size() == 3u);
	CHECK(luma[0].target == UpscaleBinding::spdMips);
	CHECK(luma[0].kind == UpscaleClearValueKind::float32);
	CHECK(luma[1].target == UpscaleBinding::frameInfo);
	CHECK(bits(luma[1].floatValue[0]) == bits(-1.0f));
	CHECK(bits(luma[1].floatValue[1]) == bits(1.0f));
	CHECK(bits(luma[1].floatValue[2]) == 0u);
	CHECK(bits(luma[1].floatValue[3]) == 0u);
	CHECK(luma[2].target == UpscaleBinding::spdAtomicCount);
	CHECK(luma[2].kind == UpscaleClearValueKind::uint32);
	CHECK(luma[2].uintValue[0] == 0u);

	// 其余 5 条 pass 无清命令（discard 无 GPU 命令）。
	for (UpscalePass p : {UpscalePass::shadingChangePyramid, UpscalePass::shadingChange,
			 UpscalePass::lumaInstability, UpscalePass::accumulateSharpen, UpscalePass::rcas}) {
		const auto ops = upscaleClearOpsForPass(p, even, true, true, false);
		CHECK(ops.empty());
	}

	// 动作触发判据（清值决策与夹具 manifest 过滤的同一单源）：首帧/reset 两条件 + 无条件类。
	CHECK(upscaleActionTriggeredForFrame(UpscaleActionClass::firstExecutionClear, true, false));
	CHECK_FALSE(upscaleActionTriggeredForFrame(UpscaleActionClass::firstExecutionClear, false, true));
	CHECK(upscaleActionTriggeredForFrame(UpscaleActionClass::resetClear, false, true));
	CHECK_FALSE(upscaleActionTriggeredForFrame(UpscaleActionClass::resetClear, true, false));
	CHECK(upscaleActionTriggeredForFrame(UpscaleActionClass::clearSpdMips, false, false));
	CHECK(upscaleActionTriggeredForFrame(UpscaleActionClass::clearReconstructedDepth, false, false));
	CHECK(upscaleActionTriggeredForFrame(UpscaleActionClass::discardAliasable, false, false));
}

TEST_CASE("clear 决策：续帧 odd / reset / resetClear 选 srv 侧 / depthInverted") {
	const UpscaleParitySlots odd = upscaleParitySlots(true);
	// 续帧不 reset：prepare_inputs 只剩每帧 reconstructedDepth；prepare_reactivity 空
	const auto prep = upscaleClearOpsForPass(UpscalePass::prepareInputs, odd, false, false, false);
	REQUIRE(prep.size() == 1u);
	CHECK(prep[0].target == UpscaleBinding::reconstructedPrevNearestDepth);
	CHECK(prep[0].kind == UpscaleClearValueKind::uint32);
	CHECK(prep[0].uintValue[0] == bits(1.0f));
	CHECK(upscaleClearOpsForPass(UpscalePass::prepareReactivity, odd, false, false, false).empty());

	// 续帧 reset（odd）：resetClear accumulation → srv 侧 = accumulation2；frameInfo 回来；
	// spdMips 与 clearSpdMips 去重。
	const auto react = upscaleClearOpsForPass(UpscalePass::prepareReactivity, odd, false, true, false);
	REQUIRE(react.size() == 1u);
	CHECK(react[0].target == UpscaleBinding::accumulation2);
	const auto luma = upscaleClearOpsForPass(UpscalePass::lumaPyramid, odd, false, true, false);
	REQUIRE(luma.size() == 3u);
	CHECK(opFor(luma, UpscaleBinding::frameInfo) != nullptr);
	CHECK(opFor(luma, UpscaleBinding::spdMips) != nullptr);
	CHECK(opFor(luma, UpscaleBinding::spdAtomicCount) != nullptr);

	// 续帧不 reset 的 luma_pyramid：每帧 spdMips + spdAtomicCount，无 frameInfo。
	const auto lumaNoReset
		= upscaleClearOpsForPass(UpscalePass::lumaPyramid, odd, false, false, false);
	REQUIRE(lumaNoReset.size() == 2u);
	// 顺序 = 动作表序（clearSpdAtomic 在表内先于 clearSpdMips）；两条都在 dispatch 前。
	CHECK(lumaNoReset[0].target == UpscaleBinding::spdAtomicCount);
	CHECK(lumaNoReset[1].target == UpscaleBinding::spdMips);

	// depthInverted=true → reconstructedDepth 清 0（r32_uint 的 uint32 路径 = 0）。
	const auto inv = upscaleClearOpsForPass(UpscalePass::prepareInputs, odd, false, false, true);
	REQUIRE(inv.size() == 1u);
	CHECK(inv[0].kind == UpscaleClearValueKind::uint32);
	CHECK(inv[0].uintValue[0] == 0u);
	CHECK(bits(inv[0].floatValue[0]) == 0u);
	CHECK(bits(upscaleReconstructedDepthClear(true)) == 0u);
	CHECK(bits(upscaleReconstructedDepthClear(false)) == bits(1.0f));
}

TEST_CASE("积分格式分类 + discard 清单（5 枚、无 GPU 命令）") {
	CHECK(upscaleIsIntegerBinding(UpscaleBinding::spdAtomicCount));
	CHECK(upscaleIsIntegerBinding(UpscaleBinding::reconstructedPrevNearestDepth));
	CHECK_FALSE(upscaleIsIntegerBinding(UpscaleBinding::accumulation1));
	CHECK_FALSE(upscaleIsIntegerBinding(UpscaleBinding::luma1));
	CHECK_FALSE(upscaleIsIntegerBinding(UpscaleBinding::spdMips));
	CHECK_FALSE(upscaleIsIntegerBinding(UpscaleBinding::frameInfo));
	CHECK_FALSE(upscaleIsIntegerBinding(UpscaleBinding::dilatedReactiveMasks));

	const auto discarded = upscaleDiscardTargets();
	REQUIRE(discarded.size() == 5u);
	CHECK(discarded[0] == UpscaleBinding::intermediateFp16x1);
	CHECK(discarded[1] == UpscaleBinding::shadingChange);
	CHECK(discarded[2] == UpscaleBinding::newLocks);
	CHECK(discarded[3] == UpscaleBinding::farthestDepthMip1);
	CHECK(discarded[4] == UpscaleBinding::dilatedReactiveMasks);
}

TEST_CASE("相位单源 + extent 变化重建上下文（状态机重置语义）") {
	const UpscaleParitySlots even = upscaleParitySlots(false);
	const UpscaleParitySlots odd = upscaleParitySlots(true);
	CHECK(even.accumulationSrv == static_cast<int32_t>(UpscaleBinding::accumulation1));
	CHECK(even.accumulationUav == static_cast<int32_t>(UpscaleBinding::accumulation2));
	CHECK(odd.accumulationSrv == static_cast<int32_t>(UpscaleBinding::accumulation2));
	CHECK(odd.accumulationUav == static_cast<int32_t>(UpscaleBinding::accumulation1));
	CHECK(even.currentLumaSrv == static_cast<int32_t>(UpscaleBinding::luma1));
	CHECK(odd.currentLumaSrv == static_cast<int32_t>(UpscaleBinding::luma2));
	CHECK(even.previousLumaSrv == static_cast<int32_t>(UpscaleBinding::luma2));
	CHECK(odd.previousLumaSrv == static_cast<int32_t>(UpscaleBinding::luma1));

	// 上下文重置（= preFrame extent 变化重建）：新 context 首帧语义归零。
	UpscaleContext first = upscaleCreateContext(UpscaleExtent{320u, 180u}, UpscaleExtent{640u, 360u});
	UpscaleDispatchDesc d{};
	d.renderSize = UpscaleExtent{320u, 180u};
	d.upscaleSize = UpscaleExtent{640u, 360u};
	d.reset = false;
	const UpscaleFrame f1 = upscaleBuildFrame(first,
		UpscaleDispatchDesc{.jitterOffset = {0.25f, -0.25f},
			.frameTimeDelta = 16.6f, .preExposure = 1.0f, .cameraNear = 0.1f,
			.cameraFar = 1000.0f, .cameraFovAngleVertical = 1.0f, .renderSize = d.renderSize,
			.upscaleSize = d.upscaleSize, .reset = true},
		static_cast<uint32_t>(UpscaleContextFlag::highDynamicRange));
	CHECK(f1.resetAccumulation);
	CHECK(f1.constants.frameIndex == 0.0f);
	CHECK(f1.resourceFrameIndex == 0u);
	CHECK_FALSE(first.firstExecution);

	UpscaleContext resized
		= upscaleCreateContext(UpscaleExtent{640u, 360u}, UpscaleExtent{1280u, 720u});
	CHECK(resized.firstExecution);
	CHECK(resized.resourceFrameIndex == 0u);
	const UpscaleFrame fr = upscaleBuildFrame(resized,
		UpscaleDispatchDesc{.jitterOffset = {0.25f, -0.25f}, .frameTimeDelta = 16.6f,
			.preExposure = 1.0f, .cameraNear = 0.1f, .cameraFar = 1000.0f,
			.cameraFovAngleVertical = 1.0f, .renderSize = UpscaleExtent{640u, 360u},
			.upscaleSize = UpscaleExtent{1280u, 720u}, .reset = false},
		static_cast<uint32_t>(UpscaleContextFlag::highDynamicRange));
	CHECK(fr.resetAccumulation);  // 新 context 首帧即使 dispatch.reset=false 也 reset
	CHECK(fr.constants.frameIndex == 0.0f);
	CHECK(fr.constants.previousFrameRenderSize[0] == 0);
	CHECK(fr.constants.deltaPreExposure == 1.0f);
}

TEST_CASE("8 pass 元数据：state↔表↔shader↔binding 表一致且无悬空绑定") {
	constexpr std::array<std::string_view, 8> kExpectedStates{{
		kUpscalePrepareInputsState, kUpscaleLumaPyramidState,
		kUpscaleShadingChangePyramidState, kUpscaleShadingChangeState,
		kUpscalePrepareReactivityState, kUpscaleLumaInstabilityState,
		kUpscaleAccumulateSharpenState, kUpscaleRcasState}};
	const auto specs = upscalePassSpecs();
	const auto resources = upscaleResourceSpecs();
	REQUIRE(specs.size() == kExpectedStates.size());
	const UpscaleParitySlots even = upscaleParitySlots(false);
	const UpscaleParitySlots odd = upscaleParitySlots(true);
	for (size_t i = 0; i < specs.size(); ++i) {
		const UpscalePassSpec& ps = specs[i];
		INFO("pass[" << i << "] state=" << ps.stateName << " shader=" << ps.shaderFile);
		CHECK(ps.stateName == kExpectedStates[i]);
		CHECK(isComputePassState(ps.stateName));
		const auto rows = computeBindings(ps.shaderFile);
		REQUIRE_MESSAGE(!rows.empty(), "shader 不在 compute_bindings_generated: " << ps.shaderFile);
		const size_t resourceCount = ps.srv.size() + ps.uav.size();
		// 阶段 3B-1：sampler 行（readable/writable 均 false）之后是参数缓冲行（可读不可写），
		// 且只在 3 个消费 pass 出现（与 upscalePassReadsTrainableParams 集合一致）。
		const bool usesParams = upscalePassReadsTrainableParams(ps.pass);
		size_t cursor = resourceCount;
		REQUIRE(rows.size() >= resourceCount);
		while (cursor < rows.size() && rows[cursor].name != kUpscaleTrainableParamsBindingName) {
			CHECK(rows[cursor].binding == static_cast<uint32_t>(cursor));
			CHECK_FALSE(rows[cursor].readable);
			CHECK_FALSE(rows[cursor].writable);
			++cursor;
		}
		if (usesParams) {
			REQUIRE(cursor + 1u == rows.size());
			const auto& paramRow = rows[cursor];
			CHECK(paramRow.name == kUpscaleTrainableParamsBindingName);
			CHECK(paramRow.binding == static_cast<uint32_t>(cursor));
			CHECK(paramRow.readable);
			CHECK_FALSE(paramRow.writable);
		} else {
			CHECK(cursor == rows.size());
		}
		for (size_t j = 0; j < resourceCount; ++j) {
			CHECK(rows[j].binding == static_cast<uint32_t>(j));
			const bool isSrv = j < ps.srv.size();
			if (isSrv)
				CHECK_FALSE(rows[j].writable);
			else
				CHECK(rows[j].writable);
			const UpscaleBinding logical = isSrv ? ps.srv[j] : ps.uav[j - ps.srv.size()];
			switch (logical) {
				case UpscaleBinding::inputColor:
				case UpscaleBinding::inputMotionVectors:
				case UpscaleBinding::inputDepth:
				case UpscaleBinding::inputExposure:
				case UpscaleBinding::inputReactiveMask:
				case UpscaleBinding::inputTransparencyAndCompositionMask:
					continue;  // 外部输入槽（节点体构造期单源解析）
				default: break;
			}
			for (const auto& parity : {even, odd}) {
				const int32_t physical = upscaleResolveBindingId(logical, isSrv, parity);
				REQUIRE_MESSAGE(physical >= 0,
					"逻辑绑定悬空: pass=" << ps.stateName << " binding=" << rows[j].name);
				bool inTable = false;
				for (const auto& r : resources)
					if (static_cast<int32_t>(r.binding) == physical)
						inTable = true;
				CHECK_MESSAGE(inTable, "解析到资源表外的物理 id=" << physical);
			}
		}
	}
}

}  // namespace Knodax
