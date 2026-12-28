module;
#include <fmt/format.h>     // 文件名/失败消息拼装（第三方头，GMF 允许）
#include <filesystem>       // 缓存目录 + 删除坏文件（GMF 例外清单成员，同 rtgi_probe_impl）
/**
 * asset_cache 的**纹理解码缓存**实现分区（module asset_cache:impl;）。
 *
 * 【为什么拆成主接口 + 分区，而不是全写进接口】缝 = **BMI 的暴露面**：接口侧只有键类型、
 * 入口声明和格式说明（消费者 texture_pool 需要的全部）；`<filesystem>` / `<fmt>` 的
 * GMF 解析与 `std::ifstream` 的模板实体只属于实现侧。先例 = `rtgi_probe` 的 readFileBytes
 * （"免得把 stdio / filesystem 拖进接口 unit 的 GMF——假边会让慢模块进入本不该等它的编译前置"）。
 * 本分区只装**纹理载荷**（RGBA8）的头部布局与校验判据；两类载荷共用的磁盘容器原语
 * （小端 / FNV / 原子写 / 抑制 / 计数）住 `asset_cache:disk`（`asset_cache_disk.cppm`，
 * 拆的判据 = 「一只箱子装两种东西」——箱子一份、判据各一份）；环境重投影载荷住 `:env`。
 *
 * 【缓存格式、键口径、失败口径的完整理由】→ `asset_cache.cppm` 文件头，此处不重述。
 */
module asset_cache:impl;

import asset_cache;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :disk;        // 磁盘容器原语（小端 / fnvWords / payloadChecksum / say / 原子写 / 计数）
import kdxstd;
import image_codec;  // DecodedImage 的字段布局（本单元直接构造它）
import timing_util;  // steadyNowNs（读盘墙钟口径，同 rtgi_probe 的汇总行）

