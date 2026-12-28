module;
#include <fmt/format.h>  // 校验消息拼装（第三方头，GMF 允许）
export module rtgi_bake:cache_spec;

/**
 * C2c-4：`rtgi_grid` v4 payload 的**镜面缓存段编解码与自洽校验**分区。
 *
 * 与 `:cache` 的缝：`:cache` 管键/漫反射平面/文件头，本分区管可选的 specular 段
 * （64B 段头 + 内嵌 64B 场 header + probe 表 + 两枚 atlas 全 mip 原始字节）。
 * 拆出理由：`:cache` 超过 500 代码行红线且 `rtgiCacheDecodeSpecSection` 逼近 100 行。
 */
import rtgi_bake;  // 分区 impl 显式 import 主接口（clang 不给隐式）
import kdxstd;

namespace Knodax {

/** C2c-4：specular 缓存段固定头字节数（magic/version/present/形状/字节长）。 */
export inline constexpr uint32_t kRtgiCacheSpecSectionHeaderBytes = 64u;
/** C2c-4：specular 缓存段头 magic（ASCII "RSPC"，小端）。 */
export inline constexpr uint32_t kRtgiCacheSpecSectionMagic = 0x43505352u;
/** C2c-4：specular 缓存段头版本。 */
export inline constexpr uint32_t kRtgiCacheSpecSectionVersion = 1u;

namespace {

/** 小端追加 u32。 */
void putU32(std::vector<uint8_t>& b, uint32_t v) {
	for (uint32_t i = 0; i < 4u; ++i)
		b.push_back(static_cast<uint8_t>(v >> (8u * i)));
}

/** 按 float 位模式小端追加。 */
void putFloat(std::vector<uint8_t>& b, float v) {
	putU32(b, std::bit_cast<uint32_t>(v));
}

/** 追加原始字节。 */
void putBytes(std::vector<uint8_t>& b, const void* data, size_t bytes) {
	if (bytes == 0)
		return;
	const auto* p = static_cast<const uint8_t*>(data);
	b.insert(b.end(), p, p + bytes);
}

/** 小端读 u32（调用方保证越界前已校验）。 */
uint32_t getU32(const std::vector<uint8_t>& b, size_t off) {
	uint32_t v = 0;
	for (uint32_t i = 0; i < 4u; ++i)
		v |= static_cast<uint32_t>(b[off + i]) << (8u * i);
	return v;
}

/** 小端读 u64（调用方保证越界前已校验）。 */
uint64_t getU64(const std::vector<uint8_t>& b, size_t off) {
	uint64_t v = 0;
	for (uint32_t i = 0; i < 8u; ++i)
		v |= static_cast<uint64_t>(b[off + i]) << (8u * i);
	return v;
}

/** 小端 poke u32 到定长缓冲。 */
void pokeU32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
	for (uint32_t i = 0; i < 4u; ++i)
		b[off + i] = static_cast<uint8_t>(v >> (8u * i));
}

/** 小端 poke u64 到定长缓冲。 */
void pokeU64(std::vector<uint8_t>& b, size_t off, uint64_t v) {
	for (uint32_t i = 0; i < 8u; ++i)
		b[off + i] = static_cast<uint8_t>(v >> (8u * i));
}

/** 镜面缓存段形状/atlas 字节数校验（空串 = 通过）。 */
std::string specularSectionShapeIssue(const RtgiBakeInput& input,
	const RtgiSpecularCacheSection& s, uint32_t probeCount) {
	if (s.faceSize != input.specularFaceSize || s.mipCount != input.specularMipCount)
		return fmt::format("specular 形状 {}²×{} mip ≠ 输入 {}²×{} mip", s.faceSize, s.mipCount,
			input.specularFaceSize, input.specularMipCount);
	if (s.atlasCount < 1u || s.atlasCount > 2u)
		return fmt::format("atlasCount {} 不在 [1,2]", s.atlasCount);
	if (s.probesPerAtlas == 0u || s.probesPerAtlas > probeCount)
		return fmt::format("probesPerAtlas {} 不在 [1,{}]", s.probesPerAtlas, probeCount);
	const uint32_t count0 = std::min(s.probesPerAtlas, probeCount);
	const uint32_t count1 = probeCount - count0;
	const uint32_t wantAtlases = count1 > 0u ? 2u : 1u;
	if (s.atlasCount != wantAtlases)
		return fmt::format("atlasCount {} ≠ 期望 {}（probeCount={} probesPerAtlas={}）",
			s.atlasCount, wantAtlases, probeCount, s.probesPerAtlas);
	const uint64_t exp0 = rtgiSpecularAtlasBytes(count0, s.faceSize, s.mipCount);
	const uint64_t exp1 = rtgiSpecularAtlasBytes(count1, s.faceSize, s.mipCount);
	if (s.atlas0.size() != exp0)
		return fmt::format("atlas0 字节数 {} ≠ 期望 {}", s.atlas0.size(), exp0);
	if (count1 > 0u)
		return s.atlas1.size() == exp1 ? std::string{}
			: fmt::format("atlas1 字节数 {} ≠ 期望 {}", s.atlas1.size(), exp1);
	return s.atlas1.empty() ? std::string{}
		: fmt::format("atlas1 应为空但 {}B", s.atlas1.size());
}

/** 镜面缓存段内嵌 header 字段校验（空串 = 通过）。 */
std::string specularSectionHeaderIssue(const RtgiBakeInput& input,
	const RtgiSpecularCacheSection& s, uint32_t diffuseProbeCount, uint32_t specProbeCount) {
	const auto& h = s.header;
	if (h.magic != kSceneRadianceFieldMagic)
		return fmt::format("header magic {:#x} ≠ {:#x}", h.magic, kSceneRadianceFieldMagic);
	if (h.version != kSceneRadianceFieldVersion)
		return fmt::format("header version {} ≠ {}", h.version, kSceneRadianceFieldVersion);
	if ((h.flags & kSceneRadianceFieldFlagSpecular) == 0u)
		return "header flags 缺 Specular 位";
	if (h.diffuseProbeCount != diffuseProbeCount || h.specularProbeCount != specProbeCount)
		return fmt::format("header probeCount 不符（diffuse={} specular={} 期望={}/{}）",
			h.diffuseProbeCount, h.specularProbeCount, diffuseProbeCount, specProbeCount);
	const RtgiGridParams specGrid = activeSpecularGridParams(input);
	if (h.specularResX != specGrid.resX || h.specularResY != specGrid.resY
		|| h.specularResZ != specGrid.resZ)
		return fmt::format("header specularRes ({},{},{}) ≠ 期望 ({},{},{})",
			h.specularResX, h.specularResY, h.specularResZ, specGrid.resX, specGrid.resY,
			specGrid.resZ);
	if (h.specularFaceSize != s.faceSize || h.specularMipCount != s.mipCount)
		return "header specularFaceSize/MipCount 与缓存段头不符";
	if (h.specularAtlasLayers != sceneSpecularAtlasLayers(specProbeCount))
		return fmt::format("header specularAtlasLayers {} ≠ {}", h.specularAtlasLayers,
			sceneSpecularAtlasLayers(specProbeCount));
	if (h.specularAtlasProbes != s.probesPerAtlas)
		return fmt::format("header specularAtlasProbes {} ≠ {}", h.specularAtlasProbes,
			s.probesPerAtlas);
	if (h.units != kSceneRadianceFieldUnitsRadianceProjection)
		return fmt::format("header units {} ≠ 0（辐射亮度投影）", h.units);
	if (std::bit_cast<uint32_t>(h.envIntensity) != std::bit_cast<uint32_t>(input.envIntensity))
		return fmt::format("header envIntensity {:.6g} ≠ 输入 {:.6g}", h.envIntensity,
			input.envIntensity);
	return {};
}

/** 镜面缓存段 probe 表校验（空串 = 通过）。 */
std::string specularSectionProbesIssue(const RtgiSpecularCacheSection& s,
	uint32_t probeCount) {
	if (s.probes.size() != probeCount)
		return fmt::format("probe 表长度 {} ≠ {}", s.probes.size(), probeCount);
	for (uint32_t i = 0; i < probeCount; ++i) {
		if (s.probes[i].atlasLayer != i * kSceneSpecularCubeFaceCount)
			return fmt::format("probe {} atlasLayer {} ≠ {}", i, s.probes[i].atlasLayer,
				i * kSceneSpecularCubeFaceCount);
		if (s.probes[i].pad0 != 0u || s.probes[i].pad1 != 0u)
			return fmt::format("probe {} pad0/pad1 非 0", i);
	}
	return {};
}

/** 解析 specular 段的内嵌 header（16×4B 小端）。 */
SceneRadianceFieldHeader decodeSpecHeader(const std::vector<uint8_t>& b, size_t off) {
	return SceneRadianceFieldHeader{
		.magic = getU32(b, off + 0),
		.version = getU32(b, off + 4),
		.flags = getU32(b, off + 8),
		.bounceCount = getU32(b, off + 12),
		.diffuseProbeCount = getU32(b, off + 16),
		.specularProbeCount = getU32(b, off + 20),
		.specularFaceSize = getU32(b, off + 24),
		.specularMipCount = getU32(b, off + 28),
		.specularAtlasLayers = getU32(b, off + 32),
		.skyFallbackMode = getU32(b, off + 36),
		.units = getU32(b, off + 40),
		.envIntensity = std::bit_cast<float>(getU32(b, off + 44)),
		.specularAtlasProbes = getU32(b, off + 48),
		.specularResX = getU32(b, off + 52),
		.specularResY = getU32(b, off + 56),
		.specularResZ = getU32(b, off + 60),
	};
}

/** 解析 specular 段的 probe 表（每项 8×4B 小端）。 */
std::vector<SceneSpecularProbe> decodeSpecProbes(const std::vector<uint8_t>& b, size_t off,
	uint32_t count) {
	std::vector<SceneSpecularProbe> probes(count);
	for (uint32_t i = 0; i < count; ++i) {
		const size_t p = off + static_cast<size_t>(i) * sizeof(SceneSpecularProbe);
		auto& pr = probes[i];
		pr.posX = std::bit_cast<float>(getU32(b, p + 0));
		pr.posY = std::bit_cast<float>(getU32(b, p + 4));
		pr.posZ = std::bit_cast<float>(getU32(b, p + 8));
		pr.radius = std::bit_cast<float>(getU32(b, p + 12));
		pr.atlasLayer = getU32(b, p + 16);
		pr.flags = getU32(b, p + 20);
		pr.pad0 = getU32(b, p + 24);
		pr.pad1 = getU32(b, p + 28);
	}
	return probes;
}

/** 写 specular 段头 64B（present=0 时其余字段保持 0）。 */
void putSpecSectionHeader(std::vector<uint8_t>& out,
	const std::optional<RtgiSpecularCacheSection>& specular) {
	for (uint32_t i = 0; i < 4u; ++i)
		out[i] = static_cast<uint8_t>(kRtgiCacheSpecSectionMagic >> (8u * i));
	pokeU32(out, 4, kRtgiCacheSpecSectionVersion);
	if (!specular.has_value()) {
		pokeU32(out, 8, 0u);
		return;
	}
	const auto& s = *specular;
	const uint32_t probeCount = static_cast<uint32_t>(s.probes.size());
	pokeU32(out, 8, 1u);
	pokeU32(out, 12, s.faceSize);
	pokeU32(out, 16, s.mipCount);
	pokeU32(out, 20, s.atlasCount);
	pokeU32(out, 24, s.probesPerAtlas);
	pokeU32(out, 28, probeCount);
	pokeU64(out, 32, static_cast<uint64_t>(s.atlas0.size()));
	pokeU64(out, 40, static_cast<uint64_t>(s.atlas1.size()));
	pokeU64(out, 48, static_cast<uint64_t>(probeCount) * sizeof(SceneSpecularProbe));
	pokeU32(out, 56, static_cast<uint32_t>(sizeof(SceneRadianceFieldHeader)));
	pokeU32(out, 60, 0u);
}

/** 追加内嵌 header 与 probe 表小端字节。 */
void putSpecSectionBody(std::vector<uint8_t>& out, const RtgiSpecularCacheSection& s) {
	const auto putField = [&](uint32_t v) { putU32(out, v); };
	putField(s.header.magic);
	putField(s.header.version);
	putField(s.header.flags);
	putField(s.header.bounceCount);
	putField(s.header.diffuseProbeCount);
	putField(s.header.specularProbeCount);
	putField(s.header.specularFaceSize);
	putField(s.header.specularMipCount);
	putField(s.header.specularAtlasLayers);
	putField(s.header.skyFallbackMode);
	putField(s.header.units);
	putField(std::bit_cast<uint32_t>(s.header.envIntensity));
	putField(s.header.specularAtlasProbes);
	putField(s.header.specularResX);
	putField(s.header.specularResY);
	putField(s.header.specularResZ);
	for (const auto& pr : s.probes) {
		putFloat(out, pr.posX);
		putFloat(out, pr.posY);
		putFloat(out, pr.posZ);
		putFloat(out, pr.radius);
		putU32(out, pr.atlasLayer);
		putU32(out, pr.flags);
		putU32(out, pr.pad0);
		putU32(out, pr.pad1);
	}
}

}  // namespace

