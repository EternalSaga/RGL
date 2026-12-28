module;
#include <chrono>     // steady_clock（tempDir 唯一后缀熵；GMF 例外清单成员）
#include <filesystem>

module shader_hot_reload:impl;

import shader_hot_reload;
import kdxstd;
import kdxlogger;
import shader;  // loadShaderSpv + spvInterfaceSignature（守卫签名）
import shader_manifest;
import shader_registry;
import vk_renderer;
import vk_indirect_commands;
import hot_reload;

namespace Knodax {

namespace {

/** 单条目三阶段角色下标 → 清单阶段枚举（0=mesh，1=frag，2=可选 task）。 */
constexpr std::array<ShaderStage, 3> kRoleStages{
	ShaderStage::Mesh, ShaderStage::Frag, ShaderStage::Task};

/** SPV 字节 FNV-1a（词粒度）：字节无变 = 免重建的快速判据。 */
uint64_t spvHash(std::span<const uint32_t> words) {
	uint64_t h = 0xcbf29ce484222325ull;
	for (const uint32_t w : words) {
		h ^= w & 0xFFu; h *= 0x100000001b3ull;
		h ^= (w >> 8) & 0xFFu; h *= 0x100000001b3ull;
		h ^= (w >> 16) & 0xFFu; h *= 0x100000001b3ull;
		h ^= (w >> 24) & 0xFFu; h *= 0x100000001b3ull;
	}
	return h;
}

/** 读取 slangc 日志尾部用于失败原因点名（截断 + 换行压空格）。 */
std::string readLogSnippet(const std::filesystem::path& logPath) {
	std::ifstream in(logPath, std::ios::binary);
	if (!in)
		return "(slangc 输出不可读)";
	std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	for (char& c : text)
		if (c == '\n' || c == '\r')
			c = ' ';
	constexpr size_t kMax = 400;
	if (text.size() > kMax)
		text = text.substr(text.size() - kMax);
	return text;
}

/** 清单阶段分布摘要（启动日志用；按 mesh/frag/comp/task/trace/unknown 顺序）。 */
std::string stageCountsSummary(const std::vector<ShaderRecipe>& recipes) {
	std::array<size_t, 6> counts{};
	for (const ShaderRecipe& recipe : recipes)
		++counts[static_cast<size_t>(recipe.stage)];
	std::string out;
	for (size_t i = 0; i < counts.size(); ++i) {
		if (counts[i] == 0)
			continue;
		if (!out.empty())
			out += ", ";
		out += shaderStageName(static_cast<ShaderStage>(i));
		out += "=";
		out += std::to_string(counts[i]);
	}
	return out;
}

/** logger 可能未装（早退路径）：统一 warn 出口。 */
void warnHotReload(const std::string& text) {
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("{}", text);
}

/** 已重编但当前没有可热换在役条目的输出：明确点名跳过（comp/trace/unknown INFO，其余 WARN）。 */
void logUnusedRecipe(const ShaderRecipe& recipe) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	const bool noSafePath = recipe.stage == ShaderStage::Comp
		|| recipe.stage == ShaderStage::Trace || recipe.stage == ShaderStage::Unknown;
	if (noSafePath)
		logger->info("shader_hot_reload: 跳过已重编输出 {}（stage={}）——当前无安全热换路径"
			"（compute/ray trace 需重启重建，旧管线/GPU 资源保持）",
			recipe.output, shaderStageName(recipe.stage));
	else
		logger->warn("shader_hot_reload: 跳过已重编输出 {}（stage={}）——当前可热换在役条目"
			"未使用该输出（未装配变体或仅被已跳过条目引用，需重启重建）",
			recipe.output, shaderStageName(recipe.stage));
}

/** 候选 ShaderEffect 中某角色阶段的码流引用（0=mesh，1=frag，2=task）。 */
const std::vector<uint32_t>& effectStageWords(const ShaderEffect& effect, size_t role) {
	if (role == 0)
		return effect.meshStageSpv;
	if (role == 1)
		return effect.fragStageSpv;
	return effect.taskStageSpv;
}

/** 把某角色阶段码流写进 ShaderEffect 对应成员。 */
void assignStageWords(ShaderEffect& effect, size_t role, const std::vector<uint32_t>& words) {
	if (role == 0)
		effect.meshStageSpv = words;
	else if (role == 1)
		effect.fragStageSpv = words;
	else
		effect.taskStageSpv = words;
}

}  // namespace

