# 骨骼动画（蒙皮 + previous TLAS + 逐物体运动矢量）

> 本文只回答：现状是什么、目标形状是什么、分几段做、每段的验收与回滚、哪些事明确不做。
> 执行时在 §6 逐段写实测读数与偏离，**不要另开进度文档**。
> 台账 = `docs/还债总账.md` 的 **债-194**（previous TLAS，触发条件就是本文）与 **债-35**
> （逐物体运动矢量）。坐标空间的前置裁决在 `docs/相对坐标地基_plan.md` §2.1：蒙皮在资产
> 局部空间做，**不需要**相机相对坐标。

## 0. 决定与本批边界

| 项 | 决定 | 理由 |
|---|---|---|
| 资产 | Khronos `Fox.glb`（CC0 模型 + CC-BY 骨骼/动画 + CC-BY 转换） | 仓库现有资产 **skins 全为 0**；Fox 162 KB、24 骨骼、3 段循环（Survey/Walk/Run），够验收又不进 LFS 大文件 |
| 蒙皮位置 | GPU：mesh shader 里做顶点蒙皮 | 用户拍板；顶点不重传，实例数/顶点数扩展性最好 |
| 动画求值 | CPU：每帧采样 clip → 关节调色板 → 上传 | 采样量小（24 骨骼），CPU 上可单测；GPU 只做逐顶点加权 |
| 本批范围 | 一个角色循环动画 + 光栅/阴影/光追一致 + previous TLAS + 逐物体运动矢量 | 用户拍板 |
| 不复用 meshlet 路径 | 蒙皮资产不烘簇、不走 meshlet 叠加/取代 | 簇包围球是静态烘的，蒙皮后不成立；Fox 本来也没有簇产物 |
| 剔除 | 蒙皮实例**旁路**动态剔除（始终提交） | 逐 primitive 的 `CullSphere` 是资产局部静态球；动画后不可用。代价 = 少剔一个角色，不是正确性问题 |

## 1. 现状（2026-11-22 实测，不是推断）

- **没有任何带骨骼的资产**：`assets/` 下 10 个 glb/gltf 的 `skins` 全为 0，
  `JOINTS_0`/`WEIGHTS_0` 一个都没有。`bistro_exterior.glb` 有一段节点 TRS 动画
  （45 通道，全是 `Lantern_Wind_*` / `StringLight_Wind_*` 的摆动），但加载器**完全丢弃动画**，
  节点矩阵在装载期烘死进 `GltfPrimitive::nodeWorld`。
- **顶点布局**：`ModelVertex` 48B（position@0 / normal@12 / uv@24 / tangent@32），
  schema 单一真相源 = `kdx/shaders/model_schema.lua::vertexLayouts`，CPU 类型由反射生成。
  模型路**去索引展开**（`triangleCount = vertices.size()/3`），按 16 MB 分块上传。
- **读这份布局的 mesh shader 有五条**：`model.mesh`、`shadow.mesh`、`izb_mask.mesh`、
  `meshlet.mesh`、`shadow_meshlet.mesh`（后两条走簇 remap，Fox 没有簇产物 ⟹ 不进）。
- **BLAS 每资产一枚、启动期建一次**：`BlasInput` 只吃 `vertexAddress` / `vertexCount` /
  `vertexStride` / 可选 `indexAddress`，Vulkan 只取每顶点前 12B 当 position。
  `RtAssembly` 的 TLAS 是**单句柄**，`buildTlas` 明确拒绝第二次调用。
- **逐帧 refit 门** `rtgi.dynamic_tlas`（默认 false）只对**同一句柄**重录实例矩阵
  （`mode=eBuild`），BLAS 与顶点都不动。
- **动画 phase 已存在**：`FramePhase::animation` → `animationSystem(rg, dt)`，目前只推进
  全场景 `SceneSpin`（`angle += dt·speed`，另有帧驱动档 `spin_frame_angle`）。
- **速度场只有相机 + 全局自旋**：`velocity.frag` 从深度反投影 + 上一帧 VP + 自旋补偿；
  没有逐物体/骨骼运动。债-35 剩余项②。
- **剔除球是静态的**：`CullSphere` 按节点局部包围球烘死；`Bounds` 是模型根聚合球。

## 2. 目标形状

```
glTF(skins + animations + JOINTS_0/WEIGHTS_0)
  → loader：骨架 / clip / 逐顶点 joints+weights（主顶点布局不变，蒙皮走独立顶点流）
  → animationSystem：每实例采样 clip → 关节调色板（asset 局部空间）
  → scene data 调色板区（CPU 写 staging → GPU）
       ├→ mesh shader：逐顶点 4 骨加权（光栅 + 阴影 + izb）
       └→ skin_positions.comp：写蒙皮后 position 到 per-instance buffer → BLAS refit
  → TLAS：本帧句柄 + 上一帧句柄（双缓冲）→ DI / confidence 链的 g_prevTlas
  → 速度 prepass：用上一帧调色板/对象矩阵写 motion vectors，覆盖相机 pass 的结果
```

### 2.1 顶点与对象表（为什么不动 48B 主布局）

- 主顶点流 `ModelVertex` **保持 48B**：`model_schema.lua` / 生成物 / 五条 mesh shader 的
  步长字面量 / meshlet 顶点池 / BLAS stride 全部不动 ⟹「无蒙皮资产逐位不变」仍由结构保证。
