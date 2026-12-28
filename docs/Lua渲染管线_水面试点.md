# Lua 渲染管线：水面试点 v0

> 状态：**v0 已落地（2026-12-14；W0–W3 写侧完成，W4 视觉迭代进行中：P1-E1 链整合、
> P1-E2 边界/折射/吸收/水下行为已落地）。** 目的不是先造 Lua 框架，而是用“水面”这个
> 游戏风格特性当第一个真实消费者，验证三件事：
> ① Lua plan 能把新特性接进图；② Slang 反射能把参数安全暴露给 Lua/配置；
> ③ 加/调特性不需要改引擎内核。
> 上位约束与实验阶梯 → `docs/Lua渲染图_提议.md` §12/§13。

## 决策（2026-12-09 拍板）

1. **编程模型 = 显式 typed builder 的对象模型**：`graph_new()` 返回
   `Borrowed<GraphPlan>`；`g:new_pass` / `g:new_attachment` 返回
   `Borrowed<PassBuilder>` / `Borrowed<AttachmentBuilder>`，setter 链式调用；
   `g:insert_before` / `g:redirect_input` 等 C++ 按调用序累积 `RgFeaturePlan`。
   枚举是 `Scalar<Enum>`（`rg.*` 常量），名字来自生成的 `rg.name/state/format`。
   绑定胶水由 `apigen` 从 `tools/lua_graph_plan_api.hpp` 生成（builder 方法体手写）。
   plan 只在装载/编辑器 drain 时跑一次，不逐帧执行。
2. **参数面 = 标量 + 枚举 + vec3**：数组、嵌套 struct、矩阵、纹理句柄推迟；Lua 不持 offset。
3. **本轮不做编辑器**：先只在程序化场景（`qa/configs/proc_scene`）里跑通；参数由配置档注入。
4. **本轮目标 = S1 + W0 + W1 + W2**（引擎/配置 + 截图）；W3 编辑器面板推迟到下一轮。
5. **水面 pass = compute**（不是 `drawLight`）：水位常量，参数走 scene data 子区，
   `water_out` 是 storage image，默认关，出厂图逐位不变。
6. **不做 mesh 水面**：水是屏幕空间效果，需要的是 depth + scene color，不需要建模。

## 0. 非目标（先写死）

- **不生成 shader**：water 着色器（计划名 water.slang） 是唯一真相源；Lua/编辑器不产 shader 文本、entry、
  binding 或 permutation。
- 不碰 Vulkan 句柄、资源生命周期、命令录制；Lua 只产 plan/参数。
- 不做通用节点图/材质图；v0 只做一条水的特性。
- **不做 mesh 水面**：v0 是屏幕空间效果，不建水面网格，也不需要水面材质/透明排序。
- 不先做平面反射/SSR/交互泡沫；先把“plan + 反射参数 + 配置/截屏”闭环跑通。
- **本轮不做编辑器**：ImGui/wx 参数面板、trial/commit UI 都推迟到 W3；本轮只做配置档。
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
- 效果：水位平面、两层程序化法线（波速/波幅；v0 time=0 = 静态波纹，保证截图可复现）、Fresnel、深度吸收、折射偏移、简单的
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
“plan + 反射参数 + 配置/截屏”闭环跑通，不是一次复刻上面的完整水体系统。
水不需要建模：从 depth 还原世界坐标，视线与水位平面求交，只有交点落在相机与
场景表面之间时才着色；场景表面本身仍由原图提供。

| 目标形态 | v0 | 后续 |
|---|---|---|
| 不透明场景后、tonemap 前插水 pass | ✅ 全屏 compute water pass（storage image 输出） | 多 pass 水体/表面分离 |
| 低分辨率场景副本 + 屏幕空间折射 | 可用全分辨率 scene color 起步（参数可调） | 半分辨率副本 + 软相交 |
| 高度场顶点位移 / 正反面材质 | ❌（全屏不需要） | mesh 水面 + 正反面 |
| 逐像素灯列表 + 64 阴影图 | ❌（先复用现有场景光照/近似） | 接 bindless 灯/阴影 |
| 半分辨率水下雾 | 简单深度吸收 | fog prepass + 水域类型 |
| 反射目标 | 先不做或简单 F0 环境近似 | 平面反射/cubemap |
| reactive mask | 先不做（无透明 draw 时序问题） | 透明水面 + 时域上采样 |

