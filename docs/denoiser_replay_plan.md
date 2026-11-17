# 去噪尾对撞与旧刀重放（第二阶段计划）

> 状态：**现行**（2026-11-18 立项，用户睡前定方向）。前置 = 世界单位归一到米（`docs/world_units_plan.md`）
> + P2 split/demod + P3 confidence/mvZ。上阶段（P1/P1.5、方斑归因、K/M）→
> `docs/denoiser_completion_plan.md` §13/§14 与 `docs/nrd_shape_plan.md` §6.1.0.20–22。
>
> 本文只回答：对撞怎么量、先补哪些工具洞、旧刀按什么症状请回来、判据边界在哪。
> 读数与批次账写在执行时的 §执行记录。

## 1. 已定的判断（不要再翻案）

- **ReSTIR 不是第一嫌疑**：真 NRD 在同一份信号上干净；P1.5 把 hitDist 从退化档标定后，NRD 的输出
  变了 15–25× 地板，而湿面方斑的规则度/间距/强度在第三位小数以下不动 ⟹ **方斑也不是 hitDist**。
- **自研尾的差距是"我们的尾"，不是"信号"**：同一份输入交给 NRD 能干净 ⟹ 信息够。
- 下一步不是继续找 ReSTIR 的错，而是：**两条尾在同一套面具、同一把尺下对撞 → 归因到我们的哪一环
  → 按症状重放旧刀**。

## 2. 测量矩阵

### 2.1 四臂

| 臂 | 内容 | 用途 |
|---|---|---|
| N0 | 现自研尾（12/6、γ=2、`nrd_shape`） | 基线 |
| NRD | `nrd_external`（真 NRD） | 上界参照 |
| NEW | P2+P3 接全后的自研尾 | 本阶段主角 |
| REF | NRD 的干净档（同 NRD，仅作目检/量级参照） | 不当"必须超过"的数值目标 |

### 2.2 场景 × 运动（每个组合都出四臂）

1. 静态收敛帧（落帧 256）。
2. 慢 dolly（自动 step）。
3. 快 dolly（自动 step ×4）。
4. **横向 truck（左右）**——用户原话"左右移动下最明显"，**现有工具没有横向档，必须先补**。
5. 用户湿面机位 + 方斑机位各一套（不是只跑 A/B）。

口径：**同一屏幕空间运动**（自动 step 随相机距离走；世界单位归一后自然 ×100，别用绝对米数抄旧值）。

### 2.3 指标（全部走 imgqa 现有算子 + region mask）

- 帧间 `lag_p50/p99`、`lagdiff`；
- 火点 `#>1/#>2/#>4`；
- 块 `std/mean`、`dcr_rms_p50`、`ssim`；
- **方斑规则度**（同一盒、同一把线性亮度→16 px 箱式模糊→沿 x 自相关）；
- 逐区域：`pavement_wet near/mid/far`、`pavement_dry`、`wall_mineral`、`doorframe/doorpanel`、
  `plaster_wall`；
- 每张表必须带：合同档（P1/P1.5/P2/P3）、mask、**同构建地板**（没有地板 = 读数不可判）。

## 3. 先补四个工具洞（不补则运动档归因做不了）

1. **motion 每行只采 `kMotionAttachment`** ⟹ `--attachments` 只喂静态采集；补进 motion 路径
   （否则运动档搭不出 ①②③④ 四级阶梯，无法回答"方斑在哪一级出现"）。
2. **`nrd_external` 图里没有 `rtgi_diffuse`**，而采集侧三枚必请求项不可覆盖 ⟹ 该臂静态采集 404；
   让 `requestedAttachments()` / `requiredAttachmentNames()` 吃 `--tiers`（上一批已记
   `denoiser_completion_plan.md` §14.5）。
3. **回读白名单缺 `rtgi_hitdist` 与 `rtgi_fixed2`** ⟹ 无法直接验证外部臂的 `.a`（hitDist）与
   自研臂的米制距离；补白名单（只加读回，不改图）。
4. **新增横向 motion（truck）**：左右平移，步长同样按屏幕空间自动档；与 dolly 共用阶梯/裁图/台账。

## 4. P2 / P3：把 `nrd_shape` 的合同接全

### P2 split + demod（自研尾也吃）

#### 先对齐口径（这一步最容易做错）

- **自研 ReSTIR 尾是"出射"口径**：`light.frag` 的 `readRtgiFinalBrdf()` 分支把
  `rtgi_diffuse_full` **直接加**（`restir_resolve` 写的是 `BRDF·radiance·visibility`，
  diffuse+specular 已合并）；**legacy 臂（`restir=false`）才是入射口径**，走 `rtgiDiffuse`
  （π 与 albedo/π 在那里乘）。P2 改的是 ReSTIR 臂 ⟹ **出口必须重建"出射"**，
  消费者不用改；若错误地重建"入射"，会双乘 albedo（金属面直接黑）。
