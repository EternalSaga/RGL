// specular_atlas_fill.comp.slang —— [测试专用] C2c-3 镜面 atlas 盒式/预滤波 GPU 探针的填图 shader。
//
// mode 0 = 常量 rgb；mode 1 = float4(x, y, layer, 1)；mode 2 = 按 cube 探针号
// (`layer / 6 + 1`, 0, 0, 1)，用于验 TextureCubeArray 的 cube 层号索引。
[[vk::binding(0, 0)]] RWTexture2DArray<float4> g_dst;

struct FillPush
{
    uint faceSize;
    uint mode;
    float r;
    float g;
    float b;
};
[[vk::push_constant]] FillPush push;

[numthreads(8, 8, 1)]
void main(uint3 gid : SV_DispatchThreadID)
{
    if (gid.x >= push.faceSize || gid.y >= push.faceSize)
        return;
    float4 v;
    if (push.mode == 0u)
        v = float4(push.r, push.g, push.b, 1.0);
    else if (push.mode == 1u)
        v = float4(float(gid.x), float(gid.y), float(gid.z), 1.0);
    else
        v = float4(float(gid.z / 6u + 1u), 0.0, 0.0, 1.0);
    g_dst[uint3(gid.x, gid.y, gid.z)] = v;
}
