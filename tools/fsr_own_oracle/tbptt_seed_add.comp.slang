// tbptt_seed_add.comp.slang —— dev-only 离线 TBPTT 执行器的**反向种子合成**辅助 shader
// （不进 kdx/shaders、不进反射生成物、不进交付路径）。
//
// ## 为什么需要它
//
// TBPTT 窗口内帧 t 的反向链 seed = dL_t/dout_t（`training_temporal_dloss` 写
// `training_dloss`）+ dL_{t+1}/dprev_out_t（切片 3a `training_temporal_prev_out_finalize`
// 写 `training_prev_out_dgrad`）。生产图当前 K=1 没有消费者把这两枚图像相加；离线执行器
// 用这一枚 16B push 的逐像素线性合成把两条边接起来（scaleA/scaleB 同时服务正锚与
// 符号反/缺项反锚：正常 1/1，忽略 prev-out dgrad 边 1/0，符号反 1/-1）。
//
// 口径：与 `training_temporal_dloss` / `training_temporal_prev_out_finalize` 输出同为
// rgba32_sfloat、输出分辨率、alpha 恒 0（下游 `training_rcas_adjoint` 只读 RGB）。
//
// 绑定面（本地描述符表，不经 compute_bindings_generated；dev-only 由 fixture 用系统
// slangc 按 build/kdx/generated_shaders/shader_recipes.tsv 的 #COMMON flags 编 SPV）：
//   0 = g_a（Texture2D<float4>，sampleRead）
//   1 = g_b（Texture2D<float4>，sampleRead）
//   2 = g_out（RWTexture2D<float4>，storageImageWrite）
// 线程组 16×16×1；dispatch = 输出分辨率网格。

struct TbpttSeedAddPush
{
    uint width;
    uint height;
    float scaleA;
    float scaleB;
};

[[vk::push_constant]] TbpttSeedAddPush push;

[[vk::binding(0, 0)]] Texture2D<float4> g_a;
[[vk::binding(1, 0)]] Texture2D<float4> g_b;
[[vk::binding(2, 0)]] RWTexture2D<float4> g_out;

[shader("compute")]
[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= push.width || dtid.y >= push.height)
        return;
    const int2 pix = int2(dtid.xy);
    const float3 a = g_a.Load(int3(pix, 0)).rgb;
    const float3 b = g_b.Load(int3(pix, 0)).rgb;
    g_out[pix] = float4(push.scaleA * a + push.scaleB * b, 0.0);
}