- 蒙皮数据走**独立顶点流**：每顶点 `joints`（u16×4，8B）+ `weights`（u16×4，8B），
  只为蒙皮资产上传一份（`SkinVertex`，loader 已产出）；weights 和恰 65535，shader 端除
  65535。读取用 BDA（`uint64 → 指针` 这套已在 `rtgi_probe_grid` 实测可用）。
- 新增 `ObjectSkin` 表（按 objectSlot，`scene.slang` + schema + 生成物）：
  `skinVertexAddress`（lo/hi 两个 u32）、`paletteOffset`、`jointCount`（0 = 无蒙皮）。
  **不动 `ObjectDraw`**：既有的 52B 布局与其逐字段偏移断言零改动。
- 为什么不是把 joints/weights 并进主顶点：并进去要同时改五条 shader、meshlet 顶点池、
  BLAS stride、`check_spirv_stride` 与**所有**资产的显存；而收益只是少一次 BDA 读。
  独立流让静态路径一个字节不变，蒙皮成本只落在蒙皮资产上。

### 2.2 调色板区（scene data 新区）

- 新增 `jointPaletteTable` 区（`StructuredBuffer<ObjectMatrix>`；与 `ObjectSkin` 表各一条
  SSBO 子范围，binding 号由 shader 声明与 `SceneDataService` 定，34/36–57 已被占）。
  容量 = **2048 条关节矩阵**（×64B = 128 KB；≈32 个 64 骨骼实例）。超出 = 装配期
  **响亮拒绝并点名**，不许静默少蒙皮。
- 一条调色板 = 一棵骨架的 `jointWorld · inverseBind`，**资产局部空间**；实例级对象矩阵
  仍由 `objectMatrixTable` 乘，两者不合并（蒙皮不吃世界坐标）。
- 沿用 scene data 现有的 staging → `vkCmdCopyBuffer` 通路，不新开第二套上传。

### 2.3 动画求值（kdxbase，可在 `just test` 里测）

新模块（动画求值，纯值 + 纯函数，不碰设备；文件名落盘时再定）：

- `Skeleton`：`parents[]` + `inverseBind[]` + 关节名；`AnimationClip`：逐节点/逐路径的
  `times[]` + `values[]` + 插值档（LINEAR / STEP / CUBICSPLINE，本批只做前两档，
  第三档遇到 = 明确报「不支持」而不是当 LINEAR）。
- `sampleClip(clip, time)` → 逐关节局部 TRS；`composePalette(skeleton, locals)` →
  `mat4[]`（父链合成 × inverseBind）。
- 循环时间 `wrapTime(time, duration)`：负数与超长都归一到 `[0, duration)`。
- 验收（doctest）：绑定姿态下调色板 = 单位阵；单关节 90° 旋转的闭式结果；
  关键帧处采样等于关键帧值；循环边界两侧连续；插值中点对已知值。
- **帧驱动档**：`animation.frame_driven`（默认关；QA 截图用）把时间改成
  `frameIndex × step`，与 `spin_frame_angle` 同一条理由——跨进程同帧号必须同一姿态。

### 2.4 光追侧

- 蒙皮实例**每实例一枚 BLAS**（几何不同，不能共享资产的静态 BLAS）。
  `RtAssembly` 的 `blasAddressByAsset` 增加「按 objectSlot 覆盖」的入口；
  TLAS 实例取覆盖地址。
- BLAS 首次构建带 `eAllowUpdate`；之后每帧 `mode=eUpdate` refit，几何输入 =
  `skin_positions.comp` 写出的 per-instance position buffer（BDA）。
- **previous TLAS**：主 TLAS 每帧构建后 `vkCmdCopyAccelerationStructureKHR(eClone)` 到
  **previous 环**（两枚，按帧槽轮换）；主 TLAS 保持单句柄（现有消费者按固定设备地址绑定）。
  AS copy 的 stage 取 `AllCommands`（本机未启 `ray_tracing_maintenance1`，用
  `eAccelerationStructureCopyKHR` 会 VUID）；access 仍是 AS_READ / AS_WRITE。
  `RtAssembly` 暴露 `previousTlasDeviceAddress(frameSlot)` / 句柄给 C2b 的 DI 消费。
- 同步边全部走 `OffGraphSync` 申报-发射账；新增边逐条登记，帧末按 `expectedPerFrame` 对账。

### 2.5 速度场（债-35 的实体运动）

- 现有全屏 `velocity.frag` 保留（相机 + 自旋）。
- 新增**蒙皮/节点动画对象的速度 prepass**：用上一帧调色板与上一帧对象矩阵重算每顶点
  的上一帧 clip 位置，写到同一张速度附件；深度测试 EQUAL ⟹ 只覆盖这些对象的像素。
- 骨骼内部形变因此自动正确（不是只补根节点平移）。
- 下游 TAA / FSR 的输入口径与 `docs/FSR输入契约.md` **一字不改**。

## 3. 分批与验收

每批单独可回滚；上一批不绿不进下一批。

### A. loader + 动画求值（不启设备，无画面变化）

