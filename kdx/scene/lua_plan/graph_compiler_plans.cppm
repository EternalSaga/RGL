export module graph_compiler_plans;

export import graph_compiler;
export import lua_plan_provider;

// 渲染图编译器的**窄公共入口·plan 前端层**（阶段 4c，同属 kdxsub_graph_compiler）。
// 住 kdxscene 的 lua_plan zone（最高 tier 2）——这里才能同时转出 graph_compiler（tier0）与
// lua_plan_provider（lua_plan zone tier2）。调用方（app/main_graph 的 RgPlanProvider /
// LuaPlanProvider）经本模块拿齐，不直接 import 编译器实现模块（静态规则
// `graph_compiler_boundary_checks` 拦截）。
//
// 阶段 4b：原临时转出 `math_recipe_compiler` 的例外已删除——训练节点体迁入
// `kdxsub_training` 后由该子系统共享库直接链 `kdxsub_graph_compiler` 并 import
// `math_recipe_compiler`（静态规则把训练三份清单显式允许该前缀，详见 config.py）。
