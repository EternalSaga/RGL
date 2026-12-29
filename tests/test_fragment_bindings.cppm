module;
#include <doctest/doctest.h>
#include <cstdint>
#include <fstream>
#include <initializer_list>  // 范围 for 的花括号列表（modules 下不从 import 带进来）
#include <string>
#include <string_view>

/**
 * test_fragment_bindings —— 债-185：fragment binding 接口表
 * （`kdx/generated/fragment_bindings_generated.cppm`）与它的消费点。
 *
 * ## 被测对象
 * - `resolveFragmentBinding(shader, name)`（`shader.cppm`，纯函数）与它查的那张表；
 * - `shader_registry_fullscreen.cppm::addRtaoEntry` **确实**从那张表取号（源树对账）。
 *
 * ## 为什么值得钉（债条原文的分量）
 * 改前 RTAO 的 4/5/6/7 是 C++ 里的手抄号，与 `rtao.frag.slang` 的 `[[vk::binding(N)]]`
 * 没有任何机器对账：把 C++ 的 6 改成 9（shader 仍声明 6）`just build` 照过，启动期
 * `VUID-VkShaderCreateInfoEXT-flags-11292`（no mapping for [Set 0, Binding 6, variable
 * "normalTex"]）才炸。本文件钉的是**表的内容**与**消费点吃表**两件事。
 *
 * 期望值出处 = `kdx/shaders/rtao.frag.slang` 与它 import 的 `scene.slang` 的源码行，
 * **不抄生成物、不抄记忆**。
 *
 * ## 🔴 变异红线声明（哪个变异让我红）
 *   ① **shader 改 binding 号但不重新 `just reflect`** → 构建被 `reflection_check` 的 SHA1
 *      守卫 FATAL 拦下（本文件根本跑不到）。这条红的是护栏，不是本文件。
 *   ② **shader 改 binding 号并重新 reflect** → 「阳性锚点」红（期望号来自 shader 源码，
 *      表跟着 shader 变而期望不变）。
 *   ③ **把 rtao.frag.slang 从 `cmake/KdxReflection.cmake` 的 fragment 名单里摘掉** →
 *      「覆盖锚点」红（shader 数 1 → 0）；产品侧同时抛「不在表里」。
 *   ④ **把 addRtaoEntry 的某条改回手抄号（`.binding = 6`）** → 「消费点吃生成物」红
 *      （数字字面量扫描 + 名字计数）。
 *   ⑤ **判别子坏掉**（不再按 descriptor-table-slot 过滤，push 也收进来）→ 「覆盖锚点」的
 *      条数锚红（15 会变大）。
 *   ⑥ **两个生成物改用同一族名字** → 「同 TU 共存」那条**编译失败**（非限定名字二义），
 *      不是断言红——写在这里是为了让人知道它红在哪。
 *
 * ## 为什么能在 `just test`（无 GPU 无窗口）里跑
 * 查表是纯函数；源树对账只读文本。都不碰 VkDevice、不读 SPV。
 */
export module test_fragment_bindings;

import kdxstd;
import compute_bindings_generated;   // 与 fragment 表同 TU 共存 = 命名族不二义的判据
import fragment_bindings_generated;  // 被测的表
import shader;  // resolveFragmentBinding / computeShaderKey / resolveComputeBinding（纯函数）

namespace Knodax {

namespace {

namespace fs = std::filesystem;

/** 整读文本文件（读不到 = 空串，调用方先 REQUIRE 长度自证）。 */
std::string readText(const fs::path& path) {
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in.good())
		return {};
	const auto size = static_cast<size_t>(in.tellg());
	in.seekg(0, std::ios::beg);
	std::string out(size, '\0');
	in.read(out.data(), static_cast<std::streamsize>(size));
	return out;
}

/** 剥行注释与块注释（源树对账只该数代码；注释里出现名字不算接线）。 */
std::string stripComments(const std::string& all) {
	std::string out;
	out.reserve(all.size());
	for (size_t i = 0; i < all.size();) {
		if (all.compare(i, 2, "//") == 0) {
			const auto nl = all.find('\n', i);
			if (nl == std::string::npos)
				break;
			i = nl;
			continue;
		}
		if (all.compare(i, 2, "/*") == 0) {
			const auto end = all.find("*/", i + 2);
			i = end == std::string::npos ? all.size() : end + 2;
			continue;
		}
		out.push_back(all[i++]);
	}
	return out;
}

size_t countOf(const std::string& text, std::string_view needle) {
	size_t n = 0;
	for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1))
		++n;
	return n;
}

}  // namespace

