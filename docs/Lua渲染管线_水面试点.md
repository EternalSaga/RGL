# Lua 渲染管线：水面试点 v0

> 状态：**提议（2026-12-09），未开工。** 目的不是先造 Lua 框架，而是用“水面”这个
> 游戏风格特性当第一个真实消费者，验证三件事：
> ① Lua plan 能把新特性接进图；② Slang 反射能把 UBO 参数安全暴露给 Lua/编辑器；
> ③ 加/调特性不需要改引擎内核。
> 上位约束与实验阶梯 → `docs/Lua渲染图_提议.md` §12/§13。

## 0. 非目标（先写死）

- **不生成 shader**：water 着色器（计划名 water.slang） 是唯一真相源；Lua/编辑器不产 shader 文本、entry、
  binding 或 permutation。
- 不碰 Vulkan 句柄、资源生命周期、命令录制；Lua 只产 plan/参数。
- 不做通用节点图/材质图；v0 只做一条水的特性。
- 不先做平面反射/SSR/交互泡沫；先把“plan + 反射参数 + 编辑器”闭环跑通。
- 不为水面改 `render_graph.cppm` 主接口；只走 catalog + plan + 节点体注册。

## 1. 分层

```text
water.slang（Slang source of truth）
   │ just reflect
   ├─ C++ water_types_generated / push/UBO 契约
   └─ Lua 参数 schema / typed setter（同一份反射 manifest）

planWater（C++ 或 Lua plan）
   │ RgEditOp：插 pass + 附件 + 消费者边
   ▼
applyFeaturePlan → compileRenderGraph → 执行器
   ▲
编辑器：开关 + 调反射参数 + trial/commit；不生成 shader
```

- 图拓扑：`planWater` 只发 `RgEditOp`。
- 参数：water 着色器（计划名 water.slang） 的 UBO struct 走现有反射，生成 C++/Lua 两侧；Lua 写 CPU 侧 shadow，
  C++ 批量上传。
- 节点体：C++ 模块（或既有 fullscreen 节点体模板）录制 `water` pass；Lua 不录命令。

## 2. 水面 v0 的渲染范围

先做**全屏/屏幕空间风格水**，不依赖新的场景几何：

- 输入：depth（重建世界位置/水面高度）、scene color（折射/吸收的源）、可选 normal。
- 输出：`water_out`；plan 把 tonemap 的色输入 redirect 到 `water_out`，或让 water pass
  直接写一个中间附件再让 tonemap 读。
- 效果：水位平面、两层程序化法线（波速/波幅）、Fresnel、深度吸收、折射偏移、简单的
  浅/深水色；泡沫先不做或用简单深度阈值。
- 为什么先全屏：不需要新的 mesh/场景摆放/透明排序，能把复杂度集中在 plan + 参数 +
  编辑器闭环；如果 v0 效果好，再讨论 mesh 水面/平面反射。

## 2.1 目标形态：设计级伪代码

> 来源 = 本地设计稿（`water-rendering-pseudocode.md`）的专属伪代码；只取设计级描述，
> 不搬平台对照段，也不含任何厂商源码/资产。函数名/变量名是教学用的，不是产品名。
> 这是**目标形态**，不是 v0 全做；v0 取哪一截见 §2.2 的映射表。

### 帧级流水线

```text
render_frame():
    // 1) 不透明场景
    draw_opaque_scene(gbuffer_or_forward)   -> scene_color (HDR), scene_depth

    // 2) 给“水”准备的副本
    scene_half  = downsample(scene_color, 1/2)   // 折射/软粒子读
    scene_quarter = downsample(scene_color, 1/4) // 另一路低分辨率效果
    depth_full  = copy(scene_depth)
    depth_half  = downsample(depth_full, 1/2)    // 半分辨率水下雾

    // 3) 反射（镜像相机重画一遍，或更新反射目标）
    reflection = render_reflection(mirror_camera, scene)

    // 4) 水下雾预计算（半分辨率）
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

- 水不是一个 draw，是**一组 pass**：副本/深度/反射/雾预计算 + 水体 + 表面 + 后雾。
- 折射读**低分辨率副本**，不是全分辨率场景。
- 水下雾在**半分辨率**上算，最后合成，不做逐像素体积积分。
- 水面是**透明**的：blend、测深度、不写深度；上采样器要单独处理它（reactive mask）。

### 水面顶点（高度场位移）

```c
struct WaterVertex { float3 pos; float3 normal; float2 uv; float4 color; };