ShaderHotReloader::ShaderHotReloader(ShaderRegistry& registry_, Renderer& renderer_,
	DgcCommands* dgc_, DgcStaticCommands* dgcStatic_)
	: registry(registry_), renderer(renderer_), dgc(dgc_), dgcStatic(dgcStatic_) {}

ShaderHotReloader::~ShaderHotReloader() {
	std::error_code ec;
	if (!tempDir.empty())
		std::filesystem::remove_all(tempDir, ec);
}

bool ShaderHotReloader::loadManifest() {
#if !defined(KDX_SLANGC_PATH) || !defined(KDX_SOURCE_SHADER_DIR) || !defined(KDX_SHADER_MANIFEST_PATH)
	warnHotReload("shader_hot_reload: 编译期宏缺失（需 KDX_SLANGC_PATH / "
		"KDX_SOURCE_SHADER_DIR / KDX_SHADER_MANIFEST_PATH；热重载关）");
	return false;
#else
	std::error_code ec;
	if (!std::filesystem::exists(KDX_SLANGC_PATH, ec)) {
		warnHotReload(std::string("shader_hot_reload: slangc 不存在（热重载关）: ")
			+ KDX_SLANGC_PATH);
		return false;
	}
	sourceDir = KDX_SOURCE_SHADER_DIR;
	if (!std::filesystem::is_directory(sourceDir, ec)) {
		warnHotReload("shader_hot_reload: 源 shaders 目录不存在（热重载关）: "
			+ sourceDir.string());
		return false;
	}
	const std::filesystem::path manifestPath = KDX_SHADER_MANIFEST_PATH;
	if (!std::filesystem::exists(manifestPath, ec)) {
		warnHotReload("shader_hot_reload: shader manifest 不存在（热重载关）: "
			+ manifestPath.string());
		return false;
	}
	std::ifstream in(manifestPath, std::ios::binary);
	if (!in) {
		warnHotReload("shader_hot_reload: shader manifest 读取失败（热重载关）: "
			+ manifestPath.string());
		return false;
	}
	const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	auto parsed = parseShaderManifest(text);
	if (!parsed) {
		warnHotReload("shader_hot_reload: shader manifest 解析失败（热重载关）: "
			+ manifestPath.string() + " — " + parsed.error().message);
		return false;
	}
	recipes = std::move(*parsed);
	return true;
#endif
}

void ShaderHotReloader::createTempDir() {
	std::error_code ec;
	tempDir = std::filesystem::temp_directory_path() / ("kdx_shader_reload_"
		+ std::to_string(std::hash<std::string>{}(sourceDir.string())
			^ static_cast<size_t>(
				std::chrono::steady_clock::now().time_since_epoch().count())));
	std::filesystem::create_directories(tempDir, ec);
}

bool ShaderHotReloader::init() {
	if (!loadManifest())
		return false;
	for (uint32_t i = 0; i < recipes.size(); ++i)
		recipeByOutput[recipes[i].output] = i;
	int skipped = 0;
	bindEntries(skipped);
	const int watched = watchDependencies();
	createTempDir();
	if (auto* logger = KDXLogger::getInstance())
		logger->info("shader_hot_reload: 已启动（manifest 驱动热换：清单 {} 条 [{}]），"
			"可热换条目 {}，跳过条目 {}，监视依赖 {} 个",
			recipes.size(), stageCountsSummary(recipes), entryBindings.size(), skipped, watched);
	return true;
}

void ShaderHotReloader::bindEntries(int& skipped) {
	for (uint32_t i = 0; i < registry.entriesView().size(); ++i) {
		const auto& entry = registry.entriesView()[i];
		EntryBinding binding;
		binding.pipelineIndex = i;
		bool ok = bindStage(binding, 0, entry.spec.meshSpv, ShaderStage::Mesh);
		ok = bindStage(binding, 1, entry.spec.fragSpv, ShaderStage::Frag) && ok;
		if (!entry.spec.taskSpv.empty())
			ok = bindStage(binding, 2, entry.spec.taskSpv, ShaderStage::Task) && ok;
		if (!ok) {
			++skipped;
			continue;
		}
		entryBindings.push_back(std::move(binding));
	}
}