- 外部臂的公式就是标准分解（`rtgi_nrd_external_unpack.comp.slang`）：
  `diffuseDemod = (O − S) / max(albedo·(1−metallic), eps)`、`specularDemod = S / max(F0, 0.01)`；
  重建 = `diffuseDemod · albedo·(1−metallic) + specularDemod · max(F0, 0.01)`。
  `restir_resolve` 的 `splitSpecular=1` 已经写出的就是 `diffuseDemod` 与 `specularDemod`
  （`diffuseO = Λ·L`，已除过材质），**不要在 pack 里再除一次**。
- `restir_resolve` 的 `g_out2` 在 `splitSpecular=0` 时存的是**二阶矩**（à-trous 的 variance
  来源）。自研尾的 à-trous 吃它 ⟹ **P2 不能只把 `g_out2` 换成 specular**，否则方差没了。
  需要**第三张输出**（或独立的 moments 附件）：
  - `g_out` = diffuseDemod，`g_out2` = specularDemod，`g_out3` = 现有二阶矩；
  - 外部臂不用 `g_out3`，`splitSpecular=0` 时 `g_out3` 不写（或写 0）——逐位不变由门控保证。

#### 两阶段，先做能判据的那一半

- **P2a（共享方差，材料出滤波器）**：resolve 三出；自研尾的 pack 读两路 radiance +
  moments；temporal/à-trous **各跑两路**（共享 guides 与同一份 variance）；`rtgi_nrd_unpack`
  改成"重建出射"（用全分辨率 `gbuffer_albedo`/`gbuffer_metalrough`，逐纹素与 adapter 同口径，
  块左上 `half*2`），再交给现有 `rtgi_upsample`。
  - 这一阶段的收益 = 滤波器里不再有 albedo 纹理（"纹理污染细节"那一列），
    specular 仍共享 diffuse 的方差，可能不够干净——**先量**。
- **P2b（逐路方差，只有 P2a 证明共享方差是瓶颈才做）**：init/temporal 按
  diffuse/specular 各算一份方差；这会把候选集/历史也拆两份，代价大，别默认做。

#### 接线要点（别复制第二套实现）

- `RtgiNrdTemporal` / `RtgiAtrous` / `RtgiUpsample` 已经按名字参数化
  （`AtrousInputNames` / `kRtgiAtrousStages`）；加一条 **signal 维度**（diffuse/specular）
  或第二张 stage 表，**不要复制 shader**。
- 图侧新增的半分辨率附件：`rtgi_nrd_radiance_spec` / `accum_spec` / `hist_spec` /
  `len_spec` / `hist_len_spec` / `diffuse_spec`；unpack 之后只保留**一张**合并的
  `rtgi_nrd_diffuse` 给 upsample（与外部臂同形）。
- 门控：`splitSpecular=0`（legacy 自研臂）与 `nrd_external`（外部臂）都必须**逐位不变**；
  新增的门只开在"自研尾 + split"这一档。
- `just reflect`（push 多一格/三出）与固定附件条数的测试同步；`test_render_graph` 要加
  反向半边（门关档没有 `_spec` 附件、`g_out3` 不写）。

#### 验收

- 同一信号（W 湿面 + SP 方斑 + A/B 门框）× 四臂（N0 / NEW / NRD / 真空参照）：
  逐区域表 + 规则度 + 目检；重点看**湿面细节**（DCR/块 std 不再被纹理主导）、
  **材质边缘**（不能出现双乘 albedo 的暗边）、**火点/方差**（共享方差是否变差）。
- `splitSpecular=0` 与 `nrd_external` 两档改前/改后逐位（或 SSIM 1.0）；
  `rtgi_diffuse_full` 的 mean 与 N0 同量级（重建口径正确的第一道检查）。

### P3 confidence / mvZ（替掉假 1.0 / 假 0）

- confidence = 可见性/历史置信度（trace 已有可见性信息）；mvZ = 运动矢量的 Z；
- 先用它们做**拒绝/加速**（低置信度 = 更快遗忘），不要一上来改全局 K/M；
- 验收：运动火点、鬼影、lag 三列；与 NRD 对照。

## 5. 旧刀按症状请回来（不按刀名）

| 症状（区域） | 旧刀 | 需要的合同档 | 这次怎么用 |
|---|---|---|---|
| 湿面运动方斑 | 核形状（圆盘） | P1.5+ | 先归因到 **2×2 块那一族**（时域 nearest / upsample），核形状只治静态、已证 ≤2% |
| 湿面火点 | 单边限幅 / 火点定位 | P1.5 + P3 | 用 hitDist/confidence 找**源像素**，不是只钳邻居 |
| 门洞/远景 lag | M4 加权重投影 | P2 | 按**粗糙度**门控（不是距离）；split 后按 diffuse/specular 分开 |
| 纹理污染细节 | Catmull-Rom 重采样 | P2 | 在 **demod 信号**上重放（振铃尺度不同），组合信号上已否决两次 |
| 湿面法线碎 | M4 / 方差传播 | P2 | 引导项不可信时降权，而不是把核摊平 |
| 方差估计 | varm | P2 + P3 | 方差来自 demod 信号 + confidence，不再用组合信号 |
| K/M 全局拧 | K/M | P3 | confidence 驱动复用，代替全局翻倍（K8 已证 +46% 帧时换 −20% 涨落） |
| 半径按距离 | radius-by-viewZ | P1.5 | 换成**真 hitDist**（viewZ 已证不是正确自变量） |

