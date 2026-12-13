# 水体渲染：设计级伪代码

> 这不是任天堂的源码、反汇编或逐行还原。它是从运行时行为（pass 顺序、目标尺寸/格式、draw 结果）、
> shader 的资源布局和指令统计、以及项目里记录过的踩坑点，反推出来的**设计级**描述，用来学习“这类水是怎么搭起来的”。
>
> 常量、贴图槽位、精确 BRDF、PCF 核形状、雾的解析式都没有还原，也不该还原。下面的函数名和变量名是教学用的，
> 不是游戏里的名字。

## 0. 证据等级

| 内容 | 依据 | 置信度 |
|---|---|---|
| 水在 HDR 场景目标上、在 1/2 分辨率场景副本之后、bloom 之前 | 逐 pass 抓帧（1920×1200，B10G11R11；960×600 副本） | 高 |
| 水面顶点被一张“流速变换后的高度/波面贴图”位移 | 顶点 SPIR-V：一次采样、`2x-1`、平方、沿方向加到位置 | 高 |
| 片元用 `FragCoord.w` 还原投影/屏幕坐标 | 片元入口指令 + 项目的 noperspective 修复注释 | 高 |
| 逐像素灯光列表 + 64 张阴影图 + PCF | 片元 SPIR-V：从 SSBO 取灯索引、灯记录、`shadow[64]`、71 次 depth-compare | 高 |
| 3 个 3D 纹理、1 个 cube map、若干 2D 场景纹理 | 片元描述符类型 | 高 |
| 水下雾/水上雾、反射/折射的具体分工 | pass 名和渲染顺序 | 中（推断） |
| “OpaWater / XluWater”分别是不透明水体 / 透明水面 | pass 名 + 画面里先平后波纹 | 中（推断） |
| 精确光照模型、雾公式、反射是平面还是 cubemap 主次 | 未逐段还原 | 低（不写） |

---

## 1. 帧级流水线

```text
render_frame():
    // 1) 不透明场景
    draw_opaque_scene(gbuffer_or_forward)   -> scene_color (HDR), scene_depth

    // 2) 给“水”准备的副本（游戏在水的 pass 之前做）
    scene_half  = downsample(scene_color, 1/2)   // 折射/软粒子读
    scene_quarter = downsample(scene_color, 1/4) // 另一路低分辨率效果
    depth_full  = copy(scene_depth)
    depth_half  = downsample(depth_full, 1/2)    // 半分辨率水下雾

    // 3) 反射（推断：镜像相机重画一遍，或更新反射目标）
    reflection = render_reflection(mirror_camera, scene)

    // 4) 水下雾预计算（半分辨率）：哪些像素在水下、离水面多远
    water_fog = fog_prepass(depth_half, water_volumes)

    // 5) 水体本身
    draw_water_volume(opaque = true)             // 平坦的“水体/背面”
    draw_water_surface(blend = true,
                       depth_test = true,
                       depth_write = false)      // 带波纹的表面

    // 6) 水之后的雾合成（水下吸收 + 大气雾）
    composite_after_water(scene_color, water_fog)

    // 7) 后处理
    bloom(scene_color); tonemap(); upscale()
```

要点：

- 水不是一个 draw，是**一组 pass**：副本/深度/反射/雾预算 + 水体 + 表面 + 后雾。
- 折射读的是**低分辨率副本**，不是全分辨率场景。
- 水下雾在**半分辨率**上算，最后合成，不做逐像素体积积分。
- 水面是**透明**的：blend、测深度、不写深度。所以上采样器要单独处理它（reactive mask），否则拖影。

---

## 2. 水面几何：正面 / 背面

水面通常是一块（或几块）平面网格。为了让“从水上”和“从水下”都正确，常见做法是两份材质：

```text
material WaterFront: depth_func = LEQUAL   // 从水上看到的那一面
material WaterBack:  depth_func = GEQUAL   // 从水下看到的那一面
```

再配一个不透明的“水体盒子/背面”负责把水下的颜色先铺一层，透明的“表面”负责波纹、反射、高光。
这就是抓帧里“先出现平坦水体、再出现波纹表面”的原因（推断）。

---

## 3. 顶点着色器（水面）

