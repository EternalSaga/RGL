module;
#include <doctest/doctest.h>
#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * test_subsystem_hooks —— 子系统静态注册表（`SubsystemHooks`）**源码树对账**（纯 CPU，零设备）。
 *
 * 测试二进制链不到 kdx 可执行（不能 import main:*），因此用「源码树扫描 + 纯函数对账」
 * 双保险钉住阶段 3a 的注册点契约：
 *  ① manifest 清单 id 集合（`kdx/base/config/subsystem_manifest.cppm` 的 `kSupported[]`）
 *     必须等于 `kdx/app/subsystems/` 下各描述符的 `.id = "..."` 集合（不重不漏）；
 *  ② `kdx/app/registry/main_subsystems.cppm` 的 `kHooks[]` 静态表必须恰好调用 4 个
 *     `*SubsystemHooks()` 描述符函数（不重复、每个调用都能在子系统源码里找到
 *     `export SubsystemHooks <name>()` 定义）。
 *
 * 变异红线：
 *  - 删表项（3 个调用）→「静态表调用数==4」与「每个调用有定义」断言红；
 *  - 复制表项（5 个或将某一项重复）→ 调用数/重复调用断言红；
 *  - 改某 descriptor `.id = "bogus"` → manifest ↔ descriptor 集合对账红；
 *  - 在 manifest `kSupported[]` 加一个未知 id → 集合对账红；
 *  - 把某个 `.id = "..."` 注释掉 → 剥注释后提取不到 → 集合对账红（注释里的假 id 不生效）；
 *  - 删掉某个 `export SubsystemHooks <name>()` 定义（表仍引用）→ 定义存在断言红。
 *
 * 阳性锚点：提取/对账纯函数另喂合成源码做正反自检（见最后一个 TEST_CASE），确保测试本体
 * 不是恒真；生产扫描面先自证非空（文件存在、块非空、id 列表非 0）。
 */
export module test_subsystem_hooks;
import kdxstd;
import file_io;

