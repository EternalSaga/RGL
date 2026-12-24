// specular_cube_write.comp.slang —— [测试专用] C2c-0 TextureCubeArray 可行性探针的写侧
//
// 把一张 cube-compatible 2D 数组图（12 层 = 2 探针 × 6 面，3 个 mip）经
// `RWTexture2DArray<float4>` 逐 mip 写入可精确编码的小整数（RGBA16F 对 <= 33 的整数精确）：
//   R = probe（layer / 6）
//   G = face （layer % 6，0..5 = Vulkan cube 层序 +X,−X,+Y,−Y,+Z,−Z）
//   B = mip * 16 + x
//   A = y
// `faceSize = max(1, baseFaceSize >> mip)`（本探针 baseFaceSize = 8 → 8/4/2）。
//
// 视图由宿主给：每个 mip 一个 e2DArray storage 视图（baseMip = m, levelCount = 1,
// baseLayer = 0, layerCount = 12, layout General），所以 storage 视图本身不选 mip；
// `push.mip` 只用于编码与 faceSize。宿主把每个 mip 的 shader object 绑到各自 describe 槽。
//
// push data（24B，scalar layout）：
//   @0  mip         u32
//   @4  baseFaceSize u32（mip0 边长，宿主传 8）
//   @8  pad0        u32（0；凑满 pushData 24B，descriptor heap 下 pushDataEXT 可传整块）
//   @12 pad1        u32
//   @16 pad2        u32
//   @20 pad3        u32
//
// 本文件只新增、不进引擎 SPV 面；产物在 build/tests/generated_shaders/。

[[vk::binding(0, 0)]] RWTexture2DArray<float4> g_dst;

struct CubeWritePush
{
    uint mip;
    uint baseFaceSize;
    uint pad0;
    uint pad1;
    uint pad2;
    uint pad3;
};
[[vk::push_constant]] CubeWritePush push;

[numthreads(8, 8, 1)]
void main(uint3 gid : SV_DispatchThreadID)
{
    const uint mip = push.mip;
    const uint faceSize = max(1u, push.baseFaceSize >> mip);
    if (gid.x >= faceSize || gid.y >= faceSize || gid.z >= 12u)
        return;
    const uint layer = gid.z;
    const uint probe = layer / 6u;
    const uint face = layer % 6u;
    g_dst[uint3(gid.x, gid.y, layer)] =
        float4(float(probe), float(face), float(mip * 16u + gid.x), float(gid.y));
}
