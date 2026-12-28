module;
#include <fmt/format.h>     // 失败消息拼装（第三方头，GMF 允许）
#include <filesystem>       // 缓存目录创建 + 原子 rename + 删除坏文件（GMF 例外清单成员，同 rtgi_probe_impl）
/**
 * asset_cache 的**磁盘容器原语**分区（export module asset_cache:disk;）。
 *
 * 【这条缝是什么（为什么从 :impl 里抬出来，而不是复制一份给 :env）】
 * `asset_cache` 现在管两类载荷（纹理解码 RGBA8 / 环境重投影 SH9+RGBA16F），它们的**失效判据**
 * 各自成套（头部布局、尺寸核对 → `asset_cache_impl.cppm` / `asset_cache_env.cppm`），但**装东西的
 * 那只箱子**是同一套：小端字段读写、FNV 校验和、原子 tmp+rename、写失败抑制、坏文件整读、
 * 汇总计数。任务书对校验和的口径就是这条缝的存在理由——「复用实现里那套 fnvWords/payloadChecksum
 * 口径；别新造第二套」。两份会漂的副本正是本项目反复付账的形态，所以箱子单独成一个接口分区，
 * 两个载荷分区 `import :disk;` 共用；`:disk` 导出的名字**只对模块内部可见**（主接口不
 * `export import` 它），消费者（texture_pool）一个都看不见。
 *
 * 【为什么是接口分区而不是实现分区】这些 helper 要被 :impl 与 :env **两个** TU 使用，
 * 实现分区的匿名命名空间到不了另一个分区；接口分区 + 不对外 re-export 正好是
 * "模块内共享、模块外隐身"。先例 = `rtgi_bake` 的 `:sky` 分区（"声明住主接口、定义住分区"同族）。
 *
 * 【缓存格式、键口径、失败口径的完整理由】→ `asset_cache.cppm` 文件头，此处不重述。
 * 本分区只保留实现侧才看得见的四条判断（原文从 :impl 文件头带来，逐条仍成立）：
 *
 * 1. **临时文件名必须逐次写唯一**，且临时文件必须与目标同目录。同目录是 `rename` 原子的前提
 *    （跨文件系统会退化成 EXDEV 失败）；逐次唯一让"同进程内两次写"与"两个进程各写一次"永不
 *    共用 inode。⚠ 这条**不是正确性支点**：同一个键的缓存内容是源字节的纯函数，两个写者写的
 *    就是同一份字节，共用临时名也只是白写一遍——真正的原子性只由 rename 给。
 *    实现上不能用 `std::filesystem::unique_path`：本机 libstdc++（GCC 16）里已经没有这个名字
 *    （C++26 移除，实测报 `no member named 'unique_path'`），而 `getpid()` 破 Windows 双平台
 *    ⟹ 改用「静态变量地址（PIE + ASLR 逐进程不同）+ 进程内写序号」，见 processSalt。
 * 2. **写失败只出声一次**。缓存目录不可写（只读挂载 / 磁盘满）会对 405 张图各报一次，把启动
 *    日志淹掉，而它自始至终是同一条原因。首条 warn 点名原因，汇总行补一句"另有 N 次写盘失败
 *    已抑制"——抑制是**有读数的**，不是静默。
 * 3. **读坏文件是逐条出声的**（与 2 相反）：每张图的损坏原因互不相干，而"缓存里为什么会有坏
 *    文件"正是需要现场信息的那类排查，所以按文件各 warn 一条。
 * 4. **不做 fsync**。原子性由「同目录 tmp + rename」给（读者只会看到旧文件或新文件），本缓存
 *    不需要跨掉电持久——405 次 fsync 会把省下来的时间还回去。真掉电 ⟹ 文件缺失或长度不符
 *    ⟹ 走拒绝分支重建。
 */
export module asset_cache:disk;

import asset_cache;  // clang 不给 partition 单元隐式 import 主接口——必须显式（:impl 同款）
import kdxstd;
import kdxlogger;  // warn / info（坏文件点名、启动汇总行）

