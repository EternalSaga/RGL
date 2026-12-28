// wet_surface.slang —— 全局 `WetTuning` 湿面调制的共享纯函数模块（零 binding、零 import）。
//
// ## 为什么抽成可 import 的零 binding 模块
//
// 同一套全局湿面调制现在有三个消费者：
//   ① `deferred_geometry.frag.slang`：G-buffer 写入侧（金属度/粗糙度/法线/反照率），
//   ② `restir_init.comp.slang`：ReSTIR GI 次级命中面的材质响应（静态材质表 → 调制后 L），
//   ③ `rtgi_probe_grid.comp.slang`：RTGI 网格烘焙（体烘焙与表面烘焙共用同一枚 SPV）的命中面响应。
// 三者必须逐式等价：湿面身份（roughness 门控）、水洼掩码、粗糙度空间调制、水膜法线扰动、
// albedo 压暗任何一处各写一份，症状都是「G-buffer 看起来湿、GI 命中面却干」或反过来的
// 静默分叉，不报错也不崩。故唯一实现点住本文件，三处只准调 `applyWetSurface`。
//
// ## 零 binding 纪律
//
// 本模块不 import scene / 不声明任何 `[[vk::binding]]`：deferred 与 restir_init 从 scene data
// 的 `readWetParams` / `readWetSpatial` / `readSsrGate` / `readSsrParams` 取好值，烘焙从
// `g_wet` 的 `RtgiProbeGridWet` 快照取好值（启动期 scene data 尚未写，不能读它）。
// 参数一律走形参 ⟹ 本模块不替任何消费者引入绑定面。
//
// ## 恒等旁路
//
// `k = strength * (1 - smoothstep(gateLo, gateHi, roughness))`；`k <= 0`（干面或 strength = 0）
// 走 `if (k > 0.0)` 的旁路分支，三个输出逐位等于输入（数学与逐位双重精确 no-op）。

// 水洼掩码的形状常数（内部常数，不是配置旋钮；旋钮只有 WetTuning 六枚）：
// 0.45 以下是干石、0.65 以上满水洼，带宽 0.2 ≈ 噪声特征尺寸的 1/3；upness 0.3/0.7 让水只聚在
// 朝上面（43°–73° 过渡带盖住「近竖直的墙不聚水」的视觉边界）。
static const float kWetPuddleLo = 0.45;
static const float kWetPuddleHi = 0.65;
static const float kWetUpnessLo = 0.3;
static const float kWetUpnessHi = 0.7;

// 格点值噪声的角点哈希（Wang hash 惯用形态）。⚠ 与 ao.frag 的 hash12 **不是同一个函数、
// 别抄那个**：那是逐像素抖动相位（整数像素进、随机数出，天生不连续没关系），这里是
// value noise 的格点角值——要与 frac/lerp 双线性插值配套才连续。
float wetHash(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

// 2 oct 值噪声，输出 [0,1)。oct 数不是配置旋钮：1 oct 水洼太团状规则；第 3 oct 的高频被
// smoothstep(0.45, 0.65) 的形状截断吃掉，只多花采样。幅值 0.6/0.4 保输出在 [0,1)；第二 oct
// 点阵平移错开，避免与第一 oct 同相。
float wetFbm(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3.0 - 2.0 * f);  // smootherstep 插值权重：格点处 C1，无线性插值脊
    float a = lerp(lerp(wetHash(i), wetHash(i + float2(1.0, 0.0)), u.x),
                  lerp(wetHash(i + float2(0.0, 1.0)), wetHash(i + float2(1.0, 1.0)), u.x), u.y);
    float2 p2 = p * 2.0 + float2(17.3, 9.7);
    float2 i2 = floor(p2);
    float2 f2 = frac(p2);
    float2 u2 = f2 * f2 * (3.0 - 2.0 * f2);
    float b = lerp(lerp(wetHash(i2), wetHash(i2 + float2(1.0, 0.0)), u2.x),
                  lerp(wetHash(i2 + float2(0.0, 1.0)), wetHash(i2 + float2(1.0, 1.0)), u2.x), u2.y);
    return 0.6 * a + 0.4 * b;
}

// wetFbm 的中心差分。eps = 基频点阵的 1/8：小到不糊掉第二 oct 结构，大到 float 精度不会把
// 差分淹成 0。⚠ 没有除 2·eps——返回的是「差」不是严格梯度：幅度天然被 wetFbm 的值域 [0,1)
// 界住，ripple_amp 因此直接是水膜法线切向偏移的上界（法线单位）。
float2 wetFbmGrad(float2 p)
{
    const float e = 0.125;
    return float2(wetFbm(p + float2(e, 0.0)) - wetFbm(p - float2(e, 0.0)),
                  wetFbm(p + float2(0.0, e)) - wetFbm(p - float2(0.0, e)));
}