/** 契约见主接口声明（缓存段与输入/形状/header/字节数自洽校验）。 */
std::string rtgiSpecularCacheSectionIssue(const RtgiBakeInput& input,
	const RtgiSpecularCacheSection& s) {
	if (!input.specularEnabled)
		return "input.specularEnabled=false（不容许 specular 缓存段）";
	const RtgiGridParams specGrid = activeSpecularGridParams(input);
	const uint32_t diffuseCount = gridProbeCount(input.params);
	const uint32_t specCount = gridProbeCount(specGrid);
	if (diffuseCount == 0u || specCount == 0u)
		return "网格探针数为 0（specular 缓存段无合法形状）";
	if (auto issue = specularSectionShapeIssue(input, s, specCount); !issue.empty())
		return issue;
	if (auto issue = specularSectionHeaderIssue(input, s, diffuseCount, specCount); !issue.empty())
		return issue;
	return specularSectionProbesIssue(s, specCount);
}

/** 内部（`:cache_disk` 用）：把可选镜面缓存段编码成小端字节（present=0 也写 64B 头）。 */
export std::vector<uint8_t> rtgiCacheEncodeSpecSection(
	const std::optional<RtgiSpecularCacheSection>& specular) {
	std::vector<uint8_t> out(kRtgiCacheSpecSectionHeaderBytes, 0u);
	putSpecSectionHeader(out, specular);
	if (!specular.has_value())
		return out;
	const auto& s = *specular;
	putSpecSectionBody(out, s);
	putBytes(out, s.atlas0.data(), s.atlas0.size());
	putBytes(out, s.atlas1.data(), s.atlas1.size());
	return out;
}