namespace Knodax {
namespace {

/** 纹理载荷的缓存目录（`.cache/` 下与 env 平级；键口径不同、文件格式不同，目录必须分开）。 */
const std::filesystem::path kCacheDir{std::string(disk::kCacheRoot) + "/textures"};

/** 容器 magic（8 字节，无 NUL；逐字节比较，同 raw_image 的惯例）。 */
constexpr std::string_view kMagic = "KDXTEX01";

/**
 * 载荷格式版本。**只有解码结果的字节布局变了才抬**（诊断门不改这里——它们改的是缓存之后的图）。
 * 抬版本 = 旧文件被拒 → warn 一条 → 删除 → 重建，不需要额外的清目录动作。
 *
 * v1 → v2（2026-11-06）：头部 offset 48 从 reserved 改为 **payload 内容校验和**。
 * v1 的头部挡得住截断/版本/身份不符，**挡不住 payload 中间翻一个字节**（实测：零 warn、
 * 汇总报"命中"、静默用错像素）。补法只有"读盘时把 payload 再扫一遍"这一种，代价见接口文件头。
 */
constexpr uint32_t kFormatVersion = 2;

/** 头部字节数（固定，payload 从该偏移开始）。 */
constexpr uint32_t kHeaderBytes = 64;

/** 每像素字节数（本缓存只承载 RGBA8——块压缩是后续单独的刀，届时另抬版本 + 另设 bpp）。 */
constexpr uint32_t kBytesPerPixel = 4;

/** 单边上限（防御：坏头里的 w/h 直接决定分配大小；16384²×4 = 1 GB 是明显越界的量级）。 */
constexpr uint32_t kMaxEdge = 16384;

/**
 * 文件**名字**的版本标记（`-v1.rgba`）。
 *
 * 🔴 刻意不跟 `kFormatVersion` 一起抬。抬它 = 旧文件在新版本下**根本找不到** ⟹ 走"没有文件"
 * 那条静默早退，而"旧格式文件被拒并出声"这条迁移判据就永远不会响（v1→v2 实测靠的正是头部
 * 版本核对报出「版本 v1 ≠ v2」）。两个版本号语义不同：`kFormatVersion` = 文件**内容**布局
 * （改了必须抬，旧文件靠头部核对现形）；本常量 = 文件**名字**的拼法（只在改名规则本身变了才抬，
 * 而抬的那一刻旧缓存全成孤儿——既读不到、也没人删）。
 */
constexpr std::string_view kPathLayoutTag = "v1";

/**
 * 键 → 文件名（不含目录，见 assetCachePath）。
 *
 * 名字里放的是 **源字节数**而不是 w×h：命中路径要先拿到键才能找到文件，而那时 w/h 还没解出来
 * （解出来了就不需要缓存了）。源长度是命中路径上唯一已知的第二维度，放进名字 ⟹ 碰撞必须同时
 * 撞上同长字节才可能读错图（头部还会再核一遍 w/h/像素长度/payload 校验和，见 parseHeader）。
 * @param key 内容键
 * @return 形如 `0e36729e812f0d90-253220-v1.rgba`
 */
std::string fileNameFor(const AssetCacheKey& key) {
	return fmt::format("{:016x}-{}-{}.rgba", key.hash, key.srcSize, kPathLayoutTag);
}

/** 头部解析结果（payload 不在其中）。 */
struct Header {
	uint32_t width = 0;
	uint32_t height = 0;
	uint64_t pixelBytes = 0;
	uint64_t payloadHash = 0;  ///< offset 48：payload 的 FNV（v1 里这是 reserved = 0）
};

/**
 * 解析并校验头部（**不信任磁盘内容**，逐字段核对，同 parseRawImageHeader 的纪律）。
 * @param bytes 至少 kHeaderBytes 字节
 * @param key 期望身份（srcSize / srcHash 必须逐位相等）
 * @param[out] reason 拒绝原因（成功时不写）
 * @return 头部；任一不符 → nullopt
 */
std::optional<Header> parseHeader(const uint8_t* bytes, const AssetCacheKey& key,
	std::string& reason) {
	if (std::string_view(reinterpret_cast<const char*>(bytes), 8) != kMagic) {
		reason = "magic 不符（不是本缓存的文件）";
		return {};
	}
	if (const uint32_t version = disk::getU32(bytes + 8); version != kFormatVersion) {
		reason = fmt::format("版本 v{} ≠ v{}", version, kFormatVersion);
		return {};
	}
	if (disk::getU32(bytes + 20) != kBytesPerPixel) {
		reason = "每像素字节数不是 4（本缓存只承载 RGBA8）";
		return {};
	}
	if (disk::getU64(bytes + 24) != key.srcSize) {
		reason = "头部源长度与键不符";
		return {};
	}
	if (disk::getU64(bytes + 32) != key.hash) {
		reason = "头部源哈希与键不符（文件被改名 / 拷错）";
		return {};
	}
	Header h;
	h.width = disk::getU32(bytes + 12);
	h.height = disk::getU32(bytes + 16);
	h.pixelBytes = disk::getU64(bytes + 40);
	h.payloadHash = disk::getU64(bytes + 48);
	if (h.width == 0 || h.height == 0 || h.width > kMaxEdge || h.height > kMaxEdge) {
		reason = fmt::format("尺寸 {}x{} 越界", h.width, h.height);
		return {};
	}
	if (h.pixelBytes != static_cast<uint64_t>(h.width) * h.height * kBytesPerPixel) {
		reason = "头部像素长度与尺寸自相矛盾";
		return {};
	}
	return h;
}

}  // namespace

AssetCacheKey assetCacheKey(const uint8_t* data, size_t size) {
	// 键 = 源字节内容（口径与逐字理由 → 接口文件头）。size 先混进**初始状态**再折叠内容：
	// 于是"键含 size"这条红线的实现有两处独立兜底（这里 + parseHeader 的 srcSize 逐位核对），
	// 而后者才是承重的——见 tests/test_asset_cache.cppm 的「一条测不出来的变异」。
	uint64_t seed = disk::kFnvOffsetBasis;
	seed = (seed ^ (size & 0xFFFFFFFFull)) * disk::kFnvPrime;
	seed = (seed ^ (size >> 32)) * disk::kFnvPrime;
	return AssetCacheKey{.hash = disk::fnvWords(data, size, seed),
		.srcSize = static_cast<uint64_t>(size)};
}

std::string assetCachePath(const AssetCacheKey& key) {
	return (kCacheDir / fileNameFor(key)).string();
}

std::optional<DecodedImage> assetCacheLoad(const AssetCacheKey& key, std::string_view name) {
	auto& counters = assetCacheCounters();
	std::error_code ec;
	const std::filesystem::path path = kCacheDir / fileNameFor(key);
	if (!std::filesystem::exists(path, ec)) {
		counters.misses++;  // 没有文件 = 正常首次/换场景，不出声
		return {};
	}
	const uint64_t t0 = steadyNowNs();
	std::vector<uint8_t> bytes;
	std::string reason;
	if (!disk::readWholeFile(path, bytes))
		reason = "读不了（打开失败 / 短读）";
	else if (bytes.size() < kHeaderBytes)
		reason = fmt::format("文件只有 {} 字节，不足头部长度", bytes.size());
	else if (const auto h = parseHeader(bytes.data(), key, reason); h) {
		if (bytes.size() - kHeaderBytes != h->pixelBytes) {
			reason = fmt::format("截断：文件里像素区 {} 字节，头部声明 {}",
				bytes.size() - kHeaderBytes, h->pixelBytes);
		} else if (const uint64_t got =
					   disk::payloadChecksum(bytes.data() + kHeaderBytes, h->pixelBytes);
			got != h->payloadHash) {
			// 长度对、身份对、头部逐字段全对，**像素本身被改过**（磁盘静默位翻转 / 手工编辑 /
			// 上次写崩在 rename 之前）。这一支是 v2 才有的：v1 的头部只能证明"这文件属于这个键"，
			// 证不了"里面的字节还是当初写进去的那份"。
			reason = fmt::format("payload 校验和不符：算得 {:016x}，头部记的 {:016x}"
				"（长度与身份都对 ⟹ 只有像素被改过）",
				got, h->payloadHash);
		} else {
			DecodedImage img;
			img.width = h->width;
			img.height = h->height;
			img.rgba.assign(bytes.begin() + kHeaderBytes, bytes.end());
			counters.hits++;
			counters.readSeconds += static_cast<double>(steadyNowNs() - t0) / 1e9;
			return img;
		}
	}
	// —— 到这里是「文件在，但不可信」：出声 + 删除 + 让调用方重建（绝不静默用半截数据）——
	counters.misses++;
	counters.corrupt++;  // 与"本来就没有"分开：删掉上面 exists 早退的变异要靠这条现形
	disk::say(true, fmt::format("{}（{}）拒绝：{} —— 已删除并重建", name, path.string(), reason));
	std::filesystem::remove(path, ec);
	return {};
}

void assetCacheStore(const AssetCacheKey& key, const DecodedImage& image,
	std::string_view name) {
	// 自洽性先过一遍：写下去的头部若与 payload 对不上，这份缓存下次必然被自己的校验拒掉，
	// 变成"每次都重建 + 每次都 warn"的静默失效——那比不写更糟。
	if (image.width == 0 || image.height == 0 || image.width > kMaxEdge ||
		image.height > kMaxEdge ||
		image.rgba.size() != static_cast<size_t>(image.width) * image.height * kBytesPerPixel) {
		disk::say(true, fmt::format("{}：解码结果自相矛盾（{}x{}，payload {} 字节），不写盘", name,
			image.width, image.height, image.rgba.size()));
		return;
	}
	const std::filesystem::path& dir = disk::cacheDirFor(kCacheDir);
	if (dir.empty()) {
		disk::noteWriteFailure(fmt::format("目录 {} 不可用，本次启动不再尝试写缓存", kCacheDir.string()));
		return;
	}
	const std::filesystem::path final = dir / fileNameFor(key);
	std::error_code ec;
	// 临时名逐次写唯一 + 同目录（理由见 :disk 文件头判断 1 与 processSalt）。
	const std::filesystem::path tmp = disk::tmpPathFor(final);
	std::vector<uint8_t> out(kHeaderBytes + image.rgba.size());
	uint8_t* h = out.data();
	std::memcpy(h, kMagic.data(), 8);
	disk::putU32(h + 8, kFormatVersion);
	disk::putU32(h + 12, image.width);
	disk::putU32(h + 16, image.height);
	disk::putU32(h + 20, kBytesPerPixel);
	disk::putU64(h + 24, key.srcSize);
	disk::putU64(h + 32, key.hash);
	disk::putU64(h + 40, static_cast<uint64_t>(image.rgba.size()));
	// offset 48 = payload 校验和（v1 里是 reserved）。offset 56 仍是 reserved = 0，
	// 给下一版留位置（磁盘格式加字段只能往 reserved 里长，不能挪已有偏移——挪了旧文件全废）。
	disk::putU64(h + 48, disk::payloadChecksum(image.rgba.data(), image.rgba.size()));
	disk::putU64(h + 56, 0);
	std::memcpy(out.data() + kHeaderBytes, image.rgba.data(), image.rgba.size());

	bool ok = false;
	{
		std::ofstream f{tmp, std::ios::binary | std::ios::trunc};
		if (f.is_open()) {
			f.write(reinterpret_cast<const char*>(out.data()),
				static_cast<std::streamsize>(out.size()));
			f.flush();
			ok = f.good();
			f.close();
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
