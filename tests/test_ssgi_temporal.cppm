module;
#include <doctest/doctest.h>
#include <initializer_list>
#include <string>
#include <string_view>

/**
 * test_ssgi_temporal —— SSGI 阶段 3 批 3B：`VelocityConsumer::Ssgi` 接线（V16）+
 * SSGI 时域重投影/累积/variance clamp 与空间 à-trous 联合双边滤波纯数学层。
 *
 * ## 被测面
 *   ① `loadRuntimeConfig` 派生 `velocityField`：`aa="off"` + `gi_producer="ssgi"` → true 且
 *      消费者位集含 `VelocityConsumer::Ssgi`；`aa="off"` + `gi_producer="baked"` → false；
 *   ② `ssgiTemporalPhase` / `ssgiTemporalAzimuthOffset` 确定性、16 帧周期、`[0, 2π)` 覆盖；
 *   ③ `ssgiTemporalTapWeight`：一致=1、法线突变<0.85=0、深度跳变>10%=0、单调递减；
 *   ④ `ssgiClampHistory`：盒内不变、超界夹取、非负下界保护；
 *   ⑤ `ssgiTemporalAccumulate`：重置（historyAccepted=false）与 16 帧稳定均值/封顶；
 *   ⑥ `ssgiSpatialEdgeWeight`：同面同深=1、垂直法线=0、跨深度边界指数衰减。
 *
 * ## 期望值出处（独立于被测实现）
 *   - 权重公式 = 任务契约给出的闭式（法线线性归一化 × 深度线性归一化；空间边权重
 *     pow(dot,16) × exp(-Δz / max(0.05·z, 0.02))）；
 *   - 16 帧交替 0/1 的累积期望 = 算术平均 0.5（alpha = 1/n 的 running mean 性质）；
 *   - 配置解析 = configs/runtime.lua 的键语义。
 *
 * ## 🔴 变异红线声明（哪个变异让我红）
 *   1. `deriveVelocityField` 第三参退回常量 `false` → `aa=off + gi_producer=ssgi` 的
 *      `velocityField` 断言红；把它写成 `giProducer == "auto"` → 上面那条红。
 *   2. `ssgiTemporalPhase` 去掉取模 / 用帧号直接当相位 → 周期性断言红；
 *      `ssgiTemporalAzimuthOffset` 把 frac 写错（不包回 [0,1)）→ 范围断言红；去掉黄金角
 *      系数（改成相位线性 * 常数）→ 16 相位两两不同/覆盖断言红。
 *   3. `ssgiTemporalTapWeight` 漏法线下限/深度容差守卫 → 对应 0 权重断言红；去掉归一化
 *      或 depthTerm → 精确值 0.5/单调断言红。
 *   4. `ssgiClampHistory` 漏 `max(..., 0)` 下界 → 非负下界保护断言红；只夹上界不夹下界 →
 *      下界夹取断言红。
 *   5. `ssgiTemporalAccumulate` 不许重置（historyAccepted=false 仍混历史）→ 重置断言红；
 *      len 不封顶或 alpha 不取 1/newLen → 16 帧均值/封顶/alpha 断言红。
 *   6. `ssgiSpatialEdgeWeight` 漏 depth<=0 守卫 / 法线项漏 pow(16) / 深度项漏 exp 或
 *      漏 max(..., kSsgiSpatialDepthAbsMin) → 对应闭式近似值断言红。
 *   7. 双源锚：改 ssgi_temporal / ssgi_spatial 的签名或关键表达式 / 改 ssgi_math.cppm 镜像
 *      → 双源锚用例红；math_ops.json 的 7 条 SSGI 双源 op 丢 nonDiff/adjointEntry 空/
 *      mirror 字段/反射签名或误登 CPU-only / shader-only 残留 → 生成物结构断言红
 *      （不替代 checker 的文本对账）。
 */
export module test_ssgi_temporal;

import kdxstd;
import kdxxjson;
import file_io;
import kdxglm;
import ssgi_math;
import runtime_config;

