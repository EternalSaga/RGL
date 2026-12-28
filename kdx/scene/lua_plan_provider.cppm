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
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;  // RgPlanProvider / RgFeaturePlanFn
import lua_graph_plan;                 // LuaGraphPlanHost

namespace Knodax {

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

inline bool LuaPlanProvider::load(std::string_view id, std::string_view path,
	std::string& error) {
	auto candidate = std::make_shared<LuaGraphPlanHost>();
	if (!candidate->load(path, error))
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

}  // namespace Knodax
