module;
#include <doctest/doctest.h>
#include <initializer_list>
#include <string>
#include <string_view>
/**
 * test_subsystem_manifest —— `subsystems.lua` 子集校验与受支持子系统清单的判据（kdxbase，纯 CPU）。
 *
 * ## 期望值出处（独立于被测实现）
 *
 * 合法/非法档全是手写 Lua 文本，经 `parseLuaConfig` 执行后喂 `parseSubsystemManifest`；
 * 期望值（条目顺序、name/config 字段、错误码与消息关键词）独立写在用例里。依赖与
 * `requiresConfig` 的行为用本文件自造的 catalog 测，避免为了测试改动生产清单；生产清单
 * 只由“受支持子系统不重不漏”那条阳性断言钉住。
 *
 * ## 变异红线（改哪一行 → 哪条用例红）
 *
 * M1 删 `lintArrayRoot`（或只看值不看键）→「根不是数组形态」用例红；
 * M2 删 `lintEntryKeys`（未知键静默忽略）→「未知键拒绝」用例红；
 * M3 删重复 name 检查 →「重复子系统拒绝」用例红；
 * M4 删 name 必填/非空检查 →「缺 name / 空 name」用例红；
 * M5 删 catalog 命中检查 →「未知子系统拒绝」用例红；
 * M6 删 `requiresConfig` 必填检查 →「requiresConfig 缺 config」用例红；
 * M7 把 `unsafeConfigPathReason` 的任一半（空/绝对/反斜杠/`..`）删掉 → 对应非法路径用例红；
 * M8 删 `checkDependencies` →「依赖缺失」用例红；
 * M9 把 `supportedSubsystems()` 里的 audio / cellmap / shader_playground 删掉、改字段
 *    （requiresConfig=false 的 cellmap 被改成 true / audio 或 shader_playground 改成 false）
 *    或改成重复项 →「清单不重不漏」用例红；
 * M10 把 `SubsystemSelection::find` 改成恒 nullptr / `contains` 改成恒 true → 合法档查询断言红；
 * M11 删 config 类型检查或空串检查 →「config 类型错/空串」用例红；
 * M12 生产清单不再认识 cellmap 或 shader_playground（条目被删）或把 cellmap 误标
 *   requiresConfig=true、把 shader_playground 误标 requiresConfig=false →
 *   「生产清单接受 cellmap / shader_playground」与「requiresConfig 缺 config」用例红；
 *   把 audio 的 requiresConfig 改成 false →「requiresConfig 缺 config」用例红。
 * M13 删 `validateSubsystemHookIds` 的任一条判据（重复 id / manifest 缺 hooks 描述符 /
 *   hooks 未知 id）→「hooks 对账：重复 / 缺失 / 未知」对应用例红；把返回值改成恒 nullopt →
 *   全部反例红；把 `supportedSubsystems()` 与生产 hooks id 全集的对账弄反（漏任一生产 id 或
 *   多出未知 id）→「hooks 对账：生产全集通过（阳性锚点）」用例红。
 */
export module test_subsystem_manifest;

import kdxstd;
import subsystem_manifest;
import lua_config;
import vkerror;

namespace Knodax {
namespace {

/** 测试自造 catalog：a 必带 config；b 无配置要求；c 依赖 b。 */
constexpr std::string_view kDepsC[] = {"b"};
constexpr SubsystemDesc kTestCatalog[] = {
	{.name = "a", .requiresConfig = true},
	{.name = "b"},
	{.name = "c", .dependencies = kDepsC},
};

std::span<const SubsystemDesc> testCatalog() {
	return kTestCatalog;
}

/** 执行一段 Lua 文本再跑清单解析（语法错也折叠成 ConfigLoadFailed）。 */
std::expected<SubsystemSelection, Error> parseSource(std::string_view source,
	std::span<const SubsystemDesc> catalog) {
	auto loaded = parseLuaConfig(source, "test_subsystem_manifest");
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed, loaded.error()});
	return parseSubsystemManifest(*loaded, catalog);
}

