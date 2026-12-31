module;
/**
 * test_upscale_params —— 自家上采样（阶段 3 `upscale.fsr_own`）常量生产 + 静态数据表契约（kdxbase，零设备）。
 *
 * ## 期望值出处（不抄被测码）
 *   黄金位模式 = 阶段 2 vendor oracle 产物（阶段 3 切片 A 起基准 = dev-only 能力覆盖采的
 *   **vendor fp32 非 LUT** 参考表 `build/fsr_oracle_fp32/devN/spatial_static/run1/manifest.json`；
 *   常量块/dispatch/资源/动作/相位与阶段 2 三设备一致，绑定表按非 LUT 排列 = 7 项）：
 *   该 manifest 的 `constantsBits` / `spdBits` / `rcasBits` / `dispatchBits` 与 `passes` 的
 *   dispatch 三元组；资源/动作/相位槽取自同 manifest 的 `resources` / `actions` / `pingPong`。
 *   场景参数 = `third_party/fsr/smoke/fsr_oracle.cpp` 的 spatial_static 喂法
 *   （320×180 → 640×360，frameTimeDelta=16.6，preExposure=1，near=0.1，far=1000，
 *   fov=1，jitter=(0.25,-0.25)，sharpness=0.2，HDR|DEBUG_CHECKING=257）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   1. `deviceToViewDepth` 任一系数改式（如把 `-fQ` 符号写反）→ 位模式锚点红。
 *   2. `frameTimeDelta` 去掉 `/1000` 或 `[0,1]` 钳制 → `deltaTime` 位红。
 *   3. `deltaPreExposure` 首帧直接做比值（上一帧 0）→ 首帧位红。
 *   4. `jitterPhaseCount` 重置/渐变规则反过来 → 32/相位位红。
 *   5. `resetAccumulation` 忽略 firstExecution → 首帧 frameIndex 位红。
 *   6. `resourceFrameIndex & 1` 相位取反或 srv/uav 对调 → 相位槽/第二帧断言红。
 *   7. 资源表 extent/mip 规则（half 分辨率、完整 mip 链 8 级）或动作表顺序改 → 表断言红。
 *   8. `UpscaleTunables` 与常量块脱钩（改 sharpness 不影响 RCAS/常量）→ tunables 用例红。
 *   9. **非 LUT 绑定表反向锚**：`accumulate_sharpen` srv 错挂 `LANCZOS_LUT`（8 项）或任一
 *      pass 多绑 `lanczosLut` → 表契约用例红（默认排列 = fp32 非 LUT 参考表）。
 */
#include <doctest/doctest.h>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import kdxstd 带进来

export module test_upscale_params;

import kdxstd;
import runtime_config;  // 阶段 5：FsrTuning（五枚运行期旋钮的默认值单一来源）
import upscale_types;
import upscale_params;
import upscale_tables;
import upscale_trainable_params;  // 阶段 3B-1：参数缓冲映射/比较（生成契约）

