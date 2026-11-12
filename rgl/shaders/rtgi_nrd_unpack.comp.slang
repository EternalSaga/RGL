// rtgi_nrd_unpack.comp.slang —— NRD 形状去噪尾的**出口 unpack pass**（第一刀，恒等拷贝）。
//
// ## 这一刀回答的问题
//
// 与 `rtgi_nrd_pack.comp.slang` 是同一条锚的两端：**把 à-trous 的输出换成一张 NRD 形状的图，
// 下游读它，画面该不该逐位不变。** 本 pass 今天做的事就是**逐字节拷贝**
// `rtgi_diffuse` → `rtgi_nrd_diffuse`，一个算术都不加。
//
// ## 🔴 这是**恒等**锚点，今天不许偷偷改值
//
// 本文件的正确性判据只有一条：输出与输入**逐位相同**。任何"顺手加的一点东西"——
// 乘个 albedo、钳个下限、把 `.w` 从 1 改成 0.5、把 rgb 走一遍 `nrdToOutgoing`——都会把下一步
// 那条「不接滤波时逐位不变」的验收判据变成**恒真**（它对错的实现也会红，但对"我改了值"这件事
// 完全不敏感，因为红与绿都只反映我改了多少）。所以：
//  · 改本文件 = 同时改那条锚的含义，先想清楚要它判什么；
//  · demodulation（出射 radiance → 本链的入射 L，`rtgi_nrd_shape.slang::nrdToIncident`）
//    与通道重组是**接真 NRD 那一刀**的活，届时它有自己的判据（对 GT 的能量读数），
//    不复用今天这条恒等锚。
//
// ## 为什么恒等也要一条 pass（而不是等接 NRD 时再写）
//
// 与 pack 同一条理由：unpack 侧的公式一旦散进 à-trous 的最后一级或消费者
// （`rtgi.slang::rtgiIrradiance` 的 binding 52），"哪一侧做的换算"就没有单一落点，
// 而 NRD 的 demodulate 恰好是**必须**只在出口做一次的那类操作（做两次 = 除两次 albedo，
// 症状是能量随材质颜色漂，画面"能动"）。先把出口钉成一个文件，再往里加公式。
//
// ## 数据产品：仍是入射辐亮度 L，π 不在此处
//
// 🔴 本文件**永远不许出现 π**（同 pack 那条契约）：输入 `rtgi_diffuse` 是 à-trous 第 3 轮输出
// 的入射 L，输出 `rtgi_nrd_diffuse` 还是同一个量、同一个单位。π 的唯一乘处 = 消费者
// `rtgi.slang::rtgiIrradiance`。
//
// `.w` 原样带过（à-trous 写的是 1 = "有表面样本"，天空 texel 是 0）。**不**在这里把它改成
// hitDist / confidence 之类的 NRD 语义：那张图是本链的产物，不是 NRD 的输入图，通道语义跟着
// 生产者走；要 NRD 形状的出口，走 pack 那张。
//
// ## 绑定面（本 pass 不 import scene，0/1 两段号自由）
//
//   0 = `rtgi_diffuse`（半分辨率入射 L，RGBA16F，SAMPLED_IMAGE）
//   1 = `RWTexture2D<float4>` 输出 `rtgi_nrd_diffuse`（同尺寸同格式，STORAGE usage）
//
// 尺寸 = à-trous 第 3 轮的输出尺寸（半分辨率），越界守卫吃同一对 `halfW/halfH`。
//
// ## 确定性
//
// 输入只有 push（尺寸）与纹理内容，无时钟、无随机设备、无 sampler、无跨帧读取。

/// push constant（compute-push 反射管线提取，C++ 侧 = compute_push_types_generated 同名 struct）。
/// 布局 = 4 个 4B 槽、零 padding；尺寸契约单一落点 = `rgl_reflect_compute_push` 生成物。
/// ⚠ 与 `RtgiNrdPackPush` **同形**（同四格、同 16B）：两枚是同一对尺寸的两端，同形是刻意的，
/// 但**互抄仍要各按自己的字段名填**（照 `tests/test_compute_push_layout.cppm` 的钉法）。
struct RtgiNrdUnpackPush
{
    uint  halfW;  // 输出图宽 = dispatch 覆盖的像素宽（越界守卫）
    uint  halfH;  // 输出图高
    uint  pad0;   // 保留（16B 布局占位；接 demodulation 时这里是第一格）
    uint  pad1;   // 保留
};

[[vk::binding(0, 0)]] Texture2D<float4> g_diffuse;
[[vk::binding(1, 0)]] RWTexture2D<float4> g_out;

[[vk::push_constant]] RtgiNrdUnpackPush push;

[shader("compute")]
[numthreads(8, 8, 1)]  // 与图侧装饰器申报的 RgComputeDesc::workgroup 逐字一致（同链上其余 pass）
void main(uint3 tid : SV_DispatchThreadID)
{
    // 边界：dispatch 组数按 ceil(half/8)，非整除时尾部线程越界。**必须**早退（越界写 storage
    // image 是内存破坏）。同 pack / atrous / upsample 那条。
    if (tid.x >= push.halfW || tid.y >= push.halfH)
        return;

    // 逐字节拷贝：四格全带（含 `.w`），不做任何归一化/钳位/通道交换。见文件头 🔴「恒等锚点」。
    g_out[tid.xy] = g_diffuse.Load(int3(tid.xy, 0));
}
