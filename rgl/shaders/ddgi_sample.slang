// ddgi_sample.slang —— DDGI **体积的采样面（消费者侧）**：世界位置 + 法向 → 辐照度 E。
//
// ## 在整条链上的位置（DDGI M1-B，规格 = docs/ddgi_plan.md §4 末段）
//
// 三条 compute pass（`ddgi_trace` → `ddgi_blend_irradiance` / `ddgi_blend_distance`）把探针的
// 辐照度与过滤距离烘进两张图集；本文件是**读**那两张图集的消费者入口，被
// `rtgi.slang::rtgiIrradiance` 的 `giSource = ddgi` 分支调用。与 sh9 那条路径同轴：
// 两条都返回**辐照度 E**，π 契约不变（π 的唯一出处仍是 `rtgi_units.slang`，本文件不出现 π）。
//
// 🔴 **M1-C 起本文件只剩三样东西**：bindings 53..56、硬件取数面 `DdgiHardwareAtlas`、
// 以及「把渲染相对空间的 P 平移到 RT 原点空间 + 加两枚 bias」这一步。三线性 / wrap shading /
// 切比雪夫 / ×2π 那套**公式本体**搬进了 `ddgi_irradiance_core.slang`（纯搬移，逐字同式），
// 因为 M1-C 的递归项出现了第二个消费者，而它的取数方式不同（compute 映射不了 sampler heap）。
// **为什么这是一条缝、以及两侧取数面的差别** → 那份文件的文件头，此处不重述。
//
// ## 返回 E 的换算链（两处常数一对，别单独动任何一处）
//
//   图集里的值 = Σ(cosθ·L) / (2·Σcosθ)      ← `ddgi_blend_irradiance`（除 2·Σw，与参考实现同）
//   本文件返回 = 加权均值 × 2π              ← 核心最后一步
//   净效果     = π · 余弦加权均值(L) = E     ← 与 `rtgi_trace` 文件头那条「E = π·mean(L)」同一条契约
//
// 参考实现在这里还多两步：`pow(x, gamma*0.5)` 解色调曲线 + `irradiance *= irradiance` 把
// 「留着的 gamma=2」压回线性。**本项目刻意不做**（docs/ddgi_plan.md §1 差异表：图集是
// RGBA16F **线性**，没有 gamma 往返，那两个补偿常数不是算法本体）。少写这两步在参考实现里是
// bug，在这里是定义。
//
// ## 偏置（这一步留在本文件，因为它属于**消费者**而不是属于算法）
//
// `biasedP = P + ddgiShift + N·normalBias + cameraToSurface·surfaceBias`：两个 bias 走 scene
// data，数值出处 = CPU 侧 `ddgi_volume.cppm`（kNormalBias / kSurfaceBias）。作用：可见性判据在
// **贴面**处不稳定，把查询点沿法向与视线各抬一点。trace 的递归项**不吃这两个数**——它自己有一
// 枚阴影射线用的偏置（`kShadowNormalBias`），两者治的是两种病（成片自遮挡 vs 探针贴面自交）。
//
// ## 绑定面（避让既有号段：36..45 体场、46/47 AO 与 direct-GT、48..51 表面探针、52 实时链）
//
//   53 = 辐照度图集（`ddgi_irradiance`，RGBA16F，**SAMPLED_IMAGE** 槽；写者是 blend_irradiance）
//   54 = 距离图集（`ddgi_distance`，RG16F，同上）
//   55 = 探针数据（`StructuredBuffer<DdgiProbeData>`，xyz = 偏移/spacing、w = 状态；
//        元素契约住 `ddgi_probe_data.slang`，反射生成物两侧同源；buffer 由 Resources 持有）
//   56 = 双线性 sampler（与 binding 45 同一枚共享 LINEAR sampler 的堆槽，只是换了个变量名——
//        不复用 `rtgiGridSampler` 这个名字，是为了让本文件不 import `rtgi_volume_field`：
//        sh9 的 9 图采样面不该是 DDGI 采样面的编译前置）
//
// 🔴 **恒绑定**（与 36..45 / 48..52 同一条纪律）：这四条是无条件声明的，SPV 里恒在，
// 而 `vkCreateShadersEXT` 看的是资源接口而不是运行时分支 ⟹ 门关（`giSource = sh9`）时也要有
// 合法描述符。门关档它们指向 1×1 占位图 + 16B 零 buffer（`ensureDdgiAtlasSlot` 的关档分支）。
//
// ## 未覆盖（写不出单测的部分与替代判据）
//
// 本文件是 GPU 侧代码，`just test` 那层（零设备）跑不到 ⟹ 它的**纯算术对偶**全部住在
// `rgl/ddgi_volume.cppm`（八面体、tile 铺法、三线性系数、探针线性号），那份有单测。
// 本文件独有的部分是「偏置 + 平移 + 挑哪张图」，渲染级验收 =
// `python3 tools/smoke.py shot --name ddgi_arm --start-frame 64 --set realtime=false --set gi_source='"ddgi"'`
// 与 sh9 臂的成片对比（能量同量级 ±30%）+ 静止连拍逐帧差。
// 🔴 对照臂**必须也带 `--set realtime=false`**：出厂 `rtgi.realtime = true`，而实时分支排在
// `rtgiIrradiance` 里本文件这条分支之后（谁先谁吃），不带这个覆写的「sh9 臂」量到的是
// **实时屏幕空间链**而不是 sh9 探针场——两者都是"GI 来源"，但能量口径不同，比值离开 1 说明不了
// 本文件错了。实测读数与这条口径的完整说明 → docs/ddgi_plan.md §8.1/§8.2。

