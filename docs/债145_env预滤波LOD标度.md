# 债-145 · env 预滤波 LOD 标度判据（RTGI 形式 1 的地基闸门）

> **状态**：开工中（2026-10-27 起）。本文 = **当前任务文档**，收账时教训按 skill
> `rgl-doc-placement` 的裁决树分流（能落 TEST/GUARD 的落掉，落不掉的**留在这里**，不建全局调试历史）。
> 台账行 = `docs/还债总账.md` 债-145；立项定案 = `docs/rtgi_plan.md`。

## 0. 为什么先做这个而不是先写 RT

`docs/rtgi_plan.md` §5 写死「三条地基判据全部先于 GI 代码」。前两条（曝光带 + 钳位自检）已随
债-141 结案，只剩债-145。2026-10-27 就"能否绕过它先做形式 1 的漫反射"问过用户，**裁决 = 照计划先做
债-145**（主 agent 的技术判断是它不在漫反射关键路径上——预滤波 mip 链只被**镜面**那半边读，
形式 1 第一刀减的是球谐辐照度那一项；该判断如实留档，但排序归用户）。

## 1. 本批要交付什么

债-145 有两半，**本批只做 ①**：

| 半 | 内容 | 本批 |
|---|---|---|
| ① 判据面 | 一条能抓「LOD 标度错」的判据（现有唯一那条"均匀 env 不动点"对归一化加权平均**恒过** ⟹ 任何 LOD 标度下都绿） | ✅ 做 |
| ② 机制面 | `srcBase = level+1` 的视图地板在 roughness ≥ 0.73 那几级把修正量整个吃掉（level 10 有效位移恰 0、level 1 想要 1.37 被顶到 2） | ❌ 不做——**它要 ① 才能验收**，这是债-145 自己写的依赖 |

## 2. 判据设计（三条硬约束逐条对齐）

约束来自 `docs/rtgi_plan.md` §5 与 skill `rgl-test-discipline`：**有界、不需要基线图像、对 LOD
标度单调**，且期望值的**出处必须独立于被测码**（债-138 那轮"CPU 同口径验证"正是栽在抄了一遍
shader 的式子、两侧常数不一致结构上验不出）。

### 2.1 激励：合成 env = 常值背景 + 一颗窄"太阳"

- 常值背景不是凑数：预滤波对常值是**逐位不动**的（均匀不动点），于是
  `实测图 − 常值` = 纯亮斑，背景减除是**精确**的，不需要估背景。
- 太阳取高斯而非单纹素：单纹素在 256 样本下是 MC 饥饿的（债-138 那个"孤立尖峰"就是它），
  高斯 σ 取到能被金字塔采样的宽度。
- 走**真实上传路径**：Python 生成 Radiance `.hdr`（等距柱状）→ 引擎 `scene.environment.hdr`
  → CPU 重投影 RGBA16F cubemap → 盒式 mip 链 → `EnvPrefilter::recordPrefilter`。
  判据量的是出厂那条链，不是为判据另搭一条。

### 2.2 观测量：一条一维**角剖面**（不是"比两张图"）

源（常值 + 太阳）与 GGX 叶都关于太阳方向 S 旋转对称 ⟹ 预滤波输出只依赖 `γ = ∠(N, S)`。
于是把 6 面图按 ∠(texel, S) **分环平均**，得到一条曲线 `P(γ)`。三条好处：环平均把 MC 噪声
摊掉几千倍；失败信息直接点名"哪个角度不对"；判据不需要基线图像（期望值是解析的）。

### 2.3 期望值：主判据吃的是**理想积分**，不是"LOD 感知模型"

估计器的数学期望可以整写出来（`tools/env_lod_model.py` 模块头有推导）：

    out(N) = ∫_{N·L>0} [D_GGX(γ/2, α)/4] · (N·L) · src(L) dω_L

分母那项 `Σ NoL / N` 的期望**恰为 1**（那就是 GGX NDF 的归一化本身）⟹ 比值估计器在这里没有
分母。两个要点：① 它是**稠密求积**，与 shader 的"256 个 Hammersley 样本"是**不同算法**，
不共享样本数、不共享 LOD 式、不共享低差异序列；② `θ_H = γ/2` ⟹ **叶在输出域比 D 的半宽高
2 倍**（主 agent 第一版按高斯近似建模时漏了这 2 倍，也漏了宽叶下高斯近似整个失效，
读数作废重算，见 §3）。

