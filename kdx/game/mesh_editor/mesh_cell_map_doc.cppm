module;
#include <filesystem>  // 同目录 tmp + rename 原子落盘（GMF 例外清单成员）
#include <fmt/format.h>
/**
 * mesh_cell_map_doc —— 网格编辑器 doc 的磁盘出口与内容摘要（kdxgame，纯 CPU、零设备）。
 *
 * ## 这条缝的判据（职责，不是"哪个文件有空位"）
 * `mesh_cell_map_io` 只管值 ↔ Lua 文本；本模块只管**把规范化文本原子地写到源树配置目录的
 * 项目文件**，并给它一个非加密 64 位内容摘要（FNV-1a 64，口径 = 仓库已有 FNV 做法）。
 * 保存目标 = 调用方给的配置目录文件（引擎侧传 `configDir()/data/cell_map.lua`；不写
 * `build/kdx/` 下会被 `just build` 覆盖的副本，测试只用显式临时目录）。
 *
 * ## 失效形态
 * - 直接截断重写：中途失败/进程被杀留下半份 doc → 下次读成另一张地图。这里先写同目录
 *   `.tmp`，flush/close 检查通过后再 `rename` 原子替换；任一步失败删掉 tmp 且返回可读原因。
 * - 写出非法地图（NaN/Inf/坏派生列）→ `toLuaSource` 先拒绝，已有文件原样不动。
 * - 脏判断直接信磁盘旧字节：非规范格式（多空格/旧 writer）会造成假脏。摘要只对
 *   **规范化文本**算，加载后由解析结果重新规范化取摘要（`CellMapSession::create`）。
 *
 * ## 明确不做
 * 不做 fsync（原子性由同目录 tmp+rename 保证，与 asset_cache 同口径）；不做后台写盘/取消/
 * 并发（D5 暂不做 ticket；单文档同步保存）。哈希不是加密/防篡改，只用于同进程/跨会话脏判断。
 *
 * 判据 = tests/test_mesh_cell_map_doc.cppm（FNV 公开向量 / 原子写 / 失败可归因 / 重读往返）。
 */
export module mesh_cell_map_doc;

import kdxstd;
import vkerror;
import mesh_cell_map;
import mesh_cell_map_io;

namespace Knodax {

/**
 * 规范化 doc 文本的内容摘要：FNV-1a 64 逐字节（不依赖宿主端序，不是 `std::hash`）。
 * @param canonicalBytes 规范化 Lua 文本（通常来自 toLuaSource）
 * @return 64 位内容哈希（空串 = FNV 偏移基准）
 */
export uint64_t cellMapContentHash(std::string_view canonicalBytes) {
	constexpr uint64_t kOffsetBasis = 14695981039346656037ull;
	constexpr uint64_t kPrime = 1099511628211ull;
	uint64_t hash = kOffsetBasis;
	for (const char c : canonicalBytes) {
		hash ^= static_cast<uint8_t>(c);
		hash *= kPrime;
	}
	return hash;
}

/** 一次成功保存的结果（hash = 写出的规范化字节摘要，供会话更新 savedHash）。 */
export struct CellMapFileWrite {
	uint64_t contentHash = 0;  ///< 写出的规范化文本摘要
};

/**
 * 把一个 CellMap 规范化后原子写到 `path`（同目录 `.tmp` → rename）。
 * 先 `toLuaSource` 校验/规范化，再写临时文件；写失败/改名失败都删 tmp 并点名路径与原因。
 * @param map  要保存的地图（非法/非有限值 = 拒绝，已有目标文件不动）
 * @param path 目标文件路径（通常是配置目录的 data/cell_map.lua）
 * @return 成功 = 写出字节的内容摘要；失败 = Error（message 带路径）
 */
export std::expected<CellMapFileWrite, Error> writeCellMapFile(const CellMap& map,
	std::string_view path) {
	auto source = toLuaSource(map);
	if (!source)
		return std::unexpected(std::move(source).error());
	const std::string target{path};
	const std::string tmp = target + ".tmp";
	{
		std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
		if (!out.is_open())
			return std::unexpected(Error{ErrorCode::Unknown,
				fmt::format("保存 {} 失败：打不开临时文件 {}", target, tmp)});
		out.write(source->data(), static_cast<std::streamsize>(source->size()));
		out.flush();
		if (!out.good()) {
			out.close();
			std::error_code ignored;
			std::filesystem::remove(tmp, ignored);
			return std::unexpected(Error{ErrorCode::Unknown,
				fmt::format("保存 {} 失败：写临时文件 {} 出错", target, tmp)});
		}
		out.close();
	}
	std::error_code ec;
	std::filesystem::rename(tmp, target, ec);
	if (ec) {
		std::error_code ignored;
		std::filesystem::remove(tmp, ignored);
		return std::unexpected(Error{ErrorCode::Unknown,
			fmt::format("保存 {} 失败：原子替换失败（{}）", target, ec.message())});
	}
	return CellMapFileWrite{.contentHash = cellMapContentHash(*source)};
}

}  // namespace Knodax
