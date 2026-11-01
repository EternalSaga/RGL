# RT 资产与 LOD 调研（真实资产进光追的最便宜路径 + 四条前置的根因）

> **状态**：调研（2026-10-27 夜立，RTGI 批 1 收满之后）。**结论已回写进 `docs/rtgi_plan.md` §9**
> （§9.1 改判为"走路 A 则整条不用付"、§9.2 补"出厂态主画面恒全细节"、§9.3/§9.4 补根因与改哪里）。
> **本文留的是那些结论的证据链**：来源/内容/生命周期的读码出处、代价表的公式、以及一份
> **「明确没查清的东西」清单**——最后一节是本文的主要价值，不要只读结论。
>
> ⚠ **本文是子 agent 产出、主 agent 抽查核实**。核实过的：`!mat.doubleSided` 闸门
> （`render_list_impl.cppm:94`）、`levelD` 恒 0（`meshlet_lod.cppm:175`）、
> `applyNormalMapTBN`（`normalmap.slang:54`）、`ObjectDraw::alphaDiscard`（`scene.slang:166`）、
> 以及一条**精确自洽校验**：去索引池 3,111,330 − 簇 L0 2,832,120 = 279,210 = doubleSided 背面副本数。
> **未核实**的：471 MiB / 315 ms 两个数沿用 5b 的实测（本文作者被禁止动构建，未重跑）；
> 路 B 的 AS ≈428 MiB 是**纯推算**，拍板前必须实机建。

> 只读调研。未改代码、未 commit、未跑 `just reflect` / `just build` / `just gates` / `just regress`。
> 允许动作内做了：重跑 `meshlet_pack --verify --stats`（只读产物）、python 解析 glb（产物在 /tmp/opencode/）、读代码/文档。
> 每条结论后跟出处（`文件:行号` 或命令+输出）。

---

## 0. 一句话裁决（§9.1 那条前置到底要不要付）

**不用付。** 刚落地的 5b 遍历的是 `AssetTable::meshes`（去索引顶点池，`pIndexData = nullptr`），
不是簇产物 —— §9.1 那条「约 34MB 的 RT 专属全局索引 buffer」只是「BLAS 吃簇 L0」这条**假想路**
（路 B）的前置，而路 B 净省 ≈9 MiB（可忽略）、且对 doubleSided 材质有真实正确性缺口。
**现状路（路 A：BLAS 吃去索引池）不需要任何新索引 buffer，§9.1 这条前置在现状路径上不成立。**

依据：
- 5b 的几何来源 = 去索引池：`buildSceneBlas` 逐资产取 `mesh.vertexBuffer + vertexOffset`、
  `vertexCount = triangleCount*3`、`vertexStride = 48`，模型路 `indexBuffer = nullopt` ⟹
  `BlasInput.indexAddress = 0`（去索引）→ `rgl/main_impl.cppm:171-195`、`rgl/rt_assembly.cppm:68-88`
  （`indexAddress: 0 = 去索引展开`）。
- 去索引池来自 glTF 加载期去索引：`rgl/gltf_loader.cppm:18-23`（`GltfPrimitive::vertices`，
  `triangleCount = vertices.size()/3`）、`rgl/asset_table.cppm:195-214`（`addMesh`，
  `vertexCount = triangleCount * 3`、`indexBuffer = nullopt`）。
- 簇产物的 8bit 局部索引 + remap 才是 §9.1 说的「对 BLAS 不可用」的形态，它服务于**阴影/簇路径**，
  5b 根本不读它 → `tools/meshlet_pack/packer.cpp:154-176`（`clodLocalIndices` 产出 8bit `localTris`
  + `out.remap`）。

---

## 1. 两条几何来源：来源 / 内容 / 生命周期（读代码，非猜）

### 来源 A：去索引顶点池（模型路）
- **来源**：`loadGltfModel` 解析 glb 后**逐 primitive 去索引展开**成 `ModelVertex`（48B 交错：
  position@0 / normal@12 / uv@24 / tangent@32）→ `rgl/gltf_loader.cppm:18-23`、
  `rgl/generated/model_types_generated.cppm`（`static_assert(sizeof(ModelVertex)==48)`，
  `docs/rtgi批1_加速结构装配.md:49-52`）。
