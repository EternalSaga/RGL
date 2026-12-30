// cell_map_bench —— CellMap doc 序列化/解析/校验/apply 的离线测量工具（P3 读数用）。
//
// 每个真实资产目录 = 一个 data 目录（cell_map.lua；旧式 doc 还会带 terrain.kdx.lua），
// 另外固定跑两张 1500×1500 合成图：9 带平滑图与逐格交替的最坏交替图。输出 payload
// 字节数与四步耗时（毫秒）：toLuaSource / parseCellMap / validateCellMap / applyCellMap，
// 另附源码→CellMap 的完整入口 parseCellMapLua（Lua VM + 解析），方便估算真实装载成本。
//
// 用法：
//   just cell-map-bench                       # 只跑合成两图
//   just cell-map-bench qa/configs/village/data \
//       /home/robin/program/goldensun_assets/village_fantasy/export
//
// 计时口径：预热一次后按目标总时长自适应迭代次数（2..1000 次），报平均值与最小值；
// 读数是本机 Release 构建的墙钟，绑机器，不拿来当跨机红线。解析上限：真实/平滑图用
// 默认上限；最坏交替图（1500² = 2.25M run）会先打印默认上限的拒绝，再用放宽后的上限
// 量真实开销。

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <entt/entt.hpp>
#include <filesystem>
#include <fstream>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

import kdxstd;
import vkerror;
import lua_config;
import lua_roles_generated;
import mesh_cell_map;
import mesh_cell_map_io;
import mesh_terrain_io;
import mesh_cell_apply;
import scene_context;

