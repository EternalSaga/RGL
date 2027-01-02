// di_tile_cull.comp.slang —— 光栅直接光 Tiled 光源剔除（docs/raster_di_plan.md 阶段 1 批 1B-1）。
//
// 每 workgroup = 1 个 16×16 tile（8×8 线程并行）：从共享 Hi-Z mip 4 的 `.y = maxDepth` 取
// tile 深度上界，用 `skyInvVP` 反投影四角构造 tile 视锥（4 个过相机原点的侧面法线 +
// centerDir + farDist），再两趟遍历灯数组把命中灯紧凑写进 `di_tile_lights` storage buffer
// （头部 4 字 + 每 tile 64 字 = slot0 count + 63 槽灯下标）。
//
// 数学定义与 kdx/base/render_math/di_tile_math.cppm **同一式**（CPU 参考是单测锚，两侧必须同步改）：
//   - `s_planes[k] = normalize(cross(r_k, r_{k+1}))`，`dot(n, centerDir) < 0` 时取反；
//   - 球-视锥相交 = 4 个侧面 `dot(rel, plane) >= -range` + 沿 `centerDir` 的
//     `[-range, farDist + range]` 区间（零假阴性：透明物体在相机与不透明深度之间不漏灯）。
//
// ## 第一趟 = 定向光（永不挤掉）
// `gl.params.y < 0.5 && dot(gl.color.rgb, gl.color.rgb) > 0`：不受视锥/远平面裁剪，保证
// 每 tile 至少含全部有效定向光。第二趟 = 点光（`params.y >= 0.5 && params.x > 0 && 有色`
// 才做 6 个不等式测试）。
//
// ## 绑定面
//   0 = g_hiZ（共享 Hi-Z 金字塔，Load mip 4 的 `.y = maxDepth`）
//   1 = g_diTileOut（`di_tile_lights` RWStructuredBuffer<DiTileWord>，只写）
//  22 = sceneHeader（import scene 带出：worldFromDepth / readSceneEyePos）
//  24 = lightArray（import lights 带出：readLightCount / readGpuLight）
//  81 = diTileLightBuffer（import lights 带出；本 pass 不读，声明面随 import 带出）

import scene;
import lights;

struct DiTileCullPush
{
    uint2 fullExtent;      // 渲染网格尺寸（像素）
    uint2 tileCount;       // tile 网格尺寸（ceil(fullExtent / 16)）
    uint2 hiZMip4Extent;   // 共享 Hi-Z mip 4 尺寸（Load 的 clamp 上界）
};

[[vk::push_constant]] DiTileCullPush push;

[[vk::binding(0, 0)]] Texture2D<float2> g_hiZ;
[[vk::binding(1, 0)]] RWStructuredBuffer<DiTileWord> g_diTileOut;

groupshared float3 s_planes[4];
groupshared float3 s_centerDir;
groupshared float s_farDist;
groupshared uint s_count;
groupshared uint s_indices[63];

