# 室内场景渲染能力与 CellMap 编辑器接入计划

> **状态（2026-12-18）**：P0/P1/P2a/P2b/P3/P4/P5/P6 均已落地主体并通过离线门禁与无头冒烟；
> P2b 的 **RTGI 太阳/天光可见性透射衰减**（P2b-2）尚未接入（点光 1SPP 阴影衰减已实现），
> P6 的 RTGI 天空表运行期重烘焙未接入并在来源切换时**明确拒绝**（见 §7 已知边界）。
> 首个验收对象 = `goldensun_assets/two_story_interior` 的标准 glTF 资产（玻璃透射、灯罩透光、
> 陶瓷清漆、织物光泽、3 盏点光、可隐藏天花板/四面墙/吊灯）。
>
> **本文回答三件事**：
> 1. 这个场景还缺哪些渲染能力，分别应该住在哪一层（内核 / 特性层 / 编辑器 / 资产语义）；
> 2. 编辑器与渲染器的目录、数据归属和依赖边界怎么切，避免 CellMap、UI、渲染器互相 import；
> 3. CellMap 编辑器接下来的“基础风格”编辑要提前准备哪些数据、协议和适配层；以及 JRPG 室内
>    “隐藏天花板和靠近相机的墙、但被隐藏的东西仍参与阴影/GI/反射”的渲染语义。
>
> **上游**：`goldensun_assets/two_story_interior/PLAN.md`、`goldensun_assets/two_story_interior/DESIGN.md`、
> `rgl_handoff/require_capabilities.md`；`docs/透明混合管线_plan.md`；`docs/网格编辑器_doc与序列化_计划.md`；
> `docs/网格编辑器_语义与进度.md`；`docs/场景档_plan.md`；skill `rgl-render-feature`。
>
> **关系**：`two_story_interior` 侧只交付标准 glTF 资产、sidecar、场景布局和 Cycles 参考图；
> 本计划全部是 RGL 侧工作，不改资产去迁就当前渲染器。
> **验收标准**：imgqa 的材质/隐藏组掩膜与 G-buffer 通道验收表见 `docs/室内场景验收_imgqa.md`
> （`imgqa material-check` 是对应读数工具）。
>
> **已拍板（2026-12-17）**：
> - `cell_map_version` 升 **v2**（新增 `style`/剖视字段）；**v1 不做迁移、直接明确拒绝**（旧室外地图后续重做）。
> - 法线默认标准 glTF `+Y`；旧 DirectX 法线资产使用**显式兼容标记**（sidecar `asset.normal_convention = "dx"`，缺省 `"gl"`），不按材质名/资产名猜。
> - 环境 HDR 来源切换做**运行期实时重载**，放在计划后期（P6）；P0–P5 先保证字段/文档/面板就绪，未接重载前对来源切换给出明确归因。
> - 透射表面的阴影语义：**光栅（阴影贴图/CSM）下不作为投射体；光追（TLAS）下保留并投影**——
>   点光 1SPP 阴影射线命中透射面按 transmission（及体积透射率）衰减后继续（确定性权重口径）；
>   RTGI 的太阳/天空可见性同样按透射面衰减，不出现同一块玻璃在两条光追里两副面孔。
> - **不做“特性关/开”A/B 配对臂**：旧的不透明白板玻璃/不透光灯罩效果不作回归对照，验收在交付臂
>   单臂上出读数（口径见 `docs/室内场景验收_imgqa.md`）。透射激活不设“强制关”特性门，只有场景
>   自动激活一档；清漆/sheen 零扩展分支由无扩展旧场景的逐位锚守住，效果验收靠单臂结构读数 +
>   Cycles 参考 / 人工目检，交付后重锚当前正确图。`just regress ab --aa off` 对**无透射旧场景**的
>   构建回归锚仍保留。
> - 剖视按层：资产本身按上下层分 glb，Blender 预览在完整场景里把另一层实体设成
>   `visible_camera=False`（仍参与 GI/阴影/反射）。RGL 侧不把“ground/upper”业务规则写进渲染器或
>   CellMap：场景档 `entities[].visibility_group` 给实例打中性的层组名（如 `layer_ground` /
>   `layer_upper`），场景档 `cutaway.hidden_groups`（或 CellMap 基础风格同名块）列出要从主相机
>   隐藏的层组；实体级组与资产节点级 `hide_group` 都只过滤主相机 opaque/transparent 与 picking
>   身份，不影响阴影/GI/TLAS/灯。
>   上游 `rgl_handoff/rgl_preview/scenes/two_story_interior_{ground,upper}.lua` 草稿档由
>   「make_rgl_preview.py」生成，两份都含全部 15 个实体和 3 盏灯，接入 RGL 时在验收/整合场景档里
>   给实体补 `visibility_group` 并在基础风格里选要隐藏的层组，不等待资产侧改草稿。

---

## 0. 结论速览

| 层 | 放什么 | 不放什么 |
|---|---|---|
| **标准 glTF 加载层（rlbase）** | `VEC4 TANGENT`、`textures[]/samplers[]` 间接层、法线 `+Y`、`KHR_materials_transmission/ior/volume`、`clearcoat`、`sheen`、`emissive_strength`、节点 `extras` 的可见性元数据 | 不读 CellMap/doc/编辑器；不把 alphaMode 当 transmission |
| **渲染特性层（rlscene/rlgfx）** | 可开关的特性、`material.transmission` 的 catalog + plan/ops、材质扩展参数表、阴影/点光/可见性掩码、透明段采样 | 不知道 `ceiling`/`wall_n` 的业务含义，不知道 CellMap；只认中性的“可见性组”和“主相机隐藏集合” |
| **内置基础图（base desc）** | 所有场景都需要且没有合理关闭形态的固定拓扑：deferred geometry → ao → light → transparent → tonemap、阴影基础 pass | 不把 transmission 变成无条件固定 pass；不为单个资产加专属 pass |
| **渲染图 Lua 扩展** | 实验/整图变体、项目专属拓扑、可调的质量策略（如透射颜色副本分辨率、模糊层级、折射强度）；scene profile 的实体/灯光/相机/剖视覆盖 | 不把标准材质能力只做成 Lua；一个特性只能有一个 plan owner |
| **CellMap / 编辑器（rlgame/rleditor）** | 地图 doc、每图“基础风格”数据、撤销/重做/保存/脏判断、面板控件、可视化剖视规则 | 不直接碰 Vulkan/registry/shader；不把调试参数面板当编辑器写回路径 |
| **资产语义（glb + extras）** | 标准材质扩展、闭合薄壳玻璃、角/法线约定、隐藏组名/inward_normal/cutaway_default_hidden/light_persists | 不让建模写 RGL 内部 pass/binding/shader；不重复把物理参数抄进 sidecar |
| **app 接线（rgl/app）** | 唯一“编辑器 doc → 渲染器状态”的翻译层：基础风格 → 现有 SceneEnv/Light/SceneConfig；可见性策略 → 主相机隐藏集合；特性激活 | 不在 app 里再造第二套风格/规则；渲染器内核不反向 import app/rlgame/rleditor |