- 加载 `skins` / `animations` / `JOINTS_0` / `WEIGHTS_0`。**本批顶点 stride 仍为 48**：
  joints/weights 先以与 `vertices` 等长的**平行数组**挂在 `GltfPrimitive` 上，渲染路径
  一个字节都不读 ⟹ 「无蒙皮资产逐位不变」在 A 批是构造性的，A 单独可回滚。
  B 批新增独立蒙皮顶点流与 `ObjectSkin` 表，**主顶点布局与五条 mesh shader 的步长不动**。
- Fox 的 NORMAL 缺失（该资产确实没有 NORMAL）→ loader 补面积加权顶点法线，**只在该属性
  缺失时**触发，并在日志点名；既有「缺 NORMAL = 整体失败」改成「POSITION 必需，其余按档补」。
- `Fox.glb` 入 LFS + `cmake/KdxRuntimeAssets.cmake` + 来源/许可文件（照
  `assets/bag/source_attribution.txt` 先例）。
- 验收：`just build` / `just test`（loader 解析 + 法线补全 + 动画求值用例）；
  `just smoke` 与出厂锚逐位不变（A 批没有消费者）。
- 回滚：删资产与 loader 平行数组字段，渲染路径零改动。

### B. 光栅蒙皮（能看见动）

- **三条非 meshlet 的 mesh shader**（`model.mesh` / `shadow.mesh` / `izb_mask.mesh`）读
  `ObjectSkin`：`jointCount > 0` 时从独立蒙皮顶点流取 joints/weights 做 4 骨加权，
  否则走原路径（分支之外零改动）。
- meshlet 两条 shader 不改：蒙皮资产不烘簇（Fox 本来没有簇产物；烘焙入口加显式跳过）。
- 蒙皮函数只写一份（顶点位置/法线/切线三个入口），放进一个共享 shader 模块（落盘时定名）。
- `animationSystem` 采样 clip、写 scene data 调色板区；`ObjectSkin` 由 `renderListSystem`
  按实例填写（无蒙皮 = jointCount 0）。
- 蒙皮实例旁路剔除。
- 验收：`just shot --start-frame N` 两个不同帧的角色区域像素不同；背景区域逐位不变
  （`imgqa` 区域差分）；阴影跟着动（阴影图区域读数）；`just gates` 全绿。
- 回滚：门 `animation.enabled=false`（默认关到本批验收通过）⟹ 走无蒙皮路径逐位不变。

### C. 光追一致（债-194 的几何半）

**C1 设计（2026-11-22 定稿）：**
- **第一版蒙皮位置在 CPU 上算**（从同一份 `composeJointPalette` 出发，只算 position）：
  Fox 1 728 顶点，成本可忽略；换来的是**不需要**为 RT 再造一条 compute 管线 + 4 条同步边。
  风险 = 第二份蒙皮公式（只算 position），用同一份 palette + 单测钉住；将来换 GPU 预蒙皮
  只动这一处（`skinning.slang` 已有 `skinVertex`，加 position-only 入口即可）。CPU 位置
  经 host-visible buffer 上传，barrier 走已由 TLAS 实例数组验证的「host 写 → AS_BUILD」同型边。
- **每动画实例一枚动态 BLAS**：启动期用该 position buffer（12B/顶点、position only）建，
  带 `eAllowUpdate`；每帧 `mode=UPDATE` refit（拓扑不变）。
- **TLAS 地址覆盖**：`TlasInstanceDesc` 加 `blasAddress`（0 = 走启动期资产表），
  蒙皮实例填动态 BLAS 地址；`updateTlasInstances` 消费它。
- **准入合同**：`animation.enabled=true` 且 RTGI 门开时，必须 `rtgi.dynamic_tlas=true`，
  否则启动抛（否则光追侧停在绑定姿态而画面“看起来正常”）。
- 顺序：off-graph 段 **预蒙皮 compute → BLAS update → TLAS update**，barrier 全部走
  `OffGraphSync` 申报-发射账；帧末按 `expectedPerFrame` 对账。
- 验收：`anim_fox` + `proc_ground`，RTGI 开、`dynamic_tlas=true`，两帧的 GI/光追影区
  随姿态变化；VVL 0；门关/`jointCount=0` 时两帧相同（光追停在绑定姿态）。
- 回滚：门关 = 只建启动期静态 BLAS/TLAS，行为同本批之前。

**C2（previous TLAS）**：两枚 TLAS 句柄交替（本帧 build、另一枚保留上一帧），
`RtAssembly` 暴露 `previousTlas()`；帧末交换，barrier 同样进发射账。DI 的 ray-traced
纠正与 confidence 链仍留债-194 剩余项。

### D. 逐物体运动矢量（债-35 ②）

- 速度 prepass + 上一帧调色板环。
- 验收：角色横向走过画面时，速度回读（`imgqa` 或 `/shot` attachment）在角色掩膜内的
  中位速度与「根节点屏幕位移」闭式解一致；骨骼内部像素与逐顶点预测误差给出分布读数
  （不是单一 pass/fail）；TAA/FSR 开时角色边缘不出现历史拖影（区域差分 + 目检）。
- 回滚：门 `velocity.object_motion=false` ⟹ 回到相机 + 自旋口径。

### E. 收尾

- 台账收口：债-194 的几何半结案、DI ray-traced 纠正与 confidence 链**仍留账**（它们
  现在才解除阻塞，不等于做完）；债-35 按实测收窄。