```c
struct WaterVertex { float3 pos; float3 normal; float2 uv; float4 color; };

VSOut WaterVS(WaterVertex v)
{
    // 1) 流速/滚动：材质矩阵把 UV 做缩放、旋转、平移
    float2 flow_uv = mul(material.flow_matrix, v.uv) + material.flow_offset;

    // 2) 波面高度（模拟/流速贴图；0..1 存有符号高度）
    float h = texture(material.height_or_flow, flow_uv).r;

    // 3) 波峰塑形：[-1,1] 再平方，尖峰更尖
    float signed_h = h * 2.0 - 1.0;
    float crest = signed_h * signed_h;

    // 4) 真位移（不是纯法线贴图）
    float3 p = v.pos;
    p += material.wave_dir * (h * material.amp_a * v.weight
                            + crest * material.amp_b * v.weight);

    // 5) 法线：来自法线贴图或位移场的导数
    float3 n = normalize(sample_normal(material.normal_map, flow_uv, v.normal));

    // 6) 输出
    float4 clip = mul(view_proj, float4(p, 1));
    out.world_pos = p;
    out.normal    = n;
    out.uv        = v.uv;
    out.screen    = clip.xy;     // 投影/屏幕坐标（见下面的坑）
    out.clip_w    = clip.w;
    return out;
}
```

设计思想：

- **高度场 + 顶点位移**：波纹是真的起伏，轮廓和遮挡会对。
- **两层塑形**：`h` 负责整体起伏，`(2h-1)^2` 负责波峰锐化。
- **流速矩阵**：一张图可以靠 UV 变换做出流动感，省掉多张序列帧。
- **屏幕坐标往下传**：片元要做屏幕空间采样（折射/反射/雾），顶点阶段顺手算好。

---

## 4. 片元着色器（水面）

```c
float4 WaterFS(VSOut in) : SV_Target
{
    // 1) 还原屏幕/投影坐标（见“坑”一节）
    float2 screen = in.screen * frag_coord.w;      // 或 in.screen / in.clip_w
    float2 uv     = screen * 0.5 + 0.5;            // -1..1 -> 0..1

    // 2) 自己的水面纹理：法线扰动 / 流速 / 泡沫
    float2 ripple = texture(material.normal_map, in.uv + flow_offset).xy * 2 - 1;

    // 3) 折射：采样半分辨率场景色，UV 按波纹和深度偏移
    float2 refr_uv = uv + ripple * material.refract_strength / max(water_depth, eps);
    float3 behind  = texture(scene_half, refr_uv).rgb;

    // 4) 软相交：用半分辨率深度判断“水边/物体穿水”
    float scene_z = texture(depth_half, uv).r;
    float soft    = saturate((scene_z - frag_z) / material.soft_distance);
    behind = lerp(behind, water_body_color, soft);   // 或者反过来做 alpha

    // 5) 水体颜色：深水/浅水、视角、距离
    float3 body = water_body_color(water_depth, view_dir, material);

    // 6) 逐像素灯光 + 阴影（clustered light list）
    float3 lit = shade_ambient(body, in.normal);
    for (int i = 0; i < pixel_light_count; ++i) {
        Light L = lights[pixel_light_list[i]];       // 索引来自 SSBO
        float shadow = pcf(shadow_maps[min(L.shadow_index, 63)],
                           L.light_matrix * in.world_pos,
                           L.depth_bias);
        lit += shade_water(L, body, in.normal, view_dir) * shadow;
    }

    // 7) 反射：平面反射目标或 cubemap（按引擎）
    float3 refl = sample_reflection(reflection_target, in.world_pos, in.normal);
    float  F    = fresnel(dot(in.normal, view_dir), material.f0);
    lit += refl * F;

    // 8) 水雾：水下吸收/散射，按视线深度
    float3 col = apply_water_fog(lit, behind, water_fog, view_depth);

    return float4(col, 1);   // 目标可能只有 3 个通道
}
```

设计思想：

- **折射是屏幕空间的**：用当前像素的半分辨率场景色，按波纹偏移 UV。便宜、和分辨率无关。
- **软相交/岸边**：用场景深度差做 `smoothstep`，避免水面和岸边出现硬切。
- **灯是逐像素列表**：不是把所有灯都跑一遍，而是从 cluster/tile 的列表里取当前像素相关的灯。
- **阴影图是数组**：灯记录里带一个索引，采样 `shadow_maps[index]`；索引要 clamp，越界会读错。
- **反射和高光分开**：反射给整体环境色，高光给灯的直接反射，Fresnel 控制比例。
- **雾在最后**：先算水体/折射/反射，再用深度做吸收，顺序不能反。

