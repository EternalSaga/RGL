module;
#include <filesystem>

export module shader_hot_reload;

import kdxstd;
import shader;  // ShaderEffect（候选/重建输入类型）
import hot_reload;
import shader_registry;
import shader_manifest;  // ShaderRecipe / ShaderStage（shader_manifest.tsv 解析产物）
import vk_renderer;
import vk_indirect_commands;

namespace Knodax {

/**
 * Shader 热重载编排器（L1 = D2「同签名才热换」；设计稿 §4.4；清单驱动）。
 *
 * 流程（全帧边界，由 ConfigReloadHook 挂载 poll）：
 *   启动：读编译期注入的 KDX_SHADER_MANIFEST_PATH（build/kdx/generated_shaders/
 *   shader_manifest.tsv）→ parseShaderManifest → 以 output 建索引；逐 ShaderRegistry
 *   在役条目绑定 mesh/frag/可选 task 的清单 recipe 与在役 SPV 基线（hash +
 *   spvInterfaceSignature）；对清单全部 recipe 的 deps 闭包登记 HotReloader 监视
 *   （回调按依赖反查受影响 recipe 下标集合去重；同帧多文件变更合并成一次 reload）。
 *   变更：只重编 dirty recipe（清单 flags 原文 + `-I <sourceDir>`；临时输出文件放
 *   tempDir、按 output basename 区分变体）；任何 dirty 编译/产物读失败 = warn 点名
 *   source/output 与原因、整次 reload 放弃、所有旧管线保留。
 *   → 逐 output 守卫：引用该 output 的在役条目基线签名与新编译签名不一致 = 接口契约
 *     变化，warn 点名 output/条目/阶段并拦截（引用该 output 的条目都不换入，需重启/
 *     重建）；无在役条目使用的输出（compute/ray trace/unknown 无安全热换路径，或未
 *     装配变体）明确点名跳过；其余契约兼容变体照常重建：
 *     buildReplacement（旧管线仍活，单条失败保留该条目旧管线）→ waitForIdle →
 *     DGC execution set / 静态 shader 对刷（task 不在 DGC 候选集时既有守卫跳过）→
 *     commitReplacement（旧句柄此刻销毁，零 in-flight）→ 刷基线。
 *   → pipelineIndex 不变 = 资产表 / cull 序列表 / heap 槽零改动，下一帧生效。
 *
 * 覆盖边界：mesh / frag / 可选 task 三阶段图形管线支持安全热换；compute / ray trace
 * 当前无安全热换路径（清单仍监视并重编校验，命中时明确点名跳过并提示重启重建）。
 */
export class ShaderHotReloader {
   public:
	/**
	 * @param registry 管线表（基线来源 = 条目 spec 路径；重建 = build/commitReplacement）
	 * @param renderer 执行器（waitForIdle——换入前清 in-flight）
	 * @param dgc NVIDIA IES 路（可空 = 设备无能力，跳过 execution set 刷新）
	 * @param dgcStatic RADV 静态路（可空 = 门未开）
	 */
	ShaderHotReloader(ShaderRegistry& registry, Renderer& renderer,
		DgcCommands* dgc, DgcStaticCommands* dgcStatic);

	/** 析构：清理临时编译目录。 */
	~ShaderHotReloader();

	/** 禁拷贝（持有管线表引用与 DGC 指针，独占语义）。 */
	ShaderHotReloader(const ShaderHotReloader&) = delete;
	/** 禁赋值（持有管线表引用与 DGC 指针，独占语义）。 */
	ShaderHotReloader& operator=(const ShaderHotReloader&) = delete;

	/**
	 * 初始化：检查编译期注入的 slangc/源目录/清单路径 → 读文件文本 → parseShaderManifest
	 * → 建 output 索引与在役条目三阶段绑定（含基线 hash + 接口签名）→ 登记清单全部 deps
	 * 闭包监视。清单缺失/解析失败 = warn + 降级关（返回 false，poll 恒 no-op）；单条目
	 * 阶段缺失/不匹配/基线读失败 = warn 点名并跳过该条目，其余条目照常处理。
	 * @return false = 降级关（宏缺失 / slangc 或源目录不存在 / 清单缺失或解析失败）
	 */
	bool init();

	/** 帧边界轮询（ConfigReloadHook 挂点）：累积 dirty recipe 集合 → 清空后执行一次 reload。 */
	void poll();

   private:
	/** 无 recipe 绑定哨兵（StageSource.recipeIndex 默认值）。 */
	static constexpr uint32_t kNoRecipe = 0xFFFFFFFFu;

	/** 单条目单阶段（mesh/frag/可选 task）的清单 recipe 与在役 SPV 基线。 */
	struct StageSource {
		uint32_t recipeIndex = kNoRecipe;  // recipes 下标
		std::vector<uint32_t> baselineWords;  // 在役 SPV 码流（未变阶段重建时复用）
		uint64_t baselineHash = 0;             // 在役 SPV FNV-1a
		std::string baselineSignature;         // 在役 SPV 接口签名（commit 后刷新）
	};