- `docs/架构.md` 的模块表/启动流、`docs/外部资产实测.md` 的资产来源各补一行。

## 4. 明确不做（本批）

- clip 混合 / 交叉淡入 / 状态机 / 事件回调（后续动画系统，另立项）。
- morph target、布料、IK、根运动提取。
- 蒙皮 meshlet 路径（簇包围球与簇 remap 都要按动画重算，另立项）。
- 动画包围盒与蒙皮资产剔除（本批旁路剔除；恢复剔除要动态包围球）。
- DI 的 ray-traced bias correction 与 confidence 梯度链本体（债-194 剩余，几何前置
  由本批解除）。
- 多关节影响 > 4、超过 16 位权重精度的资产（loader 明确报错，不静默截断）。

### 4.1 为什么不用第三方动画库（2026-11-22 用户提问时定案）

先说清手搓的边界：**解析用 tinygltf、数学用 glm，这两层没有手搓**。本批自己写的是
「glTF 的骨架/clip → 我们 ECS 与 GPU 布局」这一层：clip 采样（STEP / LINEAR / 四元数
最短弧 slerp）+ 关节调色板合成（`jointWorld · inverseBind`）。这段是任何引擎都必须
自己写的适配层，换库也省不掉——它左边绑 glTF 语义，右边绑我们的 `ObjectSkin` 表、
scene data 与 mesh shader 顶点流。

候选与不选的理由：

- **ozz-animation（MIT）**：运行时最接近，强项是混合 / 分层 / IK / 重定向。但资产要
  先经 `gltf2ozz` 离线烘成 ozz 自己的二进制格式 ⟹ 多一条构建步骤、多一份资产真相；
  而当前只需要「24 关节 × 3 通道采样 + 乘逆绑定」。
- **ACL（MIT）**：解决压缩/解压与内存带宽，不解决采样正确性；3 段 clip × 21 通道，
  压缩收益为零。
- **Assimp（BSD-3）**：导入器，不提供运行时动画；我们已有 tinygltf。
- **Cal3D / 老引擎的 MD5 加载器**：MD5 是 idTech4 的**文件格式**（md5mesh/md5anim），
  不是库；用它要么把资产转成 MD5，要么在 glTF 之外再养一个导入器，而且它没有 scale
  通道。引它 = 退回更窄的格式。
- 引擎内置系统（Godot/UE）：与各自节点/资源模型绑死，拿不出来。

**重评触发条件（出现即回来看）**：

1. 需要 clip 混合 / 分层 / 状态机 / 重定向 → 先评估 ozz-animation；
2. clip 数量或显存/带宽成为**实测**瓶颈 → 评估 ACL；
3. 外部动画资产格式五花八门 → 评估 Assimp 做导入，运行时仍用本层。

替换面被 `animation` 模块的纯 API 挡住（输入 clip + 骨架，输出 `mat4[]`，零设备、
`just test` 可测）⟹ 将来换实现只动这一层，shader / ECS / scene data 不动。

## 5. 风险与待定

1. **RT 蒙皮的两条路**：首选 GPU 预蒙皮 compute（与光栅共用同一个蒙皮函数，
   数学单一来源）；若图外 compute 的同步边成本/concent 评估不过关，退路是 CPU 蒙皮写
   position buffer（同一份调色板，公式复制一份 → 需一条「CPU vs GPU 逐顶点对拍」的
   doctest 作为防漂移网）。**退路启用必须在 §6 写明。**
2. **alpha-test 材质的历史几何**：债-194 原文的「贵版」还包括上一帧材质/UV。Fox 的材质
   不是 MASK，本批不碰；欠账留在债-194 的剩余项里。
3. **调色板容量 4096 条**是切片值：超出即响亮拒绝。真实场景多角色时再按读数扩。
4. **确定性**：dt 累积的动画时间跨进程不可复现，QA 一律走 `animation.frame_driven`；
   非 QA 默认仍吃 dt。
5. **Fox 没有 NORMAL**：loader 补法线的算法（面积加权 / 角度加权）会影响观感与阴影，
   选定后写进 loader 头注并钉一条闭式单测（单三角形法线 = 面法线）。

## 6. 实测读数与偏离（执行时逐段追加）
### A 批（2026-11-22 落地）

- **资产**：`assets/Fox.glb`（162852 B，sha256 `d97044e7…771f7`，LFS 指针入库）+ 
  `assets/Fox.attribution.txt`（模型 CC0 / 骨骼动画与转换 CC-BY 4.0，三类作者点名）；
  `cmake/KdxRuntimeAssets.cmake` 已接，`build/kdx/models/Fox.glb` 与源同 sha。
- **loader 读数**（`build/tests/kdx_tests --test-suite=animation_asset -s`）：
  26 节点 / 1 骨架 / 24 关节（skeletonRootNode=2）/ 3 clips（Survey 3.4167s、
  Walk 1.1583s、Run 0.7083s，各 21 通道）；1 primitive = 1728 顶点 / 576 三角形，
  平行 joints/weights 各 1728 项，**权重和 ≠ 65535 的顶点数 = 0**，最大 jointIndex = 23，
  法线长度范围 [1, 1]、非有限法线 0。
- **补法线**：共享边两三角形的共享顶点 = `(0.707107, 0.707107, 0)`；同夹具按「展开后逐面
  累加」的模型 = `(0.788675, 0.211325, 0.57735)`，两者差 0.765367 ⟹ 变异可分辨。