## 3. 参数块（反射驱动）

v0 把 `WaterParamsBlock` 作为 **scene data 尾区的子区**（binding 53，接在关节调色板区之后，既有区偏移不动），
由 `scene.slang` 声明、water compute 着色器 import 后读取；CPU 侧 `WaterTuning` 住 `kdxbase`，
`renderListSystem` 每帧一次写入 `FrameDrawList.sceneData`，复用现有 staging 上传通道。
独立 UBO 是后续可选；v0 不新增 buffer/槽/上传点。

| 字段 | 类型 | 含义 |
|---|---|---|
| `waterLevel` | float | 世界空间水位 |
| `waveScale` / `waveSpeed` | float | 程序化法线尺度/速度 |
| `normalStrength` | float | 法线扰动强度 |
| `absorption` | float3 | 水体吸收系数 |
| `refraction` | float | 屏幕空间折射强度 |
| `shallowColor` / `deepColor` | float3 | 风格色 |
| `foamDepth` / `foamStrength` | float | 泡沫（可选） |
| `maskShapes` | float4[7] | 水体掩码形状（P1-E2；世界 XZ 胶囊/圆盘并集） |
| `maskRadii` / `maskRadii2` | float4 | 形状半径（<= 0 = 空槽） |
| `maskParams` | float4 | (扫描形状数, 软边宽度, ·, ·) |

- 字段/offset/stride 只来自 `just reflect`；C++ 侧生成 typed setter，Lua 不手抄偏移。
- 参数 schema 的 v0 类型 = 标量 + 枚举 + vec3；数组/嵌套/矩阵/纹理句柄推迟。掩码因此**只走
  配置**（`water.mask_shapes` 由 `WaterTuning` 填进 scene data），不进水面节点参数 schema。
- Lua/配置写 CPU shadow；C++ 每帧一次上传（不逐像素/逐实体跨界）。
- 参数 schema 进 `just lua-stub-check`；改字段不改 stub 必须红（W0 接第三份 `ENTRIES`）。

## 4. 图接线

- catalog：`water` feature，`providesPasses = {"water"}`，`providesAttachments = {"water_out"}`；
  前置/次序按实际依赖写 `after/before`，不手写安装顺序。次序 = TAA/FSR/SSR/ao_apply 之后、
  tonemap 之前；water 自身不做时域抗锯齿，避免没有运动矢量却进 TAA 造成拖影。
- plan：`planWater` 检查 depth/色消费者锚点；发
  `appendAttachment(water_out, offscreen, rgba16_sfloat, storageImage=true)` +
  `insertPassBefore(water, tonemap)` + `redirectInput(tonemap, 旧色输入, water_out, sampleRead)`；
  拒绝码用 `missingAnchor` / `missingRole`。
- pass：**compute**（`RgPassKind::compute`），state = `"water"`，`compute.workgroup = {8,8,1}`，
  `compute.sizeFrom = "water_out"`，输出 `water_out` 的 `storageImageWrite`，输入
  **tonemap 当前色输入**（链头产物；P1-E1 起不再固定 `scene_hdr`）+ `depth` 的 `sampleRead`。
  节点体 = `ComputePassBody`（kdxframe），按 `ComputeRegistry` 注册；图只发 barrier/布局，不代发 dispatch。
- 如果 water 需要多 pass（法线/反射/合成），再拆 plan 里的 op，不要一开始造第二套图。

## 5. 编辑器（W3 写侧，2026-12-14 完成）

- ImGui `Knodax Debug` 窗口新增「水面」页：10 个标量滑杆 + 4 个颜色 + 运行期 pass 开关；
  代码在 `kdx/frame/param_pages_impl.cppm` 的 `buildWaterPage`，控件元数据住
  `kdx/param_semantics.json`（`just reflect` 生成）。
- 标量走 `applyHotParam`（与水图状态同一张映射表），颜色直接写 `WaterTuning`；
  开关走 `RgGraphEditorService::submitState` 整份状态提交（帧边界生效），提交前把面板
  当前标量同步回 state，避免一次开关把刚调的参数打回启动值。
