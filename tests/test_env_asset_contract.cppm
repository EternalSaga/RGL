module;
#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

/**
 * test_env_asset_contract —— 「配置里写了 `hdr = "env/xxx.hdr"` ⟹ 构建真的会提供这张图」
 * （零设备、零窗口，`just test` 跑）。
 *
 * ## 为什么这条值得单测
 * 引用 `env/` 下天空图的地方 = `qa/configs/` 若干份 + 出厂场景的那一处。**准确条数不在这里抄**
 * （抄一次漂一次，实测这句里的旧数字已经和扫描面差过一轮）：条数与图名数由本用例的
 * 覆盖面读数当场打，低于下限直接红。2026-11-21 起扫描面含 `assets/`（出厂那枚
 * `environment.hdr` 随场景默认下沉进 sidecar 的 `scene` 段）。2026-11-12 之前，
 * 那枚 23 MB 的 `san_giuseppe_bridge_4k.hdr` **只存在于 gitignore 的 `Bistro_v5_2/`**
 * （`cmake/KdxRuntimeAssets.cmake` 的注释还写着"缺失时告警回落 faces PNG，干净 checkout
 * 仍可运行"）。实测该句对 rtgi 这条路径不成立：素材缺失 → 天空表烘焙 `TextureDecodeFailed`
 * → 引擎退出 255 → `just gates` 第五道（rtgi 门开冒烟）红。
 * 也就是说，**一个素材文件名的漂移要跑到 GPU 冒烟才暴露**，反馈弧隔了整整一次构建 + 一次
 * 起进程。本条把它挪进 `just test`（毫秒级）。
 *
 * ## 判据（独立第二实现，刻意不去读 build/）
 * 「构建会提供」只有两条合法通道，两条都复核：
 *   ① `cmake/KdxRuntimeAssets.cmake` 的 `ENV_HDR_FILES` 认了它，**且** 源树里
 *      `assets/env/<名>` 存在、且不是没拉下来的 LFS 指针文本；
 *   ② `tools/qa_scenes.py` 会现场生成它（按文件名在该脚本里查字面量）。
 * 🔴 刻意**不**用「`build/kdx/env/` 里有没有这个文件」当判据：build 是产物，随机器与构建
 * 状态漂，拿它判存在性 = 造一条"换台机器就红"的假判据（同 `rules_text` 排除 `build/…` 的口径）。
 *
 * 三张图正好三种来路，所以两条通道各被真实数据覆盖一次（不是测试自己造的）：
 *   `san_giuseppe_bridge_4k.hdr`（出厂交付图）与 `band_e25_w0.6_i4000.hdr`（nm_rig 窄带图，
 *   其生成脚本 `git:tools/env_band_hdr.py` 已在图变体收敛刀②.2 `d117845` 删除 ⟹ 现不可再生产，
 *   2026-11-12 起随图入库）走 ①；`transparent_gi_dim.hdr` 走 ②（`qa_scenes` 每次现生成）。
 *
 * ## 覆盖面读数与反向半边（缺一条本文件就是假绿）
 * - 引用条数与不同图名数各有**下限**断言：配置目录改名 / 扫描面为空时，"0 条缺失"会被读成
 *   全过，所以先钉"确实扫到了东西"。
 * - 判定函数直接喂一个已知不存在的名字，必须判「缺」——否则「0 缺失」可能只是判定恒真。
 *
 * ## 变异红线（摘掉任一修复，本文件必须红）
 * - 任一配置里写 `hdr = "env/__nope__.hdr"` → 对账红，消息点名是哪份配置。
 * - 把 `ENV_HDR_FILES` 里某个名字删掉（且它不是 `qa_scenes` 生成的）→ 同一对账红。
 * - 把 `assets/env/` 下某张 .hdr 换成未拉取的 LFS 指针 → 判「缺」并给出 `git lfs pull` 那句话。
 */
export module test_env_asset_contract;

import kdxstd;