- **不支持的动画通道**：`weights` / `pointer` / 未知插值都只**跳过该通道**并 warn 点名，
  计数 `skippedAnimationChannels=1`、`droppedAnimationClips=1`（整段跳空才丢 clip）；
  混合通道用例保留 1 条、跳过 1 条、不丢 clip。Fox 两计数均为 0（负向锚）。
  变异 = 改回整体失败 → 对应用例 `REQUIRE(m.has_value())` 红，回滚 sha 一致。
- **门禁**：`just test` 1371 → **1379**（断言 535410）、`just checks --strict` 0 警告、
  `just gates` 五步全绿；`ModelVertex` 仍 48B、schema/五条 shader/渲染路径零改动，
  `just smoke` 的出厂读数与之前一致（本批无渲染消费者，这是结构性保证）。

### B 批前置：动画求值模块（2026-11-22 落地）

- 新模块 `animation`（kdxbase，纯值 + 纯函数）：`restPose` / `wrapTime` / `applyClip` /
  `composeJointPalette`；输入 `GltfNodeGraph` + `AnimationClip` + `AnimPose`，输出
  `mat4[]`（资产局部空间 `jointWorld · inverseBind`）。零 tinygltf 零设备。
- 闭式读数：绑定姿态 `max|P − I| = 0`（严格单位阵）；单关节 90° 与手写 `rotZ(90°)`
  差 `5.96e-8`；slerp 中点与短弧闭式差 `5.96e-8`，与长弧差 `1.41421`（夹具自证两弧可分）。
- 跨 clip 状态泄漏（主 agent 复核时发现并修）：旧实现只重建本 clip 碰到的节点，同一 pose
  依次采样两段 clip 时上一段的关节卡住（实测 `node0 max|local − restLocal| = 0.866025`）；
  改成**全部节点按 rest + 覆盖重建**后读回 `1.19e-7`。变异 = 改回只重建 touched → 该用例红。
- 非单位四元数：输入在 `quatXyzw` 里归一化（零长度回落 identity）。实测红因不是 `acos`
  NaN，而是 GLM slerp 的近平行 lerp 分支返回未归一化四元数、`mat4_cast` 缩成列长 ≠1 的
  矩阵；修复后中点 `m00/m10 = 0.707107/−0.707107`、旋转块列长/正交误差 ≤1e-5、
  与 `rotZ(45°)` 差 `5.96e-8`。变异 = 去掉归一化 → 该用例 3 条断言红。
- 门禁：`just test` 1379 → **1392**（断言 535486）、`just checks --strict` 0 警告、
  `just gates` 五步全绿。

### B1a：蒙皮数据管道（2026-11-22 落地，零渲染消费者）

- `AssetTable`：新增模型级 `ModelSkeletalData{nodes, skeletons, animations}`（**值拷贝**，
  不存 `GltfModel*`）与 `MeshAsset::skeletalIndex/skinIndex/skinVertexBuffer/
  skinVertexAddress/jointCount`。Fox 实跑日志：`skin bundle: nodes=26 skeletons=1 clips=3`、
  `skin stream: prim 0 vertices=1728 bytes=27648 jointCount=24 addr=0xffff800103600000`
  （16B/顶点、BDA、不领描述符槽）。
- scene data 追加两区：`ObjectSkin` 表 @806656（4097×16 = 65552B）与关节调色板 @872448
  （2049×64 = 131136B）；`kSceneDataBytes` 806544 → **1003584**。哨兵机制从 4 个窗口扩到 6 个，
  满表/空表都不覆盖哨兵的新用例进了 `tests/test_scene_sentinel`。
- `writeSceneStaging` 按职责拆出 `vkrenderer:scene_staging` 分区（`vkrenderer_impl`
  489/500 贴线；搬移 169 行非注释代码多重集差 0），新增两张表的写端接缝
  `writeObjectSkinRegion` / `writeJointPaletteRegion`。
- 本批**零消费者**：`ObjectSkin.jointCount` 恒 0、调色板 span 恒空、五条 mesh shader 与
  `ObjectDraw` 一行未动。`just test` 1392 → **1396**；`just gates` 五步全绿；
  `just smoke` 基线读数不变（p95 227.1–227.3 是跑间噪声，纯黑/p50 稳定）。
- 未验到：多 skin 模型（仓库无此资产）、`GltfModel` 销毁后读 bundle（靠所有权结构保证）。

### B1b：GPU 蒙皮接上（2026-11-22 落地，绑定姿态）

- 两条 scene data 绑定：`ObjectSkin` 表 = binding **58**、关节调色板 = binding **59**
  （`PipelineBindings` + `sceneRegions` + `SceneDataService`，`kRegionSlotCount` 13 → 15）。
- `skinning.slang`（被 `model.mesh.slang` import）：BDA 读独立蒙皮顶点流；调色板按
  **列组合** `c0·px + c1·py + c2·pz + c3` 加权求和，**不用** `float4x4(c0,c1,c2,c3)`
  （Slang/HLSL 把入参当行，列主序会被读成转置）。法线/切线只吃 3×3，最后归一化。
  `jointCount == 0` 第一行返回 ⟹ 门关逐位不变是构造性的。