- `WaterTuning::enabled` 仍是创建期门：门关时页面只调参数、不给开关；要彻底移除
  water_out / 节点体 / tonemap 变体得改 `runtime.lua` 后重启。
- v0 波纹时间恒 0，`waveSpeed` 滑杆要等 W4 接确定性帧号才有可见效果（面板已就地提示）。
- 不新增 wx/app 侧面板，不改 `kdx/app`；债-226 的编辑器重构仍未启动。
- 验证：`just wx-editor <config-dir>` 打开新村庄
  `/home/robin/program/goldensun_assets/village_fantasy/preview_config`，Tab 栏可见
  「水面」；`just shot --config-base ...` 水档 errors=0。

## 6. 里程碑

| 步 | 做什么 | 判据 |
|---|---|---|
| S1（前置） | 手写窄图 ABI + `GraphPlan` builder；Lua 建一个 2-pass 图，C++ 应用 | 与等价 C++ plan 的 `rgActiveGraphHash` / `rgAttachmentTableHash` 逐位相同；拒绝有结构化错误 |
| W0 | `WaterParams` 反射 + `WaterTuning` + scene data 子区；**Lua stub / typed setter 仍搁置**（编辑器面板走 C++ ImGui，不需要 Lua 侧消费者） | offset/stride 与 C++ 生成物逐字段一致；默认图逐位不变；`lua-stub-check` 只覆盖现有 physics/play 两份 |
| W1 | water compute 着色器 + `WaterPassBody` + `water` state/注册表 + 图接线（先固定参数） | `just reflect`；图可编译；默认 smoke errors=0；水档 compute pass 真的 dispatch |
| W2 | planWater + catalog 登记；`water` 配置块从 `runtime.lua` 注入；程序化场景水档；**W2b：生产 plan 切 Lua** | plan vs oracle；开/关 A→B→A；水档截图 + 读数；Lua/C++ 两版落图摘要与截图哈希逐位相同 |
| W3 | 参数读进 plan（2026-12-12 完成读侧）+ 编辑器「水面」页 / 水面 pass 开关（2026-12-14 完成写侧；通用 trial-commit UI 仍未做） | 读侧：`water` schema 与 `builtinIntent` 种值同源，Lua plan 经 `param_*` 读取并对 shader 会静默吞掉的组合结构化拒绝；写侧：标量下一帧生效、开关帧边界生效，且开关不重置面板已调参数 |
| W4 | 视觉迭代（泡沫/平面反射/交互） | 单独任务书；不阻塞 v0 |

## 7. 验收 / 门禁

- `just reflect` + 提交生成物；`just lua-stub-check`；`just test`；`just checks --strict`。
- 默认档 smoke + `--config-base` 水档 smoke，errors=0；至少一张水档截图。
- 图和像素判据分开：图形态用 plan golden；画面对比用截图统计，不用“看起来像水”。
- 没有读数不宣称“Lua 更快/更灵活”；先证明闭环。

## 8. 已定 / 仍开放

已定（2026-12-09）：

1. **compute pass**，不是 `drawLight`；输出 `water_out` storage image，dispatch 由图的
   `sizeFrom` 驱动。
2. 水位 v0 = `RuntimeConfig.water.level` 常量；编辑器「水面」页可直接改它，场景拾取仍未接。
3. 色彩空间 = tonemap 前的线性 HDR；`water_out` 与 `scene_hdr`/`taa_out` 同域。
4. 参数块 = scene data 尾区子区（binding 53），不新增 push 大块、不新增独立 UBO。
5. 节点体住 `kdxframe`（`ComputePassBody`）；plan 住 `kdxscene`；参数/`WaterTuning` 住 `kdxbase`；
   生成物住 `kdx/generated`。
6. v0 默认关，只有水档显式开；出厂图与现有截图锚逐位不变。

仍开放（实现中量）：

- ~~水位默认值/相机低于水面时的行为~~（P1-E2 已定义并实现）：低于水位且在掩码内 = 全屏水下
  过滤（逐像素路径长度 Beer–Lambert + 深水色内散射）；低于水位但在掩码外 = 恒等透传
  （与水面关逐位相同，可测）。从水下看水面的那层表面仍不做。
