module;
/**
 * test_point_shadow_policy —— I2 Phase 1b：点光阴影策略块的**布局契约 + 配置→线上编码**。
 *
 * ## 钉什么
 * (a) **布局**：`PointShadowPolicyBlock`（schema 反射生成）192B = 12×vec4，字段偏移
 *     0/16/32/48/64（overrides[8] 在 64）；区基址 1396992 = 透射参数区尾 1396752 按 256
 *     对齐，且 buffer 总字节数 = 本区尾（scene_data 的派生链）。
 * (b) **旧档全零**：`off`/`rt` 传一份"很吵"的策略（非默认后端/阈值/覆盖）仍得全零块
 *     （flags.x = policyActive = 0）——这是"旧档不读 = 构造性逐位不变"的机器判据，不是
 *     "读了恰好等于默认"。
 * (c) **编码逐位**：rt_ssp 档的后端码 / nearDistance / SSP / EVSSM 预算 / overrideCount /
 *     覆盖项逐字段；evssm/hybrid 的 policyMode 码各 2/3。
 * (d) **防御性容量夹取**：直接塞 9 条覆盖（绕过解析器）→ 只编码前 8 条、flags.y = 8
 *     （解析器的 fail-fast 在 test_scene_config；这里是写路径不许越界）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   ① scene.slang 字段序/类型改而 schema 没跟 → `just reflect` 的反射对账 / 本文件
 *      offsetof static_assert 红；
 *   ② pointShadowPolicyBlockOf 把 backend_near/far 写反 → (c) 的 selection 红；
 *   ③ off/rt 分支删掉（旧档也编码策略）→ (b) 红；
 *   ④ schema 常量值与 shader 锚点漂 → 反射对账面 3（rules_reflection）红，不在本进程；
 *   ⑤ 区基址搬家/容量漂 → (a) 的 1396992/192 与 scene_data 派生断言一起红；
 *   ⑥ 覆盖循环用 `policy.overrides.size()` 不夹容量 → (d) 越界写（UB/崩溃）。
 */
#include <doctest/doctest.h>
#include <cstddef>  // offsetof
#include <fstream>
#include <glm/glm.hpp>

export module test_point_shadow_policy;

import kdxstd;
import frame_draw_list;  // pointShadowPolicyBlockOf / emptyPointShadowPolicyBlock / SceneFrameData
import shadow_config;    // PointShadowMode / PointShadowPolicy / PointShadowBackend / ...
import scene_data;       // kSceneDataPointShadowPolicy* / kSceneDataBytes / alignUp
import scene_forward_types_generated;  // PointShadowPolicyBlock（契约生成物）

