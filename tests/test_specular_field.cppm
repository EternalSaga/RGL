module;
#include <doctest/doctest.h>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>

/**
 * test_specular_field —— C3d 镜面场消费者接线的纯 CPU 源树/契约判据（零设备）。
 *
 * 判据：
 *  ① `specular_field.slang` 绑定 75..80（atlas0/sampler/header/probes/fallback/atlas1）、
 *     复用 `scene_radiance_field.slang` 纯函数不重写三线性、唯一查询入口
 *     `sceneSpecularFieldRadiance(P,R,roughness,out)` 带三枚回退计数、按 specularAtlasProbes 拆图；
 *  ② `pbr.slang::shadeAmbientResolved` 场命中分支不乘 env.intensity、失败逐字回落旧
 *     `shadeAmbient`；light/transparent（两处）/ssr_trace 全部改调同一入口且 light 与
 *     ssr_trace 调用实参逐字一致（IBL 相消前提）；water.comp 用同一查询（S,R,roughness）
 *     且回落旧 env 路径；旧 `shadeAmbient` 仍是唯一 skybox 算式；
 *  ③ 管线映射/槽位/退出汇总四端齐全：model/light/ssr_trace 三入口都追加 75..80，
 *     WaterPass 按名映射六槽 + rtgiParams，退出账本登记镜面场回退汇总。
 *
 * 变异红线：
 *  · 去掉任一 binding 声明或漏映射 → ①/③ 红（真机则启动期 VUID-11292）；
 *  · ssr_trace 与 light 调用参数漂一字 → ② 的逐字相同的调用断言红；
 *  · 场分支再乘 env.intensity 或直接写第二份三线性 → ①② 红；
 *  · water 未改用场查询 → ② 红。
 */
export module test_specular_field;

import kdxstd;

namespace Knodax::testing::specular_field {

const char* const kShadersDir = KDX_SHADER_SRC_DIR;

std::string readFile(const std::string& path) {
	std::ifstream f(path, std::ios::binary | std::ios::ate);
	if (!f.is_open())
		return {};
	const auto size = f.tellg();
	std::string out(static_cast<size_t>(size), '\0');
	if (size > 0) {
		f.seekg(0);
		f.read(out.data(), size);
	}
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
		out.push_back(text[i++]);
	}
	return out;
}

size_t countAll(const std::string& text, std::string_view needle) {
	size_t n = 0;
	for (size_t pos = text.find(needle); pos != std::string::npos;
		pos = text.find(needle, pos + needle.size()))
		++n;
	return n;
}

std::string functionBody(const std::string& code, std::string_view head) {
	const size_t start = code.find(head);
	if (start == std::string::npos)
		return {};
	const size_t end = code.find("\n}", start);
	if (end == std::string::npos)
		return {};
	return code.substr(start, end - start);
}

std::string shader(const std::string& name) {
	const std::string raw = readFile(std::string(kShadersDir) + "/" + name);
	return stripComments(raw);
}

}  // namespace Knodax::testing::specular_field

