// transmission_copy.comp.slang —— 标准透射（P2b）的**背景色副本** compute pass。
//
// ## 这一步回答什么
//
// 透明段（transparent.frag）的 transmission 分支要采「玻璃背后已经打光好的成片」做折射
// 背景。透明段自己正在写 scene_hdr，不能边写边读同一张图（反馈回路、布局也只有一个态），
// 所以在它**之前**插这一条 pass，把 scene_hdr 逐像素 1:1 拷进 transmission_color
// （offscreen、rgba16_sfloat、storage image）。v1 不做模糊/半分辨率/折射位移。
//
// ## 为什么是 compute（与 water v0 同一条裁决）
//
// 输出是 storage image，图侧负责布局转换；节点体只绑 shader object + 填 push + dispatch，
// 不碰图形动态状态。全屏 draw 会多一条 frag 管线、多一份动态状态，换不来任何东西。
//
// ## 绑定面
//
//   0 = scene_hdr（SAMPLED，全分辨率，rgba16_sfloat）
//   1 = 输出 transmission_color（STORAGE，全分辨率，rgba16_sfloat）
//
// 不 import scene：本 pass 不读任何场景参数（viewport 是透明段的事，不是拷贝的事）。
//
// ## 边界
//
// 尾线程越界早退（storage image 越界写是内存破坏，VVL 未必抓到）。像素坐标按 SV_DispatchThreadID
// 与附件 1:1（dispatch = imageExtent，workgroup 8×8×1）。

[[vk::binding(0, 0)]] Texture2D<float4> g_sceneColor;
[[vk::binding(1, 0)]] RWTexture2D<float4> g_transmissionColor;

/// push constant（compute-push 反射管线提取，C++ 侧 =
/// compute_push_types_generated::TransmissionCopyPush）。
/// 16B = 4×4B：两枚尺寸给越界守卫，两枚 pad 保持 16B。
struct TransmissionCopyPush
{
    uint width;
    uint height;
    uint pad0;
    uint pad1;
};

[[vk::push_constant]] TransmissionCopyPush push;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= push.width || tid.y >= push.height)
        return;
    const int2 px = int2(tid.xy);
    g_transmissionColor[px] = g_sceneColor.Load(int3(px, 0));
}
