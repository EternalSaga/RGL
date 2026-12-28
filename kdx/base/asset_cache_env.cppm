module;
#include <fmt/format.h>     // 文件名/失败消息拼装（第三方头，GMF 允许）
#include <filesystem>       // 缓存目录 + 删除坏文件（GMF 例外清单成员，同 rtgi_probe_impl）
#include <glm/glm.hpp>      // EnvCacheData::sh（主接口的 GMF 不随 import 传播，本 TU 自带一份，同 environment.cppm）
/**
 * asset_cache 的**环境重投影缓存**实现分区（module asset_cache:env;）——P2b。
 *
 * 【这条缝是什么】`loadEnvCubeMapHdr` 最贵的三步（HDR 解码 / SH9 投影 / 6 面 CPU 重投影）是
 * 源字节的纯函数 ⟹ 产物可缓存。本分区只管「SH9 + 6 面 RGBA16F ↔ 磁盘」的存取与自校验；
 * 与 `:impl`（纹理解码 RGBA8 容器）的差别全在**载荷布局与判据**（头部多 faceSize /
 * reprojectVersion 两条核对），箱子（小端 / FNV / 原子写 / 抑制 / 计数）是同一份——住
 * `asset_cache:disk`，校验和口径按任务书要求**复用** `fnvWords`/`payloadChecksum`，不新造第二套。
 *
 * 【格式、键口径、两个版本号为何语义不同】→ `asset_cache.cppm` 文件头（env 一节），此处不重述。
 *
 * 【实现侧才看得见的两条判断】
 * 1. **读盘不整读 201 MB 再切一份**：头部 64 B、SH 144 B、6 面拼接各自顺序读进最终缓冲，
 *    全程只有一份 faces 缓冲（整读 + 拷贝会把峰值内存翻倍到 ~400 MB，而 bistro 那 6 面本来就
 *    是 201 MB 量级）。代价是"文件比声明长"要单独核对（读满 payload 后 peek 一个字节）。
 * 2. **校验和分块链式扫，与整段扫逐位同值**：`fnvWords` 是按 8 字节字折叠 + 尾巴逐字节，
 *    链式（上一块的输出当下一块的 seed）与整段一次扫**当且仅当**每块长度都是 8 的倍数才同值
 *    （`:disk` 的 fnvWords 注释）。这里三块全满足：SH = 144 B、每面 = faceSize²×8 B、
 *    6 面拼接 = 8 的倍数 ⟹ 判据侧「整段扫一遍对拍」与实现侧「分块扫」可以互验（tests 就钉这个）。
 *    🔴 以后若给载荷加非 8 倍数的段（比如 4 字节的什么），链式等值**静默失效**——先回来改这里。
 */
module asset_cache:env;

import asset_cache;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :disk;        // 磁盘容器原语（与 :impl 同一份，口径不分叉）
import kdxstd;
import timing_util;  // steadyNowNs（读盘墙钟口径，与纹理段同一个 counters 字段）

