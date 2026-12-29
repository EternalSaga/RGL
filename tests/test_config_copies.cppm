module;
#include <doctest/doctest.h>
#include <string>
#include <string_view>

/**
 * test_config_copies —— QA 配置副本与仓库 `configs/` 同名文件的逐字节一致性判据
 * （kdxbase，纯 CPU 零设备）。
 *
 * `qa/configs/bistro_inner/{runtime.lua,shadow.lua}` 是出厂 `configs/` 同名文件的
 * 手工副本；改工厂配置漏同步副本时，QA 场景会静默跑在旧档上。两条副本都按「与工厂档
 * 逐字节相同」维护，本文件就是这条约定的机器判据（失败消息给出首个差异字节位置）。
 *
 * 期望值出处 = 文件内容本身（同一份配置的两个落点，没有第二套语义）。
 *
 * ## 🔴 变异红线声明（哪个变异让我红）
 *   M1 改 `qa/configs/bistro_inner/runtime.lua` 任意一个字节 → runtime 副本用例红；
 *   M2 改 `qa/configs/bistro_inner/shadow.lua` 任意一个字节 → shadow 副本用例红；
 *   M3 文件读不到 / 为空 / 路径锚错 → 读文件辅助的 REQUIRE 红（不是空真）。
 */
export module test_config_copies;

import kdxstd;
import file_io;

namespace Knodax {
namespace {

/** 仓库根（KDX_TEST_CONFIG_DIR = 源仓 configs/，由 tests/CMakeLists.txt 注入）。 */
std::filesystem::path repoRoot() {
#ifdef KDX_TEST_CONFIG_DIR
	return std::filesystem::path{KDX_TEST_CONFIG_DIR}.parent_path();
#else
	return std::filesystem::path{"."};
#endif
}

/** 读仓库相对路径文本（失败/空文件当场红，避免「两边都空所以相等」）。 */
std::string readRepoFile(std::string_view relPath) {
	const std::filesystem::path full = repoRoot() / relPath;
	auto text = Knodax::file_io::readText(full);
	REQUIRE_MESSAGE(text.has_value(), "读不到仓库文件 " << relPath << "（" << full << "）");
	REQUIRE_MESSAGE(!text->empty(), "仓库文件为空 " << relPath << "（副本判据失效）");
	return std::move(*text);
}

/** 断言两个仓库文件逐字节相同，失败时点名首个差异位置。 */
void expectSameFile(std::string_view leftRel, std::string_view rightRel) {
	const std::string left = readRepoFile(leftRel);
	const std::string right = readRepoFile(rightRel);
	size_t diffAt = 0;
	while (diffAt < left.size() && diffAt < right.size() && left[diffAt] == right[diffAt])
		++diffAt;
	const bool same = diffAt == left.size() && diffAt == right.size();
	CHECK_MESSAGE(same, leftRel << " 与 " << rightRel << " 逐字节不一致：首个差异在字节 " << diffAt
		<< "（长度 " << left.size() << " vs " << right.size() << "）");
}

}  // namespace

TEST_CASE("config_copies：qa/configs/bistro_inner/runtime.lua 与 configs/runtime.lua 逐字节一致") {
	expectSameFile("configs/runtime.lua", "qa/configs/bistro_inner/runtime.lua");
}

TEST_CASE("config_copies：qa/configs/bistro_inner/shadow.lua 与 configs/shadow.lua 逐字节一致") {
	expectSameFile("configs/shadow.lua", "qa/configs/bistro_inner/shadow.lua");
}

}  // namespace Knodax
