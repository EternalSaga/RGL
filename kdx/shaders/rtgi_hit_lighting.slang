// rtgi_hit_lighting.slang —— 次级命中面的**漫反射出射辐亮度**（GI 的能量来源，单一真相源）。
//
// 【治的是什么：债-195 根因①的算术本体】
// 实时链与网格烘焙命中几何后，原先把「被命中实例的 baseColorFactor」**直接当辐亮度 L** 喂进
// 估计量（`restir_init.comp.slang` 的 `L = g_colors[idx]`、`rtgi_probe_grid.comp.slang` 同式）。
// 那是一个**常数发射面**近似：它与太阳/环境/灯的强度毫无关系，于是把场景光全部清 0，GI 项
// 仍按白墙全反射给出白天亮度（实测 p50=96.7/99.2、纯黑 0.15%）。本文件把「命中面朝接收点
// 发多少光」换成它物理上该是的东西：
//
//     L_out = albedo/π · E_hit + albedo · ambient
//     E_hit = E_env(N) + Σ_lights color · atten · max(N·L, 0)
//
// 其中 `albedo` 仍是那张逐实例颜色表（baseColorFactor 本来就是 albedo，不是辐亮度），
// `E_env(N)` 由调用方按它手上的天空表示算好传入（烘焙 = 同一批未遮挡天空 SH9 经
// `scene.slang::sh9Irradiance` 卷积；实时链 = 体场未就绪回落时的 scene data irradiance SH ×
// env intensity。W-C3b 起 `restir_init` 在场就绪时改读烘焙体场 F_k 的 E，走
// `rtgi_units::lambertOutgoing(E_field, albedo)`，**不调用本函数**——本函数不负责体场）。
//
// 【为什么必须是共享函数而不是两处各写一遍】
// 两个消费者（ReSTIR init 的逐候选、探针网格烘焙的逐射线）在**同一个估计量**上工作，只要有一
// 处仍按常数发射，另一处修好了也读不出来（一个探针场亮、一个 reservoir 暗 = 两个「看起来对」）。
// 同理 1/π 只住这里（吃 `sh9.slang::kSh9Pi`），不在任何调用点再乘一次。
//
// 【这一版刻意不做的】
//  · 命中面自身的**自发光**：灯罩/彩窗的发光仍只走显示（emissive G-buffer），不进 GI；
//    夜景灯要照亮周围靠的是显式点光（场景 `lights` 数组），不是「任意发光面自动变光源」。
//  · 镜面项：只做 Lambert 漫反射（与旧 baseColor 口径的材质信息量相称）。
//
// 【直接光可见性（2026-12-27）】
// 太阳/灯数组在命中点的直接光**先过一根遮挡射线**再由本函数计入：调用方实现
// `IRtgiLightVisibility`（TLAS 是不透明句柄、不能当函数形参——理由同 `rtgi_hit_path.slang`
// 那一段），本函数只做「哪盏灯、余弦、衰减、被挡则不加」的唯一算式。没有射线能力的地方
// 传 `RtgiLightNoOcclusion`（恒不挡），但两个生产消费者（探针烘焙/ReSTIR init 次级命中）
// 都必须传真实射线实现——否则封闭室内会把太阳/点光当无墙漏进来。
//
// 绑定面：本文件只 import 灯数组契约（binding 24 的载体由消费者负责映射，门关/无灯时
// 调用方传 count = 0 的块或依赖 `readLightCount()` 的 0）。不声明任何自己的 binding。

import lights;  // GpuLight / readLightCount / readGpuLight（灯数组契约的唯一声明点）
import sh9;     // kSh9Pi（π 的唯一声明点，不写裸字面量）
import point_light_model;  // 点光距离衰减唯一实现（与 pbr/DI 同一式）
import scene;   // readRtgiParams（reservedGi0.z = 灯数组无有效非灯具灯时跳过整段灯循环）

/// 命中面直接光的可见性判据（由调用方按自己的 TLAS/绑定面实现；`hitP` 的坐标空间由实现方
/// 与调用方约定：帧内传给 `rtgiHitRadiance` 的 hitP 是「灯位置所在空间」）。
interface IRtgiLightVisibility
{
    /// 从命中点沿 dir 追到 tMax（米）是否被不透明几何/未穿透的 MASK 挡住。
    bool occluded(float3 hitP, float3 dir, float tMax);
    /// 定向光（太阳/方向灯）的遮挡射线远界；调用方按自己的场景远界给。
    float directionalTMax();
}

/// 无遮挡实现（只给无需射线能力的诊断/测试 fallback 用；生产消费者必须传真实 TLAS 实现）。
struct RtgiLightNoOcclusion : IRtgiLightVisibility
{
    bool occluded(float3 hitP, float3 dir, float tMax) { return false; }
    float directionalTMax() { return 1.0e4; }
}

/// 点光阴影射线在到达灯位置前留的末端余量（米；避免命中灯体自身/数值退化）。
static const float kRtgiLightShadowEndMargin = 1.0e-3;

