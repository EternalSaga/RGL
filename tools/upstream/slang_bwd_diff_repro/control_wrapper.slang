// control_wrapper.slang —— 阳性对照：入口模块本地薄包装（仓内 tools/fsr_own_grad/ 的规避形态）。
// 同样调用 inner（经 wrapper）与 outer（间接链），数学完全相同；direct 目标不再是 imported 的
// inner 本身，因此 2026.16 也给出 direct = indirect = 4.0。证明 repro.slang 不是样例算错。
import inner_mod;
import outer_mod;

[Differentiable]
float innerWrapper(float x)
{
    return inner(x);
}

export __extern_cpp void both(float x, out float gDirect, out float gIndirect)
{
    DifferentialPair<float> d1 = diffPair(x, 0.0);
    bwd_diff(innerWrapper)(d1, 1.0);
    gDirect = d1.d;

    DifferentialPair<float> d2 = diffPair(x, 0.0);
    bwd_diff(outer)(d2, 1.0);
    gIndirect = d2.d;
}
