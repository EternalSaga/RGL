/**
 * lua_plan_provider —— 把 `LuaGraphPlanHost` 适配成编译器的 `RgPlanProvider`（W2b）。
 *
 * 为什么单独一模块而不是继续住 `lua_graph_plan_impl`：
 *  - `lua_graph_plan_impl.cppm` 已顶 500 代码行护栏（builder + FFI 面 + host），
 *    provider 只是「host → 编译器抽象接口」的薄适配层，拆出去后两边都留余量；
 *  - 职责边界不同：`lua_graph_plan` 管 Lua 侧（脚本/FFI/ops），本模块管 C++ 装配侧
 *    （feature id → plan 函数、生命周期），失效形态也不同轴。
 *
 * 编译器只认 `RgPlanProvider` 抽象接口，不 import Lua；本模块才是同时 import 两边的那层。
 * 生命周期：provider 必须活过所有 `assembleGraph` 调用；main 用 `std::shared_ptr` 放进
 * `RgGraphAssemblyContext::planProvider`，随 service seed 保活。
 *
 * ## 多 feature 语义（P2 前置：water + vfx 同开）
 *
 * 一个 provider 持**多台** `LuaGraphPlanHost`（feature id → host），每个 feature 一台独立
 * Lua State：
 *  - `load` 先在新 host 上装载候选脚本，**成功才**替换/插入该 id 的 entry；失败时该 id 的旧
 *    entry（若有）与其它 feature 全部原样保留，provider 仍可用。同 id 重载因此是「成功即
 *    替换、失败保持旧脚本」。
 *  - `resolve` 命中返回捕获该 host 的 plan 函数，未命中返回空（编译器回落静态 C++ 表）。
 *    捕获的是 `std::shared_ptr`：已取出的 plan 函数让旧 host 活到最后一个副本析构，所以
 *    同 id 重载或 provider 移动都不会让已捕获函数悬空（它们看到的是取用那一刻的快照）。
 */

export module lua_plan_provider;

import kdxstd;
import render_graph;                   // RgGraphDesc
import render_graph_features;          // RgPlanProvider / RgBasePlanProvider / RgFeaturePlanFn
import lua_graph_plan;                 // LuaGraphPlanHost
import lua_roles_generated;            // kLuaRolePlanRender / kLuaRolePlanBase / kLuaRolePlanStylized

namespace Knodax {

/**
 * 生产 Lua plan 脚本路径：开发态走 `KDX_SOURCE_ROOT/data/plans/<relative>`（kdxscene 也带该
 * 编译定义），打包态 = CWD 相对 `data/plans/<relative>`（引擎 CWD = build/kdx，由
 * KdxRuntimeAssets 拷贝）。与 main:graph 旧 `planScriptPath` 是同一规则，搬来共享一份。
 * @param relativeFile 相对 `data/plans/` 的路径（例：`water_plan.lua` / `base/builtin_deferred.lua`）
 * @return 可交给 file_io 的路径字符串
 */
export std::string luaPlanScriptPath(std::string_view relativeFile) {
#ifdef KDX_SOURCE_ROOT
	return std::string{KDX_SOURCE_ROOT} + "/data/plans/" + std::string{relativeFile};
#else
	return "data/plans/" + std::string{relativeFile};
#endif
}

/**
 * `RgPlanProvider` 的 Lua 实现：按 feature id 持有多台 `LuaGraphPlanHost` 并各自接管 plan。
 *
 * `resolve` 返回的 `std::function` 捕获对应 host 的 `shared_ptr`（不是裸指针）：调用点只在
 * 装配/编辑器安全点，而 shared_ptr 让「provider 移动」与「同 id 重载」都不会悬空已取出的
 * 函数。未装载 / id 未命中 = 空函数，编译器回落静态 C++ 表。
 */
export class LuaPlanProvider final : public RgPlanProvider {
  public:
	/** 构造一个未装载的 provider。 */
	LuaPlanProvider() = default;
	/** 销毁所有内部 Lua State。 */
	~LuaPlanProvider() override = default;
	/** 移动构造（map 节点随所有权转移，host 对象地址不变）。 */
	LuaPlanProvider(LuaPlanProvider&& other) noexcept = default;
	/** 移动赋值（同上）。 */
	LuaPlanProvider& operator=(LuaPlanProvider&& other) noexcept = default;
	/** 禁拷贝：独占 Lua State。 */
	LuaPlanProvider(const LuaPlanProvider&) = delete;
	/** 禁拷贝赋值（同上）。 */
	LuaPlanProvider& operator=(const LuaPlanProvider&) = delete;

