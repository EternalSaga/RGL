/**
 * lua_plan_provider —— 把 `LuaGraphPlanHost` 适配成编译器的 `RgPlanProvider`（W2b）。
 *
 * 为什么单独一模块而不是继续住 `lua_graph_plan_impl`：
 *  - `lua_graph_plan_impl.cppm` 已顶 500 代码行护栏（builder + FFI 面 + host），
 *    provider 只是「host → 编译器抽象接口」的 30 行适配层，拆出去后两边都留余量；
 *  - 职责边界不同：`lua_graph_plan` 管 Lua 侧（脚本/FFI/ops），本模块管 C++ 装配侧
 *    （feature id → plan 函数、生命周期），失效形态也不同轴。
 *
 * 编译器只认 `RgPlanProvider` 抽象接口，不 import Lua；本模块才是同时 import 两边的那层。
 * 生命周期：provider 必须活过所有 `assembleGraph` 调用；main 用 `std::shared_ptr` 放进
 * `RgGraphAssemblyContext::planProvider`，随 service seed 保活。
 */

export module lua_plan_provider;

import rlstd;
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;  // RgPlanProvider / RgFeaturePlanFn
import lua_graph_plan;                 // LuaGraphPlanHost

namespace RGL {

/**
 * `RgPlanProvider` 的 Lua 实现：持有一个 `LuaGraphPlanHost`，按 feature id 接管 plan。
 *
 * `resolve` 返回的 `std::function` 捕获本 provider 的 host 指针；调用点只在装配/编辑器
 * 安全点，且 provider 生命周期由 `shared_ptr` 保证。未装载 / id 不匹配 = 空函数，
 * 编译器回落静态 C++ 表。
 */
export class LuaPlanProvider final : public RgPlanProvider {
  public:
	/** 构造一个未装载的 provider。 */
	LuaPlanProvider() = default;
	/** 销毁内部 Lua State。 */
	~LuaPlanProvider() override = default;
	/** 移动构造（独占 Lua State）。 */
	LuaPlanProvider(LuaPlanProvider&& other) noexcept = default;
	/** 移动赋值（同上）。 */
	LuaPlanProvider& operator=(LuaPlanProvider&& other) noexcept = default;
	/** 禁拷贝：独占 Lua State。 */
	LuaPlanProvider(const LuaPlanProvider&) = delete;
	/** 禁拷贝赋值（同上）。 */
	LuaPlanProvider& operator=(const LuaPlanProvider&) = delete;

	/**
	 * 装载一个 feature 的 plan 脚本（可重复调用；失败时 provider 保持未装载）。
	 * @param featureId 要接管的实现 id（如 "water"）
	 * @param path 脚本路径
	 * @param error 失败消息
	 * @return true = 已装载
	 */
	[[nodiscard]] bool load(std::string_view featureId, std::string_view path, std::string& error);

	/**
	 * @param featureId 实现 id
	 * @return 捕获本 provider 的 plan 函数；未装载 / id 不匹配 = 空（回落静态表）
	 */
	[[nodiscard]] RgFeaturePlanFn resolve(std::string_view featureId) const override;

  private:
	std::string featureId;              ///< 本 provider 接管的实现 id
	mutable LuaGraphPlanHost host;      ///< evaluate 会推进 Lua VM；provider 的逻辑 const 不变量
	bool loaded = false;                ///< 脚本是否已成功装载
};

inline bool LuaPlanProvider::load(std::string_view id, std::string_view path,
	std::string& error) {
	loaded = false;
	if (!host.load(path, error))
		return false;
	featureId = std::string{id};
	loaded = true;
	return true;
}

inline RgFeaturePlanFn LuaPlanProvider::resolve(std::string_view id) const {
	if (!loaded || id != featureId)
		return {};
	auto* planHost = &host;  // host 是 mutable：resolve 只捕获指针，求值在装配安全点
	return [planHost](const RgGraphDesc& desc, const RgPlanInput& input) {
		std::string error;
		return planHost->evaluate(desc, input, error);
	};
}

}  // namespace RGL
