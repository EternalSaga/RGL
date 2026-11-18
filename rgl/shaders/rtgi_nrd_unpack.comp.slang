// rtgi_nrd_unpack.comp.slang —— NRD 形状去噪尾的**出口 unpack pass**（第一刀恒等拷贝，P2a 第 2 步
// 起在分通道档做**重建出射**）。
//
// ## 两档语义（一枚 push 位 `splitTail` 单点选择，两枚旗标的互斥由装配前置保证）
//
//   · `splitTail == 0`（门关 / 出厂 / 外部臂用另一条 unpack）= **逐字节恒等拷贝**
//     `rtgi_diffuse` → `rtgi_nrd_diffuse`，一个算术都不加。这条锚的含义见下面「恒等锚点」那节，
//     它没变、也不许变（三档逐位不变的验收就挂在它身上）。
//   · `splitTail == 1`（P2a 自研尾分通道档）= 把两路 **demod** 信号乘回材质、合成一条**出射**
//     radiance：
//
//         out = diffuseDemod · albedo·(1 − metallic) + specularDemod · max(F0, 0.01)
//
//     式子与 `rtgi_nrd_external_unpack.comp.slang` 逐字同口径（同一个 `diffuseScale`、同一个
//     `max(F0, 0.01)` 兜底、同一处**块左上**全分辨率材质取点），差别只在来源：那边两路来自 NRD
//     的 YCoCg 输出，这边来自本链（diffuse 走 à-trous 输出、specular 见下面那条 ⚠）。
//
// 🔴 **为什么出口必须重建"出射"**：自研 ReSTIR 尾是出射口径 —— 消费者 `light.frag` 的
//   `readRtgiFinalBrdf()` 把 `rtgi_diffuse_full` **直接加**，不再乘任何材质（`restir_resolve`
//   文件头那节记着这次换口径）。所以本 pass 若在拆档里直接把 demod 写出去，等于**少乘一次
//   albedo**（金属面直接变黑），而画面照动、VVL 照静默、既有判据一条都不红 —— 这正是
//   `docs/denoiser_replay_plan.md` §4「先对齐口径」那条点名的失败形态。
// ⚠ 反过来也不许多乘：本 pass **不许**出现 π（下面「π 不在此处」那节仍然成立）。重建式里只有
//   `albedo·(1−metallic)` 与 `F0` 两个乘子，而 `Λ = NdotL/π` 那个 π 本来就住在 resolve 写进来的
//   demod 里 —— 在这里再补一次 π = 亮 π 倍。判据 = 一帧 sanity 的 `mean_luma` ±10%（读数与口径
//   → `docs/denoiser_replay_plan.md` §4 验收那节）。
//
// ## 🔴 恒等锚点（门关档）今天仍然成立
//
// `splitTail == 0` 那一支的判据仍是**输出与输入逐位相同**。上面那三行重建式全部住在 `if` 里，
// 门关档**一次都不进**。任何把重建式挪到门外、或让门关档也读到新绑定的改法，都会把
// 「不接滤波时逐位不变」这条验收变成恒真 —— 机器判据 = `tests/test_compute_bindings.cppm` 的
// 绑定面计数 + `tests/test_render_graph.cppm` 的 `rtgi.nrd_split_tail 的门控`（门关档没有那三条
// 新输入边）+ 同臂三档的逐位 regress。
//
// ## 分通道档的 specular 输入 = à-trous 第二路末轮输出（`rtgi_diffuse_spec`）
//
// 已接（P2a 第 2 步 + P2b）：`g_specular` 读的是 specular 那一路走完 **à-trous 空间滤波**的
// 输出，不再是 `rtgi_fixed2` 原件。P2b 起 spec 那一路有**自己的四张跨帧历史**
// （`rtgi_nrd_hist*_spec`）；P3 起它的慢历史帽有**自己的** `confidence_extra_spec`（默认 0）与
// **自己的深度判据**（视角相关，见 `rtgi_nrd_temporal` 的三分支）——P2a 那条"spec 没有跨帧历史、
// 读数只能当噪声上界"的已知边界**已作废**。两路共享 guides 与同一份几何置信度，滤波核/step
// 逐轮相同；方差在 P2b 起也按路各一张（`rtgi_fixed_variance_spec`），不再是"同一份"。
//
// ## 数据产品：门关档 = 入射 L；分通道档 = 出射 radiance
//
// 🔴 本文件**永远不许出现 π**：门关档的输入 `rtgi_diffuse` 是 à-trous 第 3 轮输出的入射 L，
// 输出还是同一个量、同一个单位，π 的唯一乘处 = 消费者 `rtgi.slang::rtgiIrradiance`。
// 分通道档的产物是**出射** radiance（`BRDF·L`，含 `Λ = NdotL/π` 那个 π，但那个 π 是 resolve
// 写 demod 时带进来的，本 pass 只乘材质两项）—— 两档的口径不同**是刻意的**，因为分通道档的
// 输入已经不是入射 L 而是"不含材质的 Λ·L"，同域出口只能是出射。口径切换点只有这一处。
//
// `.w`：两档都**原样带过** `rtgi_diffuse.w`（à-trous 写 1 = 有表面样本、天空 texel 是 0）。
// 分通道档不拿它装第二个语义（hitDist / confidence 各有自己的图），有效位语义跟着生产者走。
//
// ## 绑定面（本 pass 不 import scene，0..4 段号自由）
//
//   0 = `rtgi_diffuse`（半分辨率，RGBA16F，SAMPLED_IMAGE；门关 = 入射 L，门开 = diffuseDemod）
//   1 = `RWTexture2D<float4>` 输出 `rtgi_nrd_diffuse`（同尺寸同格式，STORAGE usage）
//   2 = `rtgi_diffuse_spec`（半分辨率 signal 格式，分通道档的 **specular 空间滤波输出**；
//       门关档**别名**到 `rtgi_diffuse` 的采样槽并**一次都不读**）
//   3 = `gbuffer_albedo`（全分辨率 RGBA，取**块左上**纹素；门关档同上，别名到 g_diffuse）
//   4 = `gbuffer_metalrough`（全分辨率 RGBA，`.r = metallic`；同上）
//
// 🔴 2/3/4 三条**无条件声明**（SPV 里恒有这三条 binding，mapping 必须覆盖），写不读由
//   `push.splitTail` 决定 —— 与 `restir_resolve` 的 binding 15/16、à-trous 的 `g_len` 同一手法。
//   别名的三条全指 `g_diffuse` 自己那张采样槽：读它 = 读到入射 L，但因为整支 `if` 不进，
//   别名的唯一用途是让 mapping 表闭合。
//
// 尺寸 = à-trous 第 3 轮的输出尺寸（半分辨率），越界守卫吃同一对 `halfW/halfH`。
//
// ## 确定性
//
// 输入只有 push（尺寸 + 档位）与纹理内容，无时钟、无随机设备、无 sampler、无跨帧读取。

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// ⚠ 前四格与 `RtgiNrdPackPush` / `RtgiNrdTemporalPush` 那对尺寸**同形**（半尺寸在前、全尺寸在后），
///   但互抄仍要各按自己的字段名填（照 `tests/test_compute_push_layout.cppm` 的钉法）。
///   原来那两格 `pad0`/`pad1` 已升成 `fullW`/`fullH` + `splitTail`：文件头那句"接 demodulation 时
///   这里是第一格"就是本格的来历（P2a 第 2 步），不是"顺手多两格"——重建式要块左上材质，
///   而半→全纹素换算需要全尺寸（越界夹边也用它，逐字同 external_unpack）。
struct RtgiNrdUnpackPush
{
    uint  halfW;  // 输出图宽 = dispatch 覆盖的像素宽（越界守卫）
    uint  halfH;  // 输出图高
    uint  fullW;  // 渲染网格宽（半→全纹素换算 + 材质取点的夹边）
    uint  fullH;  // 渲染网格高
    /// P2a（门 `rtgi.nrd_split_tail`）：1 = 走"重建出射"那一支；0 = **逐字节恒等拷贝**，
    /// 本位不参与那一支的任何算式（表达式与 P2a 之前逐字同）。
    /// 🔴 唯一决定点 = 装配层那条合取 `splitTailArm`（图侧决定挂不挂那三条输入边、节点体决定
    ///   领哪三枚槽、本格决定读不读它们）：**档**与**边**与**描述符**必须同真同假，各判一次
    ///   就是"图边指 A 而描述符指 B"（本仓那条静默错）。
    /// 🔴 本格**不是** `restir_resolve` 的 `splitSpecular`：那一枚是外部臂（它重建的是 NRD 的
    ///   YCoCg 输出，且 `.w` 语义不同）。两枚同时为 1 的形态由装配前置拒启动。
    uint  splitTail;
};

