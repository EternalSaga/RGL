module;
#include <fmt/format.h>  // 失败消息/日志拼装（第三方头，GMF 允许）
#include <filesystem>    // 缓存目录 + 原子 rename + 删除坏文件（GMF 例外清单成员，同 asset_cache）
export module rtgi_bake:cache_disk;

/**
 * rtgi_bake 的 **持久磁盘缓存：磁盘读写/原子落盘/旁路决策/计数分区**（W-C4 的设备外半边）。
 *
 * 与 `:cache` 的缝：本分区答「文件怎么原子写、坏了怎么拒、哪组输入变了、何时旁路」，
 * `:cache` 答「键怎么序列化、头/payload 怎么编解码」。读坏文件 = WARN 点名原因 + 删除并
 * 当作未命中重烘；缺失 = 静默未命中（附相对最近条目的变化组归因）；写盘失败只 WARN 不阻断。
 */
import rtgi_bake;  // 分区 impl 显式 import 主接口
import :cache;  // 内部键/头/payload 编解码与整读文件（模块内共享，不对外 re-export）
import :cache_spec;  // C2c-4 specular 缓存段编解码/自适应校验（模块内共享）
import kdxstd;
import kdxlogger;
import timing_util;  // steadyNowNs / toMs

namespace Knodax {

namespace {

/** 字符串小写化（环境开关比较用）。 */
std::string lowerAscii(std::string s) {
	for (char& c : s)
		if (c >= 'A' && c <= 'Z')
			c = static_cast<char>(c - 'A' + 'a');
	return s;
}

/** 进程内写序号（同目录唯一 tmp 名后缀；同 asset_cache_disk 先例）。 */
std::size_t nextTmpSeq() {
	static std::size_t seq = 0;
	return ++seq;
}

/** 进程盐 = 静态变量地址（PIE+ASLR；只防临时名碰撞，不是原子性支点）。 */
std::size_t processSalt() {
	static const std::size_t anchor = 0;
	return reinterpret_cast<std::size_t>(&anchor);
}

/** 扫描用：读一个文件并解析自洽头（失败返回 false，不抛不出声）。 */
bool scanHeader(const std::filesystem::path& path, RtgiCacheHeaderView& out) {
	std::vector<uint8_t> bytes;
	if (!rtgiCacheReadWholeFile(path.string(), bytes))
		return false;
	std::string why;
	return rtgiCacheParseHeader(bytes, out, why);
}

/** 找到目录里 mtime 最新的同格式缓存头（用于 miss 时点名变化组）。 */
bool newestHeaderInDir(const std::filesystem::path& dir, RtgiCacheHeaderView& out,
	std::string& outName) {
	std::error_code ec;
	if (!std::filesystem::is_directory(dir, ec))
		return false;
	bool found = false;
	std::filesystem::file_time_type newest{};
	for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
		if (ec)
			break;
		const std::string name = entry.path().filename().string();
		if (!name.starts_with("rtgi_grid-") || !name.ends_with(".bin"))
			continue;
		RtgiCacheHeaderView header;
		if (!scanHeader(entry.path(), header))
			continue;
		const auto mt = entry.last_write_time(ec);
		if (ec)
			continue;
		if (!found || mt > newest) {
			found = true;
			newest = mt;
			out = header;
			outName = name;
		}
	}
	return found;
}

/** miss 归因：相对最近缓存条目点名变化组；无条目时如实说目录为空/无有效头。 */
std::string describeMiss(const std::string& cacheDir, const RtgiGridCacheKey& key) {
	const std::filesystem::path dir(cacheDir);
	RtgiCacheHeaderView header;
	std::string name;
	if (!newestHeaderInDir(dir, header, name))
		return fmt::format("无缓存条目（key {:016x}；目录里没有可用缓存头）", key.hash);
	RtgiGridCacheKey other;
	other.groups = header.groupHashes;
	std::string changed;
	for (const auto& g : rtgiGridCacheChangedGroups(other, key)) {
		if (!changed.empty())
			changed += ",";
		changed += g;
	}
	if (changed.empty())
		changed = "（组哈希相同，总键不同）";
	return fmt::format("无此键条目（key {:016x}；相对最近条目 {} 变化组: {}）", key.hash,
		name, changed);
}

/** 头部身份校验（键哈希 + 15 组哈希）；返回空串 = 通过。 */
std::string headerKeyIssue(const RtgiGridCacheKey& key, const RtgiCacheHeaderView& h) {
	if (h.keyHash != key.hash)
		return fmt::format("头部键哈希 {:016x} ≠ 期望 {:016x}（文件改错名/键碰撞）",
			h.keyHash, key.hash);
	for (uint32_t g = 0; g < kRtgiGridCacheGroupCount; ++g)
		if (h.groupHashes[g] != key.groups[g])
			return fmt::format("第 {} 组哈希不符（{}：头部 {:016x} ≠ 键 {:016x}）", g,
				rtgiGridCacheGroupName(g), h.groupHashes[g], key.groups[g]);
	return {};
}

/** 完整读取校验（键/形状/长度/校验和/specular 段）；返回空串 = 通过。 */
std::string validateLoaded(const RtgiBakeInput& input, const RtgiGridCacheKey& key,
	const RtgiCacheHeaderView& h, const std::vector<uint8_t>& bytes,
	std::optional<RtgiSpecularCacheSection>& specOut) {
	specOut.reset();
	if (auto issue = headerKeyIssue(key, h); !issue.empty())
		return issue;
	const RtgiGridParams& params = input.params;
	if (h.probeCount != gridProbeCount(params) || h.resX != params.resX
		|| h.resY != params.resY || h.resZ != params.resZ
		|| h.raysPerProbe != params.raysPerProbe || h.fieldIterations != input.fieldIterations)
		return fmt::format(
			"形状/轮数不符（头部 {}x{}x{} probes={} rays={} iter={}；期望 {}x{}x{} probes={} rays={} iter={}）",
			h.resX, h.resY, h.resZ, h.probeCount, h.raysPerProbe, h.fieldIterations,
			params.resX, params.resY, params.resZ, gridProbeCount(params),
			params.raysPerProbe, input.fieldIterations);
	const uint64_t probeCount = gridProbeCount(params);
	const uint64_t diffuseBytes = static_cast<uint64_t>(kGridPlaneCount) * probeCount * 4u
		* sizeof(float);
	const uint64_t minPayload = diffuseBytes + kRtgiCacheSpecSectionHeaderBytes;
	if (h.payloadBytes < minPayload)
		return fmt::format("payload 字节数 {} < 最小 {}（漫反射 {} + specular 段头 {}）",
			h.payloadBytes, minPayload, diffuseBytes, kRtgiCacheSpecSectionHeaderBytes);
	if (bytes.size() != static_cast<size_t>(kRtgiGridCacheHeaderBytes + h.payloadBytes))
		return fmt::format("文件长度 {} ≠ 头 {} + payload {}（截断/多尾）", bytes.size(),
			kRtgiGridCacheHeaderBytes, h.payloadBytes);
	const uint64_t gotHash = rtgiHashWords(bytes.data() + kRtgiGridCacheHeaderBytes,
		static_cast<size_t>(h.payloadBytes), kRtgiCachePayloadSeed);
	if (gotHash != h.payloadHash)
		return fmt::format("payload 校验和 {:016x} ≠ 头部 {:016x}（字节被改）", gotHash,
			h.payloadHash);
	std::string sectionReason;
	const size_t specOff = static_cast<size_t>(kRtgiGridCacheHeaderBytes + diffuseBytes);
	std::optional<RtgiSpecularCacheSection> section;
	if (!rtgiCacheDecodeSpecSection(bytes, specOff, section, sectionReason))
		return fmt::format("specular 段损坏：{}", sectionReason);
	if (section.has_value()) {
		const std::string issue = rtgiSpecularCacheSectionIssue(input, *section);
		if (!issue.empty())
			return fmt::format("specular 段与输入/契约不符：{}", issue);
		specOut = std::move(section);
	}
	return {};
}

/** 读盘被拒：计数 + WARN + 删除坏文件；返回 Rejected 结果。 */
RtgiGridCacheReadResult rejectLoad(RtgiGridCacheReadResult out, const RtgiGridCacheKey& key,
	uint64_t startNs, const std::string& reason) {
	auto& counters = rtgiGridCacheCounters();
	out.status = RtgiGridCacheReadStatus::Rejected;
	out.reason = reason;
	out.readMs = toMs(steadyNowNs() - startNs);
	++counters.misses;
	++counters.corrupt;
	counters.readSeconds += out.readMs / 1000.0;
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("rtgi: grid bake cache 损坏（key={:016x} path={}）：{} —— 删除并重烘",
			key.hash, out.path, reason);
	std::error_code rmEc;
	std::filesystem::remove(std::filesystem::path(out.path), rmEc);
	return out;
}

/** 保证缓存目录存在；失败 WARN 并返回 false（缓存不可写不阻断启动/烘焙）。 */
bool ensureCacheDir(const std::filesystem::path& dir) {
	std::error_code ec;
	if (std::filesystem::is_directory(dir, ec))
		return true;
	ec.clear();
	std::filesystem::create_directories(dir, ec);
	if (!ec)
		return true;
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("rtgi: grid bake cache 写盘失败：创建目录 {} 失败：{}（缓存不可写只影响下次重烘）",
			dir.string(), ec.message());
	return false;
}

/** 原子写单个缓存文件（同目录唯一 tmp + rename）；失败 WARN 返回 false。 */
bool writeFileAtomic(const std::string& finalPath, const std::string& dir,
	const std::vector<uint8_t>& header, const std::vector<uint8_t>& payload) {
	if (!ensureCacheDir(std::filesystem::path(dir)))
		return false;
	const std::filesystem::path tmp(fmt::format("{}.{}.{}.tmp", finalPath, nextTmpSeq(),
		processSalt()));
	{
		std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
		if (!out.is_open()) {
			if (auto* logger = KDXLogger::getInstance())
				logger->warn("rtgi: grid bake cache 写盘失败：打不开临时文件 {}（缓存不可写只影响下次重烘）",
					tmp.string());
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
			if (auto* logger = KDXLogger::getInstance())
				logger->warn("rtgi: grid bake cache 写盘失败：写 {} 未完成（磁盘满？）",
					tmp.string());
			return false;
		}
	}
	std::error_code renameEc;
	std::filesystem::rename(tmp, std::filesystem::path(finalPath), renameEc);
	if (!renameEc)
		return true;
	std::error_code rmEc;
	std::filesystem::remove(tmp, rmEc);
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("rtgi: grid bake cache 写盘失败：rename 到 {} 失败：{}", finalPath,
			renameEc.message());
	return false;
}

}  // namespace