/** 断言失败且是 ConfigLoadFailed，消息含全部片段（逐条点名可归因）。 */
void expectConfigError(const std::expected<SubsystemSelection, Error>& result,
	std::initializer_list<std::string_view> fragments) {
	REQUIRE_FALSE(result.has_value());
	CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
	for (const std::string_view fragment : fragments)
		CHECK_MESSAGE(result.error().message.find(fragment) != std::string::npos,
			"错误消息缺 '" << fragment << "'：" << result.error().message);
}

}  // namespace

TEST_CASE("subsystem_manifest：合法单条（生产清单 audio）") {
	auto result = parseSource(R"(
return {
    { name = "audio", config = "audio.lua" },
}
)",
		supportedSubsystems());
	REQUIRE(result.has_value());
	REQUIRE(result->entries.size() == 1u);
	CHECK(result->entries[0].name == "audio");
	REQUIRE(result->entries[0].config.has_value());
	CHECK(*result->entries[0].config == "audio.lua");
	CHECK(result->contains("audio"));
	const SubsystemEntry* found = result->find("audio");
	REQUIRE(found != nullptr);
	CHECK(found->name == "audio");
	CHECK_FALSE(result->contains("cellmap"));
	CHECK(result->find("cellmap") == nullptr);
}

TEST_CASE("subsystem_manifest：合法单条（生产清单 cellmap 无 config）") {
	auto result = parseSource(R"(
return {
    { name = "cellmap" },
}
)",
		supportedSubsystems());
	REQUIRE(result.has_value());
	REQUIRE(result->entries.size() == 1u);
	CHECK(result->entries[0].name == "cellmap");
	CHECK_FALSE(result->entries[0].config.has_value());
	CHECK(result->contains("cellmap"));
	const SubsystemEntry* found = result->find("cellmap");
	REQUIRE(found != nullptr);
	CHECK(found->name == "cellmap");
	CHECK_FALSE(result->contains("audio"));
	CHECK(result->find("audio") == nullptr);
}

TEST_CASE("subsystem_manifest：合法单条（生产清单 shader_playground 必带 config）") {
	auto result = parseSource(R"(
return {
    { name = "shader_playground", config = "playground.lua" },
}
)",
		supportedSubsystems());
	REQUIRE(result.has_value());
	REQUIRE(result->entries.size() == 1u);
	CHECK(result->entries[0].name == "shader_playground");
	REQUIRE(result->entries[0].config.has_value());
	CHECK(*result->entries[0].config == "playground.lua");
	CHECK(result->contains("shader_playground"));
	CHECK(result->find("shader_playground") != nullptr);
	CHECK_FALSE(result->contains("audio"));
	CHECK(result->find("audio") == nullptr);
}

TEST_CASE("subsystem_manifest：合法单条（生产清单 training 必带 config）") {
	auto result = parseSource(R"(
return {
    { name = "training", config = "training.lua" },
}
)",
		supportedSubsystems());
#if KDX_TRAINING_ENABLED
	// ON：生产清单登记 training ⟹ 合法档解析通过。
	REQUIRE(result.has_value());
	REQUIRE(result->entries.size() == 1u);
	CHECK(result->entries[0].name == "training");
	REQUIRE(result->entries[0].config.has_value());
	CHECK(*result->entries[0].config == "training.lua");
	CHECK(result->contains("training"));
	CHECK(result->find("training") != nullptr);
#else
	// OFF：不登记 training ⟹ 声明 training 必须在解析期响亮失败（未知子系统）。
	expectConfigError(result, {"training", "unknown subsystem"});
#endif
}