[numthreads(8, 8, 1)]
void main(uint3 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    const uint2 tile = groupId.xy;
    if (tile.x >= push.tileCount.x || tile.y >= push.tileCount.y)
        return;

    if (groupIndex == 0u)
    {
        s_count = 0u;
        const float2 full = float2(push.fullExtent);
        const float2 uvMin = float2(float(tile.x * 16u), float(tile.y * 16u)) / full;
        const float2 uvMax = min(float2(float((tile.x + 1u) * 16u), float((tile.y + 1u) * 16u)),
            full) / full;
        const float3 eye = readSceneEyePos();
        const float3 r00 = normalize(worldFromDepth(float2(uvMin.x, uvMin.y), 0.5) - eye);
        const float3 r10 = normalize(worldFromDepth(float2(uvMax.x, uvMin.y), 0.5) - eye);
        const float3 r11 = normalize(worldFromDepth(float2(uvMax.x, uvMax.y), 0.5) - eye);
        const float3 r01 = normalize(worldFromDepth(float2(uvMin.x, uvMax.y), 0.5) - eye);

        const float3 centerDir = normalize(r00 + r10 + r11 + r01);
        s_centerDir = centerDir;
        const float3 rays[4] = { r00, r10, r11, r01 };
        for (uint k = 0u; k < 4u; ++k)
        {
            float3 n = normalize(cross(rays[k], rays[(k + 1u) & 3u]));
            if (dot(n, centerDir) < 0.0)
                n = -n;
            s_planes[k] = n;
        }

        // Hi-Z mip 4 覆盖 16×16（对齐 tile）；NPOT 尾格 clamp 到最后一格（Hi-Z NPOT 3×3
        // 保守归约已包含边缘像素）。
        const int2 mipCoord = min(int2(tile), int2(push.hiZMip4Extent) - int2(1, 1));
        const float maxDepth = g_hiZ.Load(int3(mipCoord, 4)).y;
        if (maxDepth >= 0.9999)
        {
            s_farDist = 1e30;
        }
        else
        {
            float far = dot(worldFromDepth(float2(uvMin.x, uvMin.y), maxDepth) - eye, centerDir);
            far = max(far,
                dot(worldFromDepth(float2(uvMax.x, uvMin.y), maxDepth) - eye, centerDir));
            far = max(far,
                dot(worldFromDepth(float2(uvMax.x, uvMax.y), maxDepth) - eye, centerDir));
            far = max(far,
                dot(worldFromDepth(float2(uvMin.x, uvMax.y), maxDepth) - eye, centerDir));
            s_farDist = far;
        }

        if (tile.x == 0u && tile.y == 0u)
        {
            g_diTileOut[0].packed = 1u;
            g_diTileOut[1].packed = push.tileCount.x;
            g_diTileOut[2].packed = push.tileCount.y;
            g_diTileOut[3].packed = kDiTileStride;
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const uint lightCount = readLightCount();
    // 第一趟：定向光永不被挤掉（不受视锥/远平面裁剪）。
    for (uint i = groupIndex; i < lightCount; i += 64u)
    {
        GpuLight gl = readGpuLight(i);
        if (gl.params.y < 0.5 && dot(gl.color.rgb, gl.color.rgb) > 0.0)
        {
            uint slot;
            InterlockedAdd(s_count, 1u, slot);
            if (slot < kDiTileMaxLights)
                s_indices[slot] = i;
        }
    }

    GroupMemoryBarrierWithGroupSync();

    // 第二趟：点光视锥 + 远平面保守剔除。
    const float3 eyePos = readSceneEyePos();
    for (uint i = groupIndex; i < lightCount; i += 64u)
    {
        GpuLight gl = readGpuLight(i);
        if (gl.params.y >= 0.5 && gl.params.x > 0.0 && dot(gl.color.rgb, gl.color.rgb) > 0.0)
        {
            const float3 rel = gl.position.xyz - eyePos;
            const float range = gl.params.x;
            bool hit = true;
            for (uint k = 0u; k < 4u; ++k)
                hit = hit && dot(rel, s_planes[k]) >= -range;
            const float along = dot(rel, s_centerDir);
            hit = hit && along >= -range && along <= s_farDist + range;
            if (hit)
            {
                uint slot;
                InterlockedAdd(s_count, 1u, slot);
                if (slot < kDiTileMaxLights)
                    s_indices[slot] = i;
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const uint finalCount = min(s_count, kDiTileMaxLights);
    // 确定性排序：InterlockedAdd 的落槽顺序随线程调度漂移，不排序会让同一场景两次独立进程
    // 的 tile 灯下标序不同（D11 逐位确定性）并让 tile 循环里的浮点累加次序漂移（D4 零 ULP）。
    // groupIndex == 0 在 63 槽上限内做插入排序；随后屏障保证全组读到已排序结果。
    if (groupIndex == 0u)
    {
        for (uint a = 1u; a < finalCount; ++a)
        {
            const uint key = s_indices[a];
            int b = int(a) - 1;
            while (b >= 0 && s_indices[b] > key)
            {
                s_indices[b + 1] = s_indices[b];
                --b;
            }
            s_indices[b + 1] = key;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    const uint base = kDiTileHeaderWords
        + (tile.y * push.tileCount.x + tile.x) * kDiTileStride;
    if (groupIndex == 0u)
        g_diTileOut[base].packed = finalCount;
    if (groupIndex < finalCount)
        g_diTileOut[base + 1u + groupIndex].packed = s_indices[groupIndex];
}