/** 内部（`:cache_disk` 用）：从整文件字节 offset 处解析 specular 段；必须恰好吃到文件尾。 */
export bool rtgiCacheDecodeSpecSection(const std::vector<uint8_t>& bytes, size_t offset,
	std::optional<RtgiSpecularCacheSection>& out, std::string& reason) {
	out.reset();
	if (offset > bytes.size() || bytes.size() - offset < kRtgiCacheSpecSectionHeaderBytes) {
		reason = "specular 段头截断（不足 64B）";
		return false;
	}
	if (getU32(bytes, offset) != kRtgiCacheSpecSectionMagic) {
		reason = "specular 段 magic 不符";
		return false;
	}
	if (getU32(bytes, offset + 4) != kRtgiCacheSpecSectionVersion) {
		reason = fmt::format("specular 段版本 v{} ≠ v{}", getU32(bytes, offset + 4),
			kRtgiCacheSpecSectionVersion);
		return false;
	}
	const uint32_t present = getU32(bytes, offset + 8);
	if (present == 0u) {
		if (offset + kRtgiCacheSpecSectionHeaderBytes != bytes.size()) {
			reason = fmt::format("specular present=0 但段头后还有 {} 字节",
				bytes.size() - offset - kRtgiCacheSpecSectionHeaderBytes);
			return false;
		}
		return true;
	}
	if (present != 1u) {
		reason = fmt::format("specular present={} 非法（只允许 0/1）", present);
		return false;
	}
	const uint32_t faceSize = getU32(bytes, offset + 12);
	const uint32_t mipCount = getU32(bytes, offset + 16);
	const uint32_t atlasCount = getU32(bytes, offset + 20);
	const uint32_t probesPerAtlas = getU32(bytes, offset + 24);
	const uint32_t probeCount = getU32(bytes, offset + 28);
	const uint64_t atlas0Bytes = getU64(bytes, offset + 32);
	const uint64_t atlas1Bytes = getU64(bytes, offset + 40);
	const uint64_t probesBytes = getU64(bytes, offset + 48);
	const uint32_t headerBytes = getU32(bytes, offset + 56);
	const uint32_t reserved = getU32(bytes, offset + 60);
	if (headerBytes != sizeof(SceneRadianceFieldHeader) || reserved != 0u
		|| faceSize == 0u || mipCount == 0u || probeCount == 0u
		|| probesBytes != static_cast<uint64_t>(probeCount) * sizeof(SceneSpecularProbe)) {
		reason = fmt::format("specular 段头字段不自洽（face={} mip={} probe={} hdrB={} probesB={}）",
			faceSize, mipCount, probeCount, headerBytes, probesBytes);
		return false;
	}
	const size_t bodyStart = offset + kRtgiCacheSpecSectionHeaderBytes;
	const uint64_t headerAndProbes = sizeof(SceneRadianceFieldHeader) + probesBytes;
	if (atlas0Bytes > bytes.size() || atlas1Bytes > bytes.size()
		|| headerAndProbes > bytes.size()
		|| bodyStart + headerAndProbes + atlas0Bytes > bytes.size()
		|| bodyStart + headerAndProbes + atlas0Bytes + atlas1Bytes != bytes.size()) {
		reason = fmt::format("specular 段字节数超出/不符（文件 {}B，段体 {}B）", bytes.size(),
			headerAndProbes + atlas0Bytes + atlas1Bytes);
		return false;
	}
	RtgiSpecularCacheSection s;
	s.faceSize = faceSize;
	s.mipCount = mipCount;
	s.atlasCount = atlasCount;
	s.probesPerAtlas = probesPerAtlas;
	s.header = decodeSpecHeader(bytes, bodyStart);
	s.probes = decodeSpecProbes(bytes, bodyStart + sizeof(SceneRadianceFieldHeader),
		probeCount);
	const size_t atlasOff = bodyStart + static_cast<size_t>(headerAndProbes);
	s.atlas0.assign(bytes.begin() + static_cast<std::ptrdiff_t>(atlasOff),
		bytes.begin() + static_cast<std::ptrdiff_t>(atlasOff + atlas0Bytes));
	s.atlas1.assign(bytes.begin() + static_cast<std::ptrdiff_t>(atlasOff + atlas0Bytes),
		bytes.begin() + static_cast<std::ptrdiff_t>(atlasOff + atlas0Bytes + atlas1Bytes));
	out = std::move(s);
	return true;
}

}  // namespace Knodax
