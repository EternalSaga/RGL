module;
#include <doctest/doctest.h>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <glm/glm.hpp>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>
#include <vector>

/**
 * test_rtgi_cache —— W-C4 RTGI 网格烘焙持久磁盘缓存（`rtgi_bake` 的 :cache/:cache_disk 分区）
 * 的纯 CPU 判据（零设备，`just test` 毫秒级）。
 *
 * ## 被测对象
 * 键序列化/分组哈希（`rtgiGridCacheKey`）、payload 头/校验和/原子落盘（`rtgiGridCacheStore` /
 * `Load`）、旁路决策（`rtgiGridCachePlan`）、以及缓存命中路径的源树契约（命中仍 prepare/create
 * images/upload/copy 并跳过 bakeOnce/修正轮/诊断 dump；gate 强制 `KDX_RTGI_CACHE=0`）。
 *
 * ## 期望值出处（独立于被测实现）
 *  - FNV-1a 64 公开向量：`"abc"` = `0xe71fa2190541574b`（FNV 规范 / 标准向量），空串 = 偏移基准；
 *  - 键 golden：按声明的小端逐字段序列化契约，用独立 Python 参考脚本一次算出 15 组哈希与总键
 *    （不调被测码）；组偏移/版本常量同样钉在契约上；
 *  - 头部偏移（magic@0/版本@8/头长@12/keyHash@16/payloadBytes@24/payloadHash@32/形状@40../
 *    groups@72）来自 `rtgi_bake.cppm` 的磁盘契约，测试用自己的一份 poke/read，不 import 实现。
 *
 * ## 变异红线声明（哪条用例会红；答不出 = 摆设）
 *  - 键漏掉任一组（如删 Lights 组）→「每个输入组变化换键」的该组断言红；
 *  - 把 vertexAddress/tlasAddress 等设备地址写进键 →「设备地址不改键」红；
 *  - 去掉格式/烘焙版本入键 → 版本变更断言红；
 *  - 不核 payload 校验和 →「payload 翻一字节」红；
 *  - 不核头部键/组哈希 →「文件改错名」红；
 *  - 不核文件长度/头长 →「截断/多尾/短头」红；
 *  - 拒绝分支不删坏文件 → 每条坏文件用例「必须消失」断言红；
 *  - 写盘不走 tmp+rename / 不覆盖旧条目 → 往返/覆盖/无 tmp 残留断言红；
 *  - 命中分支仍跑 bakeOnce 或省掉 upload/copy/probeLinearFilter/initialized → 源树契约红；
 *  - gate 不设 KDX_RTGI_CACHE=0 或判据认缓存命中行 → gate 源树契约红。
 */
export module test_rtgi_cache;

import kdxstd;
import rtgi_bake;
import lights_types_generated;  // GpuLight（baseInput 的静态灯数组）

using namespace Knodax;
namespace fs = std::filesystem;

namespace {

const char* const kShadersDir = KDX_SHADER_SRC_DIR;

struct TempDir {
	fs::path path;
	TempDir() {
		static int seq = 0;
		path = fs::temp_directory_path()
			/ ("kdx_rtgi_cache_test_" + std::to_string(++seq) + "_"
				+ std::to_string(reinterpret_cast<std::uintptr_t>(this)));
		std::error_code ec;
		fs::remove_all(path, ec);
		fs::create_directories(path, ec);
	}
	~TempDir() {
		std::error_code ec;
		fs::remove_all(path, ec);
	}
};

struct EnvGuard {
	const char* name;
	std::optional<std::string> old;
	explicit EnvGuard(const char* n) : name(n) {
		if (const char* v = std::getenv(n))
			old = std::string(v);
	}
	void set(const char* v) { setenv(name, v, 1); }
	void unset() { unsetenv(name); }
	~EnvGuard() {
		if (old)
			setenv(name, old->c_str(), 1);
		else
			unsetenv(name);
	}
};

RtgiGridCacheKeyMeta baseMeta() {
	return RtgiGridCacheKeyMeta{
		.shaderContentHash = 0x1111111111111111ull,
		.shaderContentSize = 4096u,
		.skyHdrContentHash = 0x2222222222222222ull,
		.skyHdrContentSize = 1000000u,
		.specularProbeShaderHash = 0x3333333333333333ull,
		.specularProbeShaderSize = 5000u,
		.specularBoxShaderHash = 0x4444444444444444ull,
		.specularBoxShaderSize = 6000u,
		.specularPrefilterShaderHash = 0x5555555555555555ull,
		.specularPrefilterShaderSize = 7000u,
		.emissiveShaderContentHash = 0x6666666666666666ull,
		.emissiveShaderContentSize = 8000u,
	};
}

RtgiBakeInput baseInput() {
	RtgiBakeInput in;
	in.tlasAddress = 0x1000u;
	in.tlasSize = 256u;
	in.prevTlasAddress0 = 0x2000u;
	in.prevTlasAddress1 = 0x3000u;
	in.instanceCount = 1u;
	in.instanceColors = {RtgiProbeGridColor{.r = 0.25f, .g = 0.5f, .b = 0.75f, .pad = 0.0f, .diffuseR = 0.25f, .diffuseG = 0.5f, .diffuseB = 0.75f, .specR = 0.04f, .specG = 0.04f, .specB = 0.04f, .roughness = 0.5f, .transmission = 0.0f, .surfaceModel = 0u, .behaviorFlags = 0u, .metallicFactor = 0.25f, .roughnessFactor = 0.5f, .ior = 1.5f, .wetAmount = 0.0f, .wetThickness = 0.0f, .wetAbsorptionR = 0.0f, .wetAbsorptionG = 0.0f, .wetAbsorptionB = 0.0f, .wetIor = 0.0f, .wetRoughness = 0.0f}};
	in.instanceGeometries = {RtgiInstanceGeometry{
		.vertexAddress = 0x1234u,
		.vertexStride = 48u,
		.objectSlot = 0u,
		.vertexCount = 3u,
		.triangleCount = 1u,
		.indexCount = 0u,
		.meshContentKey = 0xfeedfacecafebeefull,
	}};
	glm::mat4 xform{1.0f};
	xform[3][0] = 2.0f;
	xform[3][1] = -1.5f;
	xform[3][2] = 0.5f;
	in.instanceTransforms = {xform};
	in.instanceMasks = {RtgiInstanceMask{
		.textureId = 7u,
		.ormTextureId = 11u,
		.alphaCutoff = 0.5f,
		.isMask = true,
		.alphaBelow = 0.125f,
	}};
	in.maskAlphaMaps = {RtgiMaskAlphaMap{
		.textureId = 7u,
		.width = 2u,
		.height = 1u,
		.alpha = std::vector<uint8_t>{1, 2, 3, 4},
	}};
	in.debugEmitRgbCycle = false;
	in.params = RtgiGridParams{
		.aabbMin = glm::dvec3{1.25, -2.5, 3.0},
		.aabbMax = glm::dvec3{5.5, 6.25, 7.75},
		.resX = 2u,
		.resY = 2u,
		.resZ = 2u,
		.raysPerProbe = 4u,
	};
	in.fieldIterations = 1u;
	in.specularEnabled = true;
	in.specularFaceSize = 16u;
	in.specularMipCount = 5u;
	in.specularRaysPerTexel = 1u;
	in.specularPrefilterSamples = 128u;
	in.specularMaxProbes = 682u;
	in.rtOrigin = glm::dvec3{10.0, 20.0, 30.0};
	in.tMax = 42.0f;
	in.skyHdrPath = "env/test.hdr";
	in.skyNee = true;
	GpuLight l{};
	l.direction = glm::vec4{0.0f, 0.0f, -1.0f, 0.0f};
	l.position = glm::vec4{1.0f, 2.0f, 3.0f, 0.0f};
	l.color = glm::vec4{0.5f, 0.25f, 0.75f, 1.0f};
	l.params = glm::vec4{1.0f, 2.0f, 3.0f, 4.0f};
	in.lights = {l};
	in.sunDirection = glm::vec3{0.0f, -1.0f, 0.0f};
	in.sunColor = glm::vec3{1.0f, 0.9f, 0.8f};
	in.ambient = glm::vec3{0.1f, 0.2f, 0.3f};
	in.envIntensity = 1.5f;
	in.wetBake.tuning.strength = 0.75f;
	in.wetBake.tuning.dark = 0.55f;
	in.wetBake.tuning.roughLo = 0.08f;
	in.wetBake.tuning.roughHi = 0.32f;
	in.wetBake.tuning.rippleAmp = 0.25f;
	in.wetBake.tuning.puddleFreqRadii = 11.0f;
	in.wetBake.ssr.roughFull = 0.18f;
	in.wetBake.ssr.roughCutoff = 0.42f;
	in.wetBake.sceneRadius = 12.5f;
	in.wetBake.wetSceneAnchor = glm::dvec3{1.5, -2.0, 3.25};
	// 方案 A：Emissive 组（开关/scale/range + 逐样本全字段）。
	in.emissiveEnabled = true;
	in.emissiveScale = 3.0f;
	in.emissiveRange = 12.0f;
	in.emissiveSamples = {RtgiEmissiveSample{
		.posX = 1.5f, .posY = 2.5f, .posZ = 3.5f,
		.normalX = 0.0f, .normalY = 1.0f, .normalZ = 0.0f,
		.colorR = 0.75f, .colorG = 0.5f, .colorB = 0.25f,
		.area = 0.5f,
	}};
	return in;
}

std::vector<uint8_t> readBytes(const fs::path& p) {
	std::ifstream in(p, std::ios::binary | std::ios::ate);
	if (!in.is_open())
		return {};
	const auto size = in.tellg();
	std::vector<uint8_t> out(static_cast<size_t>(size));
	if (size > 0) {
		in.seekg(0);
		in.read(reinterpret_cast<char*>(out.data()), size);
	}
	return out;
}

void writeBytes(const fs::path& p, const std::vector<uint8_t>& bytes) {
	std::ofstream out(p, std::ios::binary | std::ios::trunc);
	out.write(reinterpret_cast<const char*>(bytes.data()),
		static_cast<std::streamsize>(bytes.size()));
}

void pokeU32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
	for (uint32_t i = 0; i < 4u; ++i)
		b[off + i] = static_cast<uint8_t>(v >> (8u * i));
}

