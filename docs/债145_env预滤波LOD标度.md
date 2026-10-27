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

### 2.2 观测量：亮斑的能量加权角二阶矩

常值减除后，对整张 cube 求 `⟨θ²⟩ = Σ(out−c)·θ² / Σ(out−c)`，`σ_meas = sqrt(⟨θ²⟩/2)`
（2D 高斯 ⟨θ²⟩ = 2σ²）。有界、归一化无关（比值）、对模糊单调、且是**全图求和** ⟹ MC 噪声被
上万个纹素摊掉（这是不取"峰值"而取二阶矩的全部理由：峰值是单纹素，噪声淹信号）。

### 2.3 期望值：三项方差各自独立出处（`tools/env_lod_model.py`）

```
σ_tot² = σ_src² + σ_lobe² + σ_box²
```

- `σ_src` = 生成脚本写死的构造常数。
- `σ_lobe` = GGX 叶半高角 → 高斯 σ。**出处 = Heitz 归一化式自行求解**，shader 里没有这条
  （它只采样，不描述叶宽）⟹ 与 shader 无共享常数。
- `σ_box` = 逐样本 LOD 的读取足迹。**出处 = 一句几何事实**：mip 级 m 上双线性读盒式金字塔
  ≡ 对 2^m×2^m 个 mip0 纹素求平均；cube 面跨 90°、mip0 边长 W ⟹ 纹素角宽 90/W；盒方差 = 宽²/12。
  🔴 这一项**就是被测对象**，所以它必须写成物理定义而不是抄代码：`m = srcBase + lod_view`、
  `srcBase = level+1`。

### 2.4 模型自己的凭证（防"两侧同错"的第二道闸）

单靠 2.3 仍是"CPU 模型 vs GPU 实现"，与债-138 同形。补一条**换算法**的对照：
`σ_box = 0` 的极限下，模型应与一个**稠密球面求积**参考（不重要性采样、无 LOD、无 mip 链、
纯 Riemann 和）在叶宽上吻合。分工因此干净：

- 模型 vs 求积（关掉 LOD 项）⟹ 验**叶**那部分处理对不对；
- 实测 vs 模型（LOD 项开着）⟹ 验**LOD**对不对。

两阶段各自只承重一件事，任何一侧的常数错都会在其中一阶段单独现形。

## 3. 可行性读数（2026-10-27，`python3 tools/env_lod_model.py`）

W=2048 / L=12 / N=256 / 源太阳 σ=1.5° / 参考锥 8°。"偏"列 = LOD 整体 **+1.83 级**
（= 债-144 那个漏掉的 4π 的案发态）。

```
 lv  rough      叶σ   LOD  绝对mip    盒σ   σ_tot对     C对 |  σ_tot偏     C偏    σ比      ΔC
  1  0.091    0.13  0.00    2.00   0.05     1.51  1.000 |     1.52  1.000  1.01  -0.000
  3  0.273    1.17  0.54    4.54   0.30     1.92  1.000 |     2.17  0.999  1.13  -0.001
  5  0.455    3.32  0.02    6.02   0.82     3.73  0.899 |     4.67  0.770  1.25  -0.130
  7  0.636    7.03  0.00    8.00   3.25     7.89  0.402 |    13.60  0.159  1.72  -0.243
  8  0.727   10.04  0.00    9.00   6.50    12.05  0.198 |    25.23  0.049  2.09  -0.149
  9  0.818   15.05  0.00   10.00  12.99    19.94  0.077 |    30.06  0.035  1.51  -0.043
 10  0.909   30.09  0.00   11.00  25.98    39.78  0.020 |    39.78  0.020  1.00  +0.000
```

**读法**：

- **判据取 level 5 / 7 / 8**：σ比 1.25 / 1.72 / 2.09，锥内占比 ΔC −0.13 / −0.24 / −0.15。
  案发态与正确态分得开 ⟹ 判据有力，不必退化成"报告一个数不裁决"。
- **level 10 两态逐数相同**：不是判据失效，是 ② 那半边（视图地板把修正量整个吃掉）在模型里
  现形。⚠ 别把它读成"这条判据在 level 10 也验过了"——它在 level 10 **结构上不可能**验到 LOD 标度。
- **level 1 / 3 也不取**：源太阳 σ 比叶宽还大，信号被源自身盖住。若要覆盖 level 1，得把
  σ_src 压到 0.1° 量级，而那要 2048² 的输出分辨率才解析得动——不划算，且 level 1 的钳位问题
  本来就是 ② 的账，不是 ① 的。

## 4. 交付清单（本批收账口径）

| # | 交付 | 落点 | 状态 |
|---|---|---|---|
| 1 | 闭式参考模型 | `tools/env_lod_model.py`（stdlib-only） | ✅ 本批 |
| 2 | 合成 env 生成器 | `tools/qa_scenes.py` 加一路（或独立 stdlib 脚本） | ⬜ |
| 3 | 预滤波图回读 | 引擎侧：泛化 `texture_upload_cubemap.cppm::cubeCanary` 的整级回读 | ⬜ |
| 4 | 判据本体 | `tools/imgqa/` 新子命令（区域来自几何，advisory 定位照守） | ⬜ |
| 5 | 阳性锚点 | 变异 = shader 里 LOD 加/减 1 级，**必须红**；另加"关掉 LOD 项 vs 球面求积"对照 | ⬜ |
| 6 | 门关态 | 判据是**读**，不改出厂图 ⟹ 三枚截图锚逐位不变（复现两次，单次不算数） | ⬜ |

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

1. 交付清单 #2 #3：合成 env 生成器 + 整级回读。
2. 交付清单 #4：imgqa 子命令 + 判据注册表条目（容差理由 + guard 出处，`selftest` 强制）。
3. 交付清单 #5：阳性锚点两条（LOD ±1 级变异必须红；球面求积对照）。
4. 收账：债-145 ① 半边结案、② 半边留债（它现在有了验收工具，才谈得上动）。
5. 然后才开 RTGI 批 1（BLAS/TLAS 装配 + ray query compute 命中图）。