TEST_CASE("阳性锚点：rtao.frag.slang 的 binding 名→号（期望值 = shader 源码逐行）") {
	// 出处 = kdx/shaders/rtao.frag.slang:63-66：
	//   [[vk::binding(4, 0)]] Texture2D<float> depthTex;
	//   [[vk::binding(5, 0)]] SamplerState pointSampler;
	//   [[vk::binding(6, 0)]] Texture2D<float2> normalTex;
	//   [[vk::binding(7, 0)]] RaytracingAccelerationStructure g_tlas;
	// 🔴 6/7 正是债-185 的手抄号：名字→号一旦串位，normal 槽和 TLAS 槽互换 = 启动期 VUID。
	CHECK(resolveFragmentBinding("rtao.frag.slang", "depthTex") == 4u);
	CHECK(resolveFragmentBinding("rtao.frag.slang", "pointSampler") == 5u);
	CHECK(resolveFragmentBinding("rtao.frag.slang", "normalTex") == 6u);
	CHECK(resolveFragmentBinding("rtao.frag.slang", "g_tlas") == 7u);

	// scene 段（`import scene` 带出；号在 scene.slang 里，本 pass 只借不抄）：
	// 22 = sceneHeader（worldFromDepth 吃 skyInvVP）、31 = sceneSsr（只借 .x = 场景半径）、
	// 35 = rtgiParams（sceneToRtSpace，债-210）。挑这三枚 = 本 pass 真读的三条。
	CHECK(resolveFragmentBinding("rtao.frag.slang", "sceneHeader") == 22u);
	CHECK(resolveFragmentBinding("rtao.frag.slang", "sceneSsr") == 31u);
	CHECK(resolveFragmentBinding("rtao.frag.slang", "rtgiParams") == 35u);

	// 反向：错名 / 大小写 / 空名 / 别的 shader 一律 nullopt（不抛，归调用方报错）。
	CHECK_FALSE(resolveFragmentBinding("rtao.frag.slang", "normalTexX").has_value());
	CHECK_FALSE(resolveFragmentBinding("rtao.frag.slang", "NormalTex").has_value());
	CHECK_FALSE(resolveFragmentBinding("rtao.frag.slang", "").has_value());
	CHECK_FALSE(resolveFragmentBinding("nope.frag.slang", "normalTex").has_value());
	// 反向分表：同一个名字在 compute 表里存在不代表 fragment 表里存在（反之亦然）。
	CHECK_FALSE(resolveFragmentBinding("rtao.frag.slang", "g_hits").has_value());
}

TEST_CASE("阳性锚点：gtao_upsample.frag.slang 的 binding 名→号（depth/pointSampler/normal/gtaoRaw）") {
	// 出处 = kdx/shaders/gtao_upsample.frag.slang（docs/ssgi_gtao_plan.md 阶段 2 批 2A）：
	//   [[vk::binding(4)]] depthTex / (5) pointSampler / (6) normalTex / (7) gtaoRawTex；
	//   import scene 带出 sceneHeader(22)。
	CHECK(resolveFragmentBinding("gtao_upsample.frag.slang", "depthTex") == 4u);
	CHECK(resolveFragmentBinding("gtao_upsample.frag.slang", "pointSampler") == 5u);
	CHECK(resolveFragmentBinding("gtao_upsample.frag.slang", "normalTex") == 6u);
	CHECK(resolveFragmentBinding("gtao_upsample.frag.slang", "gtaoRawTex") == 7u);
	CHECK(resolveFragmentBinding("gtao_upsample.frag.slang", "sceneHeader") == 22u);
	// 反向：gtao_upsample 没有 TLAS（屏幕空间，不是 RTAO）。
	CHECK_FALSE(resolveFragmentBinding("gtao_upsample.frag.slang", "g_tlas").has_value());
}

