// rtgi_nrd_unpack.comp.slang —— NRD 形状去噪尾的**出口 unpack pass**（第一刀恒等拷贝，P2a 第 2 步
// 起在分通道档做**重建出射**）。
//
// ## 两档语义（一枚 push 位 `splitTail` 单点选择，两枚旗标的互斥由装配前置保证）
//
//   · `splitTail == 0`（门关 / 出厂 / 外部臂用另一条 unpack）= **逐字节恒等拷贝**
//     `rtgi_diffuse` → `rtgi_nrd_diffuse`，一个算术都不加。这条锚的含义见下面「恒等锚点」那节，
//     它没变、也不许变（三档逐位不变的验收就挂在它身上）。
//   · `splitTail == 1`（P2a 自研尾分通道档）= 把 **diffuse 那一路**的 demod 乘回材质、合成一条
//     **出射** radiance：
//
//         out = diffuseDemod · albedo·(1 − metallic)      // 2026-11-20 灰蒙刀起：只有这一项
//
//     这一项的乘子与 `rtgi_nrd_external_unpack.comp.slang` 逐字同口径（同一个 `diffuseScale`、
//     同一处**块左上**全分辨率材质取点）。那条外部臂**仍然**带镜面项（它重建的是 NRD 的 YCoCg
//     输出，是另一条臂，本刀不碰）；本臂两路曾经在这里相加，为什么不再相加 →
//     下面「一个光瓣一个估计器」那节。
//
// 🔴 **为什么出口必须重建"出射"**：自研 ReSTIR 尾是出射口径 —— 消费者 `light.frag` 的
//   `readRtgiFinalBrdf()` 把 `rtgi_diffuse_full` **直接加**，不再乘任何材质（`restir_resolve`
//   文件头那节记着这次换口径）。所以本 pass 若在拆档里直接把 demod 写出去，等于**少乘一次
//   albedo**（金属面直接变黑），而画面照动、VVL 照静默、既有判据一条都不红 —— 这正是
//   `docs/denoiser_replay_plan.md` §4「先对齐口径」那条点名的失败形态。
// ⚠ 反过来也不许多乘：本 pass **不许**出现 π（下面「π 不在此处」那节仍然成立）。重建式里现在只剩
//   `albedo·(1−metallic)` 一个乘子（镜面项的 `F0` 随下面「一个光瓣一个估计器」那节一起摘了），而
//   `Λ = NdotL/π` 那个 π 本来就住在 resolve 写进来的 demod 里 —— 在这里再补一次 π = 亮 π 倍。
//   判据 = 一帧 sanity 的 `mean_luma` ±10%（读数与口径
//   → `docs/denoiser_replay_plan.md` §4 验收那节）。
//
// ## 🔴 一个光瓣一个估计器（2026-11-20「干面灰蒙」刀：GI 的镜面项不再上屏）
//
// 症状 = 用户报中部干鹅卵石地板（`pavement_dry`，14–26 m）蒙着一层灰。归因批（六臂 × 六区域，
// 全表与 crops → `/home/robin/program/noisefix/grey/attribution.md`）量到往那块屏幕灌亮度、同时
// 把对比度抹平的路子有两条、量级同一档：**GI 镜面路**（拔掉它 ⟹ dry_mid 亮度 −14.0%、5×5 高通
// 能量 +24.4%、32px 块 std +8.4%；远处更强 −20.0% / +31.1%）与 **IBL 环境镜面**（−9.8% /
// +14.5%）。**这两条在估计同一份天空**：IBL 那一路已经按 GGX 卷积 + Fresnel 交过一次环境镜面，
// `restir_gi` 的 specular 那一路只是同一个光瓣的**第二个**蒙特卡洛估计器。两份估计各带自己的噪声
// 与视角相关偏差，相加得到的不是"更准的高光"，是"同一个光瓣算了两遍、其中一遍没有锐度"——
// 命中的表面近白（bistro 的墙与地面 albedo 高）⟹ 原先那个 `max(F0, 0.01)` 乘子几乎不衰减它，
// 于是半分辨率重建 + à-trous 抹平过的能量整片糊在干面上 = 一层**灰白纱**。
// 原则就一条：**一个光瓣只留一个估计器**。镜面这个光瓣归 IBL（将来 SSR 打开后 = IBL + SSR），
// GI 尾只交 diffuse。
//
// 与既有美术定案同向：`pbr.slang` 的植被**环境**镜面早已显式置 0（"掠射天空镜像 = 油亮湿感"
// 那次探针定案），而 ReSTIR 的 GI 镜面把这份高光偷偷加了回来 —— 本刀之后灌木区亮度 −30.2%
// （归因表 P2 行）是**预期**、与那条定案一致，不是回归。湿带的反射本来就由 IBL 提供（P2 臂下
// 湿带只动 −0.75%：那里 GI 镜面占比只有 1.6 个百分点）；SSR 打开后由 IBL + SSR 提供。
//
// ⚠ **本刀只摘出口，不动图拓扑**：spec 那条链（`restir_resolve` 的 `g_out2` → pack → temporal
//   （四张 `_spec` 历史）→ spec à-trous → `rtgi_wet_spec_filter` → `rtgi_diffuse_spec`）照旧在
//   图里跑，而它的输出今天**没人消费**了（原先只有本 pass 的 `g_specular` 读它）。这是一笔已知
//   可回收的 GPU 开销（spec 那一路在尾里占约三分之一条 pass，量级 0.1–0.2 ms；**本刀未量**，
//   这句不是读数）。下一刀要摘就在装配层按 `splitTailArm` 把那条链排掉，并同步
//   `tests/test_compute_bindings.cppm` 的绑定面计数与 `tests/test_render_graph.cppm` 的门控边数
//   —— 别顺手在这里摘：图拓扑与三枚逐位截图锚的对应关系要单独一次收账才说得清。
//
// ## 🔴 恒等锚点（门关档）今天仍然成立
//
// `splitTail == 0` 那一支的判据仍是**输出与输入逐位相同**（2026-11-20 灰蒙刀**一个字都没动**这一
// 支：三枚锚里门关 `93be0118…` 与 legacy `7dc038e7…` 两次独立进程逐位命中 = 验收）。上面那些重建式
// 门关档**一次都不进**。任何把重建式挪到门外、或让门关档也读到新绑定的改法，都会把
// 「不接滤波时逐位不变」这条验收变成恒真 —— 机器判据 = `tests/test_compute_bindings.cppm` 的
// 绑定面计数 + `tests/test_render_graph.cppm` 的 `rtgi.nrd_split_tail 的门控`（门关档没有那三条
// 新输入边）+ 同臂三档的逐位 regress。
//
// ## 分通道档的 specular 输入 = à-trous 第二路末轮输出（`rtgi_diffuse_spec`）
//
// 🔴 **2026-11-20 灰蒙刀起：本 pass 对它的读取次数 = 0（两档都不读）**，声明留着只为让 mapping
// 表闭合（见下面绑定面那节）。这一节记的是它**曾经**是什么、以及那条链今天为什么还在图里跑 ——
// 摘链是下一刀的事，判据与口径都写在上面「一个光瓣一个估计器」那节的 ⚠ 里。
//
// 曾经（P2a 第 2 步 + P2b，本刀前）：`g_specular` 读的是 specular 那一路走完 **à-trous 空间滤波**的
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
// 写 demod 时带进来的，本 pass 只乘材质那一项）—— 两档的口径不同**是刻意的**，因为分通道档的
// 输入已经不是入射 L 而是"不含材质的 Λ·L"，同域出口只能是出射。口径切换点只有这一处。
//
// `.w`：两档都**原样带过** `rtgi_diffuse.w`（à-trous 写 1 = 有表面样本、天空 texel 是 0）。
// 分通道档不拿它装第二个语义（hitDist / confidence 各有自己的图），有效位语义跟着生产者走。
//
// ## 绑定面（本 pass 不 import scene，0..4 段号自由）
//
//   0 = `rtgi_diffuse`（半分辨率，RGBA16F，SAMPLED_IMAGE；门关 = 入射 L，门开 = diffuseDemod）
//   1 = `RWTexture2D<float4>` 输出 `rtgi_nrd_diffuse`（同尺寸同格式，STORAGE usage）
//   2 = `rtgi_diffuse_spec`（半分辨率 signal 格式，**specular 空间滤波输出**；门关档**别名**到
//       `rtgi_diffuse` 的采样槽；2026-11-20 灰蒙刀起**两档都不读**，声明留着只为 mapping 闭合）
//   3 = `gbuffer_albedo`（全分辨率 RGBA，取**块左上**纹素；门关档同上，别名到 g_diffuse）
//   4 = `gbuffer_metalrough`（全分辨率 RGBA，`.r = metallic`；同上）
//
// 🔴 2/3/4 三条**无条件声明**（SPV 里恒有这三条 binding，mapping 必须覆盖），读不读由
//   `push.splitTail` 决定 —— 与 `restir_resolve` 的 binding 15/16、à-trous 的 `g_len` 同一手法。
//   别名的三条全指 `g_diffuse` 自己那张采样槽：读它 = 读到入射 L，但因为整支 `if` 不进，
//   别名的唯一用途是让 mapping 表闭合。
//   ⚠ 号位一个都不许动：删掉 binding 2 的声明 = 接口表从 5 条变 4 条 = 图侧那条 `rtgi_diffuse_spec`
//     输入边与烘出来的 mapping 对不上（启动期抛，属"响亮"那一类，但那是**摘链**那一刀该一起做的事，
//     见上面「一个光瓣一个估计器」的 ⚠）。本刀只让"读"消失，声明面逐字不变。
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
    ///   领哪三枚槽、本格决定读不读它们 —— 2026-11-20 灰蒙刀起 `g_specular` 那条**两档都不读**，
    ///   但**边与槽照旧**，见文件头绑定面那节的 ⚠）：**档**与**边**与**描述符**必须同真同假，各判一次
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

    // ── 分通道档：把 diffuse 那一路的 demod 乘回材质，得一条出射 radiance ──
    // 材质取**块左上**全分辨率纹素（`rtgiSignalFullPix`，倍数唯一主人 = rtgi_signal_grid.slang），
    // 取点与夹边逐字同 `rtgi_nrd_external_unpack`；**式子不再相同**（那边两路相加，本臂只剩 diffuse
    // 一项，理由见文件头「一个光瓣一个估计器」那节）。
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

    const float3 diffuseDemod = max(sample.rgb, float3(0.0, 0.0, 0.0));
    // 🔴 **唯一决定点**（2026-11-20「干面灰蒙」刀，理由见文件头同名那节）：交付臂的出射**只有
    //   diffuse 这一项** —— 一个光瓣一个估计器，镜面那个光瓣归 IBL（SSR 打开后 = IBL + SSR），
    //   本 pass 不再读 `g_specular`（声明留着不删：删它 = 接口表少一条 = 动绑定面，那是摘链
    //   那一刀的事）。把镜面加回来必须在本行右边加第二项 ⟹ 变异 M1 让
    //   `tests/test_restir_gi.cppm` 的「unpack 交付支」三条计数当场红（红线声明在那条用例头部）。
    //   ⚠ 本行仍是**没有** π、也**没有**第二次 albedo（上面那两条 🔴 的同一条理由）；`.w` 语义、
    //   diffuse 项、门关档那一支都不因本刀改变一个字节。
    const float3 outgoing = diffuseDemod * diffuseScale;
    // `.w` 原样带过（有效位跟着生产者走，见文件头那节）。
    g_out[tid.xy] = float4(max(outgoing, float3(0.0, 0.0, 0.0)), sample.w);
}