- **doubleSided 背面副本**：加载期对 doubleSided primitive 追加绕序翻转 + 法线取反的拷贝，
  **顶点数与三角形数同时翻倍** → `rgl/gltf_loader_impl.cppm:459-482`（`duplicateForDoubleSided`）、
  `:623-624`（调用点）。
- **内容（bistro，本轮 python 实测）**：raw 2,832,120 三角 / 2,883,709 顶点；
  doubleSided = **6 材质 / 279,210 三角**；引擎去索引池 = **3,111,330 三角 / 448.0 MB**。
  命令：`python3 /tmp/opencode/analyze_bistro_glb.py`（输出见 §2 表）。
- **生命周期 / 上传**：`uploadModelMeshes` 拼成 16MB 块 → `MeshAsset.vertexBuffer`
  （shared_ptr）→ `rgl/model_importer_impl.cppm:224-259`、`rgl/asset_table.cppm:50-53`。
- **消费者**：① 主 opaque 光栅（`meshlet.mode="off"` 出厂默认走旧 mesh 路径）；② **5b 的 BLAS**。

### 来源 B：簇产物（meshlet 路）
- **来源**：`meshlet_pack` 工具吃**原始 glb**（不去索引、不做 doubleSided 复制），用
  `clodDefaultConfig(128)`（全默认，`simplify_permissive=true`）建 cluster LOD 层级 →
  `tools/meshlet_pack/packer.cpp:24-31`（`pinnedConfig`）、`:133-138`（`clodMesh` 只喂
  indices/positions，**不喂** attributes/protect_mask/lock）。
- **内容**：每簇 8bit 局部索引 + 32bit remap 表 + 全局顶点池（= 原始 glb 的 2,883,709 顶点，
  48B/顶点）+ 12 级 LOD 链。L0 = 2,832,120 三角（= 输入，`--verify` ① 守的不变量）。
- **生命周期**：`meshlet.assets=true`（出厂默认）时上传 4 段簇 buffer，常驻 →
  `configs/runtime.lua:127-146`（`assets=true`）、`rgl/asset_table.cppm:91-113`
  （`meshletPipelineIndex` / `shadowMeshletPipelineIndex` / `shadowMeshletMdiPipelineIndex`）。
- **消费者**：① **阴影远级联 c1..c3**（`shadow_lod=7`）；② 主 opaque（仅 `mode="switch"/"overlay"`，
  **出厂 "off"**）。**5b 的 BLAS 不读它。**

### 出厂场景（bistro）光栅到底走哪条
`configs/scene.lua:19-21`（entities = bistro）、`configs/runtime.lua:146-257`：
- 主 opaque = **去索引池（全细节）**（`meshlet.mode="off"`，`runtime.lua:168`）。
- 阴影 c0 = 旧 mesh 路径（全细节）；c1..c3 = **簇 LOD 7**（`shadow_lod=7`，`runtime.lua:219`）。
- RT BLAS = **去索引池（全细节，含 doubleSided 背面副本）**。
- **没有**程序化几何、**没有** cube（`scene.lua:168` `cube=false`）→ BLAS 只含 bistro 的 1591 枚。

---

## 2. 两条路的代价表（数字 + 实测/推算 + 公式）

> 本轮实测：`meshlet_pack --verify --stats`（簇侧全数）、python 解析 glb（doubleSided/池大小）。
> 沿用旧读数（未重跑，需 GPU+引擎）：471 MiB AS、315 ms 构建（`docs/rtgi_plan.md:88-96`、
> `docs/rtgi批1_加速结构装配.md:486`）。

