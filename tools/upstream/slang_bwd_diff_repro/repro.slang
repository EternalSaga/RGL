// repro.slang —— 最小复现的入口模块 C：同一个模块里先直接 bwd_diff(inner)，
// 再经模块 B 的 outer 间接 bwd_diff(outer)。
// 2026.16：direct = 4.0（正确），indirect = 0.0（错误）。
// 2026.22.1：direct = indirect = 4.0。
import inner_mod;
import outer_mod;

export __extern_cpp void both(float x, out float gDirect, out float gIndirect)
{
    DifferentialPair<float> d1 = diffPair(x, 0.0);
    bwd_diff(inner)(d1, 1.0);
    gDirect = d1.d;

    DifferentialPair<float> d2 = diffPair(x, 0.0);
    bwd_diff(outer)(d2, 1.0);
    gIndirect = d2.d;
}