import scene;                // RtgiParamsBlock / readRtgiParams
import ddgi_irradiance_core;  // IDdgiAtlasFetch / ddgiSampleIrradianceAt（公式本体在那边）
import ddgi_probe_data;      // DdgiProbeData（取数面的 `probe` 方法要返回它）

[[vk::binding(53, 0)]] Texture2D<float4> ddgiIrradianceAtlas;
[[vk::binding(54, 0)]] Texture2D<float4> ddgiDistanceAtlas;
[[vk::binding(55, 0)]] StructuredBuffer<DdgiProbeData> ddgiProbeData;
[[vk::binding(56, 0)]] SamplerState ddgiAtlasSampler;

/// 消费者侧的取数面：硬件双线性（本文件能映射 sampler heap，因为它烘在**管线条目**里）。
/// 字段是**裸资源句柄**——Slang 里资源不能进构造期，只能逐字段赋值（调用点两行）。
struct DdgiHardwareAtlas : IDdgiAtlasFetch
{
    Texture2D<float4> irr;
    Texture2D<float4> dist;
    SamplerState s;
    StructuredBuffer<DdgiProbeData> probes;

    float3 irradiance(float2 uv)
    {
        return irr.SampleLevel(s, uv, 0.0).rgb;
    }
    float2 distanceMeanMeanSq(float2 uv)
    {
        return dist.SampleLevel(s, uv, 0.0).rg;
    }
    DdgiProbeData probe(int index)
    {
        return probes[index];
    }
}

/// 世界位置 `P`（**渲染相对**空间）+ 单位法向 `N` → DDGI 体积给的**辐照度 E**。
///
/// @param P 着色点（渲染相对空间，与 G-buffer 同源）。函数内部平移到 **RT 原点空间**再查体积
///          （探针位置与 TLAS 同原点 = 烘焙那枚；`ddgiShift` 就是「渲染原点 − RT 原点」）。
/// @param N 单位法向。既当 wrap shading 的判据，也当辐照度图采样方向（`octEncode(N)`）。
/// @param cameraToSurface 相机→表面的**单位**方向（`normalize(P − eyePos)`），surface bias 的方向。
/// @return 辐照度 E（线性、未除 π）。体积外被钳到边界探针，全探针不可见时返回 0。
float3 ddgiSampleIrradiance(float3 P, float3 N, float3 cameraToSurface)
{
    const RtgiParamsBlock g = readRtgiParams();
    const float3 biasedPRt = P + g.ddgiShift.xyz
        + N * g.ddgiParams.y + cameraToSurface * g.ddgiParams.z;

    DdgiHardwareAtlas fetch;
    fetch.irr = ddgiIrradianceAtlas;
    fetch.dist = ddgiDistanceAtlas;
    fetch.s = ddgiAtlasSampler;
    fetch.probes = ddgiProbeData;
    return ddgiSampleIrradianceAt(biasedPRt, N, fetch);
}

/// DDGI 体积是否可消费（= `giSource = ddgi` 且探针数据在场）。
/// 与 `rtgiVolumeFieldReady()` 同一形态：门位住 scene data，读取面只此一份。
bool ddgiVolumeReady()
{
    return readRtgiParams().ddgiParams.x > 0.5;
}