| 项 | 路 A（去索引池，**现状**） | 路 B（簇 L0，§9.1 原案） | 出处 / 口径 |
|---|---|---|---|
| 顶点池（常驻） | **448.0 MB**（3,111,330 三角×3×48B，含 DS 背面副本） | 簇池 138.4 MB（常驻，阴影要）**+ 448 MB 去索引池（仍常驻：主光栅 + DS 回落）** | A 实测(python)；B 实测(packer) |
| AS backing（常驻） | **471 MiB**（1591 枚，3.11M 三角） | **≈428 MiB**（推算） | A 实测(旧)；B 推算 |
| RT 新索引 buffer | **无**（去索引，`pIndexData=nullptr`） | **34 MB**（uint32 全局索引，2,832,120×3×4B） | A 实测(代码)；B 推算 |
| scratch（复用） | ~10 MiB | ~10 MiB | 实测(旧) |
| **RT 净增量** | **≈481 MiB**（471 AS + 10 scratch） | **≈472 MiB**（428 AS + 34 idx + 10 scratch） | A 实测(旧)；B 推算 |
| doubleSided 正确性 | ✅ 背面副本在池里（RT 双面正确） | ❌ 簇产物**无**背面副本 → 需排除 DS 材质 + 回落去索引池 = 混合 | 代码 `rgl/render_list_impl.cppm:271-274` |
| MASK | 三角形在（命中处需手动 alpha-test） | 同 | 见 §4 |
| UV 手性 | tangent.w 已烘（loader 推） | 同（池里 48B 含 tangent） | 见 §4 |

**推算公式（路 B AS）**：`471 MiB × (2,832,120 / 3,111,330) ≈ 428 MiB`。
依据 = 「AS 尺寸跟**三角形数**走，没被量出来的是顶点数与索引宽度在大网格上的影响」
→ `docs/rtgi批1_加速结构装配.md:150`（C3 变异：2→1 三角，as 576B→384B）。**非实测，是一阶估计。**

**§9.1 的 34MB 复核（怎么来的）**：`2,832,120(L0 三角) × 3(索引/三角) × 4B(uint32) = 33,985,440 B ≈ 34 MB`。
它 = 「把簇 L0 的 8bit 局部索引 + remap 解回全局 uint32 索引」需要的新 buffer。
`docs/rtgi_plan.md:453-464` 的口径**对**（针对簇路径）。⚠ 但 §9.1 没写清：这份索引**只服务于
「BLAS 吃簇 L0」**，而现状 5b 吃去索引池，根本不需要它。

**关键：路 B 省的是哪笔、付的是哪笔**
- 省：AS 从 471→≈428 MiB（少 279,210 个 DS 背面三角）≈ **43 MiB**。
- 付：**34 MB** 新索引 buffer + doubleSided 混合装配的复杂度 + 正确性缺口（见下）。
- **净省 ≈9 MiB**。UMA 64GB 上容量不是约束（`docs/rtgi_plan.md:99-101` 已裁），带宽才是约束
  （`:102-106`）——而路 B 的 34MB 索引是**多**一笔读，不省带宽。⟹ **路 B 动机若只为省显存，不值。**

**路 B 若动机是 LOD/剔除一致性？——不成立：**
- LOD 一致性：BLAS 定案「只装 L0」（`docs/rtgi_plan.md:445-448`），非 L0 层属性糊（§9.2，见 §4）
  ⟹ 簇的 LOD 链对 BLAS **没有**可用收益；去索引池**根本没有** LOD。
- 剔除一致性：BLAS 走自己的 BVH 遍历，与簇的逐簇剔除无关。
⟹ **路 B 没有比「省显存」更硬的理由，而省显存那点（≈9 MiB）不值。路 A 胜。**

### 「路 A 的 RT 净增量 = 471 MiB（顶点池不是 RT 多花的）」这个口径对不对
**对。** 448 MB 去索引池在 `meshlet.mode="off"` 出厂态就是主光栅的输入（`runtime.lua:168`），
且即便切 `mode="switch"`，DS 材质与阴影 c0 仍回落去索引池 → 池**恒常驻**，不是 RT 多花的。
RT 多花的 = 471 MiB AS + ~10 MiB scratch。

---

## 3. LOD 不一致的后果（重点；如实区分「出厂态没有」与「将来才有」）

**先纠正提问里的前提**：「远处物体：光栅画简化网格、光追打全细节」**在出厂主画面不成立**。