TEST_CASE("subsystem_manifest：合法多条保序 + config 可选 + 嵌套相对路径") {
	auto result = parseSource(R"(
return {
    { name = "a", config = "sub/audio.lua" },
    { name = "b" },
    { name = "c" },
}
)",
		testCatalog());
	REQUIRE(result.has_value());
	REQUIRE(result->entries.size() == 3u);
	CHECK(result->entries[0].name == "a");
	REQUIRE(result->entries[0].config.has_value());
	CHECK(*result->entries[0].config == "sub/audio.lua");
	CHECK(result->entries[1].name == "b");
	CHECK_FALSE(result->entries[1].config.has_value());
	CHECK(result->entries[2].name == "c");
	CHECK_FALSE(result->entries[2].config.has_value());
	CHECK(result->contains("a"));
	CHECK(result->contains("b"));
	CHECK(result->contains("c"));
}

TEST_CASE("subsystem_manifest：依赖声明顺序无关（c 在前、b 在后也通过）") {
	auto result = parseSource(R"(
return {
    { name = "c" },
    { name = "b" },
}
)",
		testCatalog());
	REQUIRE(result.has_value());
	REQUIRE(result->entries.size() == 2u);
	CHECK(result->entries[0].name == "c");
	CHECK(result->entries[1].name == "b");
}

TEST_CASE("subsystem_manifest：空表 = 合法空选择（零挂载）") {
	auto result = parseSource("return {}", supportedSubsystems());
	REQUIRE(result.has_value());
	CHECK(result->entries.empty());
	CHECK_FALSE(result->contains("audio"));
	CHECK(result->find("audio") == nullptr);
}

TEST_CASE("subsystem_manifest：未知子系统拒绝（点名名字）") {
	auto result = parseSource(R"(
return { { name = "nope" } }
)",
		testCatalog());
	expectConfigError(result, {"nope", "unknown subsystem"});
}

TEST_CASE("subsystem_manifest：重复子系统拒绝（点名名字）") {
	auto result = parseSource(R"(
return {
    { name = "a", config = "one.lua" },
    { name = "a", config = "two.lua" },
}
)",
		testCatalog());
	expectConfigError(result, {"a", "duplicate subsystem"});
}

TEST_CASE("subsystem_manifest：根不是数组形态拒绝（字符串键 / 索引不连续）") {
	auto mapRoot = parseSource(R"(
return {
    audio = { name = "audio", config = "audio.lua" },
}
)",
		supportedSubsystems());
	expectConfigError(mapRoot, {"array", "string"});

	auto sparse = parseSource(R"(
return { [0] = { name = "b" }, [2] = { name = "c" } }
)",
		testCatalog());
	expectConfigError(sparse, {"array", "index"});
}

TEST_CASE("subsystem_manifest：元素必须是一张表") {
	auto result = parseSource("return { 42 }", testCatalog());
	expectConfigError(result, {"entry 0", "must be a table", "number"});
}

TEST_CASE("subsystem_manifest：条目未知键与非字符串键拒绝") {
	auto unknown = parseSource(R"(
return { { name = "b", bogus = true } }
)",
		testCatalog());
	expectConfigError(unknown, {"entry 0", "unknown key", "bogus"});

	auto nonString = parseSource("return { { [1] = 3 } }", testCatalog());
	expectConfigError(nonString, {"entry 0", "keys must be strings"});
}

TEST_CASE("subsystem_manifest：缺 name / 空 name / name 类型错") {
	auto missing = parseSource("return { { config = \"x.lua\" } }", testCatalog());
	expectConfigError(missing, {"entry 0", "name", "required"});

	auto empty = parseSource(R"(
return { { name = "" } }
)",
		testCatalog());
	expectConfigError(empty, {"entry 0", "name", "non-empty"});

	auto wrongType = parseSource("return { { name = 7 } }", testCatalog());
	expectConfigError(wrongType, {"entry 0", "name", "must be a string", "number"});
}