namespace Knodax {
namespace {

/** 非退化策略：每个字段都偏离默认，任何"串位/漏写"都改变可观察值。 */
PointShadowPolicy loudPolicy() {
	PointShadowPolicy p;
	p.nearBackend = PointShadowBackend::evssm;
	p.farBackend = PointShadowBackend::rtSsp;
	p.layerMetric = PointShadowLayerMetric::viewDepth;
	p.nearDistance = 6.5;
	p.nearSsp = 24;
	p.evssmMaxLights = 8;
	p.evssmFaceResolution = 128;
	p.evssmExponent = 4.5;
	p.evssmSearchRadius = 12.0;
	p.evssmMaxPenumbra = 20.0;
	p.overrides = {{1u, PointShadowBackend::evssm, 32u, 3.0},
		{2u, PointShadowBackend::rtSsp, 0u, -1.0}};
	return p;
}

// (a) 布局：字段偏移与 schema stride 逐位（生成物自带 sizeof，这里补手抄镜像）。
static_assert(offsetof(PointShadowPolicyBlock, selection) == 0);
static_assert(offsetof(PointShadowPolicyBlock, rt) == 16);
static_assert(offsetof(PointShadowPolicyBlock, evssm) == 32);
static_assert(offsetof(PointShadowPolicyBlock, flags) == 48);
static_assert(offsetof(PointShadowPolicyBlock, overrides) == 64);
static_assert(sizeof(PointShadowPolicyBlock) == 12u * sizeof(glm::vec4));

}  // namespace

TEST_CASE("点光阴影策略区：契约 192B / 尾区基址 / buffer 尾派生") {
	CHECK(kSceneDataPointShadowPolicyOffset == 1396992u);
	CHECK(kSceneDataPointShadowPolicyBytes == 192u);
	CHECK(kSceneDataPointShadowPolicyBytes == sizeof(PointShadowPolicyBlock));
	CHECK(kSceneDataPointShadowPolicyOffset
		== alignUp(kSceneDataTransmissionOffset + kSceneDataTransmissionBytes, kSceneRegionAlign));
	CHECK(kSceneDataBytes == kSceneDataPointShadowFaceOffset + kSceneDataPointShadowFaceBytes);
}

TEST_CASE("pointShadowPolicyBlockOf：off/rt 全零（旧档构造性不读策略）") {
	// 变异③：旧档若也编码策略，这里第一项就红。
	for (const PointShadowMode mode : {PointShadowMode::off, PointShadowMode::rt}) {
		INFO("mode = ", static_cast<int>(mode));
		const PointShadowPolicyBlock b = pointShadowPolicyBlockOf(mode, loudPolicy());
		CHECK(b.selection == glm::vec4(0.0f));
		CHECK(b.rt == glm::vec4(0.0f));
		CHECK(b.evssm == glm::vec4(0.0f));
		CHECK(b.flags == glm::vec4(0.0f));  // flags.x = policyActive = 0
		for (const glm::vec4& o : b.overrides)
			CHECK(o == glm::vec4(0.0f));
	}
}

TEST_CASE("pointShadowPolicyBlockOf：rt_ssp 逐字段编码（后端/阈值/SSP/预算/覆盖）") {
	const PointShadowPolicyBlock b = pointShadowPolicyBlockOf(
		PointShadowMode::rtSsp, loudPolicy());
	// 变异②：near/far 写反 → 第一项红。
	CHECK(b.selection == glm::vec4(2.0f, 1.0f, 0.0f, 6.5f));  // evssm=2 / rt_ssp=1 / view_depth=0 / 6.5m
	CHECK(b.rt == glm::vec4(24.0f, 8.0f, 128.0f, 4.5f));
	CHECK(b.evssm == glm::vec4(12.0f, 20.0f, 1.0f, 0.0f));  // z = policyMode rt_ssp = 1
	CHECK(b.flags == glm::vec4(1.0f, 2.0f, 0.0f, 0.0f));
	CHECK(b.overrides[0] == glm::vec4(1.0f, 2.0f, 32.0f, 3.0f));
	CHECK(b.overrides[1] == glm::vec4(2.0f, 1.0f, 0.0f, -1.0f));
	CHECK(b.overrides[2] == glm::vec4(0.0f));  // 未用槽恒零（不留脏字节）
}

TEST_CASE("pointShadowPolicyBlockOf：档位 → policyMode 码（legacy/rt_ssp/evssm/hybrid）") {
	CHECK(pointShadowPolicyBlockOf(PointShadowMode::off, PointShadowPolicy{}).evssm.z == 0.0f);
	CHECK(pointShadowPolicyBlockOf(PointShadowMode::rt, PointShadowPolicy{}).evssm.z == 0.0f);
	CHECK(pointShadowPolicyBlockOf(PointShadowMode::rtSsp, PointShadowPolicy{}).evssm.z == 1.0f);
	CHECK(pointShadowPolicyBlockOf(PointShadowMode::evssm, PointShadowPolicy{}).evssm.z == 2.0f);
	CHECK(pointShadowPolicyBlockOf(PointShadowMode::hybrid, PointShadowPolicy{}).evssm.z == 3.0f);
	// 三档新形态 active = 1；旧两档 0（上面那条用例已逐字段验）。
	for (const PointShadowMode mode :
		{PointShadowMode::rtSsp, PointShadowMode::evssm, PointShadowMode::hybrid})
		CHECK(pointShadowPolicyBlockOf(mode, PointShadowPolicy{}).flags.x == 1.0f);
}

TEST_CASE("pointShadowPolicyBlockOf：默认策略的交付值（hybrid preset 的线上形态）") {
	const PointShadowPolicyBlock b = pointShadowPolicyBlockOf(
		PointShadowMode::hybrid, PointShadowPolicy{});
	CHECK(b.selection == glm::vec4(1.0f, 2.0f, 0.0f, 18.0f));  // 近 rt_ssp / 远 evssm / 18m
	CHECK(b.rt == glm::vec4(16.0f, 4.0f, 256.0f, 5.5f));
	CHECK(b.evssm == glm::vec4(16.0f, 32.0f, 3.0f, 0.0f));
	CHECK(b.flags == glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));  // overrideCount = 0
}

TEST_CASE("point_shadow_policy：rt_ssp / evssm 档强制全灯走本档后端（不被 hybrid 的 near/far 字段劫持）") {
	// 变异红线：删掉 mode 分派、回到无条件读 selection.x/y → 本用例红（rt_ssp/evssm 两档会
	// 悄悄变成 hybrid 默认的 near rt_ssp / far evssm，模式选择名不副实）。
	std::ifstream in(std::string{KDX_SHADER_SRC_DIR} + "/point_shadow_policy.slang");
	REQUIRE(in.is_open());
	const std::string src{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
	CHECK(src.find("const uint mode = pointShadowPolicyUint(p.evssm.z);") != std::string::npos);
	CHECK(src.find("if (mode == kPointShadowPolicyModeRtSsp)") != std::string::npos);
	CHECK(src.find("else if (mode == kPointShadowPolicyModeEvssm)") != std::string::npos);
	CHECK(src.find("else if (mode == kPointShadowPolicyModeHybrid)") != std::string::npos);
	CHECK(src.find("nearBackend = kPointShadowBackendRtSsp;") != std::string::npos);
	CHECK(src.find("nearBackend = kPointShadowBackendEvssm;") != std::string::npos);
	CHECK(src.find("nearBackend = pointShadowBackendOrOff(pointShadowPolicyUint(p.selection.x));")
		!= std::string::npos);
	// 反向：未知档位/未知度量必须显式回落 off（不静默挑一个后端）。
	CHECK(src.find("return kPointShadowBackendOff;  // 未知档位") != std::string::npos);
	CHECK(src.find("return kPointShadowBackendOff;  // 未知度量") != std::string::npos);
}

TEST_CASE("pointShadowPolicyBlockOf：覆盖数防御性夹到数组长度（写路径不越界）") {
	// 变异⑥：容量夹取删掉 → 第 9 条写 overrides[8] 越界。
	PointShadowPolicy p;
	for (uint32_t i = 0; i < 9; ++i)
		p.overrides.push_back({i, PointShadowBackend::evssm, i + 1u, static_cast<double>(i)});
	const PointShadowPolicyBlock b = pointShadowPolicyBlockOf(PointShadowMode::rtSsp, p);
	CHECK(b.flags.y == 8.0f);
	CHECK(b.overrides[7] == glm::vec4(7.0f, 2.0f, 8.0f, 7.0f));
}

}  // namespace Knodax