namespace {

using Clock = std::chrono::steady_clock;

double msSince(Clock::time_point start) {
	return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

std::optional<std::string> readTextFile(const std::filesystem::path& path) {
	std::ifstream in(path, std::ios::binary);
	if (!in.is_open())
		return std::nullopt;
	return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

struct Timing {
	int reps = 0;
	double avgMs = 0.0;
	double minMs = 0.0;
};

/** 预热一次后按目标 100ms 自适应迭代次数（2..1000），fn 返回 false = 失败退出。 */
template <typename Fn>
Timing measure(const char* what, Fn&& fn) {
	auto runOnce = [&]() -> double {
		const auto t0 = Clock::now();
		const bool ok = fn();
		const double ms = msSince(t0);
		if (!ok) {
			std::printf("  [FAIL] %s 执行失败\n", what);
			std::exit(1);
		}
		return ms;
	};
	const double first = runOnce();
	const int reps = std::clamp(static_cast<int>(100.0 / std::max(first, 0.001)), 2, 1000);
	double total = 0.0;
	double best = 1e300;
	for (int i = 0; i < reps; ++i) {
		const double ms = runOnce();
		total += ms;
		best = std::min(best, ms);
	}
	return Timing{.reps = reps, .avgMs = total / reps, .minMs = best};
}

size_t countRuns(const std::vector<uint8_t>& column) {
	if (column.empty())
		return 0;
	size_t runs = 1;
	for (size_t i = 1; i < column.size(); ++i)
		if (column[i] != column[i - 1])
			++runs;
	return runs;
}

struct Scenario {
	std::string label;
	Knodax::CellMap map;
	Knodax::CellMapParseLimits limits = Knodax::CellMapParseLimits{};
	size_t diskDocBytes = 0;
	size_t diskSidecarBytes = 0;
	bool haveDiskBytes = false;
	bool isLegacy = false;
};

/** 读一个真实 data 目录（cell_map.lua；带地形列时合并同目录 sidecar）。 */
std::optional<Scenario> loadAssetScenario(std::string_view label,
	const std::filesystem::path& dir) {
	const std::filesystem::path docPath = dir / "cell_map.lua";
	auto docSource = readTextFile(docPath);
	if (!docSource) {
		std::printf("[跳过] 读不到 %s\n", docPath.string().c_str());
		return std::nullopt;
	}
	auto root = Knodax::parseLuaConfig(*docSource, docPath.string(), Knodax::kLuaRoleDocLevel);
	if (!root) {
		std::printf("[失败] %s 不是合法 Lua: %s\n", docPath.string().c_str(),
			root.error().c_str());
		return std::nullopt;
	}
	Scenario sc;
	sc.label = std::string{label};
	sc.diskDocBytes = docSource->size();
	sc.haveDiskBytes = true;
	const auto terrainSource = Knodax::readTerrainSource(*root);
	if (!terrainSource) {
		std::printf("[失败] %s terrain_source 读取失败: %s\n", docPath.string().c_str(),
			terrainSource.error().message.c_str());
		return std::nullopt;
	}
	if (terrainSource->has_value()) {
		sc.isLegacy = true;
		const std::filesystem::path sidecarPath = dir / **terrainSource;
		auto sidecarSource = readTextFile(sidecarPath);
		if (!sidecarSource) {
			std::printf("[失败] 读不到 sidecar %s\n", sidecarPath.string().c_str());
			return std::nullopt;
		}
		sc.diskSidecarBytes = sidecarSource->size();
		auto sidecarRoot = Knodax::parseLuaConfig(*sidecarSource, sidecarPath.string(), Knodax::kLuaRoleSidecarTerrain);
		if (!sidecarRoot) {
			std::printf("[失败] %s 不是合法 Lua: %s\n", sidecarPath.string().c_str(),
				sidecarRoot.error().c_str());
			return std::nullopt;
		}
		auto sidecar = Knodax::parseTerrainSidecar(*sidecarRoot);
		if (!sidecar) {
			std::printf("[失败] %s 不是合法 sidecar: %s\n", sidecarPath.string().c_str(),
				sidecar.error().message.c_str());
			return std::nullopt;
		}
		auto merged = Knodax::mergeTerrainDoc(*root, *sidecar);
		if (!merged) {
			std::printf("[失败] %s 与 sidecar 合并失败: %s\n", docPath.string().c_str(),
				merged.error().message.c_str());
			return std::nullopt;
		}
		sc.map = std::move(*merged);
	} else {
		auto parsed = Knodax::parseCellMap(*root);
		if (!parsed) {
			std::printf("[失败] %s 解析失败: %s\n", docPath.string().c_str(),
				parsed.error().message.c_str());
			return std::nullopt;
		}
		sc.map = std::move(*parsed);
	}
	return sc;
}

Knodax::CellMap syntheticSmooth1500() {
	Knodax::CellMap map = Knodax::makeCellMap(1500, 1500);
	for (uint32_t z = 0; z < 1500; ++z) {
		const uint8_t band = static_cast<uint8_t>(z * 9 / 1500);
		for (uint32_t x = 0; x < 1500; ++x)
			map.level[map.index(x, z)] = band;
	}
	map.flags.assign(map.cellCount(), Knodax::cell_flags::Walkable);
	map.terrain.assign(map.cellCount(), 3);
	Knodax::Placement p;
	p.id = 1;
	p.cellX = 0;
	p.cellZ = 0;
	p.width = 2;
	p.depth = 2;
	map.placements.push_back(p);
	Knodax::CellLink link;
	link.fromCell = 0;
	link.toCell = 1;
	link.kind = Knodax::LinkKind::Ramp;
	map.links.push_back(link);
	(void)Knodax::rebuildPlacementColumn(map);
	return map;
}

Knodax::CellMap syntheticWorstAlternating1500() {
	Knodax::CellMap map = Knodax::makeCellMap(1500, 1500);
	for (uint32_t z = 0; z < 1500; ++z)
		for (uint32_t x = 0; x < 1500; ++x)
			map.level[map.index(x, z)] = static_cast<uint8_t>((x + z) & 1u);
	map.flags.assign(map.cellCount(), Knodax::cell_flags::Walkable);
	map.terrain.assign(map.cellCount(), 0);
	return map;
}

void runScenario(Scenario&& sc) {
	auto canonical = Knodax::toLuaSource(sc.map);
	if (!canonical) {
		std::printf("[失败] %s 序列化失败: %s\n", sc.label.c_str(),
			canonical.error().message.c_str());
		std::exit(1);
	}
	const std::string& text = *canonical;
	auto root = Knodax::parseCellMapLuaRoot(text, sc.label, sc.limits);
	if (!root) {
		std::printf("[失败] %s 规范化文本解析根表失败: %s\n", sc.label.c_str(),
			root.error().message.c_str());
		std::exit(1);
	}
	auto check = Knodax::parseCellMapWithLimits(*root, sc.limits);
	if (!check) {
		std::printf("[失败] %s 规范化文本解析失败: %s\n", sc.label.c_str(),
			check.error().message.c_str());
		std::exit(1);
	}
	if (!(*check == sc.map)) {
		std::printf("[失败] %s 规范化往返不等于原图\n", sc.label.c_str());
		std::exit(1);
	}

	// apply 夹具：每个摆放引用资产按出现次数建同量槽（单图元池；尺寸取统一盒，
	// 矩阵数值不影响耗时）。
	std::map<uint32_t, uint32_t> required;
	for (const auto& p : sc.map.placements)
		++required[p.asset];
	entt::registry rg;
	std::vector<Knodax::PlacementAssetInfo> infos;
	for (const auto& [asset, count] : required) {
		Knodax::PlacementAssetInfo info;
		info.asset = asset;
		infos.push_back(info);
		for (uint32_t slot = 0; slot < count; ++slot) {
			const entt::entity e = rg.create();
			rg.emplace<Knodax::MeshRef>(e, Knodax::MeshRef{.asset = asset, .objectSlot = slot});
			auto& tf = rg.emplace<Knodax::Transform>(e);
			tf.absolute = glm::dmat4{1.0};
			tf.local = glm::mat4{1.0f};
		}
	}
	auto runtime = Knodax::buildCellMapRuntime(rg, sc.map, infos);
	if (!runtime) {
		std::printf("[失败] %s apply 夹具建池失败: %s\n", sc.label.c_str(),
			runtime.error().c_str());
		std::exit(1);
	}

	const Timing toLua = measure("toLuaSource", [&] {
		auto result = Knodax::toLuaSource(sc.map);
		return result.has_value();
	});
	const Timing parseRoot = measure("parseCellMap", [&] {
		auto result = Knodax::parseCellMapWithLimits(*root, sc.limits);
		return result.has_value();
	});
	const Timing parseLua = measure("parseCellMapLua", [&] {
		auto result = Knodax::parseCellMapLua(text, sc.label, sc.limits);
		return result.has_value();
	});
	const Timing validate = measure("validateCellMap", [&] {
		auto result = Knodax::validateCellMap(sc.map);
		return result.has_value();
	});
	const Timing apply = measure("applyCellMap", [&] {
		std::vector<Knodax::PlacementBinding> bindings;
		auto result = Knodax::applyCellMap(rg, sc.map, *runtime, infos, &bindings);
		return result.ok;
	});

	std::printf("\n== %s ==\n", sc.label.c_str());
	std::printf("  map: %u x %u = %llu 格；placements %zu；links %zu；RLE runs L/F/T = %zu/%zu/%zu\n",
		sc.map.width, sc.map.height,
		static_cast<unsigned long long>(sc.map.cellCount()),
		sc.map.placements.size(), sc.map.links.size(),
		countRuns(sc.map.level), countRuns(sc.map.flags), countRuns(sc.map.terrain));
	if (sc.haveDiskBytes) {
		std::printf("  disk: %s doc %zu B%s\n",
			sc.isLegacy ? "旧式 terrain_source" : "自包含", sc.diskDocBytes,
			sc.isLegacy ? (" + sidecar " + std::to_string(sc.diskSidecarBytes) + " B")
				.c_str() : "");
	}
	std::printf("  canonical payload: %zu B (%.2f KiB)\n", text.size(),
		static_cast<double>(text.size()) / 1024.0);
	std::printf("  timings avg/min ms (reps): toLuaSource %.4f/%.4f (%d) | "
		"parseCellMap %.4f/%.4f (%d) | parseCellMapLua %.4f/%.4f (%d) | "
		"validateCellMap %.4f/%.4f (%d) | applyCellMap %.4f/%.4f (%d)\n",
		toLua.avgMs, toLua.minMs, toLua.reps,
		parseRoot.avgMs, parseRoot.minMs, parseRoot.reps,
		parseLua.avgMs, parseLua.minMs, parseLua.reps,
		validate.avgMs, validate.minMs, validate.reps,
		apply.avgMs, apply.minMs, apply.reps);
}

}  // namespace

int main(int argc, char** argv) {
	bool synthetic = true;
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		if (arg == "--synthetic-only") {
			synthetic = true;
			continue;
		}
		if (arg == "--assets-only") {
			synthetic = false;
			continue;
		}
		// `label=dir` 或裸目录（label = 目录路径）。
		std::string label = arg;
		std::string dir = arg;
		if (const size_t eq = arg.find('='); eq != std::string::npos) {
			label = arg.substr(0, eq);
			dir = arg.substr(eq + 1);
		}
		auto sc = loadAssetScenario(label, dir);
		if (sc)
			runScenario(std::move(*sc));
	}
	if (!synthetic)
		return 0;

	Scenario smooth;
	smooth.label = "合成 1500x1500 平滑（9 带）";
	smooth.map = syntheticSmooth1500();
	runScenario(std::move(smooth));

	Scenario worst;
	worst.label = "合成 1500x1500 最坏交替（2.25M run）";
	worst.map = syntheticWorstAlternating1500();
	worst.limits.maxRunsPerColumn = 2'500'000;
	worst.limits.maxSourceBytes = 64u * 1024u * 1024u;
	worst.limits.maxInstructions = 1'000'000'000;
	worst.limits.maxMemoryBytes = 4u * 1024u * 1024u * 1024u;
	{
		auto canonical = Knodax::toLuaSource(worst.map);
		if (canonical) {
			// 额外报告默认上限会先在哪一步拒绝这份最坏图（保护行为本身也是读数）。
			auto rejected = Knodax::parseCellMapLua(*canonical, "worst-default");
			std::printf("\n[最坏交替图] 默认上限解析%s%s\n",
				rejected ? "意外通过" : "拒绝: ",
				rejected ? "" : rejected.error().message.c_str());
		}
	}
	runScenario(std::move(worst));
	return 0;
}