TEST_SUITE("specular_field") {
using namespace Knodax::testing::specular_field;

TEST_CASE("specular_field 契约：绑定 75..80 + 纯函数复用 + 唯一查询入口与三枚回退计数") {
	const std::string code = shader("specular_field.slang");
	REQUIRE_FALSE(code.empty());
	CHECK(countAll(code, "import scene;") >= 1);
	CHECK(countAll(code, "import scene_radiance_field;") >= 1);
	for (const char* decl : {
		     "[[vk::binding(75, 0)]] TextureCubeArray<float4> sceneSpecularAtlas;",
		     "[[vk::binding(76, 0)]] SamplerState sceneSpecularSampler;",
		     "[[vk::binding(77, 0)]] StructuredBuffer<SceneRadianceFieldHeader> sceneFieldHeader;",
		     "[[vk::binding(78, 0)]] StructuredBuffer<SceneSpecularProbe> sceneFieldProbes;",
		     "[[vk::binding(79, 0)]] RWStructuredBuffer<SceneRadianceFieldFallbackStat> sceneFieldFallback;",
		     "[[vk::binding(80, 0)]] TextureCubeArray<float4> sceneSpecularAtlas1;",
	     })
		CHECK_MESSAGE(countAll(code, decl) == 1, "缺绑定声明 `" << decl << "`");
	// 复用纯数学：不重定义 uvw/tap/probeIndex/covers/roughness→lod。
	CHECK(countAll(code, "sceneRadianceFieldUvw(") == 1);
	CHECK(countAll(code, "sceneRadianceFieldTap(") == 1);
	CHECK(countAll(code, "sceneRadianceFieldProbeIndex(") >= 8);
	CHECK(countAll(code, "sceneRadianceFieldCovers(") == 1);
	CHECK(countAll(code, "sceneSpecularRoughnessToLod(") == 1);
	CHECK(countAll(code, "float3 sceneRadianceFieldUvw(") == 0);
	CHECK(countAll(code, "struct SceneRadianceFieldTap") == 0);
	CHECK(countAll(code, "float3 sceneSpecularFieldRadianceTap(") == 1);
	CHECK(countAll(code, "bool sceneSpecularFieldReady()") == 1);
	CHECK(countAll(code, "bool sceneSpecularFieldRadiance(float3 P, float3 R, float roughness, out float3 radiance)") == 1);
	// 拆图口径：atlas0/atlas1 按 header.specularAtlasProbes 选、atlas1 用减去后的局部探针号。
	CHECK(countAll(code, "globalProbe < h.specularAtlasProbes") == 1);
	CHECK(countAll(code, "globalProbe - h.specularAtlasProbes") == 1);
	CHECK(countAll(code, "sceneSpecularAtlas1.SampleLevel(") == 1);
	CHECK(countAll(code, "kSceneSpecularProbeFlagValid") == 1);
	// 三枚回退计数各自原子累加；sampled 只在覆盖内命中时加。
	CHECK(countAll(code, "InterlockedAdd(sceneFieldFallback[0].notReady, 1u)") == 1);
	CHECK(countAll(code, "InterlockedAdd(sceneFieldFallback[0].coverageMiss, 1u)") == 1);
	CHECK(countAll(code, "InterlockedAdd(sceneFieldFallback[0].sampled, 1u)") == 1);
	// 查询本体不含 env.intensity（单位已烘进 L）；回落路径由消费者乘回。
	CHECK(countAll(code, "envIntensity") == 0);
}

TEST_CASE("pbr shadeAmbientResolved：场分支不乘 env.intensity、回落旧 shadeAmbient、四消费者同一入口") {
	const std::string pbr = shader("pbr.slang");
	const std::string light = shader("light.frag.slang");
	const std::string transparent = shader("transparent.frag.slang");
	const std::string ssr = shader("ssr_trace.frag.slang");
	const std::string water = shader("water.comp.slang");
	REQUIRE_FALSE(pbr.empty());
	REQUIRE_FALSE(light.empty());
	REQUIRE_FALSE(transparent.empty());
	REQUIRE_FALSE(ssr.empty());
	REQUIRE_FALSE(water.empty());

	CHECK(countAll(pbr, "import specular_field;") == 1);
	CHECK(countAll(pbr, "float3 shadeAmbient(") == 1);          // 旧 skybox 回落路径保留
	CHECK(countAll(pbr, "float3 shadeAmbientResolved(") == 1);
	const std::string oldBody = functionBody(pbr, "float3 shadeAmbient(");
	REQUIRE_FALSE(oldBody.empty());
	CHECK(oldBody.find("envSpec * envBrdfFactor") != std::string::npos);
	CHECK(oldBody.find("return ambient * env.intensity;") != std::string::npos);
	const std::string newBody = functionBody(pbr, "float3 shadeAmbientResolved(");
	REQUIRE_FALSE(newBody.empty());
	CHECK(newBody.find("sceneSpecularFieldRadiance(P, R, roughness, fieldBase)") != std::string::npos);
	CHECK(newBody.find("return shadeAmbient(envMap, envSampler, N, V, lobes, model, env);")
		!= std::string::npos);
	CHECK(newBody.find("envBrdfFactor(") != std::string::npos);
	CHECK(newBody.find("clearcoatFresnel(") != std::string::npos);
	// 场命中分支不得再乘 env.intensity（只在早退条件里读一次）。
	CHECK(newBody.find("* env.intensity") == std::string::npos);
	CHECK(newBody.find("env.intensity *") == std::string::npos);

	// light / ssr_trace 必须同一调用实参（IBL 相消前提），且都不再直调旧 shadeAmbient。
	const char* const callL
		= "shadeAmbientResolved(P, N, V, lobes, model, env, envMapL, envSamplerL)";
	const char* const callTr
		= "shadeAmbientResolved(P, N, V, lobes, model, env, envMap, envSampler)";
	CHECK(countAll(light, callL) == 1);
	CHECK(countAll(ssr, callL) == 1);
	CHECK(countAll(light, "shadeAmbient(") == 0);
	CHECK(countAll(ssr, "shadeAmbient(") == 0);
	CHECK(countAll(transparent, callTr) == 2);  // shadeTransmission + TransparentLit
	CHECK(countAll(transparent, "shadeAmbient(") == 0);

	// water：同一场查询（S,R,roughness）；覆盖外/未就绪回落旧 env 采样并乘 env.intensity。
	CHECK(countAll(water, "import specular_field;") == 1);
	CHECK(countAll(water, "sceneSpecularFieldRadiance(S, R, roughness, fieldL)") == 1);
	CHECK(countAll(water, "envMapL.SampleLevel(envSamplerL, R, roughness * envMipRange).rgb")
		== 1);
	CHECK(countAll(water, "* readEnvIntensity()") == 1);
	// 水面的 SSR 混合/Fresnel 语义不动：DDA 求交与 reflWeight 仍在。
	CHECK(countAll(water, "traceSsrRay(") == 1);
	CHECK(countAll(water, "const float reflWeight = saturate(F * absorption.w);") == 1);
}

TEST_CASE("C3d 接线四端：model/light/ssr_trace/water 映射 75..80 + 退出汇总登记") {
	const std::string gfx = std::string(kShadersDir) + "/../";
	const std::string impl = stripComments(readFile(gfx + "frame/shader_registry_impl.cppm"));
	const std::string full = stripComments(readFile(gfx + "frame/shader_registry_fullscreen.cppm"));
	const std::string waterPass = stripComments(readFile(gfx + "frame/water_pass.cppm"));
	const std::string resources = stripComments(readFile(gfx + "gfx/vkresources_scene_field.cppm"));
	const std::string wiring = stripComments(readFile(gfx + "app/main_wiring.cppm"));
	REQUIRE_FALSE(impl.empty());
	REQUIRE_FALSE(full.empty());
	REQUIRE_FALSE(waterPass.empty());
	REQUIRE_FALSE(resources.empty());
	REQUIRE_FALSE(wiring.empty());

	CHECK(countAll(impl, "appendSceneFieldSlots(b, \"model entry\")") == 1);
	CHECK(countAll(impl, "appendSceneFieldSlots(b, \"light entry\")") == 1);
	CHECK(countAll(full, "appendSceneFieldSlots(b, \"ssr_trace entry\")") == 1);
	for (const char* frag : {"binding = 75", "binding = 76", "binding = 77",
		     "binding = 78", "binding = 79", "binding = 80", "slots->atlas1",
		     "slots->fallback", "slots->sampler"})
		CHECK_MESSAGE(countAll(impl, frag) >= 1, "shader_registry_impl 缺 `" << frag << "`");

	for (const char* bind : {"{\"sceneSpecularAtlas\"", "{\"sceneSpecularSampler\"",
		     "{\"sceneFieldHeader\"", "{\"sceneFieldProbes\"", "{\"sceneFieldFallback\"",
		     "{\"sceneSpecularAtlas1\"", "{\"rtgiParams\""})
		CHECK_MESSAGE(countAll(waterPass, bind) == 1, "WaterPass 缺映射 `" << bind << "`");
	CHECK(waterPass.find("ensureSceneRadianceFieldSlots()") != std::string::npos);

	CHECK(countAll(resources, "reportSceneRadianceFieldFallback()") == 1);
	CHECK(resources.find("coverageMiss") != std::string::npos);
	CHECK(resources.find("notReady") != std::string::npos);
	CHECK(countAll(wiring, "ledger.add(reportSceneRadianceFieldFallback);") == 1);
}

}  // TEST_SUITE("specular_field")
