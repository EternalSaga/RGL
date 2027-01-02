module;
#include <doctest/doctest.h>
#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/**
 * test_render_feature_hooks —— 阶段 3b 渲染特性 / pass 节点体静态注册表**覆盖对账**（纯 CPU，零设备）。
 *
 * ## 这份测试钉什么（两条对账 + 阳性锚点）
 *  ① **词表 ↔ 目录 ↔ 登记分类**覆盖对账：
 *     - 真相源 = `pass_vocabulary` 内建词表 + 已注册扩展词表（`graphExtensionComputePassStates`）
 *       与 `render_graph_features::builtinFeatureCatalog()` 的 `providesPasses` / `providesPassPrefixes`；
 *     - `render_feature_body_map` 只记「哪些 provider 已 hooked / 仍 legacy / 显式豁免」：
 *       `kHookedRenderFeatureIds` ∪ `kLegacyRenderFeatureIds` 必须覆盖每个 compute / graphics state
 *       （或在 `kCatalogExemptStates` 里显式豁免），否则点名缺失 state 红；
 *     - hooked / legacy 两清单无交集、无重复；每个 id 都存在于 `builtinFeatureCatalog()` 的实现表
 *       （防陈旧清单）；每个 hooked id 至少提供一个 body-state；豁免名单里的 state 必须真在词表
 *       且真无 catalog provider（防陈旧豁免把已覆盖状态藏起来）。
 *  ② **hooks 表源码树对账**：读 `kdx/app/registry/main_subsystems.cppm`，剥注释后从
 *     `kRendererFeatureHooks[] = { ... };` 块提取 `.featureId = "..."` 字符串，断言其集合 ==
 *     `kHookedRenderFeatureIds` 集合（集合对称差空），并断言顺序不变量：`hi_z` 必须排在
 *     `di.raster` / `ao.gtao` / `gi.ssgi` 之前（三者按名领 hi_z 全 mip sampled 槽，违反在
 *     各自 register 函数内 throw）。
 *
 * ## 变异红线（哪条变异让我红；均须先还原）
 *  - 删 `main_subsystems.cppm` 表里任一条（如 `di.raster`）→ 集合对账/覆盖/顺序至少一条红；
 *  - 复制一条表项（如同再写一条 `meshlet_cull`）→ `duplicateEntries(tableIds)` 红（且集合大小红）；
 *  - 改某条 `.featureId = "bogus"` → 集合对称差红 + 未知 id 红；
 *  - 把 `hi_z` 调到 `di.raster`（或 `ao.gtao` / `gi.ssgi`）之后 → 排序断言红；
 *  - 在 `pass_vocabulary.cppm` 的 `kComputePassStates` 加一个未知 state `"bogus_state"`
 *    （并保持数组长度匹配，否则先由编译期 static_assert/数组长度红——两者都是阳性）→ 覆盖对账红；
 *  - 删 `render_feature_body_map.cppm` 的某个 hooked/legacy id 且不在豁免名单 → 覆盖对账红；
 *  - 把一个已覆盖 state 加进 `kCatalogExemptStates` → 「豁免必须真无 provider」断言红。
 *
 * 阳性锚点：提取/剥注释/排序检查/覆盖判定全部是纯 helper，另喂合成数据做正反自检，确保测试本体
 * 不是恒真；生产扫描面先自证非空（文件存在、块非空、id 列表非 0）。
 *
 * ## `KDX_TRAINING=OFF` 分支口径（为什么过滤一枚 id + 阳性锚）
 * `render_feature_body_map` 是产品侧静态数据（两构建同一份），`kHookedRenderFeatureIds` 仍列
 * `upscale.train`（钩子源码表在 OFF 下也保留该行，TEST_CASE 2 的源码扫描不按宏剥）；但 OFF 构建
 * 不注册训练图扩展，`builtinFeatureCatalog()` 里没有 `upscale.train` 目录项。于是 TEST_CASE 1
 * 在 `#if !KDX_TRAINING_ENABLED` 下只从**测试工作清单**滤除这一枚训练 id：
 *   - 阳性锚 1：OFF 的 `knownIds` 目录里确实**没有** `upscale.train`（过滤有真实前提）；
 *   - 阳性锚 2：过滤前的 hooked 清单确实**包含** `upscale.train`，且滤后恰少一项（不是把
 *     空清单/更多项静默吃掉，也不是通用口袋——只准删这一个字面 id）；
 *   - ON 构建不进入该分支，逐位同旧口径；产品数据与 TEST_CASE 2 的源码扫描期望均不改。
 * 变异红线补充：OFF 下拿掉该过滤 → `staleIds`/`providesBodyState` 红；把过滤删成"滤掉任意
 * 一项"或 OFF 目录里补出 `upscale.train` → 阳性锚红；ON 下把 `upscale.train` 从目录/清单删掉
 * → 集合对账红。
 */