- 波纹函数/吸收公式的具体形状：P1-E2 起吸收 = 分通道 Beer–Lambert，浅→深用 smoothstep；
  两层程序化法线不变。
- 反射近似：v0 先用环境/天空色乘 Fresnel，不做平面反射/SSR（E3）。
- 水面与半透明物体的先后：v0 水面在 TAA 后、tonemap 前，半透明段已结束，不处理水后透明物体。
- ~~pass 只凭 depth 判水：低于水位的垂直侧壁（地形侧裙）也会被当作水~~（P1-E2 已修）：
  水体掩码（`water.mask_shapes`，资产按水域定义生成）只在真实水域内合成水，岛缘亮蓝圈消失；
  掩码 = 世界 XZ 的胶囊/圆盘并集 + 软边。

## 9. 实现状态（2026-12-09）

- **W0 完成（C++/配置侧）**：`WaterParamsBlock`（scene data 尾区 binding 53）+ `WaterTuning`
  （kdxbase）+ `fillWaterParams` + `readWaterBlock`；配置档 `water` 块已接。**Lua `---@meta`
  stub / typed setter 未做**——编辑器面板走 C++ ImGui（直写 `WaterTuning`），不需要 Lua 侧
  消费者；按「不造装饰性产物」继续搁置。
- **W1 完成**：`water.comp.slang` + `water_params.slang` + `WaterPass`（ComputePassBody）+
  `water` state / `ComputeRegistry` 注册 + `ensureWaterOutSlot`；门关 = 不注册 body、不领 RT。
- **W2 完成（Lua plan，W2b）**：`planWater` + catalog `water` 实现 + `water_out` /
  `tonemap_water` 变体 + 程序化场景 `qa/configs/water_proc`；生产 plan =
  `kdx/data/plans/water_plan.lua`（`LuaPlanProvider`），C++ `planWater` 只保留为测试 oracle。
  Lua 版与 C++ 版落图摘要逐位相同，水档截图 PNG 哈希也相同（`fb144db9…`）。
- **S1 完成**：Lua 显式 typed builder（`lua_graph_plan`）+ `plan_active_feature` /
  `plan_patch_depth_store` 两个生产所需查询/op；`RgFeaturePlanFn` 改为 `std::function`，
  编译器通过 `RgPlanProvider` 抽象接口接 Lua，不 import Lua。
- **W2b-2 完成（2026-12-10，对象 API + 生成绑定）**：字符串命令流换成
  `Borrowed/Method` 对象模型（`GraphPlan` / `PassBuilder` / `AttachmentBuilder`，
  `take/is_consumed` 消费语义）；`apigen` 从 `tools/lua_graph_plan_api.hpp` 生成
  `lua_graph_plan_bindings.gen.cppm` + `lua_graph_plan_api.lua` + `.meta.json`
  （手写 `state.Method<&...>` 行 = 0）；`water_plan.lua` 只用 `rg.*` 常量；
  FFI 字符串默认 error，只有 `@ffi string:freeform|path|external-id|identifier`
  显式分类才放行（每条允许的字符串仍打读数）。
- **W3 读侧完成（2026-12-12）**：`water` 节点参数 schema（标量，默认值取 `WaterTuning`）
  与 `builtinIntent` 的种值共用 `kWaterParamFields` 一张表；Lua `GraphPlan` 新增
  `param_number/bool/text` 读 `RgPlanInput::params`，水面 plan 用它们拒绝
  `foamStrength > 0 而 foamDepth <= 0` / `absorptionDistance <= 0` 这类 shader 会静默
  吞掉的配置。**写侧完成（2026-12-14）**：`Knodax Debug` 的「水面」页（10 标量 + 4 颜色 +
  pass 开关）；标量经 `applyHotParam` 下一帧生效，开关走 `submitState` 整份状态提交、
  帧边界生效；不新增 wx/app 面板。
