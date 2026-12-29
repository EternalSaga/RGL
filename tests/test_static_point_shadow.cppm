module;
/**
 * test_static_point_shadow —— 《光栅直接光计划》阶段 2 批 2A 的纯 CPU 判据：
 * 静态点光八面体阴影图集的纯数学 + 持久化缓存层 + 契约 struct。
 *
 * ## 被测面
 *   ① 八面体编解码（`staticPointOctEncode`/`staticPointOctDecode`）：6 轴向 + 8 卦限对角极点 +
 *      球面均匀网格往返误差 < 1e-5；输出 `uv ∈ [0,1]²`；解码方向单位长；零向量安全归一化；
 *   ② `selectStaticPointShadowLights`：静态点光按 `Light::index` 升序分配连续 layer；
 *      动态点光 / 定向光 / 零范围 / 零光强 / 黑灯严格 `layer = -1`；`meta` 大小 =
 *      `max(灯数, maxIndex+1)`；位置相对原点收窄；`normalBias` 夹取；
 *   ③ 缓存键（`computeStaticPointShadowCacheKey`）：同输入同键；改 `staticGeomHash` / 灯位置 /
 *      `range` / `ownerSlot` / `atlasRes` 任一均改变键；
 *   ④ 磁盘缓存（系统临时目录下的 `test_sps_cache_*` 夹具）：保存命中逐元素一致；缺失 `MissMissing`；
 *      篡改 payload 1 字节 → `RejectedCorrupt` 且坏文件已删除；换 key → `RejectedMismatch`
 *      且旧文件已清理；头版本/头长等损坏同样拒绝并删除；
 *   ⑤ 契约：`StaticPointShadowEntry` 16B 逐字段偏移、`StaticPointShadowMetaCpu` 16B、常量。
 *
 * ## 期望值出处（不抄被测码）
 *   - 八面体公式 = Cigolle 2014 标准单位八面体（docs/raster_di_plan.md 阶段 2 任务书逐式）；
 *     轴向已知值（+Z→(0.5,0.5)、+X→(1,0.5)、−Z→(1,1)）由闭式手算；
 *   - 选灯过滤/分层/偏置 = `docs/raster_di_plan.md` §3.2 与任务书；
 *   - 文件头 48B = 8+4+4+8+4+4+8+8 手算；payload 字节 = `layerCount × atlasRes² × 2`；
 *   - 默认 256²×2 = 131072 B = 128 KB 手算。
 *
 * ## 🔴 变异红线声明（哪个变异让我红）
 *   M1 编码负 z 半区折错（用改写后的 p.x 计算 p.y / 不乘 signNotZero / 忘归一化）→
 *      轴向已知点、球面往返与卦限极点用例红；
 *   M2 解码 `t = max(-n.z, 0)` 的符号/夹取写错 → 球面往返与 uv 网格归一化用例红；
 *   M3 `selectStaticPointShadowLights` 漏掉 mobility/type/range/color/intensity 任一过滤条件、
 *      不按 index 排序或 layer 不连续 → 选灯反向用例 / 分层连续性用例红；
 *   M4 `normalBias` 不夹取（直接 `range*0.003`）→ 小/大 range 两条边界用例红；
 *   M5 缓存键漏折叠任一字段（position/range/radius/ownerSlot/atlasRes/staticGeomHash）→
 *      对应敏感度用例红；
 *   M6 保存/读取的 48B 头偏移错、payload 校验和不算/不比对、损坏/不匹配后不删文件 →
 *      磁盘缓存命中往返 / 篡改 payload 拒绝并删除 / 换 key 拒绝并清理用例红。
 */
#include <cmath>
#include <cstddef>
#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

export module test_static_point_shadow;

import kdxstd;
import kdxglm;
import scene_context;
import static_point_shadow_math;
import static_point_shadow_types_generated;