void pokeU64(std::vector<uint8_t>& b, size_t off, uint64_t v) {
	for (uint32_t i = 0; i < 8u; ++i)
		b[off + i] = static_cast<uint8_t>(v >> (8u * i));
}

std::string readStripped(const fs::path& path) {
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in.good())
		return {};
	const size_t size = static_cast<size_t>(in.tellg());
	in.seekg(0, std::ios::beg);
	std::string all(size, '\0');
	in.read(all.data(), static_cast<long>(size));
	std::string out;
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

std::string functionBody(const std::string& src, std::string_view head) {
	const size_t start = src.find(head);
	if (start == std::string::npos)
		return {};
	const size_t end = src.find("\n}", start);
	if (end == std::string::npos)
		return {};
	return src.substr(start, end - start);
}

size_t countIn(const std::string& text, std::string_view needle) {
	size_t n = 0;
	for (size_t i = 0; (i = text.find(needle, i)) != std::string::npos; i += needle.size())
		++n;
	return n;
}

}  // namespace

TEST_CASE("rtgi grid cache：FNV 字折叠公开向量 + 分块链式等于整段") {
	CHECK(Knodax::kRtgiHashOffsetBasis == 0xcbf29ce484222325ull);
	CHECK(Knodax::kRtgiHashPrime == 0x100000001b3ull);
	const uint8_t abc[] = {'a', 'b', 'c'};
	// 标准 FNV-1a 64 公开向量（<8 字节走逐字节尾路径，与标准一致）。
	CHECK(Knodax::rtgiHashWords(abc, 3, Knodax::kRtgiHashOffsetBasis) == 0xe71fa2190541574bull);
	CHECK(Knodax::rtgiHashWords(nullptr, 0, Knodax::kRtgiHashOffsetBasis)
		== Knodax::kRtgiHashOffsetBasis);
	uint8_t seq[16];
	for (int i = 0; i < 16; ++i)
		seq[i] = static_cast<uint8_t>(i);
	// 期望值由独立 Python FNV 字折叠参考脚本算出（整段 0..15 + 8+8 链式同值）。
	const uint64_t whole = Knodax::rtgiHashWords(seq, 16, Knodax::kRtgiHashOffsetBasis);
	CHECK(whole == 0x715a70c0a4c78455ull);
	CHECK(Knodax::rtgiHashWords(seq + 8, 8, Knodax::rtgiHashWords(seq, 8,
		Knodax::kRtgiHashOffsetBasis)) == whole);
}

TEST_CASE("rtgi grid cache：键 golden 已知答案（15 组哈希 + 总键，独立参考值）") {
	const RtgiBakeInput in = baseInput();
	const auto meta = baseMeta();
	const RtgiGridCacheKey key = Knodax::rtgiGridCacheKey(in, meta);
	// 契约常量：15 组（Emissive=14）、头 200B（72 + 15×8 + 8）、格式 v5 / 烘焙口径 v6。
	CHECK(Knodax::kRtgiGridCacheGroupCount == 15u);
	CHECK(static_cast<uint32_t>(RtgiGridCacheGroup::Emissive) == 14u);
	CHECK(Knodax::kRtgiGridCacheHeaderBytes == 200u);
	CHECK(Knodax::kRtgiGridCacheFormatVersion == 5u);
	CHECK(Knodax::kRtgiGridCacheBakerVersion == 6u);
	const std::array<uint64_t, Knodax::kRtgiGridCacheGroupCount> expected = {
		0x4363ff36d5778497ull, 0x8fa1b107acba600aull, 0x80d4f9142820037dull,
		0x2a572307b4e88e77ull, 0x62644277a605f8a0ull, 0xd6a3e19e68a96bf0ull,
		0xd2aa996d6718bf8cull, 0x0fac5e8e95dd640eull, 0x4a279c42e33533acull,
		0x0ed16860c49f03aaull, 0x675ab06eeec3d79bull, 0xa7403efdc37402a9ull,
		0x65a883287d780b26ull, 0x20c43eae76ae085bull, 0x3d100fe9f1926d64ull,
	};
	for (uint32_t g = 0; g < Knodax::kRtgiGridCacheGroupCount; ++g)
		CHECK(key.groups[g] == expected[g]);
	CHECK(key.hash == 0xed020eee94c8764cull);
	// 稳定性：同输入两次逐位同（无 padding/未初始化字节漂移）。
	const RtgiGridCacheKey again = Knodax::rtgiGridCacheKey(in, meta);
	CHECK(again.hash == key.hash);
	CHECK(again.groups == key.groups);
	// 组名表稳定（miss 日志/测试按名对账）。
	const char* names[] = {"format", "shader", "grid", "bake", "instances",
		"geometry", "masks", "alphaMaps", "lights", "lighting", "sky", "transforms",
		"wet", "specular", "emissive"};
	for (uint32_t g = 0; g < Knodax::kRtgiGridCacheGroupCount; ++g)
		CHECK(Knodax::rtgiGridCacheGroupName(g) == names[g]);
	CHECK(Knodax::rtgiGridCacheGroupName(999u) == "unknown");
}