TEST_CASE("阳性锚点：ssgi_apply.frag.slang 的 binding 名→号（9 枚自有 + scene/scene_tables/pbr 声明面）") {
	// 出处 = kdx/shaders/ssgi_apply.frag.slang（docs/ssgi_gtao_plan.md 阶段 3 批 3A）：
	//   4 depthTex / 5 pointSampler / 6 albedoTex / 7 normalTex / 8 positionTex /
	//   9 metalRoughTex / 10 emissiveTex / 11 aoTex / 12 ssgiRawTex；
	//   import scene_tables 带出 objectMaterialExtTable(54) 等声明面。
	CHECK(resolveFragmentBinding("ssgi_apply.frag.slang", "depthTex") == 4u);
	CHECK(resolveFragmentBinding("ssgi_apply.frag.slang", "pointSampler") == 5u);
	CHECK(resolveFragmentBinding("ssgi_apply.frag.slang", "albedoTex") == 6u);
	CHECK(resolveFragmentBinding("ssgi_apply.frag.slang", "normalTex") == 7u);
	CHECK(resolveFragmentBinding("ssgi_apply.frag.slang", "positionTex") == 8u);
	CHECK(resolveFragmentBinding("ssgi_apply.frag.slang", "metalRoughTex") == 9u);
	CHECK(resolveFragmentBinding("ssgi_apply.frag.slang", "emissiveTex") == 10u);
	CHECK(resolveFragmentBinding("ssgi_apply.frag.slang", "aoTex") == 11u);
	CHECK(resolveFragmentBinding("ssgi_apply.frag.slang", "ssgiRawTex") == 12u);
	CHECK(resolveFragmentBinding("ssgi_apply.frag.slang", "sceneHeader") == 22u);
	CHECK(resolveFragmentBinding("ssgi_apply.frag.slang", "objectMaterialExtTable") == 54u);
	// 反向：SSGI apply 不绑 TLAS（屏幕空间，不追射线）。
	CHECK_FALSE(resolveFragmentBinding("ssgi_apply.frag.slang", "g_tlas").has_value());
}

TEST_CASE("覆盖锚点：fragment 表恰好是管线名单的镜像") {
	const auto shaders = fragmentShaderNames();
	REQUIRE(shaders.size() == 3u);  // 摘掉一枚 shader 就红（3 → 2）
	CHECK(shaders[0] == "gtao_upsample.frag.slang");
	CHECK(shaders[1] == "rtao.frag.slang");
	CHECK(shaders[2] == "ssgi_apply.frag.slang");

	// 15 = 4 枚自有 binding（4/5/6/7）+ 11 枚 scene 段（22/27/28/29/30/31/32/35/56/73/74）。
	// 条数锚的靶 = 判别子坏掉（push constant 也收进来 / 非 table-slot 被过滤掉）或多收少收。
	CHECK(fragmentBindings("rtao.frag.slang").size() == 15u);
	CHECK(fragmentBindings("gtao_upsample.frag.slang").size() == 15u);
	// ssgi_apply 额外 import scene_tables(5) + pbr(11 条 scene 段以外的 lights/specular_field)：
	// 36 = 9 自有 + 27 声明面（scene 11 + scene_tables 4 张表 + lights 2
	// [lightArray 24 + diTileLightBuffer 81] + specular_field 6 + material 扩展表已在 scene_tables
	// 记 54 + static_point_shadow 3 [82/83/84]）。
	CHECK(fragmentBindings("ssgi_apply.frag.slang").size() == 36u);
	// 阶段 2 批 2A：pbr 经 import static_point_shadow 带出图集/采样器/元数据三枚（与源码逐行同号）。
	CHECK(resolveFragmentBinding("ssgi_apply.frag.slang", "staticPointShadowAtlas") == 82u);
	CHECK(resolveFragmentBinding("ssgi_apply.frag.slang", "staticPointShadowSampler") == 83u);
	CHECK(resolveFragmentBinding("ssgi_apply.frag.slang", "staticPointShadowMeta") == 84u);

	// 表里没有的 shader = 空 span（调用方负责报错并列出名单），不是抛。
	CHECK(fragmentBindings("nope.frag.slang").empty());
}