TEST_CASE("subsystem_manifest：requiresConfig 缺 config 拒绝（点名子系统）") {
	auto testMissing = parseSource(R"(
return { { name = "a" } }
)",
		testCatalog());
	expectConfigError(testMissing, {"entry 0", "a", "requires key 'config'"});

	auto prodMissing = parseSource(R"(
return { { name = "audio" } }
)",
		supportedSubsystems());
	expectConfigError(prodMissing, {"audio", "config"});

	auto playgroundMissing = parseSource(R"(
return { { name = "shader_playground" } }
)",
		supportedSubsystems());
	expectConfigError(playgroundMissing, {"shader_playground", "requires key 'config'"});

	auto trainingMissing = parseSource(R"(
return { { name = "training" } }
)",
		supportedSubsystems());
#if KDX_TRAINING_ENABLED
	expectConfigError(trainingMissing, {"training", "requires key 'config'"});
#else
	expectConfigError(trainingMissing, {"training", "unknown subsystem"});
#endif
}

TEST_CASE("subsystem_manifest：config 类型错与空串拒绝") {
	auto wrongType = parseSource(R"(
return { { name = "a", config = 12 } }
)",
		testCatalog());
	expectConfigError(wrongType, {"entry 0", "config", "must be a string", "number"});

	auto empty = parseSource(R"(
return { { name = "a", config = "" } }
)",
		testCatalog());
	expectConfigError(empty, {"entry 0", "config", "non-empty"});
}

TEST_CASE("subsystem_manifest：非法配置相对路径逐类拒绝（绝对 / .. / 反斜杠）") {
	auto absolute = parseSource(R"(
return { { name = "a", config = "/etc/audio.lua" } }
)",
		testCatalog());
	expectConfigError(absolute, {"config", "safe relative path", "absolute"});

	auto dotdot = parseSource(R"(
return { { name = "a", config = "../audio.lua" } }
)",
		testCatalog());
	expectConfigError(dotdot, {"config", "safe relative path", ".."});

	auto nestedDotdot = parseSource(R"(
return { { name = "a", config = "sub/../audio.lua" } }
)",
		testCatalog());
	expectConfigError(nestedDotdot, {"config", "safe relative path", ".."});

	auto backslash = parseSource(R"(
return { { name = "a", config = "sub\\audio.lua" } }
)",
		testCatalog());
	expectConfigError(backslash, {"config", "safe relative path", "backslash"});
}

TEST_CASE("subsystem_manifest：依赖缺失拒绝（点名缺少的子系统）") {
	auto missing = parseSource(R"(
return {
    { name = "a", config = "a.lua" },
    { name = "c" },
}
)",
		testCatalog());
	expectConfigError(missing, {"entry 1", "c", "missing dependency", "b"});
}

TEST_CASE("subsystem_manifest：受支持子系统清单不重不漏（阳性锚点）") {
	const auto catalog = supportedSubsystems();
	// 期望值 = 当前真正实现并接线的子系统集合；新加子系统必须同时改清单与这里。
#if KDX_TRAINING_ENABLED
	REQUIRE(catalog.size() == 4u);
#else
	// 阶段 4b：KDX_TRAINING=OFF 不登记 training（声明即未知子系统）。
	REQUIRE(catalog.size() == 3u);
#endif
	const SubsystemDesc* audio = nullptr;
	const SubsystemDesc* cellmap = nullptr;
	const SubsystemDesc* playground = nullptr;
	const SubsystemDesc* training = nullptr;
	for (const SubsystemDesc& desc : catalog) {
		if (desc.name == "audio")
			audio = &desc;
		else if (desc.name == "cellmap")
			cellmap = &desc;
		else if (desc.name == "shader_playground")
			playground = &desc;
		else if (desc.name == "training")
			training = &desc;
	}
	REQUIRE(audio != nullptr);
	CHECK(audio->requiresConfig == true);
	CHECK(audio->dependencies.empty());
	REQUIRE(cellmap != nullptr);
	CHECK(cellmap->requiresConfig == false);
	CHECK(cellmap->dependencies.empty());
	REQUIRE(playground != nullptr);
	CHECK(playground->requiresConfig == true);
	CHECK(playground->dependencies.empty());
#if KDX_TRAINING_ENABLED
	// 阶段 3B-2a dev-only 训练子系统：requiresConfig=true（training.lua 独立配置档），无依赖。
	REQUIRE(training != nullptr);
	CHECK(training->requiresConfig == true);
	CHECK(training->dependencies.empty());
#else
	CHECK(training == nullptr);
#endif
	// 不重/不漏：名字非空且互不相同；每个依赖都能在清单里找到。
	for (size_t i = 0; i < catalog.size(); ++i) {
		CHECK_FALSE(catalog[i].name.empty());
		for (size_t j = 0; j < i; ++j)
			CHECK(catalog[i].name != catalog[j].name);
		for (const std::string_view dependency : catalog[i].dependencies) {
			bool found = false;
			for (const SubsystemDesc& candidate : catalog)
				if (candidate.name == dependency)
					found = true;
			CHECK_MESSAGE(found, "清单条目 '" << catalog[i].name << "' 的依赖 '"
				<< dependency << "' 不在受支持清单里");
		}
	}
}