namespace Knodax {
export {
namespace disk {

/** 缓存根目录的父目录（相对 CWD = 引擎契约的 `build/kdx/`）。不受版本控制，`rm -rf` 即全量失效。 */
constexpr std::string_view kCacheRoot = ".cache";

/** 小端写入（刻意不 memcpy(struct)：磁盘格式不该跟着宿主 ABI 的 padding/字节序漂）。 */
inline void putU32(uint8_t* p, uint32_t v) {
	for (uint32_t i = 0; i < 4; ++i)
		p[i] = static_cast<uint8_t>(v >> (8 * i));
}
/** 小端写入（8 字节）。 */
inline void putU64(uint8_t* p, uint64_t v) {
	for (uint32_t i = 0; i < 8; ++i)
		p[i] = static_cast<uint8_t>(v >> (8 * i));
}
/** 小端读出（4 字节）。 */
inline uint32_t getU32(const uint8_t* p) {
	uint32_t v = 0;
	for (uint32_t i = 0; i < 4; ++i)
		v |= static_cast<uint32_t>(p[i]) << (8 * i);
	return v;
}
/** 小端读出（8 字节）。 */
inline uint64_t getU64(const uint8_t* p) {
	uint64_t v = 0;
	for (uint32_t i = 0; i < 8; ++i)
		v |= static_cast<uint64_t>(p[i]) << (8 * i);
	return v;
}
/** 小端写入（IEEE-754 float 的位模式；env 的 SH9 逐 float 写，跨宿主逐位确定）。 */
inline void putFloatLE(uint8_t* p, float v) {
	putU32(p, std::bit_cast<uint32_t>(v));
}
/** 小端读出（IEEE-754 float 的位模式）。 */
inline float getFloatLE(const uint8_t* p) {
	return std::bit_cast<float>(getU32(p));
}

/**
 * FNV-1a 64 的偏移基准与素数（同 blackbox / shader_hot_reload 那两处；期望值出处 = FNV 规范，
 * 不抄被测码）。
 */
constexpr uint64_t kFnvOffsetBasis = 0xcbf29ce484222325ull;
/** FNV-1a 64 素数。 */
constexpr uint64_t kFnvPrime = 0x100000001b3ull;

/**
 * FNV-1a 64、**按 8 字节字折叠**的核心（键与 payload 校验和共用这一份，不另造一套）。
 *
 * 为什么不逐字节：295 MB 源字节逐字节要 250 ms，按字 30 ms（本机 -O2 实测），而键这条路径
 * **命中也要付**（不哈希就找不到键）。
 * 显式小端拼字：不依赖宿主字节序，也不依赖对齐（源字节在 glb buffer 里的偏移是任意的）。
 * ⚠ **分块链式**（`fnvWords(chunk2, n2, fnvWords(chunk1, n1, seed))` 与整段一次扫**逐位同值**）
 * 的成立条件 = 前面每块长度都是 8 的倍数（尾巴的逐字节段会改变后续字的拼法）——env 侧按
 * SH(144 B)/面(×8 B) 分块扫就靠这条，改动前看 `asset_cache_env.cppm` 头注释。
 * @param data 起始字节（size 为 0 时允许是空指针）
 * @param size 字节数
 * @param seed 初始状态（两个调用方给不同种子，见 kPayloadSeed）
 * @return 64 位内容哈希
 */
inline uint64_t fnvWords(const uint8_t* data, size_t size, uint64_t seed) {
	constexpr size_t kWord = 8;
	uint64_t h = seed;
	size_t i = 0;
	for (; size - i >= kWord; i += kWord) {
		uint64_t w = 0;
		for (size_t k = 0; k < kWord; ++k)
			w |= static_cast<uint64_t>(data[i + k]) << (8 * k);
		h = (h ^ w) * kFnvPrime;
	}
	for (; i < size; ++i)  // 尾巴逐字节（不足 8 字节，量小）
		h = (h ^ data[i]) * kFnvPrime;
	return h;
}

/**
 * payload 校验和的种子 = FNV 素数的位翻转常量。
 *
 * 与键**同一个族、同一个折叠核心**，只是初始状态不同：两处若用同一个 seed，"某张图的 payload
 * 逐字节恰好等于它自己的键"这类巧合就失去了区分力（校验和退化成恒真）。换种子是零成本的，
 * 而"两个用途共用一份实现"这条纪律保住了——口径只有一份，不会各漂各的。
 */
constexpr uint64_t kPayloadSeed = 0x9ddfea08eb382d69ull;

/** payload 的内容校验和（写进头部 offset 48，读盘时逐字节重算核对；两类载荷同一口径）。 */
inline uint64_t payloadChecksum(const uint8_t* pixels, size_t bytes) {
	return fnvWords(pixels, bytes, kPayloadSeed);
}

/** 出声（日志单例可能为空——工具/单测里没起 logger，判空集中在这一处）。 */
inline void say(bool isWarn, const std::string& msg) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	if (isWarn)
		logger->warn("纹理缓存: {}", msg);
	else
		logger->info("纹理缓存: {}", msg);
}

/**
 * 整读一个文件（一次分配 + 一次 read；405 个 4 MB 文件，别拿逐段循环搬）。
 * @param path 文件路径
 * @param[out] bytes 内容（"存在但为空"是**空 vector 而不是失败**——它恰恰是上次写崩的现场，
 *             调用方要把它归到"不足头部长度"那一支去 warn，而不是当成"没有文件"）
 * @return false = 打不开 / 取不到长度 / 短读（bytes 已清空）
 */
inline bool readWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& bytes) {
	bytes.clear();
	std::ifstream in{path, std::ios::binary | std::ios::ate};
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

/** 写盘失败的抑制计数（首条 warn 之后只进汇总行，不再逐张刷日志；两类载荷共用一份）。 */
inline uint64_t& writeFailuresSuppressed() {
	static uint64_t count = 0;
	return count;
}

/**
 * 本进程的临时名盐 = 一个静态变量的地址（PIE + ASLR ⟹ 逐进程不同）。
 * 为什么不用 `std::filesystem::unique_path` / `getpid()` → 文件头判断 1。
 * 🔴 它只是省事的区分器，不是正确性支点：同一个键的缓存内容是源字节的纯函数，两个进程写同一
 * 个键写的就是同一份字节，盐真撞了也只是白写一遍。
 */
inline std::size_t processSalt() {
	static const std::size_t anchor = 0;
	return reinterpret_cast<std::size_t>(&anchor);
}

/** 本进程内的写序号（与 processSalt 拼起来 = 逐次写唯一，同进程并发也不共用临时名；两类载荷共用序号）。 */
inline std::size_t nextTmpSeq() {
	static std::size_t seq = 0;
	return ++seq;
}

/** 本次进程是否已经为"写不进去"出过声（首条之后抑制）。 */
inline bool& writeFailureAnnounced() {
	static bool announced = false;
	return announced;
}

/**
 * 写失败统一出声口径：首条 warn 点名，之后只累加抑制计数（判断 2）。
 * @param msg 首条要说的话
 */
inline void noteWriteFailure(const std::string& msg) {
	if (writeFailureAnnounced())
		writeFailuresSuppressed()++;
	else {
		writeFailureAnnounced() = true;
		say(true, msg);
	}
}

/**
 * 某类载荷的缓存目录（惰性创建：纯命中的启动一个建目录动作都不做）。
 *
 * ⚠ 判"在不在"不能拿 `is_directory` 的 `ec` 当失败——目录**不存在**时它同样置 ec
 *   （ENOENT），把它当错误直接返回 ⟹ 永远走不到 create，写盘 405 次全失败（实测踩过：
 *   首跑日志刷出「写 .cache/textures/...tmp 失败」而目录压根没建）。不存在正是要建的信号。
 * @param dir 相对 CWD 的目录（如 `.cache/textures` / `.cache/env`）
 * @return 目录路径；不可用（建不起来）→ 空 path
 */
inline const std::filesystem::path& cacheDirFor(const std::filesystem::path& dir) {
	// 每个目录一份"建没建过"的状态：map 里查不到 = 还没试建。
	static std::map<std::string, std::filesystem::path> built;
	const auto it = built.find(dir.string());
	if (it != built.end())
		return it->second;
	std::error_code ec;
	if (!std::filesystem::is_directory(dir, ec)) {
		ec.clear();
		std::filesystem::create_directories(dir, ec);
	}
	auto& slot = built[dir.string()];
	if (ec)
		slot.clear();
	else
		slot = dir;
	return slot;
}

/**
 * 临时文件路径（与目标同目录 + 逐次唯一，理由 = 文件头判断 1）。
 * @param finalPath 目标正式路径
 * @return `<final>.<seq>.<salt>.tmp`
 */
inline std::filesystem::path tmpPathFor(const std::filesystem::path& finalPath) {
	return std::filesystem::path(
		fmt::format("{}.{}.{}.tmp", finalPath.string(), nextTmpSeq(), processSalt()));
}

/**
 * 原子落盘收尾：tmp 已写完 ⟹ rename 覆盖到正式路径；失败 = 删 tmp + 走抑制口径。
 * @param tmp 已写完并 close 的临时路径
 * @param finalPath 目标正式路径
 * @return true = 条目已在 finalPath（rename 成功）
 */
inline bool commitRename(const std::filesystem::path& tmp,
	const std::filesystem::path& finalPath) {
	std::error_code ec;
	std::filesystem::rename(tmp, finalPath, ec);  // 同目录 rename = 覆盖式原子替换（POSIX rename(2)）
	if (ec) {
		std::filesystem::remove(tmp, ec);
		noteWriteFailure(fmt::format("rename 到 {} 失败：{}", finalPath.string(), ec.message()));
		return false;
	}
	return true;
}

}  // namespace disk
}  // export block（:disk 的全部名字只对模块内部可见——主接口不 `export import :disk`，
   // 消费者（texture_pool）一个都看不见；这正是"接口分区而非实现分区"要的那条可见性）
}  // namespace Knodax