TEST_CASE("rtgi grid cache：wet 记录映射（48B 标量表）+ strength=0 消融档不共享条目 + double 域锚差") {
	// 阳性锚点：测试侧独立写一遍「WetTuning 六枚 + ssrGate 两枚 + sceneRadius + rtToWetAnchor」
	// 到 RtgiProbeGridWet 的映射，期望值 = baseInput 里手写的字面量（不抄实现）。
	const RtgiBakeInput in = baseInput();
	const RtgiProbeGridWet rec = Knodax::rtgiProbeGridWetRecord(in.wetBake, in.rtOrigin);
	CHECK(rec.strength == 0.75f);
	CHECK(rec.dark == 0.55f);
	CHECK(rec.roughLo == 0.08f);
	CHECK(rec.roughHi == 0.32f);
	CHECK(rec.rippleAmp == 0.25f);
	CHECK(rec.puddleFreqRadii == 11.0f);
	CHECK(rec.ssrGateLo == 0.18f);
	CHECK(rec.ssrGateHi == 0.42f);
	CHECK(rec.sceneRadius == 12.5f);
	// rtToWetAnchor = (rtOrigin − anchor).xz = (10−1.5, 30−3.25) = (8.5, 26.75)。
	CHECK(rec.rtToWetAnchorX == 8.5f);
	CHECK(rec.rtToWetAnchorZ == 26.75f);
	CHECK(rec.pad == 0.0f);
	CHECK(sizeof(RtgiProbeGridWet) == 48u);  // 12×float，4B 对齐零 padding

	// strength=0 是合法消融档，但仍是键的一个值：与出厂档不共享缓存条目（反向：不吃旧烘焙）。
	const auto meta = baseMeta();
	const RtgiGridCacheKey on = Knodax::rtgiGridCacheKey(in, meta);
	RtgiBakeInput off = in;
	off.wetBake.tuning.strength = 0.0f;
	const RtgiGridCacheKey keyOff = Knodax::rtgiGridCacheKey(off, meta);
	CHECK(keyOff.hash != on.hash);
	CHECK(Knodax::rtgiGridCacheChangedGroups(on, keyOff) == std::vector<std::string>{"wet"});
	// 自洽：strength=0 下改其余 WetTuning 参数键**仍变**（键不是「门关就塌成常量」的假条目，
	// 否则 strength=0 的两次不同配置会误命中）。
	RtgiBakeInput off2 = off;
	off2.wetBake.tuning.dark = 0.4f;
	const RtgiGridCacheKey keyOff2 = Knodax::rtgiGridCacheKey(off2, meta);
	CHECK(keyOff2.hash != keyOff.hash);
	CHECK(Knodax::rtgiGridCacheChangedGroups(keyOff, keyOff2) == std::vector<std::string>{"wet"});

	// double 域做差：1e6 工作点上「先收窄再减」会丢掉 0.5/0.75（ULP(1e6)≈0.0625）；
	// 正确路径先 double 做差再收窄 ⟹ 偏移恰 0.5 / 0.75。
	RtgiWetBakeParams far;
	far.wetSceneAnchor = glm::dvec3{1000000.0, 0.0, 2000000.0};
	const RtgiProbeGridWet recFar
		= Knodax::rtgiProbeGridWetRecord(far, glm::dvec3{1000000.5, 0.0, 2000000.75});
	CHECK(recFar.rtToWetAnchorX == 0.5f);
	CHECK(recFar.rtToWetAnchorZ == 0.75f);
}