/** 契约见主接口 `rtgi_bake.cppm` 的声明（`KDX_RTGI_CACHE_DIR` 覆盖默认目录）。 */
std::string rtgiGridCacheDir() {
	if (const char* dir = std::getenv("KDX_RTGI_CACHE_DIR"); dir != nullptr && *dir != 0)
		return std::string(dir);
	return std::string(kRtgiGridCacheDefaultDir);
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（`KDX_RTGI_CACHE` 为 0/false/off 禁用）。 */
bool rtgiGridCacheDisabledByEnv() {
	const char* v = std::getenv("KDX_RTGI_CACHE");
	if (v == nullptr || *v == 0)
		return false;
	const std::string s = lowerAscii(v);
	return s == "0" || s == "false" || s == "off";
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（键 → `<dir>/rtgi_grid-<hash16>-p<n>-v<ver>.bin`）。 */
std::string rtgiGridCachePath(const RtgiGridCacheKey& key, uint32_t probeCount,
	const std::string& cacheDir) {
	const std::string dir = cacheDir.empty() ? rtgiGridCacheDir() : cacheDir;
	const std::string name = fmt::format("rtgi_grid-{:016x}-p{}-v{}.bin", key.hash,
		probeCount, kRtgiGridCacheFormatVersion);
	return (std::filesystem::path(dir) / name).string();
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（完整校验 + 坏文件删除 + 变化组归因）。 */
RtgiGridCacheReadResult rtgiGridCacheLoad(const RtgiGridCacheKey& key,
	const RtgiBakeInput& input, const std::string& cacheDir) {
	auto& counters = rtgiGridCacheCounters();
	const uint32_t probeCount = gridProbeCount(input.params);
	RtgiGridCacheReadResult out;
	out.path = rtgiGridCachePath(key, probeCount, cacheDir);
	const uint64_t startNs = steadyNowNs();
	std::error_code ec;
	if (!std::filesystem::exists(std::filesystem::path(out.path), ec)) {
		out.status = RtgiGridCacheReadStatus::MissMissing;
		out.reason = describeMiss(
			cacheDir.empty() ? rtgiGridCacheDir() : cacheDir, key);
		++counters.misses;
		if (auto* logger = KDXLogger::getInstance())
			logger->info("rtgi: grid bake cache miss key={:016x} path={} —— {}", key.hash,
				out.path, out.reason);
		return out;
	}
	std::vector<uint8_t> bytes;
	if (!rtgiCacheReadWholeFile(out.path, bytes))
		return rejectLoad(out, key, startNs, "文件读不出来（权限/IO 错误）");
	RtgiCacheHeaderView header;
	std::string reason;
	if (!rtgiCacheParseHeader(bytes, header, reason))
		return rejectLoad(out, key, startNs, reason);
	std::optional<RtgiSpecularCacheSection> specular;
	if (auto issue = validateLoaded(input, key, header, bytes, specular); !issue.empty())
		return rejectLoad(out, key, startNs, issue);

	const uint64_t diffuseBytes = static_cast<uint64_t>(kGridPlaneCount)
		* static_cast<uint64_t>(probeCount) * 4u * sizeof(float);
	out.planes = rtgiCacheDecodePayload(bytes, kRtgiGridCacheHeaderBytes,
		static_cast<size_t>(diffuseBytes));
	out.specular = std::move(specular);
	out.payloadBytes = header.payloadBytes;
	out.status = RtgiGridCacheReadStatus::Hit;
	out.readMs = toMs(steadyNowNs() - startNs);
	++counters.hits;
	counters.readSeconds += out.readMs / 1000.0;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: grid bake cache hit key={:016x} path={} diffuse={}B payload={}B specular={} iter={} read={:.3f} ms（跳过 2 档 bakeOnce 与 {} 轮修正）",
			key.hash, out.path, diffuseBytes, out.payloadBytes,
			out.specular.has_value() ? "present" : "absent", input.fieldIterations,
			out.readMs, input.fieldIterations);
	return out;
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（原子 tmp+rename，失败只 WARN 不阻断）。 */
bool rtgiGridCacheStore(const RtgiGridCacheKey& key, const RtgiBakeInput& input,
	const std::vector<float>& planes, const std::optional<RtgiSpecularCacheSection>& specular,
	const std::string& cacheDir) {
	auto& counters = rtgiGridCacheCounters();
	const uint32_t probeCount = gridProbeCount(input.params);
	const uint64_t expectedFloats
		= static_cast<uint64_t>(kGridPlaneCount) * probeCount * 4u;
	if (probeCount == 0u || planes.size() != expectedFloats) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("rtgi: grid bake cache 拒写：平面长度 {} floats ≠ 期望 {}（probes={}）",
				planes.size(), expectedFloats, probeCount);
		return false;
	}
	if (specular.has_value()) {
		const std::string issue = rtgiSpecularCacheSectionIssue(input, *specular);
		if (!issue.empty()) {
			if (auto* logger = KDXLogger::getInstance())
				logger->warn("rtgi: grid bake cache 拒写：specular 段非法（{}）", issue);
			return false;
		}
	}
	const std::string dir = cacheDir.empty() ? rtgiGridCacheDir() : cacheDir;
	const std::string finalPath = rtgiGridCachePath(key, probeCount, dir);
	std::vector<uint8_t> payload = rtgiCacheEncodePayload(planes);
	const std::vector<uint8_t> section = rtgiCacheEncodeSpecSection(specular);
	payload.insert(payload.end(), section.begin(), section.end());
	const uint64_t payloadHash = rtgiHashWords(payload.data(), payload.size(),
		kRtgiCachePayloadSeed);
	const std::vector<uint8_t> header = rtgiCacheBuildHeader(key, input.params,
		input.fieldIterations, payload.size(), payloadHash);
	if (!writeFileAtomic(finalPath, dir, header, payload))
		return false;
	++counters.writes;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: grid bake cache write key={:016x} path={} bytes={}（{} 探针 × 9 平面 × 16B + specular {}）",
			key.hash, finalPath, payload.size(), probeCount,
			specular.has_value()
				? fmt::format("{} 探针 / atlas0 {}B / atlas1 {}B",
					specular->probes.size(), specular->atlas0.size(),
					specular->atlas1.size())
				: std::string("present=0"));
	return true;
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（动态几何/显式冷跑/环境禁用/文件不可读均旁路）。 */
RtgiGridCachePlan rtgiGridCachePlan(const RtgiBakeInput& input) {
	RtgiGridCachePlan plan;
	if (input.dynamicBlasCount > 0u) {
		rtgiGridCacheLogBypass(fmt::format(
			"动态几何 dynamicBlasCount={} > 0（蒙皮/逐帧 BLAS，静态场缓存不可信）",
			input.dynamicBlasCount), true);
		return plan;
	}
	if (input.cacheBypass) {
		rtgiGridCacheLogBypass("调用方显式要求冷跑/诊断（cacheBypass=true）", false);
		return plan;
	}
	if (rtgiGridCacheDisabledByEnv()) {
		rtgiGridCacheLogBypass("KDX_RTGI_CACHE=0", false);
		return plan;
	}
	RtgiGridCacheKeyMeta meta;
	if (!rtgiGridCacheFileIdentity(std::string(kRtgiProbeGridSpvPath),
			meta.shaderContentHash, meta.shaderContentSize)) {
		rtgiGridCacheLogBypass(fmt::format("无法读取 SPV 内容身份 {}", kRtgiProbeGridSpvPath),
			true);
		return plan;
	}
	if (input.specularEnabled) {
		struct SpecSpv {
			std::string_view path;
			uint64_t* hash;
			uint64_t* size;
		};
		const SpecSpv specSpvs[] = {
			{kRtgiSpecularProbeSpvPath, &meta.specularProbeShaderHash,
				&meta.specularProbeShaderSize},
			{kRtgiSpecularBoxSpvPath, &meta.specularBoxShaderHash,
				&meta.specularBoxShaderSize},
			{kRtgiSpecularPrefilterSpvPath, &meta.specularPrefilterShaderHash,
				&meta.specularPrefilterShaderSize},
		};
		for (const auto& spv : specSpvs) {
			if (!rtgiGridCacheFileIdentity(std::string(spv.path), *spv.hash, *spv.size)) {
				rtgiGridCacheLogBypass(
					fmt::format("无法读取镜面 SPV 内容身份 {}", spv.path), true);
				return plan;
			}
		}
	}
	if (input.emissiveEnabled) {
		// 方案 A：Emissive 组含自发光 SPV 内容身份 ⟹ 门开时读不到身份就旁路（不写一个
		// 不知道吃什么 shader 的键）。
		if (!rtgiGridCacheFileIdentity(std::string(kRtgiEmissiveProbeSpvPath),
				meta.emissiveShaderContentHash, meta.emissiveShaderContentSize)) {
			rtgiGridCacheLogBypass(
				fmt::format("无法读取自发光 SPV 内容身份 {}", kRtgiEmissiveProbeSpvPath), true);
			return plan;
		}
	}
	if (!rtgiGridCacheFileIdentity(input.skyHdrPath, meta.skyHdrContentHash,
			meta.skyHdrContentSize)) {
		rtgiGridCacheLogBypass(
			fmt::format("无法读取天空 HDR 内容身份 {}", input.skyHdrPath), true);
		return plan;
	}
	plan.key = rtgiGridCacheKey(input, meta);
	plan.cacheDir = rtgiGridCacheDir();
	plan.enabled = true;
	return plan;
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（函数内静态计数，同 assetCacheCounters 先例）。 */
RtgiGridCacheCounters& rtgiGridCacheCounters() {
	static RtgiGridCacheCounters counters;
	return counters;
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（旁路计数 + 日志）。 */
void rtgiGridCacheLogBypass(std::string_view reason, bool warn) {
	auto& counters = rtgiGridCacheCounters();
	++counters.bypasses;
	if (auto* logger = KDXLogger::getInstance()) {
		if (warn)
			logger->warn("rtgi: grid bake cache BYPASS：{}", reason);
		else
			logger->info("rtgi: grid bake cache bypass：{}（本次不读不写缓存）", reason);
	}
}

/** 契约见主接口 `rtgi_bake.cppm` 的声明（汇总行，有活动才出声并清零计数）。 */
void rtgiGridCacheLogSummary() {
	auto& c = rtgiGridCacheCounters();
	if (c.hits + c.misses + c.writes + c.bypasses == 0u)
		return;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: grid bake cache: 命中 {} / 未命中 {} / 损坏 {} / 写盘 {} / 旁路 {} / 读盘 {:.2f} ms",
			c.hits, c.misses, c.corrupt, c.writes, c.bypasses, c.readSeconds * 1000.0);
	c = {};
}

}  // namespace Knodax
