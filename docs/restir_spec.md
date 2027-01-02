> 读者假定：知道 ReSTIR 是什么，但**没有**读过任何外部实现。

# ReSTIR GI / DI 规格

## 0. 怎么用这份文档

- **§2 数据契约**是唯一真相源：任何 pass 读写的每个字段、每个 bit 段都在那里定义。实现时先照它
  把结构体与打包函数写出来，再写算法。
- **§3 / §4** 是算法定义。伪代码里的变量名是本规格自己的记号，不绑定任何外部命名。
- **§5** 的默认值全部是实测读取的结果，不凭记忆；每个值都标了它的消费点。
- **§7** 列了每个退化输入的规定输出。实现者**不要**自己发明兜底行为：这一节里没写的退化，
  按「该样本不参与、不产生贡献、不产生 NaN」处理。
- **§9** 是本仓当前实现与规格的差。规格本身是完整的算法定义；实现者要对照 §9 判断自己是在
  「补规格」还是在「维持本仓的偏离」。
- **§10** 是施工图：每条 pass 的输入/输出/不变量。

记号约定：

| 记号 | 含义 |
|---|---|
| `x̂` | 被 reservoir **选中**的那个样本的属性（如 `t̂` = 选中样本的 target） |
| `p` | **源**密度（这个样本是被什么密度抽出来的），单位 sr⁻¹（真立体角密度） |
| `t` | **目标**密度（这个样本对当前接收面有多重要），标量，量纲随链而定（见 §2） |
| `w_i` | RIS 权重 `t_i / p_i` |
| `M` | 参与合并的候选数（reservoir 的有效样本池大小） |
| `Σ` 下标 `i` | 遍历"进入这个 reservoir 的全部候选" |
| `J` | 立体角测度比（换接收面时的重加权因子，无量纲） |

---

## 1. 范围与术语

### 1.1 两条链

| 链 | 作用 | 分辨率 | pass 序列 |
|---|---|---|---|
| **GI**（间接光） | 对**次级表面**（BRDF 采样射线打到的那个面）做重采样 | **半分辨率**（渲染网格的 1/2 边长） | `init` → `temporal` → [`spatial`]（可选）→ `resolve` |
| **DI**（直接光） | 对**灯样本**（灯索引 + 灯面采样参数）做重采样 | **全分辨率** | `initial` → `temporal` → `spatial` → `final` |

两条链的样本身份不同，**不能共用** reservoir 结构或 target 函数：

- GI 的键 = 次级面世界点 + 法向（+ 天空方向），target = `luminance(BRDF·L·cos)`，
  `p` 是**方向**密度。
- DI 的键 = 灯索引 + 灯面 UV，target = `luminance(BRDF·cos·sample)/solidAnglePdf`，
  `p` 是**灯选择概率 × 灯面/立体角密度**。

### 1.2 术语

- **reservoir**：一条"从 M 个候选里按权重随机选中了一个"的记录，字段见 §2。
- **RIS / 流式重采样**：候选逐个进来，按 `w_i` 的概率替换当前选中项：
  `if (u · (W + w_i) < w_i) 选中新样本`；`W += w_i`、`M += 1`。`u ∈ [0,1)` 均匀。
  比较符用**严格小于**（两条链同一条规定）：边界相等**不换**样本 ⟹ 零权重候选既不进
  累加器、也不把已选中的样本换掉（`u·(W + w_i) == w_i` 的唯一可达点是 `w_i = 0 ∧ u = 0`）。
  判据 = `tests/test_restir_gi_algebra.cppm` 的 Combine "边界并列" + Make `pdf=0` / `pdf<0`
  三条用例（改回 `<=` 实测红 27 条断言）。
- **合并（combine）**：把一个**已归一化**的 reservoir 当作一个候选流进来：
  `risWeight = t_new · incoming.weightSum · incoming.M`（因为 `weightSum · M` 恰好把归一化还原
  成它自己的原始权重和），`M += incoming.M`，选中时拷样本属性。
- **归一化（finalize）**：`weightSum ← weightSum · num / den`，把"权重和"变成"逆密度"，
  使 `radiance · weightSum` 可直接被 final shading 乘。**两条链的 den 含义不同**：
  DI 的归一化内部还会再乘一次 `targetPdf`（即 `weightSum·num/(t̂·den)`），GI 的不会
  （调用点自己把 `t̂` 乘进 `den`）。套错一次 = 整体差一个 `t̂`，见 §3.1/§4.2。
- **bias correction（Basic）**：把"被选样本在各来源接收面上的 target"折进归一化常数，
  见 §3.2/§4.2。它只改归一化常数，不改"选中了谁"。
- **boiling filter**：组内权重（GI 用 `lum(radiance)·weightSum`，DI 用 `weightSum`）超过
  **组内非零权重平均**的 `10/clamp(s,1e-6,1)-9` 倍的 reservoir 被清空（`s=0.2` ⟹ 41 倍）。
  **本仓不实现这条机制**（公开论文没有它；判决与接回时机 → §9 第 30 行）。本行保留定义只为
  读懂 §9 的判决与其它文档里的引用，§3.5 起不再给出它的算法步骤。
- **permutation sampling**：把重投影像素在 4×4 块内按一个全屏一致的置换重映射
  （`p += o; p.x ^= 3; p.y ^= 3; p -= o`，`o = (rnd&3, (rnd>>2)&3)`），用来给时域采样加抖动。
- **pairwise MIS**：把每个邻居与"中心样本（canonical）"两两做 MIS，最后按 `canonicalWeight`
  补回 canonical 的过权；`O(N)` 而非常规 MIS 的 `O(N²)`。
- **邻居筛选（DI spatial）**：只有三条 —— 表面匹配、材质相似、邻居 reservoir 有效。
  参考实现另有两类启发式（`M` 低时提高邻居数的 disocclusion boost、`M ≤ 2` 的邻居跳过），
  论文没有、本仓已删除，见 §9 第 26 行。

### 1.3 像素坐标与分辨率

- GI 的工作坐标是**半分辨率像素** `h`，它代表的**全分辨率纹素**是 `2h`（块左上）。
  读全分辨率图一律取 `2h` 那个纹素、uv 取该纹素自己的中心 `(2h+0.5)/(fullW,fullH)`。
- DI 全程全分辨率像素。
- 邻居半径的单位随链：GI 的 `neighborRadius=32` 是**半分辨率**像素，DI 的是**全分辨率**像素。
- 半→全、全→半的换算只允许出现在一处 helper；两处各算一次 = 静止机位下也会对不齐。

---

## 2. 数据契约

### 2.1 GI reservoir（逻辑结构）

| 字段 | 类型 | 单位 | 物理含义 | 合法域 |
|---|---|---|---|---|
| `position` | float3 | 世界长度单位（m） | 次级表面的命中点；天空样本是 `P + dir·tMax` 的**假点** | 有限浮点；天空样本该点不可当作表面点使用 |
| `normal` | float3 | 无量纲，单位向量 | 次级表面的几何法向（朝射线来向）；**天空样本 = `-dir`** | 单位长度；`|n|≈1` |
| `radiance` | float3 | 辐亮度（与场景颜色同一刻度） | **裸入射辐亮度 `L`**：不乘 pdf、不乘余弦、不乘 BRDF | ≥0；允许 0（黑面） |
| `weightSum` | float | 见下 | 流式期间 = 原始权重和 `Σ t_i/p_i`；finalize 之后 = **逆密度**（"reservoir 权重"） | ≥0；`M=0` 时 =0 |
| `M` | uint | 无量纲（计数） | 参与合并的候选数 | `0..255`（打包位宽）；`M=0` = 无效 |
| `age` | uint | 帧 | 被选样本**存活了多少帧**（每次被时域接受 +1） | `0..255`；`0` = 本帧新生成 |

**`weightSum` 的单位**：finalize 之后它是 `sr`。推导：`weightSum = Σ(t_i/p_i)/(t̂·M)`，
`p` 是 sr⁻¹，`t` 与 `t̂` 同量纲，故整体量纲 = sr。于是
`radiance · weightSum` 是"逆密度加权后的入射辐亮度"（量纲 sr·radiance），
再乘 BRDF（sr⁻¹）才是出射辐亮度。**不要**把它当成 radiance，也**不要**在它身上再乘一次 `p`。

硬性禁止：任何 pass 在换接收面时改写 `radiance`。`radiance` 是**样本的属性**（"那个面有多亮"），
不是"从我这个方向看有多亮"。换接收面只改 `target`（现算）与 `weightSum`（乘 `J`）。

### 2.2 GI 的存储形态

**规格允许两种等价形态**，只要所有读写者同意：

1. **打包结构体数组**（每样本定长结构）：`position`(float3) + `packed_normal`(snorm2x16，八面体)
   + `packed_radiance`(32-bit LogLuv) + `weight`(float) + `packed_misc`(低 8 位 `M`、次 8 位 `age`)。
   要求按 **16×16 块线性**寻址（块内 y 主序），块行/阵列 pitch 由渲染尺寸算出。
2. **逐像素浮点图**（本仓采用）：三张 RGBA32F + 一张元数据图，通道表如下。

| 图 | 通道 | 内容 |
|---|---|---|
| `img0` | `.xyz` / `.w` | `position` / `weightSum` |
| `img1` | `.xyz` / `.w` | `normal` / `M`（存 float，读时 `round`） |
| `img2` | `.xyz` / `.w` | `radiance` / `age`（同上） |
| `meta` | `.x` / `.y` / `.z` / `.w` | 候选集样本方差的**亮度** / 恒 0 / skyFlag / 恒 0 |

- `M`、`age` 存 float 而不是位模式：两者都是小非负整数，float32 在 `[0, 2^24]` 内精确。
  位模式（`asuint`）会把 `M=1` 读成 1.4e-45 那一类"看着像另一个量"的值。
- `meta.z` = "被选中的那个样本是不是天空"（1/0）。**必须**由写者与 `M`/`target` 同行更新：
  分开更新 = skyFlag 属于一个候选、选中样本是另一个，而天空样本的方向要从法向还原 ⟹ 方向错、
  可见性判据与 target 一起错。
- 选择"逐像素浮点图"的理由：图内 compute pass 必须至少写一张 image（只写 buffer 的 pass 进不了
  渲染图），而三张 RGBA32F 正好装下 12 个 float，不需要位运算。代价 = 比打包形态多占显存。

**方差的定义**（元数据 `.x`，不是 reservoir 字段）：逐通道样本方差
`var_c = 1/(K−1) · Σ_i (x_{i,c} − mean_c)²`，**不除 K**；`x_i` 是**出射域**的候选
`BRDF_i·L_i`（与 final 的一阶矩同域）。写进 `.x` 的是它的亮度 `dot(var, lumaCoef)`。
`K<2` 或浮点相减得负 ⟹ 输出 0。

### 2.3 GI 的 primary 接收面历史

temporal 要拿"上一帧那个屏幕位置**是什么表面**"与当前表面比，并把它的世界点当作 Jacobian 的
旧接收面。三张半分辨率图（当前帧）+ 三张同名历史（帧末 blit 提交）：

| 图 | 通道 | 内容 |
|---|---|---|
| `surface0` | `.xyz` / `.w` | 世界位置 `P` / **线性视深**（`view-space z = clip.w`）；天空写 0 |
| `surface1` | `.xyz` / `.w` | 世界法向 `N` / 有效位（非天空 = 1） |
| `surface2` | `.xyz` / `.w` | `albedo.rgb` / `(metallic<<12) | roughness` 的 12+12 bit 打包；无效写 `-1.0` |

- **线性视深** = `clipPos.w`（不是深度缓冲值，也不是径向距离）。两帧可直接比；
  "当前世界点经上一帧矩阵投出的 `.w`"就是标准式里的"期望上一帧视深"。
- 有效性 = **三条一起成立**：`surface0.w > 0`、`surface1.w > 0.5`、`surface2.w >= 0`。
  三条 blit 是独立拷贝，换代那一帧可能一张新一张旧；宁可少一条历史，不要半新半旧。
- 12+12 bit 而不是 16+16：`2^24` 是 float32 尾数上限，12+12=24 位能精确表示；
  量化步长 `1/4095 ≈ 2.4e-4`，远小于材质相似的三枚阈值（0.5 / 0.25 / 0.25）。

### 2.4 DI reservoir：字段与编码布局

逻辑字段（与两张 RGBA32_UINT 的通道一一对应）：

| 字段 | 类型 | 含义 |
|---|---|---|
| `lightIndex` | uint | 灯数组下标，`0..2^31-1`；**纯下标**，没有有效位 |
| `sampleUV` | float2 | 灯面采样参数，16+16 定点；**delta 灯（点光/方向光）恒 0** |
| `weightSum` | float | 流式期间 = 原始权重和；finalize 之后 = 逆密度（**本仓无量纲**，见下） |
| `targetPdf` | float | 被选中样本在**当前接收面**上的 target |
| `M` | float | 候选数（pairwise MIS 时是 float）；编码时落成 uint32 |
| `age` | uint | **样本年龄**：样本被首次选中起过了几帧（initial 生成 = 0，temporal 每帧 +1） |
| `canonicalWeight` | float | pairwise MIS 的过权累计，**pass 内暂存**，不编码、不上历史 |

**通道布局（两张 RGBA32_UINT）**。切分判据 = 数据流的两个方向：第一张是**样本本身**
（值 + 身份，跨帧原样携带），第二张是**候选数与样本年龄**：

```
── 第一张：样本身份与权重（res0）────────────────────────────
res0.x = asuint(weightSum)                            // 无损浮点位
res0.y = asuint(targetPdf)                            // 无损浮点位
res0.z = lightIndex                                   // 0..2^31-1，纯下标
res0.w = uint(saturate(u)·0xffff) | (uint(saturate(v)·0xffff) << 16)

── 第二张：候选数与年龄（res1）────────────────────────────
res1.x = uint32(M)                                    // 候选数
res1.y = uint32(age)                                  // 样本年龄
res1.z = 0                                            // 保留（恒 0）
res1.w = 0                                            // 保留（恒 0）
```

| 段 | 位 | 编码 | 解码 |
|---|---|---|---|
| weightSum | res0.x[0..31] | `asuint` | `asfloat`（无损） |
| targetPdf | res0.y[0..31] | `asuint` | `asfloat`（无损） |
| 灯索引 | res0.z[0..31] | 原值（**不掩码、不置位**） | 原值 |
| UV | res0.w[0..15] / [16..31] | `uint(saturate(v)·0xffff)` | `float(bits)/65535` |
| M | res1.x[0..31] | `uint(M)`（整数无损；pairwise 的小数按截断） | `float(bits)` |
| age | res1.y[0..31] | 原值 | 原值 |
| 保留 | res1.z / res1.w | 恒 0 | 恒 0 |

- **没有有效位**。有效性由读端现算：`M>0 && targetPdf>0 && weightSum>0 && lightIndex<maxLights`
  （§9 第 15 行）。四条各自承重：`M`/`targetPdf` 是 finalize 的分母、`weightSum` 是着色乘数、
  灯下标没有翻译表所以越界必须在读端拒。
- **`M` 与"这条样本能不能用"是两件事，不许合成一件事**。`M` 只回答"这块面积本帧数过几条候选"，
  所以下游有一处只问它：temporal 的入口与 `historyLimit`。其余全部读端问的是四条有效性。于是
  存在一条**有语义的中间状态**：`M > 0` 而样本四格与 `age` 全 0（唯一产出点 = initial 选中灯被
  遮挡那一档，§4.1）。它的读端分工是硬规定：temporal 认它（只有它能接上历史），spatial / final
  按四条判据拒它（不拿它着色、不把它当邻居搬）。`lightIndex = 0` **不**表示"第 0 号灯"：
  任何取灯的读端都必须先过有效性，那里 `targetPdf > 0` 与 `weightSum > 0` 两条同时为假。
- **量化代价**：唯一有损项是 UV 的 16+16 定点（步长 `1/65535`）；其余字段（两个权重、灯下标、
  `M`、`age`）在各自域内无损。解码值再编码是**逐位幂等**的。
- **res1 后两格是保留槽**（恒 0）。参考实现曾在这里存可见性三通道与屏幕距离，那套可见性复用
  已删除（2026-11-13，§9 第 31 行），槽位保留但不复用其语义。
- **为什么必须是 UINT 图**：跨帧历史靠帧末 `vkCmdBlitImage` 提交，而**浮点图的 blit 不承诺
  位保持**（NaN/负零/denormal 是否被规范化没有契约）。整数图同格式 NEAREST blit 是逐位拷贝。
  `asfloat/asuint` 的换算只允许出现在一个 leaf 模块内部（`rtgi_di_reservoir.slang`），
  调用点只看见 `uint4`。
- `weightSum` 的量纲（DI 与 GI 不同，**最容易错的一处**）：DI 的 delta 灯 `solidAnglePdf = 1`
  （无量纲，`1/d²` 已经折进样本值），所以 `t` 与 `raw` 同量纲，finalize 后 `weightSum`
  **无量纲**。final 的 `O = BRDF·cos · sampleValue · visibility · weightSum` 里，
  `sampleValue` 带的是"接收面处的辐照度（未乘余弦）"，于是 `O` 才是出射辐亮度。
  GI 那边 `weightSum` 带 sr（见 §2.1）。两条链的 finalize 式子形状不同，不能互相套用。