export module test_render_feature_hooks;
import kdxstd;
import file_io;
import pass_vocabulary;
import render_graph;
import render_graph_features;
import render_feature_body_map;
#if KDX_TRAINING_ENABLED
import training_graph_extension;
import training_config;
import subsystem_identity;
#endif

namespace Knodax {
namespace {

namespace fs = std::filesystem;

std::string readFile(const fs::path& p) {
	return Knodax::file_io::readText(p).value_or("");
}

/** 剥注释（保留字符串字面量：`.featureId = "..."` 就在字符串里；与 test_subsystem_hooks 同款）。 */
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

/** 提取 needle（本身以开头双引号结束，如 `.featureId = "`）之后紧跟的双引号字符串。 */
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

/** 静态清单（string_view 数组）→ vector<string>（便于与目录/源码字符串集合对账）。 */
std::vector<std::string> toList(std::span<const std::string_view> values) {
	std::vector<std::string> out;
	out.reserve(values.size());
	for (std::string_view value : values)
		out.emplace_back(value);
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

/** 候选 id 里不在已知集合中的项（陈旧清单/拼错 id 的响亮失败）。 */
std::vector<std::string> unknownIds(const std::vector<std::string>& candidates,
	const std::vector<std::string>& known) {
	return setDifference(candidates, known, "未知id");
}

/** 两侧集合交集（两份清单不得重叠；返回交集元素带前缀便于定位）。 */
std::vector<std::string> commonEntries(const std::vector<std::string>& left,
	const std::vector<std::string>& right, std::string_view side) {
	std::vector<std::string> out;
	for (const std::string& value : left)
		if (std::find(right.begin(), right.end(), value) != right.end())
			out.push_back(std::string{side} + ":" + value);
	return out;
}

/** 目录 provider 的 provides 面（纯数据快照，供覆盖判定 helper 吃）。 */
struct ProviderPasses {
	std::string id;
	std::vector<std::string> passes;
	std::vector<std::string> prefixes;
};

/** provider 是否提供某 state：逐名命中，或任一声明前缀是 state 的前缀（legacy 档）。 */
bool providerProvidesState(const ProviderPasses& provider, std::string_view state) {
	for (const std::string& pass : provider.passes)
		if (pass == state)
			return true;
	for (const std::string& prefix : provider.prefixes)
		if (!prefix.empty() && state.size() >= prefix.size()
			&& state.substr(0, prefix.size()) == prefix)
			return true;
	return false;
}

/** 某 state 是否被允许清单内任一 provider 提供。 */
bool stateCovered(const ProviderPasses& providerBus, std::string_view state,
	const std::vector<std::string>& allowedIds) {
	for (const std::string& id : allowedIds)
		if (id == providerBus.id && providerProvidesState(providerBus, state))
			return true;
	return false;
}

/**
 * 未覆盖 state 列表：每个 state 必须被 `allowedIds` 内的 provider 提供，或在 `exempt` 显式豁免名单里。
 * （exempt 只免「无 catalog provider」的显式状态，不是静默漏网的口袋。）
 */
std::vector<std::string> uncoveredStates(const std::vector<std::string_view>& states,
	const std::vector<ProviderPasses>& providers, const std::vector<std::string>& allowedIds,
	const std::vector<std::string>& exempt) {
	std::vector<std::string> out;
	for (std::string_view state : states) {
		if (std::find(exempt.begin(), exempt.end(), state) != exempt.end())
			continue;
		bool covered = false;
		for (const ProviderPasses& provider : providers)
			if (stateCovered(provider, state, allowedIds)) {
				covered = true;
				break;
			}
		if (!covered)
			out.emplace_back(state);
	}
	return out;
}

/**
 * hooks 表相对顺序不变量：`hi_z` 必须排在 `di.raster` / `ao.gtao` / `gi.ssgi` 之前
 * （三者按名领 hi_z 全 mip sampled 槽，违反在各自 register 函数内 throw）。缺任一 id 也算违反。
 */
std::vector<std::string> orderingViolations(const std::vector<std::string>& ids) {
	std::vector<std::string> out;
	const auto indexOf = [&ids](std::string_view id) -> long long {
		for (size_t i = 0; i < ids.size(); ++i)
			if (ids[i] == id)
				return static_cast<long long>(i);
		return -1;
	};
	const long long hiZ = indexOf("hi_z");
	for (std::string_view dependent : {"di.raster", "ao.gtao", "gi.ssgi"}) {
		const long long dep = indexOf(dependent);
		if (hiZ < 0 || dep < 0 || hiZ >= dep)
			out.push_back(std::string{"hi_z 必须排在 "} + std::string{dependent} + " 之前");
	}
	return out;
}

}  // namespace

TEST_CASE("render_feature_hooks：词表 state ↔ 目录 provides ↔ hooked/legacy/exempt 覆盖对账") {
#if KDX_TRAINING_ENABLED
	clearGraphExtensionsForTests();
	{
		auto config = std::make_shared<TrainingConfig>();
		config->enabled = true;
		SubsystemConfigs configs;
		configs.entries.push_back(SubsystemConfigEntry{.id = "training",
			.blob = SubsystemConfigBlob{.value = config}});
		registerTrainingGraphExtensions(configs);
	}
#endif
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	REQUIRE(!catalog.implementations.empty());
	std::vector<ProviderPasses> providers;
	std::vector<std::string> knownIds;
	for (const RgImplementationDesc& impl : catalog.implementations) {
		providers.push_back(ProviderPasses{
			.id = impl.id, .passes = impl.providesPasses, .prefixes = impl.providesPassPrefixes});
		knownIds.push_back(impl.id);
	}
	// 阳性锚点：目录扫描面识别到关键 provider（目录本身塌了 = 判据不存在）。
	REQUIRE(catalog.implementation("shadow.evssm") != nullptr);
	REQUIRE(catalog.implementation("gi.ssgi") != nullptr);

	std::vector<std::string> hooked = toList(kHookedRenderFeatureIds);
	const std::vector<std::string> legacy = toList(kLegacyRenderFeatureIds);
	const std::vector<std::string> exempt = toList(kCatalogExemptStates);
	REQUIRE(!hooked.empty());
	REQUIRE(!legacy.empty());
#if !KDX_TRAINING_ENABLED
	// OFF：目录里没有训练扩展（阳性锚），但静态分类表仍含 upscale.train；只滤这一枚训练 id。
	REQUIRE(std::find(knownIds.begin(), knownIds.end(), "upscale.train") == knownIds.end());
	REQUIRE(std::find(hooked.begin(), hooked.end(), "upscale.train") != hooked.end());
	const size_t hookedBeforeFilter = hooked.size();
	hooked.erase(std::remove(hooked.begin(), hooked.end(), "upscale.train"), hooked.end());
	REQUIRE(hooked.size() + 1u == hookedBeforeFilter);
#endif

	// 清单自身卫生：无重复、无交集；每个列出的 id 都在目录里（防陈旧清单）。
	CHECK(duplicateEntries(hooked).empty());
	CHECK(duplicateEntries(legacy).empty());
	CHECK(duplicateEntries(exempt).empty());
	const std::vector<std::string> overlap = commonEntries(hooked, legacy, "两清单交集");
	CHECK_MESSAGE(overlap.empty(),
		"hooked 与 legacy 清单有交集：" << (overlap.empty() ? "" : overlap[0]));
	std::vector<std::string> allListed = hooked;
	allListed.insert(allListed.end(), legacy.begin(), legacy.end());
	const std::vector<std::string> staleIds = unknownIds(allListed, knownIds);
	CHECK_MESSAGE(staleIds.empty(),
		"render_feature_body_map 列了目录里不存在的 id：" << (staleIds.empty() ? "" : staleIds[0]));

	// 豁免名单只接受「真在词表且真无 catalog provider」的显式状态（陈旧豁免 = 把已覆盖状态藏起来）。
	std::vector<std::string_view> computeStates(kComputePassStates.begin(),
		kComputePassStates.end());
	for (std::string_view state : graphExtensionComputePassStates())
		if (std::find(computeStates.begin(), computeStates.end(), state)
			== computeStates.end())
			computeStates.push_back(state);
	const std::vector<std::string_view> graphicsStates(kGraphicsPassStates.begin(),
		kGraphicsPassStates.end());
	for (const std::string& state : exempt) {
		const bool inVocab = std::find(computeStates.begin(), computeStates.end(), state)
				!= computeStates.end()
			|| std::find(graphicsStates.begin(), graphicsStates.end(), state)
				!= graphicsStates.end();
		CHECK_MESSAGE(inVocab, "豁免 state 不在 compute/graphics 词表里：" << state);
		std::vector<std::string> allIds;
		for (const ProviderPasses& provider : providers)
			allIds.push_back(provider.id);
		const std::vector<std::string> uncovered = uncoveredStates(
			std::vector<std::string_view>{state}, providers, allIds, {});
		CHECK_MESSAGE(uncovered.size() == 1u,
			"豁免 state 其实已被目录某 provider 提供（陈旧豁免）：" << state);
	}

	// 覆盖对账：每个 compute / graphics state 必须有至少一个 hooked/legacy provider，或显式豁免。
	const std::vector<std::string> missingCompute
		= uncoveredStates(computeStates, providers, allListed, exempt);
	CHECK_MESSAGE(missingCompute.empty(),
		"compute state 无 provider 覆盖（不在 hooked/legacy 且未显式豁免）："
			<< (missingCompute.empty() ? "" : missingCompute[0]));
	const std::vector<std::string> missingGraphics
		= uncoveredStates(graphicsStates, providers, allListed, exempt);
	CHECK_MESSAGE(missingGraphics.empty(),
		"graphics state 无 provider 覆盖（不在 hooked/legacy 且未显式豁免）："
			<< (missingGraphics.empty() ? "" : missingGraphics[0]));

	// 每个 hooked id 至少提供一个 body-state（compute/graphics 词表里的状态），防止挂空钩子。
	for (const std::string& id : hooked) {
		bool providesBodyState = false;
		for (const ProviderPasses& provider : providers) {
			if (provider.id != id)
				continue;
			for (std::string_view state : computeStates)
				if (providerProvidesState(provider, state))
					providesBodyState = true;
			for (std::string_view state : graphicsStates)
				if (providerProvidesState(provider, state))
					providesBodyState = true;
		}
		CHECK_MESSAGE(providesBodyState, "hooked id 没有提供任何 body-state：" << id);
	}

	// 阳性锚点：合成 provider/词表数据喂纯 helper —— 缺覆盖 / 显式豁免 / 非允许 provider / 重复 / 未知 id 都必须报错。
	const std::vector<ProviderPasses> fakeProviders{
		ProviderPasses{.id = "fake.provider", .passes = {"alpha"}, .prefixes = {"beta_"}}};
	CHECK(uncoveredStates({"alpha", "beta_x"}, fakeProviders, {"fake.provider"}, {}).empty());
	const std::vector<std::string> fakeMissing
		= uncoveredStates({"alpha", "beta_x", "gamma"}, fakeProviders, {"fake.provider"}, {});
	REQUIRE(fakeMissing.size() == 1u);
	CHECK(fakeMissing[0] == "gamma");
	CHECK(uncoveredStates({"gamma"}, fakeProviders, {"fake.provider"}, {"gamma"}).empty());
	const std::vector<std::string> wrongProvider
		= uncoveredStates({"alpha"}, fakeProviders, {"other.provider"}, {});
	REQUIRE(wrongProvider.size() == 1u);
	CHECK(wrongProvider[0] == "alpha");
	const std::vector<std::string> fakeDups
		= duplicateEntries(std::vector<std::string>{"a", "b", "a"});
	REQUIRE(fakeDups.size() == 1u);
	CHECK(fakeDups[0] == "a");
	CHECK(duplicateEntries(std::vector<std::string>{"a", "b"}).empty());
	const std::vector<std::string> fakeUnknown
		= unknownIds({"a", "ghost"}, {"a"});
	REQUIRE(fakeUnknown.size() == 1u);
	CHECK(fakeUnknown[0] == "未知id:ghost");
	const std::vector<std::string> fakeCommon = commonEntries({"a", "b"}, {"b", "c"}, "交集");
	REQUIRE(fakeCommon.size() == 1u);
	CHECK(fakeCommon[0] == "交集:b");
	CHECK(commonEntries({"a"}, {"b"}, "交集").empty());
#if KDX_TRAINING_ENABLED
	clearGraphExtensionsForTests();
#endif

}

TEST_CASE("render_feature_hooks：main_subsystems kRendererFeatureHooks 表 featureId 集合 == hooked 清单 + 顺序不变量") {
	const fs::path root{KDX_MODULE_SRC_DIR};
	REQUIRE(fs::exists(root));
	const fs::path registryPath = root / "app/registry/main_subsystems.cppm";
	REQUIRE(fs::exists(registryPath));
	const std::string registrySrc = stripComments(readFile(registryPath));
	REQUIRE(registrySrc.size() > 500u);
	const std::string tableBlock
		= blockBetween(registrySrc, "kRendererFeatureHooks[] = {", "};");
	REQUIRE(!tableBlock.empty());
	const std::vector<std::string> tableIds = extractQuotedAfter(tableBlock, ".featureId = \"");
	const std::vector<std::string> hooked = toList(kHookedRenderFeatureIds);
	// 先查重复（非致命 CHECK），再查条数：复制一条表项时能直接点名重复项。
	CHECK(duplicateEntries(tableIds).empty());
	REQUIRE(tableIds.size() == hooked.size());

	// 集合对称差必须都为空（表 ↔ 清单不重不漏）。
	const std::vector<std::string> inTableNotHooked
		= setDifference(tableIds, hooked, "表有但清单缺");
	const std::vector<std::string> hookedNotInTable
		= setDifference(hooked, tableIds, "清单有但表缺");
	CHECK_MESSAGE(inTableNotHooked.empty(),
		"钩子表有清单未登记项：" << (inTableNotHooked.empty() ? "" : inTableNotHooked[0]));
	CHECK_MESSAGE(hookedNotInTable.empty(),
		"清单有钩子表未登记项：" << (hookedNotInTable.empty() ? "" : hookedNotInTable[0]));

	// 顺序不变量：hi_z 必须排在 di.raster / ao.gtao / gi.ssgi 之前。
	const std::vector<std::string> orderErrors = orderingViolations(tableIds);
	CHECK_MESSAGE(orderErrors.empty(),
		"hooks 表顺序不变量被破坏：" << (orderErrors.empty() ? "" : orderErrors[0]));

	// 阳性锚点：剥注释 / 块提取 / featureId 提取 / 排序检查合成数据正反自检。
	const std::string fake = stripComments(R"(
// .featureId = "ghost_line"
/* .featureId = "ghost_block" */
static const RendererFeatureHooks kRendererFeatureHooks[] = {
	{.featureId = "alpha", .registerBodies = nullptr},
	{.featureId = "beta", .registerBodies = nullptr},
};
)");
	const std::string fakeBlock
		= blockBetween(fake, "kRendererFeatureHooks[] = {", "};");
	REQUIRE(!fakeBlock.empty());
	const std::vector<std::string> fakeIds
		= extractQuotedAfter(fakeBlock, ".featureId = \"");
	REQUIRE(fakeIds.size() == 2u);
	CHECK(fakeIds[0] == "alpha");
	CHECK(fakeIds[1] == "beta");
	CHECK(blockBetween("no markers here", "kRendererFeatureHooks[] = {", "};").empty());

	CHECK(orderingViolations({"hi_z", "di.raster", "ao.gtao", "gi.ssgi"}).empty());
	CHECK_FALSE(orderingViolations({"di.raster", "hi_z", "ao.gtao", "gi.ssgi"}).empty());
	CHECK_FALSE(orderingViolations({"ao.gtao", "hi_z", "di.raster", "gi.ssgi"}).empty());
	CHECK_FALSE(orderingViolations({"di.raster", "ao.gtao", "gi.ssgi", "hi_z"}).empty());
	CHECK_FALSE(orderingViolations({"hi_z", "di.raster", "ao.gtao"}).empty());  // 缺 gi.ssgi
}

}  // namespace Knodax