/// 湿面调制的全部标量参数（唯一来源 = WetTuning 六枚 + SSR 粗糙度门控两枚 + 场景半径）。
struct WetSurfaceParams
{
    float strength;        // 总开关兼强度（0 = 关 = 消融档）
    float dark;            // 湿区 albedo 压暗系数
    float roughLo;         // 水洼粗糙度（< roughHi）
    float roughHi;         // 湿石粗糙度
    float rippleAmp;       // 水膜法线扰动幅度
    float puddleFreqRadii; // 水洼噪声频率 = 本值 / sceneRadius
    float ssrGateLo;       // SSR 粗糙度门控下端点（湿面身份同源区间）
    float ssrGateHi;       // SSR 粗糙度门控上端点
    float sceneRadius;     // 尺度锚点（空场景 0 → max 守卫）
};

/// 一个待调制表面的输入（被调制前的事实）。
struct WetSurfaceInput
{
    float3 albedo;              // 线性域 baseColor（或命中面 diffuseBase）
    float roughness;            // 用于身份判定的调制前粗糙度
    float3 normal;              // 几何/贴图法线（单位）
    float2 worldMinusAnchorXZ;  // (world − 场景锚) 的 xz；噪声自变量，锚定后与相机无关
};

/// 调制结果（完整三件；k <= 0 时逐位等于输入）。
struct WetSurfaceResult
{
    float3 albedo;
    float roughness;
    float3 normal;
};

/// 全局湿面调制（三项：粗糙度空间变化 / 水膜法线扰动 / albedo 压暗）。
///
/// 身份 = 与 SSR 粗糙度门控同区间同源：`wet = 1 − smoothstep(gateLo, gateHi, roughness)`。
/// 🔴 必须吃**调制前**的 roughness（调用方传入原值；在覆写后重算会自我反馈）。
///
/// @param p 参数（来自 scene data 或烘焙快照；本函数不读任何全局量）
/// @param s 输入表面（albedo / 调制前 roughness / 法线 / 锚定后的世界 xz）
/// @return 调制后的 albedo / roughness / normal；`k <= 0` 时三个字段逐位等于输入
WetSurfaceResult applyWetSurface(WetSurfaceParams p, WetSurfaceInput s)
{
    WetSurfaceResult r;
    r.albedo = s.albedo;
    r.roughness = s.roughness;
    r.normal = s.normal;
    const float wet = 1.0 - smoothstep(p.ssrGateLo, p.ssrGateHi, s.roughness);
    const float k = p.strength * wet;
    if (k > 0.0)   // 干面 / 门关（strength=0）恒跳过：数学与逐位双重精确 no-op
    {
        // 水洼掩码 = 低频值噪声(世界 xz − 场景锚) × 朝上程度。频率 = puddleFreqRadii /
        // sceneRadius（尺度无关）；1e-6 是空场景防零除守卫（同 ssr.frag 的 maxDistance 守卫）。
        const float freq = p.puddleFreqRadii / max(p.sceneRadius, 1e-6);
        const float2 q = s.worldMinusAnchorXZ * freq;
        const float n = wetFbm(q);
        const float upness = smoothstep(kWetUpnessLo, kWetUpnessHi, r.normal.y);
        const float puddle = smoothstep(kWetPuddleLo, kWetPuddleHi, n) * upness;
        // ① 粗糙度空间变化：水洼 → roughLo、湿石 → roughHi。SSR 门控读 G-buffer 自动跟随。
        r.roughness = lerp(r.roughness, lerp(p.roughHi, p.roughLo, puddle), k);
        // ② 水膜法线扰动：同一 fbm 的梯度（与粗糙度场结构相关；∝ wet·(1−puddle)，
        //    水洼 = 静水镜面，波纹只给湿石部分）。
        const float2 g = wetFbmGrad(q);
        r.normal = normalize(r.normal + float3(g.x, 0.0, g.y) * (p.rippleAmp * k * (1.0 - puddle)));
        // ③ albedo 压暗（水填微观凹凸 → 漫反射压暗；结案 AGENTS「湿面只加高光不压暗」）。
        r.albedo = r.albedo * lerp(1.0, p.dark, k);
    }
    return r;
}