TEST_CASE("rtgi grid cache：每个输入组变化换键（逐组点名，不串组）") {
	const RtgiBakeInput base = baseInput();
	const auto meta = baseMeta();
	const RtgiGridCacheKey baseKey = Knodax::rtgiGridCacheKey(base, meta);
	const auto expect = [&](const char* what, std::string_view group, const RtgiBakeInput& in) {
		const RtgiGridCacheKey k = Knodax::rtgiGridCacheKey(in, meta);
		CHECK_MESSAGE(k.hash != baseKey.hash, std::string(what));
		const auto changed = Knodax::rtgiGridCacheChangedGroups(baseKey, k);
		CHECK_MESSAGE(changed.size() == 1u, std::string(what));
		if (changed.size() == 1u)
			CHECK_MESSAGE(changed[0] == group, std::string(what));
	};
	const auto inMut = [&](const char* what, std::string_view group, auto&& mutate) {
		RtgiBakeInput in = base;
		mutate(in);
		expect(what, group, in);
	};
	const auto metaMut = [&](const char* what, std::string_view group, auto&& mutate) {
		RtgiGridCacheKeyMeta m = meta;
		mutate(m);
		const RtgiGridCacheKey k = Knodax::rtgiGridCacheKey(base, m);
		CHECK_MESSAGE(k.hash != baseKey.hash, std::string(what));
		const auto changed = Knodax::rtgiGridCacheChangedGroups(baseKey, k);
		CHECK_MESSAGE(changed.size() == 1u, std::string(what));
		if (changed.size() == 1u)
			CHECK_MESSAGE(changed[0] == group, std::string(what));
	};

	// format：格式版本与烘焙版本各自入 format 组。
	{
		const auto k1 = Knodax::rtgiGridCacheKeyWithVersions(base, meta,
			Knodax::kRtgiGridCacheFormatVersion + 1u, Knodax::kRtgiGridCacheBakerVersion);
		const auto k2 = Knodax::rtgiGridCacheKeyWithVersions(base, meta,
			Knodax::kRtgiGridCacheFormatVersion, Knodax::kRtgiGridCacheBakerVersion + 1u);
		for (const auto& k : {k1, k2}) {
			CHECK(k.hash != baseKey.hash);
			CHECK(Knodax::rtgiGridCacheChangedGroups(baseKey, k)
				== std::vector<std::string>{"format"});
		}
	}
	// shader。
	metaMut("shader hash", "shader", [](auto& m) { m.shaderContentHash ^= 1u; });
	metaMut("shader size", "shader", [](auto& m) { m.shaderContentSize += 1u; });
	// grid。
	inMut("grid min.x", "grid", [](RtgiBakeInput& i) { i.params.aabbMin.x += 0.5; });
	inMut("grid max.z", "grid", [](RtgiBakeInput& i) { i.params.aabbMax.z -= 0.25; });
	inMut("grid resX", "grid", [](RtgiBakeInput& i) { i.params.resX = 3u; });
	inMut("grid rays", "grid", [](RtgiBakeInput& i) { i.params.raysPerProbe = 8u; });
	// bake。
	inMut("bake iterations", "bake", [](RtgiBakeInput& i) { i.fieldIterations = 2u; });
	inMut("bake tMax", "bake", [](RtgiBakeInput& i) { i.tMax = 43.0f; });
	inMut("bake skyNee", "bake", [](RtgiBakeInput& i) { i.skyNee = false; });
	inMut("bake debug", "bake", [](RtgiBakeInput& i) { i.debugEmitRgbCycle = true; });
	// instances。
	inMut("instances color", "instances", [](RtgiBakeInput& i) { i.instanceColors[0].r = 0.5f; });
	inMut("instances diffuse", "instances", [](RtgiBakeInput& i) { i.instanceColors[0].diffuseR = 0.75f; });
	inMut("instances metal", "instances", [](RtgiBakeInput& i) { i.instanceColors[0].metallicFactor = 0.75f; });
	inMut("instances ior", "instances", [](RtgiBakeInput& i) { i.instanceColors[0].ior = 1.33f; });
	inMut("instances wet", "instances", [](RtgiBakeInput& i) { i.instanceColors[0].wetAmount = 0.5f; });
	inMut("instances count", "instances", [](RtgiBakeInput& i) { i.instanceCount = 2u; });
	// geometry。
	inMut("geom stride", "geometry", [](RtgiBakeInput& i) { i.instanceGeometries[0].vertexStride = 24u; });
	inMut("geom slot", "geometry", [](RtgiBakeInput& i) { i.instanceGeometries[0].objectSlot = 1u; });
	inMut("geom vcount", "geometry", [](RtgiBakeInput& i) { i.instanceGeometries[0].vertexCount = 6u; });
	inMut("geom tris", "geometry", [](RtgiBakeInput& i) { i.instanceGeometries[0].triangleCount = 2u; });
	inMut("geom icount", "geometry", [](RtgiBakeInput& i) { i.instanceGeometries[0].indexCount = 3u; });
	inMut("geom content", "geometry", [](RtgiBakeInput& i) { i.instanceGeometries[0].meshContentKey ^= 1u; });
	// transforms（TLAS 世界矩阵位置/旋转/尺度）。
	inMut("xform translation", "transforms", [](RtgiBakeInput& i) {
		i.instanceTransforms[0][3][0] += 1.5f;
	});
	inMut("xform rotation", "transforms", [](RtgiBakeInput& i) {
		i.instanceTransforms[0][0][1] = 0.25f;
	});
	// masks。
	inMut("mask tex", "masks", [](RtgiBakeInput& i) { i.instanceMasks[0].textureId = 8u; });
	inMut("mask orm", "masks", [](RtgiBakeInput& i) { i.instanceMasks[0].ormTextureId = 12u; });
	inMut("mask cutoff", "masks", [](RtgiBakeInput& i) { i.instanceMasks[0].alphaCutoff = 0.25f; });
	inMut("mask flag", "masks", [](RtgiBakeInput& i) { i.instanceMasks[0].isMask = false; });
	inMut("mask below", "masks", [](RtgiBakeInput& i) { i.instanceMasks[0].alphaBelow = 0.5f; });
	// alphaMaps。
	inMut("alpha byte", "alphaMaps", [](RtgiBakeInput& i) { i.maskAlphaMaps[0].alpha[2] = 9u; });
	inMut("alpha width", "alphaMaps", [](RtgiBakeInput& i) { i.maskAlphaMaps[0].width = 4u; });
	inMut("alpha tex", "alphaMaps", [](RtgiBakeInput& i) { i.maskAlphaMaps[0].textureId = 9u; });
	// lights。
	inMut("light field", "lights", [](RtgiBakeInput& i) { i.lights[0].position.x = 4.0f; });
	inMut("light count", "lights", [](RtgiBakeInput& i) { i.lights.push_back(i.lights[0]); });
	// lighting。
	inMut("sun dir", "lighting", [](RtgiBakeInput& i) { i.sunDirection.x = 0.25f; });
	inMut("sun color", "lighting", [](RtgiBakeInput& i) { i.sunColor.y = 0.8f; });
	inMut("ambient", "lighting", [](RtgiBakeInput& i) { i.ambient.z = 0.4f; });
	inMut("envIntensity", "lighting", [](RtgiBakeInput& i) { i.envIntensity = 2.0f; });
	// sky。
	metaMut("sky hash", "sky", [](auto& m) { m.skyHdrContentHash ^= 1u; });
	metaMut("sky size", "sky", [](auto& m) { m.skyHdrContentSize += 1u; });
	// wet（A3c）：WetTuning 六枚 + ssrGate 两枚 + sceneRadius + rtToWetAnchor（由 rtOrigin−anchor 派生）。
	inMut("wet strength", "wet", [](RtgiBakeInput& i) { i.wetBake.tuning.strength = 0.5f; });
	inMut("wet dark", "wet", [](RtgiBakeInput& i) { i.wetBake.tuning.dark = 0.4f; });
	inMut("wet roughLo", "wet", [](RtgiBakeInput& i) { i.wetBake.tuning.roughLo = 0.1f; });
	inMut("wet roughHi", "wet", [](RtgiBakeInput& i) { i.wetBake.tuning.roughHi = 0.4f; });
	inMut("wet rippleAmp", "wet", [](RtgiBakeInput& i) { i.wetBake.tuning.rippleAmp = 0.1f; });
	inMut("wet puddleFreqRadii", "wet",
		[](RtgiBakeInput& i) { i.wetBake.tuning.puddleFreqRadii = 10.0f; });
	inMut("wet ssrGateLo", "wet", [](RtgiBakeInput& i) { i.wetBake.ssr.roughFull = 0.2f; });
	inMut("wet ssrGateHi", "wet", [](RtgiBakeInput& i) { i.wetBake.ssr.roughCutoff = 0.45f; });
	inMut("wet sceneRadius", "wet", [](RtgiBakeInput& i) { i.wetBake.sceneRadius = 14.0f; });
	inMut("wet anchor x", "wet",
		[](RtgiBakeInput& i) { i.wetBake.wetSceneAnchor.x += 1.0; });
	inMut("wet anchor z", "wet",
		[](RtgiBakeInput& i) { i.wetBake.wetSceneAnchor.z -= 0.5; });
	inMut("rtOrigin z", "wet", [](RtgiBakeInput& i) { i.rtOrigin.z += 2.0; });
	// specular（C2c-4）：开关/四项精度参数/设备容量 + 三枚镜面 SPV 内容身份（probe/box/prefilter）。
	inMut("specular enabled", "specular", [](RtgiBakeInput& i) { i.specularEnabled = false; });
	inMut("specular face", "specular", [](RtgiBakeInput& i) { i.specularFaceSize = 8u; });
	inMut("specular mips", "specular", [](RtgiBakeInput& i) { i.specularMipCount = 4u; });
	inMut("specular rays", "specular", [](RtgiBakeInput& i) { i.specularRaysPerTexel = 2u; });
	inMut("specular prefilter", "specular",
		[](RtgiBakeInput& i) { i.specularPrefilterSamples = 64u; });
	inMut("specular maxProbes", "specular",
		[](RtgiBakeInput& i) { i.specularMaxProbes = 2730u; });
	metaMut("specular probe hash", "specular",
		[](auto& m) { m.specularProbeShaderHash ^= 1u; });
	metaMut("specular probe size", "specular",
		[](auto& m) { m.specularProbeShaderSize += 1u; });
	metaMut("specular box hash", "specular",
		[](auto& m) { m.specularBoxShaderHash ^= 1u; });
	metaMut("specular box size", "specular",
		[](auto& m) { m.specularBoxShaderSize += 1u; });
	metaMut("specular prefilter hash", "specular",
		[](auto& m) { m.specularPrefilterShaderHash ^= 1u; });
	metaMut("specular prefilter size", "specular",
		[](auto& m) { m.specularPrefilterShaderSize += 1u; });
	// emissive（方案 A）：开关/scale/range/样本全字段/自发光 SPV 身份 ⟹ 精确只动 Emissive 组。
	inMut("emissive enabled", "emissive", [](RtgiBakeInput& i) { i.emissiveEnabled = false; });
	inMut("emissive scale", "emissive", [](RtgiBakeInput& i) { i.emissiveScale = 4.0f; });
	inMut("emissive range", "emissive", [](RtgiBakeInput& i) { i.emissiveRange = 6.0f; });
	inMut("emissive sample pos", "emissive",
		[](RtgiBakeInput& i) { i.emissiveSamples[0].posX = 9.0f; });
	inMut("emissive sample normal", "emissive",
		[](RtgiBakeInput& i) { i.emissiveSamples[0].normalY = 0.5f; });
	inMut("emissive sample color", "emissive",
		[](RtgiBakeInput& i) { i.emissiveSamples[0].colorR = 1.0f; });
	inMut("emissive sample area", "emissive",
		[](RtgiBakeInput& i) { i.emissiveSamples[0].area = 1.5f; });
	inMut("emissive sample count", "emissive",
		[](RtgiBakeInput& i) { i.emissiveSamples.push_back(i.emissiveSamples[0]); });
	metaMut("emissive shader hash", "emissive",
		[](auto& m) { m.emissiveShaderContentHash ^= 1u; });
	metaMut("emissive shader size", "emissive",
		[](auto& m) { m.emissiveShaderContentSize += 1u; });
}

