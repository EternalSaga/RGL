module;
#include <doctest/doctest.h>
#include <filesystem>  // 临时 lua 落盘（GMF 例外清单成员，先例 test_gi_source）
#include <fstream>
#include <glm/glm.hpp>  // glm::vec4（GpuLight 字段；import 不转出 glm 名字）
#include <sstream>
#include <string>

/**
 * test_restir_di_stage2 —— ReSTIR DI **Stage 2** 的配置与容量契约。
 *
 * 被测对象 = `runtime_config.cppm` 的 `rtgi.di` 键（默认 false；只在门开时分配独立灯 buffer）
 * 与 `lights_schema.lua` 生成物 `GpuLight` stride = 64（容量公式 `diLightBufferBytesFor` 按
 * 场景灯数运行期给出，P2-I I1 起无固定 16 槽）。
 *
 * 🔴 本刀**没有 shader 消费者**（Stage 3 才接 initial sampling），所以没有任何图像判据能
 * 发现本键读错——这条单测就是唯一机器判据。失效形态全都不崩：
 *  · `di` 被静默回落成 false ⟹ Stage 3 门开却没有 buffer；
 *  · `di` 默认变 true ⟹ 门关路径不再零分配（与 denoise 门关构造性保证冲突）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   M1 `readBoolKey(rtgi, "di", cfg.rtgiDi)` 删掉 → 「显式 true 生效」红（默认仍 false）。
 *   M2 成员默认从 false 改 true → 「出厂默认」红。
 *   M3 `diLightBufferBytesFor` 的容量乘子改掉（或仍返回旧固定 16 槽字节）→ 「运行期容量 ×
 *      元素契约」红（本文件与 test_render_list_light 双处）。
 *   M4 `di` 解析写成 `denoise_shape` 分支 → 「不蕴含 restir/denoise」红（true 会把别门带开）。
 * 每条还原后重跑全量基线全绿（防线④）。
 */
export module test_restir_di_stage2;

import kdxstd;
import runtime_config;       // RuntimeConfig / loadRuntimeConfig
import lights_types_generated;  // kGpuLightStride / GpuLight
import vk_resources;         // diLightIdentityHash / diLightBufferBytesFor（纯函数）

namespace Knodax {
namespace {

/** 临时 lua 配置（先例 test_gi_source::TempLua，同路径同纪律）。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("kdx_cfg_" + std::string(tag) + ".lua")) {
		std::ofstream out(path_);
		out << body;
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	[[nodiscard]] std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

/// 仓库根 = `KDX_SHADER_SRC_DIR`（<root>/kdx/shaders）的上两级（与 test_restir_gi 同一个宏来源）。
std::filesystem::path repoRoot() {
	return std::filesystem::path(KDX_SHADER_SRC_DIR).parent_path().parent_path();
}

/// 读仓库内文本文件（读不到 = 空串；调用点用空串兜底断言点名）。
std::string readRepoText(const std::string& rel) {
	std::ifstream in(repoRoot() / rel);
	std::stringstream ss;
	ss << in.rdbuf();
	return ss.str();
}

/// 去 `//` 与块注释（反向锚点必须看代码而不是注释；同 test_restir_gi::stripComments）。
std::string stripComments(const std::string& text) {
	std::string out;
	out.reserve(text.size());
	for (size_t i = 0; i < text.size();) {
		if (text.compare(i, 2, "//") == 0) {
			while (i < text.size() && text[i] != '\n')
				++i;
			continue;
		}
		if (text.compare(i, 2, "/*") == 0) {
			const size_t end = text.find("*/", i + 2);
			i = (end == std::string::npos) ? text.size() : end + 2;
			continue;
		}
		out.push_back(text[i++]);
	}
	return out;
}

}  // namespace

TEST_CASE("rtgi.di：C++ 成员默认 false（门关 = 零分配的地基）") {
	CHECK(RuntimeConfig{}.rtgiDi == false);
}

TEST_CASE("rtgi.di 键：显式 true 生效，且不蕴含 restir / denoise_shape") {
	TempLua f("di_true", "return { rtgi = { di = true } }\n");
	auto r = loadRuntimeConfig(f.pathStr());
	REQUIRE(r.has_value());
	CHECK(r->rtgiDi == true);
	// 独立门：开 DI 不能把别的门一起带开（M4 的红点）。2026-11-19 起 denoise_shape
	// 出厂默认已是 true，所以这里与**空配置基线**比，不写死 false（写死 = 把"默认值"与
	// "DI 键的副作用"两件事混成一件）。
	const RuntimeConfig base{};
	CHECK(r->rtgiDenoiseShape == base.rtgiDenoiseShape);
	CHECK(r->rtgiDenoiseSplitTail == base.rtgiDenoiseSplitTail);
}