- **村庄接入（2026-12-14）**：`goldensun_assets/village_fantasy` 的地形 glb 删掉占位水面
  （原 `mat_water` 的 3134 个三角形），河床顶面改铺 `mat_dirt_dark`；水面完全由 WaterPass
  按 `water.level=-0.04` 生成。`preview_config/runtime.lua` 的水块按深泥底重调
  （absorptionDistance=3.0、浅/深/反射色）；村庄的 make_docs.py 不再每次覆盖 runtime.lua。
  验证：水档 `just shot` errors=0，河床/桥/岸边泡沫都由 pass 出；编辑器「水面」页可见。
- **读数（2026-12-10，W2b-2 收尾）**：`just gates` 六步全绿；`just test` 1854 例 /
  0 失败（断言数随可选资产档浮动，别把某一轮的数当常量）；`just checks --strict`
  0 警告；水档截图 `build/kdx/screenshots/water_lua_obj3.png`，PNG 哈希 `fb144db9…`
  与锚逐字节相同（PASS errors=0）；默认档 `just shot` PASS（水默认关，图里没有 water pass）。
- **读数（2026-12-14，W3 写侧 + 村庄接入）**：`just gates` 六步全绿；`just test` 1884 例 /
  367756 断言 / 0 失败；新村庄 preview_config 水档 `just shot` PASS errors=0，
  水面由 pass 单独生成（地形 glb 无水面网格）；编辑器「水面」页可见。
- **P1-E2 水面正确性（2026-12-19，worker 实现）**：
  - **水体掩码**：`WaterParamsBlock` 尾区 96B → 256B（仍填满 256B 对齐间隙，后续区基址不动）：
    `maskShapes[7]`（世界 XZ 胶囊 (ax,az,bx,bz)，a == b = 圆盘）+ `maskRadii`/`maskRadii2`
    （半径）+ `maskParams`（扫描数、软边）。shader 只在并集内合成水，掩码外**逐位透传**；
    空掩码 = 旧行为（出厂 `water` 默认关，`qa/configs/water_proc` 无掩码 ⟹ 图形态不变）。
    配置键 `water.mask_feather` / `water.mask_shapes`（数组），单一真相源在资产侧
    （village_fantasy 的 scene_layout.py 水域定义；同目录 emit_water_mask.py 生成形状并对着
    water_mask 自检覆盖率 1.0000）。
  - **折射**：偏移按法线与水下深度缩放（`saturate(waterDepth/depth_scale)`）并钳 16px；
    取色改**手写双线性**（本 pass 无 sampler 绑定，binding 面不变）；对折射后的深度做
    有效性检查（视深口径，前景物体不许折进水里）。`refraction = 0` 仍是显式旁路分支。
  - **吸收/岸线**：分通道 Beer–Lambert + `smoothstep` 浅→深；泡沫改 smoothstep 软过渡；
    掩码软边按权重与场景色混合。
  - **相机水下**：正式定义——低于水位且在掩码内 = 全屏水下过滤（逐像素路径长度
    `|P−eye|` 的吸收 + 深水色内散射，不再拿吸收距离当常数距离）；低于水位但在掩码外 =
    **恒等透传**（实测与 `water.enabled=false` 逐位相同）。从水下看水面的表面不做。
  - 读数（`build/kdx/screenshots/p1e2/final/`，AMD 8060S / RADV）：掩码开/关同配置差分
    **11877 px = 1.29%**（11120 变亮 = 岛缘亮蓝圈被去掉，18 个连通域全部贴岛缘）；水面
    开/关差分 overview **21524 px = 2.34%**（主体在溪流/池塘区域）· bridge_river
    **70915 px = 7.70%**；折射 0 vs 默认 **40776 px = 4.42%**（max |Δ| 0.448）；水下过滤
    p50=31.2/p95=32.4；同帧同配置两跑 PNG **逐位相同**（sha256 一致）。`just test` 2050 例
    全绿，`just checks --strict` 0 警告，`just gates` 六步全绿；全链水档 `just smoke --sync`
    errors=0 / hazard 0，无掩码的 `qa/configs/water_proc` 仍 errors=0（空掩码 = 旧行为）。
  - 残留（E3）：反射仍是常量色近似（无 SSR 场景反射/Fresnel 大改/GGX 太阳高光）；波纹时间
    仍常量 0（未接帧号）；水面不受 TAA；掩码容量 7 个形状 + 软边，多水体/河流流向留给 E4。
