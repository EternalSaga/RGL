export module lua_graph_plan;

import kdxstd;
import render_graph;                   // RgGraphDesc
import render_graph_features;          // RgFeaturePlan / RgPlanInput（特性计划契约类型）
import lua_roles_generated;            // LuaRole（期望角色，生成物常量）

// lua_graph_plan —— **S1 spike**：证明 Lua 能用「显式 typed builder」产出一份与 C++ plan
// 逐位等价的 `RgFeaturePlan`（`git:docs/Lua渲染图_提议 §7 S1`；判据 = 与手写 C++ plan 落图后
// 的图摘要/附件表摘要相同、diff 三段为空）。
//
// ## 边界（硬约束，别再试别的方向）
//
// - **builder 句柄走返回值/方法 self，不作为普通实参传进 Lua 函数**：`State::call` 的实参
//   白名单（lua.embed 的 `CallArgCompatible`）只有 bool/int64/double/string_view/LuaValue/
//   LuaTable/LuaFunction，没有 `Borrowed<T>`/`Owned<T>`。`graph_new()` 把 `Borrowed<GraphPlan>`
//   **返回**给脚本、`state.Method<&T::m>` 以借用句柄作 self 是允许的；但宿主不能把 builder
//   当参数塞给一个 Lua 回调。plan 函数本身不带 builder 参数。
// - **`RgEditOp` 不跨 FFI**：它含 std::string/vector/optional，不是平凡类型。Lua 每次调用
//   只传标量/字符串，C++ builder 在宿主侧累积 `RgFeaturePlan`。
// - **ops 顺序 = 调用序**：builder 不遍历 Lua 表/映射来生成 ops（`pairs` 序不受控）。
// - 句柄生命周期 = **一次 plan 调用**：`evaluate` 里新建 builder，调用结束即丢。

namespace Knodax {

/**
 * Lua 渲染图 plan 的宿主（kdxscene，零设备）：持有一台 lua_cpp `embed::State` 与脚本
 * `return { plan = function() ... end }` 里取出的 `plan` 函数句柄。
 *
 * 生命周期：构造 → `load(path, expectedRole)` 一次 → `evaluate(base, input)` 每次读 plan → 析构。
 * `load` 失败不改变已装载的旧脚本（候选 State 先解析，成功才换入）。
 *
 * 角色分工（`kdx/lua_roles.lua` 单源）：feature plan 传 `kLuaRolePlanRender`，引擎内置
 * 基础图传 `kLuaRolePlanBase`，游戏专属风格化图传 `kLuaRolePlanStylized`。期望角色安装在
 * 候选 State 上（解析 AST 前裁决），仅内部 `@rg_prelude` chunk 豁免。
 */
export class LuaGraphPlanHost {
  public:
	/** 构造一个空的宿主（未装载；`evaluate` 在装载前返回 invalidEdit 拒绝）。 */
	LuaGraphPlanHost();
	/** 销毁 Lua State（句柄先于 State 释放，顺序在实现里写死）。 */
	~LuaGraphPlanHost();
	/** 移动构造（独占一台 Lua State）。 */
	LuaGraphPlanHost(LuaGraphPlanHost&& other) noexcept;
	/** 移动赋值（同上）。 */
	LuaGraphPlanHost& operator=(LuaGraphPlanHost&& other) noexcept;
	/** 禁拷贝：独占一台 Lua State。 */
	LuaGraphPlanHost(const LuaGraphPlanHost&) = delete;
	/** 禁拷贝赋值（同上）。 */
	LuaGraphPlanHost& operator=(const LuaGraphPlanHost&) = delete;

	/**
	 * 读 Lua 源文件、建 State、安装期望角色头策略、注册图 plan 的 FFI 面
	 * （`graph_new` + 生成的 Borrowable/Method）、执行顶层并取出 `plan` 函数句柄。
	 * 顶层契约 = 只定义函数 + `return { plan = plan }`（装载期没有副作用）。
	 * 指令预算在装载和每次求值前都会重置（死循环脚本被 VM 的预算拦下，不挂进程）。
	 * 角色策略装在**候选 State** 上：错角色/缺头在解析 AST 前拒绝，旧脚本原样保留。
	 * @param path 脚本路径（CWD 相对或绝对，由调用方决定）
	 * @param expectedRole 宿主期望的基础角色（`plan render` / `plan base` / `plan stylized`）
	 * @param error 失败消息（文件读不到 / 角色不匹配 / 语法错误 / 入口表缺 `plan` 函数）
	 * @return true = 已装载；false = 失败（旧脚本原样保留）
	 */
	[[nodiscard]] bool load(std::string_view path, const LuaRole& expectedRole,
		std::string& error);

	/**
	 * 调一次 `plan()`，把 Lua 调用序翻译成 `RgFeaturePlan`。
	 *
	 * 每次调用新建 builder（base 只读、按引用活过本次调用）；脚本报错 / 预算耗尽时
	 * 返回带 `invalidEdit` 拒绝的 plan，`error` = VM 给的消息（自带源码行号）。
	 * @param base 当前工作图（只读；`has_pass` / `has_attachment` / `color_input` 从这里查）
	 * @param input 计划输入（v0 不暴露给脚本，builder 保留给 W2）
	 * @param error 失败消息
	 * @return 累积的编辑 ops + 拒绝；调用方照常走 `applyFeaturePlan`
	 */
	[[nodiscard]] RgFeaturePlan evaluate(const RgGraphDesc& base, const RgPlanInput& input,
		std::string& error);

  private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};

}  // namespace Knodax