	/**
	 * 装载一个 feature 的 plan 脚本（可重复调用）。
	 *
	 * 语义：候选脚本先在**新 host** 上装载；成功才替换（同 id）或插入（新 id）entry，
	 * 失败则原样保留旧 entry 与其它 feature——provider 始终可用。
	 * @param featureId 要接管的实现 id（如 "water" / "vfx"）
	 * @param path 脚本路径
	 * @param error 失败消息（失败时既有 entry 不受影响）
	 * @return true = 该 id 已装载（新脚本或替换后的脚本）
	 */
	[[nodiscard]] bool load(std::string_view featureId, std::string_view path, std::string& error);

	/**
	 * @param featureId 实现 id
	 * @return 捕获对应 host 的 plan 函数；未装载 / id 未命中 = 空（回落静态表）
	 */
	[[nodiscard]] RgFeaturePlanFn resolve(std::string_view featureId) const override;

  private:
	/// feature id → 独立 Lua State。map 节点稳定 + shared_ptr：移动 provider / 重载同 id 都不动旧 host。
	std::map<std::string, std::shared_ptr<LuaGraphPlanHost>> hosts;
};

/**
 * `RgBasePlanProvider` 的 Lua 实现：按选路 key 持有/按需装载 `plan base` /
 * `plan stylized` 宿主（`data/plans/base/<preset>.lua` 与 `data/plans/stylized/<name>.lua`）。
 *
 * 每次 `resolve` 返回的 plan 函数在**每次 assembleGraph** 都被重新调用（不缓存求值结果），
 * 只缓存已装载的宿主（脚本 AST/State）；选路切换时按需装载另一份宿主。装载失败不缓存失败
 * ——返回一个带结构化拒绝的 plan 函数（消息点名选路、路径、角色），装配层不回落 C++ 图。
 */
export class LuaBasePlanProvider final : public RgBasePlanProvider {
  public:
	/**
	 * @param planRoot 可选 plan 根目录覆盖（含 `base/` / `stylized/`；空 = 默认
	 *        `luaPlanDir()`：源树 `KDX_SOURCE_ROOT/data/plans` 或 CWD 相对 `data/plans`）
	 */
	explicit LuaBasePlanProvider(std::string planRoot = {});
	/** 销毁所有内部 Lua State。 */
	~LuaBasePlanProvider() override = default;
	/** 移动构造（map 节点随所有权转移，host 对象地址不变）。 */
	LuaBasePlanProvider(LuaBasePlanProvider&& other) noexcept = default;
	/** 移动赋值（同上）。 */
	LuaBasePlanProvider& operator=(LuaBasePlanProvider&& other) noexcept = default;
	/** 禁拷贝：独占 Lua State。 */
	LuaBasePlanProvider(const LuaBasePlanProvider&) = delete;
	/** 禁拷贝赋值（同上）。 */
	LuaBasePlanProvider& operator=(const LuaBasePlanProvider&) = delete;

	/**
	 * @param selection 选路 key：`builtin_deferred`（plan base）或 `stylized/<name>`
	 *        （plan stylized）
	 * @return 该选路的 plan 函数；非法选路/装载失败 = 返回带 `invalidEdit` 拒绝的 plan 函数
	 */
	[[nodiscard]] RgFeaturePlanFn resolve(std::string_view selection) const override;