---

## 5. 灯光与阴影的“工程形态”

从 shader 的资源布局能看出来的形态：

```text
// 每个像素一份“灯索引列表”（cluster/tile 的产物）
SSBO  light_list[];        // 元素是灯的索引
UBO   lights[];            // 每条灯记录：类型、颜色、矩阵、阴影索引、参数
Tex   shadow_maps[64];     // 2D depth 数组，PCF 用

for each index in light_list[pixel]:
    Light L = lights[index];
    shadow = PCF(shadow_maps[L.shadow_index & 63], ...);
```

- 64 张不是“64 盏灯”，是**阴影图槽位**；灯多的时候会复用/裁剪。
- PCF 是少量抽头（不是大核），每个灯几次 depth-compare；71 次是整帧这个 shader 的总数。
- 灯记录里通常还有类型分支（点光/聚光/方向光），不同分支的核不一样。

---

## 6. 水下雾 / 水上雾

```c
// 半分辨率预计算：这个像素在水下吗、离水面多远
WaterFog fog_prepass(depth_half, water_volumes)
{
    float z = depth_half;
    float surface_z = water_surface_at(pixel);
    float underwater = step(z, surface_z);
    float dist = max(surface_z - z, 0);
    return { underwater, dist, water_type(pixel) };
}

// 合成：吸收 + 散射
float3 apply_water_fog(float3 color, float3 behind, WaterFog fog, float view_depth)
{
    float t = 1 - exp(-fog.density * fog.dist);
    float3 fog_col = water_fog_color(fog.water_type);   // 不同水域不同颜色
    return lerp(color, fog_col, t);
}
```

- 雾的类型/颜色按水域走（湖泊、河、水之神殿、毒沼……），不是全局一个颜色。
- 半分辨率足够：雾是低频的。
- 水后还要再合成一次大气雾，所以 pass 名里会有 “AfterWater”。

---

## 7. 项目侧必须处理的坑

这些是“在 PC 上重放这套东西”会遇到、而游戏机不会告诉你的：

1. **noperspective 的投影坐标**
   水面把 `clip.xy/clip.w` 当 noperspective varying 传下去。某些 GPU 在 w 接近 0 时会插值出错误深度。
   解决：顶点写 `clip.xy`（乘 w），片元再乘 `FragCoord.w` 还原；或做透视校正插值。

2. **逐像素灯光的 texture handle**
   水在片元里从 light buffer 逐像素取灯的 texture handle。翻译器如果把它当成常量字，会取到无关纹理，
   水会每隔一帧闪。要按“存储缓冲里的地址”识别，不能按常量处理。

3. **透明水的时序**
   水 blend、测深度、不写深度、没有运动矢量。时间上采样器会把它当成背后的表面，拖影/鬼影。
   解决：reactive mask（复制透明 draw 前的场景色，上采样时比较差异）。

4. **低分辨率副本的时机**
   折射副本必须在“水面之前”做，且不能包含水面自己；否则会采样到自己，出现反馈/发黑。

5. **正反面材质**
   从水下看水面要单独一份材质（深度函数反过来），否则水下看不到水面，或者看到背面剔除后的洞。

6. **水面 pass 的深度**
   水面通常测深度但不写深度。如果写了，后面的透明物体/粒子会被挡掉。

---

## 8. 和 N64 原版的区别

- N64 原版：RDP 的 combiner + 顶点色 + 贴图滚动/UV 动画，没有可编程 shader；水面是“一张会动的贴图 + 透明/加色混合”。
- 这个版本：可编程管线，高度场顶点位移、逐像素灯光/阴影、屏幕空间折射、半分辨率水下雾、反射目标。
- 两者共享的只有“水=透明层 + 动画 + 深度/雾”这个思路，实现手段完全不同。

---

## 9. 可以带走的七条

1. 水是**多 pass 合成**，不是一个 shader。
2. 折射用**低分辨率场景副本 + 屏幕空间 UV**，便宜且稳定。
3. 波面用**高度场顶点位移**，法线只是补充。
4. 水下雾用**半分辨率深度 + 预计算**，不做逐像素体积分。
5. 灯光用**逐像素列表 + 阴影图数组**，不是全量遍历。
6. 水上/水下用**正反面两份材质**，比 shader 里判断相机位置干净。
7. 透明水的上采样问题用**reactive mask**，不要硬加运动矢量。