bool ShaderHotReloader::bindStage(EntryBinding& binding, size_t role,
	const std::string& spv, ShaderStage expected) {
	auto* logger = KDXLogger::getInstance();
	const auto& entry = registry.entriesView()[binding.pipelineIndex];
	const std::string_view roleName = shaderStageName(expected);
	if (spv.empty()) {
		if (logger)
			logger->warn("shader_hot_reload: 跳过条目 {}（{}）——{} 阶段 SPV 路径为空（期望 stage={}）",
				binding.pipelineIndex, entry.name, roleName, roleName);
		return false;
	}
	const auto recipeIt = recipeByOutput.find(spv);
	if (recipeIt == recipeByOutput.end()) {
		if (logger)
			logger->warn("shader_hot_reload: 跳过条目 {}（{}）——{} 阶段 SPV「{}」在清单中找不到（期望 stage={}）",
				binding.pipelineIndex, entry.name, roleName, spv, roleName);
		return false;
	}
	const uint32_t recipeIndex = recipeIt->second;
	const ShaderRecipe& recipe = recipes[recipeIndex];
	if (recipe.stage != expected) {
		if (logger)
			logger->warn("shader_hot_reload: 跳过条目 {}（{}）——阶段不匹配：{} 角色 SPV「{}」"
				"的清单 stage={}，期望 {}",
				binding.pipelineIndex, entry.name, roleName, spv,
				shaderStageName(recipe.stage), roleName);
		return false;
	}
	auto spvResult = Knodax::loadShaderSpv(spv);
	if (!spvResult) {
		if (logger)
			logger->warn("shader_hot_reload: 跳过条目 {}（{}）——{} 阶段在役 SPV 读取失败「{}」: {}",
				binding.pipelineIndex, entry.name, roleName, spv, spvResult.error().message);
		return false;
	}
	StageSource& stage = binding.stages[role];
	stage.recipeIndex = recipeIndex;
	stage.baselineWords = std::move(*spvResult);
	stage.baselineHash = spvHash(stage.baselineWords);
	stage.baselineSignature = spvInterfaceSignature(stage.baselineWords);
	binding.present[role] = true;
	return true;
}

int ShaderHotReloader::watchDependencies() {
	for (uint32_t idx = 0; idx < recipes.size(); ++idx)
		for (const std::string& dep : recipes[idx].deps)
			depToRecipes[dep].insert(idx);
	int watched = 0;
	for (const auto& entry : depToRecipes) {
		const std::string dep = entry.first;
		watcher.watch(sourceDir / dep, [this, dep](const std::string&) {
			const auto it = depToRecipes.find(dep);
			if (it == depToRecipes.end())
				return;
			for (const uint32_t idx : it->second)
				pendingDirty.insert(idx);
		});
		++watched;
	}
	return watched;
}

void ShaderHotReloader::poll() {
	watcher.poll();  // 回调只累积 dirty recipe 集合（同帧多文件变更合并成一次 reload）
	if (pendingDirty.empty())
		return;
	const std::set<uint32_t> dirty = std::move(pendingDirty);
	pendingDirty.clear();  // 先清空再处理：失败不重试风暴，等下次保存
	reload(dirty);
}

bool ShaderHotReloader::reload(const std::set<uint32_t>& dirty) {
	auto* logger = KDXLogger::getInstance();
	if (logger)
		logger->info("shader_hot_reload: 检测到 {} 条受影响配方，按清单增量重编", dirty.size());
	std::map<uint32_t, std::vector<uint32_t>> compiled;
	if (!compileDirty(dirty, compiled))
		return false;
	const std::set<uint32_t> blocked = checkContracts(dirty, compiled);
	auto candidates = buildCandidates(dirty, compiled, blocked);
	if (candidates.empty()) {
		if (logger)
			logger->info("shader_hot_reload: 重编完成，无可热换条目"
				"（字节无变/契约被拦/输出无在役条目需要换入）");
		return false;
	}
	return swapIn(candidates);
}

