module;
export module static_point_shadow_math;

import kdxglm;
import kdxstd;
import scene_context;  // Light / LightMobility（静态点光选择）

/**
 * static_point_shadow_math —— 静态点光八面体阴影图集的**纯数学与持久化缓存层**
 * （kdxbase，《光栅直接光计划》docs/raster_di_plan.md 阶段 2 批 2A）。
 *
 * ## 为什么住 kdxbase（AGENTS 分层判据：这段逻辑需不需要一个 VkDevice 才能跑）
 * 不需要 —— 输入是灯记录 / 单位方向 / 一段 CPU texel 数组，输出是 uv / 单位方向 /
 * 选灯元数据 / FNV 键 / 磁盘字节，纯算术与文件 IO。判据 = `tests/test_static_point_shadow.cppm`
 * 毫秒级可跑。shader 侧 `static_point_shadow.slang` / `static_point_shadow_bake.comp.slang`
 * 用同一份八面体映射数学（`staticPointOctEncode` / `staticPointOctDecode`），两侧必须同步改。
 *
 * ## 八面体映射（Cigolle 2014 标准单位八面体）
 * - 编码：`dir` 先安全归一化（零向量回落 +Z，防除零），除 `|x|+|y|+|z|` 后按 `p.z < 0`
 *   折叠 `p.xy = (1 - |p.yx|) * signNotZero(p.xy)`，最后映射到 `[0, 1]²`。
 * - 解码：`uv → f = uv*2 - 1`，重建 `n = (f.x, f.y, 1 - |f.x| - |f.y|)`，负 z 半区
 *   沿 `t = max(-n.z, 0)` 平移 `n.xy` 后归一化。
 * 编码/解码互逆（球面往返误差 < 1e-5），且与 shader 逐式一致。
 *
 * ## 磁盘缓存格式（小端、宿主 ABI 无关，固定 48B 头 + 紧凑 uint16 payload）
 * ```
 *  0  char[8]  magic        = "KDXSPS01"
 *  8  uint32   formatVersion
 * 12  uint32   bakerVersion
 * 16  uint64   cacheKey
 * 24  uint32   layerCount
 * 28  uint32   atlasRes
 * 32  uint64   payloadHash  （packed uint16 payload 的 FNV-1a；与键不同种子）
 * 40  uint64   payloadBytes
 * 48  payload：layerCount × atlasRes² × uint16，逐 texel 小端
 * ```
 * 命中路径逐项核对 magic / 版本 / 头长 / 文件长 / key / 形状 / payloadHash；键或形状不符 =
 * `RejectedMismatch`，字节损坏/截断/版本不符 = `RejectedCorrupt`。**坏文件/错键文件由
 * load 当场删除**（避免下次重复踩坏文件，同 rtgi_bake 缓存纪律）。
 */