TEST_CASE("与 compute 表同 TU 共存不二义（命名族判据）") {
	// 本 TU 同时 import 两个生成模块：若两族 export 同名实体，这里**编译失败**。
	// 同一个 "g_tlas" 在两枚 shader 里号不同（探针 0 / RTAO 7）⟹ 表必须按 shader 分开。
	CHECK(resolveComputeBinding("rtgi_probe.comp.slang", "g_tlas") == 0u);
	CHECK(resolveFragmentBinding("rtao.frag.slang", "g_tlas") == 7u);
}

TEST_CASE("消费点吃生成物（源树对账）：addRtaoEntry 里没有手抄 binding 号") {
	// KDX_MODULE_SRC_DIR = <repo>/kdx（tests/CMakeLists.txt 定义；先例 = test_env_sh_band_gain）。
	const std::string src =
		stripComments(readText(fs::path{ KDX_MODULE_SRC_DIR } / "frame/shader_registry_fullscreen.cppm"));
	REQUIRE(src.size() > 10000u);  // 先自证读到了整份文件（否则下面的"零命中"是假绿）

	// 截 addRtaoEntry 函数体 = 签名 → 下一条顶层函数（"uint32_t ShaderRegistry::"）。
	const size_t begin = src.find("uint32_t ShaderRegistry::addRtaoEntry");
	REQUIRE(begin != std::string::npos);
	const size_t end = src.find("uint32_t ShaderRegistry::", begin + 1);
	REQUIRE(end != std::string::npos);
	const std::string body = src.substr(begin, end - begin);
	REQUIRE(body.size() > 500u);  // 截空 = 后面全是假绿

	// ① 四条 binding 全部经查表：一条数一次（少一条 = 有人又手抄了一个号）。
	// 计数用小写开头的 `fragmentBinding("`（= 本地查表 lambda 的调用）；`resolveFragmentBinding(`
	// 只在 lambda 体内出现一次（查表点唯一，不散落在四条上）。
	CHECK(countOf(body, "fragmentBinding(\"") == 4u);
	CHECK(countOf(body, "resolveFragmentBinding(") == 1u);
	// ② 查的名字就是 shader 里声明的四个变量名（打错 = 构造期抛，这里先红）。
	for (const auto* name : { "depthTex", "pointSampler", "normalTex", "g_tlas" })
		CHECK(countOf(body, std::string{ "\"" } + name + "\"") == 1u);
	// ③ shader 身份从 spec 的 SPV 路径派生，不再抄一份 "rtao.frag.slang" 字面量。
	CHECK(countOf(body, "computeShaderKey(spec->fragSpv)") == 1u);

	// ④ 🔴 本用例的靶：`.binding = ` 后面必须是表达式，不许是数字字面量。
	// 手抄号是这条通道原来的形态；任何一个数字回来就红。
	constexpr std::string_view kAssign = ".binding = ";
	for (size_t at = body.find(kAssign); at != std::string::npos; at = body.find(kAssign, at + 1)) {
		const char next = body[at + kAssign.size()];
		const bool isDigit = next >= '0' && next <= '9';
		INFO("手抄 binding 号回来了：", body.substr(at, 24));
		CHECK_FALSE(isDigit);
	}
}

}  // namespace Knodax