namespace Knodax {

/**
 * 本次启动的缓存计数（**定义**；声明与口径见主接口 `assetCacheCounters`）。
 * 定义放共享分区 = 计数与写失败抑制两份状态都住箱子（两个载荷分区各自只负责递增）。
 */
AssetCacheCounters& assetCacheCounters() {
	// 函数内静态（同 diagnostics() 的先例）：namespace 作用域可变全局会被 ECS 护栏 R-EC4 点名，
	// 而这里携带的是进程内诊断计数，不参与任何构成决策。
	static AssetCacheCounters counters;
	return counters;
}

/** 启动汇总行（**定义**；声明、读数口径与"何时不出声"见主接口 `logAssetCacheSummary`）。 */
void logAssetCacheSummary() {
	auto& counters = assetCacheCounters();
	if (counters.hits + counters.misses + counters.writes == 0)
		return;  // 一个条目都没走缓存路径（极小场景 / 夹具）——不出声
	// 读数现取现打（照 `textures: 407 资产` 那行的风格），随后清零：本函数是**汇总出口**，
	// 不是"进程内只准打一次"的门——纹理段与环境段各拿自己那一段的真实读数（口径 → 主接口注释）。
	// `损坏` 段只在该项非零时出现：正常启动的读数形状与任务书口径逐字一致。
	std::string line = fmt::format("命中 {} / 未命中 {} / 写盘 {} / 读盘 {:.2f} s",
		counters.hits, counters.misses, counters.writes, counters.readSeconds);
	if (counters.corrupt > 0)
		line += fmt::format(" / 损坏 {}", counters.corrupt);
	disk::say(false, line);
	if (const uint64_t suppressed = disk::writeFailuresSuppressed(); suppressed > 0)
		disk::say(true, fmt::format("另有 {} 次写盘失败已抑制（首条 warn 有点名原因）", suppressed));
	counters = {};
}

}  // namespace Knodax