- 主 opaque 画面**恒为全细节（L0）**，与 `meshlet.mode`（off/overlay/switch）无关——
  簇主路用的是「恒 L0 档」：`rgl/shaders/scene.slang:188`（`l0Count` =「恒 L0 档用 l0Count，
  count 留给 ★1-a2 全级档」，即全级选档尚未启用）。
- **唯一的 LOD 在阴影图**：`shadow_lod=7`（`runtime.lua:219`）作用于**远级联 c1..c3**，
  本轮 `--stats` 实测 level 7 = **13,935 三角**（= L0 2,832,120 的 **0.49%**）；c0 走旧路径全细节。
  （DS 材质不进簇阴影路，`rgl/render_list_impl.cppm:280` `!mat.doubleSided`，故远级联实际 =
  13,935 + 279,210(DS 全细节) ≈ 293K 三角，仍 ≪ 3.11M。）

⟹ **出厂态：GI（全细节 BLAS）与主可见画面（全细节）一致，不存在「GI 打全细节、光栅画简化」的不一致。**
GI 与阴影远级联（LOD 7）确实不同细节，但那是**两个不同光照项**（间接 GI vs 直接阴影），
设计上不需要一致——阴影 LOD 是直接光阴影的成本优化，不喂给 GI。

**所以「这个不一致会在 GI 里造成什么」在出厂态答案是：没有（不一致不存在）。**

**若将来主画面引入简化 LOD（现在没有），后果才出现**——量不出来，说清要什么实验：
- 后果形态：GI 对着**比可见画面更细**的几何算间接光 ⟹ 远处物体会贡献「看不见的微几何」的
  弹射光（如全细节树篱比 LOD 树篱多叶片卡）。远处通常视觉可忽略（屏占比小、间接光漫射被糊），
  但会破「GI 与可见几何一致」这条不变量，且**难归因**（长得像 GI 噪声/远处能量错）。
- 要量它需要的实验（现在做不了，因为主路没有 LOD 档 + 还没有 GI pass）：
  ① 先有一个主路 LOD 选档（非出厂配置）；② 同一远处物体分别以 L0 与 LOD N 渲染 GI，
  ③ 用 `imgqa` 区域归因 + 加法闪色（改 emissive 隔离 GI 项，skill `rgl-verify`）比对该屏区
  GI 贡献差。三条都缺，故**现在只能定性，不能定量**——不编数。
- ⚠ 批 1 只建了 BLAS、**没有任何 GI 着色 pass**（`rgl/rt_assembly.cppm:23-27`「目前没有任何
  shader 消费这些 BLAS」）⟹ 「GI 里的后果」在批 2 落地前**全是假设**，本节全部是前瞻定性。

---

## 4. §9.3 / §9.4 的根因与「该改哪里」

### §9.3：82% 三角形 UV 镜像
- **根因在 glTF 资产本身，不在打包器、不在引擎。** bistro 的 UV 布局有 82% 三角的 UV Jacobian
  为负（镜像）。本轮 `--stats` 复测 = **82.00%（2,322,319 / 2,832,120）**，与文档一致。
  引擎**正确地**用手性补偿它，不是 bug。
- **引擎怎么兜的（单一真相源 = 一个 TBN 函数 + 一份手性数据）**：
  - 手性 `tangent.w` = 逐三角 UV Jacobian det 符号（`det<0→-1 否则+1`），**同一公式两处**：
    CPU loader `rgl/gltf_loader_impl.cppm:372-378`（模型路，烘进 `tangent.w`，`:410-423`）与
    GPU 簇 shader `rgl/shaders/meshlet.mesh.slang:106-111`（簇路逐三角重算，`:220-222`，
    注释 `:103` 明写「loader … 同式」）。
  - TBN 构造 = **单一函数** `rgl/shaders/normalmap.slang:54-63` `applyNormalMapTBN`，
    副切线 `B = cross(N,T)·w`（`:61`）。所有光栅消费者（model/簇/阴影）都走它。
