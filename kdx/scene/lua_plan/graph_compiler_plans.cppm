export module graph_compiler_plans;

export import graph_compiler;
export import lua_plan_provider;
export import math_recipe_compiler;

// 渲染图编译器的**窄公共入口·plan/math 前端层**（阶段 4c，同属 kdxsub_graph_compiler）。
// 住 kdxscene 的 lua_plan zone（最高 tier 2）——这里才能同时转出 graph_compiler（tier0）、
// math_recipe_compiler（math tier1，暂给 training_pass_shaders 的临时例外）与
// lua_plan_provider（lua_plan tier2）。调用方（app/main_graph 的 RgPlanProvider /
// LuaPlanProvider；frame/upscale/training_pass_shaders 的 RgComputeExecutionDesc）经本模块
// 拿齐，不直接 import 编译器实现模块（静态规则 `graph_compiler_boundary_checks` 拦截）。
//
// ⚠ math_recipe_compiler 转出是**临时例外**：阶段 4b 把 training_pass* 迁 kdxsub_training 后
// 删掉该条例外（训练目标自身消费 math recipe），记录在阶段 4c 汇报与债单里。