一句话：**渲染器只消费中性数据和特性目录；CellMap 只拥有作者数据和编辑命令；中间由 app 适配层
单向投影。标准材质语义住 glb 标准扩展，剖视“隐藏但参与渲染”是渲染器的独立可见性通道，不是
建模把墙删掉。**

---

## 1. 当前实测结论（开工基线）

在 `strixhalo-gentoo`（AMD Radeon 8060S / RADV）上用 `two_story_interior` 做过首轮 RGL 实拍：

- RGL 加载器原先只接受 `VEC3 TANGENT`，标准 glTF 的 `VEC4 TANGENT` 直接报
  `malformed TANGENT attribute`；已临时修为读取 `VEC4` 并保留 w 手性，正式落地需要带测试。
- 玻璃 `M_GlassWindow` 是 `OPAQUE + KHR_materials_transmission/ior/volume`，引擎不解析扩展，
  被当普通不透明 PBR，窗户是白色板，看不到窗外花园。这是画面差距最大的一项。
- 灯罩 `M_LampShadeLinen` 的 `transmission=0.3` 同样被忽略，而且灯罩几何会把内部点光的 RT 硬阴影
  整块挡住；`point_shadows="rt"` 开/关时房间亮度差异很大。点光照亮链本身是通的（日志
  `pointLights=3`，单独点光实拍有照明），但被不透明灯罩和未标定的环境光掩盖。
- RGL 的环境 SH 天空光不做遮挡，整个室内被均匀打亮；Cycles 预览有真正的遮挡和暖色点光对比。
  测试配置的 `environment/sun/exposure` 与 Cycles 参考也不是同一套标定，相机 FOV（默认 45° 对
  55°/74°）和色调映射（ACES 对 AgX）也不同。
- 法线贴图方向相反：资产是标准 glTF `+Y`（OpenGL 约定），RGL `decodeNormalDx` 仍翻 G。
- `textures[]/images[]` 间接层：这份资产碰巧 `textures[i].source == i`，所以没暴露；换一份标准
  资产仍会读错图片。`M_RugKilim` 用了 `CLAMP_TO_EDGE`，当前共享 sampler 也不支持逐材质 wrap。
- clearcoat / sheen 完全未实现；AO 的 ORM R 通道采样了但未施加。

这些事实决定：渲染能力补齐不是“把玻璃调成 alphaMode=BLEND”这种资产侧补丁，而是标准 glTF
加载 + 材质扩展 + 可开关的透射特性 + 点光/阴影修正 + 剖视可见性通道。

---

## 2. 目录与边界（编辑器 / 渲染器分离）

### 2.1 模块归属

```text
rgl/base/                         # 内核公共数据/纯数学（零设备、零 ECS、零编辑器）
  gltf_loader*.cppm               # 标准 glTF 解析：TANGENT VEC4、textures/samplers 间接层、
                                  #   材质扩展字段、节点 extras 可见性元数据；输出 GltfPrimitive
  scene_visibility.cppm           # （新增，可选）纯函数：可见性策略 + 相机 + 资产组元数据 → 隐藏组集合
  asset_profile*.cppm             # sidecar（物理参数不双写；只放计数/尺寸/风格键等资产事实）

rgl/scene/                        # 资产表 / 纹理 / 材质 / 图特性装配
  texture_pool.cppm               # 纹理解码/上传 + 每纹理 sampler（wrap/filter）元数据处理
  model_importer_impl.cppm        # GltfPrimitive → MaterialAsset / AssetTable（含扩展参数字段）
  render_graph_features_catalog.cppm
  render_graph_feature_compiler_plans*.cppm
                                  # 新增 material.transmission 等特性的 catalog + plan/ops
  render_graph_builtin.cppm       # 只放所有图都需要的基础拓扑；不为 transmission 塞固定 pass
  shaders/                        # transparent / pbr / deferred_geometry / point_shadow / normalmap
                                  #   及 material 扩展字段的反射契约；不 import 任何编辑器类型

rgl/app/                          # 组合根：唯一连接编辑器 / 资产 / 渲染器的地方
  main_cell_map.cppm              # doc → placements 投影；新增 doc 风格/可见性投影调用
  main_cell_style.cppm            # （新增）基础风格 → SceneEnv/Light/环境/曝光/AO；可见性策略 → 隐藏组
  main_assets.cppm                # 加载资产，提取扩展/可见性元数据；特性自动激活依据
  main_scene.cppm / main_graph.cppm
                                  # 图装配、特性激活、可见性掩码/渲染图接线
  main_cell_map_probe.cppm        # 无头编辑器验收探针（不能只有 wx 按钮路径）

rgl/game/mesh_editor/             # rlgame：游戏领域/doc 模型/序列化，纯 CPU，不 import 渲染器
  mesh_cell_map.cppm              # CellMap + 可选 CellStyle（基础风格/cutaway 规则）+ 校验
  mesh_cell_map_io_*.cppm         # Lua wire format；style 段解析/规范化输出；版本迁移
  mesh_cell_edit.cppm             # 可撤销命令（含 style 修改命令）
  mesh_cell_apply*.cppm           # Placement/doc → 游戏领域投影结果（不依赖 rleditor）
  mesh_play_rules / play_script   # 规则/试玩；剖视规则与编辑器共用同一份纯函数

rgl/game/editor/                  # rleditor：编辑器生产/工具/协议/UI，依赖 rlgame
  mesh_cell_session.cppm          # doc 权威副本 + 撤销/重做/保存/脏哈希（style 也在 doc 内）
  editor_protocol*.cppm           # wx ↔ 引擎类型化协议；新增风格编辑队列/观测字段
  editor_cell_style_panel.cppm    # （新增）基础风格面板；不 import 渲染器/原生 wx 只在本模块实现单元
  editor_cell_panel.cppm          # 挂接风格面板入口；保持每文件行数红线
  param_bridge / param_pages      # 现有调试参数面板是运行期调试面，不改造成 doc 写回路径
```

**硬边界（建议写进机器检查/测试）：**

1. `rlbase / rlgfx / rlscene / rlframe` 不 import `rlgame` / `rleditor`；渲染器不认识 `CellMap`、
   `CellStyle`、`EditorProtocol`、`hide_group` 的业务名。
2. `rlgame` 不 import 渲染器/设备；`mesh_cell_map` 不 import `scene_config` 的具体渲染结构
   （doc 保持纯值；由 app 做映射），避免编辑器文档模型绑死渲染配置类型。
3. `rleditor` 只经 `EditorProtocol` 与引擎线程通信；不直接拿 `registry` / `VkDevice` / 渲染器对象；
   风格编辑只写 doc，不写 registry（单向数据流：doc → 引擎）。
4. 资产物理语义只在 glb 标准扩展；sidecar 只保留既有白名单与引擎路由风格键，不复制
   transmission/ior/volume 数值；可见性组来自 glb 节点 `extras`，sidecar 不加第二份。
5. 一个渲染特性只能有一个 plan owner（C++ plan 或 Lua plan）；`material.transmission` 先定一个
   owner（建议 C++ plan，稳定后再评估是否需要 Lua 质量变体）。

### 2.2 数据流