### 2.5 DI 的表面历史（全分辨率，两张）

| 图 | 通道 | 内容 |
|---|---|---|
| `surf0` | `.xyz` / `.w` | **上一帧**世界位置 `P` / 有效位（`>0.5`） |
| `surf1` | `.xyz` / `.w` | 上一帧世界法向 `N` / 上一帧线性视深 `view-space z` |

- 有效性**只看 `surf0.w`**。`surf1.w` 是视深，拿它判有效是旧契约，不允许回来。
- 为什么存世界位置：bias correction 要在**上一帧那个面**上求 `temporalP`，而只靠视深重建
  不出那个面的法向与视线。
- 表面历史在**灯采样之前**写：reservoir 无效（没选中灯）时表面仍然存在，temporal 的重投影
  校验不能因为"这个像素没选中灯"就把表面历史当无效。
- 本仓格式是 RGBA16F：世界位置相对精度约 `1e-3`。`temporalP` 是选择权重、对这点误差不敏感；
  若边界处出现闪烁，先查这里。

### 2.6 灯数据（`GpuLight`）

四个 `float4`，stride = **64 B**：

| 偏移 | 字段 | 含义 |
|---|---|---|
| 0 | `direction` | 方向光的**照射向**（单位向量，指向被照面）；点光未用 |
| 16 | `position` | 点光的世界位置；方向光未用 |
| 32 | `color` | `光色 × intensity`（CPU 已预乘）；与场景其它光的 `color` 同语义 |
| 48 | `params.x` | 点光衰减半径 `range`；方向光 = 0 |
| 48 | `params.y` | 类型：`0 = 方向光`、`1 = 点光` |

**灯模型（本规格的定义，与常见的 flux/d² 实现刻意不同）**：

```
点光：  atten = max(0, 1 − dist/range)          // range ≤ 0 时 atten = 0
        sampleValue = color · intensity · atten // = 接收面处的辐照度（未乘接收面余弦）
        solidAnglePdf = 1
方向光：sampleValue = color · intensity          // intensity 已是"垂直于方向的辐照度"
        solidAnglePdf = 1
        position = P + toLight · 1e7            // 假点，使 normalize(position−P) 精确等于 toLight
```

- **这条必须与渲染器的前向/延迟直接光同一式**。若 DI 用 `flux/dist²` 而前向用线性衰减，一开 DI
  画面就换了一套直接光，读数里分不清"DI 算法"与"灯模型换了"。
- `solidAnglePdf = 1` 是 delta 光的极限口径：点光把 `1/d²` 折进 `sampleValue`，方向光把
  立体角折进 `intensity`。
- 方向光用 `1e7` 的远处点：target 里的 `normalize(position − P)` 因此精确等于 `toLight`，
  不同像素算出来的方向逐位相同。

### 2.7 邻居偏移表

**项数 8192**（2 的幂），序号掩码 = 8191。元素 = **单位圆盘**内的一点（归一化坐标，`float2`，
**不做整数量化**）。

生成算法（Halton 低差异序列 + 同心映射）：

```
// 第 i 项（i = 1..8192，跳过第 0 项 = 原点）：
u = radicalInverse(2, i)                     // base-2 Halton
v = radicalInverse(3, i)                     // base-3 Halton
a = 2u − 1;  b = 2v − 1
if (a == 0 && b == 0):  (x, y) = (0, 0)
else if (|a| > |b|):    r = a;  θ = (π/4)·(b/a)
else:                   r = b;  θ = π/2 − (π/4)·(a/b)
写入 (r·cosθ, r·sinθ)                         // 直接 float，不量化
```

- `radicalInverse(b, n)` = 把 `n` 写成 `b` 进制后的数字倒序放到小数点后（标准定义）：
  `n = Σ d_k·b^k` ⟹ `radicalInverse = Σ d_k·b^(−k−1)`。索引从 1 起，跳过全 0 的第 0 项。
- 把方形点重标定到圆盘的那一步是**同心映射（Shirley–Chiu）**：方形切成四块三角形，每块
  按面积缠到圆盘上，所以圆盘上的点按**面积**均匀分布（不是极坐标映射那种沿半径可分辨的环）。
- **半径上界精确为 1.0**：`r = max(|a|, |b|) ≤ 1` 且 `|(cosθ, sinθ)| = 1` ⟹ `|(x,y)| = |r| ≤ 1`。
  Halton 点取不到方角，所以严格小于 1：实测最大半径 **0.9998984**；最小半径 0.0114，
  任意两点最小间距 0.0041。
- 8192 项**互不重复**；两分量均值 ≈ 0（实测 −9.0e−5 / −4.0e−4，来自序列的对称性）。
- **没有整数量化**：表里存的就是映射算出的 float。此前那版带整数量化的口径整段删除，
  图案是本仓自己的构造，不再继承任何外部实现的量化口径。

乘上 `neighborRadius = 32` 后的实际最大偏移 = `32 × 0.9998984 = 31.99`，`int2()` 向零截断
⟹ 邻居最远落在 **31 个半分辨率像素**外（不是 32）。半径 ≤ `1/0.9998984 ≈ 1.0001` 时全部
8192 项截成 (0,0)（退化形态见 §5.2 的 `neighborRadius` 行）。⚠ 默认档半径 32 下也有
**13/8192** 项截成 (0,0)（表的最小半径 0.0114 ⟹ 偏移 0.366 像素）——这不是"半径配错"，
是低差异序列在圆心附近本来就有项；谁吃这张表谁就得处理它（GI 的处置见 §3.3 的"落回本像素"）。

**这张表怎么被吃**（两条 pass 各一条；共同口径 = 环形取表 + 向零截断 + 出界反射夹回）：

- **GI spatial：只吃半径。** 第 `i` 个邻居的半径 `r_i = |table[(startIdx + i) & 8191]|`，
  🔴 表自己的**极角一次都不吃** —— 方向由 §3.3 的扇区分层给。把表项的二维值直接当偏移用
  （= 吃它的极角）会把 §3.3 的分层**静默抵消**：两个随机方向相加仍然是一个随机方向。
- **DI spatial：吃完整二维偏移。** `offset = int2(table[(startIdx + i) & 8191] · neighborRadius)`
  （§4.3）。这条链仍按"起点 + 连续 N 项"取，本轮没动它。

两条都：`int2()` 是**向零截断**，不是四舍五入（半径 32 下一格差 1 像素，会让两版读数逐位不同，
不许顺手"修正"）；出界用**反射夹回**（见 §3.3 / §4.3），不要用 clamp —— clamp 会把边上一列
的 reservoir 复制给一整圈邻居（重复计数）。

### 2.8 BRDF 与材质（两条链共用一份）

材质 = `albedo.rgb` + `metallic` + `roughness`（三条都来自 G-buffer）。
`roughness` 在**构造点**钳到 `≥ 0.03`（不是散在 GGX 里：`a = roughness²` 取 0 会让 `D` 的分子
与 epsilon 同时归零 ⟹ `0/0` ⟹ NaN 沿着 `luminance` 进 target ⟹ 选中判据恒假）。

```
F0    = lerp(0.04, albedo, metallic)
NdotL = dot(N, L);   NdotV = max(dot(N, V), 1e-4)
if (NdotL <= 0) return 0                        // 必须早退：H = normalize(V+L) 在 L=-V 时是 NaN
H = normalize(V + L);  NdotH = saturate(dot(N,H));  VdotH = saturate(dot(V,H))
a = roughness²;  a2 = a²
D = a2 / (π·(NdotH²·(a2−1)+1)² + 1e-7·a2)
F = F0 + (1−F0)·(1−VdotH)^5
k = a/2
G = (NdotV/(NdotV·(1−k)+k)) · (NdotL/(NdotL·(1−k)+k))
diffuse  = NdotL/π                              // 不含 albedo
specular = D·G·F / (4·NdotV·NdotL + 1e-4) · NdotL

BRDF·cos = diffuse · (albedo·(1−metallic)) + specular        // 合并形态
```

- `diffuse` 与 `specular` 分开保留，是因为 final MIS 的两半启发式与去噪尾的
  diffuse/specular 拆分都要它们。
- **target 与 final 必须调用同一条 `BRDF·cos`**。两处各写一份 = "选择用的 BRDF"与"着色用的
  BRDF"可以分叉，而画面照动、不报错、方差收益全丢。

材质相似判据（空间/时域复用共用）：

```
roughness 相对差 ≤ 0.5                                // 相对差的定义见 §3.2
|lum(specularF0(a)) − lum(specularF0(b))| ≤ 0.25
|lum(albedo(a))      − lum(albedo(b))|      ≤ 0.25
```

两条彩色项比的是**亮度**，不是逐通道最大差：逐通道近似会把 `{1,0,0}` 与 `{0,0,1}`
（同亮度档的两种材质）判成不同材质。

### 2.9 射线与可见性

| 射线 | 用途 | `TMin` | `TMax` | 命中含义 |
|---|---|---|---|---|
| 初始候选 | GI 找次级面 / DI 找灯 | `1e-3` | GI：装配层给的远界（本仓 1000 m，占位）；DI 点光：`dist − 1e-3`；方向光：`1e7` | GI：命中 = 几何次级面，未命中 = 天空；DI：命中 = 被挡 |
| 初始可见性（DI） | 选中灯后被挡吗 | `1e-3` | 同上 | 命中 ⟹ `visibility = 0` |
| final 可见性（GI/DI） | 最终样本被挡吗 | `1e-3` | 同上 | 命中 ⟹ `0`；GI 用 `ACCEPT_FIRST_HIT_AND_END_SEARCH` |
| 参数化的 bias correction | 只允许在"有上一帧 BVH"时使用 | — | — | 本规格的默认档**不**使用（见 §9） |

天空样本（GI）的射线**不走假点**：方向逐字还原自 `normal = −dir`，`TMax` 取"足够远"的同一个
远界。拿 `normalize(position − P)` 当方向是有限距离近似：相机一动就偏，而且射线会打到那个假点、
穿过整条场景，把本来可见的天空样本判成遮挡。

*"射线打不到 = 可见"* 这一条只对**阴影/可见性**射线成立，对初始候选射线不成立。

本仓 DI 可见性射线的实现口径（2026-12-27，`rtgi_di_initial` 与 `rtgi_di_final` 共用
`rtgi_di_visibility.slang`）：灯具实例（`Light::ownerSlot` 命中的槽）在 TLAS 里标
`instanceMask = 0x02`（bit1），普通实例默认 `0xFD`；射线需要跳过自身灯具时用 mask `0xFD`
（硬件遍历层直接跳过灯具实例），不跳过时用 `0xFF`（全部实例）。射线 flags =
`RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH`，单步 `Proceed()` 首个命中
即终止。

---

## 3. GI 算法规格

### 3.1 `init`：初始 reservoir

输入：当前帧 G-buffer（depth / normal / albedo / metalrough）、TLAS、次级面的颜色/辐亮度来源
（本仓：实例颜色表 + 天空表）。输出：§2.2 的三张 reservoir 图 + 元数据图 + §2.3 的三张表面图。

```
天空像素：
    reservoir = Empty()                       // M = 0
    meta      = (0,0,0,0)
    surface   = (P=0, N=0, viewDepth=0, valid=false)   // 三张都写"无表面"
    返回

P, N, viewDepth, material, V = 当前像素的接收面（与写 surface 图同一个纹素）
W = 0;  M = 0;  t̂ = 0;  skyFlaĝ = 0
var = VarBegin()
for k in 0..K−1:
    dir = CosineHemisphere(N, pixelIndex, frameIndex*K + k)   // 确定性低差异序列，见 §10 备注
    p   = max(0, N·dir) / π                                    // 真立体角密度（sr⁻¹）
    hit = TraceRay(P, dir, tMin=1e-3, tMax)
    if hit:
        s = (pos = P + dir·t, nrm = 朝射线来向的几何法向, L = 实例的发射/颜色, sky = false)
    else:
        s = (pos = P + dir·tMax, nrm = −dir, L = 天空沿 dir 的辐亮度, sky = true)
    var.Accum( BRDF·cos(N,V,dir(s),material) · s.L )            // 出射域，不折 pdf
    t   = luminance( BRDF·cos(N,V,s) · s.L )                    // 在**当前**接收面上现算
    w   = t · (1/p) · 1                                         // incoming.weightSum · incoming.M
    W  += w;  M += 1
    if (u_k · W < w):                                           // u_k ∈ [0,1) 均匀
        reservoir = (s.pos, s.nrm, s.L, age=0)
        t̂ = t;  skyFlaĝ = s.sky
Finalize: weightSum = W / (t̂ · M)            // 分母 0 ⟹ weightSum = 0
meta = (luminance(VarFinish()), 0, skyFlaĝ, 0)
```

不变量与推论：

- `weightSum` 是 **sr**，`radiance` 是**裸 L**。两者独立，不许把 `L·p` 折进 `radiance`。
- 当全部候选方向与材质相同（`t_i = t̂`）时闭式为
  `O = BRDF·L̂·(Σ t_i/p_i)/(K·t̂) = BRDF·L̂/p̂`。
  对纯漫材质（`BRDF·cos = albedo/π·cos`、`p̂ = cos/π`）退化为 **`O = L̂ · albedo`**。
  这是本规格的**能量自检**：常数辐射 + 纯漫材质下，估计值必须等于"入射 L × albedo"。
- 选中判据必须是**随机**的（"选中概率 ∝ w"）。改成"大者胜"会毁掉色度无偏性：症状是全图
  按一个与内容相关的比例偏暗。
- **候选数 K 不影响无偏性，只影响方差**。K=1 时 combine 只跑一次、选中判据恒真（等于没有合并）。

**初始样本的另一种合法来源**（标准设计的默认形态，本仓未接）：候选逐个来自 DI 链对
**次级面**的着色结果，每个候选带自己的源密度（含灯选择概率与灯面密度）。此时 §3.1 的循环体
换成"读第 k 条次级面样本"，其余代数（`Make → Combine → Finalize`）完全不变。
差异与接回时机见 §9 第 1 行。

### 3.2 `temporal`：时域复用

输入：本帧 `init` 的四张 + 上一帧历史四张 + 上一帧表面历史三张 + 当前 depth/normal/材质。

```
如果 reservoir 无效(M=0) 或 当前表面无效（天空）: 原样透传四条输入，返回

V = normalize(eyePos − P)
out = Empty();  Combine(out, cur, random=0.5, t̂ = target(cur, 当前面))
freshM = cur.M

如果 历史不可用（首帧 / 换代）: 走"归一化"段

prevPos = floor( 当前 P 经上一帧矩阵投出的像素 )             // 半分辨率坐标
prevViewDepth = (prevViewProj · P).w                        // = 本点在**上一帧**的线性视深
如果 prevViewDepth <= 0: 走"归一化"段                       // 点在上一帧相机背后 ⟹ 没有可比的历史

found = false
候选次序（**由近及远**；首条通过全部判据者胜出并立即停止）：
    0        prevPos                          // 重投影点本身 = 最大似然位置
    1..N     prevPos + DiscOffset(k)   N = 5  // 半径随 k 单调不减的圆盘图案
    最后     当前像素自己                      // 零运动位置；与候选 0 同一个纹素时跳过
对每个候选 hp（**全部候选同一套判据，零运动那条不豁免**）：
    若 hp 在上一帧画面外 ⟹ 表面判据返回无效 ⟹ 跳过（零运动那条恒在画面内）
    s = 上一帧表面历史[hp]
    if !ValidNeighbor(N, s.N, prevViewDepth, s.viewDepth, 0.6, 0.1): continue
    if !MaterialsSimilar(material, s.material): continue
    h = 历史 reservoir[hp];  if h.M == 0: continue
    found = true;  break

如果 found:
    F = Jacobian(P, s.pos, h.position, h.normal)              // 两条失配轴 + 合成，见下
    if !ValidateJacobian(F): found = false                   // 距离轴 / 朝向轴**各自**判带
    else:
        h.weightSum *= F.J                                   // F.J = 钳过的两条轴之积
        h.M = min(h.M, historyWindow)                         // GI：窗长 8，**不乘** cur.M
        h.age += 1
        if h.age > ageLimit: found = false                    // ageLimit = 本像素**固定**的一档（§3.2.3）
    if found:
        t_new = target(h, 当前面)
        selectedPrevious = Combine(out, h, u, t_new)
        if selectedPrevious: t̂ = t_new; skyFlaĝ = h.sky

归一化（basic bias correction，默认档）：
    pi    = selectedPrevious ? t(被选样本, **上一帧那个面**) : t̂
    piSum = t̂ · freshM
    if found:  piSum += t(被选样本, 上一帧那个面) · h.M
    weightSum = weightSum · pi / (t̂ · piSum)          // 分母 0 ⟹ 0
（关闭 bias correction 时：weightSum = weightSum / (t̂ · M)）
```

#### 3.2.1 候选图案 `DiscOffset(k)`：低差异圆盘 → 纹素

```
r_k = R · sqrt((k − 0.5) / N)              // 第 k 个**等面积**环带的中位半径；R = 2（半分辨率纹素）
θ_k = 2π · frac(φ + k · (3 − √5)/2)        // 黄金角推进；φ = 每像素每帧随机相位 ∈ [0,1)
偏移 = (round(r_k·cos θ_k), round(r_k·sin θ_k))        // 就近取整；(0,0) 的那条跳过
```