- `animationSystem`：门开时对蒙皮实例 `restPose` + `composeJointPalette` 写调色板区；
  `renderListSystem` 把 `paletteOffset` 落进 `ObjectSkin`。启动期预检
  `实例数 × 关节数 ≤ 2048`，超了启动抛并点名；运行期溢出按不蒙皮处理 + `logger->error`。
- `animation.enabled`（`configs/runtime.lua`，默认 false）+ `configs/scenes/anim_fox.lua`
  （Fox scale 0.01 / 机位）+ `assets/Fox.kdx.lua`（天光与主光，RTGI bake 需要天空回落）。
- **实测**（`--start-frame` 钉帧）：门开 vs 门关 f64 `SSIM 0.9999997992`、**59 px 差 1 LSB**
  （全在 Fox 区域）；f128 `SSIM 0.9999999312`、32 px 差 1 LSB。同构建门关两跑 SSIM = 1.0
  （不是采集噪声）。残差归因 = 资产的 `inverseBind` 与 float TRS 合成的 `restWorld` 不精确
  互逆 + 法线/切线归一化末位。无轮廓/材质/阴影整块差异（目检两张图一致）。
- **阳性对照**（证明链路活着）：给调色板注入 0.6 rad Z 旋转 → `SSIM 0.954971`
  （50 971 px = 5.531%，最大通道差 234，目检 Fox 整体翻倒）。
  ⚠ 原计划的「`world·inverseBind` 换序必然变形」在绑定姿态下**不成立**（两种乘序都等于
  单位阵）；换序在 B2 有非平凡 clip 姿态后再做。
- **逐位旁路**：门开但强制 `ObjectSkin.jointCount=0` 的 PNG 与门关**逐字节相同**
  （两者 sha 均 `f4693737…`）。
- 门禁：`just test` 1396 → **1397**（断言 535563）、`just gates` 五步全绿、
  `just smoke` 出厂门关 p95 227.1 不变。

### B2：clip 播放 + 阴影/IZB 蒙皮（2026-11-22 落地）

- 播放：`animation.{clip,speed,frame_driven,frame_seconds}`（默认 false/空/1/1/60）驱动
  `SceneAnimation`；`animationSystem` 每帧 `wrapTime → applyClip → composeJointPalette`。
  **帧驱动档** `time = frameIndex × frame_seconds` ⟹ 同一 `--start-frame` 跨进程同一姿态。
  启动预检除容量外新增「clip 名字必须存在、蒙皮 bundle 必须有动画」，失败启动抛并列出可用 clip。
- 阴影 / IZB：`shadow.mesh`（含 ALPHA_TEST 变体）与 `izb_mask.mesh` 都 import `skinning`
  并对顶点位置调 `skinVertex`（法线/切线传占位，depth-only 不消费）；SPIR-V 实测四份
  （model / shadow / shadow_alpha / izb）都声明 binding 58/59。
- 剔除：门开的蒙皮实例旁路 CPU 视锥（静态球 = 绑定姿态）；阴影候选半径 +4.0 保守外扩。
  GPU cull 的静态球在本档没剔掉 Fox（`2 candidates`、无 MISMATCH）⟹ 动态包围球留作残余。
- **实测**（`--start-frame 64 / 80`，`frame_seconds=0.05`、`clip="Walk"`）：
  - 同帧两跑 PNG **逐字节相同**（`b738ee27…`）；
  - Fox 裁框 33870 px = **45.16%** 差分、`SSIM 0.695`；Fox 外背景裁框 **0 px**、SSIM 1.0；
  - shadow on/off 同帧差 **889 px**（全部在 Fox 腿/台阶附近），两帧之间影区差 60.95%；
  - 反向：`clip="NoSuchClip"` → 启动抛并列出 `['Survey','Walk','Run']`；删掉 `applyClip`
    退回绑定姿态后两帧 Fox 裁框 0 差分（且需关 `rtgi.realtime` 才能排除时域历史，读数已记）。
- **地面影区**：B2 首轮试了内建 cube，但该子系统已删除（见下方清理节），所以那轮没有地面；
  正确路径（`proc_ground`）的复核读数见下一节。
- 门禁：`just test` 1397 → **1398**（断言 535602）、`just gates` 五步全绿、出厂 `just smoke`
  p50 58.3 / p95 227.1 不变。

### B2 复核：正确路径（`proc_ground` + Fox，2026-11-22）

- `configs/scenes/anim_fox.lua` 的地面改为 `proc_ground`（程序化预设，模型路）：
  `scale=8`（半边长 4）、`position.y=-4` ⟹ 上表面 y=0，相机 y=1.2 在盒体上方。
- 采集（关掉 RTGI 时域以免全图噪声）：`--start-frame 512 / 528`、`frame_seconds=0.05`、
  `clip="Walk"`、`rtgi.realtime=false`（连带 restir/nrd 三键）。
- 读数：地面与 Fox 影子**可见**；shadow on/off 同帧差 **22 692 px = 2.46%**（100% 变暗，
  最大 Δ 0.459）；两帧差分 **36 410 px = 3.95%**，连通域只落在 Fox
  `bbox=[493,340,247,318]` 与影子区 `x≈707..830, y≈447..620`（影子分量合计 ≈1 968 px），
  **Fox/影子之外无任何连通域**；两帧 SSIM 0.9695（动画本就会变）。
