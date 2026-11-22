#version 450
// 纯色三角形：颜色走 push constant。
// 于是「界面→引擎」命令队列改色后，下一次读回锚点能真的数到新颜色——
// 这是命令路径的端到端证据，不只是「队列长度对得上」。
// 只用纯原色 (0/1 分量)：0.0→0、1.0→255 在 UNORM 与 sRGB 两种编码下都精确，
// 所以读回侧的逐字节计数不依赖格式的传递函数。

layout(location = 0) out vec4 outColor;

layout(push_constant) uniform TriColor
{
    vec4 color;
}
pc;

void main()
{
    outColor = pc.color;
}