TEST_CASE("rtgi grid cache：设备地址/路径/rtOrigin/旁路位不改键（反向半边）") {
	const RtgiBakeInput base = baseInput();
	const auto meta = baseMeta();
	const RtgiGridCacheKey baseKey = Knodax::rtgiGridCacheKey(base, meta);
	const auto unchanged = [&](const char* what, const RtgiBakeInput& in) {
		const RtgiGridCacheKey k = Knodax::rtgiGridCacheKey(in, meta);
		CHECK_MESSAGE(k.hash == baseKey.hash, std::string(what));
		CHECK_MESSAGE(k.groups == baseKey.groups, std::string(what));
	};
	auto mut = [&](const char* what, auto&& fn) {
		RtgiBakeInput in = base;
		fn(in);
		unchanged(what, in);
	};
	mut("tlasAddress", [](RtgiBakeInput& i) { i.tlasAddress = 0x99990000u; });
	mut("tlasSize", [](RtgiBakeInput& i) { i.tlasSize = 512u; });
	mut("prevTlas0", [](RtgiBakeInput& i) { i.prevTlasAddress0 = 0x8888u; });
	mut("prevTlas1", [](RtgiBakeInput& i) { i.prevTlasAddress1 = 0x7777u; });
	mut("vertexAddress", [](RtgiBakeInput& i) { i.instanceGeometries[0].vertexAddress = 0xbeefu; });
	// rtOrigin.y 不进 rtToWetAnchor（只有 xz 参与湿面图案）⟹ 单独改 y 不改键。
	mut("rtOrigin.y", [](RtgiBakeInput& i) { i.rtOrigin.y += 5.0; });
	mut("skyHdrPath", [](RtgiBakeInput& i) { i.skyHdrPath = "env/another_name.hdr"; });
	mut("dynamicBlasCount", [](RtgiBakeInput& i) { i.dynamicBlasCount = 3u; });
	mut("cacheBypass", [](RtgiBakeInput& i) { i.cacheBypass = true; });

	// 形状轨迹：交换两个颜色顺序必须改键（单源聚合真的逐元素在算）。
	RtgiBakeInput two = base;
	two.instanceCount = 2u;
	two.instanceColors = {RtgiProbeGridColor{.r = 1.0f, .pad = 0.0f}, RtgiProbeGridColor{.g = 1.0f, .pad = 0.0f}};
	two.instanceGeometries.push_back(two.instanceGeometries[0]);
	two.instanceMasks.push_back(two.instanceMasks[0]);
	const auto kOrderA = Knodax::rtgiGridCacheKey(two, meta);
	std::swap(two.instanceColors[0], two.instanceColors[1]);
	const auto kOrderB = Knodax::rtgiGridCacheKey(two, meta);
	CHECK(kOrderA.hash != kOrderB.hash);
	CHECK(Knodax::rtgiGridCacheChangedGroups(kOrderA, kOrderB)
		== std::vector<std::string>{"instances"});
}

TEST_CASE("rtgi grid cache：写读往返逐位一致 + 覆盖写 + 原子 tmp 不残留") {
	TempDir dir;
	const RtgiBakeInput in = baseInput();
	const auto meta = baseMeta();
	const RtgiGridCacheKey key = Knodax::rtgiGridCacheKey(in, meta);
	const uint32_t probeCount = gridProbeCount(in.params);
	REQUIRE(probeCount == 8u);
	const size_t expectedBytes = static_cast<size_t>(kGridPlaneCount) * probeCount * 4u
		* sizeof(float);
	std::vector<float> planes(expectedBytes / sizeof(float));
	for (size_t i = 0; i < planes.size(); ++i) {
		uint32_t bits = 0x3f800000u + static_cast<uint32_t>(i) * 0x00010001u;
		if (i % 7 == 0)
			bits = 0x80000000u;  // -0.0：按位存不是按值归一
		if (i % 11 == 0)
			bits = 0x7fc00001u;  // NaN payload：必须逐位活下来
		if (i % 13 == 0)
			bits = 0x00000001u;  // 次正规
		planes[i] = std::bit_cast<float>(bits);
	}
	Knodax::rtgiGridCacheCounters() = {};
	CHECK(Knodax::rtgiGridCacheStore(key, in, planes, std::nullopt, dir.path.string()));
	const std::string pathStr = Knodax::rtgiGridCachePath(key, probeCount, dir.path.string());
	REQUIRE(fs::exists(pathStr));
	const auto fileBytes = readBytes(pathStr);
	const size_t expectedPayload = expectedBytes + 64u;  // diffuse + specular 段头(present=0)
	REQUIRE(fileBytes.size() == Knodax::kRtgiGridCacheHeaderBytes + expectedPayload);
	// 磁盘契约头部逐字段（独立偏移，不抄实现）。
	CHECK(std::string_view(reinterpret_cast<const char*>(fileBytes.data()), 8) == "KDXRTGI1");
	CHECK(fileBytes[8] == Knodax::kRtgiGridCacheFormatVersion);
	size_t tmpCount = 0;
	for (const auto& e : fs::directory_iterator(dir.path))
		if (e.path().filename().string().ends_with(".tmp"))
			++tmpCount;
	CHECK(tmpCount == 0u);

	const auto loaded = Knodax::rtgiGridCacheLoad(key, in, dir.path.string());
	REQUIRE(loaded.status == Knodax::RtgiGridCacheReadStatus::Hit);
	CHECK(loaded.path == pathStr);
	CHECK(loaded.payloadBytes == expectedPayload);
	CHECK_FALSE(loaded.specular.has_value());
	REQUIRE(loaded.planes.size() == planes.size());
	for (size_t i = 0; i < planes.size(); ++i)
		CHECK(std::bit_cast<uint32_t>(loaded.planes[i])
			== std::bit_cast<uint32_t>(planes[i]));
	CHECK(Knodax::rtgiGridCacheCounters().hits == 1u);
	CHECK(Knodax::rtgiGridCacheCounters().writes == 1u);

	// 覆盖写（同键新内容）：原子 rename 替换旧文件；不留 tmp；读回新值。
	std::vector<float> planes2 = planes;
	planes2[0] = std::bit_cast<float>(0x40490fdbu);
	CHECK(Knodax::rtgiGridCacheStore(key, in, planes2, std::nullopt, dir.path.string()));
	const auto loaded2 = Knodax::rtgiGridCacheLoad(key, in, dir.path.string());
	REQUIRE(loaded2.status == Knodax::RtgiGridCacheReadStatus::Hit);
	REQUIRE(loaded2.planes.size() == planes2.size());
	CHECK(std::bit_cast<uint32_t>(loaded2.planes[0]) == 0x40490fdbu);
	for (const auto& e : fs::directory_iterator(dir.path))
		CHECK(!e.path().filename().string().ends_with(".tmp"));

	// 形状非法拒写（不创建文件/不改既有文件）。
	const std::vector<float> bad(planes.size() - 1u, 1.0f);
	CHECK_FALSE(Knodax::rtgiGridCacheStore(key, in, bad, std::nullopt, dir.path.string()));
	CHECK(Knodax::rtgiGridCacheLoad(key, in, dir.path.string())
		.status == Knodax::RtgiGridCacheReadStatus::Hit);
}

TEST_CASE("rtgi grid cache：未命中含变化组归因 + 目录写失败不致命") {
	TempDir dir;
	const RtgiBakeInput in = baseInput();
	const auto meta = baseMeta();
	const RtgiGridCacheKey keyA = Knodax::rtgiGridCacheKey(in, meta);
	const uint32_t probeCount = gridProbeCount(in.params);
	const std::vector<float> planes(static_cast<size_t>(kGridPlaneCount) * probeCount * 4u,
		1.25f);
	Knodax::rtgiGridCacheCounters() = {};
	REQUIRE(Knodax::rtgiGridCacheStore(keyA, in, planes, std::nullopt, dir.path.string()));

	// 改 lighting 得 keyB；未写盘 ⟹ MissMissing + 相对最近条目点名 lighting。
	RtgiBakeInput changed = in;
	changed.envIntensity = 2.5f;
	const RtgiGridCacheKey keyB = Knodax::rtgiGridCacheKey(changed, meta);
	const std::string pathB = Knodax::rtgiGridCachePath(keyB, probeCount, dir.path.string());
	CHECK_FALSE(fs::exists(pathB));
	const auto miss = Knodax::rtgiGridCacheLoad(keyB, changed, dir.path.string());
	CHECK(miss.status == Knodax::RtgiGridCacheReadStatus::MissMissing);
	CHECK(miss.planes.empty());
	CHECK(miss.reason.find("无此键条目") != std::string::npos);
	CHECK(miss.reason.find("lighting") != std::string::npos);
	CHECK(Knodax::rtgiGridCacheCounters().misses == 1u);
	CHECK(Knodax::rtgiGridCacheCounters().corrupt == 0u);
	CHECK_FALSE(fs::exists(pathB));

	// 空目录缺失：不建目录、不出 corrupt、不建文件（反向半边）。
	TempDir empty;
	const auto emptyMiss = Knodax::rtgiGridCacheLoad(keyA, in, (empty.path / "nested").string());
	CHECK(emptyMiss.status == Knodax::RtgiGridCacheReadStatus::MissMissing);
	CHECK(emptyMiss.reason.find("无缓存条目") != std::string::npos);
	CHECK_FALSE(fs::exists(empty.path / "nested"));

	// 目录不可写/被普通文件占位：store 返回 false、不抛、不破坏既有文件。
	TempDir blocked;
	const fs::path blocker = blocked.path / "blocker";
	writeBytes(blocker, {1, 2, 3});
	CHECK_FALSE(Knodax::rtgiGridCacheStore(keyA, in, planes, std::nullopt, blocker.string()));
	CHECK(fs::is_regular_file(blocker));
	CHECK(readBytes(blocker) == std::vector<uint8_t>{1, 2, 3});
}