```text
建模/资产（glb 标准扩展 + node extras）
      │  loader 解析
      ▼
GltfPrimitive / AssetTable（中性渲染数据：材质扩展、可见性组、纹理/sampler）
      ▲
      │  启动/装配
rgl/app  ◄──── EditorChannel doc 快照（CellMap + CellStyle + 剖视规则）
      │            ▲
      │            │ 单向：doc → 引擎；回程只有 ApplyReport/观测
      │        CellMapSession（rleditor，doc 权威 + undo/redo + save/dirty）
      │            ▲
      │        EditorProtocol 命令 FIFO（含 SetStyle）+ 观测快照
      │            ▲
      │        CellMapPanel / StylePanel（wx）
      ▼
SceneConfig / SceneEnv / Light / VisibilityMask / RgGraphState（渲染器状态）
      │
      ▼
render_list → GPU cull / shadow / deferred/light/transparent passes / TLAS / RTGI
```

---

## 3. 渲染能力工作流（按依赖顺序）

### R0 标准 glTF 加载补齐（rlbase + texture_pool，先于画面特性）

1. **TANGENT VEC4**：正式修复 `gltf_loader_impl.cppm` 的 TANGENT 读取（标准 glTF core 是
   VEC4：xyz 参与 `resolveVertexTangents`，w 作为手性；缺 TANGENT 仍按 UV 累加生成并 warn）。
   仓库既有 bistro 资产是历史 VEC3 TANGENT（无 w）：作为显式兼容形态接受，w 按 UV Jacobian
   推，保住旧资产回归锚；其他分量类型 / 坏值整体失败。加单测覆盖 VEC4 / VEC3 兼容 / 坏值 /
   手性行为；用 two_story 全套资产验证加载无缺失告警。
2. **标准纹理间接层与 sampler**：loader 解析 `textures[]` → `images[]` 与 `samplers[]`（wrapS/T、
   filter），`GltfPrimitive` 存 texture/image 解析后的引用与 sampler 信息，不再假设
   `texture index == image index`；`texture_pool` / 模型管线条目支持每材质 sampler（至少
   `REPEAT` 与 `CLAMP_TO_EDGE`，`M_RugKilim` 需要），同时保持现有默认场景绑定/逐位不变。
3. **法线约定标准 `+Y` + 显式兼容标记**：默认按标准 glTF/OpenGL `+Y` 解码（把
   `decodeNormalDx` 的 flip-G 改为标准解码；保留 BC5 Z 重建，中性纹理仍是 `(0,0,1)` 不动点）。
   旧 DirectX 法线资产只能通过 sidecar 显式登记 `asset.normal_convention = "dx"` 选择旧路径；
   缺省值 = `"gl"`，不按资产名/材质名/目录猜。loader 把约定写入 `GltfPrimitive`（进
   normal 解码开关/材质字段），单测覆盖 `"gl"`/`"dx"` 与未知值拒绝；旧 bistro 资产在
   sidecar 补显式标记后保画面，不埋 shader 自动双约定。
4. **材质扩展解析**：`fillMaterialFields` 读取并写入 `GltfPrimitive`：
   - `KHR_materials_transmission`（`transmissionFactor`）
   - `KHR_materials_ior`（`ior`，默认 1.5）
   - `KHR_materials_volume`（`thicknessFactor`、`attenuationDistance`、`attenuationColor`）
   - `KHR_materials_clearcoat`（`clearcoatFactor`、`clearcoatRoughnessFactor`）
   - `KHR_materials_sheen`（`sheenColorFactor`、`sheenRoughnessFactor`）
   - 已有 `KHR_materials_emissive_strength` 保持 `emissiveFactor × strength` 语义。
   扩展字段同时进入 `MaterialAsset` 与 per-object 扩展表，**不得**再用 `alphaMode=BLEND` 或
   sidecar alpha 覆盖伪造透射。
5. **节点可见性元数据**：loader 保留节点 `extras` 中可见性元数据（至少 `hide_group`/`hide_kind`/
   `hideable`/`cutaway_default_hidden`/`inward_normal`/`light_persists`）到 `GltfPrimitive` 的中性
   字段（按 node → mesh/primitive 映射）。这属于资产事实，不引入 CellMap 类型。

**判据**：`tests/` 里合成 glTF 的 loader 单测（VEC4 TANGENT、textures 间接层、sampler、扩展字段、
extras）；two_story 9 个 glb 全部加载成功，日志中的纹理/normal/ORM/材质计数与 manifest 对账一致。
旧资产默认画面由 `just regress ab --aa off` 守住（旧 DirectX 资产补齐显式标记后逐位不变）。

### R1 材质扩展着色（clearcoat / sheen）与 per-object 扩展表

1. **扩展表布局**：不要把 transmission/clearcoat/sheen 硬塞进 `ObjectDraw` 把既有 stride 和后续
   scene data 区全部挤走；建议在 scene data 尾部追加一张 per-object **材质扩展表**（按
   `objectIndex` 索引），旧区偏移与既有哨兵/静态断言不动。字段按使用方分组（transmission/ior/volume、
   clearcoat、sheen），零值 = 无扩展 = 老场景路径。
2. **pbr.slang 共享着色核**：`light.frag` 与 `transparent.frag` 继续共用同一份 GGX/IBL/多灯循环；
   加 clearcoat 镜面层（能量分配 + clearcoatRoughness）与 sheen 掠射项（Charlie/布料模型近似），
   只在扩展非零时计算。零扩展分支要有逐位锚证明不改变老场景输出（`just regress ab --aa off`）。
3. **材质类别路由**：`style="glass"` 只作为管线/调试路由提示；真正的“是否透射”由
   `transmissionFactor > 0` 等标准扩展决定。deferred 段只负责不透明材质；透射材质不能留在
   `deferred_geometry` 里当不透明 PBR。

**判据**：陶瓷 clearcoat、织物 sheen 在两张验收图上可见；无扩展的 bistro 出厂图逐位不变；
VVL 0 error；`just gates` 绿。

### R2 `material.transmission` 特性（标准透射/折射/体积）

**形态裁决**：不做内置 base pass，做 **catalog + plan/ops 的特性**（id `material.transmission`）。

- **激活**：场景解析到任意 primitive 有 `transmissionFactor > 0` 时，由特性解析器自动激活；
  不设“强制关”特性门（已拍板不做特性关/开 A/B 配对臂）。没有透射材质的场景结构上不插 pass、
  不领附件，默认画面逐位不变。
- **图的形状**：
  1. `light` 之后、`transparent` 之前插入 `transmission_copy`（或带模糊的来源 pass）：
     输入 `scene_hdr`（sampleRead），写一个 `transmission_color` 离屏附件（RGBA16F；分辨率策略
     特性参数化，例如全分辨率 v1 / 半分辨率+blur 后续）。
  2. `transparent` pass 增加对 `transmission_color` 的采样输入（svPosition/屏幕坐标），用于
     透射表面；透明 pass 仍写 `scene_hdr`，现有 BLEND 行为不变。
  3. 透射材质（`alphaMode=OPAQUE` + `transmissionFactor > 0`，以及灯罩这种 `transmission=0.3`）
     被路由到透明段的前向着色变体，不写 G-buffer、深度只测不写；按远→近排序。
