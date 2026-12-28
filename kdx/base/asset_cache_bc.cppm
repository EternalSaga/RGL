module;
#include <fmt/format.h>     // 文件名/失败消息拼装（第三方头，GMF 允许）
#include <filesystem>       // 缓存目录 + 删除坏文件（GMF 例外清单成员，同 rtgi_probe_impl）
/**
 * asset_cache 的**块压缩缓存**实现分区（module asset_cache:bc;，P2c）。
 *
 * 【这条缝】第三种载荷（BC7/BC5 全 mip 链），与前两种（纹理解码 RGBA8 / 环境重投影 RGBA16F）
 * 共用同一只磁盘箱子（`:disk`：小端字段 / fnvWords+payloadChecksum / 原子 tmp+rename / 写失败
 * 抑制 / 汇总计数），各自只持有自己的头部布局与校验判据。任务书对校验和的口径就是这条缝的存在
 * 理由：「复用实现里那套口径，别新造第二套」。
 *
 * 【为什么计数另开一份（`bcCacheCounters`）而不复用 `AssetCacheCounters`】两层缓存在同一条
 * 路径上**串联**（BC 未命中 → 取解码缓存 → 编码 → 写 BC）。共用一份计数，冷跑那条汇总行会把
 * "省了 405 次解码" 与 "省了 199 次编码" 加成一个没人能解释的数——两种口径的立项依据本来就不
 * 同（前者省 IO+解码，后者省显存 + 用编码时间换它）。
 *
 * 【缓存格式、键口径、失效表、头为什么是 1328 字节】→ `asset_cache.cppm` 文件头 BC 一节。
 */
module asset_cache:bc;

import asset_cache;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :disk;        // 磁盘容器原语（小端 / fnvWords / payloadChecksum / say / 原子写 / 计数）
import kdxstd;
import timing_util;  // steadyNowNs（读盘墙钟口径，同 :impl）