于是判据分两条，各承重一件事：

| 判据 | 期望值出处 | 抓什么 |
|---|---|---|
| **J1 主** | 上面的**理想积分**（完全不含 LOD） | 「预滤波的结果必须接近它声称在算的那个积分」。LOD 标度错 ⟹ 多糊一层 ⟹ 偏离理想 |
| **J2 副** | 理想积分 ⊛ **LOD 物理定义**的读取足迹 | 更锐：连"LOD 方向对但标度偏"这类 J1 余量内的漂移也钉住 |

🔴 **LOD 项的出处必须是物理定义，不是代码**（这一项就是被测对象）：一个样本覆盖
`saSample = 1/(N_s·pdf_L)`，源在 mip 级 m 的一个纹素覆盖 `saTexel·4^m`，令两者相等解 m；
`m = srcBase + lod_view`、`srcBase = level+1`；足迹等效高斯 σ = `2^m·(90/W)/√12`（盒方差 = 宽²/12）。

### 2.4 判据自己的凭证（防"两侧同错"，三道）

1. **模型自检（纯 CPU，`just test` 就跑，不要设备）**：`∫D·cosθ·dω = 1` 数值积分自证叶形归一
   （实测 0.999743 / 0.999999 / 1.000000 @ roughness 0.1/0.45/0.9）；并自证
   **「正确态与案发态（LOD+1.83）的差 > 判据界」**——这条就是 skill `rgl-test-discipline`
   的判据 ⓪：若一条判据对历史 bug 结构上不敏感，它是摆设，当场红。
2. **J1 与 J2 互为对照**：J1 不含任何 LOD 常数 ⟹ 关于 LOD 的误解**藏不进** J1；J2 含 LOD 定义
   ⟹ 它红了而 J1 没红，指向的是足迹建模而不是预滤波本身。
3. **方向约定自证**：源图 level 0 直接回读，断言太阳峰值落在生成器声明的方向上
   （纹素→方向映射与 `cubeFaceDir` 同式）——把"剖面错位"与"预滤波糊了"这两种成因分开。

## 3. 可行性读数（2026-10-27，`python3 tools/env_lod_model.py`）

### 3.1 第一版建模作废记录（别再照着它做）

第一版把亮斑写成三项方差相加 `σ_tot² = σ_src² + σ_lobe² + σ_box²`，其中 `σ_lobe` 取 D 的半高角
换算高斯 σ。**两处错，方向相反**：① 叶在**输出域**的宽度是 D 半高角的 **2 倍**（`θ_H = γ/2`，
判据量的是 γ 域）；② 宽叶（roughness ≥ 0.6）下高斯近似整个不成立（level 10 会算出 σ > 90°）。
换成 §2.3 的精确叶形 + 稠密求积后重算，读数见下。**留这段是为了别再有人把那张表抄回来。**

### 3.2 工作点与读数

`W=256 / L=9 / N_s=256 / 源太阳 σ_src=5° / bg=1 / amp=1000`。"偏" = LOD 整体 **+1.83 级**
（= 债-144 漏 4π 的案发态）。表值 = 剖面在给定 γ 处的 `值 / 理想积分值`。

```
 level   rough    正确/理想 @γ=0,6,12,20,28        案发/理想 @γ=0,6,12,20,28        分离度
   3     0.375    0.976 0.982 0.995 1.013 1.011    0.777 0.818 0.930 1.100 1.120    中（形状变，非幅度变）
   5     0.625    0.928 0.931 0.941 0.960 0.982    0.537 0.547 0.577 0.648 0.751    强（峰值差 42%）
```

**level 1..6 全段敏感**（`--levels 1,2,3,4,5,6` 实测，峰值处正确/案发比 0.77 / 0.75 / 0.74 /
0.70 / 0.62 / 0.77），**level 7 起比值恒等 1.000**：

```
   7     0.875    0.772 0.775 0.780 0.792 …        与正确态**逐数相同**
   8     1.000    0.581 0.583 …                    与正确态**逐数相同**
```