- **不做整数量化**：`r_k` 与 `θ_k` 全程 float，图案本体不落任何网格；唯一的离散化是"纹素下标
  必须整数"这一步，取**就近**（`round`，.5 远离零）而不是 §2.7 空间那条的**向零截断**：半径 32
  时两者只差 1 个像素、不影响任何判据，而半径 2 时截断会毁掉对称性（`−1.4` 与 `+1.4` 分别截成
  `−1` 与 `+1` ⟹ 一整档只朝一边够得着），图案会系统性朝一个方向偏。
- **半径随 k 单调不减**（`sqrt` 单调）⟹ 与"首条命中即停"合起来 = 选到的是**最近的**可用历史。
- **按面积均匀**：`sqrt` 让每条候选代表圆盘上一块等面积的环带，而不是整张贴在某一圈的格点上。
- **各向同性**：黄金角 = 圆周上"最无理"的推进量，任意前缀的角分布都是最好的那一档（N=5 时
  相邻候选的最小角差 52.5°）；每像素再叠一个随机相位去相关（相位与选择用的随机数、方向样本
  用的随机数分属不同哈希流，见 §11 第 1 条）。
- 实测性质（相位全域扫描，100003 个相位点，N=5 / R=2）：**可走到的纹素 21 个**；候选之间
  互撞 **0%**；最内环舍回圆心的 **3.217%**（跳过 ⟹ 不重复探测）；每像素平均 **4.839** 个互不
  相同的纹素。舍入后允许出现 ≤0.586 纹素的**距离次序回退**（占候选步的 11.1%）——相邻两条的
  连续半径本来就只差 15%，不是"远的先于近的"那种系统性倒置。
- 🔴 **半径必须是 2 而不是 1**：半径 1 的圆盘在纹素网格里只有 8 个可去的位置，低差异序列根本没有
  展开的余地（实测 R=1 / N=5 有 20% 的候选直接落回圆心，白花一次探测）。放宽半径的代价可以
  算：横向挪 d 个半分辨率纹素时，45° 倾斜面的**线性视深**相对差 ≈ `2d / 焦距像素`，交付档
  （1600×900、fov 45°，焦距 ≈ 1100 px）下 d=2 只有 **0.18%**，比深度判据的预算（10%）低两个
  量级 ⟹ 连续表面上多放宽一格几乎不多杀一条历史，被多杀掉的都是真几何间断（那正是判据该杀的）。

#### 3.2.2 扫描结构：为什么停在第一条，为什么由近及远

- **必须停在第一条**：一次时域合并只能并**一条**历史（上面的算式里历史侧只有一次 `Combine`，
  没有跨候选的 MIS）。所以"扫完 N 条再挑"要么退化成"挑了哪条由一条没写出来的规则决定"，
  要么得先补一条跨候选 MIS —— 那是另一件事，不在本节。
- **既然只能拿第一条，次序就是选择**。由近及远 ⟹ 拿到的是重投影误差最小的那块历史。反面
  例子就是本仓换掉的那张 8 项 3×3 环表：它把四个角（距离 √2）排在四条边（距离 1）之前，
  而每次只扫起点之后连续的 4 项 ⟹ 8 个起点里有 **1 个** 扫到的四项**全是 √2**，一条距离 1
  的边中点都不试；而且名义"5 邻域"、实际只扫 4 条（第 1 条不吃偏移）。
- **零运动位置排在最后，并且吃同样的判据**。它的用处是"重投影邻域全灭时的最后一发"（相机
  不动或只动亚纹素时，本像素的历史往往仍是同一块面）；它与候选 0 重合时跳过，不重复探测。
  ⚠ 本仓旧口径让它**跳过**法向/视深判据，那是"当前表面在上一帧不存在"的兜底；自 §2.6 的
  表面历史接上之后，几何判据比的已经是真正的上一帧表面 ⟹ 豁免等于在这一个位置把唯一能认出
  "这块历史不是这块面"的校验关掉，而**错的**历史比**没有**历史贵（本仓消融读数：同一管线
  只把时域窗长 20 → 0，推拉运动瞬态 mAD 18.0 → 2.95）。判决与代价 → §9 第 20 行。
- **出画分两种处置**（旧版一种 `inBounds` 管两种情况）：投到画面外但 `prevViewDepth > 0` ⟹
  视深参考量有效 ⟹ 只试零运动那条并照判全部判据；`prevViewDepth ≤ 0`（点在上一帧相机背后）
  ⟹ 参考量本身就是垃圾 ⟹ 整帧不用历史。
- **代价口径**：本 pass Basic 档**一根射线都不追**（可见性在 `resolve` 对选中的那一条追一根），
  所以一条候选的代价只有 7 次纹理 Load（3 张 reservoir + 3 张表面历史 + 1 张元数据）。
  最坏探测次数 6 → 7（中心 + 5 圆盘 + 零运动 vs 旧的 中心 + 4 邻域 + 零运动），最多多 7 次
  Load，且只在"一条历史都没找到"的像素上跑满；静止机位下两侧都是 1 次探测。
- **静止机位下这条搜索不被行使**：重投影到的纹素就是本像素自己，候选 0 恒通过（除天空/换代/材质编辑
  这几类本就没有历史的像素）⟹ 图案与次序的任何改动在静止档截图上**逐位不可见**。要读出这条
  分支的行为必须给相机运动（`camera.frame_yaw` 是帧号纯函数 ⟹ 跨进程可复现）。

**Jacobian（立体角测度比）——两条失配轴各自定界**：

```
toNew  = P_new − sample.pos;     toOld  = P_old − sample.pos
d²_new = max(|toNew|², 1e-8)     d²_old = max(|toOld|², 1e-8)
cosNew = dot(sample.nrm, toNew / |toNew|)      // 🔴 带符号，**不** saturate
cosOld = dot(sample.nrm, toOld / |toOld|)
若 cosNew ≤ 0 或 cosOld ≤ 0 ⟹ 退化             // 至少一侧没朝向样本（在背面，或恰在切平面里）
F_d = d²_old / d²_new                          // 距离轴（立体角里"远近"那一半）
F_c = cosNew / cosOld                          // 朝向轴（"掠射"那一半）
J   = F_d · F_c                                // = [cosNew·d²_old]/[cosOld·d²_new]，逐式同一个量
若退化，或 F_d / F_c / J 任一非有限 ⟹ 三条一起写 0   // 0 会被校验丢弃，不要返回 1
```

`ValidateJacobian(F_d, F_c)`：**两条轴各自判带、各自钳制**，再拿钳过的两条轴**重新相乘**得到
乘进 `weightSum` 的那一个数：

```
若 F_d ∉ [1/9, 9] 或 F_c ∉ [1/9, 9] ⟹ 丢弃这条历史/邻居（不钳）
J = clamp(F_d, 1/3, 3) · clamp(F_c, 1/3, 3)
```

- **为什么必须分开**：乘积把两种性质不同的失配读成同一个数。`F_d` 大 ⟺ 样本离两个接收面的
  远近差很多（两块接收面对这个样本的**深度关系**已经不同 ⟹ 大概率不是同一块表面；此时钳住它
  只是把错表面的亮度按一个较小的权重搬过来）；`F_c` 大 ⟺ 两个接收面**看它的角度**差很多
  （掠射，常常完全合法：同一块曲面上相邻两点看一个远处光源就能差几倍）。一个 12 倍的乘积
  既可能来自"距离差 3.5 倍、朝向几乎没变"，也可能来自"距离几乎没变、朝向差 12 倍"——
  这两种该不该复用是不同的判断，一条乘积带回答不了。
- **四条界各自对应一句几何**（带都写成"关于 1 乘法对称"的 `[1/上界, 上界]`，故每个数只给
  上界；`F_d` 那两条的单位是**立体角比** = 两个 `d²` 之比）：

  | 界 | 值 | 对应的几何情形 |
  |---|---|---|
  | 距离轴丢弃 | 9 | 两个接收面到样本的距离差 **3 倍**（= √9）⟹ 同一样本张出的立体角差 9 倍 |
  | 距离轴钳制 | 3 | 距离差 **√3 ≈ 1.73 倍**以内的测度修正照实算；更远只按 3 倍修 |
  | 朝向轴丢弃 | 9 | 两个余弦之比 9。由于 cos ≤ 1，这**只可能**来自较小那侧 < 1/9 ⟺ 该侧看样本**离切平面不足 6.4°**（入射角 > 83.6°）⟹ 测度比在几何上已经发散 |
  | 朝向轴钳制 | 3 | 余弦比 3 ⟺ 一侧正对样本时，另一侧最多离样本法向 **arccos(1/3) = 70.5°** |

- **丢弃带比钳制带宽**：幅度大但还没到不可信的那一段被留下、只按界修正；超出丢弃带就整条
  不要。丢弃而不是钳：钳了就是把一个可能来自完全不同表面的样本硬接进来，那是拖影的直接来源。
- **合成值的使用范围**：`J ∈ [1/9, 9]`（两条轴同时顶到钳制界时取到 9）。⚠ 乘积口径那一版的
  使用范围是 `[1/3, 3]` ⟹ 变宽的不是容差，而是"**每个来源各自**不超过 3 倍"替代了
  "两者之积不超过 3 倍"；要走到 9 倍，必须距离轴与朝向轴**同时**超出各自的照实修正范围。
- 🔴 **朝向判点是两侧各自判的**（`cosNew > 0` **且** `cosOld > 0`）。这条**不改判决**：旧口径把
  两侧的 cos `saturate` 成 0，于是分母 ≤ 0 命中同一条退化分支，结论也是丢。改的是**理由的形态**：
  "两侧都看得见这个样本"本来就是复用的前提，藏在一次 clamp 里就看不出它是判点，而任何人把它
  "简化"成只判一个符号（或取绝对值），两个负号相消就会让背面两侧得出一个落在带内的正数比值。
- 静止机位（`P_new = P_old`）下 `F_d = F_c = 1` ⟹ `J = 1`：静态机位判据的几何半边与乘积口径
  时代相同。
- `J` / `F_d` / `F_c` 退化写的那个 0 与这两条带是**一对**（算 + 判）：0 落在 `[1/9, 9]` 之外，
  所以退化必然被丢弃。改任何一边都要同时看另一边。

**相对差**（深度判据）：

```
RelDiff(ref, cand, thr) = (thr <= 0) || |ref − cand| <= thr · max(ref, cand)
ValidNeighbor(aN, bN, aD, bD, nThr, dThr) = dot(aN,bN) >= nThr && RelDiff(aD, bD, dThr)
```

**为什么这条式子是"重投影遮挡校验"**：左侧是当前世界点经上一帧矩阵投出的视深，右侧是上一帧
那个屏幕位置上**真实存在过**的表面视深。去遮挡处上一帧那里是**前面的遮挡物** ⟹ 视深差得远 ⟹ 拒。
若拿"当前 G-buffer 在重投影像素处"当上一帧表面，静止场景下那两个 3D 点本来就是同一块表面的
两个点 ⟹ 判据永远通过（实测接受率 100%、切机位后也不拒），有偏历史会以
`M_H/(K+M_H)` 的权重压进来。

**零运动位置那条候选**（读**本像素自己**的上一帧历史，排在最后）：用途是"重投影邻域全灭时的
最后一发"。它与其余候选吃**完全相同**的判据（法向 + 线性视深 + 材质 + `M != 0`），与候选 0
是同一个纹素时直接跳过。本仓旧口径在这里跳过 normal/depth 判据，**已取消**（理由与代价 →
§9 第 20 行）。实测占比照旧 **0%**：静止/平移机位上重投影总能落在某块有效表面上，候选 0
第一发就中 ⟹ 这条分支在静止档上不可达（与 §3.2.2 末条同源）。

**归一化的两条等价性**（实现自检）：静态机位下历史接收面 == 当前接收面 ⟹ `temporalP = t̂`
⟹ `pi/(t̂·piSum) = 1/(t̂·(K+M_H))`，与朴素 finalize **实数域同值**（float 结合顺序差 ~1e-7）。
运动下两者必须分开：这是 bias correction 真在承重的证据。

#### 3.2.3 年龄上限 `ageLimit`：逐像素固定的一档

**行为契约**：本像素的年龄上限是一个**只由该像素下标决定**的整数，跨帧不变；判决仍是
`h.age > ageLimit`（顺序在 `M` 截断与 `age += 1` 之后，§3.2 主伪码）。

- **值域与档数**：`[maxReservoirAge/2, maxReservoirAge)` 内的整数，共 `maxReservoirAge/2` 档
  （默认档 30 ⟹ 15 档、值域 [15, 30)）。**上限本身不许吃帧号、运行期窗长或邻域统计量**：
  那三者都会逐帧变，等于把本条判决重新变回每帧一枚硬币（下面第 1 条）。
- **为什么必须逐像素不同**：`age > 上限` 是本 pass 里唯一"结束一条链"的判决，而它一旦触发，
  本帧这一格只剩 `K` 个初始候选。切机位/换代之后一片区域的年龄是**齐步走**的（同一帧出生），
  若上限也相同，它们就在同一帧一起断链 —— 一次可见的同步脉冲。
- **为什么"逐像素不同"必须是分层的，而不是逐像素白噪声**：旧口径的随机数每帧重掷，同一片
  像素共享的坏运气每帧换一批，所以分布只需整体均匀。换成跨帧固定后**每个像素只抽一次**，
  于是"任何一小片里各档都要有"从可忽略升格成硬要求。
- **形态**：把像素所在分层块内的下标映射成一个**双射**的槽序号（块内每纹素一个互不相同的槽，
  块的大小 = 边长² 个半分辨率纹素），再给每个块加一个自身的循环平移。三条可核对的性质：
   ① 任一对齐 2 的幂见方的子块（边长 ≤ 块边长）里的点恰好把值域等分成同样多份 ——
      这一条直接给出"2×2 内四点必落四个不同四分位"；
   ② 两个坐标的位**交替**进入序号的高位（只把一个坐标塞进低位会让另一个方向的相邻像素
      跨不过档位边界，实测那种拼法垂直相邻同值率 52.9%）；
   ③ 块级平移是"常数 + 取模"，不改变块内的双射与 ① 的等分性，只把块与块之间的相关性打掉
      （不平移时整幅图是同一个块图案的重复，同档像素连成贯穿全屏的格线）。
  全部读数与镜像断言 → `tests/test_restir_gi.cppm` 的「时域年龄上限」用例。
- ⚠ **不选**"按块连成片"（块内共享同一档）的形态：那等于让一块像素在同一帧一起扔历史，
  正是上面第 2 条要防的东西；要的是"任何一小片里各档都有"。
- ⚠ 跨帧固定的代价（本规格**未**测出它是否可见）：一条冻结链的重置从"随机时刻"变成
  "该像素的固定周期 = 它的上限 + 1 帧"。周期信号比随机信号更显眼是通识，缓解只有"每像素
  周期互不相同"这一条。

### 3.3 `spatial`：同帧空间复用

输入：本帧 `temporal` 的四张（**不是** init 的：合并的候选必须"已经过时域复用"）+ 当前
depth/normal/albedo/metalrough + 邻居偏移表（§2.7）。