TEST_CASE("rtgi grid cache：坏文件全形态被拒并删除（magic/版本/头长/键/组/形状/长度/校验和）") {
	TempDir dir;
	const RtgiBakeInput in = baseInput();
	const auto meta = baseMeta();
	const RtgiGridCacheKey key = Knodax::rtgiGridCacheKey(in, meta);
	const uint32_t probeCount = gridProbeCount(in.params);
	const std::vector<float> planes(static_cast<size_t>(kGridPlaneCount) * probeCount * 4u,
		0.75f);
	const std::string pathStr = Knodax::rtgiGridCachePath(key, probeCount, dir.path.string());

	const auto mutateReject = [&](const char* what, const char* reasonPart, auto&& mutate) {
		REQUIRE(Knodax::rtgiGridCacheStore(key, in, planes, std::nullopt, dir.path.string()));
		const fs::path p(pathStr);
		auto bytes = readBytes(p);
		REQUIRE(bytes.size() > Knodax::kRtgiGridCacheHeaderBytes);
		mutate(bytes);
		writeBytes(p, bytes);
		Knodax::rtgiGridCacheCounters() = {};
		const auto res = Knodax::rtgiGridCacheLoad(key, in, dir.path.string());
		CHECK_MESSAGE(res.status == Knodax::RtgiGridCacheReadStatus::Rejected, std::string(what));
		CHECK_MESSAGE(res.planes.empty(), std::string(what));
		CHECK_MESSAGE(res.reason.find(reasonPart) != std::string::npos, std::string(what));
		CHECK_MESSAGE(Knodax::rtgiGridCacheCounters().corrupt == 1u, std::string(what));
		CHECK_MESSAGE(Knodax::rtgiGridCacheCounters().misses == 1u, std::string(what));
		std::error_code ec;
		CHECK_MESSAGE(!fs::exists(p, ec), std::string(what));  // 坏文件必须消失（删除重建）
	};
	// 阳性锚点先自证：原样文件能命中。
	REQUIRE(Knodax::rtgiGridCacheStore(key, in, planes, std::nullopt, dir.path.string()));
	CHECK(Knodax::rtgiGridCacheLoad(key, in, dir.path.string())
		.status == Knodax::RtgiGridCacheReadStatus::Hit);

	mutateReject("magic", "magic", [](std::vector<uint8_t>& b) { b[0] ^= 0xffu; });
	mutateReject("version", "版本", [](std::vector<uint8_t>& b) { pokeU32(b, 8, 1u); });
	mutateReject("headerBytes", "头长度", [](std::vector<uint8_t>& b) { pokeU32(b, 12, 191u); });
	mutateReject("keyHash", "键哈希", [](std::vector<uint8_t>& b) { pokeU64(b, 16, 0xdeadbeefu); });
	mutateReject("groupHash", "组哈希", [](std::vector<uint8_t>& b) { b[72] ^= 0x01u; });
	mutateReject("shape", "形状/轮数", [](std::vector<uint8_t>& b) { pokeU32(b, 44, 3u); });
	mutateReject("payloadBytes", "payload 字节数", [](std::vector<uint8_t>& b) {
		pokeU64(b, 24, Knodax::kRtgiGridCacheHeaderBytes);
	});
	mutateReject("truncated", "文件长度", [](std::vector<uint8_t>& b) { b.pop_back(); });
	mutateReject("extraTail", "文件长度", [](std::vector<uint8_t>& b) { b.push_back(0u); });
	mutateReject("payloadFlip", "校验和", [](std::vector<uint8_t>& b) {
		b[Knodax::kRtgiGridCacheHeaderBytes + 5] ^= 0x5au;
	});
	mutateReject("shortHeader", "文件过短", [](std::vector<uint8_t>& b) { b.resize(10u); });

	// 文件改错名/拷错键：把 keyA 的文件拷到 keyB 的路径，按 keyB 读必须拒并删除。
	RtgiBakeInput other = in;
	other.lights[0].color.x = 0.9f;
	const RtgiGridCacheKey keyB = Knodax::rtgiGridCacheKey(other, meta);
	const std::string pathB = Knodax::rtgiGridCachePath(keyB, probeCount, dir.path.string());
	REQUIRE(Knodax::rtgiGridCacheStore(key, in, planes, std::nullopt, dir.path.string()));
	std::error_code ec;
	fs::copy_file(pathStr, pathB, fs::copy_options::overwrite_existing, ec);
	REQUIRE_FALSE(ec);
	const auto wrong = Knodax::rtgiGridCacheLoad(keyB, other, dir.path.string());
	CHECK(wrong.status == Knodax::RtgiGridCacheReadStatus::Rejected);
	CHECK(wrong.reason.find("键哈希") != std::string::npos);
	CHECK_FALSE(fs::exists(pathB));
	CHECK(fs::exists(pathStr));  // 别误删别的键的合法条目
}

