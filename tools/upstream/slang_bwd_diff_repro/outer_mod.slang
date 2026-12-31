// outer_mod.slang —— 最小复现的模块 B：import 模块 A，定义经 inner 间接链的 [Differentiable] 外层函数。
// 关键：outer 必须住在独立于 inner 与入口的模块里（见 README 的最小触发条件）。
import inner_mod;

[Differentiable]
float outer(float x)
{
    return inner(x) + 1.0;
}