TEST_CASE("subsystem_manifest：hooks 对账（合法全集 / 空集通过；阳性锚点）") {
	// 自造 catalog 的完整 id 集（顺序任意）= 通过。
	constexpr std::string_view kFullIds[] = {"c", "a", "b"};
	CHECK_FALSE(validateSubsystemHookIds(testCatalog(), kFullIds).has_value());
	// 两侧都空 = 通过（不把空表误报成缺失/未知）。
	CHECK_FALSE(validateSubsystemHookIds(std::span<const SubsystemDesc>{},
		std::span<const std::string_view>{}).has_value());
	// 生产清单与当前子系统全集 = 通过（字段集漂移时这条先红）。
#if KDX_TRAINING_ENABLED
	constexpr std::string_view kProdIds[] = {"cellmap", "shader_playground", "training", "audio"};
#else
	constexpr std::string_view kProdIds[] = {"cellmap", "shader_playground", "audio"};
#endif
	CHECK_FALSE(validateSubsystemHookIds(supportedSubsystems(), kProdIds).has_value());
}

TEST_CASE("subsystem_manifest：hooks 对账拒绝重复 id（点名重复 id）") {
	constexpr std::string_view kDupIds[] = {"a", "b", "c", "b"};
	const auto result = validateSubsystemHookIds(testCatalog(), kDupIds);
	REQUIRE(result.has_value());
	CHECK(result->code == ErrorCode::ConfigLoadFailed);
	CHECK(result->message.find("duplicate hook id") != std::string::npos);
	CHECK(result->message.find("'b'") != std::string::npos);
}

TEST_CASE("subsystem_manifest：hooks 对账拒绝 manifest 有而 hooks 无（点名缺失子系统）") {
	constexpr std::string_view kMissingIds[] = {"a", "b"};
	const auto result = validateSubsystemHookIds(testCatalog(), kMissingIds);
	REQUIRE(result.has_value());
	CHECK(result->code == ErrorCode::ConfigLoadFailed);
	CHECK(result->message.find("has no hooks descriptor") != std::string::npos);
	CHECK(result->message.find("'c'") != std::string::npos);
}

TEST_CASE("subsystem_manifest：hooks 对账拒绝 hooks 有而 manifest 无（点名未知 id）") {
	constexpr std::string_view kUnknownIds[] = {"a", "b", "c", "ghost"};
	const auto result = validateSubsystemHookIds(testCatalog(), kUnknownIds);
	REQUIRE(result.has_value());
	CHECK(result->code == ErrorCode::ConfigLoadFailed);
	CHECK(result->message.find("unknown hook id") != std::string::npos);
	CHECK(result->message.find("'ghost'") != std::string::npos);
}

}  // namespace Knodax
