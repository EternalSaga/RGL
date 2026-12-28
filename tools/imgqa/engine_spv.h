#ifndef KDX_IMGQA_ENGINE_SPV_H
#define KDX_IMGQA_ENGINE_SPV_H
// `engine_spv.cpp` 的跨 TU 面：SPV 新鲜度守卫（所有引擎驱动路径的统一前置）。
//
// 为什么单独一个 TU：`engine.cpp` 加完 `/readback` 的回包解析后到 514 代码行（工具侧上限
// 500）。拆的判据是**职责边界**——本函数只回答「build/kdx/generated_shaders 里的 spv 是否
// 比它自己的源闭包旧」，不认识 Engine 会话、编程 RPC、也不 fork 进程；engine.cpp 留
// 进程生命周期与 RPC。调用点只有 Engine 构造与 runEngineOnce 两处。
namespace Knodax::imgqa {

/// 全部引擎驱动路径的统一前置：`.slang`/schema 改了没 `just build` ⟹ 测量跑在旧着色器上。
/// spv 目录为空（从未构建）= 跳过；清单缺失但 spv 在场 = 抛（守卫失效必须出声）。
void checkShadersFresh();

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_ENGINE_SPV_H