TEST_CASE("rtgi grid cache：specular 段往返（header + probe 表 + 双 atlas 全 mip 字节）与损坏拒绝") {
	TempDir dir;
	RtgiBakeInput in = baseInput();
	in.specularFaceSize = 4u;
	in.specularMipCount = 3u;
	in.specularRaysPerTexel = 2u;
	in.specularPrefilterSamples = 32u;
	const uint32_t probeCount = gridProbeCount(in.params);
	REQUIRE(probeCount == 8u);
	// 独立字节尺寸参照（不调被测 impl）：每 mip 递增，layer = probes×6，RGBA16F = 8B。
	const auto mipSide = [](uint32_t fs, uint32_t level) {
		return level >= 32u ? 1u : std::max(1u, fs >> level);
	};
	const auto independentAtlasBytes = [&](uint32_t probes, uint32_t fs, uint32_t mips) {
		uint64_t texels = 0u;
		for (uint32_t l = 0u; l < mips; ++l) {
			const uint64_t s = mipSide(fs, l);
			texels += s * s;
		}
		return static_cast<size_t>(texels * 6u * probes * 8u);
	};
	RtgiSpecularCacheSection sec;
	sec.faceSize = 4u;
	sec.mipCount = 3u;
	sec.atlasCount = 2u;
	sec.probesPerAtlas = 5u;
	sec.header = SceneRadianceFieldHeader{
		.magic = kSceneRadianceFieldMagic,
		.version = kSceneRadianceFieldVersion,
		.flags = kSceneRadianceFieldFlagDiffuse | kSceneRadianceFieldFlagSpecular
			| kSceneRadianceFieldFlagSkyFallbackSkybox
			| kSceneRadianceFieldFlagIncludesDirect
			| kSceneRadianceFieldFlagEnvIntensityAtBake,
		.bounceCount = 0u,
		.diffuseProbeCount = probeCount,
		.specularProbeCount = probeCount,
		.specularFaceSize = 4u,
		.specularMipCount = 3u,
		.specularAtlasLayers = probeCount * 6u,
		.skyFallbackMode = kSceneRadianceFieldSkyFallbackSkybox,
		.units = kSceneRadianceFieldUnitsRadianceProjection,
		.envIntensity = in.envIntensity,
		.specularAtlasProbes = 5u,
		.specularResX = in.params.resX,
		.specularResY = in.params.resY,
		.specularResZ = in.params.resZ,
	};
	std::vector<uint32_t> flags(probeCount, kSceneSpecularProbeFlagValid);
	flags[2] = kSceneSpecularProbeFlagValid | kSceneSpecularProbeFlagFellBackToSkybox;
	sec.probes = buildSceneSpecularProbes(in.params, flags);
	REQUIRE(sec.probes.size() == probeCount);
	const size_t expAtlas0 = independentAtlasBytes(5u, 4u, 3u);
	const size_t expAtlas1 = independentAtlasBytes(3u, 4u, 3u);
	REQUIRE(expAtlas0 == Knodax::rtgiSpecularAtlasBytes(5u, 4u, 3u));
	REQUIRE(expAtlas1 == Knodax::rtgiSpecularAtlasBytes(3u, 4u, 3u));
	sec.atlas0.resize(expAtlas0);
	sec.atlas1.resize(expAtlas1);
	for (size_t i = 0; i < sec.atlas0.size(); ++i)
		sec.atlas0[i] = static_cast<uint8_t>((i * 31u + 7u) & 0xffu);
	for (size_t i = 0; i < sec.atlas1.size(); ++i)
		sec.atlas1[i] = static_cast<uint8_t>((i * 17u + 3u) & 0xffu);

	const auto meta = baseMeta();
	const RtgiGridCacheKey key = Knodax::rtgiGridCacheKey(in, meta);
	const size_t diffuseBytes = static_cast<size_t>(kGridPlaneCount) * probeCount * 4u
		* sizeof(float);
	std::vector<float> planes(diffuseBytes / sizeof(float));
	for (size_t i = 0; i < planes.size(); ++i)
		planes[i] = static_cast<float>(i) * 0.25f - 3.0f;
	const size_t expectPayload = diffuseBytes + 64u + 64u
		+ static_cast<size_t>(probeCount) * 32u + expAtlas0 + expAtlas1;
	Knodax::rtgiGridCacheCounters() = {};
	REQUIRE(Knodax::rtgiGridCacheStore(key, in, planes, sec, dir.path.string()));
	const std::string pathStr = Knodax::rtgiGridCachePath(key, probeCount, dir.path.string());
	const auto fileBytes = readBytes(pathStr);
	REQUIRE(fileBytes.size() == Knodax::kRtgiGridCacheHeaderBytes + expectPayload);
	// 头部 15 组哈希占 72..192，192..200 保留零（v5 头部布局契约）。
	for (size_t i = 192u; i < 200u; ++i)
		CHECK(fileBytes[i] == 0u);
	const auto loaded = Knodax::rtgiGridCacheLoad(key, in, dir.path.string());
	REQUIRE(loaded.status == Knodax::RtgiGridCacheReadStatus::Hit);
	CHECK(loaded.payloadBytes == expectPayload);
	REQUIRE(loaded.specular.has_value());
	const auto& got = *loaded.specular;
	CHECK(got.faceSize == sec.faceSize);
	CHECK(got.mipCount == sec.mipCount);
	CHECK(got.atlasCount == sec.atlasCount);
	CHECK(got.probesPerAtlas == sec.probesPerAtlas);
	CHECK(got.header.magic == sec.header.magic);
	CHECK(got.header.version == sec.header.version);
	CHECK(got.header.flags == sec.header.flags);
	CHECK(got.header.specularFaceSize == 4u);
	CHECK(got.header.specularMipCount == 3u);
	CHECK(got.header.specularAtlasProbes == 5u);
	CHECK(std::bit_cast<uint32_t>(got.header.envIntensity)
		== std::bit_cast<uint32_t>(sec.header.envIntensity));
	REQUIRE(got.probes.size() == sec.probes.size());
	for (size_t i = 0; i < sec.probes.size(); ++i) {
		CHECK(got.probes[i].posX == sec.probes[i].posX);
		CHECK(got.probes[i].posY == sec.probes[i].posY);
		CHECK(got.probes[i].posZ == sec.probes[i].posZ);
		CHECK(got.probes[i].radius == sec.probes[i].radius);
		CHECK(got.probes[i].atlasLayer == sec.probes[i].atlasLayer);
		CHECK(got.probes[i].flags == sec.probes[i].flags);
	}
	CHECK(got.atlas0 == sec.atlas0);
	CHECK(got.atlas1 == sec.atlas1);
	for (size_t i = 0; i < planes.size(); ++i)
		CHECK(std::bit_cast<uint32_t>(loaded.planes[i])
			== std::bit_cast<uint32_t>(planes[i]));

	// 非法段拒绝写（不创建目录/不改写既有合法条目）。
	{
		RtgiSpecularCacheSection badSec = sec;
		badSec.faceSize = 8u;  // 与输入 face_size=4 不符
		CHECK_FALSE(Knodax::rtgiGridCacheStore(key, in, planes, badSec,
			(dir.path / "bad").string()));
		CHECK_FALSE(fs::exists(dir.path / "bad"));
		RtgiSpecularCacheSection badBytes = sec;
		badBytes.atlas1.pop_back();
		CHECK_FALSE(Knodax::rtgiGridCacheStore(key, in, planes, badBytes,
			(dir.path / "bad2").string()));
		CHECK_FALSE(fs::exists(dir.path / "bad2"));
	}
	// 损坏拒绝：段 magic / 段头形状 / 内嵌 header 版本 / 内嵌 header envIntensity / 尾部多字节。
	const size_t specOff = Knodax::kRtgiGridCacheHeaderBytes + diffuseBytes;
	const auto refreshPayloadHash = [](std::vector<uint8_t>& b) {
		uint64_t payloadBytes = 0;
		for (uint32_t i = 0; i < 8u; ++i)
			payloadBytes |= static_cast<uint64_t>(b[24u + i]) << (8u * i);
		const uint64_t h = Knodax::rtgiHashWords(b.data() + Knodax::kRtgiGridCacheHeaderBytes,
			static_cast<size_t>(payloadBytes), 0x9ddfea08eb382d69ull);
		pokeU64(b, 32u, h);
	};
	const auto rejectMutation = [&](const char* what, const char* reasonPart, auto&& mutate,
		bool fixHash = true) {
		REQUIRE(Knodax::rtgiGridCacheStore(key, in, planes, sec, dir.path.string()));
		const fs::path fp(pathStr);
		auto bytes = readBytes(fp);
		REQUIRE(bytes.size() > specOff + 64u);
		mutate(bytes);
		if (fixHash)
			refreshPayloadHash(bytes);
		writeBytes(fp, bytes);
		Knodax::rtgiGridCacheCounters() = {};
		const auto res = Knodax::rtgiGridCacheLoad(key, in, dir.path.string());
		CHECK_MESSAGE(res.status == Knodax::RtgiGridCacheReadStatus::Rejected, std::string(what));
		CHECK_MESSAGE(!res.specular.has_value(), std::string(what));
		CHECK_MESSAGE(res.reason.find(reasonPart) != std::string::npos,
			(std::string(what) + " 实际: " + res.reason));
		CHECK_MESSAGE(Knodax::rtgiGridCacheCounters().corrupt == 1u, std::string(what));
		std::error_code ec;
		CHECK_MESSAGE(!fs::exists(fp, ec), std::string(what));
	};
	rejectMutation("spec magic", "specular 段", [&](std::vector<uint8_t>& b) {
		b[specOff] ^= 0xffu;
	});
	rejectMutation("spec shape probesPerAtlas", "specular", [&](std::vector<uint8_t>& b) {
		pokeU32(b, specOff + 24, 9u);  // > probeCount
	});
	rejectMutation("embedded header version", "header version", [&](std::vector<uint8_t>& b) {
		pokeU32(b, specOff + 64u + 4u, 2u);
	});
	rejectMutation("embedded header envIntensity", "envIntensity",
		[&](std::vector<uint8_t>& b) {
			pokeU32(b, specOff + 64u + 44u, std::bit_cast<uint32_t>(9.0f));
		});
	rejectMutation("spec tail extra", "文件长度", [](std::vector<uint8_t>& b) {
		b.push_back(0u);
	}, false);
}

