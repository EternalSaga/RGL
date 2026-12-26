module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

/**
 * test_rtgi_specular_bake —— C2c-2/3 镜面探针烘焙的纯 CPU 判据（零设备）。
 *
 * 覆盖：
 *  · `rtgi.specular` 配置解析（默认值唯一源 = RuntimeConfig 成员初始化 / 显式覆盖 / 键轨迹）；
 *  · `specularParamsIssue` 合法域（2 的幂、mips 上界、non-zero 预备样本）；
 *  · `specularMipSize` / `makeSpecularHeader`（flags 按输入、reserved=0、单位/口径）；
 *  · `SceneRadianceFieldFallbackStat` 生成物布局；
 *  · 三枚新 shader 的源树契约（复用共享命中路径/GGX 数学、无第二份射线/公式）。
 */
export module test_rtgi_specular_bake;

import rlstd;
import runtime_config;
import rtgi_bake;
import rtgi_specular_bake;
import scene_radiance_field_types_generated;

using namespace RGL;
namespace fs = std::filesystem;

namespace {

std::string readShader(const std::string& file) {
	std::ifstream in(std::string(RGL_SHADER_SRC_DIR) + "/" + file);
	std::string out;
	in.seekg(0, std::ios::end);
	out.resize(static_cast<size_t>(in.tellg()));
	in.seekg(0, std::ios::beg);
	in.read(out.data(), static_cast<std::streamsize>(out.size()));
	return out;
}

std::string stripComments(const std::string& text) {
	std::string out;
	bool block = false;
	for (size_t i = 0; i < text.size();) {
		if (block) {
			if (text.compare(i, 2, "*/") == 0) {
				block = false;
				i += 2;
			} else {
				++i;
			}
			continue;
		}
		if (text.compare(i, 2, "//") == 0) {
			while (i < text.size() && text[i] != '\n')
				++i;
			continue;
		}
		if (text.compare(i, 2, "/*") == 0) {
			block = true;
			i += 2;
			continue;
		}
		out += text[i];
		++i;
	}
	return out;
}

size_t countAll(const std::string& text, std::string_view needle) {
	size_t n = 0;
	for (size_t pos = 0; (pos = text.find(needle, pos)) != std::string::npos;
		pos += needle.size())
		++n;
	return n;
}

class TempLua {
   public:
	TempLua(std::string_view tag, std::string_view body)
		: path_(fs::temp_directory_path() / ("rgl_specular_cfg_" + std::string(tag) + ".lua")) {
		std::ofstream out(path_);
		out << body;
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		fs::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

   private:
	fs::path path_;
};

}  // namespace

TEST_CASE("rtgi.specular 配置：缺块保持默认、显式覆盖、负值保持默认、键轨迹与键表") {
	{
		TempLua f("missing", "return {}\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiSpecularEnabled == true);
		CHECK(r->rtgiSpecularFaceSize == 16u);
		CHECK(r->rtgiSpecularMipCount == 5u);
		CHECK(r->rtgiSpecularRaysPerTexel == 1u);
		CHECK(r->rtgiSpecularPrefilterSamples == 128u);
	}
	{
		TempLua f("set", "return { rtgi = { specular = { enabled = true, face_size = 8,"
			" mips = 4, rays_per_texel = 3, prefilter_samples = 64 } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiSpecularEnabled == true);
		CHECK(r->rtgiSpecularFaceSize == 8u);
		CHECK(r->rtgiSpecularMipCount == 4u);
		CHECK(r->rtgiSpecularRaysPerTexel == 3u);
		CHECK(r->rtgiSpecularPrefilterSamples == 64u);
	}
	{
		TempLua f("bad", "return { rtgi = { specular = { face_size = -1, mips = -2 } } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiSpecularFaceSize == 16u);
		CHECK(r->rtgiSpecularMipCount == 5u);
	}
	{
		TempLua f("trace", "return {}\n");
		RuntimeKeyTrace trace;
		auto r = loadRuntimeConfig(f.pathStr(), &trace);
		REQUIRE(r.has_value());
		const auto known = runtimeConfigKnownKeys();
		for (const char* k : {"rtgi.specular", "rtgi.specular.enabled",
				 "rtgi.specular.face_size", "rtgi.specular.mips",
				 "rtgi.specular.rays_per_texel", "rtgi.specular.prefilter_samples"}) {
			CHECK(std::ranges::find(trace.read, std::string_view{k}) != trace.read.end());
			CHECK(std::ranges::find(known, std::string_view{k}) != known.end());
		}
	}
}

TEST_CASE("specularParamsIssue：合法域（face_size 幂 / mips 上界 / 正样本数）") {
	CHECK_FALSE(specularParamsIssue(RtgiSpecularParams{}).has_value());
	CHECK_FALSE(specularParamsIssue(RtgiSpecularParams{2u, 2u, 1u, 1u}).has_value());
	CHECK_FALSE(specularParamsIssue(RtgiSpecularParams{16u, 5u, 1u, 128u}).has_value());
	CHECK_FALSE(specularParamsIssue(RtgiSpecularParams{16u, 5u, 64u, 4096u}).has_value());
	CHECK_FALSE(specularParamsIssue(RtgiSpecularParams{512u, 10u, 1u, 1u}).has_value());
	// face_size：非 2 的幂 / 1 / 越上界
	CHECK(specularParamsIssue(RtgiSpecularParams{12u, 2u, 1u, 1u}).has_value());
	CHECK(specularParamsIssue(RtgiSpecularParams{1u, 2u, 1u, 1u}).has_value());
	CHECK(specularParamsIssue(RtgiSpecularParams{1024u, 2u, 1u, 1u}).has_value());
	// mips：16 的 log2+1 = 5；6 拒、1 拒、0 拒
	CHECK(specularParamsIssue(RtgiSpecularParams{16u, 6u, 1u, 1u}).has_value());
	CHECK(specularParamsIssue(RtgiSpecularParams{16u, 1u, 1u, 1u}).has_value());
	CHECK(specularParamsIssue(RtgiSpecularParams{16u, 0u, 1u, 1u}).has_value());
	// rays / samples
	CHECK(specularParamsIssue(RtgiSpecularParams{16u, 5u, 0u, 1u}).has_value());
	CHECK(specularParamsIssue(RtgiSpecularParams{16u, 5u, 65u, 1u}).has_value());
	CHECK(specularParamsIssue(RtgiSpecularParams{16u, 5u, 1u, 0u}).has_value());
	CHECK(specularParamsIssue(RtgiSpecularParams{16u, 5u, 1u, 4097u}).has_value());
}

TEST_CASE("specularMipSize：精确折半到 1，末级不越界") {
	CHECK(specularMipSize(16u, 0u) == 16u);
	CHECK(specularMipSize(16u, 1u) == 8u);
	CHECK(specularMipSize(16u, 2u) == 4u);
	CHECK(specularMipSize(16u, 3u) == 2u);
	CHECK(specularMipSize(16u, 4u) == 1u);
	CHECK(specularMipSize(4u, 2u) == 1u);
	CHECK(specularMipSize(2u, 1u) == 1u);
	CHECK(specularMipSize(1u, 0u) == 1u);
}

TEST_CASE("makeSpecularHeader：字段逐项 + flags 按输入置位 + 镜面网格 res") {
	RtgiGridParams grid;
	grid.resX = 8u;
	grid.resY = 4u;
	grid.resZ = 8u;
	RtgiBakeInput in;
	in.fieldIterations = 2u;
	in.envIntensity = 0.75f;
	RtgiSpecularParams params;
	const SceneRadianceFieldHeader h = makeSpecularHeader(grid, grid, params, in, true, true, 1365u);
	CHECK(h.magic == kSceneRadianceFieldMagic);
	CHECK(h.version == kSceneRadianceFieldVersion);
	CHECK(h.flags == (kSceneRadianceFieldFlagSpecular | kSceneRadianceFieldFlagDiffuse
		| kSceneRadianceFieldFlagSkyFallbackSkybox | kSceneRadianceFieldFlagSkyFallbackSkyTable
		| kSceneRadianceFieldFlagIncludesDirect | kSceneRadianceFieldFlagSunInSkySH
		| kSceneRadianceFieldFlagEnvIntensityAtBake));
	CHECK(h.bounceCount == 2u);
	CHECK(h.diffuseProbeCount == 256u);
	CHECK(h.specularProbeCount == 256u);
	CHECK(h.specularFaceSize == 16u);
	CHECK(h.specularMipCount == 5u);
	CHECK(h.specularAtlasLayers == 256u * 6u);
	CHECK(h.skyFallbackMode == kSceneRadianceFieldSkyFallbackSkybox);
	CHECK(h.units == kSceneRadianceFieldUnitsRadianceProjection);
	CHECK(h.envIntensity == 0.75f);
	CHECK(h.specularAtlasProbes == 1365u);
	CHECK(h.specularResX == 8u);
	CHECK(h.specularResY == 4u);
	CHECK(h.specularResZ == 8u);

	const SceneRadianceFieldHeader h2 = makeSpecularHeader(grid, grid, params, in, false, false, 1365u);
	CHECK((h2.flags & kSceneRadianceFieldFlagDiffuse) == 0u);
	CHECK((h2.flags & kSceneRadianceFieldFlagSunInSkySH) == 0u);
	CHECK((h2.flags & kSceneRadianceFieldFlagSpecular) != 0u);
	CHECK((h2.flags & kSceneRadianceFieldFlagEnvIntensityAtBake) != 0u);
	CHECK(h2.bounceCount == 0u);
}

TEST_CASE("SceneRadianceFieldFallbackStat 生成物：16B / 四标量偏移") {
	CHECK(sizeof(SceneRadianceFieldFallbackStat) == 16u);
	CHECK(offsetof(SceneRadianceFieldFallbackStat, sampled) == 0u);
	CHECK(offsetof(SceneRadianceFieldFallbackStat, coverageMiss) == 4u);
	CHECK(offsetof(SceneRadianceFieldFallbackStat, notReady) == 8u);
	CHECK(offsetof(SceneRadianceFieldFallbackStat, reserved) == 12u);
	CHECK(kSceneSpecularCubeFaceCount == 6u);
}

TEST_CASE("镜像探针 shader 源树契约：共享命中路径 / 共享 GGX 数学 / 无第二份公式") {
	const std::string probe = stripComments(readShader("rtgi_specular_probe.comp.slang"));
	REQUIRE(!probe.empty());
	CHECK(countAll(probe, "import rtgi_hit_path;") == 1);
	CHECK(countAll(probe, "import scene_radiance_field;") == 1);
	CHECK(countAll(probe, "import ggx_prefilter;") == 1);
	CHECK(countAll(probe, "rtgiTraceBakeHit(") == 1);
	CHECK(countAll(probe, "rtgiShadeBakeHit(") == 1);
	CHECK(countAll(probe, "TraceRayInline") == 0);  // 射线重打只在共享命中路径一份
	CHECK(countAll(probe, "skyCellOf(") == 1);
	CHECK(countAll(probe, "InterlockedOr(") == 1);
	CHECK(countAll(probe, "InterlockedAdd(g_hitCounter[push.fallbackIndex].hits, 1u)") == 1);
	CHECK(probe.find("g_specularAtlas") != std::string::npos);
	CHECK(probe.find("g_probeFlags") != std::string::npos);
	CHECK(probe.find("g_probes") != std::string::npos);
	CHECK(probe.find("g_fieldGrid0") != std::string::npos);
	CHECK(countAll(probe, "kSceneSpecularProbeFlagFellBackToSkybox") == 1);

	const std::string pre = stripComments(readShader("rtgi_specular_prefilter.comp.slang"));
	REQUIRE(!pre.empty());
	CHECK(countAll(pre, "import ggx_prefilter;") == 1);
	CHECK(countAll(pre, "import scene_radiance_field;") == 1);
	CHECK(countAll(pre, "ggxPrefilterSample(") == 1);
	CHECK(countAll(pre, "importanceSampleGGX") == 0);
	CHECK(countAll(pre, "hammersley(") == 0);
	CHECK(countAll(pre, "3.14159265") == 0);
	CHECK(pre.find("g_prefilterSrc.SampleLevel") != std::string::npos);
	CHECK(pre.find("README") == std::string::npos);

	const std::string box = stripComments(readShader("rtgi_specular_box.comp.slang"));
	REQUIRE(!box.empty());
	CHECK(countAll(box, "g_boxSrc.SampleLevel(") == 4);
	CHECK(countAll(box, " * 0.25;") == 1);
	CHECK(countAll(box, "g_boxSrc.Load(") == 0);
	CHECK(countAll(box, "import ggx_prefilter") == 0);
}