namespace {

namespace fs = std::filesystem;

/** 仓库根：`KDX_MODULE_SRC_DIR` = <root>/kdx，其父目录即根（先例 = tests/test_restir_gi.cppm）。 */
const fs::path &repoRoot() {
	static const fs::path root = std::string(KDX_MODULE_SRC_DIR) + "/..";
	return root;
}

/** 读源树文件原文；读不到返回空串（调用方必须自己判空，别拿空串当"没有引用"）。 */
std::string readRepo(const fs::path &rel) {
	std::ifstream in(repoRoot() / rel);
	std::stringstream ss;
	ss << in.rdbuf();
	return ss.str();
}

/** 剥掉 lua 行注释：`--` 之后不算代码（注释里满是**旧值**与被否掉的方案，包括旧素材文件名）。 */
std::string stripLuaComment(const std::string &line) {
	bool quote = false;
	char mark = 0;
	std::string out;
	for (std::size_t i = 0; i < line.size(); ++i) {
		const char c = line[i];
		if (quote) {
			out.push_back(c);
			if (c == mark)
				quote = false;
			continue;
		}
		if (c == '"' || c == '\'') {
			quote = true;
			mark = c;
			out.push_back(c);
			continue;
		}
		if (c == '-' && i + 1 < line.size() && line[i + 1] == '-')
			break;
		out.push_back(c);
	}
	return out;
}

/// 一处引用：哪份配置的哪一行引用了哪张图（消息里必须给到配置名，否则"缺失"无从归因）。
struct EnvRef {
	std::string config;  // 仓库相对路径
	std::string name;    // 去掉 env/ 前缀的图名
};

/// 扫 `configs`、`qa/configs` 与 **`assets`**（sidecar）下全部 .lua，收集 `hdr = "env/<名>"` 引用。
/// `assets` 这一格是 2026-11-21 场景默认下沉批补的：出厂那枚 `environment.hdr` 从
/// `configs/scene.lua` 搬进 `models/名字.kdx.lua` 的 `scene` 段，扫描面不加 `assets` 就会**看不见**
/// 它。⚠ 读数（2026-11-21 本机变异）：`configs` 现在 0 处、`qa/configs` 15 处、`assets` 1 处；
/// 用例在本函数扫描面**含不含 `assets`** 两种情况下**都绿**（断言数 22 vs 21）——出厂这张
/// `san_giuseppe_bridge_4k.hdr` 同时被 15 处 QA 引用兜着，所以本批**没有**新增一条会红的判据。
/// 这格扫描面挡的是未来的形态：**只有** sidecar 引用的图（新资产自带天空而 QA 没抄）——那种引用
/// 若不在扫描面里，缺失时只有一条 warn + 回落 faces PNG，正是要拦的静默降级。
std::vector<EnvRef> collectEnvRefs() {
	// raw string 用 rx 定界符：模式里有 `)"`（捕获组收尾紧跟引号），裸 R"(...)" 会被提前终止
	// （同一个坑在 tools/imgqa/engine_profile.cpp 的注释里也记着）。
	static const std::regex rx(R"rx(hdr\s*=\s*"env/([^"]+\.hdr)")rx");
	std::vector<EnvRef> refs;
	for (const char *dir : {"configs", "qa/configs", "assets"}) {
		const fs::path base = repoRoot() / dir;
		if (!fs::is_directory(base))
			continue;  // 覆盖面由下面的下限断言兜，这里不出声是为了让各目录可缺
		for (const auto &e : fs::recursive_directory_iterator(base)) {
			if (!e.is_regular_file() || e.path().extension() != ".lua")
				continue;
			const std::string text = readRepo(e.path().string());
			std::istringstream lines(text);
			std::string raw;
			while (std::getline(lines, raw)) {
				const std::string line = stripLuaComment(raw);
				for (std::sregex_iterator it(line.begin(), line.end(), rx), end; it != end; ++it)
					refs.push_back({fs::relative(e.path(), repoRoot()).string(), (*it)[1].str()});
			}
		}
	}
	return refs;
}

/**
 * 通道①：cmake 认了它，且源树里真有这张图（不是未拉取的 LFS 指针）。
 * @param why 失败原因（判「缺」时必填，给人类下一步动作）
 */
bool providedByCmake(const std::string &name, std::string &why) {
	static const std::regex rxSet(R"(set\(\s*ENV_HDR_FILES\b([^)]*)\))", std::regex::multiline);
	const std::string cmake = readRepo("cmake/KdxRuntimeAssets.cmake");
	if (cmake.empty()) {
		why = "读不到 cmake/KdxRuntimeAssets.cmake（判据本身失效，不是「没引用素材」）";
		return false;
	}
	std::smatch m;
	if (!std::regex_search(cmake, m, rxSet)) {
		why = "cmake/KdxRuntimeAssets.cmake 里没有 ENV_HDR_FILES 这张表了";
		return false;
	}
	if (m[1].str().find(name) == std::string::npos)
		return false;  // 表里没有 ⟹ 再看通道②，不是错误
	const fs::path hdr = repoRoot() / "assets/env" / name;
	std::error_code ec;
	if (!fs::is_regular_file(hdr, ec)) {
		why = "表里认了，但源树缺 assets/env/" + name + "（跑 git lfs pull --include assets/env）";
		return false;
	}
	std::ifstream in(hdr);
	std::string head(40, '\0');
	in.read(head.data(), 40);
	head.resize(static_cast<std::size_t>(in.gcount()));
	if (head.rfind("version https://git-lfs", 0) == 0) {
		why = "assets/env/" + name + " 还是 LFS 指针文本（对象没拉下来）：git lfs pull --include assets/env";
		return false;
	}
	return true;
}

/// 通道②：`tools/qa_scenes.py` 现场生成它（可再生产物不必入库）。
bool providedByQaScenes(const std::string &name) {
	const std::string py = readRepo("tools/qa_scenes.py");
	return !py.empty() && py.find(name) != std::string::npos;
}

/// 两条通道的对账本体（供正向数据与反向半边共用——反向必须打同一个函数才算数）。
bool provided(const std::string &name, std::string &why) {
	std::string cmakeWhy;
	if (providedByCmake(name, cmakeWhy))
		return true;
	if (providedByQaScenes(name))
		return true;
	why = cmakeWhy.empty() ? "两条通道都没有它：既不在 cmake 的 ENV_HDR_FILES（或源树缺该图），"
				"tools/qa_scenes.py 也不生成它"
		: cmakeWhy;
	return false;
}

}  // namespace

TEST_CASE("环境贴图供给对账：配置引用的每张 env/*.hdr 都得有来路（cmake 拷贝表 或 qa_scenes 生成）") {
	const auto refs = collectEnvRefs();

	// ── 覆盖面读数：扫描面塌了「0 条缺失」就是假绿，所以先钉「确实扫到了引用」──
	// 下限取 10 而不是 13：允许少几处编辑，但配置目录整体失配（<10）一定拦下。
	REQUIRE_MESSAGE(refs.size() >= 10u, "只扫到 " << refs.size() << " 处 env/*.hdr 引用——"
		"configs/ 或 qa/configs/ 的形态变了？本判据的扫描面已经失效");
	std::set<std::string> names;
	for (const auto &r : refs)
		names.insert(r.name);
	CHECK_MESSAGE(names.size() >= 3u, "只有 " << names.size() << " 张不同的环境贴图被引用，"
		"而两条供给通道各需要真实数据覆盖一次才谈得上「通道在工作」");

	// ── 判据本体 ──
	for (const auto &r : refs) {
		std::string why;
		CHECK_MESSAGE(provided(r.name, why), r.config << " 引用 env/" << r.name << " 而构建不提供："
			<< why);
	}

	// ── 通道级阳性锚点：两条通道各至少命中一张（否则「全部走同一条通道」会让另一条静默失效）──
	std::size_t viaCmake = 0, viaQa = 0;
	for (const std::string &n : names) {
		std::string why;
		if (providedByCmake(n, why))
			++viaCmake;
		if (providedByQaScenes(n))
			++viaQa;
	}
	CHECK(viaCmake >= 1u);
	CHECK(viaQa >= 1u);

	// ── 反向半边：判定函数喂一个不存在的名字必须判「缺」──
	// 少了这一条，上面「0 条缺失」完全可能是「判定恒真」。
	std::string why;
	CHECK_FALSE(provided("__definitely_not_a_real_env_hdr__.hdr", why));
	CHECK_MESSAGE(!why.empty(), "判「缺」时必须给出原因，否则失败不可归因");
}
