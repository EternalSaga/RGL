export module graph_compiler_plans;

export import graph_compiler;
export import lua_plan_provider;

// 渲染图编译器的**窄公共入口·plan 前端层**（阶段 4c，同属 kdxsub_graph_compiler）。
// 住 kdxscene 的 lua_plan zone（最高 tier 2）——这里才能同时转出 graph_compiler（tier0）与
// lua_plan_provider（lua_plan zone tier2）。调用方（app/main_graph 的 RgPlanProvider /
// LuaPlanProvider）经本模块拿齐，不直接 import 编译器实现模块（静态规则
// `graph_compiler_boundary_checks` 拦截）。
//
// `graph_compiler_recipe` 是同级窄公共入口（MathRecipe 纯值编译机制，非实现模块），
// 需要 recipe 编译机制的子系统（如 `kdxsub_training` 的通用 recipe 反向体）直接用
// `import graph_compiler_recipe`；实现分区/内部模块仍由 `graph_compiler_boundary_checks`
// 禁名拦截（公共入口 = `graph_compiler` / `graph_compiler_plans` / `graph_compiler_recipe`）。
