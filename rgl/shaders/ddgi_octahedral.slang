// ddgi_octahedral.slang —— DDGI 探针图的**八面体映射**（纯函数，可 import，零绑定零状态）。
//
// ## 用途与契约（DDGI 移植 M1-A，规格 = docs/ddgi_plan.md §4）
//
// 一枚探针把「半球方向」存进一张 2D tile 时，需要一个「单位方向 ↔ 二维坐标」的双射。八面体映射
// 是 DDGI 的标准选择（论文《Dynamic Diffuse Global Illumination with Ray-Traced Irradiance
// Fields》JCGT 2019；参考实现 rtxgi-sdk `ddgi/include/ProbeOctahedral.hlsl` 当规格读，**本文件
// 是自己写的 Slang**，不是 HLSL 移植）。三件事：
//
//  · `ddgiOctEncode`  方向 → `[-1,1]²` 的八面体坐标（辐照度/距离**写入**与**采样**共用）
//  · `ddgiOctDecode`  八面体坐标 → 方向（blend pass 逐 texel 要知道「这个 texel 代表哪个方向」）
//  · `ddgiOctTileUv`  tile 内 texel 下标 → 八面体坐标（blend pass 的线程映射）
//
// 🔴 **本文件是叶子模块**：不 import 任何其它 shader 模块、零 `[[vk::binding]]`、零全局状态
// （同 `rtgi_units.slang` 的立身之本）。任何着色器 import 它都不引入新的绑定/依赖边——这是它能
// 同时被 trace / blend / sample 三条 pass 与将来的闭式解探针共用的前提。
//
// ## 为什么函数名带 `ddgi` 前缀（任务书给的是 `octEncode`/`octDecode`）
//
// `scene.slang` 已经有一份 `octDecode(float2) -> float3`（G-buffer 法向的 oct 解码，全仓六个
// 消费者）。Slang 的 `import` 把两个模块的同名重载**一起**带进调用点：实测同时 import 两份后
// 调 `octDecode(float2)` 直接 `error: ambiguous call to 'octDecode'`（slangc 2026-11-06 复现）。
// 而 DDGI 的采样面（M1-B 才落地的那份 `.slang`，本刀**没有**这个文件）必然同时 import `scene`（读 scene data）与本文件
// ⟹ 用裸名 = 把一次编译失败埋到下一刀。两份公式其实**同形**（都是 McTaggart 标准形），但
// 「同形」不是「同一个契约」：G-buffer 那份的码面口径由 `deferred_geometry.frag::octEncode` 与
// 四枚截图锚钉死，DDGI 这份的口径由 tile/interior 的铺法钉死，改一边不该惊动另一边。
// 前缀是**两个契约各自独立**这件事的机器表达（与 `ddgi_volume.slang` 的 `ddgi*` 前缀同一条理由）。
//
// ## 公式来源（自己写，逐条对得上参考实现）
//
// 记 `|d|₁ = |x|+|y|+|z|`，`sgnz(t) = t >= 0 ? 1 : -1`（**0 记正号**——参考实现的
// `RTXGISignNotZero` 同一条；写成 `sign(t)` 会让赤道/轴上的退化方向折到对侧，`scene.slang`
// 那条 2026-09-15 的勘误记的就是这个坑）：
//
//   encode(d) = 先 `u = d.xy / |d|₁`（**L1 归一化**，不是除以 z——除以 z 是透视投影而不是八面体，
//               极角分布会随方位角畸变）；若 `d.z < 0` 则 `u = (1 - |u.yx|) · sgnz(u.xy)`
//               （下半锥折进同一个正方形，折的是「交换后再取幅值」，不是原地取幅值）
//   decode(u) = `d = (u.x, u.y, 1 - |u.x| - |u.y|)`；若 `d.z < 0` 则
//               `d.xy = (1 - |d.yx|) · sgnz(d.xy)`；最后 `normalize(d)`
//   tileUv(t, n) = `((t mod n) + 0.5) / n · 2 - 1`（texel **中心**，左上角那枚 → (-1,-1)）
//
// `tileUv` 里的 `mod` 与参考实现一致：blend pass 拿到的是**整张图集**的全局 texel 下标，tile 沿
// U/V 两轴都是 `numTexels` 周期铺开 ⟹ 取模就是「tile 内下标」，调用方不必先自己减 tile 原点。
//
// ## 与 CPU 侧的对应关系（单一来源在 CPU，AGENTS 项目哲学第 1 条）
//
// `rgl/ddgi_volume.cppm` 有一份**逐式同形**的 C++ 镜像（先例 = `rt_gt_pixel_math.cppm` 的
// `octDecode` ↔ `scene.slang::octDecode`）。为什么必须有镜像而不是「只测 shader」：本项目的
// 单元测试层零设备零 GPU（`just test`），而八面体是**纯几何**——它的往返性、退化方向、
// tile 覆盖不重叠这三条判据全都能在毫秒级离线钉住。镜像错了由 `tests/test_ddgi_volume.cppm`
// 的解析期望值抓（期望值出处 = 八面体的几何事实，**不是**把本文件的公式再抄一遍）。
//
// 🔴 本文件**不写死任何尺寸**：`numTexels` / `interiorTexels` / 网格计数全部走参数，真相源 =
// `rgl/ddgi_volume.cppm` 的 `kIrradianceTexels` / `kDistanceTexels` 等命名常量。

/// 方向 → 八面体坐标 `[-1,1]²`（公式与来源见文件头）。
/// @param dir 待编码方向（**不必归一化**：L1 归一化对缩放不变）
/// @return 八面体坐标；`dir.z < 0` 的半锥已折进同一个正方形
float2 ddgiOctEncode(float3 dir)
{
    const float l1 = abs(dir.x) + abs(dir.y) + abs(dir.z);
    float2 uv = dir.xy * (1.0 / l1);
    if (dir.z < 0.0)
        uv = (1.0 - abs(uv.yx)) * select(uv.xy >= 0.0, 1.0, -1.0);
    return uv;
}

/// 八面体坐标 → 单位方向（`ddgiOctEncode` 的逆；公式与来源见文件头）。
/// @param c 八面体坐标（`[-1,1]²`；越界值按同式外推，调用方负责钳制）
/// @return 单位方向（退化输入 `(±1, ±1)` 落到 ±z 轴，与参考实现同形）
float3 ddgiOctDecode(float2 c)
{
    float3 dir = float3(c.x, c.y, 1.0 - abs(c.x) - abs(c.y));
    if (dir.z < 0.0)
        dir.xy = (1.0 - abs(dir.yx)) * select(dir.xy >= 0.0, 1.0, -1.0);
    return normalize(dir);
}

/// tile 内 texel 下标 → 八面体坐标 `[-1,1)`（texel **中心**；公式与来源见文件头）。
/// @param texel tile 内下标（也吃图集全局下标：两轴各取模 `numTexels`，与参考实现同口径）
/// @param numTexels tile 边长（含 1 texel border；= CPU 侧 `kIrradianceTexels` / `kDistanceTexels`）
/// @return 八面体坐标，范围 `[-1, 1)`（左上角 texel 中心 = `(-1+1/n, -1+1/n)`）
float2 ddgiOctTileUv(int2 texel, int numTexels)
{
    const float2 local = float2(float(texel.x % numTexels), float(texel.y % numTexels)) + 0.5;
    return local / float(numTexels) * 2.0 - 1.0;
}
