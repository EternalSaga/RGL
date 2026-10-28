// sh9.slang —— SH9 基函数的**引擎侧唯一声明点**（RTGI 批 2 刀 5，决定 A：不许另造一套 SH 约定）。
//
// 【为什么存在，以及它和 scene.slang::irradianceSH 的关系】
// `scene.slang::irradianceSH` 是现行 IBL 的求值端（本刀**不许碰**它，§4.2 硬约束），它的函数体
// 就是全项目 SH 约定的权威：`E(N) = π·Y0(N)·c0 + (2π/3)·Σ_l1 + (π/4)·Σ_l2`，`Y` = 标准实数 SH，
// 系数 `0.282095 / 0.48860251·{y,z,x} / 1.09254843·{xy,yz,xz} / 0.31539157(3z²−1) / 0.54627422(x²−y²)`。
// 探针网格烘焙（rtgi_probe_grid.comp.slang）要对**同一组基**做 radiance 投影
// `c_l = ∫_Ω L(ω)·Y_l(ω) dω`（与 `env_sh.cppm::projectRadianceSH9` 存的量同义——余弦卷积留在
// 消费端 irradianceSH 里做，这里只出投影系数）。入口单元里的字面量抄一份 = 第三个真相源，
// 所以基函数住这份**可 import** 的文件。
//
// 🔴 【"只有一份"的机器形态】scene.slang 不许改 ⟹ 字面量在文本上必然存在多份副本
// （scene.slang 函数体 / 本文件 / env_sh.cppm::shBasis——第三份是既成事实）。防线 =
// `tests/test_rtgi_bake.cppm` 的**源树字面量对账**：本文件的高精度字面量集合 ⊆ irradianceSH
// 函数体、且 == env_sh.cppm::shBasis——改任何一端而不同步其余，测试当场红。
// 本文件只准出现基函数常数 + π（`kSh9FourPi` 的因子）；加别的数 = 对账红。
//
// 【索引约定】l = 0..8 与 irradianceSH 的 sh[0..8] 逐位同序（l1 三分量是 y,z,x 不是 x,y,z——
// 变异任务单里"分量顺序写错"抓的就是这条）。

// 4π 归一化因子的 π：字面量与 irradianceSH 函数体的 `3.14159265` 逐字符一致（对账判据）。
// Monte-Carlo 投影系数 `c_l ≈ (4π/R)·Σ L(ω_i)·Y_l(ω_i)` 的归一化用它，不在消费者处再乘。
static const float kSh9Pi = 3.14159265;

/// 第 l 项实数 SH 基在单位方向 d 上的取值（l ∈ [0,9)，顺序 = irradianceSH 的 sh[0..8]）。
/// d 必须是**单位向量**（烘焙侧的射线由 CPU 生成并归一化，见 rtgi_bake 接口注释）。
float sh9Basis(int l, float3 d)
{
    if (l == 0)
        return 0.282095;
    if (l == 1)
        return 0.48860251 * d.y;
    if (l == 2)
        return 0.48860251 * d.z;
    if (l == 3)
        return 0.48860251 * d.x;
    if (l == 4)
        return 1.09254843 * d.x * d.y;
    if (l == 5)
        return 1.09254843 * d.y * d.z;
    if (l == 6)
        return 0.31539157 * (3.0 * d.z * d.z - 1.0);
    if (l == 7)
        return 1.09254843 * d.x * d.z;
    return 0.54627422 * (d.x * d.x - d.y * d.y);
}