- **着色口径（v1）**：
  - 透射像素输出 = 直接/IBL 反射项（Fresnel，F0 由 IOR 推导）+ 透射背景颜色 × 体积透射率；
    不叠加普通漫反射 albedo（玻璃不是白色漫反射体）。
  - 折射偏移：用视角、法线、IOR、厚度做屏幕空间偏移采样（窗玻璃接近平面时可近似为 0，但仍保留
    IOR/Fresnel）；`volume` 用 Beer–Lambert（`thicknessFactor`、`attenuationDistance`、
    `attenuationColor`）给透射颜色染色。
  - **阴影语义（光栅 vs 光追分开）**：光栅 CSM 收集不把透射表面当投射体（阴影贴图里不写它）；
    光追保留其在 TLAS 内并投影——点光 1SPP 阴影射线命中透射面时按 transmission（及体积透射率）
    衰减后继续（确定性权重口径），不把灯罩/玻璃当全遮挡；RTGI 的太阳/天空可见性同样按透射面衰减。
    这与 `alphaMode=BLEND` 的现有行为不同：标准透射是独立路径，不混走语义；现有 BLEND 摇杆保持原样。
- **点光/透明段**：
  - `transparent.frag` 当前给 `shadeLights` 传 `float4(1.0)`，不消费点光可见度；至少让透射表面
    也能接收点光阴影（与 light pass 同样的 `point_shadow` 附件绑定/var 适配），否则灯罩/玻璃上的
    点光关系不一致。
  - **灯罩内点光**：`point_shadow.frag` 命中表面时，若命中实例材质有 transmission，按透射率衰减
    后继续追（1SPP 确定性权重口径），而不是被不透明灯罩完全挡死；实现经 TLAS 实例 custom index →
    材质扩展表查透射率/体积透射率。最终语义来自标准 transmission，不做“标不投影遮挡”的过渡方案。
- **Lua plan 只做变体**：质量档/副本分辨率/折射强度可后续以特性参数或 Lua plan 参数化；标准
  默认行为由引擎 owner 提供，不要求每个资产/场景写 Lua。

**判据**：two_story `ground/upper` 验收图透过窗玻璃可见花园（草地/石板/小屋/树/石墙至少 3 类）；
灯罩可见暖色自发光且透光；无透射材质场景 `just regress ab --aa off` 逐位不变；`just smoke` +
VVL/同步验证 errors=0；自定义图没有透明段时特性解析给出结构化拒绝而不是静默黑屏。

### R3 光照标定、点光与验收场景

1. 为 two_story 建立 RGL 侧场景档/验收配置（不修改资产）：环境 HDR/强度、太阳方向/颜色/强度、
   exposure、AO、3 盏点光的 RGL 强度/范围、相机 FOV（ground 55° / upper 74°）、`wet.strength=0`、
   `point_shadows="rt"`（或按对比档关闭）、RTGI/AO 选项。
2. 做同构建对照读数（同一目标构建各档；不做“特性关/开”A/B 配对臂）：
   - 3 盏点光全开 vs 全关（验证点光贡献不是被环境淹没）；
   - 只开 ground 吊灯、只开 upper 灯、只开台灯，检查 `point_shadows` 与灯罩透射；
   - 对比 Cycles `previews/{ground,upper,exterior,garden,cutaway_*}.png`，记录差异项而不是硬追像素。
3. 已知环境 SH 不做遮挡会使室内偏亮：计划将其作为“室内场景标定”的一部分处理（调低环境强度 /
   使用 RTGI 遮挡 /记录为已知近似），不把它混进透射特性里；若需要真正的天空遮挡另立特性。

### R4 剖视 / 主相机可见性（JRPG 室内专用语义）

用户要求：**JRPG 常用“隐藏天花板 + 靠近相机的两面墙”，但隐藏不代表不参与渲染**。渲染器侧要
提供中性的可见性通道，编辑器/game 侧提供策略。

**按层剖视（2026-12-18 改口，替代早期“按层独立场景档”草案）**：资产 `previews/cutaway_ground.png` /
`cutaway_upper.png` 的做法是**完整场景里按主相机可见性隐藏另一层**（「render_previews_blender.py」的
`apply_cutaway` 把另一层建筑、`*_upper`/`*_ground` 家具与吊灯的 `visible_camera` 置 false，仍参与
GI/阴影/反射），不是把另一层从场景删除。RGL 沿用同一语义：

- 场景档 `entities[].visibility_group`（非空字符串，可缺省）是中性实例级可见性组名；`registerScene`
  给该实体全部 primitive 挂 `VisibilityGroup` 组件（空 = 旧场景零额外组件）。
- `SceneVisibilityPolicy::manualHiddenGroups`（来自场景档预览 `cutaway.hidden_groups` 或 CellMap
  基础风格同名块）同时匹配资产节点 `hide_group`（仅 `hideable` 组）与实体 `visibility_group`
  （整条实体，含 `hideable=false` 的 main 结构/家具；自动规则不隐藏实体组）。两层组名共用一个
  列表，组名按实际命名避免冲突。
- 场景档预览用顶层 `cutaway = { enabled, auto, hidden_groups }` 块（`SceneConfig::cutaway`）作为
  剖视基线；CellMap doc 的 `style.cutaway` 在场时覆盖基线、未写 cutaway 字段时沿用基线，撤销/清除
  回到基线。纯场景档（无 `data/cell_map.lua`）走基线即可出按层剖视图；若用 CellMap 文档跑
  two_story 草稿档，空 `placements` 会把摆放池停到 y=-50（空地图语义），不能拿来验剖面构图。
- 只过滤主相机 opaque/transparent 收集、picking 身份与 GPU cull 掩码；阴影 caster 收集在隐藏判断前、
  TLAS/GI/点光阴影不经过该过滤，灯实体不挂 `VisibilityGroup` 所以 `light_persists` 由构造保证。
- 分层：**渲染器只支持隐藏**（render_list 消费中性 `HiddenObjectSlots` objectSlot 掩码，只做成员判定）；
  **编辑器/游戏运行时负责给出隐藏语义**——`CellMapStyle.cutaway` 经 app `main:cell_style` 投影成
  `SceneVisibilityPolicy`，postCamera 阶段按当前相机与 `sceneObjectHidden` 解析成 `HiddenObjectSlots`；
  场景档 `cutaway` 块只作为纯场景预览的运行时基线策略，同样走这条投影，不是渲染器输入。
- `two_story` cutaway 配置：给一楼建筑/家具/吊灯标 `layer_ground`，二楼建筑/家具/吊灯标 `layer_upper`，
  花园不分组；`cutaway_ground` 档的 `cutaway.hidden_groups` 写 `layer_upper`，`cutaway_upper` 写
  `layer_ground`（均为升序唯一字符串列表）。渲染器/CellMap 不认识 ground/upper 或层号规则。