/// 命中面的漫反射出射辐亮度（沿「命中点 → 接收点」方向；Lambert 与出射方向无关）。
///
/// @param diffuseBase   命中面统一派生的漫反射基色（MaterialLobes.diffuseBase；A3c 起不再用 baseColorFactor 猜）
/// @param hitN          命中点几何法向（单位，已翻向射线来向 = 表面朝射线这一侧）
/// @param hitP          命中点世界位置（**与灯位置同一空间**——调用方负责把渲染相对空间 /
///                      RT 原点空间对齐，灯位置由 `writeGpuLight` 写在渲染相对空间）
/// @param fallbackDir   灯数组为空时回落的单灯照射方向（scene 头区 `SceneLight.direction`）
/// @param fallbackColor 回落单灯颜色 × 强度（scene 头区 `SceneLight.color`）
/// @param ambient       场景头区 ambient（无环境贴图时的常值环境项；直接加在出射上，不除 π）
/// @param envIrradiance 命中法向处的环境辐照度 E_env(N)（**已含** intensity；调用方按自己的
///                      天空表示算好。体场就绪时的消费者不走本函数，改走 `lambertOutgoing`）
/// @param visibility    直接光遮挡判据实现（生产消费者 = 真 TLAS 射线；`hitP` 空间由它负责）
/// @return 出射辐亮度（非负的物理量；albedo = 0 或全黑场景 = 0）
float3 rtgiHitRadiance<V : IRtgiLightVisibility>(float3 diffuseBase, float3 hitN, float3 hitP,
    float3 fallbackDir, float3 fallbackColor, float3 ambient, float3 envIrradiance,
    V visibility)
{
    float3 E = envIrradiance;
    const uint n = readLightCount();
    if (n == 0u)
    {
        // 与 `pbr.slang::shadeLights` 的 count=0 回落同一语义：头区单灯（照射方向取反 = 入射）。
        const float3 toLight = -fallbackDir;
        const float ndl = dot(hitN, toLight);
        if (ndl > 0.0 && any(fallbackColor > 0.0)
            && !visibility.occluded(hitP, toLight, visibility.directionalTMax()))
            E += fallbackColor * ndl;
    }
    else
    {
        // 绑定这枚灯数组的消费者（`restir_init`）若已判定数组里没有任何有效非灯具灯
        // （全部槽都是灯具点光或零辐亮度），整段逐灯读取 + 遮挡射线贡献严格为 0 ⟹ 跳过。
        if (readRtgiParams().reservedGi0.z < 0.5)
        {
            for (uint i = 0u; i < n; ++i)
            {
                const GpuLight gl = readGpuLight(i);
                // 自发光图元导出的点光（params.w > 0）：只服务屏幕直射光（前向/DI），不在这里再计一次
                // ——否则会与独立自发光探针场（light.frag / restir_init 的 E_emissive）双计，并让
                // 探针烘焙每命中点逐灯追阴影射线（17 盏 × 8600 探针 × 256 射线直接撞 GPU watchdog）。
                if (gl.params.w > 0.5)
                    continue;
                if (gl.params.y < 0.5)
                {
                    // 定向光：无衰减（方向已是归一化照射方向，取反 = 入射方向）；先查遮挡。
                    const float3 toLight = -gl.direction.xyz;
                    const float ndl = dot(hitN, toLight);
                    if (ndl <= 0.0 || !any(gl.color.rgb > 0.0))
                        continue;
                    if (visibility.occluded(hitP, toLight, visibility.directionalTMax()))
                        continue;
                    E += gl.color.rgb * ndl;
                    continue;
                }
                // 点光：衰减与 `pbr.slang::shadeLights` 同一实现（point_light_model），余弦同式。
                const float3 toLight = gl.position.xyz - hitP;
                const float dist = length(toLight);
                const float atten = pointLightAttenuation(dist, gl.params.x, gl.params.z,
                    gl.params.w > 0.5);
                if (atten <= 0.0 || !any(gl.color.rgb > 0.0))
                    continue;
                const float3 dirToLight = toLight / max(dist, 1e-4);
                const float ndl = dot(hitN, dirToLight);
                if (ndl <= 0.0)
                    continue;
                const float tMax = max(dist - kRtgiLightShadowEndMargin, 0.0);
                if (visibility.occluded(hitP, dirToLight, tMax))
                    continue;
                E += gl.color.rgb * atten * ndl;
            }
        }
    }
    return diffuseBase * (E / kSh9Pi + ambient);
}

/// 「命中面直接光灯数组无有效非灯具灯」时的闭式（`reservedGi0.z >= 0.5` 且数组非空）：
/// 逐灯循环与遮挡射线贡献严格为 0，只剩调用方给的环境辐照度与 ambient。与 `rtgiHitRadiance`
/// 的收尾式逐字同形；供 `restir_init` 的编译期无灯特化使用（不读灯数组、不实例化可见度射线）。
float3 rtgiHitRadianceNoDirectLights(float3 diffuseBase, float3 ambient, float3 envIrradiance)
{
    return diffuseBase * (envIrradiance / kSh9Pi + ambient);
}