	/** 单条目三阶段绑定（0=mesh，1=frag，2=可选 task）；present=false = 该阶段不存在。 */
	struct EntryBinding {
		uint32_t pipelineIndex = 0;
		std::array<StageSource, 3> stages;
		std::array<bool, 3> present{};
	};

	/** 守卫放行的重建候选：新 ShaderEffect + 三阶段 hash/签名（commit 后写回基线）。 */
	struct Candidate {
		uint32_t bindingIndex = 0;   // entryBindings 下标
		uint32_t pipelineIndex = 0;  // ShaderRegistry 条目下标
		ShaderEffect effect;
		std::array<uint64_t, 3> newHash{};
		std::array<std::string, 3> newSignature{};
	};

	/** 单配方产出与在役基线的契约比对结果。 */
	struct ContractCheck {
		bool referenced = false;  // 有在役条目引用该 output
		bool mismatch = false;    // 至少一条引用条目的阶段签名与基线不一致
	};

	/** 加载清单：检查编译期路径/读文件/解析，失败 warn 并返回 false（降级关）。 */
	bool loadManifest();
	/** 创建本次运行唯一的临时 SPV 输出目录。 */
	void createTempDir();
	/** 逐条目绑定 mesh/frag/可选 task 到清单 recipe 并读在役 SPV 基线；不合格 warn 并跳过。 */
	void bindEntries(int& skipped);
	/** 单阶段绑定（查清单 recipe、核对 stage、读基线）；失败 warn 点名条目/SPV/阶段。 */
	bool bindStage(EntryBinding& binding, size_t role, const std::string& spv,
		ShaderStage expected);
	/** 清单全部 recipe 的 deps 闭包 → 唯一文件监视 + 依赖反查表；@return 监视文件数。 */
	int watchDependencies();
	/** 只重编 dirty 清单 recipe；任何失败 = warn 点名并整次失败（旧管线全保留）。 */
	bool compileDirty(const std::set<uint32_t>& dirty,
		std::map<uint32_t, std::vector<uint32_t>>& compiled);
	/** 单 output 与所有引用条目的基线签名比对并 warn 契约变化。 */
	ContractCheck checkRecipeContract(uint32_t recipeIndex, const std::string& newSignature) const;
	/** 逐 output 比较新签名与在役基线；返回契约变化被拦的 recipe 集合并点名无在役用户输出。 */
	std::set<uint32_t> checkContracts(const std::set<uint32_t>& dirty,
		const std::map<uint32_t, std::vector<uint32_t>>& compiled);
	/** 判断条目是否有 dirty 阶段字节变化（契约被拦的条目直接返回 false）。 */
	bool entryNeedsRebuild(const EntryBinding& binding, const std::set<uint32_t>& dirty,
		const std::map<uint32_t, std::vector<uint32_t>>& compiled,
		const std::set<uint32_t>& blocked, std::array<bool, 3>& changed) const;
	/** 用受影响的新 SPV + 未变阶段基线字节构造单条候选。 */
	Candidate makeCandidate(uint32_t bindingIndex, const EntryBinding& binding,
		const std::array<bool, 3>& changed,
		const std::map<uint32_t, std::vector<uint32_t>>& compiled) const;
	/** 受影响条目构造候选（未变阶段复用 baselineWords）；跳过契约被拦/字节无变条目。 */
	std::vector<Candidate> buildCandidates(const std::set<uint32_t>& dirty,
		const std::map<uint32_t, std::vector<uint32_t>>& compiled,
		const std::set<uint32_t>& blocked);
	/** commit 后把候选的新 hash/签名/码流写回条目基线。 */
	void refreshBaseline(EntryBinding& binding, const Candidate& cand);
	/** GPU idle 后把 DGC execution set / 静态 shader 对刷成新管线句柄。 */
	void refreshExecutionSets(uint32_t pipelineIndex, const RenderPipeline& pipeline);
	/** 一次 reload：重编 dirty → 契约守卫 → 候选 → 换入。 */
	bool reload(const std::set<uint32_t>& dirty);
	/** 帧边界换入：建替换管线 → waitForIdle → DGC 刷句柄 → commit → 刷基线。 */
	bool swapIn(const std::vector<Candidate>& candidates);

	ShaderRegistry& registry;
	Renderer& renderer;
	DgcCommands* dgc;
	DgcStaticCommands* dgcStatic;
	std::filesystem::path sourceDir;  // 源树 kdx/shaders/（KDX_SOURCE_SHADER_DIR）
	std::filesystem::path tempDir;    // 临时 SPV 输出（含 pid 级唯一后缀，析构清）
	HotReloader watcher;              // 清单 deps 闭包文件监视（回调只累积 dirty recipe 集）
	std::vector<ShaderRecipe> recipes;  // shader_manifest.tsv 解析产物
	std::map<std::string, uint32_t> recipeByOutput;  // output_rel → recipes 下标
	std::map<std::string, std::set<uint32_t>> depToRecipes;  // dep_rel → 受影响 recipe 集合
	std::vector<EntryBinding> entryBindings;  // 可热换的在役条目（跳过条目不在列表）
	std::set<uint32_t> pendingDirty;          // 本帧累积的受影响 recipe 下标（去重）
};

}  // namespace Knodax