1. **渲染器可见性掩码**（rlgfx/rlscene）：
   - 资产加载后，`GltfPrimitive` 携带中性可见性元数据：可见性组 id/名称、`inward_normal`、是否可隐藏、
     默认剖视隐藏、`light_persists`。
   - `render_list` 在收集 **主相机** opaque/transparent 段时，按当前帧的隐藏组集合过滤；GPU culling
     候选也按同一掩码处理（隐藏物体不占主相机 draw）。
   - picking pass 的 `.drawSource = opaque` 且借主 opaque depth ⟹ 自动继承主相机 opaque 的可见性过滤与
     透射材质路由（被隐藏组/透射材质不写 `object_id`）；若将来 picking 改成独立全集 drawSource，
     必须同步带上同一掩码。
   - **阴影/GI/反射的可见性独立**：
     - shadow caster 收集 **不**看主相机隐藏掩码（隐藏墙/天花仍投影、挡天光）；
     - TLAS 构建仍包含全部几何（RTGI、点光阴影、光追反射仍看得到隐藏墙/天花）；
     - `light_persists=true` 的节点组隐藏时只隐藏网格，不删除灯实体（点光继续照明）；
     - 已知边界（写进方案/验收）：SSR 走主深度缓冲，隐藏几何不在主深度里，所以 SSR 看不到被隐藏
       几何的反射；需要“隐藏物体参与屏幕空间反射”时另开反射可见性预深度或走 TLAS 反射，不假装
       SSR 自动满足。
   - 可见性掩码是中性概念：渲染器不知道“ceiling”是什么，只收到一个 group id 集合。
2. **剖视策略**（纯值、可测，放 `rlbase/scene_visibility` 或 `rlgame` 共享层）：
   - 自动规则：`cutaway_default_hidden` 组（ceiling / pendant 等）默认隐藏；墙按
     `dot(inward_normal, 室内中心→相机水平方向) < -0.2` 隐藏靠近相机的 1–2 面；支持手动覆写集合。
     （房间中心来源、1–2 面裁法、`hideable`/`hide_kind` 各自语义 = P3 实现期当场设计并回写本节。）
   - 同一份规则在 CellMap 编辑器相机、游戏试玩相机、场景档预览中复用（规则只有一份，不写第二套）。
   - 编辑器面板暴露的也是“自动剖视 / 手动隐藏组列表”，不直接暴露渲染器内部 mask 位。剖视只处理
     当前场景档内已加载的层/组，不跨层判断。

**判据**：two_story `cutaway_ground/cutaway_upper` 机位（完整场景 + 实体层组隐藏）：ceiling/近墙/另一层
实体主相机不可见但仍挡天光/投影/参与 GI/TLAS；隐藏吊灯灯体后点光继续照明；隐藏组/隐藏层不进主相机
draw/`object_id`，但仍在 shadow caster/TLAS/GI 列表（单臂结构判据；不做正常/隐藏两臂逐像素配对，
画面对照 Cycles 参考并写差异清单）。单元测试覆盖掩码通道分离；VVL + 同步验证通过。

---

## 4. CellMap 编辑器接入准备：基础风格

### 4.1 “基础风格”的范围（先拍板，避免变成第二个渲染图）

**v1 基础风格 = 单张地图的基础外观参数 + 剖视规则**，存在 CellMap doc 内，随地图保存/撤销：

| 字段组 | 内容 | 生效代价 | 来源/映射 |
|---|---|---|---|
| `environment` | `hdr`（或预设 id）、`hdr_size`、`intensity` | 强度 = hot；来源切换 = reload（P6 做运行期实时重载，P0–P5 给明确未接/需重载原因） | app → 现有 `EnvironmentConfig` / `LoadEnvCubeMap` |
| `light` | 太阳 `direction`、`color`、`intensity`、`ambient` | hot | app → `SceneConfig.light` / 主光 `Light` 实体 |
| `exposure` | tonemap 曝光倍率 | hot | app → `SceneEnv` / scene header |
| `ao.strength` | AO 强度 `[0,1]` | hot | app → `SceneEnv.aoStrength` / scene header |
| `cutaway` | `enabled`、自动规则开关、手动隐藏组列表 | hot（按相机每帧） | app → 可见性策略 → 隐藏组集合 |

**不在 v1 基础风格里：**

- 逐材质物理参数（baseColor/roughness/transmission/clearcoat/sheen 等）：以 glb 标准扩展为
  唯一真相源；后续只能在材质检查器做空值/场景覆盖，不写入基础风格。
- 逐实体位置/旋转/缩放：属于 CellMap placements（已有摆放工具）。
- 渲染图拓扑、pass 顺序、shader/SPV、TAA/SSR/RTGI 设备形态：属于 runtime/特性目录与渲染器
  调试面板，不进入地图 doc。
- 点光源列表：v1 仍归场景档/后续灯实体化；若以后要做“地图内点光源”应作为新实体类型/摆放
  语义设计，不往基础风格里塞杂项。

> 说明：这里把“基础风格”做成**字段集合**，不先做命名预设系统。以后要预设时，预设文件只提供
> 默认值，落到 doc 的仍是字段值；不造“预设与字段双写”的第二真相源。

### 4.2 数据归属与文档版本

1. `CellMap` 增加可选 `style` 段（`CellMapStyle`，纯值、无指针、无渲染器类型）以及剖视规则；
   `CellMap::operator==`、校验、摘要都包含它。
2. 保存/撤销/脏判断复用现有 `CellMapSession`：风格修改是一条 `CellMapCommand`（带 before/after），
   进入同一撤销栈；`toLuaSource` 规范化写出，`cellMapContentHash` 覆盖风格字段；撤销回保存点变干净。
3. 序列化版本：`cell_map_version` 升 **v2**（新增可选 `style`/剖视字段）。**v1 不做迁移，读取器
   直接明确拒绝**并点名当前版本与要求版本（旧室外地图后续重做，不写迁移代码、不静默补默认
   style）；v2 中风格段缺省 = 不覆盖场景档/资产默认。往返/拒绝用例进 P4 文档测试。
4. 风格字段校验：有限数、`exposure > 0`、`ao.strength ∈ [0,1]`、`environment.intensity ≥ 0`、
   太阳方向非零等；非法值在 doc 解析/编辑入口报结构化错误，不静默 clamp 成另一个样子。
5. 旧场景向后兼容：没有 `style` 段的地图完全沿用现有 scene config / sidecar 默认；出厂配置无
   `cell_map.lua` 的场景仍然逐位不变。

### 4.3 app 适配层：doc → 渲染器状态

新增/扩展 rgl/app/main_cell_style.cppm（或并入 `main_cell_map` 的投影调用，但职责分开更好）：

- 在帧首 `takeDoc → parse → apply` 链里，除了 placements 还应用 style 与 cutaway 策略：
  - `environment.intensity`、`exposure`、`aoStrength`、太阳 `Light` 字段直接写入现有运行期状态；
  - `environment.hdr/hdr_size` 改变：P5 先返回可归因的“环境来源实时重载尚未接入/需要重载”
    状态，不能悄悄无效；P6 接入运行期实时重载后由统一 reload 路径重上传/切换（见 P6）；
  - cutaway 策略 + 当前相机 → 通过共享纯函数算出隐藏组集合 → 写入渲染器可见性输入。
- 适配层只依赖 `CellMapStyle` 的纯值和渲染器既有中性状态类型，不把 `CellMap`/`EditorProtocol`
  带进渲染器模块。
- `ApplyReport`/状态行补充“风格已应用 / 被拒绝原因 / 需要重载”的归因；编辑器读观测显示。

### 4.4 编辑器协议与面板准备

