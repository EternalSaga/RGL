export module graph_compiler;

export import render_graph_compiler;
export import render_graph_feature_compiler;

// 渲染图编译器的**窄公共入口·核心层**（阶段 4c，kdxsub_graph_compiler 共享库对外面的唯一
// 核心模块）。住 kdxscene 的 render_graph zone（tier 0，图编译核的地基）：装配层 /
// dynamic_render_graph（同 zone）与执行层（frame/app）经它消费编译器核心，不直接
// `import render_graph_compiler` / `render_graph_feature_compiler`（静态规则
// `graph_compiler_boundary_checks` 拦截）。
//
//   ① render_graph_compiler        —— 编译入口（compileRenderGraph / materializeBarrier /
//                                     deferredRenderGraphDesc / buildShadowBasePasses /
//                                     renderGraphSelfCheck）
//   ② render_graph_feature_compiler —— 特性编译器（applyFeaturePlan / compileFeatures /
//                                     RgFeatureCompileResult / RgPlanProvider；本身
//                                     export import render_graph_features）
//
// 为什么不把 lua_plan_provider / graph_compiler_recipe 一起转出：scene 层内 zone 有严格
// tier 方向（render_graph tier0 ← math tier1 ← lua_plan tier2），本模块住最底层不能 import
// 上层；需要 plan 前端/math recipe 的调用方走同目标的 `graph_compiler_plans`（住 lua_plan
// zone，转出本模块 + lua_plan_provider + graph_compiler_recipe）。