🔴 **这不是判据在 level 7/8 失灵，是债-145 的 ② 半边在这里现形**：`srcBase = level+1` 的视图
地板 + 顶部 `srcMaxLod` 钳位把 LOD 的选择整个定死了，标度因子进不去。于是 ② 第一次有了**带单位
的读数**——「level 7 的结果离它声称在算的积分差 23%、level 8 差 42%，且这 23%/42% 与 LOD 标度
无关」。判据因此按 level 分档：

- **level 1..6**：J1 界 = 正确态偏差 + 余量（例：level 5 正确态离理想 ≤ 7.3% ⟹ 界取 15%，
  案发态 46% 必红）。
- **level 7..8**：界**只作防回归下界**，且测试里必须显式写出"这条界在 level 7 已不含
  'LOD 近似良好'的含义"——与债-150 把"跨级不同量"钉成可见断言同一个做法。② 结案时这条界会
  **收紧**，收紧它 = ② 的验收信号。

### 3.3 为什么判据跑在测试里而不是 imgqa

摸过两条路后定在 `TEST_SUITE("gpu")`：设备原语层已有**跑引擎真产物 shader** 的完整先例
（`tests/test_mip_gen_chain.cppm`：`RGL_ENGINE_SHADER_DIR` 加载 `build/rgl/generated_shaders/`
的真 SPV、自建图与视图、CPU 独立参考、判据 ⓪ 自检、变异红线声明）。走这条路 ⟹
**引擎侧零新增代码**（不加诊断回读通道，交付路径零风险），判据进 `just test-gpu`，
阳性锚点 = 直接改 shader 跑变异（本项目的标准做法）。imgqa 那条路要新开一条启动期整级回读 +
落盘 + 子命令，多三处会漂的地方，换不到任何判据力。

⚠ 一条**已知不覆盖**（写出来防"没测"被读成"测过"）：测试自己绑 src 视图的 `baseMip` 并填
push 的 `srcBaseMip`，所以 **C++ 侧 `env_prefilter_impl.cppm::srcView` 那个地板选级不在本判据
射程内**——那正是 ② 的病灶，② 开工时要另立判据（形态 = 断言"生成物用的 srcBase 与视图用的
baseMip 同源"，不是断言它等于 level+1）。

## 4. 交付清单（本批收账口径）

| # | 交付 | 落点 | 状态 |
|---|---|---|---|
| 1 | 闭式参考模型（设计期算数 + 判据 ⓪ 的期望值出处） | `tools/env_lod_model.py`（stdlib-only） | ✅ 本批 |
| 2 | 判据本体（合成源 + 盒式 mip 链 + 跑引擎真 SPV + 分环剖面 + J1/J2 对拍） | `tests/test_env_prefilter_lod.cppm`，`TEST_SUITE("gpu")` | ⬜ |
| 3 | 判据 ⓪ 自检（纯 CPU 半边：叶形归一 = 1、**案发态必须越界**、方向约定） | 同上文件，**不进 gpu 套件**（无设备也要跑，否则 `just test` 全绿而它其实没跑） | ⬜ |
| 4 | 阳性锚点 = 变异 | 改 `env_prefilter.comp.slang` 的 LOD（±1 级 / 去掉逐样本 LOD）→ 必须红；实测读数写进文件头「变异红线声明」 | ⬜ |
| 5 | 门关态 | 判据是**读**，引擎侧零改动 ⟹ 三枚截图锚逐位不变（复现两次，单次不算数） | ⬜ |
| 6 | 收账 | 债-145 ① 半边结案（沉淀地址 `TEST:`）；② 半边留债，**带上 §3.2 那两条带单位的读数**（level 7 差 23% / level 8 差 42%，与 LOD 标度无关） | ⬜ |

⚠ 原清单里「引擎侧整级回读」与「imgqa 新子命令」两条**已撤**——判据改跑在设备级测试里，
理由与已知不覆盖 → §3.3。别照着旧清单去开引擎的诊断回读通道。

## 5. RTGI 侧本批顺带钉下的事实（别再重查）

- **拍板⑤ 前端成立**：slang 2026.16 用**项目现有 SLANG_FLAGS 原样**把 compute 内 ray query 编成
  SPIR-V（`OpCapability RayQueryKHR`），AS 落成常规 UniformConstant + Binding/DescriptorSet
  ⟹ 不需要新绑定模型。复现与全文读数 → `tools/rt_probe/README.md`。