namespace Knodax {
namespace {

/** 临时缓存目录（构造创建、析构递归删除；tag 全局唯一，目录落在 /tmp/opencode）。 */
class TempCacheDir {
  public:
	explicit TempCacheDir(std::string_view tag)
	: path_("/tmp/opencode/test_sps_cache_" + std::string(tag)) {
		std::error_code ec;
		std::filesystem::remove_all(path_, ec);
		std::filesystem::create_directories(path_, ec);
	}
	TempCacheDir(const TempCacheDir&) = delete;
	TempCacheDir& operator=(const TempCacheDir&) = delete;
	~TempCacheDir() {
		std::error_code ec;
		std::filesystem::remove_all(path_, ec);
	}
	const std::filesystem::path& path() const { return path_; }
	std::filesystem::path file(std::string_view name) const {
		return path_ / std::string(name);
	}

  private:
	std::filesystem::path path_;
};

/** 整读小文件（读失败 = 空）；判据用，不是被测机制。 */
std::vector<uint8_t> readBytes(const std::filesystem::path& path) {
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in.is_open())
		return {};
	const std::streamoff size = in.tellg();
	if (size < 0)
		return {};
	std::vector<uint8_t> bytes(static_cast<size_t>(size));
	in.seekg(0);
	if (size > 0)
		in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
	return bytes;
}

/** 用给定字节重写文件（篡改用例的落盘锚）。 */
void writeBytes(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out.write(reinterpret_cast<const char*>(bytes.data()),
		static_cast<std::streamsize>(bytes.size()));
}

/** 构造一盏默认合法的静态点光（用例按需改字段）。 */
Light makePointLight(uint32_t index, glm::dvec3 pos, float range) {
	Light l;
	l.index = index;
	l.type = 1u;
	l.position = pos;
	l.range = range;
	l.color = glm::vec3(1.0f, 1.0f, 1.0f);
	l.intensity = 3.0f;
	l.mobility = LightMobility::Static;
	return l;
}

/** 一条静态点光信息（缓存键灵敏度用基线）。 */
StaticPointShadowLightInfo makeInfo() {
	StaticPointShadowLightInfo info;
	info.lightIndex = 3u;
	info.position = glm::vec3(1.5f, 2.25f, -0.75f);
	info.range = 8.0f;
	info.radius = 0.25f;
	info.ownerSlot = 7;
	return info;
}

}  // namespace

TEST_CASE("静态点光契约与常量：16B 布局 / magic / 默认图集 128KB") {
	CHECK(kStaticPointShadowDefaultRes == 256u);
	CHECK(kStaticPointShadowFormatVersion == 1u);
	CHECK(kStaticPointShadowBakerVersion == 1u);
	CHECK(std::string_view(kStaticPointShadowMagic, 8) == "KDXSPS01");
	// 256×256 × uint16 = 131072 B = 128 KB（手算）。
	CHECK(static_cast<uint64_t>(kStaticPointShadowDefaultRes) * kStaticPointShadowDefaultRes * 2u
		== 131072u);

	CHECK(sizeof(StaticPointShadowMetaCpu) == 16u);
	CHECK(sizeof(StaticPointShadowEntry) == 16u);
	CHECK(offsetof(StaticPointShadowEntry, layer) == 0u);
	CHECK(offsetof(StaticPointShadowEntry, normalBias) == 4u);
	CHECK(offsetof(StaticPointShadowEntry, invRange) == 8u);
	CHECK(offsetof(StaticPointShadowEntry, atlasRes) == 12u);
	// 烘焙输出打包深度字（binding 1 的 RWStructuredBuffer 元素；R4 stride 对账锚）。
	CHECK(sizeof(StaticPointShadowPackedWord) == 4u);
	CHECK(offsetof(StaticPointShadowPackedWord, packed) == 0u);
}