VSOut WaterVS(WaterVertex v)
{
    // 1) 流速/滚动：材质矩阵把 UV 做缩放、旋转、平移
    float2 flow_uv = mul(material.flow_matrix, v.uv) + material.flow_offset;

    // 2) 波面高度（0..1 存有符号高度）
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
    out.screen    = clip.xy;     // 投影/屏幕坐标（见坑 1）
    out.clip_w    = clip.w;
    return out;
}
```

设计思想：

- **高度场 + 顶点位移**：波纹是真的起伏，轮廓和遮挡会对。
- **两层塑形**：`h` 负责整体起伏，`(2h-1)^2` 负责波峰锐化。
- **流速矩阵**：一张图靠 UV 变换做流动感，省掉多张序列帧。
- **屏幕坐标往下传**：片元要做屏幕空间采样（折射/反射/雾），顶点阶段顺手算好。

### 水面片元（折射 + Fresnel + 雾）

```c
float4 WaterFS(VSOut in) : SV_Target
{
    // 1) 还原屏幕/投影坐标（见坑 1）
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
    behind = lerp(behind, water_body_color, soft);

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

    // 7) 反射：平面反射目标或 cubemap
    float3 refl = sample_reflection(reflection_target, in.world_pos, in.normal);
    float  F    = fresnel(dot(in.normal, view_dir), material.f0);
    lit += refl * F;

    // 8) 水雾：水下吸收/散射，按视线深度
    float3 col = apply_water_fog(lit, behind, water_fog, view_depth);

    return float4(col, 1);   // 目标可能只有 3 个通道
}
```

设计思想：

- **折射是屏幕空间的**：用当前像素的半分辨率场景色，按波纹偏移 UV；便宜、和分辨率无关。
- **软相交/岸边**：用场景深度差做 `smoothstep`，避免水面和岸边硬切。
- **灯是逐像素列表**：从 cluster/tile 列表取当前像素相关的灯，不是全量遍历。
- **阴影图是数组**：灯记录里带索引，采样 `shadow_maps[index]`；索引要 clamp。
- **反射和高光分开**：反射给整体环境色，高光给灯的直接反射，Fresnel 控制比例。
- **雾在最后**：先算水体/折射/反射，再用深度做吸收，顺序不能反。

### 灯光/阴影与水下雾的工程形态

```text
// 每个像素一份“灯索引列表”（cluster/tile 的产物）
SSBO  light_list[];        // 元素是灯的索引
UBO   lights[];            // 类型、颜色、矩阵、阴影索引、参数
Tex   shadow_maps[64];     // 2D depth 数组，PCF 用

for each index in light_list[pixel]:
    Light L = lights[index];
    shadow = PCF(shadow_maps[L.shadow_index & 63], ...);