namespace Knodax {
namespace {

/** BC 载荷的缓存目录（`.cache/` 下与 textures/env 平级；键口径与文件格式都不同，必须分开）。 */
const std::filesystem::path kCacheDir{std::string(disk::kCacheRoot) + "/bc"};

/** 容器 magic（8 字节，无 NUL；逐字节比较，同 raw_image 的惯例）。 */
constexpr std::string_view kMagic = "KDXBCX01";

/**
 * 载荷格式版本。**只有 BC 容器的字节布局变了才抬**（编码口径变了抬 `kBcEncoderVersion`，
 * 两者语义不同 → 接口文件头 BC 一节）。抬它 = 旧文件被拒 → warn → 删除 → 重建。
 */
constexpr uint32_t kFormatVersion = 1;

/** 头部字节数（定长数组把 64 撑到 1328，理由 → 接口文件头）。 */
constexpr uint32_t kHeaderBytes = 1328;

/** 每 block 字节数（BC7/BC5 都是 16B / 4×4 像素）。
 * @parallel_group bc_block_bytes —— 与 `kdx/basisu_bridge.cpp` 的 `kBlockBytes` 刻意平行：这是
 * BC 规范常数、不是两处各自的策略；容器层（kdxbase）与 basisu 桥（C API TU）互不 import，
 * 抽公共件反而给容器层加一条它不需要的依赖。 */
constexpr uint32_t kBytesPerBlock = 16;

/**
 * mip 级数上限（= `BcCacheInfo` 里两个定长数组的长度，本分区**不 import** texture_compress：
 * 磁盘容器不该知道字节是谁编的）。两侧的一致性由消费者 texture_pool 的赋值语句钉
 * （`std::array<uint64_t,16> = std::array<uint64_t,N>` 长度不同直接编不过）。
 */
constexpr uint32_t kMaxLevels = 16;

/** 单边上限（防御：坏头里的 w/h 决定 block 数与分配大小；16384² 是明显越界的量级）。 */
constexpr uint32_t kMaxEdge = 16384;

/** 头部字段偏移（唯一一份，读写两侧共用——手抄两遍数字正是本项目反对的"两份会漂的副本"）。 */
constexpr uint32_t kOffWidth = 12, kOffHeight = 16, kOffLevels = 20, kOffFormat = 24;
constexpr uint32_t kOffRole = 28, kOffEncoder = 32, kOffBpp = 36;
constexpr uint32_t kOffSrcSize = 40, kOffSrcHash = 48, kOffPayloadBytes = 56, kOffPayloadHash = 64;
constexpr uint32_t kOffAlphaSum = 72;
constexpr uint32_t kOffLevelOffset = 96, kOffLevelBlocks = 224, kOffAlphaHist = 296;

/**
 * 键 → 文件名（不含目录，见 bcCachePath）。
 *
 * 🔴 **role 必须在名字里**（任务书原口径只放 format，实测不成立）：同一张图被 baseColor 与
 * orm 共用时 (hash, srcSize, format) **三个都相同**（两者都是 BC7），只放 format ⟹ 两个条目
 * 抢同一个文件。首跑实测：写进去的是 role=0，下一次按 role=2 读到就拒+删+重建，反过来再来一次
 * ——每轮启动 6 对纹理互相顶替（`头部角色 0 ≠ 键角色 2`），缓存对它们**永久不命中**，
 * 而汇总行只报"未命中"，看不出是顶替。头部那条 role 核对是对的（它把静默错图变成了出声），
 * 但它只能出声、不能替代名字里的区分度。
 * @param key BC 缓存键
 * @return 形如 `0e36729e812f0d90-253220-0-2-v1.bc`
 */
std::string fileNameFor(const BcCacheKey& key) {
	return fmt::format("{:016x}-{}-{}-{}-v{}.bc", key.src.hash, key.src.srcSize, key.format,
		key.role, kBcEncoderVersion);
}

/** 头部解析结果（payload 不在其中）。 */
struct Header {
	BcCacheInfo info;
	uint64_t payloadBytes = 0;
	uint64_t payloadHash = 0;
};

/**
 * 解析并校验头部（**不信任磁盘内容**，逐字段核对，同 :impl 的 parseHeader 纪律）。
 * @param bytes 至少 kHeaderBytes 字节
 * @param key 期望身份（srcSize / srcHash / format / role / encoderVersion 必须逐位/逐值相等）
 * @param[out] reason 拒绝原因（成功时不写）
 * @return 头部；任一不符 → nullopt
 */
/**
 * 读出并核对**定长数组段**（levelOffset[16] / levelBlocks[16] / alphaHist[256]）。
 *
 * 【为什么从 parseHeader 里抬出来】缝 = 判据的**种类**：parseHeader 判的是「这文件属不属于这个
 * 键」（magic / 两个版本 / 身份三元组 / format / role —— 全是与键比对的**外部**判据），本函数判
 * 的是「头部自己说不说得圆」（级偏移连续、块数非零、和 == payloadBytes、直方图桶数 == 像素数
 * —— 全是**内部**判据，一个字节都不跟键比）。两种失效的排查路径不同：前者查键的算法与文件名，
 * 后者查写盘侧的序列化。混在一个函数里，认知复杂度只是症状，真问题是下一个人改判据时不知道
 * 自已在动哪一类。
 *
 * 🔴 内部判据**不能省**：一个偏移写歪的头会让上传侧把 `vkBufferImageCopy::bufferOffset` 指到
 * payload 外（越界读，VVL 才炸）。
 * @param bytes 至少 kHeaderBytes 字节
 * @param[out] info 填充 width/height/levels 之外的数组字段
 * @param[out] reason 拒绝原因
 * @return true = 全部自洽
 */
bool parseAndCheckArrays(const uint8_t* bytes, uint32_t levels, uint64_t payloadBytes,
	BcCacheInfo& info, std::string& reason) {
	for (uint32_t lvl = 0; lvl < levels; ++lvl) {
		info.levelOffset[lvl] = disk::getU64(bytes + kOffLevelOffset + 8 * lvl);
		info.levelBlocks[lvl] = disk::getU32(bytes + kOffLevelBlocks + 4 * lvl);
	}
	for (uint32_t i = 0; i < 256; ++i)
		info.alphaHist[i] = disk::getU32(bytes + kOffAlphaHist + 4 * i);
	uint64_t expect = 0;
	for (uint32_t lvl = 0; lvl < levels; ++lvl) {
		if (info.levelOffset[lvl] != expect) {
			reason = fmt::format("level {} 偏移 {} ≠ 前级末尾 {}", lvl, info.levelOffset[lvl], expect);
			return false;
		}
		if (info.levelBlocks[lvl] == 0) {
			reason = fmt::format("level {} 的 block 数为 0", lvl);
			return false;
		}
		expect += static_cast<uint64_t>(info.levelBlocks[lvl]) * kBytesPerBlock;
	}
	if (payloadBytes != expect) {
		reason = fmt::format("payloadBytes {} 与各级 block 数之和 {} 自相矛盾", payloadBytes, expect);
		return false;
	}
	// alphaHist 的桶数总和 == 像素数（编码那一刻的源像素个数）。挡"头被改过一半"。
	uint64_t histSum = 0;
	for (uint32_t i = 0; i < 256; ++i)
		histSum += info.alphaHist[i];
	if (histSum != disk::getU64(bytes + kOffAlphaSum)) {
		reason = fmt::format("alphaHist 桶数和 {} ≠ 头部记的 {}", histSum,
			disk::getU64(bytes + kOffAlphaSum));
		return false;
	}
	return true;
}

/**
 * 解析并校验头部（**不信任磁盘内容**，逐字段核对，同 :impl 的 parseHeader 纪律）。
 * 只管**外部判据**（这文件属不属于这个键）；头部**内部自洽**那一段在
 * `parseAndCheckArrays`，拆的理由写在那儿。
 * @param bytes 至少 kHeaderBytes 字节
 * @param key 期望身份（srcSize / srcHash / format / role / encoderVersion 必须逐位/逐值相等）
 * @param[out] reason 拒绝原因（成功时不写）
 * @return 头部；任一不符 → nullopt
 */
std::optional<Header> parseHeader(const uint8_t* bytes, const BcCacheKey& key, std::string& reason) {
	if (std::string_view(reinterpret_cast<const char*>(bytes), 8) != kMagic) {
		reason = "magic 不符（不是本缓存的文件）";
		return {};
	}
	if (const uint32_t version = disk::getU32(bytes + 8); version != kFormatVersion) {
		reason = fmt::format("载荷版本 v{} ≠ v{}", version, kFormatVersion);
		return {};
	}
	if (const uint32_t enc = disk::getU32(bytes + kOffEncoder); enc != kBcEncoderVersion) {
		// 正常路径下**到不了这一支**（版本号在文件名里，抬版本 = 找不到文件 = 静默未命中）。
		// 能到 = 手工把旧文件改名成 v<N>，或读写两侧的版本号来源分家了。两种都要出声。
		reason = fmt::format("编码口径 v{} ≠ v{}（手工改过文件名？），产物不可信", enc, kBcEncoderVersion);
		return {};
	}
	if (disk::getU32(bytes + kOffBpp) != kBytesPerBlock) {
		reason = "每 block 字节数不是 16（本缓存只承载 BC7/BC5）";
		return {};
	}
	if (disk::getU64(bytes + kOffSrcSize) != key.src.srcSize) {
		reason = "头部源长度与键不符";
		return {};
	}
	if (disk::getU64(bytes + kOffSrcHash) != key.src.hash) {
		reason = "头部源哈希与键不符（文件被改名 / 拷错）";
		return {};
	}
	// 🔴 format 与 role 逐值核对：同一张图按不同角色编出来是**不同产物**，而文件名的两半
	// （hash + 源长度）完全相同 ⟹ 少了这两条，baseColor 的 BC7 与 orm 的 BC7 可以互相顶替，
	// 症状是"金属度读成了颜色"这种没人会往缓存上想的错图。
	// ⚠ 局部名刻意不叫 fmt：它会遮蔽 fmt 命名空间，同函数里的 fmt::format 就变成"表达式当名字用"
	//（编译器报 "unexpected namespace name 'fmt': expected expression"，与真因隔了一行）。
	const uint32_t fileFormat = disk::getU32(bytes + kOffFormat);
	const uint32_t fileRole = disk::getU32(bytes + kOffRole);
	if (fileFormat != key.format) {
		reason = fmt::format("头部格式 {} ≠ 键格式 {}（同图不同格式互相顶替）", fileFormat, key.format);
		return {};
	}
	if (fileRole != key.role) {
		reason = fmt::format("头部角色 {} ≠ 键角色 {}（同图不同语义槽互相顶替）", fileRole, key.role);
		return {};
	}
	Header h;
	h.info.format = fileFormat;
	h.info.role = fileRole;
	h.info.width = disk::getU32(bytes + kOffWidth);
	h.info.height = disk::getU32(bytes + kOffHeight);
	h.info.levels = disk::getU32(bytes + kOffLevels);
	h.payloadBytes = disk::getU64(bytes + kOffPayloadBytes);
	h.payloadHash = disk::getU64(bytes + kOffPayloadHash);
	if (h.info.width == 0 || h.info.height == 0 || h.info.width > kMaxEdge
		|| h.info.height > kMaxEdge) {
		reason = fmt::format("尺寸 {}x{} 越界", h.info.width, h.info.height);
		return {};
	}
	if (h.info.levels == 0 || h.info.levels > kMaxLevels) {
		reason = fmt::format("mip 级数 {} 越界（上限 {}）", h.info.levels, kMaxLevels);
		return {};
	}
	if (!parseAndCheckArrays(bytes, h.info.levels, h.payloadBytes, h.info, reason))
		return {};
	return h;
}

}  // namespace

/**
 * 写头部（bcCacheStore 抽出；缝 = 「字节怎么排」vs「文件怎么原子落盘」，后者住 :disk）。
 * 偏移常量与 parseHeader 同一份，读写两侧不各抄一遍数字。
 */
void serializeHeader(uint8_t* h, const BcCacheKey& key, const BcCacheInfo& info,
	const std::vector<uint8_t>& blocks) {
	std::memcpy(h, kMagic.data(), 8);
	disk::putU32(h + 8, kFormatVersion);
	disk::putU32(h + kOffWidth, info.width);
	disk::putU32(h + kOffHeight, info.height);
	disk::putU32(h + kOffLevels, info.levels);
	disk::putU32(h + kOffFormat, info.format);
	disk::putU32(h + kOffRole, info.role);
	disk::putU32(h + kOffEncoder, kBcEncoderVersion);
	disk::putU32(h + kOffBpp, kBytesPerBlock);
	disk::putU64(h + kOffSrcSize, key.src.srcSize);
	disk::putU64(h + kOffSrcHash, key.src.hash);
	disk::putU64(h + kOffPayloadBytes, blocks.size());
	disk::putU64(h + kOffPayloadHash, disk::payloadChecksum(blocks.data(), blocks.size()));
	uint64_t histSum = 0;
	for (uint32_t i = 0; i < 256; ++i)
		histSum += info.alphaHist[i];
	disk::putU64(h + kOffAlphaSum, histSum);
	disk::putU64(h + 80, 0);  // reserved（磁盘格式加字段只能往 reserved 里长，不能挪已有偏移）
	disk::putU64(h + 88, 0);
	for (uint32_t lvl = 0; lvl < kMaxLevels; ++lvl) {
		// 未用的槽位写 0（不是"没写"）：整段进不了 payload 校验和，但让它确定化能让
		// "同一份产物两次写盘"的字节逐位相同——排查"缓存为什么每次都重建"时这是唯一能 cmp 的东西。
		disk::putU64(h + kOffLevelOffset + 8 * lvl, lvl < info.levels ? info.levelOffset[lvl] : 0);
		disk::putU32(h + kOffLevelBlocks + 4 * lvl, lvl < info.levels ? info.levelBlocks[lvl] : 0);
	}
	disk::putU32(h + 288, 0);  // reserved
	disk::putU32(h + 292, 0);  // reserved
	for (uint32_t i = 0; i < 256; ++i)
		disk::putU32(h + kOffAlphaHist + 4 * i, info.alphaHist[i]);
	disk::putU64(h + 1320, 0);  // reserved
	std::memcpy(h + kHeaderBytes, blocks.data(), blocks.size());
}

/** bcCacheKey 定义（契约与键口径见 asset_cache.cppm 接口声明）。 */
BcCacheKey bcCacheKey(const uint8_t* data, size_t size, uint32_t format, uint32_t role) {
	return BcCacheKey{.src = assetCacheKey(data, size), .format = format, .role = role};
}

/** bcCachePath 定义（文件名各段的理由 → 接口文件头 BC 一节）。 */
std::string bcCachePath(const BcCacheKey& key) {
	return (kCacheDir / fileNameFor(key)).string();
}

/** bcCacheLoad 定义（三种出口、逐字段判据 → 接口声明 + 本文件 parseHeader）。 */
std::optional<BcCacheEntry> bcCacheLoad(const BcCacheKey& key, std::string_view name) {
	auto& counters = bcCacheCounters();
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
		reason = fmt::format("文件只有 {} 字节，不足头部长度 {}", bytes.size(), kHeaderBytes);
	else if (const auto h = parseHeader(bytes.data(), key, reason); h) {
		if (bytes.size() - kHeaderBytes != h->payloadBytes) {
			reason = fmt::format("截断：文件里载荷区 {} 字节，头部声明 {}",
				bytes.size() - kHeaderBytes, h->payloadBytes);
		} else if (const uint64_t got = disk::payloadChecksum(bytes.data() + kHeaderBytes,
					   h->payloadBytes); got != h->payloadHash) {
			reason = fmt::format("payload 校验和不符：算得 {:016x}，头部记的 {:016x}"
				"（长度与身份都对 ⟹ 只有 BC 块被改过）",
				got, h->payloadHash);
		} else {
			BcCacheEntry entry;
			entry.info = h->info;
			entry.blocks.assign(bytes.begin() + kHeaderBytes, bytes.end());
			counters.hits++;
			counters.readSeconds += static_cast<double>(steadyNowNs() - t0) / 1e9;
			return entry;
		}
	}
	// —— 到这里是「文件在，但不可信」：出声 + 删除 + 让调用方重建（绝不静默用半截数据）——
	counters.misses++;
	counters.corrupt++;
	disk::say(true, fmt::format("BC {}（{}）拒绝：{} —— 已删除并重建", name, path.string(), reason));
	std::filesystem::remove(path, ec);
	return {};
}

/** bcCacheStore 定义（原子 tmp+rename；🔴 只在编码成功后调 → 接口声明）。 */
void bcCacheStore(const BcCacheKey& key, const BcCacheInfo& info,
	const std::vector<uint8_t>& blocks, std::string_view name) {
	// 自洽性先过一遍：写下去的头若与 payload 对不上，这份缓存下次必然被自己的校验拒掉，
	// 变成"每次都重建 + 每次都 warn"的静默失效——那比不写更糟（同 :impl 的判断）。
	uint64_t expect = 0;
	for (uint32_t lvl = 0; lvl < info.levels && lvl < kMaxLevels; ++lvl) {
		if (info.levelOffset[lvl] != expect || info.levelBlocks[lvl] == 0) {
			disk::say(true, fmt::format("BC {}：level {} 的偏移/块数不自洽，不写盘", name, lvl));
			return;
		}
		expect += static_cast<uint64_t>(info.levelBlocks[lvl]) * kBytesPerBlock;
	}
	if (info.levels == 0 || expect != blocks.size()) {
		disk::say(true, fmt::format("BC {}：载荷 {} 字节与各级 block 数之和 {} 不符（levels={}），不写盘",
			name, blocks.size(), expect, info.levels));
		return;
	}
	const std::filesystem::path& dir = disk::cacheDirFor(kCacheDir);
	if (dir.empty()) {
		disk::noteWriteFailure(fmt::format("目录 {} 不可用，本次启动不再尝试写 BC 缓存", kCacheDir.string()));
		return;
	}
	const std::filesystem::path final = dir / fileNameFor(key);
	const std::filesystem::path tmp = disk::tmpPathFor(final);
	std::vector<uint8_t> out(kHeaderBytes + blocks.size());
	serializeHeader(out.data(), key, info, blocks);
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
		std::error_code ec;
		std::filesystem::remove(tmp, ec);
		disk::noteWriteFailure(fmt::format("写 BC {} 失败（打不开或写中断：磁盘满 / 只读挂载？），"
			"本次启动不再尝试写 BC 缓存", tmp.string()));
		return;
	}
	if (!disk::commitRename(tmp, final))
		return;
	bcCacheCounters().writes++;
}

/** bcCacheCounters 定义（**定义**放本分区；口径 → 接口声明）。 */
BcCacheCounters& bcCacheCounters() {
	// 函数内静态（同 assetCacheCounters 的先例，理由亦同：避开 ECS 护栏 R-EC4）。
	static BcCacheCounters counters;
	return counters;
}

}  // namespace Knodax