TEST_CASE("八面体编解码：轴向已知点 + 球面均匀网格 + 八卦限极点 + 零向量") {
	// 轴向已知点（闭式手算）。
	auto checkUv = [](glm::vec3 dir, glm::vec2 want) {
		const glm::vec2 uv = staticPointOctEncode(dir);
		CHECK(uv.x == doctest::Approx(want.x).epsilon(1e-6));
		CHECK(uv.y == doctest::Approx(want.y).epsilon(1e-6));
	};
	checkUv(glm::vec3(0.0f, 0.0f, 1.0f), glm::vec2(0.5f, 0.5f));
	checkUv(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec2(1.0f, 0.5f));
	checkUv(glm::vec3(-1.0f, 0.0f, 0.0f), glm::vec2(0.0f, 0.5f));
	checkUv(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec2(0.5f, 1.0f));
	checkUv(glm::vec3(0.0f, -1.0f, 0.0f), glm::vec2(0.5f, 0.0f));
	checkUv(glm::vec3(0.0f, 0.0f, -1.0f), glm::vec2(1.0f, 1.0f));

	// 6 轴往返 + 8 卦限对角极点往返。
	const float r3 = 1.0f / std::sqrt(3.0f);
	const std::vector<glm::vec3> dirs = {
		{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1},
		{r3, r3, r3}, {r3, r3, -r3}, {r3, -r3, r3}, {r3, -r3, -r3},
		{-r3, r3, r3}, {-r3, r3, -r3}, {-r3, -r3, r3}, {-r3, -r3, -r3}};
	for (const glm::vec3& d : dirs) {
		const glm::vec2 uv = staticPointOctEncode(d);
		CHECK(uv.x >= 0.0f);
		CHECK(uv.x <= 1.0f);
		CHECK(uv.y >= 0.0f);
		CHECK(uv.y <= 1.0f);
		const glm::vec3 back = staticPointOctDecode(uv);
		CHECK(glm::length(back) == doctest::Approx(1.0f).epsilon(1e-5));
		CHECK(glm::length(back - d) < 1e-5f);
	}

	// 球面均匀网格（含赤道/极区）：往返误差 < 1e-5，输出 uv ∈ [0,1]²。
	for (int i = 0; i <= 24; ++i) {
		const float theta = 3.14159265358979323846f * static_cast<float>(i) / 24.0f;
		const float st = std::sin(theta);
		const float ct = std::cos(theta);
		for (int j = 0; j < 48; ++j) {
			const float phi = 2.0f * 3.14159265358979323846f * static_cast<float>(j) / 48.0f;
			const glm::vec3 d(st * std::cos(phi), ct, st * std::sin(phi));
			const glm::vec2 uv = staticPointOctEncode(d);
			CHECK(uv.x >= 0.0f);
			CHECK(uv.x <= 1.0f);
			CHECK(uv.y >= 0.0f);
			CHECK(uv.y <= 1.0f);
			const glm::vec3 back = staticPointOctDecode(uv);
			CHECK(glm::length(back) == doctest::Approx(1.0f).epsilon(1e-5));
			CHECK(glm::length(back - d) < 1e-5f);
		}
	}

	// 解码覆盖整个 uv 网格：方向必须单位长且有限。
	for (int iy = 0; iy <= 8; ++iy)
		for (int ix = 0; ix <= 8; ++ix) {
			const glm::vec2 uv(static_cast<float>(ix) / 8.0f, static_cast<float>(iy) / 8.0f);
			const glm::vec3 d = staticPointOctDecode(uv);
			CHECK(std::isfinite(d.x));
			CHECK(std::isfinite(d.y));
			CHECK(std::isfinite(d.z));
			CHECK(glm::length(d) == doctest::Approx(1.0f).epsilon(1e-5));
		}

	// 零向量安全归一化：回落 +Z，不回 NaN/除零。
	const glm::vec2 uv0 = staticPointOctEncode(glm::vec3(0.0f));
	CHECK(uv0.x == doctest::Approx(0.5f).epsilon(1e-6));
	CHECK(uv0.y == doctest::Approx(0.5f).epsilon(1e-6));
}