- 同帧两次独立进程 PNG **逐字节相同**（sha `88b9c4c6…`）。

### 内建 cube 清理（2026-11-22）

- 删除内建 cube 的顶点/索引几何模块、内置几何上传与实体注册模块、两条 cube shader、
  `types` 契约及其生成物（整条反射管线 13 → 12），以及 `addCubeEntry`、`addIndexedMesh` /
  `AssetKind::Builtin`、`showCube` / `cube = true` 旧键、`registerCubeEntities` 及全部调用点。
- `entities[].type = "cube"` 现在**加载期报错**并点名替代路径：
  `内建 cube 已删除；地面/盒子请用 proc_ground / proc_box / proc_sphere`；测试夹具改用
  `proc_box` / `proc_sphere`，并新增「cube 被拒 + proc_* 仍可用」两条用例。
- 正确路径 = 程序化预设（`proc_*`，走模型上传/注册同路）+ 模型；`aa_target` 等仍走模型路，
  不受影响。`just test` 1398 → **1392**（净删 8 条、增 2 条）、`just gates` 五步全绿、
  出厂门开锚 `649ede97` 仍命中。

### C1：蒙皮 BLAS + TLAS 地址覆盖（2026-11-22 落地）

- 蒙皮位置（CPU 第一版）：`skinPositions` 从同一份 `composeJointPalette` 算 position；
  `MeshAsset` 持 `bindPositions/skinJoints/skinWeights`（值拷贝，生命周期随资产表）；
  `animationSystem` 只在动画门开 ∧ `refitActive` 时算，`FrameDrawList` 镜像。
  单测：单骨 90° 闭式、绑定姿态与 bindPositions 逐位相等、零权重/越界不 UB。
- 动态 BLAS：每蒙皮实例一枚（`eAllowUpdate`，position buffer 12B/顶点 × 2 帧槽 ring）；
  每帧 `mode=UPDATE` 原地 refit；TLAS 实例地址按 slot 覆盖（`TlasInstanceDesc::blasAddress`，
  0 = 资产表）；准入合同 = `animation.enabled` 且 RTGI 门开时必须 `rtgi.dynamic_tlas=true`，
  否则启动抛并点名三个门值。
- 同步：三条边（host→build / scratch prior / build→compute）**一次包围全部实例**，
  `expectedPerFrame` 恒 1；命令数 = 3 + N（N=1 实测 4 条）。BLAS→TLAS build 不需要单独边
  （spec：BLAS 只在 TLAS 被 **access** 时有效；TLAS build 只读实例里的设备地址），
  真正需要的是 BLAS 写 → ray query 读，已覆盖。单测 N=1/2/3 三边实发 1/1/1，旧逐实例编舞
  N=2 必红。
- **实测**（Fox + `proc_ground`，`animation.enabled=true`、`rtgi.dynamic_tlas=true`）：
  - 启动：动态 BLAS 1 枚 / AS backing 91 712 B / position ring 41 472 B / 地址非 0；
    TLAS 槽 0 覆盖地址 = 同一非 0 地址；首帧 4 命令、三边 1/1/1、帧末对账无 violation。
  - **RT-only 因果**（同帧、光栅姿态相同，只切「正常 refit」vs「跳过 refit」）：
    f512 差 **94 686 px = 10.27%**、f528 差 **95 125 px = 10.32%**，最大连通域在 Fox。
  - 变异：把动态 BLAS 的 build 包进 `if(false)`（barrier 照发）→ 上述差异消失、RT 停在
    绑定姿态；影区失配反而放大到 1 331 / 3 059 px，而两帧光栅仍差 19.04% ⟹ 只有 RT 冻结。
    回滚后源码 sha 与变异前逐字相同，截图 sha 回到 `2b3e7e65…`。
  - contact shadow=rt 的影区只有 54/137 px（接触带本来就窄，Fox 1.55 m / 相机 2 m），
    不作主判据；它确实是 RT-only 的一条佐证。
  - 确定性：同帧两次独立进程 PNG 逐字节相同；VVL errors=0；`--sync` 仍是既有的 10 条
    图像布局 hazard（未改配置可复现），无新增 AS hazard。
- 门禁：`just test` 1392 → **1396**（535378 断言）、`just gates` 五步全绿、出厂锚不变。
- **残余**：动态 BLAS 与 TLAS 目前都是**单句柄原地 update**；跨帧 in-flight 的写读竞争
  （2026-11-23 起默认 GPU 单飞已消除，见 `docs/在飞帧_plan.md` §4.5；回退到重叠档时仍在）
  与既有 `dynamic_tlas` 同型，C2 双缓冲 TLAS 时要把动态 BLAS 也按帧槽双缓冲。多实例只做了
  纯 CPU 边计数用例，未上设备。

### C2a：previous TLAS + 动态 BLAS 双缓冲（2026-11-22 落地，尚无消费者）

- 动态 BLAS 改为**每帧槽一枚**（启动建两枚，各自 position buffer；每帧只 update 当前帧槽），
  `dynamicBlasAddress(slot, frameSlot)`；TLAS 覆盖按当前帧槽取。
