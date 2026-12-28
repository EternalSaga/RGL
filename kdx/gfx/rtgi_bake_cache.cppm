module;
#include <fmt/format.h>  // 拒绝原因/文件名拼装（第三方头，GMF 允许）
#include <glm/glm.hpp>   // glm::vec3（键的灯光/颜色字段）
export module rtgi_bake:cache;

/**
 * rtgi_bake 的 **持久磁盘缓存：键/校验和/文件头与 payload 编解码分区**（W-C4 的纯数据半）。
 *
 * 键序列化逐字段小端写（不 memcpy struct、不写 padding/未初始化字节）；设备地址
 * （TLAS/顶点 BDA）与 sky 路径不入键。分组哈希让 miss 日志能点名哪组输入变了。
 * 磁盘 IO（load/store/原子 rename/扫描归因）住 `:cache_disk`；本分区只依赖 kdxstd，
 * 单测可直接打（`tests/test_rtgi_cache.cppm`）。
 */
import rtgi_bake;  // 分区 impl 显式 import 主接口（clang 不给隐式）
import kdxstd;
import lights_types_generated;  // GpuLight（静态灯数组逐字段）
import env_sh;  // kSkyTableBaseFaces / kSkyTableCellsPerBase（天空表形状入键）

namespace Knodax {

/** payload 字节校验和种子（与键的偏移基准分开，避免"载荷等于自身键"退化成恒真）。 */
export inline constexpr uint64_t kRtgiCachePayloadSeed = 0x9ddfea08eb382d69ull;

/** 缓存头解析视图（`rtgiCacheParseHeader` 产物；磁盘侧再与期望键/形状核对）。 */
export struct RtgiCacheHeaderView {
	uint64_t keyHash = 0;
	uint64_t payloadBytes = 0;
	uint64_t payloadHash = 0;
	uint32_t probeCount = 0;
	uint32_t resX = 0;
	uint32_t resY = 0;
	uint32_t resZ = 0;
	uint32_t raysPerProbe = 0;
	uint32_t fieldIterations = 0;
	std::array<uint64_t, kRtgiGridCacheGroupCount> groupHashes{};
};

namespace {

/** 小端追加 u32。 */
void putU32(std::vector<uint8_t>& b, uint32_t v) {
	for (uint32_t i = 0; i < 4u; ++i)
		b.push_back(static_cast<uint8_t>(v >> (8u * i)));
}

/** 小端追加 u64。 */
void putU64(std::vector<uint8_t>& b, uint64_t v) {
	for (uint32_t i = 0; i < 8u; ++i)
		b.push_back(static_cast<uint8_t>(v >> (8u * i)));
}

/** 按 float 位模式小端追加（跨宿主逐位确定）。 */
void putFloat(std::vector<uint8_t>& b, float v) {
	putU32(b, std::bit_cast<uint32_t>(v));
}

/** 按 double 位模式小端追加。 */
void putDouble(std::vector<uint8_t>& b, double v) {
	putU64(b, std::bit_cast<uint64_t>(v));
}

/** 追加原始字节（长度由调用方显式写在前面）。 */
void putBytes(std::vector<uint8_t>& b, const void* data, size_t bytes) {
	if (bytes == 0)
		return;
	const auto* p = static_cast<const uint8_t*>(data);
	b.insert(b.end(), p, p + bytes);
}

/** 小端读 u32（调用方保证 offset+4 ≤ size）。 */
uint32_t getU32(const std::vector<uint8_t>& b, size_t off) {
	uint32_t v = 0;
	for (uint32_t i = 0; i < 4u; ++i)
		v |= static_cast<uint32_t>(b[off + i]) << (8u * i);
	return v;
}

/** 小端读 u64（调用方保证 offset+8 ≤ size）。 */
uint64_t getU64(const std::vector<uint8_t>& b, size_t off) {
	uint64_t v = 0;
	for (uint32_t i = 0; i < 8u; ++i)
		v |= static_cast<uint64_t>(b[off + i]) << (8u * i);
	return v;
}

/** 把一小段确定字节折成组哈希。 */
uint64_t hashGroup(const std::vector<uint8_t>& b) {
	return rtgiHashWords(b.data(), b.size(), kRtgiHashOffsetBasis);
}

/** 组哈希 → 总键（magic 域分隔 + 全部组哈希小端串）。 */
void finalizeKey(RtgiGridCacheKey& key) {
	std::vector<uint8_t> total;
	total.reserve(8u + kRtgiGridCacheGroupCount * 8u);
	putBytes(total, kRtgiGridCacheMagic.data(), kRtgiGridCacheMagic.size());
	for (uint32_t g = 0; g < kRtgiGridCacheGroupCount; ++g)
		putU64(total, key.groups[g]);
	key.hash = rtgiHashWords(total.data(), total.size(), kRtgiHashOffsetBasis);
}

/** 逐字段写 GpuLight（16 个 float；不 memcpy struct，避免 padding/ABI 依赖）。 */
void putLight(std::vector<uint8_t>& b, const GpuLight& l) {
	for (int c = 0; c < 4; ++c)
		putFloat(b, l.direction[c]);
	for (int c = 0; c < 4; ++c)
		putFloat(b, l.position[c]);
	for (int c = 0; c < 4; ++c)
		putFloat(b, l.color[c]);
	for (int c = 0; c < 4; ++c)
		putFloat(b, l.params[c]);
}

/** 逐字段写逐实例静态材质记录（RtgiProbeGridColor 全字段；小端无 padding）。 */
void putProbeGridColor(std::vector<uint8_t>& b, const RtgiProbeGridColor& c) {
	putFloat(b, c.r); putFloat(b, c.g); putFloat(b, c.b); putFloat(b, c.pad);
	putFloat(b, c.diffuseR); putFloat(b, c.diffuseG); putFloat(b, c.diffuseB);
	putFloat(b, c.specR); putFloat(b, c.specG); putFloat(b, c.specB);
	putFloat(b, c.roughness); putFloat(b, c.transmission);
	putU32(b, c.surfaceModel); putU32(b, c.behaviorFlags);
	putFloat(b, c.metallicFactor); putFloat(b, c.roughnessFactor); putFloat(b, c.ior);
	putFloat(b, c.wetAmount); putFloat(b, c.wetThickness);
	putFloat(b, c.wetAbsorptionR); putFloat(b, c.wetAbsorptionG); putFloat(b, c.wetAbsorptionB);
	putFloat(b, c.wetIor); putFloat(b, c.wetRoughness);
}

/** 逐字段写 vec3（3 个 float）。 */
void putVec3(std::vector<uint8_t>& b, const glm::vec3& v) {
	putFloat(b, v.x);
	putFloat(b, v.y);
	putFloat(b, v.z);
}

/** 逐字段写命中面湿面调制参数（与 GPU `RtgiProbeGridWet` 同一份记录，pad 不入键）。 */
void putWetRecord(std::vector<uint8_t>& b, const RtgiBakeInput& input) {
	const RtgiProbeGridWet w = rtgiProbeGridWetRecord(input.wetBake, input.rtOrigin);
	putFloat(b, w.strength);
	putFloat(b, w.dark);
	putFloat(b, w.roughLo);
	putFloat(b, w.roughHi);
	putFloat(b, w.rippleAmp);
	putFloat(b, w.puddleFreqRadii);
	putFloat(b, w.rtToWetAnchorX);
	putFloat(b, w.rtToWetAnchorZ);
	putFloat(b, w.ssrGateLo);
	putFloat(b, w.ssrGateHi);
	putFloat(b, w.sceneRadius);
}

/** C2c-4：Specular 组字段（开关/四项精度参数/设备容量 + 三枚镜面 SPV 内容身份）。 */
void putSpecularKeyFields(std::vector<uint8_t>& b, const RtgiBakeInput& input,
	const RtgiGridCacheKeyMeta& meta) {
	putU32(b, input.specularEnabled ? 1u : 0u);
	putU32(b, input.specularFaceSize);
	putU32(b, input.specularMipCount);
	putU32(b, input.specularRaysPerTexel);
	putU32(b, input.specularPrefilterSamples);
	putU32(b, input.specularMaxProbes);  // 设备 maxArrayLayers 容量（同输入不同 GPU 不共享条目）
	putU64(b, meta.specularProbeShaderHash);
	putU64(b, meta.specularProbeShaderSize);
	putU64(b, meta.specularBoxShaderHash);
	putU64(b, meta.specularBoxShaderSize);
	putU64(b, meta.specularPrefilterShaderHash);
	putU64(b, meta.specularPrefilterShaderSize);
}

/** 方案 A：Emissive 组字段（开关/scale/range + 全部样本字段 + 自发光 SPV 内容身份）。 */
void putEmissiveKeyFields(std::vector<uint8_t>& b, const RtgiBakeInput& input,
	const RtgiGridCacheKeyMeta& meta) {
	putU32(b, input.emissiveEnabled ? 1u : 0u);
	putFloat(b, input.emissiveScale);
	putFloat(b, input.emissiveRange);
	putU64(b, static_cast<uint64_t>(input.emissiveSamples.size()));
	for (const auto& s : input.emissiveSamples) {
		putFloat(b, s.posX); putFloat(b, s.posY); putFloat(b, s.posZ);
		putFloat(b, s.normalX); putFloat(b, s.normalY); putFloat(b, s.normalZ);
		putFloat(b, s.colorR); putFloat(b, s.colorG); putFloat(b, s.colorB);
		putFloat(b, s.area);
	}
	putU64(b, meta.emissiveShaderContentSize);
	putU64(b, meta.emissiveShaderContentHash);
}

/** 小端 poke 到定长头缓冲。 */
void pokeU32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
	for (uint32_t i = 0; i < 4u; ++i)
		b[off + i] = static_cast<uint8_t>(v >> (8u * i));
}

/** 小端 poke u64 到定长头缓冲。 */
void pokeU64(std::vector<uint8_t>& b, size_t off, uint64_t v) {
	for (uint32_t i = 0; i < 8u; ++i)
		b[off + i] = static_cast<uint8_t>(v >> (8u * i));
}

}  // namespace