TEST_CASE("selectStaticPointShadowLights：严格过滤、按 index 升序连续分层、meta 与偏置") {
	constexpr glm::dvec3 kOrigin{10.0, 0.0, 20.0};
	std::vector<Light> lights;
	// index 0：静态点光（合法）
	lights.push_back(makePointLight(0u, {11.0, 2.0, 21.0}, 8.0f));
	lights.back().radius = 0.2f;
	lights.back().ownerSlot = 5;
	// index 1：动态点光（严格跳过）
	lights.push_back(makePointLight(1u, {12.0, 3.0, 22.0}, 8.0f));
	lights.back().mobility = LightMobility::Dynamic;
	// index 2：定向光（type=0，跳过）
	lights.push_back(makePointLight(2u, {13.0, 4.0, 23.0}, 8.0f));
	lights.back().type = 0u;
	// index 3：零 range（跳过）
	lights.push_back(makePointLight(3u, {14.0, 5.0, 24.0}, 0.0f));
	// index 4：黑灯（跳过）
	lights.push_back(makePointLight(4u, {15.0, 6.0, 25.0}, 8.0f));
	lights.back().color = glm::vec3(0.0f);
	// index 5：零光强（跳过）
	lights.push_back(makePointLight(5u, {16.0, 7.0, 26.0}, 8.0f));
	lights.back().intensity = 0.0f;
	// index 6：静态点光（合法，range=2 → normalBias 下限 0.015）
	lights.push_back(makePointLight(6u, {17.0, 8.0, 27.0}, 2.0f));
	// index 7：静态点光（合法，range=100 → normalBias 上限 0.08）
	lights.push_back(makePointLight(7u, {18.0, 9.0, 28.0}, 100.0f));

	// 乱序输入：稳定按 lightIndex 升序分配 layer。
	std::vector<Light> shuffled{lights[7], lights[2], lights[0], lights[6], lights[1],
		lights[3], lights[4], lights[5]};
	const StaticPointShadowSelection sel = selectStaticPointShadowLights(shuffled, kOrigin, 256u);
	REQUIRE(sel.lights.size() == 3u);
	REQUIRE(sel.meta.size() == 8u);
	// layer = 0/1/2 连续，且按 lightIndex 升序（0,6,7）。
	CHECK(sel.lights[0].lightIndex == 0u);
	CHECK(sel.lights[1].lightIndex == 6u);
	CHECK(sel.lights[2].lightIndex == 7u);
	CHECK(sel.meta[0].layer == 0);
	CHECK(sel.meta[6].layer == 1);
	CHECK(sel.meta[7].layer == 2);
	// 位置相对原点收窄（10,0,20 减掉）。
	CHECK(sel.lights[0].position.x == doctest::Approx(1.0f));
	CHECK(sel.lights[0].position.y == doctest::Approx(2.0f));
	CHECK(sel.lights[0].position.z == doctest::Approx(1.0f));
	CHECK(sel.lights[0].range == doctest::Approx(8.0f));
	CHECK(sel.lights[0].radius == doctest::Approx(0.2f));
	CHECK(sel.lights[0].ownerSlot == 5);
	// 元数据：normalBias 中段/下限/上限 + invRange + atlasRes。
	CHECK(sel.meta[0].normalBias == doctest::Approx(0.024f));
	CHECK(sel.meta[0].invRange == doctest::Approx(0.125f));
	CHECK(sel.meta[0].atlasRes == doctest::Approx(256.0f));
	CHECK(sel.meta[6].normalBias == doctest::Approx(0.015f));
	CHECK(sel.meta[7].normalBias == doctest::Approx(0.08f));
	CHECK(sel.meta[6].atlasRes == doctest::Approx(256.0f));
	// 被过滤的槽严格 layer = -1 且其余元数据为默认零。
	for (uint32_t idx : {1u, 2u, 3u, 4u, 5u}) {
		CHECK(sel.meta[idx].layer == -1);
		CHECK(sel.meta[idx].normalBias == 0.0f);
		CHECK(sel.meta[idx].invRange == 0.0f);
		CHECK(sel.meta[idx].atlasRes == 0.0f);
	}
	// 自定义 atlasRes 透传。
	const StaticPointShadowSelection sel128 = selectStaticPointShadowLights(lights, kOrigin, 128u);
	REQUIRE(sel128.lights.size() == 3u);
	CHECK(sel128.meta[0].atlasRes == doctest::Approx(128.0f));

	// 空输入 / 非连续 maxIndex：meta 大小 = maxIndex+1。
	const StaticPointShadowSelection empty = selectStaticPointShadowLights(
		std::span<const Light>{}, kOrigin, 256u);
	CHECK(empty.lights.empty());
	CHECK(empty.meta.empty());
	std::vector<Light> sparse{makePointLight(10u, {1.0, 0.0, 0.0}, 8.0f)};
	const StaticPointShadowSelection sparseSel = selectStaticPointShadowLights(sparse, kOrigin, 256u);
	REQUIRE(sparseSel.meta.size() == 11u);
	CHECK(sparseSel.meta[10].layer == 0);
	CHECK(sparseSel.meta[0].layer == -1);
}