TEST_CASE("rtgi.di 键：显式 false / 缺块 / 空 rtgi 块 = false（保默认）") {
	{
		TempLua f("di_false", "return { rtgi = { di = false } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiDi == false);
	}
	{
		TempLua f("di_missing_block", "return { headless = true }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiDi == false);
	}
	{
		TempLua f("di_empty_block", "return { rtgi = {} }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiDi == false);
	}
}

TEST_CASE("diLightBufferBytesFor：运行期容量 × 元素契约（P2-I I1 去固定 16 槽）") {
	CHECK(diLightBufferBytesFor(1u) == sizeof(GpuLight) * 1u);
	CHECK(diLightBufferBytesFor(1u) == 64u);
	CHECK(diLightBufferBytesFor(12u) == 768u);
	CHECK(diLightBufferBytesFor(16u) == 1024u);
	CHECK(diLightBufferBytesFor(32u) == 2048u);
	CHECK(diLightBufferBytesFor(32u) == sizeof(GpuLight) * 32u);
}

TEST_CASE("DI 灯身份 hash：位置/方向不入 hash；颜色/范围/类型/count/顺序入 hash") {
	// 被测 = `diLightIdentityHash`（Stage 4c-2 的纯函数，零设备）。
	//
	// ## 变异红线声明（哪个变异让我红）
	//   M1 把 `position` 加回 hash（例如 `mix(&l.position, ...)`）→ 「只改位置 hash 相同」红。
	//  （旧实现整块 1024B 含 position/direction，实测一次抓图误触发 4 次历史重置。）
	//   M2 把 `count` 从 hash 里去掉 → 「空数组 ≠ 一盏全零灯」红。
	//   M3 去掉 `params.y`（类型）或 `params.x`（范围）→ 对应反向条目红。
	//   M4 去掉 `color` → 「只改颜色 hash 不同」与「交换两盏灯」两条红。
	const auto makePair = [] {
		std::array<GpuLight, 2> l{};
		l[0].color = glm::vec4(1.0f, 0.5f, 0.25f, 0.0f);
		l[0].position = glm::vec4(1.0f, 2.0f, 3.0f, 0.0f);
		l[0].direction = glm::vec4(0.0f, -1.0f, 0.0f, 0.0f);
		l[0].params = glm::vec4(10.0f, 1.0f, 0.0f, 0.0f);
		l[1].color = glm::vec4(0.25f, 0.5f, 1.0f, 0.0f);
		l[1].position = glm::vec4(-4.0f, 0.5f, 2.0f, 0.0f);
		l[1].direction = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
		l[1].params = glm::vec4(5.0f, 1.0f, 0.0f, 0.0f);  // type 1 = point
		return l;
	};

	const std::array<GpuLight, 2> base = makePair();
	const uint32_t baseHash = diLightIdentityHash(base, 2u);
	CHECK(baseHash != 0u);

	// ── 阳性锚点（本轮修复的那一条）：只改 position（模拟 RenderOrigin snap）→ 同 hash ──
	{
		auto snapped = base;
		snapped[0].position.x += 3.5f;
		snapped[1].position.z -= 7.25f;
		CHECK(diLightIdentityHash(snapped, 2u) == baseHash);
	}
	// 只改 direction（太阳动画）→ 同 hash（方向不改变"索引 → 哪一盏灯"）。
	{
		auto rotated = base;
		rotated[0].direction = glm::vec4(0.6f, -0.8f, 0.0f, 0.0f);
		CHECK(diLightIdentityHash(rotated, 2u) == baseHash);
	}
	// ── 反向锚点：身份字段变了就必须变 ──
	{
		auto c = base;
		c[0].color = glm::vec4(0.9f, 0.1f, 0.1f, 0.0f);
		CHECK(diLightIdentityHash(c, 2u) != baseHash);
	}
	{
		auto r = base;
		r[1].params.x = 25.0f;  // 范围
		CHECK(diLightIdentityHash(r, 2u) != baseHash);
	}
	{
		auto t = base;
		t[1].params.y = 0.0f;  // 类型（1 point → 0 directional）
		CHECK(diLightIdentityHash(t, 2u) != baseHash);
	}
	{
		// 交换两盏颜色不同的灯：同一组灯、索引语义变了 ⟹ hash 必须变。
		auto swapped = base;
		std::swap(swapped[0].color, swapped[1].color);
		std::swap(swapped[0].params, swapped[1].params);
		CHECK(diLightIdentityHash(swapped, 2u) != baseHash);
	}
	{
		// count 进 hash：尾部补一盏全零灯（count=3）≠ 原来那两盏；只看前两盏则仍相同。
		std::array<GpuLight, 3> three{};
		three[0] = base[0];
		three[1] = base[1];
		CHECK(diLightIdentityHash(three, 2u) == baseHash);
		CHECK(diLightIdentityHash(three, 3u) != baseHash);
		CHECK(diLightIdentityHash(three, 1u) != baseHash);
	}
	// ── count 的边界：空数组 ≠ 一盏全零灯（M2 的红点）。──
	{
		const std::array<GpuLight, 1> zero{};
		const uint32_t zeroOne = diLightIdentityHash(zero, 1u);
		const uint32_t empty = diLightIdentityHash(zero, 0u);
		CHECK(empty != zeroOne);
		// 稳定值：同输入两次调用恒等（纯函数、无随机源）。
		CHECK(diLightIdentityHash(zero, 0u) == empty);
		CHECK(diLightIdentityHash(zero, 1u) == zeroOne);
	}
}

TEST_CASE("rtgi.di 的非默认档：di_pairwise 默认 false、不蕴含 rtgi.di；di_visibility_shortcut 已删除") {
	// Stage 4c-3b：pairwise 是**标准默认档 = false**（Basic），不是 scope cut。
	// 变异红线：默认改成 true → 本用例第一条红；`readBoolKey` 漏一行 → 显式 true 那条红；
	// 把键接到 `rtgi.di` 的解析上 → 「不蕴含」那条红。
	//
	// 🔴 2026-11-13：`rtgi.di_visibility_shortcut` 随可见性复用整套下线（判决 = scope cut，
	// 规格 §9 第 31 行）。反向锚点 = 键表 / trace.read / 成员名一个都不许回来。
	CHECK(RuntimeConfig{}.rtgiDiPairwise == false);
	{
		TempLua f("di_pairwise_true", "return { rtgi = { di_pairwise = true } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiDiPairwise == true);
		// 🔴 键只选 mode，不把 DI 子系统门带开（denoise_shape 的出厂默认 2026-11-19 起 = true，
		// 所以与空配置基线比，不写死 false）。
		CHECK(r->rtgiDi == false);
		const RuntimeConfig base{};
		CHECK(r->rtgiDenoiseShape == base.rtgiDenoiseShape);
	}
	{
		TempLua f("di_only", "return { rtgi = { di = true } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiDi == true);
		CHECK(r->rtgiDiPairwise == false);
	}
	// ── 反向锚点：已删除的键/成员不许回来（名字在源码里 `== npos`）──
	const std::string keys = stripComments(readRepoText("kdx/base/runtime_config_keys.cppm"));
	const std::string impl = stripComments(readRepoText("kdx/base/runtime_config_impl.cppm"));
	const std::string cfg = stripComments(readRepoText("kdx/base/runtime_config.cppm"));
	CHECK_MESSAGE(!keys.empty(), "读不到 runtime_config_keys.cppm");
	CHECK_MESSAGE(!impl.empty(), "读不到 runtime_config_impl.cppm");
	CHECK_MESSAGE(!cfg.empty(), "读不到 runtime_config.cppm");
	CHECK(keys.find("rtgi.di_visibility_shortcut\"") == std::string::npos);
	CHECK(impl.find("di_visibility_shortcut") == std::string::npos);
	CHECK(impl.find("rtgiDiVisibilityShortcut") == std::string::npos);
	CHECK(cfg.find("rtgiDiVisibilityShortcut") == std::string::npos);
}

TEST_CASE("rtgi.di_raytraced 默认 false、只选 mode 不蕴含 rtgi.di；与 di_pairwise 的互斥在装配层") {
	// C2b：temporal/spatial 共用的非默认档。变异红线：默认改成 true → 第一条红；
	// `readBoolKey` 漏一行 → 显式 true 那条红；把键接到 `rtgi.di` 解析上 → 「不蕴含」红。
	CHECK(RuntimeConfig{}.rtgiDiRaytraced == false);
	{
		TempLua f("di_raytraced_true", "return { rtgi = { di_raytraced = true } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiDiRaytraced == true);
		CHECK(r->rtgiDi == false);  // 只选 mode
		CHECK(r->rtgiDiPairwise == false);  // 互斥是装配层的启动判据，配置解析层各读各的
		const RuntimeConfig base{};
		CHECK(r->rtgiDynamicTlas == base.rtgiDynamicTlas);
	}
	{
		TempLua f("di_only", "return { rtgi = { di = true } }\n");
		auto r = loadRuntimeConfig(f.pathStr());
		REQUIRE(r.has_value());
		CHECK(r->rtgiDi == true);
		CHECK(r->rtgiDiRaytraced == false);
	}
	// 键表/trace.read/成员三处都在（缺一处 = 配置静默不生效）。
	const std::string keys = stripComments(readRepoText("kdx/base/runtime_config_keys.cppm"));
	const std::string impl = stripComments(readRepoText("kdx/base/runtime_config_impl.cppm"));
	const std::string cfg = stripComments(readRepoText("kdx/base/runtime_config.cppm"));
	CHECK(keys.find("rtgi.di_raytraced\"") != std::string::npos);
	CHECK(impl.find("di_raytraced") != std::string::npos);
	CHECK(cfg.find("rtgiDiRaytraced") != std::string::npos);
}

TEST_CASE("DI 灯 buffer 元素契约：GpuLight 64B（容量由场景灯数运行期决定）") {
	CHECK(kGpuLightStride == 64u);
	CHECK(sizeof(GpuLight) == 64u);
	CHECK(sizeof(GpuLight) == kGpuLightStride);
	CHECK(diLightBufferBytesFor(33u) == sizeof(GpuLight) * 33u);
}

}  // namespace Knodax