- **「92%」vs「82%」不是错，是口径不同**（别当成文档漂）：82% = **逐三角**口径（RT 命中着色
  要的就是这个）；93.5%(1487/1591)/旧注「92%」=「prim 内多数三角为负」的**逐 prim**口径
  → `rgl/gltf_loader_impl.cppm:363-366`（就地写清了口径，防后人误判）。
- **能不能打包期一次修掉？——不能「修掉镜像」，但能「不再复制约定」：**
  - 镜像是资产 UV 的固有属性，**翻 UV = 改变外观**、破逐位锚，不能动。
  - 真正的重复风险是「手性/TBN 约定被抄多份」。现状已收敛到**一份 TBN 函数**
    （`normalmap.slang::applyNormalMapTBN`）+ **手性是数据**（去索引池里 `tangent.w` 已烘好，
    簇路 GPU 重算但同式）。**RT 命中着色的正确修法 = 命中处按重心插值 normal/uv/tangent，
    然后调用同一个 `applyNormalMapTBN`**（`tangent.w` 直接从池读，不用重算手性）。
  - **位置 = 共享的属性解码 .slang（`normalmap.slang` + 池里的 `tangent.w`），不是打包器。**
    打包器不是对的地方：① 镜像是资产属性；② 现状 BLAS（路 A）吃去索引池，**根本不经过打包器**。
    （打包器能做的只是「预烘逐三角手性进簇产物」省 GPU 重算——那是优化不是正确性，且只帮簇路。）

### §9.4：10 个 MASK 镂空材质
- **根因在引擎的渲染方式（光栅 = 逐 fragment discard），不在打包器、不在 glTF 约定。**
  glTF MASK 是标准 alphaMode；引擎在**片元**里 discard 来处理它：
  `rgl/shaders/deferred_geometry.frag.slang:115-117`（`od.alphaDiscard(baseColor.a*texel.a)`
  → `discard`），判据 `rgl/shaders/scene.slang:166-169`（`emissive.w>0 && alpha<emissive.w`，
  cutoff 住 `ObjectDraw.emissive.w`）。RT 打中**三角形**不是 fragment，discard 机制搬不过去。
- **本轮 python 复测**：bistro **10 个 MASK 材质 / 165 个 prim / 286,972 三角**（≈ 全部 doubleSided
  植被卡片，与 §9.4「全是植物/树篱卡片」一致）。
- **能不能打包期一次修掉？——不能。** alpha-test 是**材质/着色**问题（要采 baseColor 贴图的 alpha），
  不是几何问题，打包器（几何工具）烘不了。打包期唯一「修」法 = 把镂空物理删成硬几何，
  但那改变外观（丢软边）且不是资产本意。
- **SSR/阴影有没有现成 mask 处理可复用？——基本没有可直接搬的：**
  - **SSR**：屏幕空间 march 读**深度图**；被 discard 的 MASK fragment 不写深度 ⟹ 镂空处深度 =
    背景 ⟹ SSR 射线**天然穿过去**。这是「对的行为」但**不是**可复用的「三角形命中 alpha-test」
    （它靠深度，不靠命中采样）。
  - **阴影**：~~`rgl/shaders/shadow.frag.slang:13-17` 是**空壳 depth-only**，**不做 alpha-test**~~
    —— **2026-11-01 已补**（`shadow.frag_SHADOW_ALPHA_TEST` 变体：采 baseColor 的 alpha 后
    discard；MASK 图元因此被挡在阴影段的簇路径外）。补之前它确实有和 RT 一样的限制
    （树篱投实心影），**现已量化**：bistro 树影落区的有影像素 23.21% → 11.10%（同一机位同帧，
    影子从"整张卡片"变成带叶缝）。
    （"MASK 背面本就被 alpha 消掉"那句讲的是**背面**，不覆盖**阴影 pass 的 alpha 镂空**——当时
    就是这么读的，后来实测确认：补之前影子确实是整张卡片。）
  - **可复用的只有两样**：① 判据函数 `ObjectDraw::alphaDiscard`（一行比较，`scene.slang:166-169`）；
    ② 材质数据（baseColor 贴图 + `emissive.w` 的 alphaCutoff 已在资产表/ObjectDraw 里）。
    **RT 命中处要新写的**：重心插值 UV → 采 baseColor alpha → 与 cutoff 比 → 丢弃后**手动让
    ray query 继续走下一命中**（§9.4 自己说的「query 路线比 pipeline 别扭」，`IgnoreIntersection`
    一类语义 + 手动循环）。这部分**没有现成可搬的**。