TEST_CASE("computeStaticPointShadowCacheKey：确定性 + 每一项输入敏感") {
	const StaticPointShadowLightInfo base = makeInfo();
	const std::vector<StaticPointShadowLightInfo> one{base};
	const uint64_t kBase = computeStaticPointShadowCacheKey(0x12345678u, one, 256u);
	CHECK(computeStaticPointShadowCacheKey(0x12345678u, one, 256u) == kBase);
	CHECK(computeStaticPointShadowCacheKey(0x12345679u, one, 256u) != kBase);
	CHECK(computeStaticPointShadowCacheKey(0x12345678u, one, 128u) != kBase);

	auto mutated = [&](auto mutate) {
		StaticPointShadowLightInfo m = base;
		mutate(m);
		const std::vector<StaticPointShadowLightInfo> arr{m};
		return computeStaticPointShadowCacheKey(0x12345678u, arr, 256u);
	};
	CHECK(mutated([](StaticPointShadowLightInfo& m) { m.position.x += 0.01f; }) != kBase);
	CHECK(mutated([](StaticPointShadowLightInfo& m) { m.position.y += 0.01f; }) != kBase);
	CHECK(mutated([](StaticPointShadowLightInfo& m) { m.position.z += 0.01f; }) != kBase);
	CHECK(mutated([](StaticPointShadowLightInfo& m) { m.range = 9.0f; }) != kBase);
	CHECK(mutated([](StaticPointShadowLightInfo& m) { m.radius = 0.5f; }) != kBase);
	CHECK(mutated([](StaticPointShadowLightInfo& m) { m.ownerSlot = 8; }) != kBase);
	CHECK(mutated([](StaticPointShadowLightInfo& m) { m.lightIndex = 4u; }) != kBase);
	// 灯数量也入键。
	CHECK(computeStaticPointShadowCacheKey(0x12345678u, {}, 256u) != kBase);
}