1. **协议**（`editor_protocol`）：
   - 风格修改是 **doc 编辑**，走现有命令 FIFO 的同一顺序（与摆放修改、Undo/Redo 交错正确），
     不是 `EditorIntents` 的 last-write-wins（那是工具/跟随状态），也不是调试 `ParamBridge`。
   - 增加类型化的风格编辑命令（字段 id + 值，或整份 `CellMapStylePatch`；接口按已有 lua/protocol
     类型化纪律，禁止字符串键命令流），并扩展观测快照让面板拿到当前风格值（撤销/重做/加载后
     能回显）。
   - 连续拖动（滑杆）先在 UI 侧合并，松手提交一条命令；若需要拖动实时预览，再设计独立的
     preview 意图（不写 doc、不进撤销栈），不要把每次鼠标移动都塞进撤销栈。
2. **会话与命令**（`mesh_cell_session` / `mesh_cell_edit`）：
   - `setStyle` / `patchStyle` 产出 `CellMapCommand`，复用 apply/revert/commit/发布序号；
   - 无变化不发布、不入栈；非法值拒绝并给原因。
3. **面板**（新增 editor_cell_style_panel.cppm，CellMapPanel 负责挂菜单/入口）：
   - 基础风格页：环境强度、太阳方向/颜色/强度、ambient、曝光、AO 强度；环境来源切换显示
     其生效代价（P6 前为“待接入实时重载”，P6 后为 reload/切换状态）。
   - 剖视页：自动剖视开关（隐藏天花 + 近相机墙面规则）、手动隐藏组勾选（组名来自资产可见性
     元数据，而不是硬编码 `ceiling`/`wall_n`）；预览和试玩共用同一规则。
   - 每项显示当前值、生效代价（hot/需要重载）和拒绝原因；不增加“修改 shader/图拓扑”控件。
4. **资产目录准备**：
   - 现有 `PlacementAssetCatalog` 只读 sidecar 尺寸/groupId；需要把从 glb 节点 extras 提取的
     可见性组元数据（组名、inward_normal、默认剖视隐藏、light_persists）送到编辑器资产条目
     （`EditorAssetEntry` 或 style panel 查询面），供面板展示可选隐藏组；
   - 元数据来源只有 glb extras 一份，sidecar 白名单不新增重复字段。

### 4.5 剖视与编辑器相机的一致性

- CellMap 编辑器里的轨道/自由相机和游戏试玩相机都可能触发自动剖视；两者调用同一个
  `scene_visibility` 纯函数，输入只有相机位置、房间中心/地图原点、资产组元数据与策略，输出隐藏组
  集合；编辑器不单独写一套墙判定。
- 隐藏只作用于主相机色/深度绘制；编辑器拾取仍对 doc 求交（与渲染可见性无关），选中的隐藏部件
  在面板上仍可见/可编辑，但视口按剖视规则不画主相机图像。

---

## 5. 实施批次

### P0 现场与契约（先行）

- 保留/补正式 TANGENT VEC4 修复与单测；把 two_story 资产作为外部验收夹具（不放 repo 大文件；
  记录本机路径/复制规则，验收配置可放 `qa/configs` 或临时配置目录）。
- 落地已拍板契约：对象材质扩展表形态、normal 默认 `+Y` + sidecar 显式 `"dx"` 兼容标记、
  `cell_map_version = 2`（v1 直接拒绝不迁移）、基础风格字段集合、环境来源实时重载放到 P6。
- 建回归锚：无透射/无可见性掩码时旧场景 `just regress ab --aa off` 逐位锚；two_story 当前 RGL 实拍
  只作现状记录，不作回归/对照基准（已拍板不做特性关/开 A/B 配对臂）。

### P1 标准 glTF 加载与资产元数据（R0）

- TANGENT VEC4 正式化；`textures[] → images[]` + `samplers[]` 解析；normal `+Y` 标准解码 +
  sidecar `asset.normal_convention` 显式兼容标记（默认 `gl`，`dx` 走旧 flip-G）；旧 bistro
  sidecar 补显式标记保锚；transmission/ior/volume/clearcoat/sheen 解析到 `GltfPrimitive`；
  节点 extras 可见性元数据解析。
- 单测 + two_story 9 个 glb 加载日志/manifest 对账；旧资产回归。
- 验收：标准 glTF 资产加载无 malformed/未知扩展丢字段；纹理索引不依赖源与图同号；normal 方向
  与 Cycles 一致；可见性组元数据可从加载结果读到。

### P2 材质扩展与透射特性（R1 + R2）

- 追加 per-object 材质扩展表/绑定；pbr.slang clearcoat/sheen；transparent.frag 透射着色；
  `material.transmission` catalog + plan/ops：`transmission_copy` 附件/pass + transparent 采样；
  透明段点光可见度与点光阴影透射衰减（光栅 CSM 透射面不投；光追 TLAS 保留并按 transmission 衰减）。
- 验收按 `docs/室内场景验收_imgqa.md` 的**单臂口径**：two_story 窗玻璃透射花园、灯罩透光发光；陶瓷
  清漆/织物 sheen 可读（对照 Cycles 参考/人工目检）；点光源 3 盏贡献与灯罩内部点光不被硬阴影完全挡死；
  无透射场景逐位不变；`just smoke`/VVL/`--sync` 通过。

### P3 剖视 / 主相机可见性（R4）

- 渲染器读取中性可见性组元数据；主相机 opaque/transparent 过滤 + GPU cull 同掩码（picking pass 经
  `.drawSource = opaque` 自动继承）；阴影/TLAS/GI 不受主相机隐藏掩码影响；`light_persists` 灯实体保留。
- `scene_visibility` 共享纯函数（自动天花板 + 近相机墙面规则 + 手动隐藏组，含实体级
  `visibility_group` 按层隐藏）；编辑器/试玩接入同一份；隐藏语义 = 只影响主相机可见性，
  阴影/GI/TLAS/灯仍参与（同 Blender 预览的 `visible_camera=False` 口径）。
- 验收：完整场景按层 cutaway 机位截图（ground/upper 各隐藏另一层实体组）；隐藏天花/近墙/另一层
  仍挡天光/投影/参与 TLAS；隐藏吊灯灯体点光仍照明；隐藏组不进主相机 draw/`object_id`；
  可见性通道分离单测/阴性对照；对照验收文档单臂判据。

### P4 CellMap 基础风格（文档/会话/协议层）

- `CellMapStyle` + `cutaway` 规则进入 doc（v2 + 规范化序列化 + 校验）；`CellMapCommand`
  风格编辑 + `CellMapSession` undo/redo/save/dirty/hash 覆盖；风格字段往返/拒绝测试；v1 doc
  明确拒绝（不迁移、不静默补 style）。
- `EditorProtocol` 类型化风格编辑命令（与现有命令 FIFO 同序）+ 观测快照回显；面板 `editor_cell_style_panel`
  接入；资产可见性组元数据进 `EditorAssetEntry` 准备。
- 验收：单测覆盖设置/撤销/重做/保存/重载/拒绝/无变化不发布；无 wx 构建仍过编译门；既有面板/探针
  行为不变。

### P5 app 适配与端到端验收