[[vk::binding(0, 0)]] Texture2D<float4> g_diffuse;
[[vk::binding(1, 0)]] RWTexture2D<float4> g_out;
// ── P2a 分通道档那三条（门关档别名 + 不读，见文件头绑定面那节）──
[[vk::binding(2, 0)]] Texture2D<float4> g_specular;
[[vk::binding(3, 0)]] Texture2D<float4> g_albedo;
[[vk::binding(4, 0)]] Texture2D<float4> g_metalrough;

[[vk::push_constant]] RtgiNrdUnpackPush push;

import rtgi_signal_grid;  // 信号网格 ↔ 渲染网格的换算本体（倍数不在本文件写死）

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgComputeDesc::workgroup 逐字一致（同链上其余 pass）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。**必须**早退（越界写 storage
    // image 是内存破坏）。同 pack / atrous / upsample 那条。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    const float4 sample = g_diffuse.Load(int3(tid.xy, 0));
    if (push.splitTail == 0u)
    {
        // 门关档 = 逐字节拷贝：四格全带（含 `.w`），不做任何归一化/钳位/通道交换。
        // 见文件头 🔴「恒等锚点」—— 这一支的形状不许动。
        g_out[tid.xy] = sample;
        return;
    }

    // ── 分通道档：两路 demod 乘回材质，合成一条出射 radiance ──
    // 材质取**块左上**全分辨率纹素（`rtgiSignalFullPix`，倍数唯一主人 = rtgi_signal_grid.slang），
    // 逐字同 `rtgi_nrd_external_unpack`：同一个式子、同一个 clamp、同一个 `min` 夹边。
    // 🔴 为什么在**这里**乘材质而不是留给消费者：消费者那条路（`readRtgiFinalBrdf`）不乘任何
    //   材质，而透传分支（`rtgiDiffuse`）乘的是 `albedo/π` 的**入射**口径 —— 两条路都在场时
    //   "谁来乘"必须有唯一答案，否则就是双乘（本 pass 要抓的那条暗边）。
    // 🔴 与 external_unpack 逐字同一条夹边：`min(块左上, full-1)`。半分辨率是 ceil(full/2)，
    //   所以最后一格理论上可能指到 full 之外（奇数尺寸那一侧）；越界 `Load` 不报错而回一个
    //   不存在的纹素 = 材质凭空变成 0 ⟹ 那一格重建出一个"黑边"，正是本档要抓的反面。
    const int2 gpix = min(rtgiSignalFullPix(int2(tid.xy)),
        int2(int(push.fullW) - 1, int(push.fullH) - 1));
    const float4 albedo4 = g_albedo.Load(int3(gpix, 0));
    const float4 metalrough = g_metalrough.Load(int3(gpix, 0));
    const float3 albedo = max(albedo4.rgb, float3(0.0, 0.0, 0.0));
    const float metallic = saturate(metalrough.r);
    const float3 diffuseScale = albedo * (1.0 - metallic);
    const float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);

    const float4 specularSample = g_specular.Load(int3(tid.xy, 0));
    const float3 diffuseDemod = max(sample.rgb, float3(0.0, 0.0, 0.0));
    const float3 specularDemod = max(specularSample.rgb, float3(0.0, 0.0, 0.0));
    // 🔴 两路各乘各的乘子、**没有** π、也**没有**第二次 albedo（上面那两条 🔴 的同一条理由）。
    const float3 outgoing = diffuseDemod * diffuseScale + specularDemod * max(F0,
        float3(0.01, 0.01, 0.01));
    // `.w` 原样带过（有效位跟着生产者走，见文件头那节）。
    g_out[tid.xy] = float4(max(outgoing, float3(0.0, 0.0, 0.0)), sample.w);
}