```
如果 reservoir 无效 或 当前表面无效: 原样透传四条输入，返回

out = Empty(); Combine(out, self, 0.5, t̂ = target(self, 当前面))
selfM = self.M
startIdx = hash(pixel, frame) & 8191             // 半径侧起点
phase    = u01(hash 流(起点 ⊕ 扇区相位))          // 方向侧起点：整张扇形转过的随机角度 ∈ [0,1) 圈
cached = 0                                     // 第一轮通过判据的邻居位掩码
selected = −1
for i in 0..neighborCount−1:                   // 默认 neighborCount = 2
    r_i    = |table[(startIdx + i) & 8191]| · neighborRadius    // 半径 ← 表（§2.7：只吃半径）
    u_i    = u01(hash 流(起点 ⊕ 逐邻居抖动 ⊕ i))                 // 与相位/起点/选中互不重叠的一路
    turn_i = frac(phase + (i + 0.25 + 0.5·u_i) / neighborCount) // 第 i 个扇区里、抖中间那一半
    off    = int2(r_i · (cos(2π·turn_i), sin(2π·turn_i)))       // 向零截断
    nb     = ReflectClamp(px + off)                             // 反射夹回画面
    if nb == px: continue                        // 截断之后落回本像素 ⟹ 它不是邻居（见下面）
    ns  = 当前帧表面[nb];  if !ns.valid: continue
    if !MaterialsSimilar(cur.material, ns.material): continue
    if !ValidNeighbor(cur.N, ns.N, cur.viewDepth, ns.viewDepth, 0.6, 0.1): continue
    r = reservoir[nb];  if r.M == 0: continue
    F = Jacobian(cur.pos, ns.pos, r.position, r.normal)         // 旧接收面 = **邻居的** primary
    if !ValidateJacobian(F): continue                          // 两条失配轴各自判带（§3.2）
    r.weightSum *= F.J                                         // 钳过的两条轴之积
    t_new = target(r, **当前**面 + **当前**材质)
    cached |= 1 << i
    if Combine(out, r, u_i, t_new): selected = i; t̂ = t_new; skyFlaĝ = r.sky
    // 等价写法：`F.J` 也可以乘在 `t_new` 上（`Combine(..., t_new·F.J)`）；两种写法实数域同值，
    // 但**必须**与 `init`/`temporal` 选同一种，并在两条链内部保持一致（DI 完全没有 Jacobian）。

邻居图案（上面那四行 `r_i` / `u_i` / `turn_i` / `off`）的全部性质：
 ① **硬下界**：同一批里任意两个邻居的方向差 ≥ (1 − 0.5) · 360°/neighborCount = **180°/neighborCount**
    （默认档 2 个邻居 ⟹ ≥ 90°；配置上界档 8 个 ⟹ ≥ 22.5°）。这是"每个邻居占一个互不重叠的
    等分扇区 + 抖动只占该扇区中间 0.5"直接推出来的，不是统计期望。
 ② **每个邻居自己的分布一字未改**：半径仍是那张低差异表的半径（面积均匀，实测 p05/p50/p95 =
    0.2236 / **0.7073** / 0.9747，闭式中位 √0.5 = 0.7071），方位角全域 12 桶占比
    8.18..8.45%（理想 8.33%）⟹ 本轮改的只有"这一批**彼此**之间怎么排"，没有任何一个邻居的
    提议分布被换掉，所以 Jacobian 的测度口径与两道表面判据不需要重新论证。
 ③ **起点仍每帧每像素随机**：`startIdx`（半径轴）与 `phase`（方向轴）都只由 (像素, 帧) 决定，
    同一像素跨帧拿到不同的半径与不同的扇形朝向。扇形必须整体随机旋转：不转的话整幅图的
    扇区边界落在同一条射线上，噪声会沿固定方向成条纹。
 ④ 四条哈希流（半径起点 / 扇区相位 / 逐邻居抖动 / 选中样本）**必须互不重叠**（本仓用同一枚
    salt 的不同偏移区间）。撞流的形态 = "某类像素的邻居接受率异常高"，极难归因。
归一化（basic bias correction）：
    pi = t̂;  piSum = t̂ · selfM
    for i in 0..neighborCount−1:
        if !(cached & (1<<i)): continue         // 第一轮跳过的这里必须继续跳过（这是规定，不是优化）
        ps = t(被选样本, **邻居那个面**)        // 材质取当前（见 §9）
        if selected == i: pi = ps
        piSum += ps · reservoir[nb_i].M
    weightSum = weightSum · pi / (t̂ · piSum)
```

- 🔴 **不排"由近及远"、不做"提前停"**（这两条是 §3.2 时域搜索的形状，搬到本段是错的）：
  时域一次只能并**一条**历史 ⟹ 必须首条命中即停，而一旦只能拿第一条，次序就是选择本身，
  所以那里要由近及远。本段 `neighborCount` 条**全部**要进 `Combine`（`M` 的记账与上面归一化的
  `piSum` 都以"这一批扫完"为前提）⟹ 次序不决定任何东西，有意义的只有这批的**几何铺开**。
  而"由近及远"恰恰是反铺开：半径 32 下最近的那项只离中心 0.37 个像素（表的最小半径 0.0114），
  与中心像素是同一块表面 ⟹ `J ≈ 1`、`t_new ≈ t̂`、邻居的 `weightSum` 又已归一化到同一个 t̂
  ⟹ 合并退化成恒等（同一条教训的实测版：半径 1 的邻居图案下"单邻居就炸"，
  `docs/restir_standard_adoption.md` 的 spatial 读数段）。
- 🔴 **`nb == px` 必须跳过**：表里有 **13/8192** 项的半径 < 1/neighborRadius（§2.7），
  而反射夹回在靠边那一列也可能把邻居指回自己 ⟹ 那条"邻居"就是本像素，同一条 reservoir 会被
  `Combine` **两次**（`M` 双计、有偏 —— 与 §7「半径配小到全部退化」那一格同一种失效，只是
  这里每次只多算一条，所以不会自己发现）。默认档实测这类邻居出现在 0.293%（neighborCount=2）
  / 1.123%（=8）的像素-帧里（同一判据换 float32 实现 = 0.281% / 1.115%，差的全是
  `|分量 × 半径|` 恰好跨过 1 的边界项 ⟹ 这一格按带口读，不按等值读）。跳过 ⟹ 该批少一个候选；不跳 ⟹ 有偏。少一个候选是便宜的。
- **两个邻居撞同一纹素**：默认档与配置上界档实测都是 **0 批** ⟹ 本规格**没有**去重记账
  （不存邻居下标数组、不加第二位掩码）。这个"0"本身是判据（`tests/test_restir_gi.cppm`
  的「spatial 邻居选取」用例同时钉"新口径 0 批"与"无分层对照 > 0 批"），别读成"反正不会发生"。
- `ReflectClamp`：`x<0 → −x`；`x ≥ w → 2w−x−1`（y 同理）。单次反射在"半径 < 画面宽"时充分；
  反射后仍出界由 `surfaceAt` 的边界判据兜住（该邻居被跳过，不会越界读图）。
- **缓存位掩码是判据**：两轮循环必须对同一批邻居求值。两轮各自重算判据 ⟹ 判据在第二轮可能
  给出不同答案，`piSum` 会把没合并进来的邻居的 `M` 也加进分母 ⟹ 归一化偏小、画面整体偏亮，
  且不报错。邻居下标本身同理：它是「**批次**（`startIdx` + `phase` + 逐邻居抖动的哈希基数，
  两轮之前算**一次**）+ 序号 `i`」的纯函数，第二轮**不许**自带新的随机源 —— 只有位掩码而
  批次可变 ⟹ 两轮在一批不同的像素上求值；只有不变批次而没有位掩码 ⟹ 第二轮把第一轮拒掉的
  邻居算了进来。两者各挡一半。
- GI spatial **不做** `age += 1`（GI 的邻居样本不因空间复用变老）；DI spatial 也**没有**
  disocclusion boost、没有 `discountNaiveSamples` —— 那两条是参考实现的启发式，已删除
  （§9 第 26 行），两条链的邻居筛选口径因此一致（都只剩有效性）。
- GI spatial 的合并**没有** `M` 钳制（`maxHistoryLength` 只在 temporal 用）。

### 3.4 `resolve`：final shading

输入：`spatial`（门开）或 `temporal`（门关）的四张 + 当前 depth/normal/材质 + TLAS +
`init` 的四张（final MIS 用）。

```
如果 depth 是天空 或 reservoir.M == 0: 两张输出图写 0，返回

P, N, V, material = 当前像素接收面
dir̂ = SampleDir(reservoir)                     // 天空样本 = −normal；几何 = normalize(pos − P)
visibility = TraceVisibility(P, reservoir) ? 0 : 1      // 对**被选中**的那一条追一根

如果 initial reservoir 有效:                     // final MIS（默认开）
    dir0 = SampleDir(initial)
    trueFinal = SplitBRDF(N,V,dir̂,material);   trueInit = SplitBRDF(N,V,dir0,material)
    roughMat  = material with roughness = max(roughness, 0.3)
    roughFinal= SplitBRDF(N,V,dir̂,roughMat);  roughInit= SplitBRDF(N,V,dir0,roughMat)
    wFinal = 1 − MISWeight(roughFinal, trueFinal, material)
    wInit  =     MISWeight(roughInit,  trueInit,  material)
    Lf = shade(reservoir) · visibility ;  Li = shade(initial)
    O      = (trueFinal.diffuse·albedo·(1−metallic) + trueFinal.specular) · Lf · wFinal
           + (trueInit .diffuse·albedo·(1−metallic) + trueInit .specular) · Li · wInit
否则:
    O = BRDF·cos · shade(reservoir) · visibility

shade(r) = r.radiance · r.weightSum
```

`MISWeight`（三次方启发式）：

```
combined(x) = clamp(x.diffuse·albedo·(1−metallic) + x.specular, 1e-4, 1e4)
w = saturate( luminance(combined(true)) / luminance(combined(true) + combined(rough)) )³
```

**输出口径**：写出去的是**出射辐亮度**（已含 BRDF），消费者**不再**乘 albedo、不再乘 π。
两代口径不能同时乘：`BRDF·(L·weightSum)·vis` 与 `(albedo/π)·(L·weightSum)·vis·π/cos` 是同一个数，
同时乘就是暗一个 albedo 倍。

二阶矩（若下游去噪尾需要）：

```
m1 = O
m2 = O·O + var · weightSum²        // 方差是二次量，用 weightSum² 搬到 O 的刻度
                                   // visibility 刻意不进这个乘子：不可见像素 O=0 但保留"这里不确定"
```

天空格若走"确定性 NEE"（§9 的多余机制），其贡献是**另一项**：`E = L_A·cosθ·Ω_A`，
`L_A = E/π`，再乘同一条 `BRDF·cos` 后加进 `O`；它**也要**过 BRDF（不能当成入射 L 直接加）。
天空像素本身不补（背景由天空盒负责，在这里加 = 双计）。

### 3.5 沸腾过滤（GI 版）—— **本仓不实现**

沸腾过滤（组内权重显著高于邻居的 reservoir 直接清空）是参考实现在画质问题之后补的工程机制，
**不在公开论文的算法定义里**。本仓 2026-11-13 整条删除（GI 与 DI 两侧一起），判决 = **scope cut**，
接回时机与理由 → §9 第 30 行。

因此本节**不给算法步骤**：GI temporal 的产物就是 §3.2 合并 + basic bias correction 的结果，
**原样写进** temporal 的三张 reservoir 与元数据图，中间没有任何裁决。DI 同理（§4.2）。

⚠ 与它相关的两条**结构性**后果，别当成遗漏：
- 两个 temporal pass 不再需要 `groupshared` 归约 ⟹ 没有 barrier ⟹ **越界线程在 `main` 首行早退**
  （越界写 storage image 仍是内存破坏，所以守卫仍在写之前）。
- 「一条极亮样本经复用被传播成闪点」这个失效形态**不再有抑制**：它回到 §8 第 6 行的"接受"。

### 3.6 天空样本的特殊性（GI）

天空样本没有表面，`position` 是假点。因此：

1. 方向一律 `−normal`（`init` 写 `normal = −dir`），**不许**用 `normalize(position − P)`；
2. 可见性射线的终点方向 = `−normal`，`TMax` = 与建样本时同一个远界；
3. `meta.z` 必须跨帧携带这个 flag（reservoir 三张图没有空闲通道存它，所以元数据图是必需的）。

---

## 4. DI 算法规格

### 4.1 `initial`：初始采样

规格的默认档有**四类**采样源，各自的条数与 MIS 权重：

| 源 | 条数 `n_k`（默认） | MIS 权重 |
|---|---|---|
| 本地灯（点光/面光/聚光） | 8 | `8/11` |
| 无限远灯（方向光） | 1 | ——（不参与 BRDF MIS 混合） |
| 环境贴图 | 1 | `1/11` |
| BRDF 采样 | 1 | `1/11` |

`N = 8+1+1+1 = 11`；`wL = 8/11`、`wE = 1/11`、`wB = 1/11`。

每类各自构造一个**子 reservoir**，最后合并成一个：

```
本地灯（均匀选择）：
  W=0; M=0
  for i in 0..nL−1:
      rnd = (u + i) / nL                                  // 分层，**不是**纯随机
      灯 = 均匀选一盏；invSourcePdf = 灯数
      uv = (u1, u2)                                       // 灯面/立体角采样参数
      sample = SampleLight(灯, P, uv)
      srcPdf = MISBlend(sample, lightSelectionPdf = 1/invSourcePdf, lightMisWeight = wL, brdfMisWeight = wB)
      if srcPdf == 0: continue                            // 该候选不贡献（也**不**计 M）
      t = TargetPdf(sample, P);  W += t·(1/srcPdf);  M += 1
      if (u3·W < t·(1/srcPdf)): 选中 = sample
  Finalize(W, 1, N);  M = 1                               // = W/(t̂·N)，N = 全部策略的总条数

无限远灯：均匀选灯，invSourcePdf = 灯数，**不做** BRDF MIS 混合；Finalize(W, 1, M); M = 1
环境贴图：从预采样的 UV 表取 uv + invSourcePdf；走 MISBlend(lightMisWeight = wE)；Finalize(W,1,N); M=1
BRDF 采样：沿 V 的重要性采样方向追射线；
          命中本地灯 ⟹ lightSourcePdf = 该灯的选择密度；
          未命中且存在环境贴图 ⟹ 环境样本，lightSourcePdf = 环境方向密度；
          两条都走 MISBlend(lightMisWeight = 命中本地 ? wL : wE)；
          Finalize(W,1,N); M=1

合并：
  state = Empty()
  Combine(state, 本地子, 0.5, 本地子.targetPdf)
  Combine(state, 无限远子, u, 无限远子.targetPdf)
  Combine(state, 环境子, u, 环境子.targetPdf)
  Combine(state, BRDF子, u, BRDF子.targetPdf)
  Finalize(state, 1, 1);  M = 1

初始样本有效性（默认开）：
  if state 有效 && !Visible(P, 选中样本):
      M 照写；样本四格与 age 清零   // 「数过候选」与「有可用样本」是两件事（§2.4）
  if 一条候选都没选中: 六格全写 0    // 天空 / 全部候选 target 为 0：连候选都没数过
```

- 这条射线只决定"这个样本要不要活"：命中（被遮挡）⟹ **保住候选数 `M`、只清样本**；未命中 ⟹
  正常存样本。**结果不写进 reservoir** —— final 每帧会对最终被选中的样本再追一根（§4.4）。
  参考实现把可见性三通道（8-bit）+ 屏幕距离 + 可见性年龄存进 reservoir 供 final 复用，那套机制
  不在本规格正文、本仓已删除（§9 第 31 行）。
- ⚠ 被遮挡这一档**不能**连 `M` 一起清零（本仓旧写法就是清零，2026-11-14 改掉）。`M` 在下游只有一
  处消费者，而那处要问的恰恰是"这块面积本帧数过几条候选"：temporal 的 `historyLimit =
  maxHistoryLength · cur.M` 与 bias correction 的 `t̂·cur.M` 都吃它。清成 0 的后果是每个"选中灯
  被遮住"的像素每帧把历史窗口从头重建一遍 —— 而它与"这块面根本没有几何"（天空）是两回事。
  清样本已经足够表达"本帧这条不可用"：读端四条判据里 `targetPdf > 0` 与 `weightSum > 0` 同时为
  假 ⟹ 它拿不到着色资格（§4.3 / §4.4）；它进合并时权重增量恰为 0，按"严格小于"的选中判据
  （§1.2）永远选不中自己 ⟹ 流过去的只有候选数。

`MISBlend`（把灯选择的源密度与 BRDF 密度按条数权重混合，再换回"除以灯面密度"的形式）：

```
lightSolidAnglePdf = sample.solidAnglePdf
if brdfMisWeight == 0 || sample 是 delta/解析样本 || lightSolidAnglePdf <= 0
   || 非有限:
    return lightMisWeight · lightSelectionPdf                  // 退化为纯灯选择密度
brdfPdf = 接收面在灯方向上的 BRDF 密度（关于立体角）
maxDist = sqrt( (1/brdfCutoff − 1) · brdfPdf )                 // 由 BRDF 截断反推的最长射线
if 不是环境样本 && 灯距离 > maxDist: brdfPdf = 0
blended = lightMisWeight · (lightSelectionPdf · lightSolidAnglePdf) + brdfMisWeight · brdfPdf
return blended / lightSolidAnglePdf
```

- `brdfCutoff = 1e-4` 的作用：BRDF 值低于截断的方向不值得再追，射线长度由上式反推。
  命中之后还要**复核**一次（数值精度：那个样本是不是真能被面采样生成），否则该样本作废。
- **`M` 的口径**：每个子 reservoir 的 `M` 在 finalize 后强制为 1；合并后的 `M` 也是 1。
  `M` 不是"数了多少条灯"，而是"reservoir 里存了几个候选的权重和"——条数已经烘进 `weightSum` 的
  `1/N`。**这与本仓"数全部灯槽"的实现不同**（§9 第 10 行）。
- 选择概率的分母必须与抽样方式一致：均匀选灯时是灯数；只数有效灯会让"12 盏灯 + 4 个空槽"的
  场景偏亮 `16/12 = 1.33×`。

### 4.2 `temporal`：时域复用

本节的时域复用是**论文口径的单像素重投影**：backward motion vector 指到上一帧的**同一个
像素**，表面匹配通过就复用它；匹配不通过就当作去遮挡/画外（原样写 `cur`）。
参考实现特有的"9 邻域抖动搜索（第一条匹配就停）+ `i==0` 的 permutation sampling"是它自己的
工程增强（提高解遮挡处的历史命中率），**不在本规格正文**；本仓也不做，判决与接回时机见 §9。