  private:
	/**
	 * 默认 plan 根目录（`KDX_SOURCE_ROOT/data/plans` 或 `data/plans`）。
	 * @return plan 根目录字符串（不含尾斜杠）
	 */
	static std::string defaultPlanRoot();
	std::string planRootDir;
	/// 选路 key → 独立 Lua State（缓存宿主，不复用求值结果）。
	mutable std::map<std::string, std::shared_ptr<LuaGraphPlanHost>> hosts;
};

inline bool LuaPlanProvider::load(std::string_view id, std::string_view path,
	std::string& error) {
	auto candidate = std::make_shared<LuaGraphPlanHost>();
	// feature plan 的期望角色固定为 `plan render`（base / stylized 各有自己的加载口）。
	if (!candidate->load(path, kLuaRolePlanRender, error))
		return false;  // 旧 entry（若有）与其它 feature 原样保留
	hosts.insert_or_assign(std::string{id}, std::move(candidate));
	return true;
}

inline RgFeaturePlanFn LuaPlanProvider::resolve(std::string_view id) const {
	const auto it = hosts.find(std::string{id});
	if (it == hosts.end())
		return {};
	return [planHost = it->second](const RgGraphDesc& desc, const RgPlanInput& input) {
		std::string error;
		return planHost->evaluate(desc, input, error);
	};
}

namespace detail {

/** 选路名段是否安全（只允许 [A-Za-z0-9_-]，拒绝路径分隔符与 `..`）。 */
inline bool validBasePlanName(std::string_view name) {
	if (name.empty())
		return false;
	for (const char c : name)
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
				|| c == '_' || c == '-'))
			return false;
	return true;
}

/** 失败的结构化拒绝 plan：装配期带出拒绝，不静默回落。 */
inline RgFeaturePlan basePlanRefusal(std::string message) {
	RgFeaturePlan plan;
	plan.refusal.code = RgRefusalCode::invalidEdit;
	plan.refusal.feature = "base_plan";
	plan.refusal.anchor = "selection";
	plan.refusal.message = std::move(message);
	return plan;
}

}  // namespace detail

inline std::string LuaBasePlanProvider::defaultPlanRoot() {
#ifdef KDX_SOURCE_ROOT
	return std::string{KDX_SOURCE_ROOT} + "/data/plans";
#else
	return "data/plans";
#endif
}

inline LuaBasePlanProvider::LuaBasePlanProvider(std::string planRoot)
	: planRootDir(planRoot.empty() ? defaultPlanRoot() : std::move(planRoot)) {
	while (planRootDir.size() > 1 && planRootDir.back() == '/')
		planRootDir.pop_back();
}

inline RgFeaturePlanFn LuaBasePlanProvider::resolve(std::string_view selection) const {
	const auto fail = [&](std::string message) -> RgFeaturePlanFn {
		return [message = std::move(message)](const RgGraphDesc&, const RgPlanInput&) {
			return detail::basePlanRefusal(message);
		};
	};
	if (selection.empty())
		return fail("render graph base selection 为空：需要 preset (plan base) 或 "
			"graph = \"stylized/<name>\" (plan stylized)");
	std::string relativePath;
	const LuaRole* role = &kLuaRolePlanBase;
	std::string name;
	constexpr std::string_view kStylizedPrefix = "stylized/";
	if (selection.starts_with(kStylizedPrefix)) {
		name = std::string{selection.substr(kStylizedPrefix.size())};
		if (!detail::validBasePlanName(name))
			return fail("render graph stylized 选路 '" + std::string{selection}
				+ "' 非法：期望 stylized/<name>（name ∈ [A-Za-z0-9_-]）");
		relativePath = "stylized/" + name + ".lua";
		role = &kLuaRolePlanStylized;
	} else {
		name = std::string{selection};
		if (!detail::validBasePlanName(name))
			return fail("render graph preset 选路 '" + name
				+ "' 非法：期望 <preset>（[A-Za-z0-9_-]）");
		relativePath = "base/" + name + ".lua";
	}
	const auto cached = hosts.find(std::string{selection});
	if (cached != hosts.end())
		return [planHost = cached->second](const RgGraphDesc& desc, const RgPlanInput& input) {
			std::string error;
			return planHost->evaluate(desc, input, error);
		};

	const std::string path = planRootDir + "/" + relativePath;
	auto candidate = std::make_shared<LuaGraphPlanHost>();
	std::string error;
	if (!candidate->load(path, *role, error))
		return fail("render graph base plan 装载失败（选路 '" + std::string{selection}
			+ "'，路径 '" + path + "'，期望角色 "
			+ (role == &kLuaRolePlanStylized ? "plan stylized" : "plan base")
			+ "）：" + error);
	hosts.insert_or_assign(std::string{selection}, candidate);
	return [planHost = std::move(candidate)](const RgGraphDesc& desc, const RgPlanInput& input) {
		std::string evalError;
		return planHost->evaluate(desc, input, evalError);
	};
}

}  // namespace Knodax