每把刀必须标注：**合同档 + 改前/改后逐区域表 + 规则度 + 目检**。禁止用"不同合同档的读数"互比。

## 6. 判据边界

- **静态差异不敏感，运动是主判据**；静态只用来证明"没引入新噪声"。
- **不拿静态 bake 当 GT**：它是 SH9 截断的（−20~26% vs 直接真值）。
- **误差搬家原则**：把误差从"看得见的栏"（噪点/火点/方斑）搬到"看不见的栏"（滞后/发软）；
  但滞后不能超过"快速运动开始拖影"的那条线（`lag÷自身地板` 与快档行间 Δ）。
- NRD 自己也有毛病（湿面快速推拉方斑），**不追着复刻它的 bug**；它的毛病只用来划"这不是我们该修的"。
- 所有读数必须能追溯到落盘文件；`/tmp` 不是长期存放点，读数目录用 `/home/robin/program/`。

## 7. 独立线索：湿面看起来"不湿"（不是降噪器，2026-11-18 记）

用户观感：湿面"根本不湿，纯一点高光反射"；并且"开了 SSR 也只能反射点颜色出来，根本没细节"。
这一条与降噪器无关，但它决定了降噪器要滤的**信号长什么样**（镜面水洼 + 碎法线），所以单独记。

### 7.1 已实测（离线，W 机位 frame256 的 G-buffer + 按 shader 逐式重算，不占 GPU）

| 量 | 读数 | 结论 |
|---|---|---|
| 湿面身份 `1−smoothstep(0.15,0.40,roughness)` | **1.000**（湿面资产 roughness=0.120、metallic=0） | 调制**全量生效**，不是没接上 |
| 资产自带 roughness 贴图 | 1024²，G 通道**恒 0.737**（无空间变化） | 结构全靠程序化调制 |
| 水洼掩码覆盖率（W 机位湿面盒内，`puddle>0.5`） | **68.3%**（mean puddle 0.705） | 这一带水洼**不稀**，不是"没水" |
| 调制后有效 roughness | 均值 **0.139**（水洼 0.05 / 湿石 0.35） | 水洼是镜面 |
| 水膜法线扰动（`amp·|∇fbm|`） | p50 **0.0039** / p95 **0.0248**（法线单位） | 波纹**不大**，没有毁掉反射 |
| 采样盒的世界尺寸 | 0.168 × 0.152 单位 ≈ **17 × 15 m**（真实米） | 水洼特征 ~10 m，尺度合理 |

⟹ **shader 是活的、水洼是密的、波纹是小的**。"不湿"的瓶颈在**反射源**，不在湿面调制本身。

### 7.2 反射源的三条事实

1. **IBL 用的是一张别的场景的全景图**：`scene.environment.hdr = env/san_giuseppe_bridge_4k.hdr`
   （圣朱塞佩桥），不是 bistro 街区。湿面在无 SSR 时只能反射这张图 ⟹ 天空/桥的颜色，没有本街区的
   建筑结构。水洼在法向入射下 F0≈4%，所以只表现为一层偏蓝的暗光泽——与用户观感一致。
2. **SSR 出厂关**（`ssr.enabled=false`，结构性旁路，交付逐位不变）；开它要重启，成本实测
   `ssr_trace 0.092 ms + ssr 0.031 ms`，不是性能问题。
3. 用户实测：**SSR 开着也只有颜色、没有细节**。这需要单独归因（见 7.3）。

### 7.3 下一步要量的（世界单位那批之后，单实例）

1. 开 SSR，取 `ssr_trace`（半分辨率 premultiplied）在湿面盒内的 **weight 分布**与命中距离：
   - weight≈0 ⟹ 射线没命中/超出屏幕/被 fade 掉（先查 `max_distance_radii=0.52` 与屏幕边缘）；
   - weight 正常 ⟹ 反射内容被半分辨率或粗糙度模糊吃掉（查 trace 的左上纹素口径与
     `blur_scale=8` 在 roughness 0.05–0.35 的实际半径）。
2. **反射内容**：IBL 是异场景全景，SSR 只补屏幕内几何。若要让湿面真的"像这条街"，需要
   **局部反射探针 / 地面平面反射**，或者至少一张 bistro 自己的全景。先把"SSR 能补多少"量出来，
   再决定值不值得上探针。
3. 材质侧只有一个可疑项（不是首要）：水洼覆盖率 68% 偏均匀，真实街道水洼集中在低洼处。
   若要做"排水/低洼"分布，需要高度场或低频遮罩；这是美术方向，排在反射源之后。

**边界**：这一节不改变去噪器判据；它只解释"为什么湿面看起来不湿"，并给后续批次留可执行的量具。

## 8. 执行记录

（执行时追加：每个工具洞的落地 commit、每臂读数、每把刀的合同档与结论。）