namespace Knodax {

/// 单灯八面体阴影图集默认分辨率（256×256 `R16_UNORM` = 128 KB/层）。
export inline constexpr uint32_t kStaticPointShadowDefaultRes = 256u;
/// 静态点光缓存文件格式版本（头部字段布局变更才抬）。
export inline constexpr uint32_t kStaticPointShadowFormatVersion = 1u;
/// 静态点光烘焙器版本（烘焙数学/射线语义变更才抬）。
export inline constexpr uint32_t kStaticPointShadowBakerVersion = 1u;
/// 缓存文件 magic（8 字节，无 NUL；逐字节比较）。
export inline constexpr char kStaticPointShadowMagic[8] = {'K', 'D', 'X', 'S', 'P', 'S', '0', '1'};

/**
 * 静态点光元数据（与 GPU `StaticPointShadowEntry` 逐字段一致，16B scalar layout）。
 */
export struct StaticPointShadowMetaCpu {
	int32_t layer = -1;      ///< >= 0 = 图集数组层；< 0 = 无静态阴影图
	float normalBias = 0.0f; ///< 世界空间法线防自遮挡抬升（米）
	float invRange = 0.0f;   ///< 1.0 / range
	float atlasRes = 0.0f;   ///< 单层分辨率
};
static_assert(sizeof(StaticPointShadowMetaCpu) == 16,
	"StaticPointShadowMetaCpu 必须与 GPU StaticPointShadowEntry 同为 16B");

/**
 * 一盏被选入静态图集烘焙的静态点光（位置已收窄为渲染相对空间 float）。
 */
export struct StaticPointShadowLightInfo {
	uint32_t lightIndex = 0;   ///< 前向灯数组下标（= Light::index）
	glm::vec3 position{0.0f};  ///< 渲染相对世界位置（L.position - origin 收窄）
	float range = 0.0f;        ///< 衰减半径（米）
	float radius = 0.0f;       ///< 发光体半径（米；0 = 理想点光）
	int32_t ownerSlot = -1;    ///< 自发光灯具所属实例槽（<0 = 无主）
};

/**
 * 静态点光选择结果：选中的灯列表 + 按前向灯下标排布的元数据数组。
 */
export struct StaticPointShadowSelection {
	std::vector<StaticPointShadowLightInfo> lights;  ///< 按 lightIndex 升序，layer = 下标
	std::vector<StaticPointShadowMetaCpu> meta;      ///< 大小 = max(灯数, maxIndex+1)
};

/**
 * 缓存读取状态。
 */
export enum class StaticPointShadowCacheStatus : uint8_t {
	Hit = 0,             ///< 命中并读回 texels
	MissMissing = 1,     ///< 文件不存在（正常冷启动）
	RejectedCorrupt = 2, ///< magic/版本/长度/校验和坏（已删除）
	RejectedMismatch = 3 ///< 键或图集形状不符（已删除）
};

/**
 * 缓存读取结果（失败时 `reason` 点名原因，`texels` 为空）。
 */
export struct StaticPointShadowCacheLoadResult {
	StaticPointShadowCacheStatus status = StaticPointShadowCacheStatus::MissMissing;  ///< 状态
	std::string reason;        ///< 失败/未命中原因（命中为空）
	std::vector<uint16_t> texels;  ///< 命中时的层主序 texel 数组
};

namespace {

/// FNV-1a 64 偏移基准（与 rtgi_bake/asset_cache 同族规范值）。
constexpr uint64_t kFnvOffsetBasis = 0xcbf29ce484222325ull;
/// FNV-1a 64 素数。
constexpr uint64_t kFnvPrime = 0x100000001b3ull;
/// payload 校验和种子（与键分开，避免“载荷等于自身键”退化成恒真）。
constexpr uint64_t kPayloadSeed = 0x9ddfea08eb382d69ull;
/// 缓存头固定字节数。
constexpr size_t kCacheHeaderBytes = 48u;
/// 安全归一化阈值（零向量回落 +Z）。
constexpr float kDirEps = 1e-8f;

/** FNV-1a 单字节步。 */
inline void fnvByte(uint64_t& h, uint8_t b) {
	h = (h ^ static_cast<uint64_t>(b)) * kFnvPrime;
}

/** FNV-1a 小端 u32。 */
inline void fnvU32(uint64_t& h, uint32_t v) {
	for (uint32_t i = 0u; i < 4u; ++i)
		fnvByte(h, static_cast<uint8_t>((v >> (8u * i)) & 0xffu));
}

/** FNV-1a 小端 u64。 */
inline void fnvU64(uint64_t& h, uint64_t v) {
	for (uint32_t i = 0u; i < 8u; ++i)
		fnvByte(h, static_cast<uint8_t>((v >> (8u * i)) & 0xffu));
}

/** FNV-1a float 位模式（跨宿主逐位确定）。 */
inline void fnvFloat(uint64_t& h, float v) {
	fnvU32(h, std::bit_cast<uint32_t>(v));
}

/** FNV-1a 对一段字节（按 8 字节字折叠，尾字节逐字节）。 */
uint64_t fnvBytes(const uint8_t* data, size_t size, uint64_t seed) {
	constexpr size_t kWord = 8u;
	uint64_t h = seed;
	size_t i = 0u;
	for (; size - i >= kWord; i += kWord) {
		uint64_t w = 0u;
		for (size_t k = 0u; k < kWord; ++k)
			w |= static_cast<uint64_t>(data[i + k]) << (8u * k);
		h = (h ^ w) * kFnvPrime;
	}
	for (; i < size; ++i)
		fnvByte(h, data[i]);
	return h;
}

/** 小端写 u32 到定长缓冲。 */
inline void pokeU32(uint8_t* p, uint32_t v) {
	for (uint32_t i = 0u; i < 4u; ++i)
		p[i] = static_cast<uint8_t>((v >> (8u * i)) & 0xffu);
}

/** 小端写 u64 到定长缓冲。 */
inline void pokeU64(uint8_t* p, uint64_t v) {
	for (uint32_t i = 0u; i < 8u; ++i)
		p[i] = static_cast<uint8_t>((v >> (8u * i)) & 0xffu);
}

/** 小端读 u32（调用方保证 offset+4 <= size）。 */
inline uint32_t getU32(const std::vector<uint8_t>& b, size_t off) {
	uint32_t v = 0u;
	for (uint32_t i = 0u; i < 4u; ++i)
		v |= static_cast<uint32_t>(b[off + i]) << (8u * i);
	return v;
}

/** 小端读 u64（调用方保证 offset+8 <= size）。 */
inline uint64_t getU64(const std::vector<uint8_t>& b, size_t off) {
	uint64_t v = 0u;
	for (uint32_t i = 0u; i < 8u; ++i)
		v |= static_cast<uint64_t>(b[off + i]) << (8u * i);
	return v;
}

/** 进程内写序号（同目录唯一 tmp 名后缀）。 */
size_t nextTmpSeq() {
	static size_t seq = 0u;
	return ++seq;
}

/** 进程盐 = 静态变量地址（PIE+ASLR；只防临时名碰撞）。 */
size_t processSalt() {
	static const size_t anchor = 0u;
	return reinterpret_cast<size_t>(&anchor);
}

/**
 * 内存中的缓存头字段。
 */
struct CacheHeader {
	uint64_t cacheKey = 0u;
	uint32_t layerCount = 0u;
	uint32_t atlasRes = 0u;
	uint64_t payloadHash = 0u;
	uint64_t payloadBytes = 0u;
};

/** 拼 48B 头（小端）。 */
std::array<uint8_t, kCacheHeaderBytes> buildHeader(const CacheHeader& h) {
	std::array<uint8_t, kCacheHeaderBytes> out{};
	for (size_t i = 0u; i < 8u; ++i)
		out[i] = static_cast<uint8_t>(kStaticPointShadowMagic[i]);
	pokeU32(out.data() + 8, kStaticPointShadowFormatVersion);
	pokeU32(out.data() + 12, kStaticPointShadowBakerVersion);
	pokeU64(out.data() + 16, h.cacheKey);
	pokeU32(out.data() + 24, h.layerCount);
	pokeU32(out.data() + 28, h.atlasRes);
	pokeU64(out.data() + 32, h.payloadHash);
	pokeU64(out.data() + 40, h.payloadBytes);
	return out;
}

/** 拒绝原因格式化（尽量零外部依赖，纯 std::string）。 */
std::string reasonU64(std::string_view prefix, uint64_t got, uint64_t want) {
	return std::string(prefix) + std::to_string(got) + " != " + std::to_string(want);
}

/** 删除坏/不匹配缓存文件（失败不抛）。 */
void removeQuietly(const std::filesystem::path& file) {
	std::error_code ec;
	std::filesystem::remove(file, ec);
}

/** 构造拒绝结果并删除文件。 */
StaticPointShadowCacheLoadResult reject(const std::filesystem::path& file,
	StaticPointShadowCacheStatus status, std::string reason) {
	StaticPointShadowCacheLoadResult out;
	out.status = status;
	out.reason = std::move(reason);
	removeQuietly(file);
	return out;
}

/** 整读文件；失败返回 false 并清空。 */
bool readWholeFile(const std::filesystem::path& file, std::vector<uint8_t>& bytes) {
	bytes.clear();
	std::ifstream in(file, std::ios::binary | std::ios::ate);
	if (!in.is_open())
		return false;
	const std::streamoff size = in.tellg();
	if (size < 0)
		return false;
	bytes.resize(static_cast<size_t>(size));
	if (size > 0) {
		in.seekg(0);
		in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
		if (!in) {
			bytes.clear();
			return false;
		}
	}
	return true;
}

/**
 * 头部校验结果：`reason` 为空 = 通过。
 */
struct HeaderCheck {
	std::string reason;
	StaticPointShadowCacheStatus status = StaticPointShadowCacheStatus::RejectedCorrupt;
};

/** 按违反的类别填拒绝结果。 */
HeaderCheck headerReject(StaticPointShadowCacheStatus status, std::string reason) {
	return HeaderCheck{std::move(reason), status};
}

/** 解析并校验头字段（不碰 payload）→ reason 为空 = 头自洽。 */
HeaderCheck parseHeader(const std::vector<uint8_t>& bytes, uint64_t expectedKey,
	uint32_t expectedLayers, uint32_t expectedRes, CacheHeader& out) {
	const auto corrupt = [](std::string why) {
		return headerReject(StaticPointShadowCacheStatus::RejectedCorrupt, std::move(why));
	};
	const auto mismatch = [](std::string why) {
		return headerReject(StaticPointShadowCacheStatus::RejectedMismatch, std::move(why));
	};
	if (bytes.size() < kCacheHeaderBytes)
		return corrupt("文件过短（" + std::to_string(bytes.size()) + " B < 头 "
			+ std::to_string(kCacheHeaderBytes) + " B）");
	for (size_t i = 0u; i < 8u; ++i)
		if (static_cast<char>(bytes[i]) != kStaticPointShadowMagic[i])
			return corrupt("magic 不符（不是静态点光阴影缓存文件）");
	const uint32_t fmt = getU32(bytes, 8u);
	if (fmt != kStaticPointShadowFormatVersion)
		return corrupt(reasonU64("formatVersion ", fmt, kStaticPointShadowFormatVersion));
	const uint32_t baker = getU32(bytes, 12u);
	if (baker != kStaticPointShadowBakerVersion)
		return corrupt(reasonU64("bakerVersion ", baker, kStaticPointShadowBakerVersion));
	out.cacheKey = getU64(bytes, 16u);
	out.layerCount = getU32(bytes, 24u);
	out.atlasRes = getU32(bytes, 28u);
	out.payloadHash = getU64(bytes, 32u);
	out.payloadBytes = getU64(bytes, 40u);
	if (out.cacheKey != expectedKey)
		return mismatch("cacheKey 不符（" + std::to_string(out.cacheKey) + " != "
			+ std::to_string(expectedKey) + "，文件改错名/键已变）");
	if (out.layerCount != expectedLayers || out.atlasRes != expectedRes)
		return mismatch("图集形状不符（头 " + std::to_string(out.layerCount) + "x"
			+ std::to_string(out.atlasRes) + "；期望 " + std::to_string(expectedLayers) + "x"
			+ std::to_string(expectedRes) + "）");
	const uint64_t expectedBytes = static_cast<uint64_t>(expectedLayers)
		* static_cast<uint64_t>(expectedRes) * static_cast<uint64_t>(expectedRes) * 2u;
	if (out.payloadBytes != expectedBytes)
		return corrupt(reasonU64("payloadBytes ", out.payloadBytes, expectedBytes));
	if (bytes.size() != kCacheHeaderBytes + out.payloadBytes)
		return corrupt("文件长度不符（" + std::to_string(bytes.size()) + " B != 头 "
			+ std::to_string(kCacheHeaderBytes) + " + payload "
			+ std::to_string(out.payloadBytes) + "）");
	return {};
}

/** 把 uint16 texels 编成小端字节（顺带得到 payload 字节串）。 */
std::vector<uint8_t> encodePayload(std::span<const uint16_t> texels) {
	std::vector<uint8_t> bytes;
	bytes.resize(texels.size() * 2u);
	for (size_t i = 0u; i < texels.size(); ++i) {
		bytes[i * 2u] = static_cast<uint8_t>(texels[i] & 0xffu);
		bytes[i * 2u + 1u] = static_cast<uint8_t>((texels[i] >> 8u) & 0xffu);
	}
	return bytes;
}

/** 小端字节 → uint16 texels。 */
std::vector<uint16_t> decodePayload(const std::vector<uint8_t>& bytes) {
	const size_t count = (bytes.size() - kCacheHeaderBytes) / 2u;
	std::vector<uint16_t> texels(count);
	for (size_t i = 0u; i < count; ++i) {
		const size_t off = kCacheHeaderBytes + i * 2u;
		texels[i] = static_cast<uint16_t>(bytes[off])
			| static_cast<uint16_t>(static_cast<uint16_t>(bytes[off + 1u]) << 8u);
	}
	return texels;
}

/** 同目录原子写：tmp 写入 + rename；失败填 errOut。 */
bool writeAtomic(const std::filesystem::path& file, std::span<const uint8_t> header,
	std::span<const uint8_t> payload, std::string& errOut) {
	const std::filesystem::path parent = file.parent_path();
	if (!parent.empty()) {
		std::error_code dirEc;
		std::filesystem::create_directories(parent, dirEc);
		if (dirEc) {
			errOut = "创建缓存目录失败：" + parent.string();
			return false;
		}
	}
	const std::filesystem::path tmp = file.string() + "." + std::to_string(nextTmpSeq())
		+ "." + std::to_string(processSalt()) + ".tmp";
	{
		std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
		if (!out.is_open()) {
			errOut = "打不开临时文件：" + tmp.string();
			return false;
		}
		out.write(reinterpret_cast<const char*>(header.data()),
			static_cast<std::streamsize>(header.size()));
		out.write(reinterpret_cast<const char*>(payload.data()),
			static_cast<std::streamsize>(payload.size()));
		out.close();
		if (!out) {
			std::error_code rmEc;
			std::filesystem::remove(tmp, rmEc);
			errOut = "写临时文件未完成：" + tmp.string();
			return false;
		}
	}
	std::error_code renameEc;
	std::filesystem::rename(tmp, file, renameEc);
	if (!renameEc)
		return true;
	std::error_code rmEc;
	std::filesystem::remove(tmp, rmEc);
	errOut = "rename 到目标文件失败：" + file.string();
	return false;
}

}  // namespace

/**
 * 单位八面体方向 → 图集 uv（Cigolle 2014 标准形式，与 shader 逐式一致）。
 *
 * 内部先安全归一化（零向量回落 +Z，防除零），`p.z < 0` 半区按
 * `(1 - |p.yx|) * signNotZero(p.xy)` 折叠，最后映射到 `[0, 1]²`。
 * @param dir 世界方向（任意长度；零向量安全）
 * @return 图集 uv（`[0, 1]²`）
 */
export glm::vec2 staticPointOctEncode(glm::vec3 dir) {
	const float len = glm::length(dir);
	if (len > kDirEps)
		dir /= len;
	else
		dir = glm::vec3(0.0f, 0.0f, 1.0f);
	glm::vec3 p = dir / (std::abs(dir.x) + std::abs(dir.y) + std::abs(dir.z));
	if (p.z < 0.0f) {
		const float oldX = p.x;
		const float oldY = p.y;
		p.x = (1.0f - std::abs(oldY)) * (oldX >= 0.0f ? 1.0f : -1.0f);
		p.y = (1.0f - std::abs(oldX)) * (oldY >= 0.0f ? 1.0f : -1.0f);
	}
	return glm::vec2(p.x * 0.5f + 0.5f, p.y * 0.5f + 0.5f);
}

/**
 * 图集 uv → 单位八面体方向（与 shader 逐式一致）。
 *
 * @param uv 图集 uv（`[0, 1]²`；越界输入按公式照算，不另行夹取）
 * @return 单位方向
 */
export glm::vec3 staticPointOctDecode(glm::vec2 uv) {
	const glm::vec2 f = uv * 2.0f - 1.0f;
	glm::vec3 n(f.x, f.y, 1.0f - std::abs(f.x) - std::abs(f.y));
	const float t = std::max(-n.z, 0.0f);
	n.x += n.x >= 0.0f ? -t : t;
	n.y += n.y >= 0.0f ? -t : t;
	return glm::normalize(n);
}

/**
 * 从场景灯记录中挑选静态点光并生成按前向灯下标排布的元数据。
 *
 * 严格过滤：仅 `type == 1 && mobility == Static && range > 0 && color 有正分量 &&
 * intensity > 0` 的灯收入；动态点光、定向光、零光强/零范围/黑灯一律 `layer = -1`。
 * 收入灯按 `Light::index` 升序稳定分层（`layer = 0,1,2,...`），位置按 `L.position - origin`
 * 收窄到渲染相对 float；`normalBias = clamp(range * 0.003, 0.015, 0.08)`。
 * @param lights   场景灯记录（`Light::index` 为前向灯数组下标）
 * @param origin   渲染原点（绝对层 double；仅从灯位置里减一次）
 * @param atlasRes 单层图集分辨率（写入 meta.atlasRes）
 * @return 选中灯列表 + 大小为 `max(灯数, maxIndex+1)` 的 meta（未选中槽默认 `layer=-1`）
 */
export StaticPointShadowSelection selectStaticPointShadowLights(
	std::span<const Light> lights, const glm::dvec3& origin, uint32_t atlasRes) {
	StaticPointShadowSelection out;
	uint32_t maxIndex = 0u;
	bool any = false;
	std::vector<const Light*> selected;
	for (const Light& l : lights) {
		if (!any || l.index > maxIndex) {
			maxIndex = l.index;
			any = true;
		}
		const bool valid = l.type == 1u && l.mobility == LightMobility::Static
			&& l.range > 0.0f && (l.color.r > 0.0f || l.color.g > 0.0f || l.color.b > 0.0f)
			&& l.intensity > 0.0f;
		if (valid)
			selected.push_back(&l);
	}
	if (!any)
		return out;
	std::stable_sort(selected.begin(), selected.end(),
		[](const Light* a, const Light* b) { return a->index < b->index; });
	out.meta.assign(static_cast<size_t>(maxIndex) + 1u, StaticPointShadowMetaCpu{});
	for (const Light* l : selected) {
		const int32_t layer = static_cast<int32_t>(out.lights.size());
		StaticPointShadowLightInfo info;
		info.lightIndex = l->index;
		info.position = glm::vec3(l->position - origin);
		info.range = l->range;
		info.radius = l->radius;
		info.ownerSlot = l->ownerSlot;
		out.lights.push_back(info);
		StaticPointShadowMetaCpu m;
		m.layer = layer;
		m.normalBias = std::clamp(l->range * 0.003f, 0.015f, 0.08f);
		m.invRange = 1.0f / l->range;
		m.atlasRes = static_cast<float>(atlasRes);
		out.meta[l->index] = m;
	}
	return out;
}

/**
 * 计算静态点光阴影图集的持久化缓存键（FNV-1a 64）。
 *
 * 折叠 `formatVersion` / `bakerVersion` / `atlasRes` / `staticGeomHash` / 灯数量及逐灯
 * `lightIndex` / `position` / `range` / `radius` / `ownerSlot`；全部显式小端字节序，
 * 浮点按位模式折叠（跨宿主确定）。
 * @param staticGeomHash 静态几何指纹（与统一场景辐亮度场同源）
 * @param lights         选中的静态点光列表（`selectStaticPointShadowLights` 产物）
 * @param atlasRes       单层图集分辨率
 * @return 64 位缓存键
 */
export uint64_t computeStaticPointShadowCacheKey(uint64_t staticGeomHash,
	std::span<const StaticPointShadowLightInfo> lights, uint32_t atlasRes) {
	uint64_t h = kFnvOffsetBasis;
	fnvU32(h, kStaticPointShadowFormatVersion);
	fnvU32(h, kStaticPointShadowBakerVersion);
	fnvU32(h, atlasRes);
	fnvU64(h, staticGeomHash);
	fnvU64(h, static_cast<uint64_t>(lights.size()));
	for (const StaticPointShadowLightInfo& l : lights) {
		fnvU32(h, l.lightIndex);
		fnvFloat(h, l.position.x);
		fnvFloat(h, l.position.y);
		fnvFloat(h, l.position.z);
		fnvFloat(h, l.range);
		fnvFloat(h, l.radius);
		fnvU32(h, std::bit_cast<uint32_t>(l.ownerSlot));
	}
	return h;
}

/**
 * 原子写静态点光阴影缓存文件（同目录 tmp + rename；48B 头 + 小端 uint16 payload）。
 * @param file       目标文件路径
 * @param cacheKey   缓存键（写入头部）
 * @param layerCount 图集层数
 * @param atlasRes   单层分辨率
 * @param texels     layerCount × atlasRes² 个 uint16 深度 texel（层主序）
 * @param[out] errOut 失败原因（成功保持空）
 * @return true = 写盘成功
 */
export bool saveStaticPointShadowCache(const std::filesystem::path& file, uint64_t cacheKey,
	uint32_t layerCount, uint32_t atlasRes, std::span<const uint16_t> texels,
	std::string& errOut) {
	errOut.clear();
	if (atlasRes == 0u) {
		errOut = "atlasRes 为 0";
		return false;
	}
	const uint64_t expectedTexels = static_cast<uint64_t>(layerCount)
		* static_cast<uint64_t>(atlasRes) * static_cast<uint64_t>(atlasRes);
	if (expectedTexels != static_cast<uint64_t>(texels.size())) {
		errOut = "texel 数量不符：" + std::to_string(texels.size()) + " != "
			+ std::to_string(expectedTexels);
		return false;
	}
	const std::vector<uint8_t> payload = encodePayload(texels);
	CacheHeader header;
	header.cacheKey = cacheKey;
	header.layerCount = layerCount;
	header.atlasRes = atlasRes;
	header.payloadBytes = payload.size();
	header.payloadHash = fnvBytes(payload.data(), payload.size(), kPayloadSeed);
	const auto headerBytes = buildHeader(header);
	return writeAtomic(file, headerBytes, payload, errOut);
}

/**
 * 读取并校验静态点光阴影缓存文件；损坏/键或形状不符时**删除文件**并返回拒绝状态。
 *
 * @param file           缓存文件路径
 * @param expectedKey    期望缓存键（`computeStaticPointShadowCacheKey` 产物）
 * @param expectedLayers 期望层数
 * @param expectedRes    期望单层分辨率
 * @return 状态（Hit/MissMissing/RejectedCorrupt/RejectedMismatch）+ 原因 + texels
 */
export StaticPointShadowCacheLoadResult loadStaticPointShadowCache(
	const std::filesystem::path& file, uint64_t expectedKey, uint32_t expectedLayers,
	uint32_t expectedRes) {
	StaticPointShadowCacheLoadResult out;
	std::error_code ec;
	if (!std::filesystem::exists(file, ec)) {
		out.status = StaticPointShadowCacheStatus::MissMissing;
		out.reason = "缓存文件不存在";
		return out;
	}
	std::vector<uint8_t> bytes;
	if (!readWholeFile(file, bytes))
		return reject(file, StaticPointShadowCacheStatus::RejectedCorrupt, "文件读取失败");
	CacheHeader header;
	const HeaderCheck head = parseHeader(bytes, expectedKey, expectedLayers, expectedRes, header);
	if (!head.reason.empty())
		return reject(file, head.status, head.reason);
	const uint64_t gotHash = fnvBytes(bytes.data() + kCacheHeaderBytes,
		static_cast<size_t>(header.payloadBytes), kPayloadSeed);
	if (gotHash != header.payloadHash)
		return reject(file, StaticPointShadowCacheStatus::RejectedCorrupt,
			reasonU64("payloadHash ", gotHash, header.payloadHash));
	out.status = StaticPointShadowCacheStatus::Hit;
	out.texels = decodePayload(bytes);
	return out;
}

}  // namespace Knodax