bool ShaderHotReloader::compileDirty(const std::set<uint32_t>& dirty,
	std::map<uint32_t, std::vector<uint32_t>>& compiled) {
#if defined(KDX_SLANGC_PATH)
	auto* logger = KDXLogger::getInstance();
	for (const uint32_t idx : dirty) {
		const ShaderRecipe& recipe = recipes[idx];
		const std::string outBase = std::filesystem::path(recipe.output).filename().string();
		const std::filesystem::path outSpv = tempDir / outBase;
		const std::filesystem::path logPath = tempDir / (outBase + ".log");
		const std::filesystem::path srcPath = sourceDir / recipe.source;
		const std::string cmd = std::string("\"") + KDX_SLANGC_PATH + "\" \"" + srcPath.string()
			+ "\" " + recipe.flags + " -I \"" + sourceDir.string() + "\" -o \"" + outSpv.string()
			+ "\" > \"" + logPath.string() + "\" 2>&1";
		const int rc = std::system(cmd.c_str());
		if (rc != 0) {
			if (logger)
				logger->warn("shader_hot_reload: 编译失败（整次热重载放弃，全部旧管线保留，等下次保存）: "
					"source={} output={} rc={} detail={}",
					recipe.source, recipe.output, rc, readLogSnippet(logPath));
			return false;
		}
		auto spv = Knodax::loadShaderSpv(outSpv.string());
		if (!spv) {
			if (logger)
				logger->warn("shader_hot_reload: 编译产物读取失败（整次热重载放弃，全部旧管线保留）: "
					"source={} output={} tsv={} — {}",
					recipe.source, recipe.output, outSpv.string(), spv.error().message);
			return false;
		}
		if (logger)
			logger->info("shader_hot_reload: 按清单重编 {}（source={}，stage={}）",
				recipe.output, recipe.source, shaderStageName(recipe.stage));
		compiled[idx] = std::move(*spv);
	}
	return true;
#else
	(void)dirty;
	(void)compiled;
	return false;
#endif
}

ShaderHotReloader::ContractCheck ShaderHotReloader::checkRecipeContract(
	uint32_t recipeIndex, const std::string& newSignature) const {
	auto* logger = KDXLogger::getInstance();
	ContractCheck check;
	for (const EntryBinding& binding : entryBindings) {
		for (size_t role = 0; role < 3; ++role) {
			if (!binding.present[role] || binding.stages[role].recipeIndex != recipeIndex)
				continue;
			check.referenced = true;
			if (binding.stages[role].baselineSignature == newSignature)
				continue;
			check.mismatch = true;
			if (logger)
				logger->warn("shader_hot_reload: 接口契约变化——output={} 条目 {}（{}）阶段={} "
					"新签名与在役基线不一致，保留旧管线（引用该输出的条目都不换入；需重启/重建）",
					recipes[recipeIndex].output, binding.pipelineIndex,
					registry.entriesView()[binding.pipelineIndex].name,
					shaderStageName(kRoleStages[role]));
		}
	}
	return check;
}

std::set<uint32_t> ShaderHotReloader::checkContracts(const std::set<uint32_t>& dirty,
	const std::map<uint32_t, std::vector<uint32_t>>& compiled) {
	std::set<uint32_t> blocked;
	for (const uint32_t idx : dirty) {
		const ContractCheck check = checkRecipeContract(
			idx, spvInterfaceSignature(compiled.at(idx)));
		if (!check.referenced) {
			logUnusedRecipe(recipes[idx]);
			continue;
		}
		if (check.mismatch)
			blocked.insert(idx);
	}
	return blocked;
}

bool ShaderHotReloader::entryNeedsRebuild(const EntryBinding& binding,
	const std::set<uint32_t>& dirty,
	const std::map<uint32_t, std::vector<uint32_t>>& compiled,
	const std::set<uint32_t>& blocked, std::array<bool, 3>& changed) const {
	bool any = false;
	for (size_t role = 0; role < 3; ++role) {
		if (!binding.present[role])
			continue;
		const StageSource& stage = binding.stages[role];
		if (blocked.count(stage.recipeIndex))
			return false;
		if (!dirty.count(stage.recipeIndex))
			continue;
		changed[role] = spvHash(compiled.at(stage.recipeIndex)) != stage.baselineHash;
		any = any || changed[role];
	}
	return any;
}