namespace Knodax {
namespace {

/** 环境载荷的缓存目录（`.cache/` 下与 textures 平级；文件格式不同，目录必须分开）。 */
const std::filesystem::path kEnvCacheDir{std::string(disk::kCacheRoot) + "/env"};

/** 容器 magic（8 字节，无 NUL；与纹理容器不同族——两类文件互相冒充时当场被 magic 拒掉）。 */
constexpr std::string_view kMagic = "KDXENV01";

/**
 * 载荷格式版本。**只有 SH9+6 面的字节布局变了才抬**（重投影数学变了抬 kEnvReprojectVersion，
 * 两个版本号语义不同 → 接口文件头）。抬它 = 旧文件被头部核对拒掉 → warn + 删除 + 重建。
 */
constexpr uint32_t kFormatVersion = 1;

/** 头部字节数（固定，payload 从该偏移开始；布局 → asset_cache.cppm「环境缓存格式」一节）。 */
constexpr uint32_t kHeaderBytes = 64;

/** SH9 字节数（9 × vec4 × float = 144，8 的倍数——分块链式校验和的前提之一，见文件头判断 2）。 */
constexpr uint64_t kShBytes = 144;

/** 每 texel 字节数（RGBA16F = 2 × half2；本缓存只承载这一种格式，同纹理侧 bpp 的纪律）。 */
constexpr uint32_t kBytesPerTexel = 8;

/** faceSize 上限（防御：坏头里的 faceSize 直接决定分配大小；8192²×8×6 = 2.4 GB 是明显越界）。 */
constexpr uint32_t kMaxFaceSize = 8192;

/** 面字节数（faceSize² × RGBA16F；恒为 8 的倍数，见文件头判断 2）。 */
uint64_t faceBytes(uint32_t faceSize) {
	return static_cast<uint64_t>(faceSize) * faceSize * kBytesPerTexel;
}

/** 载荷总字节数（SH9 + 6 面拼接）。 */
uint64_t payloadBytesFor(uint32_t faceSize) {
	return kShBytes + 6 * faceBytes(faceSize);
}

/**
 * 键 → 文件名（不含目录，见 envCachePath）。
 * 名字末尾的 `v<N>` **就是** kEnvReprojectVersion（任务书口径：键含重投影版本号）——
 * 与纹理侧「路径布局版本刻意不跟格式版本走」是两种语义（理由 → 接口文件头 env 一节）。
 * @param key 环境缓存键
 * @return 形如 `0e36729e812f0d90-23695717-2048-v1.rgba16f`
 */
std::string fileNameFor(const EnvCacheKey& key) {
	return fmt::format("{:016x}-{}-{}-v{}.rgba16f", key.src.hash, key.src.srcSize, key.faceSize,
		kEnvReprojectVersion);
}

/** 头部解析结果（payload 不在其中）。 */
struct EnvHeader {
	uint32_t faceSize = 0;
	uint64_t payloadBytes = 0;
	uint64_t payloadHash = 0;
	uint32_t srcWidth = 0;
};

/**
 * 解析并校验头部（**不信任磁盘内容**，逐字段核对，同 :impl 的 parseHeader 纪律）。
 * 核对顺序是判据独立性的前提（tests 的 faceSize 用例靠"先于 payloadBytes 自洽核对"构造），
 * 挪顺序前先看 tests/test_asset_cache.cppm 的 env 一节。
 * @param bytes 至少 kHeaderBytes 字节
 * @param key 期望身份（srcSize / srcHash / faceSize 必须逐位相等）
 * @param[out] reason 拒绝原因（成功时不写）
 * @return 头部；任一不符 → nullopt
 */
std::optional<EnvHeader> parseHeader(const uint8_t* bytes, const EnvCacheKey& key,
	std::string& reason) {
	if (std::string_view(reinterpret_cast<const char*>(bytes), 8) != kMagic) {
		reason = "magic 不符（不是环境缓存的文件）";
		return {};
	}
	if (const uint32_t version = disk::getU32(bytes + 8); version != kFormatVersion) {
		reason = fmt::format("版本 v{} ≠ v{}", version, kFormatVersion);
		return {};
	}
	if (disk::getU32(bytes + 20) != kBytesPerTexel) {
		reason = "每 texel 字节数不是 8（本缓存只承载 RGBA16F）";
		return {};
	}
	if (disk::getU64(bytes + 24) != key.src.srcSize) {
		reason = "头部源长度与键不符";
		return {};
	}
	if (disk::getU64(bytes + 32) != key.src.hash) {
		reason = "头部源哈希与键不符（文件被改名 / 拷错）";
		return {};
	}
	if (const uint32_t rv = disk::getU32(bytes + 16); rv != kEnvReprojectVersion) {
		reason = fmt::format("重投影版本 v{} ≠ v{}（重投影/钳位/SH 数学改过，旧产物过期）",
			rv, kEnvReprojectVersion);
		return {};
	}
	EnvHeader h;
	h.faceSize = disk::getU32(bytes + 12);
	h.payloadBytes = disk::getU64(bytes + 40);
	h.payloadHash = disk::getU64(bytes + 48);
	h.srcWidth = disk::getU32(bytes + 56);
	if (h.faceSize == 0 || h.faceSize > kMaxFaceSize) {
		reason = fmt::format("faceSize {} 越界", h.faceSize);
		return {};
	}
	if (h.faceSize != key.faceSize) {
		reason = fmt::format("头部 faceSize {} 与键不符", h.faceSize);
		return {};
	}
	if (h.payloadBytes != payloadBytesFor(h.faceSize)) {
		reason = "头部载荷长度与 faceSize 自相矛盾";
		return {};
	}
	return h;
}

/** 把 SH9 逐 float 小端写进 144 字节缓冲（不 memcpy struct：磁盘格式不跟宿主 ABI 漂）。 */
void shToBytes(const std::array<glm::vec4, 9>& sh, uint8_t* out) {
	for (uint32_t i = 0; i < 9; ++i)
		for (uint32_t c = 0; c < 4; ++c)
			disk::putFloatLE(out + (i * 4 + c) * 4, sh[i][c]);
}

/** 反向：144 字节缓冲 → SH9（与 shToBytes 逐位互逆）。 */
void shFromBytes(const uint8_t* in, std::array<glm::vec4, 9>& sh) {
	for (uint32_t i = 0; i < 9; ++i)
		for (uint32_t c = 0; c < 4; ++c)
			sh[i][c] = disk::getFloatLE(in + (i * 4 + c) * 4);
}

}  // namespace

/** 算环境缓存键（**定义**；哈希口径 = assetCacheKey、faceSize 为何不进哈希见本函数体注释与主接口声明）。 */
EnvCacheKey envCacheKey(const uint8_t* data, size_t size, uint32_t faceSize) {
	// 哈希复用 assetCacheKey（同一族 FNV-1a 8 字节字折叠，任务书口径"不另造"）；faceSize
	// 不参与哈希——它是**键的另一维**（进文件名 + 头部逐位核对），混进哈希只会让"同图不同
	// faceSize"的两个条目在哈希层也分开，而分开靠的仍是核对，不是哈希（同 srcSize 的教训：
	// 承重的永远是逐位核对那一份）。
	return EnvCacheKey{.src = assetCacheKey(data, size), .faceSize = faceSize};
}

/** 读 HDR 文件并算键（**定义**；"读不了 = 无缓存路径"的口径见主接口声明）。 */
std::optional<EnvCacheKey> envCacheKeyFromFile(const std::string& path, uint32_t faceSize) {
	std::vector<uint8_t> bytes;
	if (!disk::readWholeFile(std::filesystem::path{path}, bytes))
		return {};  // 读不了 = 无缓存路径（真错误由 decodeHdr 报，缓存不在这里替它出声）
	return envCacheKey(bytes.data(), bytes.size(), faceSize);
}

/** 键 → 缓存文件相对路径（**定义**；文件名拼法与判据出口的理由见主接口声明）。 */
std::string envCachePath(const EnvCacheKey& key) {
	// 契约是**正斜杠**形态（日志/测试都按 `.cache/env/<file>` 认）；Windows 的
	// path::string() 会吐反斜杠，用 generic_string() 固定跨平台同一份写法
	// （std::ifstream 在 Windows 上同样接受正斜杠）。
	return kEnvCacheDir.generic_string() + "/" + fileNameFor(key);
}

namespace {

/**
 * 读一个环境缓存文件并跑完**全部核对**（头部逐字段 → 总长 → payload 校验和）。
 * 分块读进最终缓冲（文件头判断 1）；校验和分块链式（文件头判断 2）：
 * **seed → SH(144 B) → 6 面拼接**，与 envCacheStore 的链序逐字相同——FNV 吃顺序，
 * 链序反了 = 每次必判"校验和不符" = 缓存静默失效（写多少读多少都重建）。这条纪律的常驻判据
 * = tests/test_asset_cache.cppm 的 env 往返用例（写完立刻读回必须命中）。
 * @return 全部通过 → 产物；任一不符 → nullopt + reason
 */
std::optional<EnvCacheData> readValidatedFile(const std::filesystem::path& path,
	const EnvCacheKey& key, std::string& reason) {
	std::ifstream in{path, std::ios::binary};
	if (!in.is_open()) {
		reason = "读不了（打开失败）";
		return {};
	}
	uint8_t head[kHeaderBytes];
	in.read(reinterpret_cast<char*>(head), kHeaderBytes);
	if (!in) {
		reason = fmt::format("文件不足 {} 字节头部长度", kHeaderBytes);
		return {};
	}
	const auto h = parseHeader(head, key, reason);
	if (!h)
		return {};
	// 总长核对（文件长度 vs 头部声明，同纹理侧"截断"判据；多出来的尾巴同样拒——
	// 只有"恰好等于"才可能是本缓存完整写出的文件）。
	in.seekg(0, std::ios::end);
	const uint64_t fileSize = static_cast<uint64_t>(in.tellg());
	in.seekg(static_cast<std::streamoff>(kHeaderBytes));
	if (fileSize != kHeaderBytes + h->payloadBytes) {
		reason = fmt::format("文件 {} 字节，头部声明 {} 字节（截断或尾部多余）",
			fileSize, kHeaderBytes + h->payloadBytes);
		return {};
	}
	EnvCacheData data;
	data.faceSize = key.faceSize;
	uint8_t shBytes[kShBytes];
	in.read(reinterpret_cast<char*>(shBytes), kShBytes);
	data.faces.resize(static_cast<size_t>(h->payloadBytes - kShBytes));
	in.read(reinterpret_cast<char*>(data.faces.data()),
		static_cast<std::streamsize>(data.faces.size()));
	if (!in) {
		reason = "短读（读满头部声明前 EOF）";
		return {};
	}
	const uint64_t afterSh = disk::fnvWords(shBytes, kShBytes, disk::kPayloadSeed);
	if (const uint64_t got = disk::fnvWords(data.faces.data(), data.faces.size(), afterSh);
		got != h->payloadHash) {
		// 长度对、身份对、头部逐字段全对，**产物字节被改过**——纹理侧 v2 同款判据。
		reason = fmt::format("payload 校验和不符：算得 {:016x}，头部记的 {:016x}"
			"（长度与身份都对 ⟹ 只有产物被改过）",
			got, h->payloadHash);
		return {};
	}
	shFromBytes(shBytes, data.sh);
	data.srcWidth = h->srcWidth;
	return data;
}

}  // namespace

/** 读一个环境缓存条目（**定义**；三种出口与纹理侧 assetCacheLoad 同构，见主接口声明）。 */
std::optional<EnvCacheData> envCacheLoad(const EnvCacheKey& key, std::string_view name) {
	auto& counters = assetCacheCounters();
	std::error_code ec;
	const std::filesystem::path path = kEnvCacheDir / fileNameFor(key);
	if (!std::filesystem::exists(path, ec)) {
		counters.misses++;  // 没有文件 = 正常首跑，不出声（与纹理侧同一纪律）
		return {};
	}
	const uint64_t t0 = steadyNowNs();
	std::string reason;
	if (auto data = readValidatedFile(path, key, reason)) {
		counters.hits++;
		counters.readSeconds += static_cast<double>(steadyNowNs() - t0) / 1e9;
		return data;
	}
	// —— 「文件在，但不可信」：出声 + 删除 + 让调用方重建（与纹理侧同一条纪律）——
	counters.misses++;
	counters.corrupt++;
	disk::say(true, fmt::format("{}（{}）拒绝：{} —— 已删除并重建", name, path.string(), reason));
	std::filesystem::remove(path, ec);
	return {};
}

/** 写一个环境缓存条目（**定义**；调用时机/原子性/失败口径见主接口声明与文件头判断 1、2）。 */
void envCacheStore(const EnvCacheKey& key, const std::array<glm::vec4, 9>& sh,
	const std::array<const uint8_t*, 6>& faces, uint32_t srcWidth, std::string_view name) {
	// 自洽性先过一遍（同纹理侧：写下去的头部若与 payload 对不上，下次必被自己的校验拒掉，
	// 变成"每次重建 + 每次 warn"的静默失效——比不写更糟）。空指针 = 调用方 bug，拒写并点名。
	if (key.faceSize == 0 || key.faceSize > kMaxFaceSize) {
		disk::say(true, fmt::format("{}：faceSize {} 越界，不写盘", name, key.faceSize));
		return;
	}
	for (uint32_t f = 0; f < 6; ++f)
		if (faces[f] == nullptr) {
			disk::say(true, fmt::format("{}：面 {} 指针为空，不写盘", name, f));
			return;
		}
	const std::filesystem::path& dir = disk::cacheDirFor(kEnvCacheDir);
	if (dir.empty()) {
		disk::noteWriteFailure(fmt::format("目录 {} 不可用，本次启动不再尝试写缓存",
			kEnvCacheDir.string()));
		return;
	}
	const std::filesystem::path final = dir / fileNameFor(key);
	std::error_code ec;
	const std::filesystem::path tmp = disk::tmpPathFor(final);

	uint8_t head[kHeaderBytes] = {};
	std::memcpy(head, kMagic.data(), 8);
	disk::putU32(head + 8, kFormatVersion);
	disk::putU32(head + 12, key.faceSize);
	disk::putU32(head + 16, kEnvReprojectVersion);
	disk::putU32(head + 20, kBytesPerTexel);
	disk::putU64(head + 24, key.src.srcSize);
	disk::putU64(head + 32, key.src.hash);
	disk::putU64(head + 40, payloadBytesFor(key.faceSize));
	// offset 48 = payload 校验和。分块链式（SH 144 B / 6 面拼接，全是 8 的倍数 ⟹ 与整段扫
	// 逐位同值，文件头判断 2）——省掉"先拼一份 201 MB 连续缓冲再扫"的翻倍内存。
	const uint64_t faceBytesCount = faceBytes(key.faceSize);
	uint8_t shBytes[kShBytes];
	shToBytes(sh, shBytes);
	uint64_t sum = disk::kPayloadSeed;
	sum = disk::fnvWords(shBytes, kShBytes, sum);
	for (uint32_t f = 0; f < 6; ++f)
		sum = disk::fnvWords(faces[f], static_cast<size_t>(faceBytesCount), sum);
	disk::putU64(head + 48, sum);
	disk::putU32(head + 56, srcWidth);
	disk::putU32(head + 60, 0);  // reserved：加字段只能往这里长，不能挪已有偏移

	bool ok = false;
	{
		std::ofstream out{tmp, std::ios::binary | std::ios::trunc};
		if (out.is_open()) {
			out.write(reinterpret_cast<const char*>(head), kHeaderBytes);
			out.write(reinterpret_cast<const char*>(shBytes), kShBytes);
			for (uint32_t f = 0; f < 6 && out.good(); ++f)
				out.write(reinterpret_cast<const char*>(faces[f]),
					static_cast<std::streamsize>(faceBytesCount));
			out.flush();
			ok = out.good();
			out.close();
		}
	}
	if (!ok) {
		std::filesystem::remove(tmp, ec);
		disk::noteWriteFailure(fmt::format("写 {} 失败（打不开或写中断：磁盘满 / 只读挂载？），"
			"本次启动不再尝试写缓存", tmp.string()));
		return;
	}
	if (!disk::commitRename(tmp, final))
		return;
	assetCacheCounters().writes++;
}

}  // namespace Knodax