```
如果 depth 是天空 ⟹ Empty()
如果 cur 一条候选都没数过（M <= 0）⟹ Empty()
   // 入口问的是"有没有候选数"，**不是**"样本能不能用"：initial 的遮挡那一档（§4.1）带着
   // `M = maxLights` 与四条全零的样本过来，本 pass 必须收下它去接历史（★ 见 §7；
   // 2026-11-14 之前这里判的是四条有效性，于是那些像素的 historyLimit 恒为 0）
如果 历史不可用 ⟹ 原样写 cur

historyLimit = uint(maxHistoryLength · cur.M)                  // **乘** cur.M（与 GI 不同）
// 上限只由"窗长 × **当帧初始候选数**"决定（`M` 是 uint32 无损字段，没有第二道位宽上限）。

prevPos = round( px + motion.xy )                              // 重投影像素 = **唯一**候选
expectedPrevDepth = viewDepth(cur) + motion.z                  // 本仓的等价物 = (prevViewProj·P).w

s = 上一帧表面[prevPos];  if !s.valid: 原样写 cur（去遮挡/画外）
if !ValidNeighbor(N, s.N, expectedPrevDepth, s.viewDepth, 0.5, 0.1): 原样写 cur

hist = 历史 reservoir[prevPos]
if hist 无效: 原样写 cur
hist.M = min(hist.M, historyLimit)
hist.age += 1                                                  // 样本年龄过了一帧
if hist.age > kMaxSampleAge(32): 原样写 cur                    // 本仓自定的样本年龄上限
if 灯索引在当帧已失效（类型/颜色非法）: 该历史作废（`weightSum = 0`、样本位清零），仍走合并
                                             // 等价于"只剩本帧这一条"；本仓这一支直接原样写 cur（§9 第 13 行）

tHist     = TargetPdf(hist 样本, **当前**面)
temporalP = TargetPdf(hist 样本, **上一帧那个面**)
state = Empty();  Combine(state, cur, 0.5, cur.targetPdf)
selectedPrev = Combine(state, hist, u, tHist)
pi    = selectedPrev ? temporalP : state.targetPdf
piSum = state.targetPdf · cur.M  +  temporalP · hist.M        // hist.M 是**钳制后**的
weightSum = weightSum · pi / (state.targetPdf · piSum)
```

- **`Combine(state, cur, 0.5, cur.targetPdf)` 里那个 0.5 不是调参**：本仓把它写成 leaf 的具名
  常量 `kFirstCandidateRandom`（值仍是 0.5，temporal / spatial 两处调用点共用）。空累加器的
  `W = 0`，选中判据 `u·(W + w) < w` 当场塌成 `u·w < w` ⟹ 任意 `u ∈ [0,1)` 都判"换它"，
  **同一条候选换任何一档随机数都给出同一个结果**（只有 `u = 1` 会翻面，而 `u01` 给不出 1）。
  所以这一格的语义是"第一条候选必选中"，真正的随机选择由后面的候选吃（它们吃像素/帧哈希流）。
- **收尾分母 `state.targetPdf · piSum` 为 0 时结果恰为 0**（本档**不**走 `max(…, 1e-6)` 那条
  下限）。为什么这一条能自己判 0：只要本轮选中过任何一条候选，`piSum` 里就有一项严格为正
  —— 选中判据是严格小于 ⟹ 被选中那条的 `t̂` 必 > 0，而 `piSum` 的第一项就是它乘 `cur.M`
  （`cur.M >= 1` 由入口那条判据保证）。第二项 `temporalP · hist.M` 要不要紧都一样：窗长配成 0
  时它自己会塌成 0，第一条不塌就够。于是分母为 0 只可能是"一条都没选中"，那种情况下 `pi` 同样是 0，
  "结果 = 0" 是**算出来的正确值**，不是兜出来的。朴素档与 pairwise 档没有这个性质（见 §4.3）。
- **为什么只有 `prevPos` 一个候选**：论文的时域复用定义就是"找回同一个像素的样本"。多候选
  搜索换来的是解遮挡处的命中率，代价是样本可能来自**另一个面**（额外的偏差来源）以及多一条
  只为搜索服务的随机流。两条都不在本规格的算法定义里，见 §9 的偏离行。
- `age` 的语义 = **样本年龄**：这条样本被首次选中起过了几帧（initial 生成 = 0，temporal
  每帧 +1）。超过 `kMaxSampleAge = 32` 的历史直接丢（原样写 cur）。⚠ 这条上限是**本仓自定**的，
  参考实现没有它（它用的是可见性年龄）；理由是限制一条样本无限期累积过权（M 钳制同时仍在起作用）。
  参考实现的可见性年龄（final 每次重追可见性归零、temporal +1）随可见性复用删除（§9 第 31 行）。
- 不追样本可见性（Basic 档）。最终可见性由 final 对**被选中**的那一条追一根。
- **没有沸腾过滤**（本仓口径，见 §3.5 与 §9 第 30 行）：上面这段合并结果**原样写进**
  `tmp_res0/1`，中间不插组内归约、不插"高权重清空"这一步。历史无效/出画/表面不匹配那几条
  "原样写 `cur`"的分支也一样直接写盘。

### 4.3 `spatial`：同帧空间复用

```
如果当前表面无效 或 self 无效: 写零，返回

numSpatialSamples = min(neighborCount, 32)                      // 默认 1；位掩码只有 32 位
startIdx = hash(pixel, frame) & 8191
```

- **论文口径：邻居只按有效性筛选。** 入选条件 = 表面匹配 + 材质相似 + 邻居 reservoir 有效，
  邻居数恒 = `neighborCount`（不随中心 `M` 变化）。参考实现在画质问题之后补的
  disocclusion boost（`M < targetHistoryLength` 时提高邻居数）与 `M ≤ 2` 的邻居跳过
  （`discountNaiveSamples`）都不在本规格正文，已从实现删除，判决见 §9 第 26 行。

**默认档 = Basic（两轮归一化）**：

```
state = Empty();  Combine(state, self, 0.5, self.targetPdf)
cached = 0;  selectedIdx = −1
for i in 0..numSpatialSamples−1:
    off = NeighborOffset(startIdx + i) · neighborRadius         // 全分辨率像素
    nb  = ReflectClamp(px + off)
    ns  = 当前帧表面[nb]; if !ns.valid: continue
    if !MaterialsSimilar(cur.material, ns.material): continue
    if !ValidNeighbor(cur.N, ns.N, cur.viewDepth, ns.viewDepth, 0.5, 0.1): continue
    cached |= 1 << i                                            // 在"邻居有效"判据**之前**置位
    r = reservoir[nb]
    if r 无效: continue
    t_new = TargetPdf(r 样本, 当前面)
    if Combine(state, r, u_i, t_new): selectedIdx = i

if state 有效:
    pi = state.targetPdf;  piSum = state.targetPdf · self.M      // **self.M**，不是合并后的 M
    for i in 0..numSpatialSamples−1:
        if !(cached & (1<<i)): continue
        ps = TargetPdf(被选样本, **邻居那个面**)
        if selectedIdx == i: pi = ps
        piSum += ps · reservoir[nb_i].M
    weightSum = weightSum · pi / (state.targetPdf · piSum)
else:
    Finalize(state, 1, state.M)
```

- 与 §4.2 同两条口径，这里不另写一遍：`Combine(state, self, 0.5, self.targetPdf)` 的那个 0.5
  在**本仓**是 leaf 的具名常量 `kFirstCandidateRandom`（值 0.5；语义 = 中心这条必选中，
  任意 `u ∈ [0,1)` 等价）；`weightSum · pi / (state.targetPdf · piSum)` 的分母为 0 时**结果恰为
  0**，不走 `1e-6` 下限。⚠ 本 pass 里这一支其实**走不到**：`self` 在入口就被四条判据筛过
  （`targetPdf > 0` 且 `M > 0`），第一条 `Combine` 必选中它 ⟹ 分母恒 > 0；留着它是防御性的，
  而"为什么防御分支不该顺手改成 `1e-6`"的论证见 §4.2 末段。
- `Finalize(state, 1, state.M)`（`else` 那一支）与 pairwise 的
  `Finalize(state, 1, max(1, validSpatialSamples))` 吃的是**另一条**规定：分母 = `t̂ · M` /
  `t̂ · max(1, n)`，里面没有"被选中那条候选"，`t̂ = 0` 与 `M = 0` 各自都能单独把分母压成 0，
  所以要一枚 `max(…, 1e-6)` 下限挡 `0/0 = NaN`（NaN 会沿两张 UINT 图逐位传到 final，症状是
  某些像素变黑而不报错）。**两条规定各一个函数**（`CloseBiasCorrected` 自己判 0；
  `Close` / `ClosePairwise` 共用 `diSafeDenominator`），不许合并成"一条式子带不带下限参数"。
- ⚠ 邻居档：`piSum += ps · reservoir[nb_i].M` 里的 `M` 就是候选数，**无效邻居也照进分母**
  （`cached` 在有效性判据之前置位）。自 2026-11-14 起，"选中灯被遮挡"的邻居交的是
  `M = maxLights` 而不是 0（§4.1）⟹ 边框与阴影边界附近那批中心像素的 `piSum` 会比旧口径大
  若干格，`weightSum` 相应偏小 —— 这是本条规定的**直接后果**，不是新引入的 bug：那里的分子
  `ps` 本来就是"被选样本在那块面上的重要性"，而那块面确实数过 16 条候选。

**非默认档 = Pairwise MIS**（`O(N)` 的 MIS，只在显式选择时用）：

```
canonical = self（中心样本），canonicalAtCanonical = TargetPdf(canonical, 当前面)
state = Empty();  state.canonicalWeight = 0;  validSpatialSamples = 0
for i in 0..numSpatialSamples−1:
    ...同样的表面/材质/夹回判据...
    validSpatialSamples += 1                        // **无效 reservoir 也计入**（判据只到"邻居有效"之前）
    if r.M <= 0 || r 无效: continue
    四个 target 必须**在对应面**上现算：
        nAtN = TargetPdf(r 样本, 邻居面);          nAtC = TargetPdf(r 样本, 当前面)
        cAtN = TargetPdf(canonical 样本, 邻居面);   cAtC = canonicalAtCanonical
    Mw = r.M · numSpatialSamples
    w0 = Balance(nAtN, nAtC, Mw, canonical.M)
    w1 = Balance(cAtN, cAtC, Mw, canonical.M)
    M_eff = r.M · min(MFactor(nAtN, nAtC), MFactor(cAtN, cAtC))
    state.canonicalWeight += (1 − w1)
    Stream(state, r, u, target = nAtC, normalization = r.weightSum·w0, sampleM = M_eff)
if validSpatialSamples == 0: state.canonicalWeight = 1
Stream(state, canonical, u, target = canonical.targetPdf,
       normalization = canonical.weightSum · state.canonicalWeight, sampleM = canonical.M)
Finalize(state, 1, max(1, validSpatialSamples))     // = W/(t̂·max(1,n))；分母是**邻居数**，不是 M
```

```
Balance(w0, w1, m0, m1) = (m0·w0 + m1·w1) <= 0 ? 0 : max(0, m0·w0) / (m0·w0 + m1·w1)
MFactor(q0, q1)         = q0 <= 0 ? 1 : clamp( min(q1/q0, 1)^8, 0, 1 )
```

- 指数 **8** 与 `min(ratio, 1)` 是**收缩强度的选择**：公开论文只给 pairwise 的框架，没有这个具体
  形状。本仓沿用 8，**未独立测量**（DI 当前无消费者，画质上扫不出来）。
- 四个 target **不能**用 `r.targetPdf` / `canonical.targetPdf` 顶替：那两个是**别的面**上的值，
  而且朴素复用有一个已知的 bug（标准实现自己的注释点名过）。
- 参考实现还在邻居搬运时累加"屏幕距离"（供 final 的可见性复用判距离）；随可见性复用删除
  （2026-11-13，§9 第 31 行），本仓 reservoir 不携带屏幕距离。
- `canonicalWeight` 是 pass 内暂存：不打包、不上历史、合并选中时不拷。

### 4.4 `final`：着色 + 每帧一根可见性

```
如果 depth 是天空 或 reservoir 无效 或 灯类型非法: 直出图与写回两张都写 0，返回

P, N, V, material = 当前像素
sample = SampleLight(灯, P, reservoir.sampleUV)
L = normalize(sample.position − P)
brdf = BRDF·cos(N, V, L, material)

vis = TraceVisibility(P, L, TMax) ? 0 : 1          // **无条件追恰好一根**
visibility = (vis,vis,vis)

O = max( BRDF·cos · sample.value · visibility.x · weightSum , 0 )
写直出 = (O, 1)；写回 = reservoir 原样（下一帧历史）
```

> 本仓扩展（2026-12-20 落地，2026-12-27 改为真均值爬坡）：`final` 在写直出前做**同表面重投影
> 真均值累积**（历史 `rtgi_di_out_hist`，`.a` 存已累积历史长度；每帧
> `newLen = min(hw·hist.a + 1, 256.0)`、`alpha = 1/newLen`，上限 256 帧；旧的固定 `α=0.05`
> 已删除——首帧噪声衰减慢且稳态残留方差，见 `docs/restir_di_plan.md` Stage 5b）。表面匹配 =
> 世界法向点积下限 0.9 + 视深相对差常量 0.01，即 `|Δ| ≤ 0.01·(prev+cur)`；不匹配/出画/首帧/
> 灯身份 hash 变回退当前帧；天空 `.a = 0`；历史 4 点双线性同时加权 rgb 与 `.a`；`historyWeight`
> 缩放上一帧长度 `effPrevLen = hist.a·hw`。⟹ `rtgi_di_out` 是累积后的出射 radiance，不再是
> 单帧 `O`。直出累积是渲染工程项，不改变 reservoir 的论文口径。

- `O` 里 `weightSum` 已经是 finalized 逆密度，**不再除** `targetPdf·M`（那一刀在 initial）。
- 只取 `visibility.x`：delta 灯的三个通道恒等（本仓）；面光/带 shaped 的灯要按三通道分别乘。
- **没有复用窗口**：reservoir 不存可见性、不存屏幕距离、不存"可见性几帧前生成"的年龄，
  所以每帧对被选中的样本追一根。0 可见性的样本**保留**（它只把 `O` 乘成 0，仍参与候选数与
  选择）——"样本存在但当前不可见"与"样本不存在"是两件事。
- 参考实现的可见性复用（`age ∈ (0,4] && |spatialDistance| < 16` 命中就不追、否则追一根并
  写回，另有 `enableVisibilityShortcut` 的 kill 档）不在公开论文里，本仓已删除（§9 第 31 行）。

---

## 5. 默认参数表

DI 与 GI 的默认值分别取自两套**默认参数组**的实测读取 `[默认值来源: 默认参数组实测]`
（参考实现只作校验依据、不构成正文，见文件头）。
"合法域"列写的是**权威校验点**接受的区间（校验点通常不在配置层，而在唯一的消费点构造函数）。

### 5.1 DI

| 参数 | 值 | 合法域 | 消费点 |
|---|---|---|---|
| `numLocalLightSamples` | 8 | ≥0 | initial 的本地灯循环 |
| `numInfiniteLightSamples` | 1 | ≥0 | initial 的无限远灯循环 |
| `numEnvironmentSamples` | 1 | ≥0 | initial 的环境循环 |
| `numBrdfSamples` | 1 | ≥0 | initial 的 BRDF 循环 |
| `brdfCutoff` | 1e-4 | ≥0（0 = 关截断） | `maxDist` 反推 + 命中后复核 |
| `brdfRayMinT` | 1e-3 | >0 | BRDF 采样射线的 `TMin` |
| `enableInitialVisibility` | true | bool | initial 末尾那根**样本有效性**射线（命中 ⟹ 保住候选数 `M`、清掉样本，§4.1；天空与"一条候选都没选中"才写全零） |
| `environmentMapImportanceSampling` | 1 | bool | 环境方向密度的来源 |
| `localLightSamplingMode` | 均匀 | 均匀 / 预采样表 | 灯选择 |
| `maxHistoryLength` | **20** | 1..~60 | temporal 的 `historyLimit`（`× cur.M`） |
| 样本年龄上限 `kMaxSampleAge` | **32** | ≥1（本仓自定） | temporal：`age > 32` 丢历史 |
| temporal `biasCorrectionMode` | **Basic** | Off / Basic / Pairwise / 追射线 | temporal 归一化 |
| temporal `depthThreshold` | 0.1 | ≥0（0 = 恒真） | 表面匹配 |
| temporal `normalThreshold` | 0.5 | [-1,1] | 表面匹配 |
| `enablePermutationSampling` | true | bool | temporal 的 `i==0` 置换 —— **本仓不消费**（置换采样已删除，§9 第 29 行） |
| `uniformRandomNumber` | `JenkinsHash(frameIndex)` | 任意 uint | 置换种子 —— **本仓不消费**（同上） |
| spatial `neighborCount` | **1** | 1..32 | 邻居数（论文口径；不随中心 `M` 变）；push 字段 `RtgiDiSpatialPush.neighborCount` |
| spatial `neighborRadius` | **32** | >0（全分辨率像素） | 邻居偏移乘数；push 字段 `RtgiDiSpatialPush.neighborRadius` |
| spatial `depthThreshold` / `normalThreshold` | 0.1 / 0.5 | 同上 | 表面匹配 |
| `enableMaterialSimilarityTest` | true | bool | 材质相似判据 |
| `enableFinalVisibility` | true | bool | final 每帧追一根 |
| `enableDenoiserInputPacking` | false | bool | 输出打包（与算法无关） |
| 邻居偏移项数 | 8192 | 2 的幂 | 取表掩码 8191 |
| 灯槽数（本仓） | 16 | ≥1 | initial 的循环上界 |