ShaderHotReloader::Candidate ShaderHotReloader::makeCandidate(uint32_t bindingIndex,
	const EntryBinding& binding, const std::array<bool, 3>& changed,
	const std::map<uint32_t, std::vector<uint32_t>>& compiled) const {
	Candidate cand;
	cand.bindingIndex = bindingIndex;
	cand.pipelineIndex = binding.pipelineIndex;
	for (size_t role = 0; role < 3; ++role) {
		if (!binding.present[role])
			continue;
		const StageSource& stage = binding.stages[role];
		const std::vector<uint32_t>& words = changed[role]
			? compiled.at(stage.recipeIndex) : stage.baselineWords;
		cand.newHash[role] = changed[role] ? spvHash(words) : stage.baselineHash;
		cand.newSignature[role] = changed[role]
			? spvInterfaceSignature(words) : stage.baselineSignature;
		assignStageWords(cand.effect, role, words);
	}
	return cand;
}

std::vector<ShaderHotReloader::Candidate> ShaderHotReloader::buildCandidates(
	const std::set<uint32_t>& dirty,
	const std::map<uint32_t, std::vector<uint32_t>>& compiled,
	const std::set<uint32_t>& blocked) {
	std::vector<Candidate> candidates;
	for (uint32_t bi = 0; bi < entryBindings.size(); ++bi) {
		const EntryBinding& binding = entryBindings[bi];
		std::array<bool, 3> changed{};
		if (!entryNeedsRebuild(binding, dirty, compiled, blocked, changed))
			continue;
		candidates.push_back(makeCandidate(bi, binding, changed, compiled));
	}
	return candidates;
}

void ShaderHotReloader::refreshBaseline(EntryBinding& binding, const Candidate& cand) {
	for (size_t role = 0; role < 3; ++role) {
		if (!binding.present[role])
			continue;
		StageSource& stage = binding.stages[role];
		stage.baselineWords = effectStageWords(cand.effect, role);
		stage.baselineHash = cand.newHash[role];
		stage.baselineSignature = cand.newSignature[role];
	}
}

void ShaderHotReloader::refreshExecutionSets(uint32_t pipelineIndex,
	const RenderPipeline& pipeline) {
	if (dgc)
		dgc->updateShaderPair(pipelineIndex, pipeline.fragShaderHandle(),
			pipeline.meshShaderHandle());
	if (dgcStatic)
		dgcStatic->updateEntryShader(pipelineIndex, pipeline.fragShaderHandle(),
			pipeline.meshShaderHandle());
}

bool ShaderHotReloader::swapIn(const std::vector<Candidate>& candidates) {
	auto* logger = KDXLogger::getInstance();
	// buildReplacement：旧管线仍活，单条目创建失败 = 该条目保留旧，其余继续。
	// swaps 存候选指针 + 新建管线（避免按下标对齐——buildReplacement 部分失败不错位）。
	struct Swap {
		const Candidate* cand;
		RenderPipeline pipeline;
	};
	std::vector<Swap> swaps;
	swaps.reserve(candidates.size());
	for (const auto& cand : candidates) {
		try {
			swaps.push_back({&cand, registry.buildReplacement(cand.pipelineIndex, cand.effect)});
		} catch (const std::exception& ex) {
			if (logger)
				logger->warn("shader_hot_reload: 条目 {}（{}）新管线创建失败（保留旧管线）: {}",
					cand.pipelineIndex,
					registry.entriesView()[cand.pipelineIndex].name, ex.what());
		}
	}
	if (swaps.empty())
		return false;
	// 帧边界换入：排空 in-flight → DGC 槽指新句柄 → commit（旧句柄此刻销毁）→ 刷基线
	renderer.waitForIdle();
	std::string names;
	for (auto& swap : swaps) {
		const Candidate& cand = *swap.cand;
		const uint32_t index = cand.pipelineIndex;
		refreshExecutionSets(index, swap.pipeline);
		registry.commitReplacement(index, std::move(swap.pipeline));
		refreshBaseline(entryBindings[cand.bindingIndex], cand);
		if (!names.empty())
			names += ", ";
		names += std::to_string(index);
		names += ":";
		names += registry.entriesView()[index].name;
	}
	if (logger)
		logger->info("shader_hot_reload: 已重建 {} 条管线（pipelineIndex 不变，下一帧生效）：{}",
			swaps.size(), names);
	return true;
}

}  // namespace Knodax