/** 契约见主接口 `rtgi_bake.cppm` 的声明（FNV-1a 64 8 字节字折叠；尾字节逐字节）。 */
uint64_t rtgiHashWords(const uint8_t* data, size_t size, uint64_t seed) {
	constexpr size_t kWord = 8;
	uint64_t h = seed;
	size_t i = 0;
	for (; size - i >= kWord; i += kWord) {
		uint64_t w = 0;
		for (size_t k = 0; k < kWord; ++k)
			w |= static_cast<uint64_t>(data[i + k]) << (8 * k);
		h = (h ^ w) * kRtgiHashPrime;
	}
	for (; i < size; ++i)
		h = (h ^ data[i]) * kRtgiHashPrime;
	return h;
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（组名稳定字符串）。 */
std::string_view rtgiGridCacheGroupName(uint32_t group) {
	switch (static_cast<RtgiGridCacheGroup>(group)) {
	case RtgiGridCacheGroup::Format: return "format";
	case RtgiGridCacheGroup::Shader: return "shader";
	case RtgiGridCacheGroup::Grid: return "grid";
	case RtgiGridCacheGroup::Bake: return "bake";
	case RtgiGridCacheGroup::Instances: return "instances";
	case RtgiGridCacheGroup::Geometry: return "geometry";
	case RtgiGridCacheGroup::Masks: return "masks";
	case RtgiGridCacheGroup::AlphaMaps: return "alphaMaps";
	case RtgiGridCacheGroup::Lights: return "lights";
	case RtgiGridCacheGroup::Lighting: return "lighting";
	case RtgiGridCacheGroup::Sky: return "sky";
	case RtgiGridCacheGroup::Transforms: return "transforms";
	case RtgiGridCacheGroup::Wet: return "wet";
	case RtgiGridCacheGroup::Specular: return "specular";
	case RtgiGridCacheGroup::Emissive: return "emissive";
	}
	return "unknown";
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（逐组小端序列化 + 15 组哈希 + 总键）。 */
RtgiGridCacheKey rtgiGridCacheKeyWithVersions(const RtgiBakeInput& input,
	const RtgiGridCacheKeyMeta& meta, uint32_t formatVersion, uint32_t bakerVersion) {
	RtgiGridCacheKey key;
	std::vector<uint8_t> b;
	auto& groups = key.groups;
	const auto setGroup = [&](RtgiGridCacheGroup g) {
		groups[static_cast<uint32_t>(g)] = hashGroup(b);
		b.clear();
	};

	// 0 Format：magic + 两个版本 + 打包/射线常量。
	putBytes(b, kRtgiGridCacheMagic.data(), kRtgiGridCacheMagic.size());
	putU32(b, formatVersion);
	putU32(b, bakerVersion);
	putU32(b, kRtgiGridCacheGroupCount);
	putU32(b, kGridPlaneCount);
	putU32(b, kGridCellFloats);
	putU32(b, kGridRayMultiplier);
	setGroup(RtgiGridCacheGroup::Format);
	// 1 Shader：实际加载的 SPV 字节内容身份。
	putU64(b, meta.shaderContentSize);
	putU64(b, meta.shaderContentHash);
	setGroup(RtgiGridCacheGroup::Shader);
	// 2 Grid：RT 相对空间 AABB（double 位模式）+ 格点/射线数。
	putDouble(b, input.params.aabbMin.x);
	putDouble(b, input.params.aabbMin.y);
	putDouble(b, input.params.aabbMin.z);
	putDouble(b, input.params.aabbMax.x);
	putDouble(b, input.params.aabbMax.y);
	putDouble(b, input.params.aabbMax.z);
	putU32(b, input.params.resX);
	putU32(b, input.params.resY);
	putU32(b, input.params.resZ);
	putU32(b, input.params.raysPerProbe);
	setGroup(RtgiGridCacheGroup::Grid);
	// 3 Bake：修正轮数 / 远界 / skyNee / 发射色注入通道。
	putU32(b, input.fieldIterations);
	putFloat(b, input.tMax);
	putU32(b, input.skyNee ? 1u : 0u);
	putU32(b, input.debugEmitRgbCycle ? 1u : 0u);
	setGroup(RtgiGridCacheGroup::Bake);
		// 4 Instances：实例数 + 逐实例静态派生材质表（全字段入键；r/g/b 保留 baseColorFactor）。
	putU32(b, input.instanceCount);
	for (const auto& c : input.instanceColors)
		putProbeGridColor(b, c);
	setGroup(RtgiGridCacheGroup::Instances);
	// 5 Geometry：逐实例 stride/objectSlot/拓扑/CPU 内容键（**不含 vertexAddress**）。
	putU32(b, static_cast<uint32_t>(input.instanceGeometries.size()));
	for (const auto& g : input.instanceGeometries) {
		putU32(b, g.vertexStride);
		putU32(b, g.objectSlot);
		putU32(b, g.vertexCount);
		putU32(b, g.triangleCount);
		putU32(b, g.indexCount);
		putU64(b, g.meshContentKey);
	}
	setGroup(RtgiGridCacheGroup::Geometry);
	// 6 Masks：逐实例 alpha-test 输入。
	putU32(b, static_cast<uint32_t>(input.instanceMasks.size()));
	for (const auto& m : input.instanceMasks) {
		putU32(b, m.textureId);
		putU32(b, m.ormTextureId);
		putFloat(b, m.alphaCutoff);
		putU32(b, m.isMask ? 1u : 0u);
		putFloat(b, m.alphaBelow);
	}
	setGroup(RtgiGridCacheGroup::Masks);
	// 7 AlphaMaps：MASK 纹理 alpha 平面内容。
	putU32(b, static_cast<uint32_t>(input.maskAlphaMaps.size()));
	for (const auto& m : input.maskAlphaMaps) {
		putU32(b, m.textureId);
		putU32(b, m.width);
		putU32(b, m.height);
		putU64(b, static_cast<uint64_t>(m.alpha.size()));
		putBytes(b, m.alpha.data(), m.alpha.size());
	}
	setGroup(RtgiGridCacheGroup::AlphaMaps);
	// 8 Lights：静态灯数组全字段。
	putU64(b, static_cast<uint64_t>(input.lights.size()));
	for (const auto& l : input.lights)
		putLight(b, l);
	setGroup(RtgiGridCacheGroup::Lights);
	// 9 Lighting：太阳/ambient/envIntensity。
	putVec3(b, input.sunDirection);
	putVec3(b, input.sunColor);
	putVec3(b, input.ambient);
	putFloat(b, input.envIntensity);
	setGroup(RtgiGridCacheGroup::Lighting);
	// 10 Sky：HDR 字节内容 + 天空表形状 + NEE 阈值。
	putU64(b, meta.skyHdrContentSize);
	putU64(b, meta.skyHdrContentHash);
	putU32(b, kSkyTableBaseFaces);
	putU32(b, kSkyTableCellsPerBase);
	putFloat(b, kSkyNeeMinFluxFraction);
	setGroup(RtgiGridCacheGroup::Sky);
	// 11 Transforms：逐实例 TLAS 世界矩阵（16 float，列主序 m[c][r]；无设备地址）。
	putU32(b, static_cast<uint32_t>(input.instanceTransforms.size()));
	for (const auto& m : input.instanceTransforms)
		for (int c = 0; c < 4; ++c)
			for (int r = 0; r < 4; ++r)
				putFloat(b, m[c][r]);
	setGroup(RtgiGridCacheGroup::Transforms);
	// 12 Wet：命中面湿面调制（A3c 收尾）。序列化 GPU 实际读的那份 48B 记录的全部非 pad 字段
	// （WetTuning 六枚 + ssrGate 两枚 + sceneRadius + rtToWetAnchor xz）⟹ 改任一枚必换键，
	// 不会错吃旧烘焙；rtToWetAnchor 由 rtOrigin 与 wetSceneAnchor 在 double 域做差后收窄。
	putWetRecord(b, input);
	setGroup(RtgiGridCacheGroup::Wet);
	// 13 Specular（C2c-4）：镜面开关/精度分档/设备探针容量 + 三枚镜面 SPV 内容身份。
	putSpecularKeyFields(b, input, meta);
	setGroup(RtgiGridCacheGroup::Specular);
	// 14 Emissive（方案 A）：自发光场前置并入 F0 的开关/scale/range/样本/SPV 身份。
	putEmissiveKeyFields(b, input, meta);
	setGroup(RtgiGridCacheGroup::Emissive);

	finalizeKey(key);
	return key;
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（默认版本常量的键）。 */
RtgiGridCacheKey rtgiGridCacheKey(const RtgiBakeInput& input,
	const RtgiGridCacheKeyMeta& meta) {
	return rtgiGridCacheKeyWithVersions(input, meta, kRtgiGridCacheFormatVersion,
		kRtgiGridCacheBakerVersion);
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（逐组比较返回变化组名）。 */
std::vector<std::string> rtgiGridCacheChangedGroups(const RtgiGridCacheKey& a,
	const RtgiGridCacheKey& b) {
	std::vector<std::string> out;
	for (uint32_t g = 0; g < kRtgiGridCacheGroupCount; ++g)
		if (a.groups[g] != b.groups[g])
			out.emplace_back(rtgiGridCacheGroupName(g));
	return out;
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（64KiB 块链式 FNV，块长 8 的倍数）。 */
bool rtgiGridCacheFileIdentity(const std::string& path, uint64_t& contentHash,
	uint64_t& contentSize) {
	std::ifstream in(path, std::ios::binary);
	if (!in.is_open())
		return false;
	std::vector<uint8_t> buf(65536u);
	uint64_t h = kRtgiHashOffsetBasis;
	uint64_t total = 0;
	while (in) {
		in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
		const std::streamsize got = in.gcount();
		if (got <= 0)
			break;
		h = rtgiHashWords(buf.data(), static_cast<size_t>(got), h);
		total += static_cast<uint64_t>(got);
	}
	if (in.bad() || (!in.eof() && in.fail()))
		return false;
	contentHash = h;
	contentSize = total;
	return true;
}

/** 内部（`:cache_disk` 用）：整读文件；0 字节是合法结果，失败清空返回 false。 */
export bool rtgiCacheReadWholeFile(const std::string& path, std::vector<uint8_t>& bytes) {
	bytes.clear();
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in.is_open())
		return false;
	const std::streamoff size = in.tellg();
	if (size < 0)
		return false;
	bytes.resize(static_cast<size_t>(size));
	if (size > 0) {
		in.seekg(0);
		in.read(reinterpret_cast<char*>(bytes.data()), size);
		if (!in) {
			bytes.clear();
			return false;
		}
	}
	return true;
}

/** 内部（`:cache_disk` 用）：按磁盘契约拼 200B 头（15 组哈希）。 */
export std::vector<uint8_t> rtgiCacheBuildHeader(const RtgiGridCacheKey& key,
	const RtgiGridParams& params, uint32_t fieldIterations, uint64_t payloadBytes,
	uint64_t payloadHash) {
	std::vector<uint8_t> header(kRtgiGridCacheHeaderBytes, 0u);
	for (size_t i = 0; i < kRtgiGridCacheMagic.size(); ++i)
		header[i] = static_cast<uint8_t>(kRtgiGridCacheMagic[i]);
	pokeU32(header, 8, kRtgiGridCacheFormatVersion);
	pokeU32(header, 12, kRtgiGridCacheHeaderBytes);
	pokeU64(header, 16, key.hash);
	pokeU64(header, 24, payloadBytes);
	pokeU64(header, 32, payloadHash);
	pokeU32(header, 40, gridProbeCount(params));
	pokeU32(header, 44, params.resX);
	pokeU32(header, 48, params.resY);
	pokeU32(header, 52, params.resZ);
	pokeU32(header, 56, params.raysPerProbe);
	pokeU32(header, 60, fieldIterations);
	pokeU32(header, 64, kRtgiGridCacheGroupCount);
	for (uint32_t g = 0; g < kRtgiGridCacheGroupCount; ++g)
		pokeU64(header, 72u + static_cast<size_t>(g) * 8u, key.groups[g]);
	return header;
}

/** 内部（`:cache_disk` 用）：解析头与期望无关的自洽校验；失败填 reason 返回 false。 */
export bool rtgiCacheParseHeader(const std::vector<uint8_t>& bytes, RtgiCacheHeaderView& out,
	std::string& reason) {
	if (bytes.size() < kRtgiGridCacheHeaderBytes) {
		reason = fmt::format("文件过短（{} B < 头 {} B）", bytes.size(),
			kRtgiGridCacheHeaderBytes);
		return false;
	}
	const std::string_view magic(reinterpret_cast<const char*>(bytes.data()), 8);
	if (magic != kRtgiGridCacheMagic) {
		reason = "magic 不符（不是 RTGI 网格缓存文件）";
		return false;
	}
	const uint32_t version = getU32(bytes, 8);
	if (version != kRtgiGridCacheFormatVersion) {
		reason = fmt::format("版本 v{} ≠ v{}", version, kRtgiGridCacheFormatVersion);
		return false;
	}
	if (getU32(bytes, 12) != kRtgiGridCacheHeaderBytes) {
		reason = fmt::format("头长度 {} ≠ {}", getU32(bytes, 12), kRtgiGridCacheHeaderBytes);
		return false;
	}
	if (getU32(bytes, 64) != kRtgiGridCacheGroupCount) {
		reason = fmt::format("键分组数 {} ≠ {}", getU32(bytes, 64), kRtgiGridCacheGroupCount);
		return false;
	}
	out.keyHash = getU64(bytes, 16);
	out.payloadBytes = getU64(bytes, 24);
	out.payloadHash = getU64(bytes, 32);
	out.probeCount = getU32(bytes, 40);
	out.resX = getU32(bytes, 44);
	out.resY = getU32(bytes, 48);
	out.resZ = getU32(bytes, 52);
	out.raysPerProbe = getU32(bytes, 56);
	out.fieldIterations = getU32(bytes, 60);
	for (uint32_t g = 0; g < kRtgiGridCacheGroupCount; ++g)
		out.groupHashes[g] = getU64(bytes, 72u + static_cast<size_t>(g) * 8u);
	return true;
}

/** 内部（`:cache_disk` 用）：把浮点平面编码成小端 payload 字节。 */
export std::vector<uint8_t> rtgiCacheEncodePayload(const std::vector<float>& planes) {
	std::vector<uint8_t> bytes;
	bytes.reserve(planes.size() * sizeof(float));
	for (const float v : planes)
		putFloat(bytes, v);
	return bytes;
}

/** 内部（`:cache_disk` 用）：把 payload 字节按位解码回 float。 */
export std::vector<float> rtgiCacheDecodePayload(const std::vector<uint8_t>& bytes, size_t off,
	size_t len) {
	std::vector<float> out(len / sizeof(float));
	for (size_t i = 0; i < out.size(); ++i)
		out[i] = std::bit_cast<float>(getU32(bytes, off + i * 4u));
	return out;
}


}  // namespace Knodax