- ~~**顺带一个一致性风险**：若将来只给 RT 加 alpha-test、不给阴影加，则「RT GI 看穿镂空、
  阴影却是实心」会分家~~ → **2026-11-01 已两边都加**（RT 侧 M1b、阴影侧 `SHADOW_ALPHA_TEST`
  变体），判据同为 `alpha = baseColor.a * texel.a` 与 `ObjectDraw.emissive.w` 的 cutoff。
  残留的唯一分家点是 IZB 的 mask pass（拿不到贴图，出厂关）。

---

## 5. 调研中发现的、上面没问到的问题

1. **doubleSided 是路 B 的硬伤，而引擎在光栅侧已经为它专门绕过了簇路。**
   `rgl/render_list_impl.cppm:271-274`：簇产物**没有** loader 追加的 DS 背面副本
   （实测 bistro **6 材质 / 279,210 三角**），所以簇主路/簇阴影路都有 `!mat.doubleSided`
   正确性闸门，DS 材质回落去索引池。**路 B（BLAS 吃簇 L0）会撞同一堵墙**：DS 材质背面消失。
   要么给 RT 也搞「DS 走去索引、其余走簇 L0」的混合装配（更复杂），要么接受 DS 材质在 RT 里
   缺背面。**这是路 B 比「省 9 MiB」重得多的隐性成本，§9.1 没提。**

2. **上游有现成的 RT 专用簇配置 `clodDefaultConfigRT`，打包器没用。**
   `third_party/meshoptimizer/clusterlod.h:732-746`（更小 min_triangles、更大 max_vertices、
   `cluster_spatial=true`，注释明写「for ray tracing」）。打包器钉死 `clodDefaultConfig(128)`
   （`tools/meshlet_pack/packer.cpp:24-31`）以保 §7.2 逐位对拍。若将来要为 RT 重烘簇产物，
   这是一个现成旋钮，但**换它 = 破 ★0-a 交付判据**（bistro 统计表逐位对拍），不是顺手改参数。

3. **§9.2 的上游警告原文确认 + 一个更精确的表述。**
   `third_party/meshoptimizer/clusterlod.h:51`：
   > `// use permissive simplification instead of regular simplification (make sure to use attribute_protect_mask if this is set!)`
   打包器 `clodMesh mesh = {}`（`packer.cpp:133`）只填 indices/positions，
   `vertex_attributes` / `attribute_weights` / `vertex_lock` / `attribute_protect_mask` **全 0**
   （`:134-138`），而 `clodDefaultConfig` 默认 `simplify_permissive=true`（`clusterlod.h:725`）
   ⟹ 正是上游警告的组合。「非 L0 层属性缝被糊」的准确含义：**简化是位置-only 的，非 L0 簇保留的
   顶点是按位置选的，跨 UV/法向缝时命中点取到的属性可能来自缝的「错的一侧」**（不是池里属性被
   写坏——池是 48B 全属性、原始值；是「选哪个存活顶点」这一步不看属性）。L0 = 原始几何
   （`refined==-1`）属性完好 ⟹ 「BLAS 只装 L0」绕开了它。

4. **471 MiB AS 里，「每个 primitive 一枚 BLAS」的固定开销占比没量。**
   `docs/rtgi_plan.md:94-96`：本机 2 三角就要 576B ⟹ 小 primitive 固定占比高，把多 primitive
   合进一枚 BLAS 能省，**没测过**。bistro 1591 枚里大量小 prim（植被卡片），这是批 2 若真要省
   AS 显存/带宽的第一个旋钮——比路 B 那 9 MiB 实在得多。