- **RADV 侧 descriptor heap 放 AS 描述符已实现**（源码级，非文档推断）：
  `radv_WriteResourceDescriptorsEXT` 有 `VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR` 分支
  → `radv_write_accel_struct_descriptor`（`ab/mesa-2625/src/src/amd/vulkan/radv_descriptors.c:262`）。
  spec 侧同条合法 = `VkResourceDescriptorInfoEXT` VUID-11210，且要求地址 256 对齐（VUID-11454）。
- **BLAS 输入可以直吃现有 GPU 顶点 buffer**：glTF 加载期已去索引展开成无索引三角形列表
  （`gltf_loader_impl.cppm:447-455`），顶点是**交错 48B**（`ModelVertex`：position@0 /
  normal@12 / uv@24 / tangent@32；⚠ `gltf_loader.cppm:18` 与 `model.mesh.slang:14` 注释仍写
  "packed 32B"，**已过期**，硬事实 = `rgl/generated/model_types_generated.cppm:17-20` 的
  `static_assert(sizeof == 48)`）。⟹ `VkAccelerationStructureTrianglesKHR` 可用
  `pTriangleData = 顶点 buffer 设备地址`、`stride = 48`、`vertexFormat = R32G32B32_SFLOAT`、
  `pIndexData = nullptr`（`VK_INDEX_TYPE_NONE_KHR`）、`triangleCount = vertices/3`。
  **代价 = 顶点 buffer 要补一个 usage 位**（现只有 `eShaderDeviceAddress | eStorageBuffer`，
  `model_importer_impl.cppm:153-154`）。
- **CPU 侧三角形常驻**：`UploadedModel::model` 活到 `main()` 结束（`main.cppm:220-222` +
  `main_impl.cppm:562`），bistro 2.83M 三角 × 3 × 48B ≈ **408MB**。⚠ 这是**已存在的**常驻，
  不是 RTGI 新账；但 BLAS 若再要一份 position-only 副本，就是 债-108 那笔的镜像，先量再动。
- **启动期一次性 GPU 工作有完整可抄骨架**：`uploadCubeMapCore` 四步（建图 → `recordCubeUpload`
  → `cubeCanary` → `registerCubeEnv`）+ 通用 submit+fence 原语 `submitCmdBufferAndWait`
  （`utils.cppm:138-155`）。形式 1 的烘焙器就长在这个形态上。
- **heap 槽位余量充足**：Runtime 段 1024（`vkresources.cppm:610-612`），用尽报
  `DescriptorSlotOutOfBounds` 点名申领者，不静默。⚠ 真正会先顶到的是
  `kSceneMatrixCapacity = 4096`（bistro 已用 39%，且被 `static_assert` 冻住）——
  即 `docs/rtgi_plan.md` §3.2 记的那笔 instance 表账。
- **本机现场**：AMD Radeon 8060S Graphics (RADV STRIX_HALO) / Mesa 26.2.4 / 工作树干净 /
  `just smoke` PASS（errors=0 warnings=0，曝光带 p50=55.7 p95=231.1）。

## 6. 用户已裁的两条（2026-10-27，别再问）

1. **排序**：照计划先做债-145，不抄近路先写形式 1。
2. **形式 1 缓存形态 = 三维辐照度探针网格**：世界空间均匀网格，每格存一阶球谐（4 系数 × RGB）
   + confidence，消费者按表面位置三线性插值查表，直接顶掉 `irradianceSH(N)` 那一项。
   选它的三条理由：天然分块（§8 的"chunk = 纯函数"确定性成立）、双平面解析解好写、与网格/UV 解耦。
   已知代价 = 频率低（看不到接触遮蔽）。**表面缓存不在本批**，是否登记为后续形式的高频补强待定。

## 7. 下一步（按序）

1. 写 `tests/test_env_prefilter_lod.cppm`：先写判据 ⓪（纯 CPU 半边，`just test` 可跑），
   再写 gpu 半边（合成源 → 盒式 mip 链 → 逐 level 跑引擎 SPV → 分环剖面 → J1/J2）。
2. 变异验红（LOD ±1 级、去掉逐样本 LOD），实测读数写进文件头。
3. 收账：债-145 ① 结案、② 留债带读数；`docs/rtgi_plan.md` §5 的地基判据三条全部清账。
4. 然后才开 RTGI 批 1（BLAS/TLAS 装配 + ray query compute 命中图）。