**§5.1 的来源分组**（全部 `[默认值来源: 默认参数组实测]`，五组默认值来自同一族的参数定义）：
`numLocalLightSamples`…`localLightSamplingMode` ← **initial 组**；`maxHistoryLength`…`uniformRandomNumber`
← **temporal 组**（含"样本年龄上限"那条本仓自定常量）；`neighborCount`…`enableMaterialSimilarityTest`
← **spatial 组**；`enableFinalVisibility` / `enableDenoiserInputPacking` ← **shading 组**。不来自
这四组的三类："邻居偏移项数"来自参数头常量（§2.7/§1.2 处引用）、UV 的 16+16 定点来自
§2.4 的通道表，灯槽数 16 来自本仓的配置（`lights_schema.lua` 的常量）。
⚠ 原本还引第五组 **boiling 组**（`enableBoilingFilter` / `boilingFilterStrength`）：该组随沸腾
过滤删除（§9 第 30 行），表里不再有这两行 ⟹ 不要按旧分组数（五组）读本节。
⚠ `enableVisibilityShortcut` / `reuseFinalVisibility` / `finalVisibilityMaxAge` /
`finalVisibilityMaxDistance` 四行随可见性复用删除（2026-11-13，§9 第 31 行）。

### 5.2 GI

| 参数 | 值 | 合法域 | 消费点 |
|---|---|---|---|
| `maxHistoryLength` | **8** | 0..20（本仓配置键） | temporal 的 `M` 钳制 |
| `maxReservoirAge` | **30** | ≥1 | age 上限的基值；逐像素在 `[15, 30)` 内取一档且**跨帧不变**（§3.2.3） |
| 年龄上限的分层块位宽 | **4**（块边长 = 2^4 个半分辨率纹素） | 常量 | §3.2.3 的块大小与槽数（槽数 = 边长²） |
| temporal `depthThreshold` | **0.1** | ≥0 | 表面匹配（线性视深相对差） |
| temporal `normalThreshold` | **0.6** | [-1,1] | 表面匹配 |
| `enableFallbackSampling` | true | bool | 最后一条候选（零运动位置）；**与其余候选同一套判据**（§3.2.2） |
| `enablePermutationSampling` | **false** | bool | 时域起点置换 —— **本仓不消费**（自研图案里没有"起点"可置换，§3.2.1） |
| 时域圆盘候选数 N | **5** | 常量 | 图案条数（另有「重投影点」「零运动位置」各 1 条） |
| 时域圆盘半径 R | **2**（半分辨率纹素） | 常量 | 单位圆盘 → 纹素的尺度（§3.2.1） |
| 黄金角分数 (3 − √5)/2 | 0.38196601125010515 | 常量 | 圆盘候选的角度推进 |
| 扫描规则 | 由近及远、首条命中即停 | 常量 | §3.2.2（半径随 k 单调不减是这条规则成立的前提） |
| temporal `biasCorrectionMode` | **Basic** | Off / Basic / 追射线 | temporal 归一化 |
| spatial `neighborCount` | **2** | 1..8（本仓位掩码上界） | 邻居数 = 扇区数（§3.3）；push 字段 `RestirSpatialPush.neighborCount` |
| spatial `neighborRadius` | **32** | >0（半分辨率像素，实测最远 31 px） | 邻居半径乘数；push 字段 `RestirSpatialPush.neighborRadius` |
| spatial 扇区抖动宽度 | **0.5** | 常量（新图案自己的形状参数） | 方向差的硬下界 = (1−本值)·360°/`neighborCount`；抖动点在扇区内的位置 = (1−本值)/2 = **0.25**（§3.3） |
| spatial `depthThreshold` / `normalThreshold` | **0.1** / **0.6** | 同上 | 表面匹配 |
| spatial `biasCorrectionMode` | **Basic** | Off / Basic / 追射线 | spatial 归一化 |
| Jacobian 距离轴丢弃带（上界） | **9** | >1（带 = `[1/上界, 上界]`） | temporal + spatial 的失配判点；9 = 距离比 3（§3.2） |
| Jacobian 距离轴钳制带（上界） | **3** | >1 | 同上；3 = 距离比 √3，以内照实修正（§3.2） |
| Jacobian 朝向轴丢弃带（上界） | **9** | >1 | 同上；9 ⟺ 两侧之一离样本切平面不足 6.4°（§3.2） |
| Jacobian 朝向轴钳制带（上界） | **3** | >1 | 同上；3 ⟺ 一侧正对时另一侧最多离法向 70.5°（§3.2） |
| `enableFinalVisibility` | true | bool | resolve 追一根 |
| `enableFinalMIS` | **true** | bool | resolve 的三次方混合 |
| final MIS 的粗糙度抬高 | **0.3** | 常量 | resolve 的"粗糙版"BRDF：§3.4 的 `roughness = max(roughness, 0.3)`。本仓实现为字面量，未提为具名常量 |
| final MIS 的 BRDF 上界 | 1e4 | 常量 | §3.4 `MISWeight` 对 `combined` 的 clamp 上界。本仓实现为字面量，未提为具名常量 |
| 材质相似阈值 | 0.5 / 0.25 / 0.25 | 常量 | 判据（§2.8） |
| 最小粗糙度 | **0.03** | 常量 | 材质构造点 |
| 每像素候选数 K（本仓） | **4** | 1..8（本仓配置键） | init 循环 |
| 初始可见性 `TMin` | 1e-3 | 常量 | 所有射线 |
| reservoir `M` 位宽 | 8 bit（255） | 常量 | 打包钳制 |
| `age` 位宽 | 8 bit（255） | 常量 | 打包钳制 |

**§5.2 的来源分组**（全部 `[默认值来源: 默认参数组实测]`）：`maxHistoryLength` /
`maxReservoirAge` / temporal 的 `depthThreshold` / `normalThreshold` / `enableFallbackSampling` /
`enablePermutationSampling` / temporal `biasCorrectionMode` ← **temporal 组**；
spatial 的 `neighborCount` / `neighborRadius` / 两枚阈值 / `biasCorrectionMode` ← **spatial 组**；
`enableFinalVisibility` / `enableFinalMIS` ← **final shading 组**。不来自这三组的：final MIS 的
粗糙度抬高 / final MIS 的 BRDF 上界（两枚在实现侧是**字面量**，见上面两行）、材质相似阈值 /
最小粗糙度（这两枚是 `restir_gi.slang` 材质段的具名常量，§2.8 与 §3.4 引用）、
每像素候选数 K（本仓配置键）、`TMin`（射线地板，§2.9）、打包位宽（§2.2/§2.4）、
**Jacobian 两条失配轴的四个上界**（本仓自定的处置参数，几何含义逐条见 §3.2；§9 第 33 行记着
它替换掉了什么）。

- **数值从哪来**：除 `rtgi.restir_candidates`（K，扫过，见 `git:docs/restir_cleanroom_plan.md` §11.4）
  外，本组数值**沿用参考默认档，未经本仓独立测量**；改它们要先有一轮本仓自己的判据
  （`git:docs/restir_cleanroom_plan.md` §10.5）。
- **参数名**：§5 两张表里的名字是**规格名**，代码侧的具名常量与 push 字段名以生成物为准
  （`kdx/generated/compute_push_types_generated.cppm`）——两套名字**允许不同**（例：规格写
  `maxHistoryLength`，GI 的 push 字段叫 `historyWindow`），对账按**值**不按名
  （`tools/checks/restir_spec_checks.py` 判据 3 就是这个口径）。本轮改名的只有 spatial 的两枚
  （2026-11-14：`numSamples` → `neighborCount`、`samplingRadius` → `neighborRadius`，两条链的
  push 字段与 §3.3 / §4.3 的伪码一起动）；其余行（`maxReservoirAge` / `normalThreshold` /
  `depthThreshold` …）**不改名**。

---

## 6. pass 顺序与 buffer 乒乓

### 6.1 GI

```
每帧：
  init        读 depth/normal/albedo/metalrough + TLAS
              写 reservoir0/1/2 + meta + surface0/1/2            （都写满，天空也要写）
  temporal    读 depth/normal/albedo/metalrough + reservoir0/1/2 + meta（本帧 init）
              读 hist0/1/2 + hist_meta + surface_hist0/1/2（上一帧）
              写 temporal0/1/2 + temporal_meta
  [spatial]   读 depth/normal/albedo + temporal0/1/2 + temporal_meta + 邻居偏移表
              写 spatial0/1/2 + spatial_meta
  resolve     读 depth/normal/albedo/metalrough + TLAS
              读 spatial*（spatial 开）或 temporal*（spatial 关）
              读 reservoir0/1/2 + meta（= init 的四张，final MIS 用）
              写 rtgi_fixed（一阶矩）+ rtgi_fixed2（二阶矩 / specular 拆分）
  帧末 7 条 blit：
      temporal0/1/2 + temporal_meta → hist0/1/2 + hist_meta        （spatial 关）
      或 spatial0/1/2 + spatial_meta → hist0/1/2 + hist_meta       （spatial 开）
      surface0/1/2 → surface_hist0/1/2                              （两档相同）
```

- **提交源必须是本帧最终的那一份**（spatial 开就是 spatial）。提交 temporal 会让 spatial 的贡献
  永远进不了下一帧；提交 init 会把时域累积每帧重置。两者都不报错，只有图声明能分辨。
- `hist*` 与 `surface_hist*` 是"上一帧留下的内容"，本帧第一次接触是**读**；当前帧图是普通逐帧附件。
- 三张 surface 的 blit 与四张 reservoir 的 blit 各自独立，没有"要么都新要么都旧"的原子性 ⟹
  读端必须三张一起判有效（§2.3）。

### 6.2 DI

```
每帧（全部在延迟光照 pass 之前）：
  initial   读 depth/normal/albedo/metalrough + TLAS + DI 灯 buffer
            写 res0/1（finalized）+ surf0/1（本帧表面）
  temporal  读 res0/1（本帧）+ hist_res0/1（上一帧）+ depth/normal/albedo/metalrough
            读 surf_hist0/1（上一帧）
            写 tmp_res0/1
  spatial   读 tmp_res0/1 + depth/normal/albedo/metalrough + 邻居偏移表
            写 spatial_res0/1
  final     读 spatial_res0/1 + depth/normal/albedo/metalrough + TLAS + DI 灯 buffer
            写 rtgi_di_out + shade_res0/1（reservoir 原样；每帧追一根可见性，无复用）
  帧末 4 条 blit：
      shade_res0/1 → hist_res0/1        （**不是** spatial，也不是 tmp）
      surf0/1      → surf_hist0/1
```

- 为什么提交 `shade`：DI 的跨帧历史 = final 写回的那一对，提交 `spatial`/`tmp` 都等于换一条
  数据流；本 pass 现在原样把 spatial 的 reservoir 写进 `shade`（它不再改写 reservoir），保留
  这条提交边的理由是**通道位置单一**（换源要连图声明一起改），不是"某处更新只能写在 shade 里"。
- 本仓用"帧末 blit + 历史附件"表达跨帧，而规格的默认形态是 3 个结构化缓冲轮转
  （`initialOut = (last+1)%3`、`temporalIn = last`、`temporalOut = temporalIn+1`、
  `spatialIn = temporalOut`、`spatialOut = spatialIn+1`、`shadingIn = spatialOut`）。
  两者表达同一件事（本帧最终结果成为下一帧输入），差别只在"轮转靠下标还是靠图的重命名"。

### 6.3 分辨率与尺寸

| 附件 | 链 | 分辨率 | 格式 |
|---|---|---|---|
| GI reservoir / meta / temporal / hist / surface | GI | 半分辨率 | RGBA32F（`weightSum` 跨好几个数量级，fp16 会静默夹在 65504） |
| GI `rtgi_fixed` / `rtgi_fixed2` | GI | 半分辨率 | 一阶矩 fp16、二阶矩 fp32（`O·O` 超 fp16） |
| DI reservoir（res/tmp/spatial/shade/hist） | DI | 全分辨率 | **RGBA32_UINT**（位保持） |
| DI surface / surface_hist | DI | 全分辨率 | RGBA16F |
| DI 直出 | DI | 全分辨率 | RGBA16F |

---

## 7. 退化与边界情形表

| 情形 | 规定输出 |
|---|---|
| `M = 0`（空 reservoir） | 视为无效。GI：`resolve` 两张图写 0；`temporal`/`spatial` **原样透传**上游四条。DI：`initial` 的天空与"一条候选都没选中"两支都写全零；`temporal` 的入口是唯一把 `M` 单独问一遍的地方（`M <= 0` ⟹ 写空），其余 pass 一律按下面的"四条"拒 |
| DI「只有候选数」的 reservoir（`M > 0`、样本四格与 `age` 全 0；= initial 选中灯被遮挡那一档，§4.1） | 按四条判据**算无效** ⟹ `spatial`（中心与邻居两侧）与 `final` 写零、不拿它着色。但 `temporal` 的入口与 `historyLimit` 认它的 `M`：它进 `MergeUpstream` 时权重增量恰为 0，选中判据是严格小于 ⟹ **永远选不中自己**，只有候选数流进池子。两边都没选中时 `temporal` 的产物也是这一档（`M` = 两条相加），照样在 `spatial` 被拒 |
| 天空像素 | GI：`init` 写空 reservoir + `meta=0` + 三张 surface 写"无表面"；`resolve` 写 0。DI：各 pass 写零 |
| 天空判据本身 | 线性视深 `d ≥ kFarDepth`（= **0.9999**）⟹ 视为天空。每个 pass 各持一份 `static const float kFarDepth`，**所有 pass 必须是同一个数**（改一处就要全改；它不是可调参数，是"射线打到远平面"的定义） |
| 归一化分母为 0（`t̂·M` 或 `t̂·piSum`） | `weightSum = 0`（不是 inf/NaN）。后续 `O = radiance·0 = 0`，与"这一像素没有贡献"一致 |
| `t̂ = 0` 但 `M > 0`（全部候选切向/全黑） | 同上：`weightSum = 0`。**不要**写显式分支退回朴素归一化（那条等式已经成立，分支会把等式藏起来） |
| `p = 0`（候选方向在接收面背后） | `Make` 里 `weightSum = pdf > 0 ? 1/pdf : 0`，候选权重 0 ⟹ 不参与选择、不贡献 |
| `weightSum` 为 Inf/NaN（从历史读回） | 规格：**丢弃整条 reservoir**。本仓未实现（§9） |
| Jacobian 非有限 / 退化（两侧至少一侧没朝向样本：背面或恰切向） | `F_d`、`F_c`、`J` 三条一起写 **0** ⟹ 0 落在两条带 `[1/9, 9]` 之外 ⟹ 被丢弃（该历史/邻居不可用）。🔴 不要给 1 |
| `F_d`（距离轴）∉ `[1/9, 9]` | 丢弃该历史/邻居（不钳）——距离比超出 3 倍 |
| `F_c`（朝向轴）∉ `[1/9, 9]` | 丢弃该历史/邻居（不钳）——两侧之中有一侧离样本切平面不足 6.4° |
| `F_d`、`F_c` 都在 `[1/9, 9]` 内 | 各自钳到 `[1/3, 3]` 后**相乘**使用 ⟹ 乘进 `weightSum` 的 `J ∈ [1/9, 9]` |
| 邻居/历史像素越界 | 该候选跳过（不写、不读）。GI spatial 先反射夹回；反射后仍越界 ⟹ 表面判据返回 invalid。GI temporal **不反射**（历史图里没有"这一帧的另一个像素"可以对映，反射一次仍出界由表面判据兜住） |
| 重投影在上一帧相机背后（`(prevViewProj·P).w ≤ 0`） | GI temporal：**整帧不用历史**（原样写 cur）——几何判据的参考量本身就是垃圾，任何"通过"都不可信。旧口径在这里会不校验地接进本像素历史，**已改**（§3.2.2） |
| 邻居/历史表面为天空 | 同"越界"：跳过 |
| 表面不匹配（法向/深度） | 跳过该候选 |
| 材质不相似 | 跳过该候选 |
| 历史 `M = 0` | 跳过（temporal 退化为只用本帧初始 reservoir） |
| 历史不可用（首帧 / 图换代 / 出画 / 表面不匹配，GI 另含圆盘候选与零运动位置全不匹配） | **原样写 cur**，不重新归一化。规格形态是"跑一遍只含本帧的 combine + finalize"，它在实数域上**恒等于** `cur`（`t̂·w·M·t̂/(t̂·t̂·M) = w`），本仓取逐位等价的写法（省掉那两次乘除的舍入） |
| `age > ageLimit`（GI） / `age > maxReservoirAge` | 丢弃该历史（GI 的 `ageLimit` 逐像素固定、跨帧不变，§3.2.3） |
| `historyWindow = 0`（GI） | `M` 钳到 0 ⟹ 历史权重 0 ⟹ temporal 退化成透传（"无历史"档） |
| 灯索引在当帧失效（DI） | 丢弃该历史（GI 无此情形：样本是面点，不是灯索引） |
| DI 邻居 reservoir 无效（`M=0` / `weightSum=0` 等） | 该邻居不进 RIS，但**仍进**第二轮 `piSum` 的分母（`cached` 在有效性判据之前置位） |
| DI `validSpatialSamples = 0`（pairwise） | `canonicalWeight = 1`（canonical 权重归一，不进 MIS） |
| DI `age > 32`（样本年龄上限） | 丢该历史，原样写 cur（本仓自定的上限，§4.2） |
| 可见性三元组全 0（final 追到遮挡） | 样本**保留**：`O` 乘出 0，`M`/选择不变。"样本存在但当前不可见"≠"样本不存在" |
| `weightSum` 为 0 的 reservoir（`M` 仍 > 0） | **算无效**（读端现算的四条里 `weightSum>0` 不成立）⟹ 除 `temporal` 的入口之外各走本表"无效"分支：`spatial` 写零、`final` 写零；它作为**历史**出现在 `temporal` 里时也是原样写 cur（"没有可用样本"与"没有候选"的分工见上面两行）。旧口径「`M>0` 即有效、只是乘出 0」已随有效位一起删除 |
| DI 收尾分母 `t̂ · piSum` 为 0（Basic / bias-corrected 档） | `weightSum = 0`，**精确 0**，不套 `1e-6` 下限：分母为 0 只可能是"本轮一条都没选中"（选中 ⟹ 被选中那条的 `t̂ > 0` 就是 `piSum` 的一个正加项），那时 `pi` 也为 0，0 就是正确值。理由与朴素档的对照见 §4.2 / §4.3、§9 第 16 行 |
| 半→全换算落到非整数纹素 | 一律取块左上 `2h`，uv 取该纹素中心（口径只有一处） |
| `K = 1`（GI 候选数） | 方差 = 0（`n<2`）；combine 只跑一次、选中判据恒真 |