- `main_cell_style`：doc 风格 → 现有运行期状态（hot 字段即时生效；环境来源切换在 P5 给明确
  未接/需要重载归因，P6 替换为实时重载）；cutaway → 可见性隐藏组；特性激活与渲染图接线。
- 无头编辑器探针：CellMap 里修改基础风格（曝光/太阳/环境/剖视）、撤销/保存/重开、观察
  ApplyReport 与截图；two_story 机位 RGL 截图对照 Cycles 参考。
- 跑 `just gates` 六步逐条退出码；更新 `docs/技术概念.md` 索引入口、必要的 skill/注释与读数。

### P6 环境来源运行期实时重载（后期）

- 为 `environment.hdr/hdr_size` 做运行期替换通道：新文件校验/解码/重投影/上传到新的 cubemap
  资源后原子切换引用；失败保留旧环境并给可归因 `ApplyReport`，不出现半套环境/悬空纹理。
- 同步更新依赖环境的状态：环境强度/SH 辐照度系数、天空/IBL 采样引用；若当前 RTGI 烘焙内嵌了
  `skyHdrPath`/天空表，必须显式处理（重烘焙或明确拒绝并提示代价），不能表面换了 HDR、GI 仍用旧天空。
- 面板的来源选择显示 reload/切换状态与失败原因；无头探针覆盖“切换成功/非法文件/切换中断/旧环境
  保留”四条路径。
- 验收：运行中切换 two_story 的环境 HDR，画面与环境照明同步变化；失败不破坏当前画面；VVL/
  `--sync` 通过；默认无切换路径逐位不变。

---

## 5.1 实施期补充裁决（P3/P4/P5/P6，2026-12-18）

- **P3 剖视与可见性**：
  - 渲染器输入 = `scene_context::HiddenObjectSlots`（中性 objectSlot 升序掩码，只由 render_list 消费）；
    **隐藏语义由编辑器/游戏运行时投影**：`main:cell_style` 持有 `scene_visibility::SceneVisibilityPolicy`
    （纯值，rlbase：`enabled/autoRule/manualHiddenGroups/roomCenter`），在 postCamera 帧槽按当前相机调用
    规则唯一实现 `sceneObjectHidden`（= `visibilityGroupHidden` 资产节点组 + `entityVisibilityGroupHidden`
    实体层组）算出槽位表写进 ctx；render_list 只做 `binary_search`，不再 import `scene_visibility`、
    不认识 policy/cutaway/组名语义。资产组的 `hideable=false` 永不隐藏；手动列表**追加**（资产组仅
    hideable 组生效；实体组只认手动列表、自动规则不隐藏它，整条实体含 main 结构/家具都可被层组隐藏）；
    自动规则 = `cutaway_default_hidden` + `kind=="wall"` 且 `dot(inward_normal_xz, normalize(roomCenter→camera)_xz) < -0.2` 的墙。
  - 按层隐藏：场景档 `entities[].visibility_group` 非空 → `registerScene` 给该实体每个 primitive 挂
    `VisibilityGroup` 组件并随 `SceneEntityDesc` 解析（非法空串/非字符串硬拒）；`cutaway.hidden_groups`
    列层组名即隐藏该层主相机可见性，阴影/TLAS/GI/灯保持参与（与 Blender 预览 `visible_camera=False` 同口径）。
  - 房间中心 `roomCenter` 来源 = 装配期扫描可隐藏 `wall/ceiling` 资产的 `Transform×CullSphere` 水平包围盒中心
    （two_story 建筑为 x/z≈0，garden 不参与）；不再依赖场景全局 `SceneBounds`（避免室外资产把中心拉偏）。
  - 主相机隐藏只作用于 `renderListSystem` 的 opaque/transparent 收集与 `cullArgs` 的 GPU 序列掩码
    （`FrameDrawList::hiddenObjectSlots` ← 投影的 `HiddenObjectSlots` → `writeSequenceStaging` 把对应行
    `meshCmdX` 预置 0，cull shader 保留 0；`cull_seq_upload_to_create` dst 相应改 `computeReadWrite`）。
    阴影 caster 收集在隐藏判断之前、TLAS 构建/灯数据不经过该过滤；`light_persists` 由“灯实体独立于几何收集”
    构造性保证。投影挂 postCamera 尾部（相机后、renderlist 前），编辑器改风格或相机移动同帧生效。
  - picking pass（`drawSource=opaque`）改为重放 **opaque + transparent 两段**（`replayClonedPass(..., includeTransparent=true)`）：
    opaque 先写、透明段按远→近后写且深度只测不写 ⇒ `object_id` 成为**主相机全段身份图**；隐藏组已不在 `calls` 中，
    picking 自动继承主相机可见性；非透射 BLEND 也据此可点选。
  - 已知边界不变：SSR 依赖主相机深度，隐藏墙/天花不进入 SSR 反射（需要时另开反射可见性/走 TLAS）。
- **P4/P5 基础风格接入**：
  - doc 的 `style` 是唯一作者数据；`main:cell_style` 是唯一单向投影：装配期捕获基线（SceneEnv/主光四件套/环境来源/房间中心/场景档 `cutaway` 基线策略），
    每份 doc 应用时按“基线 → 在场字段覆盖”重建，避免 patch 删字段后旧值残留；清除覆盖回基线（含剖视回场景档基线、环境来源回基线，必要时重载）。
  - 场景档预览的 `cutaway` 块（`enabled/auto/hidden_groups`）复用同一份 `cutawayPolicyFrom` 语义；CellMap
    `style.cutaway` 未写任何 cutaway 字段 = 不覆盖场景档基线。
  - `cutaway.enabled` 未写但写了 `auto`/`hidden_groups` 时按启用解释；显式 `enabled=false` 优先；
    `auto` 缺省 true；手动组对资产节点 `hide_group` 仍只对 `hideable` 组成立，对实体级
    `visibility_group` 则隐藏整条实体（实例级层标签，自动规则不隐藏实体组）。
  - 环境来源切换（hdr/hdr_size）走 P6 重载；`environment.intensity`/曝光/AO/太阳四件套仍 hot。
  - ApplyReport 成功时在 reason 末尾追加“风格：…”归因；环境来源未生效时同时写状态行 + `EditorProtocol::noteStatus`。
