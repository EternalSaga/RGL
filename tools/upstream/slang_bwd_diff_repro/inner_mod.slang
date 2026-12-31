// inner_mod.slang —— 最小复现的模块 A：被直接 bwd_diff 的 [Differentiable] 叶子函数。
[Differentiable]
float inner(float x)
{
    return x * x;
}