---

## 8. 已知失效模式（验收基线）

这些是**设计自带的缺陷**，不是待办。验收时读数的形态要与它们对得上；若某条明显好于它描述的
形态，先怀疑还有隐藏偏离。

| # | 症状 | 触发条件 | 本仓当前处置 |
|---|---|---|---|
| 1 | **时域斑块（blotch）**：静止画面"过于稳定"，低频大块；去噪器看不到时域变化因而不敢混 | 只有 temporal、窗长偏大、无 spatial | GI/C 链保留 spatial 作为破除手段；`restir_spatial` 默认关（读数仍差，见 `docs/restir_standard_adoption.md`） |
| 2 | **运动时亮团**：相邻帧的样本粘成团移动 | 只有 temporal，且相机/物体运动 | 同上；另外 GI 可用 permutation sampling（默认关）；DI 侧已不消费（§9 第 29 行） |
| 3 | **复用偏置**：几何/阴影边界处偏暗或偏亮，且不会随采样增多收敛 | 跨面复用（Basic 只做 MIS 式归一化，不纠正） | 接受：Basic 是默认档；完全纠正需要"按上一帧数据验证样本能否由该来源产生"（追射线），需要上一帧 BVH |
| 4 | **可见性复用偏置**：阴影边缘暗/亮 | 丢弃不可见样本 / 跨面复用可见性 | **机制已删除**（2026-11-13，§9 第 31 行）：每帧追一根、无复用，这一类偏置随之消失 |
| 5 | **空间样本越多偏置越强** | `neighborCount` 增大 | 默认 1（DI）/ 2（GI），邻居数不随中心 `M` 变（无 boost） |
| 6 | **火点/闪点（firefly/boiling）**：单片区域概率性亮一帧又消失 | 极低概率的高亮样本被采中并经复用扩散 | **接受**：本仓**没有**沸腾过滤（2026-11-13 删除，§9 第 30 行）。这是估计量本身的方差，只能靠更多/更好的初始样本或另立自研抑制方案（需先有画质读数） |
| 7 | **低粗糙度镜面失效**：ReSTIR 在低粗糙度下不稳定、更稀疏；去噪器友好度差 | `roughness` 小、GGX 尖峰 | final MIS（默认开）把 ReSTIR 结果与初始信号按三次方启发式混合；本场景实测它不是主因（§9 与读数台账） |
| 8 | **初始采样不足导致的沸腾**：稀疏、极噪的初始信号被复用放大 | 初始候选少 / 灯多 / 环境有极亮小立体角 | K=4（GI）+ DI 8+1+1+1 的规格形态；本仓 DI 只做单流均匀（§9）。缓解手段 = 更多的初始样本或预采样表 |
| 9 | **缺上一帧几何导致的动态偏暗** | 没有上一帧 BVH/材质/变换时，bias correction 只能用当前数据近似 | 接受：Basic + 当前帧材质 + 历史位置/法向（§9 第 17/18 行） |
| 10 | **空间复用方差大**：`p_cur/p_nb` 在掠射处无界 | 邻居接收面与当前面法向差大 | 接受：这是估计量本身的方差，不是漏乘因子；不要用调半径/样本数掩盖它 |

---

## 9. 本仓与规格的偏离表

判决口径：**架构约束** = 规格能做、本仓既有契约/设备/子系统确实做不到（点名缺什么）；
**scope cut** = 能做而没做（必须写何时接回）；**多余机制** = 规格没有、本仓多做（默认标待删）。

| # | 特性 | 规格行为 | 本仓行为 | 判决 | 证据 |
|---|---|---|---|---|---|
| 1 | GI 初始样本来源 | 候选来自 DI 对次级面的着色（每条自带源密度） | K=4 余弦候选（本规格 §3.1 的形态） | **scope cut** —— 何时接回：DI 链的次级面着色接上之后替换/补充 | `restir_init.comp.slang`；`docs/restir_di_plan.md` Stage 5 |
| 2 | GI reservoir 存储 | 打包结构体 + 16×16 块线性寻址 | 三张 RGBA32F + 元数据图（逐像素） | 等价实现（图内 pass 必须写 image；格式差异不改算法） | `restir_gi.slang` 存储契约段 |
| 3 | GI 打包精度 | `normal` snorm2x16、`radiance` 32-bit LogLuv、`M`/`age` 8 bit | 全 float32（无损） | 本仓更精确（非偏离方向） | 同上 |
| 4 | GI final MIS 的初始样本 | 读次级面 G-buffer 的单条初始样本 | 读 `init` 本帧的四张（K 候选 RIS 后的结果） | 偏离（语义不同：MIS 的一方是 K 候选而非单样本）；待 §1 接回后消掉 | `restir_resolve.comp.slang` 绑定 11..14 |
| 5 | GI 半率棋盘采样 | 可选（`activeCheckerboardField`；影响邻域半径 1/2、抖动半径 4/8） | 无（恒全像素，半径 1） | **scope cut** —— 何时接回：需要半率采样时 | 五条 pass 都没有棋盘参数 |
| 6 | GI/DI 追射线的 bias correction | 可选档（对每个来源样本追一根验证） | 未实现 | **架构约束**：缺上一帧 BVH（只有当前 TLAS）。一旦有 previous TLAS 即可接 | `docs/restir_di_plan.md` §3；债-194 |
| 7 | GI 融合 spatiotemporal pass | 可选（一条 pass 内做时域+空间，双轮循环 + 缓存掩码） | 拆成两条独立 pass | 等价（性能形态差异） | `restir_temporal` / `restir_spatial` |
| 8 | GI 候选集方差（第 4 张图） | 规格不写（由去噪器侧管） | `init` 算逐通道样本方差（出射域）、`resolve` 乘 `weightSum²` 写二阶矩 | **多余机制**（保留：去噪尾需要）；删它要先换掉自研尾 | `restir_gi.slang` 方差段 |
| 9 | GI 天空亮格的确定性 NEE | 规格不写 | 启动期挑出通量最大格，从随机候选里拿掉，`resolve` 单格求积后加回 | **多余机制**（保留：否则该格闪点；删它要接受火点） | `restir_resolve.comp.slang` NEE 段 |
| 10 | DI 初始采样 | 四类源 + MIS 混合（8/1/1/1，权重 `n_k/N`），`M` 强制 1 | 单一流：对 16 个灯槽做均匀 RIS，`M` = **全部 16 槽**（含空槽），`target/selectionPdf` | **scope cut** —— 何时接回：需要面光/环境光/BRDF 采样或灯数 > 16 时。当前 12 灯场景差 1.33× 已由"数全部槽"抵掉 | `rtgi_di_initial.comp.slang` |
| 11 | DI 灯模型 | `flux / dist²` | `color·intensity·max(0, 1 − dist/range)` | **架构约束/刻意不同**：必须与渲染器前向直接光同一式，否则读数无法归因 | `rtgi_di_light.slang`、`pbr.slang` |
| 12 | DI 方向光 | 有限锥（`solidAnglePdf = 1/Ω`）+ 盘采样 | delta（`solidAnglePdf = 1`，`intensity` 当辐照度） | 刻意不同（与灯模型一致）；接面光时一并重审 | `rtgi_di_light.slang` |
| 13 | DI 灯索引跨帧映射 | 翻译表（灯集合/顺序可变） | identity + 灯身份 hash（count/颜色/范围/类型；变 ⟹ 丢一帧历史） | 偏离（已知）；残余风险 = 同槽换"全同但位置不同"的灯不触发 | `vkresources_di_lights.cppm`、`rtgi_di_temporal` |
| 14 | DI reservoir 存储 | 3 个结构化缓冲轮转 | 五对 RGBA32_UINT 纹理（initial/tmp/spatial/shade/hist）+ 帧末 4 条 blit；两张图各 4 通道的通道表由本仓自定（§2.4：样本身份与权重 / 可见性证据） | 等价实现（同一件事：本帧最终 → 下一帧输入）；**通道布局不是规格规定的**，是本仓自己的编码 | `render_graph_contracts.cppm`、`kRtgiDiCommits` |
| 15 | DI 有效性 | 一枚随样本存储的"有效位"（灯索引字段非 0 即有效） | **没有有效位**：解码后现算 `M>0 && targetPdf>0 && weightSum>0 && lightIndex<maxLights` | 本仓更严（灯索引无翻译表，越界必须在读端拒）；把"有效"做成独立字段会与 `M`/`weightSum` 的现算判据分叉（一条样本被清零后仍可能带有效位） | `rtgi_di_reservoir.slang::diReservoirIsValid` |
| 16 | DI 收尾分母的零处置 | **两条**：bias-corrected 档 `weightSum·pi/(t̂·piSum)` 在分母为 0 时给**恰为 0**；朴素 / pairwise 档 `W/(t̂·M)` 与 `W/(t̂·max(1,n))` 同一条 `den == 0 ? 0 : …` | **两条规定，各自成立**：`CloseBiasCorrected` 精确判 0（可达性：分母为 0 只可能是"本轮一条都没选中"，那时 `pi` 也是 0 ⟹ 0 是算出来的正确值，见 §4.2 末段）；`Close` / `ClosePairwise` 走 `max(…, 1e-6)` **数值下限**（那两处的分母里没有"被选中那条候选"，`t̂=0` 与 `M=0` 各自都能单独把分母压成 0，`0/0 = NaN` 会沿两张 UINT 图逐位传到 final，症状是像素变黑而不报错） | **等价 + 数值护栏**（不合并成"一条式子带不带下限参数"：合并会把 bias-corrected 档的"恰为 0"变成 `0/1e-6` 的巧合，而两种都不会报错） | `rtgi_di_reservoir.slang::diSafeDenominator`（1 条定义 + `Close` / `ClosePairwise` 两处调用）、`DiReservoirStream::CloseBiasCorrected`；判据 = `tests/test_restir_gi.cppm` 的 DI 源树契约（`diSafeDenominator(` 恰 3 处、`CloseBiasCorrected` 自己判 0 那两条）+ `tests/test_restir_gi_algebra.cppm` op21 sub 7 的 `piSum=0` / `pi=0` 两档与 sub 15 的"两侧权重都是 0"那档 |
| 17 | 从历史读回时的 Inf/NaN 丢弃 | 丢弃整条 reservoir | 未实现 | **scope cut** —— 何时接回：接面光 UV 采样与打包往返之后（当前只写有限值） | `rtgi_di_reservoir.slang` 无对应分支 |
| 18 | DI basic correction 的 `temporalP` 材质 | 上一帧那个面的材质 | **当帧**材质（表面历史不存材质） | 偏离（已知）；接上一帧材质 G-buffer 即可消 | `rtgi_di_temporal.comp.slang` 文件头 |
| 19 | DI/GI spatial 第二轮 `ps` 的材质 | 邻居面的材质 | 当帧材质（邻居面只提供位置/法向） | 偏离（已知，裁决 = 两条 pass 材质来源必须同一处，保证接受率可比） | `restir_spatial.comp.slang`、`rtgi_di_spatial.comp.slang` |
| 20 | GI 零运动位置那条候选 | 跳过几何判据（normal/depth），只判材质与 `M`；用途是"当前表面在上一帧不存在" | 保留这条候选（排最后、与中心重合时跳过），但**取消豁免**：法向 + 线性视深 + 材质 + `M` 四条与其余候选完全同 | **刻意偏离（本仓自定）** —— 自 §2.6 的表面历史接上之后，几何判据比的是真上一帧表面，豁免等于在这一个位置关掉唯一能认出"这块历史不是这块面"的校验。方向由本仓消融读数定（窗长 20→0 ⟹ 推拉运动瞬态 mAD 18.0→2.95 ⟹ 错的历史比没有历史贵）。代价：解遮挡处少一次"兜底接到旧画面"的机会 ⟹ 那些像素本帧只用 K=4 初始候选。实测静止/平移机位占比 0% | `restir_temporal.comp.slang::gatherHistory`、`temporalHistoryCandidate` |
| 21 | 随机数来源 | GPU 随机采样器（帧号 + 像素种子） | 纯整数哈希（`hashU`），逐位确定 | 刻意不同（本仓的"多进程同帧逐位相同"判据依赖它）；分布性质相同、序列不同 | `rtgi_hemi.slang` |
| 22 | 邻居偏移表的构造与容器 | Halton(2,3) → 同心映射，8192 项 `float2`、无量化、半径上界 1.0 | 同（`StructuredBuffer<RestirNeighborOffset>`，8B/项，无量化） | 一致（无偏离；图案由本仓自定，不继承外部量化口径） | `rtgi_restir_offsets.cppm` |
| 23 | 沸腾过滤的归约 | 两级：wave 内求和 → 每 wave 一条 shared 槽 → 一 wave 再求和 | **不再适用**：机制已删（2026-11-13），本仓没有归约、没有 barrier | 本行随机制作废（判决与接回时机 → 第 30 行） | 无（`restir_gi.slang` / 两个 temporal pass 里都不再有该段） |
| 24 | DI pairwise MIS | 可选非默认 mode | 已接（配置键默认 false）；`canonicalWeight` 只作 pass 内暂存 | 与规格一致（多一个可选 mode） | `rtgi_di_spatial.comp.slang` |
| 25 | DI `rtgi_di_out` 的消费者 | 直接参与最终着色（与 GI 的初始样本合一） | **已接一半（2026-11-21）**：deferred `light` pass 的 binding 57 直接加它（点光源出射 radiance；方向光仍走 `shadeLights`，点光由 `fillLightData(pointLightsViaDi=true)` 从前向数组移进 DI 数组）。与 GI 初始样本的合一仍**未接** | **部分接回** —— 剩余半边仍是 scope cut，何时接回：§9 第 1 行（DI 次级面 → GI 初始样本） | `render_graph_feature_compiler_plans_rtgi.cppm`（`planRtgiDi`）、`light.frag.slang`、`render_list_impl.cppm` |
| 26 | DI disocclusion boost + `discountNaiveSamples` | 规格不写（公开论文没有）；参考实现在画质问题之后补的两条启发式（`M < targetHistoryLength` 时提高邻居数；`M ≤ 2` 的邻居跳过） | **已删除（2026-11-13）**：邻居只按表面/材质/有效性筛选，邻居数恒 = `numSamples`；三枚 push 字段与 `NAIVE_SAMPLING_M_THRESHOLD` 一并移除 | **多余机制（已删）** —— 论文口径。要接回必须先有本仓自己证明"它治的是真问题"的画质读数 + 一条能红的判据 | `rtgi_di_spatial.comp.slang` |
| 27 | GI 深度判据的"期望上一帧视深" | `currentLinearDepth + motion.z` | 当前世界点经上一帧矩阵投出的 `.w`（同测度） | 等价（本仓没有 motion 向量） | `restir_temporal.comp.slang::reprojectToHalf` |
| 28 | GI 时域候选图案与扫描结构 | 8 项 3×3 环表 + 起点环形轮转 + 固定 6 次扫描（`i == 5` 切 fallback 语义），半径 1 | **已换成自研构造（2026-11-13）**：低差异圆盘（面积分层半径 + 黄金角推进）5 条候选、半径 2、**由近及远**、首条命中即停；图案住在 shader 里的小函数，无 buffer、无新绑定、push 结构不变 | **本仓自定**（图案与扫描次序都是工程选择，不是事实；§3.2.1 / §3.2.2 给了选型读数）。何时再动：扫参轮（`git:docs/restir_cleanroom_plan.md` §10.5） | `restir_temporal.comp.slang::temporalDiscOffset`、`gatherHistory`；反向锚点 = `tests/test_restir_gi.cppm`（旧图案与旧扫描形状回来了就红） |
| 29 | DI 时域候选搜索 | **论文口径 = 单像素重投影**（§4.2）；参考实现另有工程增强：9 邻域抖动搜索（首条匹配就停）+ `i==0` 的 permutation sampling（`JenkinsHash(frameIndex)` 作种子） | 单像素重投影：`prevPos` 是唯一候选，表面匹配不过就原样写 `cur`；不做邻域搜索、不做置换采样（`jenkinsHash` 与 `diApplyPermutationSampling` 均已删除；push 里 `enablePermutationSampling` 字段也曾为布局稳定留着，2026-11-14 一并删除 ⟹ `RtgiDiTemporalPush` 24B → 20B） | **scope cut** —— 参考特有的增强，论文没有。何时接回：需要更强的解遮挡处理时（邻域搜索提高历史命中率，代价是跨面样本带来的额外偏差） | `rtgi_di_temporal.comp.slang`、`rtgi_di_reservoir.slang`、`rtgi_hemi.slang` |
| 30 | 沸腾过滤（boiling filter） | 规格不写（**公开论文没有这条机制**）；参考实现在画质问题之后补的 firefly 抑制：temporal 合并之后按"组内非零权重平均 × `10/clamp(strength,1e-6,1)−9`"（默认 `strength = 0.2` ⟹ 41 倍）清空高权重 reservoir，GI 权重 = `lum(radiance)·weightSum`、DI 权重 = `weightSum` | **已删除（2026-11-13）**：两个 temporal pass 的 `groupshared` 归约、两条 barrier、清空处置、push 两格与配置两键（`rtgi.boiling_filter` / `rtgi.boiling_filter_strength`）全部移除；判据函数（`restirGiShouldBoil` / `restirGiBoilingWeight` / `diReservoirShouldBoil` / `diReservoirBoilingWeight`）一并删除。push 尺寸：`RestirTemporalPush` 40B → 32B、`RtgiDiTemporalPush` 32B → 24B | **scope cut**（多余机制，已删）—— 论文口径。何时接回：**出现 firefly 且自研方案有读数时**（先有本仓自己的画质结论 + 一条能红的判据，不要按参考实现的阈值形状抄回来） | `restir_gi.slang`、`rtgi_di_reservoir.slang`、`restir_temporal.comp.slang`、`rtgi_di_temporal.comp.slang`；反向锚点 = `tests/test_restir_gi.cppm` |
| 31 | DI 可见性复用 + `age` 的可见性年龄语义 | **论文口径：reservoir 只有 `(灯, uv, 权重, M)`；final 每帧对选中样本追一根可见性射线，没有任何复用窗口。** 参考实现另存可见性三通道（6/8 位量化）+ 屏幕距离 + "可见性几帧前生成"的年龄，final 先按 `age ∈ (0,4] && \|spatialDistance\| < 16` 复用、命中不追 | **已删除（2026-11-13）**：reservoir 字段回到 `lightIndex / sampleUV / weightSum / M / targetPdf / age`（`res1 = (M, age, 0, 0)`）；`diReservoirStoreVisibility` / `diReservoirReuseVisibility`、可见性量化常量、spatial 的 `spatialDistance +=`、final 的复用分支与 `enableVisibilityShortcut`（含配置键 `rtgi.di_visibility_shortcut`）全部移除；`age` 改为**样本年龄**（initial 0、temporal +1），并新增本仓自定的 `kMaxSampleAge = 32` 上限。 遮挡的处置**不**补回任何可见性字段：initial 选中灯被遮挡时只"保 `M`、清样本"（§4.1），reservoir 里仍然没有"这条样本看不看得见"这一格，final 照旧每帧一根 | **scope cut**（多余机制，已删）—— 论文口径。何时接回：**可见性复用重新实现且自带偏置说明时**（先有一次能红的画质读数；只加参数/阈值不算接回） | `rtgi_di_reservoir.slang`、`rtgi_di_initial.comp.slang`、`rtgi_di_temporal.comp.slang`、`rtgi_di_spatial.comp.slang`、`rtgi_di_final.comp.slang`、`kdx/frame/gi/rtgi_di*.cppm`、`kdx/base/config/runtime_config*.cppm`；反向锚点 = `tests/test_restir_gi.cppm` / `tests/test_restir_gi_algebra.cppm` |
| 32 | GI spatial 的邻居选取 | 从预生成的低差异圆盘表里**连续取 N 项**，表项的二维值直接当偏移（起点每帧每像素随机；一批之内的方向差**没有任何保证**——实测连续 8 项的一批内最小方向差中位只有 7.7°） | **已换成本仓设计（2026-11-13）**：半径侧照旧吃同一张表（`r_i = \|table[(startIdx+i)&8191]\|`，每个邻居的边际分布逐位不变），方向侧换成**扇区分层**——整圈按 `numSamples` 等分、第 i 个邻居只在第 i 个扇区的**中间一半**里抖、整张扇形再被每帧每像素的相位旋转 ⟹ 方向差的硬下界 = 180°/`numSamples`。另加一条判点：**截断后落回本像素的邻居不算邻居**（表里 13/8192 项如此，否则同一条 reservoir 被 `Combine` 两次、`M` 双计）。不做提前停、不按由近及远排（理由 → §3.3） | **本仓自定**（选取规则是工程选择而不是事实；§2.7 / §3.3 已同步成本仓口径） | `restir_spatial.comp.slang::makeSpatialBatch` / `neighborPixel`；判据 = `tests/test_restir_gi.cppm` 的「spatial 邻居选取」用例 + 「restir gi 源树契约」②a′ 那组；读数 → `git:docs/restir_cleanroom_plan.md` §10.11 |
| 33 | Jacobian 的丢弃 / 钳制策略 | 只对**合成值**判一次界：`J > 10` 或 `J < 1/10` ⟹ 丢弃，否则把 `J` 钳到 `[1/3, 3]`。一个数同时代表"样本离两个接收面远近差多少"与"两个接收面看它的角度差多少" | **已换成本仓设计（2026-11-13）**：先拆成两条失配轴——**距离轴** `F_d = d²_old/d²_new`、**朝向轴** `F_c = cos_new/cos_old`——**各自** `[1/9, 9]` 丢弃、**各自** `[1/3, 3]` 钳制，再把钳过的两轴相乘（合成使用范围 `J ∈ [1/9, 9]`）。退化答案改成**两侧各自 `cos > 0`** 的显式朝向判点：⚠ 这**不改判决**（旧写法 `saturate` 把背对压成 0 ⟹ 分母 ≤ 0 命中同一条退化分支，也是丢），改的是**理由的形态**——"两侧都看得见样本"本来就是复用的前提，藏在一次 clamp 里就看不出它是判点，而一旦有人把它"简化"成只判一个符号，两个负号相消就会让背面两侧给出一个落在带内的正数比值；退化仍给 0，而 0 落在两条带之外 ⟹ 必然被丢。带口判式写成"两个方向都成立"，NaN 结构上进不去（旧写法要靠上游 `isfinite` 兜） | **本仓自定**（乘积把两种性质不同的失配读成同一个数：距离差 3 倍 = 大概率不是同一块表面 ⟹ 该丢；朝向差 3 倍 = 掠射，常常完全合法 ⟹ 该留、至多钳。分开定界才各自有数、各自能归因。四条界各自的几何 → §3.2 那张表 + §5.2 四行。代价说清：合成值的使用范围由 `[1/3, 3]` 放宽到 `[1/9, 9]`） | `restir_gi.slang::restirGiJacobian` / `restirGiKeepJacobian` / `restirGiWithinFactorBand` 与四枚 `kJacobian*` 常量；判据 = `tests/test_restir_gi_algebra.cppm` op13（10 档真模块对拍，含三档"与乘积口径判决/数值不同"、一档"两轴都带内 ⟹ 不钳"、与"两侧都在背面"档）+ `tests/test_restir_gi.cppm` 的同名 CPU 镜像与源树锚点；读数 → `git:docs/restir_cleanroom_plan.md` §10.12 |
| 34 | delta 灯 target 的 `/ solidAnglePdf` 分母 | 规格 §1.1 把 DI 的 target 写成 `luminance(BRDF·cos·sample) / solidAnglePdf`（§4.1 的 `MISBlend` 收尾同样除 `lightSolidAnglePdf`）；而 §2.6 已把 delta 灯（点光 / 方向光）的 `solidAnglePdf` 钉成 **1** | 本仓只送 delta 灯：三条构造路径（`diSamplePointLight` / `diSampleDirectionalLight` / initial 里的 `selectedSample`）都把 `solidAnglePdf` 写成 `1.0`，`diLightTargetPdf` 因此**不除**这个分母——该字段在算术里一次都不读（`x / 1.0` 与 `x` 逐位等价） | **等价**（分母按 §2.6 恒为 1，所以"不写那次除法"不是偏离）。⚠ 接**面光**（`solidAnglePdf` 由灯面立体角给）时必须恢复 `/ max(solidAnglePdf, 1e-8)`；恢复点写在 `diLightTargetPdf` 的头注释里，字段本身就是那条锚 | `rtgi_di_light.slang::diLightTargetPdf`、`rtgi_di_initial.comp.slang` |
| 35 | 两条链的选中判据（比较符） | 规格 §1.2：`u · (W + w_i) < w_i` 用**严格小于**，两条链同一条规定 ⟹ 边界相等**不换**样本（零权重候选既不进累加器、也不把已选中的样本换掉；唯一可达的并列点是 `w_i = 0 ∧ u = 0`） | GI 的 `RestirGiStream::Push` / `PushNormalized` 与 DI 的 `DiReservoirStream::Absorb` 是同一条式子（乘完再比：`random · W < w_i`），边界相等都不换样本。GI 侧 2026-11-14 之前写的是 `≤`，本轮统一到 `<`，§1.2 随之只留一条规定 | **一致**（登记这一行是为了留住"为什么必须是严格小于"的理由与判据，不是登记偏离） | `restir_gi.slang::RestirGiStream`、`rtgi_di_reservoir.slang::DiReservoirStream::Absorb`；判据 = `tests/test_restir_gi_algebra.cppm` 的「Combine 边界并列」+ Make `pdf=0` / `pdf<0` 三条用例（改回 `<=` 实测红 27 条断言） |