namespace Knodax {
namespace {

namespace fs = std::filesystem;

std::string readFile(const fs::path& p) {
	return Knodax::file_io::readText(p).value_or("");
}

/** 剥注释（保留字符串字面量：`.id = "..."` 就在字符串里；与 test_render_mode 同款）。 */
std::string stripComments(const std::string& text) {
	std::string out;
	bool block = false;
	for (size_t i = 0; i < text.size();) {
		if (block) {
			if (text.compare(i, 2, "*/") == 0) {
				block = false;
				i += 2;
			} else {
				++i;
			}
			continue;
		}
		if (text.compare(i, 2, "//") == 0) {
			while (i < text.size() && text[i] != '\n')
				++i;
			continue;
		}
		if (text.compare(i, 2, "/*") == 0) {
			block = true;
			i += 2;
			continue;
		}
		const char c = text[i];
		if (c == '"' || c == '\'') {
			const char q = c;
			out += c;
			++i;
			while (i < text.size()) {
				out += text[i];
				if (text[i] == '\\' && i + 1 < text.size()) {
					out += text[i + 1];
					i += 2;
					continue;
				}
				if (text[i] == q) {
					++i;
					break;
				}
				++i;
			}
			continue;
		}
		out += c;
		++i;
	}
	return out;
}

/** 取 startMarker 之后到第一个 endMarker 之前的文本；找不到任一标记返回空串。 */
std::string blockBetween(std::string_view text, std::string_view startMarker,
	std::string_view endMarker) {
	const size_t start = text.find(startMarker);
	if (start == std::string_view::npos)
		return {};
	const size_t begin = start + startMarker.size();
	const size_t end = text.find(endMarker, begin);
	if (end == std::string_view::npos)
		return {};
	return std::string{text.substr(begin, end - begin)};
}

/**
 * 提取 needle 之后紧跟的双引号字符串（needle 本身以开头双引号结束，如 `.id = "`）。
 * 只匹配精确模式（`.id = "`），不把其它文本当 id。
 */
std::vector<std::string> extractQuotedAfter(std::string_view text, std::string_view needle) {
	std::vector<std::string> out;
	size_t pos = 0;
	while ((pos = text.find(needle, pos)) != std::string_view::npos) {
		const size_t begin = pos + needle.size();
		const size_t end = text.find('"', begin);
		if (end == std::string_view::npos)
			break;
		out.emplace_back(text.substr(begin, end - begin));
		pos = end + 1;
	}
	return out;
}

/** 从 `kHooks[] = { ... }` 块提取 `*SubsystemHooks()` 形式的函数调用名（按出现序）。 */
std::vector<std::string> extractHookCallNames(std::string_view block) {
	std::vector<std::string> out;
	auto isIdentStart = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
	auto isIdent = [&](char c) { return isIdentStart(c) || (c >= '0' && c <= '9'); };
	for (size_t i = 0; i < block.size();) {
		if (!isIdentStart(block[i])) {
			++i;
			continue;
		}
		const size_t begin = i;
		while (i < block.size() && isIdent(block[i]))
			++i;
		const std::string_view ident = block.substr(begin, i - begin);
		constexpr std::string_view kSuffix = "SubsystemHooks";
		if (ident.ends_with(kSuffix) && block.substr(i, 2) == "()")
			out.emplace_back(ident);
	}
	return out;
}

/** 重复条目列表（返回每个重复值一次，保首次重复序）。 */
std::vector<std::string> duplicateEntries(const std::vector<std::string>& values) {
	std::vector<std::string> dups;
	for (size_t i = 0; i < values.size(); ++i)
		for (size_t j = 0; j < i; ++j)
			if (values[i] == values[j]
				&& std::find(dups.begin(), dups.end(), values[i]) == dups.end())
				dups.push_back(values[i]);
	return dups;
}

/** 两侧集合对称差（返回不在对方的元素，带前缀便于定位）。 */
std::vector<std::string> setDifference(const std::vector<std::string>& left,
	const std::vector<std::string>& right, std::string_view side) {
	std::vector<std::string> out;
	for (const std::string& value : left)
		if (std::find(right.begin(), right.end(), value) == right.end())
			out.push_back(std::string{side} + ":" + value);
	return out;
}

/** 任一表调用在全部子系统源码里没有 `export SubsystemHooks <name>()` 定义 → 报错列表。 */
std::vector<std::string> missingDefinitionErrors(const std::vector<std::string>& tableCalls,
	std::string_view allSubsystemsSource) {
	std::vector<std::string> out;
	for (const std::string& call : tableCalls) {
		const std::string needle = "export SubsystemHooks " + call + "()";
		if (allSubsystemsSource.find(needle) == std::string_view::npos)
			out.push_back(call);
	}
	return out;
}

}  // namespace

TEST_CASE("subsystem_hooks：manifest id 集合 == 子系统描述符 id 集合（不重不漏）") {
	const fs::path root{KDX_MODULE_SRC_DIR};
	REQUIRE(fs::exists(root));
	const fs::path manifestPath = root / "base/config/subsystem_manifest.cppm";
	REQUIRE(fs::exists(manifestPath));
	const std::string manifestSrc = stripComments(readFile(manifestPath));
	REQUIRE(manifestSrc.size() > 500u);
	const std::string manifestBlock = blockBetween(manifestSrc, "kSupported[] = {", "};");
	REQUIRE(!manifestBlock.empty());
	const std::vector<std::string> manifestIds = extractQuotedAfter(manifestBlock, ".name = \"");
	// 阳性锚点：扫描面非空且识别到生产清单的 four ids。
	REQUIRE(manifestIds.size() == 4u);
	CHECK(std::find(manifestIds.begin(), manifestIds.end(), "cellmap") != manifestIds.end());
	CHECK(std::find(manifestIds.begin(), manifestIds.end(), "audio") != manifestIds.end());
	CHECK(std::find(manifestIds.begin(), manifestIds.end(), "shader_playground") != manifestIds.end());
	CHECK(std::find(manifestIds.begin(), manifestIds.end(), "training") != manifestIds.end());

	const fs::path subsystemsRoot = root / "app/subsystems";
	REQUIRE(fs::is_directory(subsystemsRoot));
	std::vector<std::string> descriptorIds;
	size_t scannedFiles = 0;
	for (const fs::directory_entry& entry :
		fs::recursive_directory_iterator(subsystemsRoot)) {
		if (!entry.is_regular_file() || entry.path().extension() != ".cppm")
			continue;
		++scannedFiles;
		const std::string src = stripComments(readFile(entry.path()));
		REQUIRE(!src.empty());
		if (src.find("export SubsystemHooks ") == std::string::npos)
			continue;
		const std::vector<std::string> ids = extractQuotedAfter(src, ".id = \"");
		descriptorIds.insert(descriptorIds.end(), ids.begin(), ids.end());
	}
	REQUIRE(scannedFiles > 0u);
	CHECK(descriptorIds.size() == manifestIds.size());

	// 描述符 id 不重复（重复 = 两条描述符抢同一 manifest id）。
	const std::vector<std::string> dupIds = duplicateEntries(descriptorIds);
	CHECK_MESSAGE(dupIds.empty(), "子系统描述符存在重复 id：" << (dupIds.empty() ? "" : dupIds[0]));

	// manifest ↔ descriptor 集合对称差必须都为空。
	const std::vector<std::string> missingHooks = setDifference(manifestIds, descriptorIds, "manifest有但描述符缺");
	const std::vector<std::string> unknownHooks = setDifference(descriptorIds, manifestIds, "描述符有但manifest缺");
	CHECK_MESSAGE(missingHooks.empty(),
		"manifest id 缺 hooks 描述符：" << (missingHooks.empty() ? "" : missingHooks[0]));
	CHECK_MESSAGE(unknownHooks.empty(),
		"hooks 描述符 id 不在 manifest：" << (unknownHooks.empty() ? "" : unknownHooks[0]));
}

TEST_CASE("subsystem_hooks：main:subsystems 静态表恰好 4 个不重复描述符调用且各有定义") {
	const fs::path root{KDX_MODULE_SRC_DIR};
	const fs::path registryPath = root / "app/registry/main_subsystems.cppm";
	REQUIRE(fs::exists(registryPath));
	const std::string registrySrc = stripComments(readFile(registryPath));
	REQUIRE(registrySrc.size() > 500u);
	const std::string tableBlock = blockBetween(registrySrc, "kHooks[] = {", "};");
	REQUIRE(!tableBlock.empty());
	const std::vector<std::string> tableCalls = extractHookCallNames(tableBlock);
	// 阶段 3a：表 = cellmap / playground / training / audio 四条。
	REQUIRE(tableCalls.size() == 4u);
	CHECK(duplicateEntries(tableCalls).empty());
	// 表项必须是四个可辨认的描述符调用（不许写成裸函数或空值）。
	CHECK(std::find(tableCalls.begin(), tableCalls.end(), "cellMapSubsystemHooks") != tableCalls.end());
	CHECK(std::find(tableCalls.begin(), tableCalls.end(), "playgroundSubsystemHooks") != tableCalls.end());
	CHECK(std::find(tableCalls.begin(), tableCalls.end(), "trainingSubsystemHooks") != tableCalls.end());
	CHECK(std::find(tableCalls.begin(), tableCalls.end(), "audioSubsystemHooks") != tableCalls.end());

	const fs::path subsystemsRoot = root / "app/subsystems";
	REQUIRE(fs::is_directory(subsystemsRoot));
	std::string allSubsystemsSrc;
	for (const fs::directory_entry& entry :
		fs::recursive_directory_iterator(subsystemsRoot)) {
		if (!entry.is_regular_file() || entry.path().extension() != ".cppm")
			continue;
		allSubsystemsSrc += stripComments(readFile(entry.path()));
		allSubsystemsSrc += '\n';
	}
	REQUIRE(allSubsystemsSrc.size() > 1000u);
	const std::vector<std::string> missingDefs = missingDefinitionErrors(tableCalls, allSubsystemsSrc);
	CHECK_MESSAGE(missingDefs.empty(),
		"静态表调用的描述符函数找不到导出定义：" << (missingDefs.empty() ? "" : missingDefs[0]));
}

TEST_CASE("subsystem_hooks：提取与对账纯函数阳性锚点（合成源码正反自检）") {
	// 1) 剥注释：注释里的假 `.id` / `.name` 不得被提取。
	const std::string fake = stripComments(R"(
// .id = "ghost_line"
/* .id = "ghost_block" */
export SubsystemHooks realHooks() {
	return SubsystemHooks{ .id = "real", };
}
)");
	REQUIRE(!fake.empty());
	const std::vector<std::string> ids = extractQuotedAfter(fake, ".id = \"");
	REQUIRE(ids.size() == 1u);
	CHECK(ids[0] == "real");
	CHECK(duplicateEntries(ids).empty());
	CHECK(setDifference({"real"}, ids, "x").empty());
	CHECK_FALSE(setDifference({"real", "other"}, ids, "x").empty());

	// 2) 块提取：缺 start/end 标记必须回空（不是把整份源码当块）。
	const std::string block = blockBetween("before kSupported[] = { .name = \"a\", }; after",
		"kSupported[] = {", "};");
	REQUIRE(!block.empty());
	const std::vector<std::string> names = extractQuotedAfter(block, ".name = \"");
	REQUIRE(names.size() == 1u);
	CHECK(names[0] == "a");
	CHECK(blockBetween("no markers here", "kSupported[] = {", "};").empty());

	// 3) 表调用提取：只认 *SubsystemHooks()，不认普通标识符/非调用。
	const std::vector<std::string> calls = extractHookCallNames(
		"alphaSubsystemHooks(), bogusFn(), betaSubsystemHooks()");
	REQUIRE(calls.size() == 2u);
	CHECK(calls[0] == "alphaSubsystemHooks");
	CHECK(calls[1] == "betaSubsystemHooks");
	CHECK_FALSE(duplicateEntries(std::vector<std::string>{"a", "b", "a"}).empty());

	// 4) 定义对账反向：合成源码缺定义必须报缺。
	const std::vector<std::string> missing =
		missingDefinitionErrors({"alphaSubsystemHooks", "betaSubsystemHooks"},
			"export SubsystemHooks alphaSubsystemHooks() {}");
	REQUIRE(missing.size() == 1u);
	CHECK(missing[0] == "betaSubsystemHooks");
}

}  // namespace Knodax