namespace Knodax {
namespace {

/** 临时 lua 配置（构造写盘、析构删除；tag 全局唯一）。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path()
		/ ("kdx_ssgi_temporal_" + std::string(tag) + ".lua")) {
		(void)Knodax::file_io::writeText(path_, std::string("--!role config engine\n") + std::string(body));
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

constexpr float kTwoPi = 6.28318530718f;

}  // namespace

TEST_CASE("ssgi_temporal: aa=off + gi_producer=ssgi 拉起 velocity（V16）；baked 不拉起") {
	// 正半：aa=off（不是 fsr）+ gi_producer=ssgi（不是 denoise_shape）→ velocity 必须开。
	{
		TempLua f("ssgi_off",
			"return { aa = \"off\", gi_producer = \"ssgi\", rtgi = { denoise_shape = false } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->giProducer == "ssgi");
		CHECK_FALSE(r->aaWantsFsr());
		CHECK_FALSE(r->rtgiDenoiseShape);
		CHECK(r->velocityField);
		// 消费者位集必须含 Ssgi（由同一组派生布尔计算，确认是这一位而不是别的在承重）。
		const VelocityConsumers consumers = velocityConsumers(
			r->aaWantsFsr(), r->rtgiDenoiseShape, r->giProducer == "ssgi");
		CHECK((consumers & velocityConsumerBit(VelocityConsumer::Ssgi)) != 0u);
		CHECK(consumers == velocityConsumerBit(VelocityConsumer::Ssgi));
	}
	// 反半：aa=off + gi_producer=baked（且无 rtgi.denoise_shape）→ velocity 必须关。
	{
		TempLua f("baked_off",
			"return { aa = \"off\", gi_producer = \"baked\", rtgi = { denoise_shape = false } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->giProducer == "baked");
		CHECK_FALSE(r->aaWantsFsr());
		CHECK_FALSE(r->rtgiDenoiseShape);
		CHECK_FALSE(r->velocityField);
	}
	// 缺省 auto + rtgi.realtime=false → baked → 同样不拉起 velocity。
	{
		TempLua f("auto_off",
			"return { aa = \"off\", rtgi = { denoise_shape = false } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->giProducer == "auto");
		CHECK_FALSE(r->velocityField);
	}
}

TEST_CASE("ssgi_temporal: 相位 16 周期、确定性、方位角 [0,2π) 且 16 相位覆盖充分") {
	// 相位 = frameIndex % 16。
	for (uint32_t frame = 0u; frame < 34u; ++frame) {
		INFO("frame=" << frame);
		CHECK(ssgiTemporalPhase(frame) == frame % kSsgiTemporalPhaseCount);
	}
	CHECK(kSsgiTemporalPhaseCount == 16u);

	// 确定性：同帧两次调用逐位相同；周期 16 帧后重复。
	for (uint32_t frame = 0u; frame < 40u; ++frame) {
		const float a = ssgiTemporalAzimuthOffset(frame);
		const float b = ssgiTemporalAzimuthOffset(frame);
		CHECK(a == b);
		CHECK(a == ssgiTemporalAzimuthOffset(frame + kSsgiTemporalPhaseCount));
	}

	// 范围 [0, 2π)；相位 0 恰为 0。
	CHECK(ssgiTemporalAzimuthOffset(0u) == 0.0f);
	for (uint32_t frame = 0u; frame < 200u; ++frame) {
		const float az = ssgiTemporalAzimuthOffset(frame);
		INFO("frame=" << frame << " az=" << az);
		CHECK(az >= 0.0f);
		CHECK(az < kTwoPi);
	}

	// 16 个相位两两不同且覆盖跨度 > π（黄金角低差异分布的正面特征）。
	float minAz = kTwoPi;
	float maxAz = 0.0f;
	for (uint32_t p = 0u; p < kSsgiTemporalPhaseCount; ++p) {
		const float az = ssgiTemporalAzimuthOffset(p);
		minAz = az < minAz ? az : minAz;
		maxAz = az > maxAz ? az : maxAz;
		for (uint32_t q = p + 1u; q < kSsgiTemporalPhaseCount; ++q) {
			CHECK(std::abs(az - ssgiTemporalAzimuthOffset(q)) > 1e-4f);
		}
	}
	CHECK(maxAz - minAz > 3.14159265f);
}

TEST_CASE("ssgi_temporal: ssgiTemporalTapWeight 一致性/拒收边界/单调递减") {
	const glm::vec3 n{0.0f, 0.0f, 1.0f};

	// 完全一致 → 1.0。
	CHECK(ssgiTemporalTapWeight(n, 10.0f, n, 10.0f) == doctest::Approx(1.0f));

	// 非正深度 → 0。
	CHECK(ssgiTemporalTapWeight(n, 0.0f, n, 10.0f) == 0.0f);
	CHECK(ssgiTemporalTapWeight(n, -1.0f, n, 10.0f) == 0.0f);
	CHECK(ssgiTemporalTapWeight(n, 10.0f, n, 0.0f) == 0.0f);
	CHECK(ssgiTemporalTapWeight(n, 10.0f, n, -1.0f) == 0.0f);

	// 法线突变（dot < 0.85）→ 0。
	const glm::vec3 n60 = glm::normalize(glm::vec3{std::sin(1.04719755f), 0.0f,
		std::cos(1.04719755f)});  // dot = 0.5
	CHECK(ssgiTemporalTapWeight(n, 10.0f, n60, 10.0f) == 0.0f);

	// 深度跳变 > 10% → 0；恰在边界（rel = 0.1）深度项 = 0。
	CHECK(ssgiTemporalTapWeight(n, 10.0f, n, 11.2f) == 0.0f);
	CHECK(ssgiTemporalTapWeight(n, 10.0f, n, 8.5f) == 0.0f);
	CHECK(ssgiTemporalTapWeight(n, 10.0f, n, 11.0f) == doctest::Approx(0.0f));

	// 精确闭式：dot = 1、rel = 0.05 ⟹ depthTerm = 1 − 0.05/0.10 = 0.5。
	CHECK(ssgiTemporalTapWeight(n, 10.0f, n, 10.5f) == doctest::Approx(0.5f));

	// 单调递减（深度项）：rel = 0, 0.02, 0.05, 0.08 → 权重 1, .8, .5, .2。
	float prev = ssgiTemporalTapWeight(n, 10.0f, n, 10.0f);
	for (float histDepth : {10.2f, 10.5f, 10.8f}) {
		const float w = ssgiTemporalTapWeight(n, 10.0f, n, histDepth);
		INFO("histDepth=" << histDepth << " w=" << w);
		CHECK(w < prev);
		prev = w;
	}

	// 单调递减（法线项）：同深、法线偏角递增（dot 均 > 0.85）。
	const float angles[] = {0.0f, 0.17453293f, 0.34906585f, 0.52359878f};  // 0,10,20,30°
	prev = 2.0f;
	for (float theta : angles) {
		const glm::vec3 nh{std::sin(theta), 0.0f, std::cos(theta)};
		const float w = ssgiTemporalTapWeight(n, 10.0f, nh, 10.0f);
		INFO("theta=" << theta << " w=" << w);
		CHECK(w <= 1.0f);
		CHECK(w < prev);
		prev = w;
	}
	// 法线项闭式：dot = 0.9 ⟹ normalTerm = (0.9−0.85)/(1−0.85) = 1/3，
	// 深度项 (rel=0.05) = 0.5 ⟹ 权重 = 1/6。
	{
		const glm::vec3 nh = glm::normalize(
			glm::vec3{std::sqrt(1.0f - 0.81f), 0.0f, 0.9f});
		CHECK(ssgiTemporalTapWeight(n, 10.0f, nh, 10.5f) == doctest::Approx(1.0f / 6.0f));
	}
}

TEST_CASE("ssgi_temporal: ssgiClampHistory 盒内不变/超界夹取/非负下界保护") {
	const glm::vec3 mean{0.5f, 0.4f, 0.3f};
	const glm::vec3 stddev{0.1f, 0.1f, 0.1f};
	// 默认 sigma = 2.5 ⟹ 盒 = [mean − 0.25, mean + 0.25]，均 > 0。
	const glm::vec3 inBox{0.5f, 0.4f, 0.3f};
	const glm::vec3 clampedIn = ssgiClampHistory(inBox, mean, stddev);
	CHECK(clampedIn.x == doctest::Approx(0.5f));
	CHECK(clampedIn.y == doctest::Approx(0.4f));
	CHECK(clampedIn.z == doctest::Approx(0.3f));

	const glm::vec3 above{1.0f, 0.9f, 0.8f};
	const glm::vec3 clampedAbove = ssgiClampHistory(above, mean, stddev);
	CHECK(clampedAbove.x == doctest::Approx(0.75f));
	CHECK(clampedAbove.y == doctest::Approx(0.65f));
	CHECK(clampedAbove.z == doctest::Approx(0.55f));

	const glm::vec3 below{-1.0f, 0.0f, 0.0f};
	const glm::vec3 clampedBelow = ssgiClampHistory(below, mean, stddev);
	CHECK(clampedBelow.x == doctest::Approx(0.25f));
	CHECK(clampedBelow.y == doctest::Approx(0.15f));
	CHECK(clampedBelow.z == doctest::Approx(0.05f));

	// 非负下界保护：mean − stddev·sigma < 0 ⟹ 下界钳到 0。
	const glm::vec3 negativeFloor = ssgiClampHistory(
		glm::vec3{-2.0f, -2.0f, -2.0f}, glm::vec3{0.1f, 0.1f, 0.1f},
		glm::vec3{0.5f, 0.5f, 0.5f});
	CHECK(negativeFloor.x == doctest::Approx(0.0f));
	CHECK(negativeFloor.y == doctest::Approx(0.0f));
	CHECK(negativeFloor.z == doctest::Approx(0.0f));

	// 自定义 sigmaScale：距 mean 1、标准 σ=1、sigmaScale=1 ⟹ 盒 [0, 2]。
	const glm::vec3 custom = ssgiClampHistory(glm::vec3{3.0f, -1.0f, 1.0f},
		glm::vec3{1.0f, 1.0f, 1.0f}, glm::vec3{1.0f, 1.0f, 1.0f}, 1.0f);
	CHECK(custom.x == doctest::Approx(2.0f));
	CHECK(custom.y == doctest::Approx(0.0f));
	CHECK(custom.z == doctest::Approx(1.0f));
}

TEST_CASE("ssgi_temporal: ssgiTemporalAccumulate 重置/16 帧均值收敛/长度封顶") {
	// historyAccepted = false → 完全重置（与 prevHistoryLen 无关）。
	{
		const SsgiTemporalBlendResult r = ssgiTemporalAccumulate(
			glm::vec3{1.0f, 2.0f, 3.0f}, glm::vec3{10.0f, 10.0f, 10.0f}, 12.0f, false);
		CHECK(r.historyLen == doctest::Approx(1.0f));
		CHECK(r.alpha == doctest::Approx(1.0f));
		CHECK(r.radiance.x == doctest::Approx(1.0f));
		CHECK(r.radiance.y == doctest::Approx(2.0f));
		CHECK(r.radiance.z == doctest::Approx(3.0f));
	}
	// 首帧（prevHistoryLen = 0）：alpha = 1、len = 1、辐射 = cur。
	{
		const SsgiTemporalBlendResult r = ssgiTemporalAccumulate(
			glm::vec3{0.25f, 0.5f, 1.0f}, glm::vec3{0.0f}, 0.0f, true);
		CHECK(r.historyLen == doctest::Approx(1.0f));
		CHECK(r.alpha == doctest::Approx(1.0f));
		CHECK(r.radiance.x == doctest::Approx(0.25f));
		CHECK(r.radiance.y == doctest::Approx(0.5f));
		CHECK(r.radiance.z == doctest::Approx(1.0f));
	}
	// 负的历史长度按 0 处理。
	{
		const SsgiTemporalBlendResult r = ssgiTemporalAccumulate(
			glm::vec3{1.0f}, glm::vec3{0.0f}, -5.0f, true);
		CHECK(r.historyLen == doctest::Approx(1.0f));
		CHECK(r.alpha == doctest::Approx(1.0f));
	}

	// 16 帧交替输入（1,0,1,0,…）：alpha = 1/n 的滑动平均 → 第 16 帧恰为算术均值 0.5，
	// historyLen 封顶到 16；第 17 帧长度仍为 16、alpha = 1/16。
	{
		glm::vec3 hist{0.0f};
		float len = 0.0f;
		for (int frame = 0; frame < 16; ++frame) {
			const glm::vec3 cur{(frame % 2 == 0) ? 1.0f : 0.0f, 0.0f, 0.0f};
			const SsgiTemporalBlendResult r
				= ssgiTemporalAccumulate(cur, hist, len, true);
			hist = r.radiance;
			len = r.historyLen;
		}
		CHECK(len == doctest::Approx(16.0f));
		CHECK(hist.x == doctest::Approx(0.5f).epsilon(1e-5));
		const SsgiTemporalBlendResult capped
			= ssgiTemporalAccumulate(glm::vec3{1.0f, 0.0f, 0.0f}, hist, len, true);
		CHECK(capped.historyLen == doctest::Approx(16.0f));
		CHECK(capped.alpha == doctest::Approx(1.0f / 16.0f));
		// mix(0.5, 1.0, 1/16) = 0.5 + 0.0325... = 0.53125。
		CHECK(capped.radiance.x == doctest::Approx(0.53125f));
	}
	CHECK(kSsgiTemporalMaxHistory == doctest::Approx(16.0f));
}

TEST_CASE("ssgi_temporal: ssgiSpatialEdgeWeight 同面同深=1/垂直法线=0/深度指数衰减") {
	const glm::vec3 n{0.0f, 0.0f, 1.0f};

	// 同面同深 → 1.0。
	CHECK(ssgiSpatialEdgeWeight(n, 10.0f, n, 10.0f) == doctest::Approx(1.0f));

	// 非正深度 → 0。
	CHECK(ssgiSpatialEdgeWeight(n, 0.0f, n, 10.0f) == 0.0f);
	CHECK(ssgiSpatialEdgeWeight(n, 10.0f, n, 0.0f) == 0.0f);
	CHECK(ssgiSpatialEdgeWeight(n, -1.0f, n, 10.0f) == 0.0f);

	// 垂直 / 背向法线 → 0（dot 被夹到 0，pow(0,16) = 0）。
	CHECK(ssgiSpatialEdgeWeight(n, 10.0f, glm::vec3{1.0f, 0.0f, 0.0f}, 10.0f) == 0.0f);
	CHECK(ssgiSpatialEdgeWeight(n, 10.0f, glm::vec3{0.0f, 0.0f, -1.0f}, 10.0f) == 0.0f);

	// 跨深度边界指数衰减：centerDepth=10 ⟹ denom = max(0.5, 0.02) = 0.5。
	CHECK(ssgiSpatialEdgeWeight(n, 10.0f, n, 10.5f)
		== doctest::Approx(std::exp(-1.0f)).epsilon(1e-5));
	CHECK(ssgiSpatialEdgeWeight(n, 10.0f, n, 11.0f)
		== doctest::Approx(std::exp(-2.0f)).epsilon(1e-5));
	CHECK(ssgiSpatialEdgeWeight(n, 10.0f, n, 10.5f)
		> ssgiSpatialEdgeWeight(n, 10.0f, n, 11.0f));

	// denom 绝对下限：centerDepth = 0.1 ⟹ 0.1×0.05 = 0.005 < 0.02，取 0.02；
	// Δz = 0.02 ⟹ 权重 = exp(-1)。
	CHECK(ssgiSpatialEdgeWeight(n, 0.1f, n, 0.12f)
		== doctest::Approx(std::exp(-1.0f)).epsilon(1e-5));

	// 联合项闭式：法线偏 20°、深度差 0.5（denom=0.5）⟹ pow(cos20°,16)·exp(-1)。
	{
		const float theta = 0.34906585f;
		const glm::vec3 nh{std::sin(theta), 0.0f, std::cos(theta)};
		const float want = std::pow(std::cos(theta), kSsgiSpatialNormalPower) * std::exp(-1.0f);
		CHECK(ssgiSpatialEdgeWeight(n, 10.0f, nh, 10.5f)
			== doctest::Approx(want).epsilon(1e-5));
	}
	CHECK(kSsgiSpatialNormalPower == doctest::Approx(16.0f));
	CHECK(kSsgiSpatialDepthRelSigma == doctest::Approx(0.05f));
	CHECK(kSsgiSpatialDepthAbsMin == doctest::Approx(0.02f));
}

namespace {

/** 读一份源树文件（路径相对 kdx/ 根；空串 = 读不到，调用点必须先 REQUIRE 非空）。 */
std::string readSourceFile(std::string_view path) {
	return Knodax::file_io::readText(std::string{KDX_MODULE_SRC_DIR} + "/" + std::string{path}).value_or("");
}

/** 读一份 shader 源（KDX_SHADER_SRC_DIR 注入）。 */
std::string readShaderFile(std::string_view name) {
	return Knodax::file_io::readText(std::string{KDX_SHADER_SRC_DIR} + "/" + std::string{name}).value_or("");
}

/** 读仓库相对路径文本（机制同 test_gtao::readRepoFile）。 */
std::string readRepoFile(std::string_view rel) {
	const std::filesystem::path root
		= std::filesystem::path(KDX_SHADER_SRC_DIR).parent_path().parent_path();
	return Knodax::file_io::readText(root / std::string{rel}).value_or("");
}

/** needle 在文本里出现次数（语义侧双源锚用）。 */
size_t countOccurrences(const std::string& text, std::string_view needle) {
	size_t count = 0;
	for (size_t pos = text.find(needle); pos != std::string::npos;
		pos = text.find(needle, pos + 1))
		++count;
	return count;
}

}  // namespace

TEST_CASE("ssgi_temporal: CPU↔shader 双源 temporal/spatial 纯数学锚 + math_ops.json 7 条 nonDiff 结构（语义侧锚，不替代 checker）") {
	std::string temporalSrc;
	std::string spatialSrc;
	std::string cpuSrc;
	REQUIRE_MESSAGE(!(temporalSrc = readRepoFile("kdx/shaders/ssgi_temporal.comp.slang")).empty(),
		"读不到 ssgi_temporal.comp.slang");
	REQUIRE_MESSAGE(!(spatialSrc = readRepoFile("kdx/shaders/ssgi_spatial.comp.slang")).empty(),
		"读不到 ssgi_spatial.comp.slang");
	REQUIRE_MESSAGE(!(cpuSrc = readRepoFile("kdx/base/render_math/ssgi_math.cppm")).empty(),
		"读不到 ssgi_math.cppm");

	// ① 双份同式：3 条 temporal/spatial 纯数学函数在 shader 与 CPU 镜像各恰好出现一次。
	const std::pair<std::string, std::string> temporalSigs[] = {
		{"float ssgiTemporalTapWeight(float3 curNormal, float expectedPrevDepth,",
			"float ssgiTemporalTapWeight(const glm::vec3& curNormal, float expectedPrevDepth,"},
		{"float3 ssgiClampHistory(float3 histColor, float3 mean, float3 stddev)",
			"glm::vec3 ssgiClampHistory(const glm::vec3& histColor, const glm::vec3& mean,"},
	};
	for (const auto& [shaderSig, cpuSig] : temporalSigs) {
		INFO("shaderSig=" << shaderSig);
		CHECK(countOccurrences(temporalSrc, shaderSig) == 1u);
		CHECK(countOccurrences(cpuSrc, cpuSig) == 1u);
	}
	const std::string spatialSig
		= "float ssgiSpatialEdgeWeight(float3 centerNormal, float centerDepth, float3 tapNormal,";
	const std::string spatialCpuSig
		= "float ssgiSpatialEdgeWeight(const glm::vec3& centerNormal, float centerDepth,";
	CHECK(countOccurrences(spatialSrc, spatialSig) == 1u);
	CHECK(countOccurrences(cpuSrc, spatialCpuSig) == 1u);

	// ② 关键表达式逐式镜像（两侧各恰好 1 次）。
	const std::pair<std::string, std::string> temporalExprs[] = {
		{"const float relDepth = viewDepthRel(histDepth, expectedPrevDepth);",
			"std::abs(histDepth - expectedPrevDepth)"},
		{"normalTerm * depthTerm", "return normalTerm * depthTerm;"},
		{"const float3 lo = max(mean - stddev * kSsgiTemporalClampSigma, float3(0.0, 0.0, 0.0));",
			"const glm::vec3 lo = glm::max(mean - stddev * sigmaScale, glm::vec3{0.0f});"},
		{"const float3 hi = mean + stddev * kSsgiTemporalClampSigma;",
			"const glm::vec3 hi = mean + stddev * sigmaScale;"},
		{"return min(max(histColor, lo), hi);",
			"return glm::min(glm::max(histColor, lo), hi);"},
	};
	for (const auto& [shaderExpr, cpuExpr] : temporalExprs) {
		INFO("shaderExpr=" << shaderExpr);
		CHECK(countOccurrences(temporalSrc, shaderExpr) == 1u);
		CHECK(countOccurrences(cpuSrc, cpuExpr) == 1u);
	}
	const std::pair<std::string, std::string> spatialExprs[] = {
		{"const float wn = pow(max(dot(centerNormal, tapNormal), 0.0), kSsgiSpatialNormalPower);",
			"const float wn = std::pow(std::max(glm::dot(centerNormal, tapNormal), 0.0f),"},
		{"const float wd = exp(-abs(tapDepth - centerDepth) / denom);",
			"const float wd = std::exp(-std::abs(tapDepth - centerDepth) / denom);"},
	};
	for (const auto& [shaderExpr, cpuExpr] : spatialExprs) {
		INFO("shaderExpr=" << shaderExpr);
		CHECK(countOccurrences(spatialSrc, shaderExpr) == 1u);
		CHECK(countOccurrences(cpuSrc, cpuExpr) == 1u);
	}

	// ③ 生成物结构：temporal/spatial 3 条字段详查 + 全部 7 条 SSGI 双源 op 均已登记。
	const std::string jsonText = readRepoFile("kdx/generated/math_ops.json");
	REQUIRE_MESSAGE(!jsonText.empty(), "读不到 kdx/generated/math_ops.json");
	const nlohmann::json json = nlohmann::json::parse(jsonText);
	REQUIRE(json.contains("ops"));
	const auto& ops = json.at("ops");
	const auto findOp = [&](std::string_view name) -> const nlohmann::json* {
		for (const auto& op : ops)
			if (op.value("name", "") == name)
				return &op;
		return nullptr;
	};
	struct SsgiOpExpect {
		std::string name;
		std::string passState;
		std::string sourceModule;
		std::string mirrorAnchor;
		std::string returnType;
		std::vector<std::pair<std::string, std::string>> params;
	};
	const std::vector<SsgiOpExpect> expectedOps = {
		{"ssgiTemporalTapWeight", "ssgi_temporal", "kdx/shaders/ssgi_temporal.comp.slang",
			"float ssgiTemporalTapWeight(const glm::vec3& curNormal, float expectedPrevDepth,",
			"float",
			{{"curNormal", "glm::vec3"}, {"expectedPrevDepth", "float"},
				{"histNormal", "glm::vec3"}, {"histDepth", "float"}}},
		{"ssgiClampHistory", "ssgi_temporal", "kdx/shaders/ssgi_temporal.comp.slang",
			"glm::vec3 ssgiClampHistory(const glm::vec3& histColor, const glm::vec3& mean,",
			"glm::vec3",
			{{"histColor", "glm::vec3"}, {"mean", "glm::vec3"}, {"stddev", "glm::vec3"}}},
		{"ssgiSpatialEdgeWeight", "ssgi_spatial", "kdx/shaders/ssgi_spatial.comp.slang",
			"float ssgiSpatialEdgeWeight(const glm::vec3& centerNormal, float centerDepth,",
			"float",
			{{"centerNormal", "glm::vec3"}, {"centerDepth", "float"},
				{"tapNormal", "glm::vec3"}, {"tapDepth", "float"}}},
	};
	for (const auto& op : expectedOps) {
		INFO("op=" << op.name);
		const nlohmann::json* found = findOp(op.name);
		REQUIRE(found != nullptr);
		CHECK(found->at("passState") == op.passState);
		CHECK(found->at("sourceModule") == op.sourceModule);
		CHECK(found->at("diff") == "nonDiff");
		CHECK(found->at("adjointEntry") == "");
		CHECK(found->at("mirrorModule") == "kdx/base/render_math/ssgi_math.cppm");
		CHECK(found->at("mirrorAnchor") == op.mirrorAnchor);
		CHECK(found->at("returnType") == op.returnType);
		CHECK(found->at("differentiable") == false);
		const auto& params = found->at("params");
		REQUIRE(params.size() == op.params.size());
		for (size_t pi = 0; pi < op.params.size(); ++pi) {
			CHECK(params.at(pi).at("name") == op.params[pi].first);
			CHECK(params.at(pi).at("type") == op.params[pi].second);
			CHECK(params.at(pi).at("out") == false);
			CHECK(params.at(pi).at("inOut") == false);
		}
	}
	const char* allSeven[] = {"ssgiCosineHemisphere", "ssgiThicknessHit", "ssgiMaxRayDistance",
		"ssgiTemporalAzimuthOffset", "ssgiTemporalTapWeight", "ssgiClampHistory",
		"ssgiSpatialEdgeWeight"};
	for (const char* opName : allSeven) {
		INFO("op=" << opName);
		const nlohmann::json* found = findOp(opName);
		REQUIRE(found != nullptr);
		CHECK(found->at("diff") == "nonDiff");
		CHECK(found->at("adjointEntry") == "");
		CHECK(found->at("mirrorModule") == "kdx/base/render_math/ssgi_math.cppm");
		CHECK(found->at("mirrorAnchor").is_string());
		CHECK_FALSE(found->at("mirrorAnchor").get<std::string>().empty());
		CHECK(found->at("returnType").is_string());
	}

	// ④ CPU-only / shader-only 残留不登记（不硬凑）。
	for (const char* residual : {"ssgiThickness", "ssgiTemporalPhase", "ssgiTemporalAccumulate",
			"ssgiSpatialTapKernel", "ssgiHashU32", "ssgiRaySeed", "ssgiOrthonormalBasis",
			"ssgiFallbackRadiance", "ssgiMarchHiZ"})
		CHECK(findOp(residual) == nullptr);
}

TEST_CASE("ssgi_temporal: 阶段 4 源树接线断言（shader 共享契约 / body 失效判据 / plan 读 velocity 与 2 commit）") {
	// ① ssgi_temporal.comp.slang 必含共享重投影契约 import（V15 单源）。
	const std::string temporalShader = readShaderFile("ssgi_temporal.comp.slang");
	REQUIRE(!temporalShader.empty());
	CHECK(temporalShader.find("import temporal_reprojection;") != std::string::npos);
	CHECK(temporalShader.find("prevClipFromWorld(") != std::string::npos);
	CHECK(temporalShader.find("prevViewDepth(") != std::string::npos);
	CHECK(temporalShader.find("reprojectionUv(") != std::string::npos);
	CHECK(temporalShader.find("prevUvInFrame(") != std::string::npos);
	CHECK(temporalShader.find("prevUvFromMotion(") != std::string::npos);
	CHECK(temporalShader.find("normalDot(") != std::string::npos);
	CHECK(temporalShader.find("viewDepthRel(") != std::string::npos);
	CHECK(temporalShader.find("sceneViewDepth(") != std::string::npos);
	// ② ssgi_spatial.comp.slang 必含联合双边边权与 5×5 核。
	const std::string spatialShader = readShaderFile("ssgi_spatial.comp.slang");
	REQUIRE(!spatialShader.empty());
	CHECK(spatialShader.find("ssgiSpatialEdgeWeight(") != std::string::npos);
	CHECK(spatialShader.find("ssgiSpatialTapKernel(") != std::string::npos);
	// ③ SsgiTemporalBody 必调共享历史失效/换代判据（与 RTGI 去噪尾同口径）。
	const std::string body = readSourceFile("frame/passes/ssgi_temporal_body.cppm");
	REQUIRE(!body.empty());
	CHECK(body.find("invalidatesTemporalHistory(sceneData.historyEvents())") != std::string::npos);
	CHECK(body.find("historyGenerationAdvanced(") != std::string::npos);
	CHECK(body.find("dispatchedOnce") != std::string::npos);
	CHECK(body.find("kSsgiHistNames") != std::string::npos);
	CHECK(body.find("ssgi_temporal.comp.spv") != std::string::npos);
	CHECK(body.find("ssgi_spatial.comp.spv") != std::string::npos);
	// ④ planSsgi 必有 velocity 读边与 2 条 history commit。
	const std::string plan = readSourceFile("scene/render_graph/render_graph_feature_compiler_plans_ssgi.cppm");
	REQUIRE(!plan.empty());
	CHECK(plan.find("kVelocityName") != std::string::npos);
	CHECK(plan.find("kSsgiTempName") != std::string::npos);
	CHECK(plan.find("kSsgiHistName") != std::string::npos);
	CHECK(plan.find("kSsgiGuideHistName") != std::string::npos);
	CHECK(plan.find("kSsgiFilteredName") != std::string::npos);
	CHECK(plan.find("kSsgiCommitPassName") != std::string::npos);
	CHECK(plan.find("kSsgiGuideCommitPassName") != std::string::npos);
	CHECK(plan.find("RgPassKind::blit") != std::string::npos);
}

}  // namespace Knodax