- previous TLAS：两枚同 size/top-level 句柄，主 TLAS 每帧 build 后 clone 到
  `previous[frameSlot]`；新增 `asCopyRead/asCopyWrite` 两个 usage 与
  `tlasBuildToCopy` / `tlasCopyToCompute` 两条边（`expectedPerFrame=1/1`），
  `profilerAddCommands` 4 → 7。门关 = 零分配零命令。
- 实测（RADV STRIX_HALO）：
  - `di_point` + `rtgi.dynamic_tlas=true`：`previous TLAS ring: 2 枚 / size=360832 B /
    addr0=… addr1=…`，两条 copy 日志按帧槽 0/1 轮换、dst 各不同；VVL errors=0；
    门关/出厂 smoke 的 `previous TLAS` 日志 0 行。
  - `anim_fox`：动态 BLAS 双缓冲 `addr0/addr1` 非 0 且不同，启动 TLAS 覆盖 = addr0。
  - 画面：`dynamic_tlas=false` 两跑逐字节相同；`true` 四跑中三次与关档逐字节相同、
    一次差（SSIM 0.9999895），而 `true` 自身两跑间也是同一 SSIM ⟹ 是 AS 构建自身的
    run-to-run 噪声，不是 clone 引入（clone 无读者）。`--sync` 仍只有既有的 10 条图像
    布局 WRITE_AFTER_WRITE，AS 相关 0 条。
- 偏离：AS copy 的 stage 从 `eAccelerationStructureCopyKHR` 改为 `AllCommands`——本机与
  三台目标机都未启用 `VK_KHR_ray_tracing_maintenance1`，首轮按 copy stage 实现 VVL 报
  VUID-03927/03928 共 40 条；`AllCommands` 是跨机唯一合法选择，access 未放宽。
- 门禁：`just test` 1396 → **1400**（535431 断言）、`just gates` 五步全绿、出厂锚不变。
- **C2b 未做**：`rtgi_di_*` 与 `g_prevTlas` 绑定、DI ray-traced 纠正、confidence 链都未动；
  previous ring 现在是“没有消费者的基础设施”。

### C2b：DI ray-traced bias correction（2026-11-22 落地，默认关）

- 新键 `rtgi.di_raytraced`（默认 false，只选 mode、不蕴含 `rtgi.di`）：
  - temporal（mode 2）：在**上一帧面** `prevP` 上朝历史样本那盏灯追保守可见性射线，
    用 **previous TLAS 的另一枚 ring 槽**（`prevTlasSlot = (frameIndex + 1) & 1`——
    C2a 在 pass 前把本帧 clone 进 `frameSlot` 那枚，上一帧在另一枚）；命中则把该项
    贡献清零，`pi/piSum` 的上一帧面那一项同步归零。
  - spatial（mode 2）：邻居是本帧表面，从 `neighborP` 追**当前** TLAS；命中则剔除该邻居。
  - 互斥/蕴含：`di_pairwise` 与 `di_raytraced` 同真 = 启动抛；`di_raytraced` 无
    `rtgi.dynamic_tlas` = 启动抛（ring 不存在，描述符没有合法地址）。
- **Basic/Pairwise 逐位不变是结构性的**：把 mode 2 的射线代码放进默认 SPV（即使分支
  永不执行）会让 Basic `rtgi_di_out` 漂 1 像素 / 1 LSB（实测）。最终用
  `IDiSpatialNeighborGuard` 的**编译期两臂**（Basic 臂源码无射线、Raytraced 臂才含射线），
  默认 SPV 名与既有 binding 表不变；HEAD / 本改动 / 本改动二跑三张图 sha 全同
  （`2a29c594…`）。
- 实测（`di_point` + `rtgi.realtime`/`dynamic_tlas` 显式开，`--start-frame 64/80`）：
  - mode 2 vs Basic：f64 差 **227 470 px = 24.68%**（max 220，非全黑；整体偏亮 +2.299），
    f80 差 175 315 px = 19.02%（+2.199）；
  - **消费证明**：同帧把 `g_prevTlas` 故意指当前 TLAS（等价无上一帧几何）→ 差
    **200 870 px = 21.80%**；静态场景两路相同，故对照必须用移动遮挡体；
  - 变异：temporal 可见性恒 1 → 与正确档差 22.36%（temporal 分量确实承重）；
    残差 21.89% 是 spatial mode 2 的独立贡献（该变异只动 temporal，如实记录）。
- 门禁：`just test` 1400 → **1401**（535473 断言）、`just gates` 五步全绿、出厂 smoke
  p50 58.3 / p95 227.1 不变、`check_shader_deps` R8/R9 基线未动。
- 残余：① 跨帧 in-flight 竞态**已修**（2026-11-23 I 批：默认 timeline 单飞，上一帧的
  previous 槽不会被在途帧覆写；`gpu_frame_overlap=true` 回退时风险原样回来，syncval 实测
  10 条 WAW → `docs/在飞帧_plan.md` §4.5）；② 没有 GT，不证明“画质更好”，只证明消费与方向；
  ③ confidence 梯度链仍未接（债-194 剩余）。

## 7. 后续顺序（2026-11-23 用户拍板）

**I 跨帧在飞 → 债-194 的 confidence 链 → D 逐物体运动矢量**。形态、现状、方案比较与
验收阈值全部写在 `docs/在飞帧_plan.md`；本文件不再复制，避免两处漂移。
I 没修完不进 194/D——两者都要读上一帧资源。