TEST_CASE("rtgi grid cache：旁路决策（动态几何 / 显式冷跑 / env）+ 环境目录覆盖") {
	RtgiBakeInput in = baseInput();
	Knodax::rtgiGridCacheCounters() = {};
	in.dynamicBlasCount = 2u;
	auto plan = Knodax::rtgiGridCachePlan(in);
	CHECK_FALSE(plan.enabled);
	CHECK(plan.key.hash == 0u);
	CHECK(Knodax::rtgiGridCacheCounters().bypasses == 1u);

	in = baseInput();
	Knodax::rtgiGridCacheCounters() = {};
	in.cacheBypass = true;
	plan = Knodax::rtgiGridCachePlan(in);
	CHECK_FALSE(plan.enabled);
	CHECK(Knodax::rtgiGridCacheCounters().bypasses == 1u);

	EnvGuard cacheEnv("KDX_RTGI_CACHE");
	EnvGuard dirEnv("KDX_RTGI_CACHE_DIR");
	dirEnv.unset();
	CHECK(Knodax::rtgiGridCacheDir() == std::string(Knodax::kRtgiGridCacheDefaultDir));
	dirEnv.set("/tmp/kdx_rtgi_cache_override");
	CHECK(Knodax::rtgiGridCacheDir() == "/tmp/kdx_rtgi_cache_override");
	dirEnv.unset();
	cacheEnv.unset();
	CHECK_FALSE(Knodax::rtgiGridCacheDisabledByEnv());
	cacheEnv.set("1");
	CHECK_FALSE(Knodax::rtgiGridCacheDisabledByEnv());
	cacheEnv.set("0");
	CHECK(Knodax::rtgiGridCacheDisabledByEnv());
	cacheEnv.set("OFF");
	CHECK(Knodax::rtgiGridCacheDisabledByEnv());
	cacheEnv.set("false");
	CHECK(Knodax::rtgiGridCacheDisabledByEnv());
	cacheEnv.set("0");
	in = baseInput();
	Knodax::rtgiGridCacheCounters() = {};
	plan = Knodax::rtgiGridCachePlan(in);
	CHECK_FALSE(plan.enabled);
	CHECK(Knodax::rtgiGridCacheCounters().bypasses == 1u);
}

TEST_CASE("rtgi grid cache：命中路径源树契约（仍装配/跳过 ray query/dump）+ gate 冷跑接线") {
	const fs::path gfxDir = fs::path(kShadersDir).parent_path() / "gfx";
	const std::string impl = readStripped(gfxDir / "rtgi_bake_impl.cppm");
	const std::string disk = readStripped(gfxDir / "rtgi_bake_cache_disk.cppm");
	const std::string mainBake = readStripped(gfxDir / "rtgi_bake.cppm");
	const std::string boot = readStripped(fs::path(kShadersDir).parent_path()
		/ "app/main_rtgi_boot.cppm");
	const std::string gridBake = readStripped(fs::path(kShadersDir).parent_path()
		/ "app/main_rtgi_grid_bake.cppm");
	const std::string gate = readStripped(fs::path(kShadersDir).parent_path().parent_path()
		/ "tools/rtgi_gate_on.py");
	REQUIRE_FALSE(impl.empty());
	REQUIRE_FALSE(disk.empty());
	REQUIRE_FALSE(mainBake.empty());
	REQUIRE_FALSE(boot.empty());
	REQUIRE_FALSE(gridBake.empty());
	REQUIRE_FALSE(gate.empty());

	// ① run 编排顺序：prepare → createGridImages → tryInstallCachedGrid → 命中提前返回 → 冷烘。
	const std::string runBody = functionBody(impl, "RtgiBake::run(");
	REQUIRE_FALSE(runBody.empty());
	const size_t prepAt = runBody.find("self.prepare(");
	const size_t imgAt = runBody.find("self.createGridImages(");
	const size_t hitTryAt = runBody.find("self.tryInstallCachedGrid(");
	const size_t hitRetAt = runBody.find("else if (*hit)");
	const size_t bakeAt = runBody.find("self.bakeOnce(");
	const size_t dumpAt = runBody.find("dumpGridOutputs(");
	REQUIRE(prepAt != std::string::npos);
	REQUIRE(imgAt != std::string::npos);
	REQUIRE(hitTryAt != std::string::npos);
	REQUIRE(hitRetAt != std::string::npos);
	REQUIRE(bakeAt != std::string::npos);
	REQUIRE(dumpAt != std::string::npos);
	CHECK(prepAt < imgAt);
	CHECK(imgAt < hitTryAt);
	CHECK(hitTryAt < hitRetAt);
	CHECK(hitRetAt < bakeAt);
	CHECK(hitRetAt < dumpAt);
	// 方案 A 起收尾（pack/upload/copy/cache）住 `finalizeField`：run 只调它一次，不重复 cop；
	// 命中路径走 `installCachedGrid`（上面 ③ 已钉）。
	CHECK(countIn(runBody, "copyPlanesToImages(") == 0u);
	CHECK(countIn(runBody, "self.finalizeField(") == 1u);
	const std::string finBody = functionBody(impl, "RtgiBake::Impl::finalizeField(");
	REQUIRE_FALSE(finBody.empty());
	CHECK(countIn(finBody, "copyPlanesToImages(") == 1u);

	// ② 命中尝试：只读缓存 + Hit 才装；非 Hit 继续冷烘。
	const std::string tryBody = functionBody(impl,
		"RtgiBake::Impl::tryInstallCachedGrid(");
	REQUIRE_FALSE(tryBody.empty());
	CHECK(tryBody.find("rtgiGridCacheLoad(") != std::string::npos);
	CHECK(tryBody.find("RtgiGridCacheReadStatus::Hit") != std::string::npos);
	CHECK(tryBody.find("installCachedGrid(") != std::string::npos);
	CHECK(tryBody.find("return false;") != std::string::npos);
	CHECK(countIn(tryBody, "bakeOnce(") == 0u);
	CHECK(countIn(tryBody, "bakeFieldRounds(") == 0u);
	CHECK(countIn(tryBody, "dumpGridOutputs(") == 0u);

	// ③ 命中安装：上传缓存平面 → copyPlanesToImages(true) → probeLinearFilter → initialized。
	const std::string installBody = functionBody(impl,
		"RtgiBake::Impl::installCachedGrid(");
	REQUIRE_FALSE(installBody.empty());
	const size_t upAt = installBody.find("uploadGridPlanes(");
	const size_t cpAt = installBody.find("copyPlanesToImages(input, true)");
	const size_t lfAt = installBody.find("probeLinearFilter(device)");
	const size_t initAt = installBody.find("initialized = true;");
	REQUIRE(upAt != std::string::npos);
	REQUIRE(cpAt != std::string::npos);
	REQUIRE(lfAt != std::string::npos);
	REQUIRE(initAt != std::string::npos);
	CHECK(upAt < cpAt);
	CHECK(cpAt < initAt);
	CHECK(lfAt < initAt);
	CHECK(countIn(installBody, "bakeOnce(") == 0u);
	CHECK(countIn(installBody, "dumpGridOutputs(") == 0u);

	// ④ 冷路径成功写缓存（绕过 store 就永远没有命中）。
	const std::string storeBody = functionBody(impl, "RtgiBake::Impl::storeColdCache(");
	REQUIRE_FALSE(storeBody.empty());
	CHECK(storeBody.find("rtgiGridCacheStore(") != std::string::npos);
	CHECK(storeBody.find("packGridFieldPlanes(") != std::string::npos);
	CHECK(storeBody.find("rtgiGridCacheLogSummary(") != std::string::npos);

	// ⑤ 旁路判据与装配层 flag 接线（动态 BLAS + 显式冷跑 + env）。
	const std::string planBody = functionBody(disk, "rtgiGridCachePlan(");
	REQUIRE_FALSE(planBody.empty());
	CHECK(planBody.find("input.dynamicBlasCount") != std::string::npos);
	CHECK(planBody.find("input.cacheBypass") != std::string::npos);
	CHECK(planBody.find("rtgiGridCacheDisabledByEnv(") != std::string::npos);
	CHECK(mainBake.find("uint32_t dynamicBlasCount = 0;") != std::string::npos);
	CHECK(mainBake.find("bool cacheBypass = false;") != std::string::npos);
	CHECK(gridBake.find(".dynamicBlasCount = rtAssembly.dynamicBlasCount()")
		!= std::string::npos);

	// ⑥ gate 强制冷跑：环境变量注入 + 只认冷跑汇总行 + 旁路行判据。
	CHECK(gate.find("os.environ[\"KDX_RTGI_CACHE\"] = \"0\"") != std::string::npos);
	CHECK(gate.find("GRID_BAKE_COLD_PATTERN") != std::string::npos);
	CHECK(gate.find("rtgi: grid bake cache bypass") != std::string::npos);
}