namespace Knodax {
namespace {

uint32_t bits(float v) { return std::bit_cast<uint32_t>(v); }

/// spatial_static 场景的 HDR + DEBUG_CHECKING 上下文位（rawContextFlags = 257）。
constexpr uint32_t kProbeContextFlags = static_cast<uint32_t>(UpscaleContextFlag::highDynamicRange)
	| static_cast<uint32_t>(UpscaleContextFlag::debugChecking);

/// 与 fsr_oracle spatial_static 逐字段一致的 dispatch 标量输入。
UpscaleDispatchDesc spatialStaticDispatch() {
	UpscaleDispatchDesc d{};
	d.jitterOffset[0] = 0.25f;
	d.jitterOffset[1] = -0.25f;
	d.motionVectorScale[0] = 1.0f;
	d.motionVectorScale[1] = 1.0f;
	d.frameTimeDelta = 16.6f;
	d.preExposure = 1.0f;
	d.cameraNear = 0.1f;
	d.cameraFar = 1000.0f;
	d.cameraFovAngleVertical = 1.0f;
	d.viewSpaceToMetersFactor = 0.0f;
	d.renderSize = UpscaleExtent{320u, 180u};
	d.upscaleSize = UpscaleExtent{640u, 360u};
	d.flags = 0u;
	d.reset = true;
	return d;
}

UpscaleContext spatialStaticContext() {
	return upscaleCreateContext(UpscaleExtent{320u, 180u}, UpscaleExtent{640u, 360u});
}

}  // namespace

TEST_CASE("常量生产 golden：spatial_static 首帧（位模式对齐 vendor manifest）") {
	UpscaleContext ctx = spatialStaticContext();
	const UpscaleFrame f
		= upscaleBuildFrame(ctx, spatialStaticDispatch(), kProbeContextFlags);

	// dispatchBits（sharpness/enableSharpening 来自 tunables 参数组）
	CHECK(bits(f.tunables.sharpness) == 0x3e4ccccdu);  // 0.2
	CHECK(f.tunables.enableSharpening);
	CHECK(f.constants.renderSize[0] == 320);
	CHECK(f.constants.renderSize[1] == 180);
	CHECK(f.constants.upscaleSize[0] == 640);
	CHECK(f.constants.upscaleSize[1] == 360);

	// constantsBits（vendor dev0 manifest spatial_static/run1）
	CHECK(f.constants.previousFrameRenderSize[0] == 0);
	CHECK(f.constants.previousFrameRenderSize[1] == 0);
	CHECK(f.constants.previousFrameUpscaleSize[0] == 0);
	CHECK(f.constants.previousFrameUpscaleSize[1] == 0);
	CHECK(f.constants.maxRenderSize[0] == 320);
	CHECK(f.constants.maxRenderSize[1] == 180);
	CHECK(f.constants.maxUpscaleSize[0] == 640);
	CHECK(f.constants.maxUpscaleSize[1] == 360);
	CHECK(bits(f.constants.deviceToViewDepth[0]) == 0x3f800347u);
	CHECK(bits(f.constants.deviceToViewDepth[1]) == 0xbdccd20bu);
	CHECK(bits(f.constants.deviceToViewDepth[2]) == 0x3f78a0dcu);
	CHECK(bits(f.constants.deviceToViewDepth[3]) == 0x3f0bda7bu);
	CHECK(bits(f.constants.jitterOffset[0]) == 0x3e800000u);
	CHECK(bits(f.constants.jitterOffset[1]) == 0xbe800000u);
	CHECK(bits(f.constants.previousFrameJitterOffset[0]) == 0x00000000u);
	CHECK(bits(f.constants.previousFrameJitterOffset[1]) == 0x00000000u);
	CHECK(bits(f.constants.motionVectorScale[0]) == 0x3b4ccccdu);
	CHECK(bits(f.constants.motionVectorScale[1]) == 0x3bb60b61u);
	CHECK(bits(f.constants.downscaleFactor[0]) == 0x3f000000u);
	CHECK(bits(f.constants.downscaleFactor[1]) == 0x3f000000u);
	CHECK(bits(f.constants.motionVectorJitterCancellation[0]) == 0x00000000u);
	CHECK(bits(f.constants.motionVectorJitterCancellation[1]) == 0x00000000u);
	CHECK(bits(f.constants.tanHalfFOV) == 0x3f78a0dbu);
	CHECK(bits(f.constants.jitterPhaseCount) == 0x42000000u);  // 32.0f
	CHECK(bits(f.constants.deltaTime) == 0x3c87fcb9u);
	CHECK(bits(f.constants.deltaPreExposure) == 0x3f800000u);
	CHECK(bits(f.constants.viewSpaceToMetersFactor) == 0x3f800000u);  // 0 回落 1.0
	CHECK(bits(f.constants.frameIndex) == 0x00000000u);
	CHECK(bits(f.constants.velocityFactor) == 0x3f800000u);
	CHECK(bits(f.constants.reactivenessScale) == 0x3f800000u);
	CHECK(bits(f.constants.shadingChangeScale) == 0x3f800000u);
	CHECK(bits(f.constants.accumulationAddedPerFrame) == 0x3eaaaaabu);
	CHECK(bits(f.constants.minDisocclusionAccumulation) == 0xbeaaaaabu);

	// spdBits / rcasBits
	CHECK(f.spd.mips == 8u);
	CHECK(f.spd.numworkGroups == 15u);
	CHECK(f.spd.workGroupOffset[0] == 0u);
	CHECK(f.spd.workGroupOffset[1] == 0u);
	CHECK(f.spd.renderSize[0] == 320u);
	CHECK(f.spd.renderSize[1] == 180u);
	CHECK(f.rcas.rcasConfig[0] == 0x3ea8e5a2u);
	CHECK(f.rcas.rcasConfig[1] == 0x35473547u);
	CHECK(f.rcas.rcasConfig[2] == 0u);
	CHECK(f.rcas.rcasConfig[3] == 0u);

	// 8 个 pass 的 dispatch 三元组（manifest passes[i].dispatch）
	CHECK(f.dispatch[0].x == 40u);
	CHECK(f.dispatch[0].y == 23u);
	CHECK(f.dispatch[1].x == 5u);
	CHECK(f.dispatch[1].y == 3u);
	CHECK(f.dispatch[2].x == 5u);
	CHECK(f.dispatch[2].y == 3u);
	CHECK(f.dispatch[3].x == 20u);
	CHECK(f.dispatch[3].y == 12u);
	CHECK(f.dispatch[4].x == 40u);
	CHECK(f.dispatch[4].y == 23u);
	CHECK(f.dispatch[5].x == 40u);
	CHECK(f.dispatch[5].y == 23u);
	CHECK(f.dispatch[6].x == 80u);
	CHECK(f.dispatch[6].y == 45u);
	CHECK(f.dispatch[7].x == 40u);
	CHECK(f.dispatch[7].y == 23u);
	for (uint32_t i = 0; i < kUpscalePassCount; ++i)
		CHECK(f.dispatch[i].z == 1u);

	CHECK(f.resetAccumulation);
	CHECK_FALSE(f.isOddFrame);
	CHECK(f.resourceFrameIndex == 0u);
	// pingPong slots（manifest pingPong：even 帧 srv=*_1 / uav=*_2）
	CHECK(f.parity.accumulationSrv == 20);
	CHECK(f.parity.accumulationUav == 21);
	CHECK(f.parity.internalUpscaledSrv == 22);
	CHECK(f.parity.internalUpscaledUav == 23);
	CHECK(f.parity.lumaHistorySrv == 37);
	CHECK(f.parity.lumaHistoryUav == 38);
	CHECK(f.parity.currentLumaSrv == 40);
	CHECK(f.parity.currentLumaUav == 40);
	CHECK(f.parity.previousLumaSrv == 41);
	CHECK(f.parity.previousLumaUav == -1);
	CHECK(f.parity.intermediateFp16x1Srv == 49);
	CHECK(f.parity.intermediateFp16x1Uav == 49);
}

TEST_CASE("状态机第二帧：非 reset 时 previous* 前移、frameIndex+1、相位翻转") {
	UpscaleContext ctx = spatialStaticContext();
	(void)upscaleBuildFrame(ctx, spatialStaticDispatch(), kProbeContextFlags);
	UpscaleDispatchDesc d2 = spatialStaticDispatch();
	d2.reset = false;
	d2.jitterOffset[0] = -0.5f;
	d2.jitterOffset[1] = 0.5f;
	const UpscaleFrame f2 = upscaleBuildFrame(ctx, d2, kProbeContextFlags);

	CHECK_FALSE(f2.resetAccumulation);
	CHECK(f2.isOddFrame);
	CHECK(f2.resourceFrameIndex == 1u);
	CHECK(f2.constants.previousFrameRenderSize[0] == 320);
	CHECK(f2.constants.previousFrameRenderSize[1] == 180);
	CHECK(f2.constants.previousFrameUpscaleSize[0] == 640);
	CHECK(f2.constants.previousFrameUpscaleSize[1] == 360);
	CHECK(bits(f2.constants.previousFrameJitterOffset[0]) == 0x3e800000u);
	CHECK(bits(f2.constants.previousFrameJitterOffset[1]) == 0xbe800000u);
	CHECK(bits(f2.constants.frameIndex) == 0x3f800000u);  // 1.0f
	CHECK(bits(f2.constants.jitterPhaseCount) == 0x42000000u);  // 目标 32 不漂
	// odd 帧相位槽翻转
	CHECK(f2.parity.accumulationSrv == 21);
	CHECK(f2.parity.accumulationUav == 20);
	CHECK(f2.parity.internalUpscaledSrv == 23);
	CHECK(f2.parity.internalUpscaledUav == 22);
	CHECK(f2.parity.lumaHistorySrv == 38);
	CHECK(f2.parity.lumaHistoryUav == 37);
	CHECK(f2.parity.currentLumaSrv == 41);
	CHECK(f2.parity.previousLumaSrv == 40);
	// resourceFrameIndex 末自增（0 → 1 → 2）
	CHECK(ctx.resourceFrameIndex == 2u);
}

TEST_CASE("tunables 单一来源：改参数组即改常量块/RCAS/动作口径，默认与 vendor 基线逐位同") {
	UpscaleContext def = spatialStaticContext();
	CHECK(bits(def.tunables.sharpness) == 0x3e4ccccdu);
	CHECK(bits(def.constants.accumulationAddedPerFrame) == 0x3eaaaaabu);
	CHECK(bits(def.constants.minDisocclusionAccumulation) == 0xbeaaaaabu);

	UpscaleTunables t{};
	t.sharpness = 0.5f;
	t.accumulationAddedPerFrame = 0.25f;
	t.minDisocclusionAccumulation = -0.5f;
	t.velocityFactor = 2.0f;
	t.reactivenessScale = 0.5f;
	t.shadingChangeScale = 3.0f;
	t.enableSharpening = false;
	UpscaleContext ctx
		= upscaleCreateContext(UpscaleExtent{320u, 180u}, UpscaleExtent{640u, 360u}, t);
	const UpscaleFrame f = upscaleBuildFrame(ctx, spatialStaticDispatch(), kProbeContextFlags);
	CHECK(bits(f.tunables.sharpness) == bits(0.5f));
	CHECK(bits(f.constants.accumulationAddedPerFrame) == bits(0.25f));
	CHECK(bits(f.constants.minDisocclusionAccumulation) == bits(-0.5f));
	CHECK(bits(f.constants.velocityFactor) == bits(2.0f));
	CHECK(bits(f.constants.reactivenessScale) == bits(0.5f));
	CHECK(bits(f.constants.shadingChangeScale) == bits(3.0f));
	// RCAS config 随 sharpness 变（反向：不能是硬编码 0.2 的常量）
	const UpscaleRcasConstants baseline = upscaleRcasConfig(0.2f);
	CHECK(f.rcas.rcasConfig[0] != baseline.rcasConfig[0]);
	// enableSharpening=false 时 RCAS 不派发（组数 0）
	CHECK(f.dispatch[7].x == 0u);
	CHECK(f.dispatch[7].y == 0u);
}

TEST_CASE("阶段 5 fsr 旋钮：RuntimeConfig 默认 == UpscaleTunables 默认（单一来源）+ 转换落常量块") {
	// 变异红线：① FsrTuning 任一默认值改数 → 与 UpscaleTunables{} 的等值断言红（同一来源）；
	// ② upscaleTunablesFromFsrTuning 漏接某枚 → 显式五枚的常量块断言红；
	// ③ applyFsrTuningToUpscaleTunables 覆盖 sharpness + 五枚 → 保留断言红；enableSharpening 保留。
	const RuntimeConfig def{};
	const FsrTuning dt = def.fsrTuning;
	const UpscaleTunables defaults{};
	CHECK(bits(dt.velocityFactor) == 0x3f800000u);
	CHECK(bits(dt.sharpness) == bits(defaults.sharpness));
	CHECK(bits(dt.reactivenessScale) == 0x3f800000u);
	CHECK(bits(dt.shadingChangeScale) == 0x3f800000u);
	CHECK(bits(dt.accumulationAddedPerFrame) == 0x3eaaaaabu);
	CHECK(bits(dt.minDisocclusionAccumulation) == 0xbeaaaaabu);
	const UpscaleTunables fromDef = upscaleTunablesFromFsrTuning(dt);
	CHECK(bits(fromDef.sharpness) == bits(defaults.sharpness));
	CHECK(bits(fromDef.velocityFactor) == bits(defaults.velocityFactor));
	CHECK(bits(fromDef.reactivenessScale) == bits(defaults.reactivenessScale));
	CHECK(bits(fromDef.shadingChangeScale) == bits(defaults.shadingChangeScale));
	CHECK(bits(fromDef.accumulationAddedPerFrame) == bits(defaults.accumulationAddedPerFrame));
	CHECK(bits(fromDef.minDisocclusionAccumulation)
		== bits(defaults.minDisocclusionAccumulation));
	CHECK(fromDef.sharpness == defaults.sharpness);
	CHECK(fromDef.enableSharpening == defaults.enableSharpening);
	// 显式五枚 → 常量块（每帧 build 的常量快照）
	const FsrTuning t{.velocityFactor = 0.25f, .reactivenessScale = 2.0f,
		.shadingChangeScale = 3.0f, .accumulationAddedPerFrame = 0.5f,
		.minDisocclusionAccumulation = -0.75f};
	UpscaleTunables ut = upscaleTunablesFromFsrTuning(t);
	ut.sharpness = 0.4f;
	ut.enableSharpening = false;
	UpscaleContext ctx
		= upscaleCreateContext(UpscaleExtent{320u, 180u}, UpscaleExtent{640u, 360u}, ut);
	const UpscaleFrame f = upscaleBuildFrame(ctx, spatialStaticDispatch(), kProbeContextFlags);
	CHECK(bits(f.constants.velocityFactor) == bits(0.25f));
	CHECK(bits(f.constants.reactivenessScale) == bits(2.0f));
	CHECK(bits(f.constants.shadingChangeScale) == bits(3.0f));
	CHECK(bits(f.constants.accumulationAddedPerFrame) == bits(0.5f));
	CHECK(bits(f.constants.minDisocclusionAccumulation) == bits(-0.75f));
	CHECK(bits(f.tunables.velocityFactor) == bits(0.25f));
	CHECK(f.tunables.sharpness == 0.4f);
	// 热重载同步函数写 sharpness + 五枚、保留 enableSharpening（宿主硬门）
	UpscaleTunables onlyFive{};
	onlyFive.sharpness = 0.7f;
	onlyFive.enableSharpening = false;
	applyFsrTuningToUpscaleTunables(onlyFive, t);
	CHECK(bits(onlyFive.velocityFactor) == bits(0.25f));
	CHECK(bits(onlyFive.reactivenessScale) == bits(2.0f));
	CHECK(bits(onlyFive.shadingChangeScale) == bits(3.0f));
	CHECK(bits(onlyFive.accumulationAddedPerFrame) == bits(0.5f));
	CHECK(bits(onlyFive.minDisocclusionAccumulation) == bits(-0.75f));
	CHECK(onlyFive.sharpness == t.sharpness);
	CHECK(onlyFive.enableSharpening == false);
}

TEST_CASE("阶段 3B-1：参数缓冲映射（UpscaleTunables/fsr.tunables 活值 → GPU 消费值）与热重载") {
	// ① 默认打包：FromFrame 取 GPU 实际消费值（constants 5 枚 + rcas）与 FromTunables 逐位相同。
	UpscaleContext ctx = spatialStaticContext();
	const UpscaleFrame f = upscaleBuildFrame(ctx, spatialStaticDispatch(), kProbeContextFlags);
	const UpscaleTrainableParams fromFrame = upscaleTrainableParamsFromFrame(f);
	const UpscaleTrainableParams fromTunables = upscaleTrainableParamsFromTunables(f.tunables);
	CHECK(upscaleTrainableParamsEqual(fromFrame, fromTunables));
	CHECK(bits(fromFrame.velocityFactor) == bits(f.constants.velocityFactor));
	CHECK(bits(fromFrame.reactivenessScale) == bits(f.constants.reactivenessScale));
	CHECK(bits(fromFrame.shadingChangeScale) == bits(f.constants.shadingChangeScale));
	CHECK(bits(fromFrame.accumulationAddedPerFrame)
		== bits(f.constants.accumulationAddedPerFrame));
	CHECK(bits(fromFrame.minDisocclusionAccumulation)
		== bits(f.constants.minDisocclusionAccumulation));
	for (size_t i = 0; i < 4u; ++i)
		CHECK(fromFrame.rcasConfig[i] == f.rcas.rcasConfig[i]);
	// 默认值锚：5 旋钮 == UpscaleTunables/FsrTuning 默认，sharpness 0.2 → rcasConfig[0] 黄金位。
	CHECK(bits(fromFrame.velocityFactor) == 0x3f800000u);
	CHECK(bits(fromFrame.reactivenessScale) == 0x3f800000u);
	CHECK(bits(fromFrame.shadingChangeScale) == 0x3f800000u);
	CHECK(bits(fromFrame.accumulationAddedPerFrame) == 0x3eaaaaabu);
	CHECK(bits(fromFrame.minDisocclusionAccumulation) == 0xbeaaaaabu);
	CHECK(fromFrame.rcasConfig[0] == 0x3ea8e5a2u);

	// ② 反锚（错字段）：给每个字段互不相同的哨兵值，FromFrame 必须逐字段原样取自 frame
	// （字段串位 / 读成常量默认 / 漏读 rcasConfig 必红）。
	UpscaleFrame sentinel = f;
	sentinel.constants.velocityFactor = 0.125f;
	sentinel.constants.reactivenessScale = 2.5f;
	sentinel.constants.shadingChangeScale = 3.5f;
	sentinel.constants.accumulationAddedPerFrame = 0.625f;
	sentinel.constants.minDisocclusionAccumulation = -0.875f;
	for (size_t i = 0; i < 4u; ++i)
		sentinel.rcas.rcasConfig[i] = 0x10000000u + static_cast<uint32_t>(i);
	const UpscaleTrainableParams packed = upscaleTrainableParamsFromFrame(sentinel);
	CHECK(bits(packed.velocityFactor) == bits(0.125f));
	CHECK(bits(packed.reactivenessScale) == bits(2.5f));
	CHECK(bits(packed.shadingChangeScale) == bits(3.5f));
	CHECK(bits(packed.accumulationAddedPerFrame) == bits(0.625f));
	CHECK(bits(packed.minDisocclusionAccumulation) == bits(-0.875f));
	for (size_t i = 0; i < 4u; ++i)
		CHECK(packed.rcasConfig[i] == 0x10000000u + static_cast<uint32_t>(i));
	CHECK_FALSE(upscaleTrainableParamsEqual(packed, fromFrame));

	// ③ 热重载活值：FsrTuning 五枚写入 UpscaleTunables（sharpness 保留）→ 新帧 → 缓冲字段
	// 逐位跟随（与旧值不同 = 写者判脏为真）；RcasConfig 仍由 sharpness 主机 exp2 单源算。
	const FsrTuning live{.sharpness = 0.4f, .velocityFactor = 0.25f,
		.reactivenessScale = 2.0f, .shadingChangeScale = 3.0f,
		.accumulationAddedPerFrame = 0.5f, .minDisocclusionAccumulation = -0.75f};
	UpscaleTunables t{};
	t.sharpness = 0.1f;
	applyFsrTuningToUpscaleTunables(t, live);
	CHECK(t.sharpness == 0.4f);  // 3B-2b-1 起 sharpness 也走活值（默认不变）
	UpscaleContext hctx = upscaleCreateContext(UpscaleExtent{320u, 180u},
		UpscaleExtent{640u, 360u}, t);
	const UpscaleFrame hf = upscaleBuildFrame(hctx, spatialStaticDispatch(), kProbeContextFlags);
	const UpscaleTrainableParams reloaded = upscaleTrainableParamsFromFrame(hf);
	CHECK(bits(reloaded.velocityFactor) == bits(0.25f));
	CHECK(bits(reloaded.reactivenessScale) == bits(2.0f));
	CHECK(bits(reloaded.shadingChangeScale) == bits(3.0f));
	CHECK(bits(reloaded.accumulationAddedPerFrame) == bits(0.5f));
	CHECK(bits(reloaded.minDisocclusionAccumulation) == bits(-0.75f));
	const UpscaleRcasConstants rcas04 = upscaleRcasConfig(0.4f);
	for (size_t i = 0; i < 4u; ++i)
		CHECK(reloaded.rcasConfig[i] == rcas04.rcasConfig[i]);
	CHECK(reloaded.rcasConfig[0] != fromFrame.rcasConfig[0]);
	CHECK(upscaleTrainableParamsEqual(reloaded, upscaleTrainableParamsFromTunables(t)));
	CHECK_FALSE(upscaleTrainableParamsEqual(reloaded, fromFrame));
	// ④ 值未变（含热重载非法档被解析期拒绝后 live 保留旧值）→ 比较为真 = 写者零操作。
	CHECK(upscaleTrainableParamsEqual(reloaded, upscaleTrainableParamsFromTunables(t)));
}

TEST_CASE("SPD/RCAS/LUT 公式边界与属性") {
	// SPD：1920×1080 → 64 像素 tile 网格 ceil(1920/64)=30, ceil(1080/64)=17；mips=floor(log2(1920))=10
	const UpscaleSpdSetupResult spd = upscaleSpdSetup(UpscaleExtent{1920u, 1080u});
	CHECK(spd.dispatch.x == 30u);
	CHECK(spd.dispatch.y == 17u);
	CHECK(spd.constants.numworkGroups == 30u * 17u);
	CHECK(spd.constants.mips == 10u);
	// 小图退化：1×1 → 1 组、mips=0
	const UpscaleSpdSetupResult tiny = upscaleSpdSetup(UpscaleExtent{1u, 1u});
	CHECK(tiny.dispatch.x == 1u);
	CHECK(tiny.dispatch.y == 1u);
	CHECK(tiny.constants.mips == 0u);
	// RCAS：sharpness=0 时 remapped=2 → exp2(-2)=0.25 → rcasConfig[0] = 0x3e800000
	const UpscaleRcasConstants zero = upscaleRcasConfig(0.0f);
	CHECK(zero.rcasConfig[0] == 0x3e800000u);
	// LUT：128 项、i=0 为 32767、i=127（x=2，lanczos 零点）为 0、中心附近近 1
	const auto lut = upscaleLanczos2Lut();
	REQUIRE(lut.size() == 128u);
	CHECK(lut[0] == 32767);
	CHECK(lut[127] == 0);
	CHECK(std::abs(upscaleLanczos2(0.0f) - 1.0f) == 0.0f);
	CHECK(lut[64] != 0);  // x = 2*64/127 ≈ 1.008：过零点附近的小负值（非零）
	CHECK(std::abs(lut[64]) < 2000);
	// jitterPhaseCount：2× 档 = 32；1× 档 = 8
	CHECK(upscaleJitterPhaseCount(640u, 1280u) == 32);
	CHECK(upscaleJitterPhaseCount(320u, 320u) == 8);
}

TEST_CASE("静态表契约：23 资源 / 8 pass / 15 动作 + 相位别名解析") {
	const auto resources = upscaleResourceSpecs();
	const auto passes = upscalePassSpecs();
	const auto actions = upscaleActionSpecs();
	REQUIRE(resources.size() == 23u);
	REQUIRE(passes.size() == 8u);
	REQUIRE(actions.size() == 15u);

	// 资源表顺序 + 关键格式/extent/mip/aliasable
	const auto findRes = [&](UpscaleBinding b) -> const UpscaleResourceSpec* {
		for (const auto& r : resources)
			if (r.binding == b)
				return &r;
		return nullptr;
	};
	const auto* newLocks = findRes(UpscaleBinding::newLocks);
	REQUIRE(newLocks != nullptr);
	CHECK(newLocks->extentRule == UpscaleExtentRule::maxUpscale);
	CHECK(newLocks->aliasable);
	CHECK(newLocks->usageBits == 2u);
	const auto* spdMips = findRes(UpscaleBinding::spdMips);
	REQUIRE(spdMips != nullptr);
	const UpscaleExtent spdExt
		= upscaleResolveResourceExtent(*spdMips, UpscaleExtent{320u, 180u},
			UpscaleExtent{640u, 360u});
	CHECK(spdExt.width == 160u);
	CHECK(spdExt.height == 90u);
	CHECK(upscaleResolveResourceMipCount(*spdMips, spdExt) == 8u);
	const auto* lut = findRes(UpscaleBinding::lanczosLut);
	REQUIRE(lut != nullptr);
	CHECK(lut->formatTag == std::string_view{"r16_snorm"});
	CHECK(lut->fixedWidth == 128u);
	CHECK(lut->surfaceFormat == UpscaleSurfaceFormat::r16Snorm);
	// 内部 19 + 共享 4（前 19 非 shared，后 4 shared）
	for (size_t i = 0; i < resources.size(); ++i)
		CHECK(resources[i].shared == (i >= 19u));

	// pass 表：ordinal/passEnum/绑定序（对照 manifest）
	CHECK(passes[0].ordinal == 0u);
	CHECK(passes[0].passEnum == 0u);
	CHECK(passes[0].srv.size() == 3u);
	CHECK(passes[0].uav.size() == 5u);
	CHECK(passes[1].passEnum == 1u);
	CHECK(passes[1].uav.size() == 4u);
	CHECK(passes[2].passEnum == 2u);
	CHECK(passes[2].uav.size() == 7u);
	CHECK(passes[3].passEnum == 3u);
	CHECK(passes[4].passEnum == 4u);
	CHECK(passes[4].srv.size() == 9u);
	CHECK(passes[4].srv[5] == UpscaleBinding::accumulation);
	CHECK(passes[4].uav[2] == UpscaleBinding::accumulation);
	CHECK(passes[5].passEnum == 5u);
	CHECK(passes[6].passEnum == 7u);
	// 非 LUT 排列（fp32 非 LUT 参考表）：accumulate_sharpen srv 7 项、无 LANCZOS_LUT。
	// 反向锚：若这里错挂 LANCZOS_LUT（8 项 / slot 序含 16）下面断言与逐槽表红。
	REQUIRE(passes[6].srv.size() == 7u);
	{
		constexpr std::array<UpscaleBinding, 7> kExpectedAccSrv{
			UpscaleBinding::inputExposure, UpscaleBinding::dilatedReactiveMasks,
			UpscaleBinding::dilatedMotionVectors, UpscaleBinding::internalUpscaledColor,
			UpscaleBinding::farthestDepthMip1, UpscaleBinding::lumaInstability,
			UpscaleBinding::inputColor};
		for (size_t i = 0; i < kExpectedAccSrv.size(); ++i)
			CHECK(passes[6].srv[i] == kExpectedAccSrv[i]);
		CHECK(std::ranges::find(passes[6].srv, UpscaleBinding::lanczosLut)
			== passes[6].srv.end());
	}
	for (const auto& p : passes)
		CHECK(std::ranges::find(p.srv, UpscaleBinding::lanczosLut) == p.srv.end());
	CHECK(passes[7].passEnum == 8u);
	// 线程组尺寸 = shader 侧 [numthreads]（vendor *_pass.glsl 的 THREAD_GROUP_*）：
	// SPD 两个 pyramid 是 256×1×1、RCAS 是 64×1×1，其余 8×8×1（与 dispatch 组数不同轴：
	// dispatch 组数按 64 像素 tile / 16 像素 RCAS 网格另算，见 buildPassDispatches）。
	CHECK(passes[0].threadGroupX == 8u);
	CHECK(passes[0].threadGroupY == 8u);
	CHECK(passes[1].threadGroupX == 256u);
	CHECK(passes[1].threadGroupY == 1u);
	CHECK(passes[2].threadGroupX == 256u);
	CHECK(passes[2].threadGroupY == 1u);
	CHECK(passes[3].threadGroupX == 8u);
	CHECK(passes[3].threadGroupY == 8u);
	CHECK(passes[4].threadGroupX == 8u);
	CHECK(passes[4].threadGroupY == 8u);
	CHECK(passes[5].threadGroupX == 8u);
	CHECK(passes[5].threadGroupY == 8u);
	CHECK(passes[6].threadGroupX == 8u);
	CHECK(passes[6].threadGroupY == 8u);
	CHECK(passes[7].threadGroupX == 64u);
	CHECK(passes[7].threadGroupY == 1u);
	for (const auto& p : passes)
		CHECK(p.threadGroupZ == 1u);
	CHECK(passes[7].srv[1] == UpscaleBinding::rcasInput);
	CHECK(passes[7].uav[0] == UpscaleBinding::upscaledOutput);

	// 动作表：6 类 15 条与顺序
	CHECK(actions[0].actionClass == UpscaleActionClass::firstExecutionClear);
	CHECK(actions[0].target == UpscaleBinding::accumulation1);
	CHECK(actions[3].target == UpscaleBinding::luma2);
	CHECK(actions[4].actionClass == UpscaleActionClass::resetClear);
	CHECK(actions[4].target == UpscaleBinding::accumulation);
	CHECK(actions[6].target == UpscaleBinding::frameInfo);
	CHECK(bits(actions[6].clearValue[0]) == bits(-1.0f));
	CHECK(bits(actions[6].clearValue[1]) == bits(1.0f));
	CHECK(actions[7].actionClass == UpscaleActionClass::clearReconstructedDepth);
	CHECK(bits(upscaleReconstructedDepthClear(false)) == bits(1.0f));
	CHECK(bits(upscaleReconstructedDepthClear(true)) == bits(0.0f));
	CHECK(actions[8].actionClass == UpscaleActionClass::clearSpdAtomic);
	CHECK(actions[9].actionClass == UpscaleActionClass::discardAliasable);
	CHECK(actions[9].target == UpscaleBinding::intermediateFp16x1);
	CHECK(actions[10].target == UpscaleBinding::shadingChange);
	CHECK(actions[11].target == UpscaleBinding::newLocks);
	CHECK(actions[12].target == UpscaleBinding::farthestDepthMip1);
	CHECK(actions[13].target == UpscaleBinding::dilatedReactiveMasks);
	CHECK(actions[14].actionClass == UpscaleActionClass::clearSpdMips);
	CHECK(actions[14].target == UpscaleBinding::spdMips);

	// 别名相位解析（even/odd）
	UpscaleParitySlots even{};
	even.accumulationSrv = 20;
	even.accumulationUav = 21;
	even.internalUpscaledSrv = 22;
	even.internalUpscaledUav = 23;
	even.lumaHistorySrv = 37;
	even.lumaHistoryUav = 38;
	even.currentLumaSrv = 40;
	even.currentLumaUav = 40;
	even.previousLumaSrv = 41;
	CHECK(upscaleResolveBindingId(UpscaleBinding::accumulation, true, even) == 20);
	CHECK(upscaleResolveBindingId(UpscaleBinding::accumulation, false, even) == 21);
	CHECK(upscaleResolveBindingId(UpscaleBinding::internalUpscaledColor, true, even) == 22);
	CHECK(upscaleResolveBindingId(UpscaleBinding::internalUpscaledColor, false, even) == 23);
	CHECK(upscaleResolveBindingId(UpscaleBinding::rcasInput, true, even) == 23);
	CHECK(upscaleResolveBindingId(UpscaleBinding::lumaHistory, false, even) == 38);
	CHECK(upscaleResolveBindingId(UpscaleBinding::currentLuma, true, even) == 40);
	CHECK(upscaleResolveBindingId(UpscaleBinding::previousLuma, true, even) == 41);
	CHECK(upscaleResolveBindingId(UpscaleBinding::previousLuma, false, even) == -1);
	CHECK(upscaleResolveBindingId(UpscaleBinding::farthestDepth, true, even) == 49);
	CHECK(upscaleResolveBindingId(UpscaleBinding::lumaInstability, false, even) == 49);
	CHECK(upscaleResolveBindingId(UpscaleBinding::spdMipsLevel3, false, even) == 27);
	CHECK(upscaleResolveBindingId(UpscaleBinding::inputColor, true, even) == 2);
}

TEST_CASE("jitter cancellation / depth inverted / infinite 分支：与常量块各字段联动") {
	const uint32_t cancelFlags = kProbeContextFlags
		| static_cast<uint32_t>(UpscaleContextFlag::motionVectorJitterCancellation);
	UpscaleContext ctx = spatialStaticContext();
	UpscaleDispatchDesc d1 = spatialStaticDispatch();
	d1.jitterOffset[0] = 0.25f;
	d1.jitterOffset[1] = -0.25f;
	(void)upscaleBuildFrame(ctx, d1, cancelFlags);
	// 第一帧 flag 开：previousJitterOffset 初始 0 → cancellation = (0 - jitter)/renderSize
	// 第二帧 (0.5,-0.5)：上一帧 jitter = (0.25,-0.25) → (prev - cur) = (-0.25, +0.25)
	UpscaleDispatchDesc d = spatialStaticDispatch();
	d.reset = false;
	d.jitterOffset[0] = 0.5f;
	d.jitterOffset[1] = -0.5f;
	const UpscaleFrame f = upscaleBuildFrame(ctx, d, cancelFlags);
	CHECK(bits(f.constants.motionVectorJitterCancellation[0])
		== bits((-0.25f) / 320.0f));
	CHECK(bits(f.constants.motionVectorJitterCancellation[1])
		== bits((0.25f) / 180.0f));
	// depth inverted：fMin/fMax 交换后 fQ = fMax/(fMin-fMax)；c=fQ, e=fQ*fMin
	UpscaleContext inv = spatialStaticContext();
	const uint32_t invFlags = kProbeContextFlags
		| static_cast<uint32_t>(UpscaleContextFlag::depthInverted);
	const UpscaleFrame fi = upscaleBuildFrame(inv, spatialStaticDispatch(), invFlags);
	const float fMin = 1000.0f;
	const float fMax = 0.1f;
	const float fQ = fMax / (fMin - fMax);
	CHECK(bits(fi.constants.deviceToViewDepth[0]) == bits(-1.0f * fQ));
	CHECK(bits(fi.constants.deviceToViewDepth[1]) == bits(fQ * fMin));
	// depth infinite（非 inverted）：c = -1-eps, e = -fMin-eps
	const float eps = std::numeric_limits<float>::epsilon();
	UpscaleContext inf = spatialStaticContext();
	const uint32_t infFlags = kProbeContextFlags
		| static_cast<uint32_t>(UpscaleContextFlag::depthInfinite);
	const UpscaleFrame finf = upscaleBuildFrame(inf, spatialStaticDispatch(), infFlags);
	CHECK(bits(finf.constants.deviceToViewDepth[0])
		== bits((-1.0f) * (-1.0f - eps)));
	CHECK(bits(finf.constants.deviceToViewDepth[1])
		== bits(-0.1f - eps));
	// inverted + infinite：c = 0+eps → d*c = -eps；e = fMax = 0.1f（交换后）
	UpscaleContext invInf = spatialStaticContext();
	const uint32_t invInfFlags = kProbeContextFlags
		| static_cast<uint32_t>(UpscaleContextFlag::depthInverted)
		| static_cast<uint32_t>(UpscaleContextFlag::depthInfinite);
	const UpscaleFrame finvInf = upscaleBuildFrame(invInf, spatialStaticDispatch(), invInfFlags);
	CHECK(bits(finvInf.constants.deviceToViewDepth[0])
		== bits((-1.0f) * (0.0f + eps)));
	CHECK(bits(finvInf.constants.deviceToViewDepth[1]) == bits(0.1f));
}

TEST_CASE("阶段 3B-2b-1：参数梯度契约（GPU 消费值 vs 语义参数）+ 读出镜像/比较单源") {
	// ① 布局：生成契约 sizeof = 36B；与参数缓冲逐字段对齐（不手抄 offset）。
	CHECK(upscaleTrainableParamGradsBytes() == 36u);
	CHECK(sizeof(UpscaleTrainableParamGrads) == sizeof(UpscaleTrainableParams));
	UpscaleTrainableParamGrads g{};
	g.velocityFactor = 0.125f;
	g.reactivenessScale = -0.25f;
	g.shadingChangeScale = 0.5f;
	g.accumulationAddedPerFrame = -0.75f;
	g.minDisocclusionAccumulation = 1.25f;
	g.rcasConfigGrad[0] = 0.375f;
	g.rcasConfigGrad[1] = 0.0f;
	g.rcasConfigGrad[2] = -0.5f;
	g.rcasConfigGrad[3] = 2.0f;
	// ② 读出辅助：3×1 镜像 12 float 往返逐位一致（字段顺序/占位 0 同源）。
	const auto readout = upscaleTrainableParamGradsToReadout(g);
	CHECK(readout[0] == g.velocityFactor);
	CHECK(readout[1] == g.reactivenessScale);
	CHECK(readout[2] == g.shadingChangeScale);
	CHECK(readout[3] == g.accumulationAddedPerFrame);
	CHECK(readout[4] == g.minDisocclusionAccumulation);
	CHECK(readout[5] == g.rcasConfigGrad[0]);
	CHECK(readout[6] == g.rcasConfigGrad[1]);
	CHECK(readout[7] == g.rcasConfigGrad[2]);
	CHECK(readout[8] == g.rcasConfigGrad[3]);
	CHECK(readout[9] == 0.0f);
	CHECK(readout[10] == 0.0f);
	CHECK(readout[11] == 0.0f);
	const auto round = upscaleTrainableParamGradsFromReadout(readout);
	CHECK(upscaleTrainableParamGradsEqual(round, g));
	CHECK(round.rcasConfigGrad[0] == g.rcasConfigGrad[0]);
	CHECK(round.rcasConfigGrad[1] == g.rcasConfigGrad[1]);
	CHECK(round.rcasConfigGrad[2] == g.rcasConfigGrad[2]);
	CHECK(round.rcasConfigGrad[3] == g.rcasConfigGrad[3]);
	// ③a 逐位比较覆盖全部 9 字段（含 rcasConfigGrad[3]）：逐项变异都必须判不等。
	{
		auto mut = g;
		mut.velocityFactor += 1.0f;
		CHECK_FALSE(upscaleTrainableParamGradsEqual(mut, g));
		mut = g;
		mut.reactivenessScale += 1.0f;
		CHECK_FALSE(upscaleTrainableParamGradsEqual(mut, g));
		mut = g;
		mut.shadingChangeScale += 1.0f;
		CHECK_FALSE(upscaleTrainableParamGradsEqual(mut, g));
		mut = g;
		mut.accumulationAddedPerFrame += 1.0f;
		CHECK_FALSE(upscaleTrainableParamGradsEqual(mut, g));
		mut = g;
		mut.minDisocclusionAccumulation += 1.0f;
		CHECK_FALSE(upscaleTrainableParamGradsEqual(mut, g));
		for (size_t i = 0; i < 4u; ++i) {
			mut = g;
			mut.rcasConfigGrad[i] += 1.0f;
			CHECK_FALSE(upscaleTrainableParamGradsEqual(mut, g));
		}
	}
	// ③b 逐位比较：-0/+0 不等（位模式变了就判脏）。
	UpscaleTrainableParamGrads gz = g;
	gz.velocityFactor = 0.0f;
	UpscaleTrainableParamGrads gnz = g;
	gnz.velocityFactor = -0.0f;
	CHECK_FALSE(upscaleTrainableParamGradsEqual(gz, gnz));
	// ④ GPU 消费值梯度 → 语义参数梯度：sharpness 链式法则 2*ln2*s（s = rcasConfig[0] 真实消费位）。
	UpscaleTunables t{};
	t.sharpness = 0.2f;
	const UpscaleTrainableParams params = upscaleTrainableParamsFromTunables(t);
	const float sConsumed = std::bit_cast<float>(params.rcasConfig[0]);
	CHECK(sConsumed == std::exp2(2.0f * 0.2f - 2.0f));
	const float factor = upscaleSharpnessChainFactor(params);
	CHECK(factor == (2.0f * std::log(2.0f)) * sConsumed);
	g.rcasConfigGrad[0] = -0.1338f;
	const UpscaleTrainableParamSemanticGrads sem
		= upscaleTrainableParamSemanticGrads(g, params);
	CHECK(sem.velocityFactor == g.velocityFactor);
	CHECK(sem.reactivenessScale == g.reactivenessScale);
	CHECK(sem.shadingChangeScale == g.shadingChangeScale);
	CHECK(sem.accumulationAddedPerFrame == g.accumulationAddedPerFrame);
	CHECK(sem.minDisocclusionAccumulation == g.minDisocclusionAccumulation);
	CHECK(sem.sharpness == g.rcasConfigGrad[0] * factor);
	// 反向锚：链式因子随 sharpness 变（不是常数）；s=rcasConfig[0] 位随 sharpness 变。
	t.sharpness = 0.5f;
	const UpscaleTrainableParams p2 = upscaleTrainableParamsFromTunables(t);
	CHECK(upscaleSharpnessChainFactor(p2) != factor);
	CHECK(p2.rcasConfig[0] != params.rcasConfig[0]);
}

}  // namespace Knodax
