#version 450
// 阳性锚点用三角形：顶点写死在 NDC，占 [0,1]x[-1,1] 的 1/8 面积（闭式期望用）。
// gl_VertexIndex 选顶点 ⟹ 不需要顶点缓冲。故意不留任何 varying：接口越少越不会错。
// 注意 Vulkan NDC 的 y 轴朝下；对面积占比无影响，锚点按同一张顶点表算闭式期望。

void main()
{
    vec2 p;
    if (gl_VertexIndex == 0)      p = vec2(-0.5, -0.5);
    else if (gl_VertexIndex == 1) p = vec2( 0.5, -0.5);
    else                          p = vec2( 0.0,  0.5);

    gl_Position = vec4(p, 0.0, 1.0);
}