```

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

### 项目侧必须处理的坑

1. **noperspective 的投影坐标**：`clip.xy/clip.w` 当 noperspective varying 传下去，w 接近 0 时
   某些 GPU 会插值出错误深度。解决：顶点写 `clip.xy`（乘 w），片元再乘 `FragCoord.w` 还原；
   或做透视校正插值。
2. **逐像素灯光的 texture handle**：从 light buffer 逐像素取 texture handle；翻译器把它当常量字
   会取到无关纹理，水会闪。要按“存储缓冲里的地址”识别。
3. **透明水的时序**：水 blend、测深度、不写深度、没有运动矢量；时域上采样会把它当成背后的
   表面拖影。解决：reactive mask（复制透明 draw 前的场景色，上采样时比较差异）。
4. **低分辨率副本的时机**：折射副本必须在“水面之前”做，且不能包含水面自己；否则采样到自己，
   出现反馈/发黑。
5. **正反面材质**：从水下看水面要单独一份材质（深度函数反过来），否则水下看不到水面或看到
   背面剔除后的洞。
6. **水面 pass 的深度**：水面通常测深度但不写深度；写了会挡掉后面的透明物体/粒子。

### 七条可以带走的

1. 水是**多 pass 合成**，不是一个 shader。
2. 折射用**低分辨率场景副本 + 屏幕空间 UV**，便宜且稳定。
3. 波面用**高度场顶点位移**，法线只是补充。
4. 水下雾用**半分辨率深度 + 预计算**，不做逐像素体积分。
5. 灯光用**逐像素列表 + 阴影图数组**，不是全量遍历。
6. 水上/水下用**正反面两份材质**，比 shader 里判断相机位置干净。
7. 透明水的上采样问题用 **reactive mask**，不要硬加运动矢量。

## 2.2 v0 取哪一截

v0 先做**全屏/屏幕空间风格水**，不依赖新的场景几何；目标是先把
“plan + 反射参数 + 编辑器”闭环跑通，不是一次复刻上面的完整水体系统。

| 目标形态 | v0 | 后续 |
|---|---|---|
| 不透明场景后、tonemap 前插水 pass | ✅ 全屏 water pass | 多 pass 水体/表面分离 |
| 低分辨率场景副本 + 屏幕空间折射 | 可用全分辨率 scene color 起步（参数可调） | 半分辨率副本 + 软相交 |
| 高度场顶点位移 / 正反面材质 | ❌（全屏不需要） | mesh 水面 + 正反面 |
| 逐像素灯列表 + 64 阴影图 | ❌（先复用现有场景光照/近似） | 接 bindless 灯/阴影 |
| 半分辨率水下雾 | 简单深度吸收 | fog prepass + 水域类型 |
| 反射目标 | 先不做或简单 F0 环境近似 | 平面反射/cubemap |
| reactive mask | 先不做（无透明 draw 时序问题） | 透明水面 + 时域上采样 |

## 3. 参数块（反射驱动）

water 着色器（计划名 water.slang） 里定义一个 UBO（名字暂定 `WaterParams`）：

| 字段 | 类型 | 含义 |
|---|---|---|
| `waterLevel` | float | 世界空间水位 |
| `waveScale` / `waveSpeed` | float | 程序化法线尺度/速度 |
| `normalStrength` | float | 法线扰动强度 |
| `absorption` | float3 | 水体吸收系数 |
| `refraction` | float | 屏幕空间折射强度 |
| `shallowColor` / `deepColor` | float3 | 风格色 |
| `foamDepth` / `foamStrength` | float | 泡沫（可选） |

- 字段/offset/stride 只来自 `just reflect`；Lua 侧生成 typed setter，不手抄偏移。
- Lua 写 CPU shadow；C++ 每帧一次上传（不逐像素/逐实体跨界）。
- 参数 schema 进 `just lua-stub-check`；改字段不改 stub 必须红。

## 4. 图接线

- catalog：`water` feature，`providesPasses = {"water"}`，`providesAttachments = {"water_out"}`；
  前置/次序按实际依赖写 `after/before`，不手写安装顺序。
- plan：`planWater` 检查 depth/色消费者锚点；发
  `appendAttachment(water_out)` + `insertPassBefore(tonemap)` + `redirectInput` 或
  `appendInput`；拒绝码用 `missingAnchor` / `missingRole`。
- pass：全屏 `drawLight` 或 compute 二选一；先按现有 fullscreen 节点体模板选一个，
  不新造 pass kind。
- 如果 water 需要多 pass（法线/反射/合成），再拆 plan 里的 op，不要一开始造第二套图。

## 5. 编辑器

- 加 `water` 开关 + 参数面板（反射 schema 自动生成字段列表）。
- 走 `RgGraphEditorService` 的 `trial` / `commit`；帧边界安全点应用，不在录制中改图。
- 改 shader 仍走 SPV/pipeline reload；编辑器不假装热重载。
- 编辑器不持有 Vulkan 资源，不写第二份参数 offset。

## 6. 里程碑

| 步 | 做什么 | 判据 |
|---|---|---|
| W0 | 只做 `WaterParams` 反射 + Lua typed setter，C++ 侧一个空 UBO 上传 | offset/stride 与 C++ 生成物逐字段一致；`lua-stub-check` 绿 |
| W1 | water 着色器（计划名 water.slang） + 全屏 water pass 的图接线（先固定参数） | `just reflect`；图可编译；默认 smoke errors=0 |
| W2 | planWater + catalog 登记；参数从 Lua/config 注入 | plan vs golden；开/关 A→B→A；截图 |
| W3 | 编辑器参数面板 + trial/commit | 改参数不重编内核；trial 拒绝不改图；截图差分符合预期 |
| W4 | 视觉迭代（泡沫/平面反射/交互） | 单独任务书；不阻塞 v0 |

## 7. 验收 / 门禁

- `just reflect` + 提交生成物；`just lua-stub-check`；`just test`；`just checks --strict`。
- 默认档 smoke + `--config-base` 水档 smoke，errors=0；至少一张水档截图。
- 图和像素判据分开：图形态用 plan golden；画面对比用截图统计，不用“看起来像水”。
- 没有读数不宣称“Lua 更快/更灵活”；先证明闭环。

## 8. 开放问题（开工前拍板）

1. v0 用全屏 `drawLight` 还是 compute？先按现有 fullscreen 模板选，避免新 pass kind。
2. 水位是常量还是从场景/编辑器拾取？v0 允许常量 + 参数面板，后续再接场景。
3. 水面颜色/吸收用哪套色彩空间？跟现有 tonemap 前的线性 HDR 口径对齐。
4. 参数块放 UBO 还是 push constant？按现有 bindless 规则，场景级参数进 descriptor heap，
   不新增 push 大块。
5. 节点体住哪个模块：`rlgfx` 还是新建 `water` 模块？先按“不扩内核主接口”选最小宿主。
6. v0 要不要进 catalog 的默认图？建议默认关，只有水档/编辑器显式开，保证出厂逐位不变。