| 36 | 逐像素历史窗（本仓自定，2026-11-24） | 规格 §3.2 只给全局 M 上限；参考实现没有逐像素启发式 | 每个像素用**屏幕位移 ≥0.25 px** 或 **`|ΔviewZ|/viewZ ≥0.002`** 时把 M 压到 1，否则用全局窗（静止 = 8）。参考 uv 取块左上全分辨率纹素中心（与 `samePointTol` 同源） | **多余机制（保留）**：全局 rh1 会把静止像素历史一起压短、静态锚会变；本仓读数 wallhalo2 9.62→1.47、精确帧 60 静态锚与默认逐位相同 `1f451ec5…`；删它要接受推拉墙面光晕 | `restir_temporal.comp.slang::kRestirPixelMotionWindowPx` / `kRestirPixelDepthRelWindow`；读数 → `docs/在飞帧_plan.md` §4.2.12 |

---

## 10. 输入 / 输出对照表（施工图）

### 10.1 GI

| pass | 输入（buffer + 语义） | 输出（buffer + 语义） | 关键不变量 |
|---|---|---|---|
| `init` | depth（全率，天空判据）、normal（oct）、albedo、metalrough、TLAS、次级面颜色/辐亮度来源 | reservoir0/1/2（`position/weightSum`、`normal/M`、`radiance/age`）、meta（`varLum / 0 / skyFlag / 0`）、surface0/1/2（`P/viewDepth`、`N/valid`、`albedo/packedMR`） | ① 天空写空 reservoir + `meta=0` + 无表面；② 每 texel **必写**全部 7 张（下游无条件读）；③ `radiance` = 裸 L；④ `weightSum` = `Σ(t/p)/(t̂·M)`；⑤ `M`/`age` 存 float |
| `temporal` | 上一行四张（本帧 init）、hist0/1/2+meta、surface_hist0/1/2、depth、normal、albedo、metalrough | temporal0/1/2+meta | ① 历史不可用/无效/全不匹配 ⟹ **原样透传**；② `J` 乘在 `weightSum` 上，`radiance` 不动；③ `M = min(M, 窗长)`、`age++` 在 `J` 之后；④ basic 归一化的 `piSum` 含 `t̂·K` 与 `temporalP·M_H`；⑤ **没有**组内归约/清空那一步（合并产物直接写盘，越界线程首行早退） |
| `spatial`（可选） | temporal0/1/2+meta、depth、normal、albedo、metalrough、邻居偏移表 | spatial0/1/2+meta | ① 无 Jacobian 则不许合并；② 两轮必须同一批邻居（缓存掩码）；③ 无 boost / 无 discount / 无 `age++`；④ 越界反射夹回 |
| `resolve` | spatial*（或 temporal*）、init 四张、depth、normal、albedo、metalrough、TLAS | `rtgi_fixed`（出射 radiance 一阶矩）、`rtgi_fixed2`（二阶矩或 specular 拆分） | ① `O = BRDF·(radiance·weightSum)·visibility`；② 天空与 `M=0` 都写 0；③ visibility 乘在 radiance 上（BRDF 之前）；④ MIS 权重三次方；⑤ 二阶矩 = `O² + var·weightSum²` |

帧末 7 条 blit 见 §6.1。

### 10.2 DI

| pass | 输入（buffer + 语义） | 输出（buffer + 语义） | 关键不变量 |
|---|---|---|---|
| `initial` | depth、normal、albedo、metalrough、TLAS、DI 灯 buffer | res0（`asuint(weightSum)/asuint(targetPdf)/lightIndex/uvPacked`）、res1（`M` / `age` / 0 / 0）、surf0（`P/valid`）、surf1（`N/viewDepth`） | ① 表面历史在灯采样**之前**写；② `M` 的口径与选择概率分母一致；③ 先 finalize 再编码；④ 天空四张都写 0；⑤ 初始射线命中 ⟹ **保 `M` 清样本**（res0 六格里只有 `res1.x = M` 非 0，样本四格与 `age` 清零），不存可见性；天空与"一条候选都没选中"两支才写全 0（§4.1）|
| `temporal` | res0/1（本帧）、hist_res0/1、surf_hist0/1、depth、normal、albedo、metalrough、灯 buffer | tmp_res0/1 | ① 0 射线；② 入口只问 `cur.M > 0`（**不是**四条有效性，§4.2）；`historyLimit = 窗长·cur.M`（唯一上限，见 §4.2），`prevM` 用钳制后的值；③ `prevPos` 是唯一候选（单像素重投影）；④ 历史不可用/出画/表面不匹配/`age > 32` ⟹ 原样写 cur；⑤ basic 归一化的 `pi`/`piSum`；⑥ **没有**组内归约/清空那一步（合并产物直接写盘，越界线程首行早退） |
| `spatial` | tmp_res0/1、depth、normal、albedo、metalrough、灯 buffer、邻居偏移表 | spatial_res0/1 | ① 0 射线；② 无 Jacobian（样本身份是灯索引）；③ 邻居只按表面/材质/有效性筛选（无 boost、无 discount），`cached` 在有效性判据之前置位；④ `piSum` 用 `self.M` 起算；⑤ 半径单位 = 全分辨率像素；⑥ pairwise 与 Basic 互斥 |
| `final` | spatial_res0/1、depth、normal、albedo、metalrough、灯 buffer、TLAS | `rtgi_di_out`（`O,1`）、shade_res0/1（reservoir 原样） | ① **每帧无条件追恰好一根**可见性（无复用窗口）；② `O = BRDF·cos·value·vis·weightSum`（**不再除** `t̂·M`）；③ 天空/无效写零（含写回两张）；④ reservoir 不改写（没有 `age`/距离归零） |

帧末 4 条 blit 见 §6.2。

---

## 11. 本规格有意不规定的部分

这些必须在集成层定下，且只允许有一个真相源。实现者不要在这里"自己发明一个值"再让别处去猜：

1. **随机数发生器**：只要求"给定 (像素, 帧, 通道) 是确定性的均匀序列"，且不同用途**不共用**
   同一条流（共用会让选择判据与邻域起点相关，症状是"某些像素的历史接受率异常高"，极难归因）。
   ⚠ "给定 (像素, 帧)"是**上界**而不是要求：某条流可以只用其中一部分。年龄上限就**故意不吃帧号**
   —— 那里每帧重掷会把"要不要断开这条链"变成每枚新硬币（§3.2.3）。
2. **天空/环境的辐亮度来源**：查表还是贴图，本规格只要求"方向 → 辐亮度"是确定的、与射线
   方向一一对应。
3. **初始候选射线的远界**：必须由场景包围体给出；本仓当前用 1000 m 的占位值，这是已知待还项。
4. **G-buffer 布局**：`albedo`/`metallic`/`roughness` 的存放形态只要求"同一次读取里取同一个
   纹素"。本仓的 `metalrough.r = metallic`、`.g = roughness` 是集成层约定。
5. **帧号与历史换代**：历史图第一次被读之前必须确认"它装的是上一帧的结果"（新分配资源的
   内容是未定义的）。判据由集成层给（本仓 = 图附件 generation）。
6. **灯数组容量与上传时机**：本规格只要求"选择概率的分母 = 池子里实际的槽数"，且槽数与上传
   互相对账。