TEST_CASE("磁盘缓存：原子写/命中往返/缺失/篡改拒绝并删除/换 key 拒绝并清理") {
	TempCacheDir dir("roundtrip");
	const std::filesystem::path file = dir.file("sps.bin");
	const uint64_t key = 0xABCDEF0123456789ull;
	const uint32_t layers = 2u;
	const uint32_t res = 4u;
	std::vector<uint16_t> texels(layers * res * res);
	for (size_t i = 0; i < texels.size(); ++i)
		texels[i] = static_cast<uint16_t>(i * 257u + 13u);

	// 缺失文件 → MissMissing（且不创建文件）。
	{
		const auto missing = loadStaticPointShadowCache(file, key, layers, res);
		CHECK(missing.status == StaticPointShadowCacheStatus::MissMissing);
		CHECK(missing.texels.empty());
		CHECK_FALSE(std::filesystem::exists(file));
	}

	// 保存：原子写落盘，文件大小 = 48B 头 + texels×2，magic 落在偏移 0。
	std::string err;
	REQUIRE(saveStaticPointShadowCache(file, key, layers, res, texels, err));
	CHECK(err.empty());
	REQUIRE(std::filesystem::exists(file));
	const std::vector<uint8_t> raw = readBytes(file);
	REQUIRE(raw.size() == 48u + texels.size() * 2u);
	for (size_t i = 0; i < 8u; ++i)
		CHECK(static_cast<char>(raw[i]) == kStaticPointShadowMagic[i]);
	// 小端 payload 首元素 = texels[0] = 13 = 0x000D。
	CHECK(raw[48] == 0x0Du);
	CHECK(raw[49] == 0x00u);

	// 命中：逐元素一致。
	{
		const auto loaded = loadStaticPointShadowCache(file, key, layers, res);
		CHECK(loaded.status == StaticPointShadowCacheStatus::Hit);
		CHECK(loaded.reason.empty());
		REQUIRE(loaded.texels.size() == texels.size());
		for (size_t i = 0; i < texels.size(); ++i)
			CHECK(loaded.texels[i] == texels[i]);
	}

	// 篡改 payload 1 字节 → RejectedCorrupt、reason 非空、坏文件被删除。
	{
		REQUIRE(std::filesystem::exists(file));
		std::vector<uint8_t> tampered = readBytes(file);
		REQUIRE(tampered.size() > 48u + 5u);
		tampered[48u + 5u] ^= 0x5Au;
		writeBytes(file, tampered);
		REQUIRE(readBytes(file) == tampered);  // 锚点自证：确实改到了盘上
		const auto rejected = loadStaticPointShadowCache(file, key, layers, res);
		CHECK(rejected.status == StaticPointShadowCacheStatus::RejectedCorrupt);
		CHECK_FALSE(rejected.reason.empty());
		CHECK(rejected.texels.empty());
		CHECK_FALSE(std::filesystem::exists(file));  // 坏文件当场删除
	}

	// 换 key → RejectedMismatch、reason 非空、旧文件被清理。
	REQUIRE(saveStaticPointShadowCache(file, key, layers, res, texels, err));
	REQUIRE(std::filesystem::exists(file));
	{
		const auto mismatch = loadStaticPointShadowCache(file, key ^ 1u, layers, res);
		CHECK(mismatch.status == StaticPointShadowCacheStatus::RejectedMismatch);
		CHECK_FALSE(mismatch.reason.empty());
		CHECK(mismatch.texels.empty());
		CHECK_FALSE(std::filesystem::exists(file));
	}

	// 图集形状不符 → RejectedMismatch 并清理。
	REQUIRE(saveStaticPointShadowCache(file, key, layers, res, texels, err));
	{
		const auto shape = loadStaticPointShadowCache(file, key, layers, 8u);
		CHECK(shape.status == StaticPointShadowCacheStatus::RejectedMismatch);
		CHECK_FALSE(shape.reason.empty());
		CHECK_FALSE(std::filesystem::exists(file));
	}

	// 版本字节被改 → RejectedCorrupt 并清理。
	REQUIRE(saveStaticPointShadowCache(file, key, layers, res, texels, err));
	{
		std::vector<uint8_t> badVersion = readBytes(file);
		REQUIRE(badVersion.size() >= 48u);
		badVersion[8] ^= 0x01u;
		writeBytes(file, badVersion);
		const auto rejected = loadStaticPointShadowCache(file, key, layers, res);
		CHECK(rejected.status == StaticPointShadowCacheStatus::RejectedCorrupt);
		CHECK_FALSE(rejected.reason.empty());
		CHECK_FALSE(std::filesystem::exists(file));
	}

	// save 拒绝错误的 texel 数量（不落盘）。
	{
		std::vector<uint16_t> shortTexels(texels.begin(), texels.end() - 1);
		std::string saveErr;
		CHECK_FALSE(saveStaticPointShadowCache(dir.file("short.bin"), key, layers, res,
			shortTexels, saveErr));
		CHECK_FALSE(saveErr.empty());
		CHECK_FALSE(std::filesystem::exists(dir.file("short.bin")));
	}
}

}  // namespace Knodax