- **P6 环境来源运行期实时重载**：
  - 实现路径 = `env_cube_reload::reloadEnvCubeMapHdr`：CPU 解码/重投影/SH 先于任何 GPU 变更 →
    `vkDevice.waitIdle()` 排空在飞帧 → 复用**既有 env 资源堆槽**上传新 cubemap（不 allocSlot，binding 4/5 烘死的 mapping 继续有效）→
    成功后才替换 `Environment::envAsset`、`setIrradianceSH`、更新 `SceneEnv::mipRange`；sky sampler 槽号不变、
    `ensureSkySampler` 原地重写 maxLod 描述符内容。失败：旧 env/旧 SH 保留（CPU 失败阶段零设备改动；上传失败不 register）。
  - 代价：重载是显式罕见操作，接受一次 `waitIdle` + 全量 6 面重投影/上传；未走 env 磁盘缓存（避免缓存命中路径与失败语义分叉）。
  - **RTGI 边界**：RTGI 烘焙把启动期 HDR 的天空表（skyBase/skyCells/skyUnocc/B-only skyNee 表及其 push 常量）冻结；
    运行期换 HDR 若仍跑 RTGI 会出现“IBL/天空换了、GI 天空仍是旧的”双源。当前实现选择**明确拒绝**：
    `rtgiSkyFrozen`（烘焙 `traceSlots()` 在场）时 `needsReload=true`，ApplyReport/状态行点名需关闭 `rtgi.enabled` 后重启或保持当前 HDR，
    旧环境保留、hot 字段仍应用。未接入运行期天空表重烘焙（成本 = 重跑烘焙/重建依赖 push 与 B-only 表）。
  - 无头探针：`RGL_EDITOR_PROBE=cell-style` / `cell-style-undo`（hot 字段应用/撤销）、
    `cell-style-env` / `cell-style-env-undo`（合法 HDR 切换/切回）、`cell-style-env-bad`（缺文件失败保留旧环境）。
    实测（mesh_cell 配置，rtgi.enabled=false）：`cell-style-env-bad` 截图与仅 hot 风格臂逐字节相同
    （证明旧环境保留 + hot 字段仍生效）；`cell-style-env-undo` 截图与基线撤销臂逐字节相同；`--sync` 0 hazard。
    two_story 草稿档（rtgi.enabled=true）实测 `cell-style-env` 被拒绝并给出上述归因；同一档覆盖
    `rtgi.enabled=false/rtgi.realtime=false/denoise_shape=false/ao.mode="ssao"/point_shadows="off"` 后
    `cell-style-env` 成功重载（复用 res slot 4212，日志无 error，截图 `p6_two_story_env_switch.png`）。
    P3 剖视：two_story 草稿档静态 doc style.cutaway 臂 `--sync` 0 hazard、`cull_replay="gpu_sync"` 与 CPU 臂
    截图逐字节相同；`diagnostics.picking=true` 下透明段重放 0 hazard。
  - 按层剖视实测（2026-12-18）：two_story 完整场景用场景档 `entities[].visibility_group`（`layer_ground`/
    `layer_upper`）+ 场景档 `cutaway` 块（ground 隐藏 `layer_upper`、upper 隐藏 `layer_ground`，auto=true）出图：
    `two_story_cutaway_ground.png` / `two_story_cutaway_upper.png` 构图与 Cycles `cutaway_*` 参考一致（一楼隐藏二楼全部
    实体、二楼隐藏一楼全部实体，同时天花板/近相机墙/吊灯灯体按资产组隐藏、花园保留）；ground 臂 `--sync` 0 hazard、
    `cull_replay="gpu_sync"` PASS。⚠ 早先记录的“two_story 草稿档静态 doc style.cutaway 臂截图同哈希”用的是空
    `placements` 的 CellMap 文档，会把场景 57 个池槽停到 y=-50，画面只有环境背景；它只证明了同步无 hazard，
    不能算剖视构图验收，已由本条场景档按层实测取代。

---

## 6. 验收清单（本计划完成时）

**渲染能力**
- [ ] 标准 glTF：VEC4 TANGENT、textures/samplers 间接层、normal 默认 +Y + sidecar 显式
      `normal_convention="dx"` 兼容标记、五个材质扩展解析与渲染；未知/缺失字段行为有测试；
      two_story 全部 glb 加载/对账通过，旧 DirectX 资产补标记后画面不变。
- [ ] 窗玻璃：`M_GlassWindow` 透射可见窗外花园，Fresnel/反射/体积衰减存在；灯罩半透发光；
      不再靠 `alphaMode=BLEND` 伪造。
- [ ] 陶瓷 clearcoat、织物/地毯/灯罩 sheen 可读；AO 强度/天空光照按场景标定。
- [ ] 3 盏点光照明可见且不过曝；灯罩内点光不被不透明外壳硬阴影误挡；`point_shadows` 开/关
      读数有归因（同构建激励对照，不是特性关/开配对臂）。
- [ ] 无透射/无扩展场景默认画面逐位不变（`just regress ab --aa off` + 出厂 smoke）。
- [ ] `material.transmission` 是 catalog+plan 特性，缺透明段/缺环境等前置有结构化拒绝；未写死进
      builtin base desc。

**剖视 / 可见性**
- [ ] 主相机隐藏掩码与阴影/TLAS/GI 独立：隐藏 ceiling / 近相机两面墙仍在阴影、GI、TLAS 反射中；
      隐藏吊灯几何仍保留其点光。
- [ ] 自动规则（ceiling + 按 `inward_normal` 选近墙）与手动隐藏组都可用；编辑器与游戏共享同一
      纯函数；不把 SSR 深度局限藏起来（写清已知边界）。

**编辑器 / 渲染器边界**
- [ ] 渲染器内核零 CellMap/Editor 类型 import（检查/测试/清单）；app 适配层唯一翻译点。
- [ ] 基础风格字段在 CellMap doc 内可编辑/撤销/重做/保存/重载/脏判断；`cell_map_version=2`，
      v1 doc 明确拒绝不迁移；非法值与重载代价可归因；面板不碰 registry/Vulkan/调试 ParamBridge。
- [ ] P6：环境 HDR 来源切换运行期实时重载（含失败保留旧环境与 RTGI/天空同步处理）。
- [ ] 标准材质物理参数不进文档/ sidecar 覆写；资产节点可见性组来自 glb extras 一份，实体层组来自
      场景档 `entities[].visibility_group` 实例事实一份（不写进材质/资产物理参数）。
- [ ] `just gates` 六步逐条通过；VVL errors=0，新增图形态 `--sync` 无 hazard；相关测试阳性/阴性
      用例齐备。

---

## 7. 明确不做 / 已知边界（本计划 v1）

- 不做通用材质节点图、通用场景编辑器、通用 DCC；基础风格只服务当前 CellMap/JRPG。
- 不做嵌套多层透射排序、色散、真实 Caustics、复杂体积光；v1 透射是屏幕空间颜色副本 + Fresnel/
  IOR/体积透射率，不保证多层玻璃的物理精确排序。
- 透射表面的阴影语义：光栅 CSM 下不作投射体；光追（TLAS）下保留并投影，点光第二条 1SPP 阴影
  按 transmission 衰减（确定性权重）；**RTGI 的太阳/天光可见性衰减（P2b-2）尚未接入**——
  RTGI 可见性射线仍把透射面按不透明命中处理（点光阴影已不是这样）。软影/半影规则不在这一批。
  现有 `alphaMode=BLEND` 不受影响。
- SSR 仍依赖主相机深度，隐藏墙体/天花不自动进入屏幕空间反射；需要时另开反射可见性方案。
- 环境 HDR 实时热重载已在 P6 落地（复用 env 槽/失败保留旧环境/状态行归因）；**RTGI 开启时运行期
  换 HDR 明确拒绝**（见 §5.1），需关闭 `rtgi.enabled` 重启或等待后续天空表运行期重烘焙。不做任意环境
  资产浏览器/后台预取队列；不做不经过 `waitIdle` 的无停顿切换。
- 不做 CellMap 多楼层占格/桌面附着/灯实体化（那是 goldensun_assets/two_story_interior/DESIGN.md §8 的独立上游工作）；本计划只做
  渲染能力与基础风格/剖视接入。