5. **`normalmap.slang:38` 的注释「bistro UV 手性 92% 为负」是逐 prim 口径的旧约数**，
   与 §9.3 的逐三角 82% 并存。loader 注释（`gltf_loader_impl.cppm:363-366`）已就地写清口径，
   但 `normalmap.slang` 这处没写口径，后人量出 82% 可能误判这行错了。属低危文档漂，建议补口径。

---

## 6. 明确没查清的东西（🔴 最重要，宁空勿猜）

1. **471 MiB AS / 315 ms 构建是上一轮实测，本轮没重跑**（需要 GPU + 引擎，且 `just build` 在禁跑
   名单里）。我**沿用**了 `docs/rtgi_plan.md:88-96` 与 `rtgi批1:486` 的读数，只做了「1591 枚 /
   3.11M 三角 / 448MB 池」的交叉核对（python + 代码），**没有独立复现 471 这个数本身**。
2. **路 B 的 AS ≈428 MiB 是一阶推算**（按三角形数线性缩放，`rtgi批1:150` 只证了「跟三角数走」、
   没给大网格上的精确斜率）。**没实测**。若真要走路 B 拍板，这个数必须实机建出来。
3. ~~**阴影 pass 对 MASK 的视觉影响没量化**~~ → **2026-11-01 已量化并修好**：修前后同一机位同帧，
   树影落区的有影像素 23.21% → 11.10%；10 个 MASK 材质的 baseColor 贴图 alpha 覆盖率（`>=0.5`）
   实测 88.4 / 66.7 / 54.7 / 48.6 / 34.7 / 25.8 / 25.8 / 25.1 / 24.3 / 13.5 %（灯笼 / 窗帘 / 树篱 /
   常春藤 / 招牌字 / 椴树叶×2 / 花 / 杂叶 / 锻铁）——叶子卡片只有约四分之一不透明，所以"整张卡片
   都投影"原本把影面积放大了数倍。
4. **LOD 不一致的 GI 后果是前瞻定性，零实测**：出厂态不一致不存在（§3），「将来主路加 LOD 会
   怎样」需要 ① 主路 LOD 选档 ② GI pass ③ imgqa 区域归因，三条现在都缺。我没给任何数字。
5. **`clodDefaultConfigRT` 对 bistro 的 AS 尺寸/构建耗时影响没量**（用了它会破对拍，且没实机建）。
6. **去索引池 448MB 里 normal/uv/tangent（每顶点 36B）对 BLAS 是死重**（BLAS 只读前 12B position，
   `rtgi批1:78` Q6），但「BLAS 能不能吃一份 12B position-only 池来省 AS 或省池」我**没算**——
   那涉及债-108（12B 池，175→71MiB，未做）的形态，且会动光栅侧，超出本次「只读」范围。
7. **TLAS / 实例表 / GI 历史 / 去噪面的显存完全没碰**（`rtgi_plan.md:87,97-98` 列为「仍要出的数」），
   本次只核了 BLAS 这一格。
8. **bistro 的 6 个 DS 材质具体是哪 6 个、它们在 bistro 画面里占多少屏占比**没枚举（只确认了
   数量 6 / 三角数 279,210）。这影响「路 B 的 DS 缺口在画面上多扎眼」的判断，没量化。

---

## 附：本轮可复跑的只读命令
```
cd /home/robin/program/RGL
./build/tools/meshlet_pack/meshlet_pack assets/bistro_exterior.glb --verify --stats   # 簇侧全数（本轮已跑）
python3 /tmp/opencode/analyze_bistro_glb.py                                            # doubleSided/池大小/MASK（本轮已跑）
```
关键复现读数：`source 1591 prims 2883709 verts 2832120 tris`、`L0 triangles 2832120 (100.00%)`、
`uv handedness 82.00% negative (2322319/2832120)`、`vertex pool 138.4 MB`、`L0 indices 8.5 MB`、
`vertex remap 11.9 MB`、`total 167.0 MB vs deindexed 407.8 MB`；python：引擎池 **3,111,330 三角 /
448.0 MB**、DS **6 材质 / 279,210 三角**、MASK **10 材质 / 165 prim / 286,972 三角**。

