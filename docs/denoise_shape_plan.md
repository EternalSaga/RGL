
> ⚠ **2026-12-09 历史命令标注**：legacy 动态 RTGI 退役后 `rtgi.restir` / `rtgi.sky_nee` / `rtgi.history_fix` 键已删除；`rtgi.realtime` 开即 ReSTIR。本文里 `--set rtgi.restir=...` 的历史命令不再有效；自研 denoise 尾的设计与读数仍有效。
> 🔴 **vendor NV NRD 路径（third_party/nrd 子模块 + `RGL_NRD` 开关 + nrd_backend* 模块 +
> `rtgi.nrd_external` 门 + adapter / external / external_unpack shader 与三条图 pass）已于
> 2026-11-20 用户拍板全删。** 本文凡是记「真 NRD / vendor / `rtgi.nrd_external`」的检查点、
> 契约对照表与读数都是**删除前的历史记录**（保留作归因参考，不可复跑、不构成现行指令）；
> 自研 `rtgi.denoise_shape` / `rtgi.denoise_split_tail` 尾不受影响，仍是唯一现行路径。
> 🔴 **2026-11-22（债-202 / 债-204）**：湿面运动方斑已由用户窗口目检确认消失（债-202 结案）；
> 自研湿面 spec 链（P4a–P4d / `wet_spec_*` / `wet_far_*` 六枚键）已随债-204 整条删除。
> 本文 §6.1.0.25–§6.1.0.28 等记「湿面后置滤波 / wet spec / 火点抑制」的段落是删除前的读数，
> 不构成现行指令。
>
> 🔴 **剩余语义怎么补、按什么顺序、什么时候止损** → `docs/denoiser_completion_plan.md`
> （2026-11-15 起）。本文件继续记实验读数；那份文档只记路线与决策门，不复制读数。

# denoise 形状去噪尾（先抄形状，后接库）

## 0. 决策与边界

- **方向**：先把现有 `rtgi_atrous` 改成 **denoise 形状**（数据面 + pass 结构），中间滤波器仍自研；
  **RELAX-like** 作为第一版形态（3×3、多轮、history/confidence；和现有 à-trous 最近）。
- **2026-11-11 用户拍板**：直接开始接真 NRD，**先以 descriptor set 模式 vendor**，确保
  标准 ReSTIR 链路无误；**许可证重写是后续独立阶段**（不阻塞本轮接线）。
- **vendor 形态**（独立 vendor 路径，不借用任何外部工程里随附的副本）：third_party/nrd
  git submodule 钉 `c862a54`（v4.18.0，§1 的契约表按这个版本复核）；CMake 开关 `RGL_NRD`
  （默认 **OFF**，出厂构建不拉网络依赖）；`=ON` 时用 NRD 内嵌 SPIR-V + ShaderMake/DXC/MathLib
  （由 NRD CMake 拉取）。
- **出厂默认**：新尾必须门控，门关 = 旧 à-trous 尾**逐位不变**；默认仍是旧尾。
- NRD 版本：third_party/nrd 的 `Include/NRD.h` = **4.18.0**（`c862a54`）。
- NRD 许可：**NVIDIA RTX SDKs proprietary license**（third_party/nrd/LICENSE.txt）。
  本轮只把 SDK 作为**本地 vendor 依赖**；后续按拍板重写成自己的 denoiser 后移除。

## 0.5 接续点（2026-11-11；新会话先读这一节）

> 这一节只回答「现在在哪、下一步按什么顺序、去哪读细节」。数值与逐格状态**不在这里抄**：
> 读数 → §6.1.0 / §6.1.0.0；假数据 → §4；风险 → §5；标准对账 → `docs/restir_standard_adoption.md`。

> 🔴 **主线一直没变 = 完整接上规格（`docs/restir_spec.md`）**（对账与下一步 → `docs/restir_standard_adoption.md` §0.5）。
> 本文件只是**去噪尾/NRD**这一层的实验台账；confidence / full-res remod 排在 ReSTIR 标准件之后。
> 上下文压缩后不要直接接 NRD 调参，先看那份接续点。

### 当前状态

- 实验门 `rtgi.denoise_shape`（bool，默认 **false**，蕴含 `rtgi.restir`）：门关 = 旧 à-trous 尾
  18 pass / 31 附件；门开（自研形状尾）= pack / temporal / atrous×3 / unpack / upsample
  + 三条 commit，实测 **44 附件**；真 NRD 尾（`rtgi.nrd_external`）= **41 附件**。
  ⚠ 附件/ pass 数以启动日志 `RenderGraph:` 行为准；下面第二/第三检查点里的
  `7/5`、`21/7`、`REBLUR_DIFFUSE` 是**历史形态**，当前是 `13/8`、`31/7`、
  `REBLUR_DIFFUSE_SPECULAR`（第四检查点）。
- **2026-11-11 真 NRD vendor 检查点**：third_party/nrd submodule + CMake `RGL_NRD`；
  `NrdBackend`（rgl/nrd_backend.cppm / `:impl`）从 NRD `InstanceDesc` 建
  set0（资源）/ set1（CB+samplers）descriptor set layout，并用 `VK_EXT_shader_object`
  的 **descriptor set 模式**（不带 heap 标志）创建 `REBLUR_DIFFUSE` 的 14 条 pipeline。
  设备测试 tests/test_nrd_backend.cppm（`TEST_SUITE("gpu")`）：14 pipeline / 2 samplers /
  spaces 0/1 / 三个 binding offset 全过；`just test-gpu` **71/71、31111 断言**
  （RGL_NRD=ON 的构建）。
  - **binding offset 是布局的一部分**：NRD 构建用 `--sRegShift 0 --bRegShift 2
    --uRegShift 3 --tRegShift 20`，所以 set0 的 SRV 从 20、UAV 从 3 起，set1 的 CB 在 2；
    `InstanceDesc` 里的 base register 全是 0，只抄 base 会得到一套与 SPIR-V 差位的布局，
    而 shader object 创建不报错（dispatch 才红）。当前实现显式加 `LibraryDesc
    .spirvBindingOffsets`，测试钉住 20/3/2 三个数。
  - **资源范围按描述符展开**：NRD 的 HLSL 是 `register(t0)/t1/…` 逐个声明，DXC 把它们变成
    binding 20/21/…；descriptor set layout 必须一个描述符一个 binding，写成「一个 binding +
    count=N」的数组形态同样是「建得出、dispatch 才红」。
  - **默认 OFF 已验证**：`-DRGL_NRD=OFF` 配置 / `just build` / `just gates` 全绿，
    `rgl` 与 `rgl_tests` 里 `NrdBackend` 符号数为 0；nrd_backend*.cppm 仍登记在归属清单里
    （否则归属闸门会把默认 OFF 变成 configure FATAL），只是不进编译面。
- **2026-11-11 第二检查点：资源池 + dispatch 全链路已通**（rgl/nrd_backend_*.cppm 三个
  分区：主接口 / `:resources` / `:dispatch`）：
  - 按 `InstanceDesc` 分配 permanent pool **7** 张、transient pool **5** 张（格式/下采样因子
    全部走 `denoise::Format → vk::Format` 的逐个枚举映射，缺一档编译期 `-Wswitch` 红）；
  - 每帧 `SetCommonSettings` / `SetDenoiserSettings` / `GetComputeDispatches`，为每个 dispatch
    分配 set0/set1、写资源/UBO/sampler 描述符、上传 `constantBufferData`、`bindShadersEXT` +
    `bindDescriptorSets` + `dispatch`，pass 之间发 compute→compute coarse barrier；
  - 池纹理一次性从 Undefined 转到 **General** 并长期保持（NRD 同一张历史图在不同 pass 里
    既当 SRV 又当 UAV；逐 pass 跟踪布局会成为第二份真相源）；
  - 双帧槽（描述符池 + constants UBO）；调用方必须保证同一槽上一次提交已完成；
  - 设备测试 tests/test_nrd_backend.cppm：14 pipeline / 2 samplers / 7 permanent / 5 transient，
    以及两帧完整 dispatch（首帧 **21** 条含 clear、第二帧 **7** 条），输出有限且非零；
    `just test-gpu` **72/72、31120 断言**（第二检查点当时）。
  🔴 **第二检查点当时尚未做**（第三/第四检查点已完成）：把 NRD 接到图里替换自研 tail、
    adapter pack（YCoCg / R10G10B10A2 / viewZ）、NRD 输入/输出图的布局与 resize 重建、画质
    读数。当时测试喂的是人工构造输入，不是 RGL 渲染链的产物；当时不能据此说“NRD 已替换”。

- **2026-11-11 第三检查点：真 NRD 已进图（门 `rtgi.nrd_external`，默认 false）**：
  - 图形态：rtgi_denoise_pack → rtgi_nrd_adapter → rtgi_nrd_external → rtgi_nrd_external_unpack
    → rtgi_upsample。adapter 把自研 pack 的线性 L / guides0 / guides1 转成 NRD ABI
    （RGBA16F viewZ / R10G10B10A2 normal+roughness / YCoCg radiance；第四检查点起改为
    两路 demodulated 信号）；external 在一条图
    pass 内发 NRD 的多条 dispatch；external_unpack 把 YCoCg 解回线性 L 写
    `rtgi_denoise_diffuse`。自研尾的 temporal / à-trous×3 / 自研 unpack / 三条 commit **整段不在**，
    对应附件也不申报（第三检查点当时 39 张；split/demod 后 41 张，自研尾 44 张）。
  - 用户图布局：external 的输入用 `storageImageRead`（eGeneral）、输出用
    `storageImageWrite`；NRD 的 descriptor-set 后端因此与图的布局一致。external 之后
    重新绑定主路径的 resource/sampler heap（经典 `bindDescriptorSets` 与
    `vkCmdPushDataEXT` 两种描述符模式互斥，实测 VUID-vkCmdDispatch-None-11308）。
  - 单帧读数（1280×720，start_frame=30，同一组 ReSTIR 设置）：自研尾 p50 **61.3** /
    p95 **228.1**；真 NRD 尾 p50 **62.0** / p95 **228.1**。`just shot` PASS、
    errors=0、warnings=1（既有的天空亮格/美术灯方向不一致）。这是**接线读数**，不是画质结论。
  - 已修的接线 bug：external_unpack 最初误用了自研尾的 `ensureRtgiDiffuseSlot`
    （= `rtgi_diffuse`），NRD 输出被写进一张图里不存在的附件，`rtgi_denoise_diffuse` 全零、
    画面建筑全黑。现改为 `ensureRtgiAtrousSlot(..., kRtgiDenoiseDiffuseName)`；读图/读数
    验证才通过。
  - 图声明测试：`tests/test_render_graph.cppm` 新增 `rtgi.nrd_external` 门控用例
    （五条 pass 的顺序、自研尾 pass/附件全部缺席、第三检查点当时 39 张附件、external 的
    GENERAL 输入、`expectCompileOk`）；`just test` **1223/1223、517520 断言**（当时；split/demod
    后 1225/1225、517587）。
  - **64 帧 burst 读数（第一版，MV/矩阵修复前）**（1566×1080，start_frame=128，同一组
    ReSTIR 设置；burst_measure.py（构建产物，路径见复现命令），用户机位）：
    | 指标 | 自研尾 | 真 NRD 尾 |
    |---|---|---|
    | 逐像素时序 std p50 | 0.1083 | **0.0126** |
    | 逐像素时序 std p99 | 1.5506 | **0.4551** |
    | 32×32 块均值 std max | 1.0175 | **0.5496** |
    | 相邻帧 mean\|Δluma\| | 0.0610 | **0.0201** |
    | 全帧均值 | 125.749 | 124.66（−1.09 LSB） |
    - `p99 ≤ 0.5` 这条**过**（0.4551）；低频 `max ≤ 0.5` 仍红（0.5496，自研 1.0175）。
    - 全帧均值低 1.09 LSB：**未归因**（候选 = NRD 的 firefly suppressor / 入射 L 未
      demodulate / hitDist 占位）；这是读数，不是调参目标。
  - **2026-11-11 MV/矩阵修复后的 64 帧重测**（同构建、同机位、同 `start_frame=128`）：
    | 指标 | 自研尾 | 真 NRD 尾 |
    |---|---|---|
    | 逐像素时序 std p50 | 0.1084 | **0.0000** |
    | 逐像素时序 std p99 | 1.5509 | **0.4489–0.4491**（两次连跑） |
    | 32×32 块均值 std max | 1.0119 | **0.7732–0.7803**（两次连跑） |
    | 相邻帧 mean\|Δluma\| | 0.0610 | **0.0203** |
    | 全帧均值 | 125.750 | 124.96（−0.79 LSB） |
    - **修复了什么**：NRD 的 `viewToClipMatrix` 之前误传 `proj·view`（world→clip），而 NRD
      契约是**投影矩阵**（view→clip，NRD 官方集成示例）；`worldToViewMatrixPrev`
      之前只传 `prevView`，现在传 `prevView · payloadMotion`（当前世界→上一帧 view，复合场景
      自旋与渲染原点差）。两条都是 NRD 自己的 `gFrustumPrev` / `mv.z` 重建输入。
    - 读数变化：p99 从 0.4551 降到 **0.449**（仍过 0.5 线）；p50 从 0.0126 降到 **0.0000**
      （超过一半像素 64 帧内逐位不变 = 更收敛）；**低频 max 从 0.5496 变差到 0.77–0.78**
      （仍红）；全帧均值从 −1.09 LSB 拉回 **−0.79 LSB**。低频 max 变差**如实记录**：它可能是
      矩阵正确后 NRD 更信任历史、某些低频区域出现更长的漂移；没有调参去把它压回 0.5。
    - 判据线：`p99 ≤ 0.5` ✅；低频 `max ≤ 0.5` 🔴。这两条只是**读数门槛**，不是“NRD 已正确”的
      证明；接线正确性的判据是 §2.5 的图边/顺序/门控单测与上面的矩阵契约。
  - **2026-11-11 split/demod 第一版（当前工作树）**：`restir_resolve` 在 `rtgi.nrd_external`
    下把两路写成 **demodulated** 信号（`rtgi_fixed` = diffuseDemod，`rtgi_fixed2` =
    specularDemod + `.a` normalized hitDist）；adapter 只转 YCoCg，**不再做除 albedo**；
    NRD 用 `REBLUR_DIFFUSE_SPECULAR`，`hitDistanceReconstructionMode = AREA_3X3`；
    rtgi_nrd_external_unpack 用逐像素 albedo / F0 乘回再合并。hitDist 走
    `REBLUR_FrontEnd_GetNormHitDist`（`rtgi_denoise_shape.slang::denoiseNormHitDist`，默认 A=3/B=0.1/C=20），
    不再是 0.5 占位。
    | 指标 | 自研尾 | 真 NRD 尾（split/demod） |
    |---|---|---|
    | 逐像素时序 std p50 | 0.1084 | **0.0000** |
    | 逐像素时序 std p99 | 1.5509 | **0.4737** |
    | 32×32 块均值 std max | 1.0119 | **0.5507** |
    | 逐像素时序 std p99.9 | 4.8437 | **3.1494** |
    | 相邻帧 mean\|Δluma\| | 0.0610 | **0.0130** |
    | 全帧均值 | 125.750 | 124.29（−1.46 LSB） |
    - 低频 max 从矩阵修复版的 0.77 降到 **0.55**（好）；p99.9 从 1.38 升到 **3.15**（坏），
      表现为窗框/材质边缘的暗色小斑。根因 = 半分辨率 NRD 输出在 unpack 里用**全分辨率**
      albedo/F0 乘回时的 texel 错配（GI 的边缘纹素乘到隔壁材质的 albedo 上），不是
      `ReblurSettings` 的强度能修的；下一步是 **full-res remod / full-res NRD**，不是调参。
    - 自研尾在 split 模式下**逐位不变**：同一 start_frame=30 的 `gray_self.png` 与
      `split_self.png` 逐像素相同（max diff 0），因为 `push.splitSpecular=0` 时
      `g_out/g_out2` 的算式保持改前形态。
  - 🔴 **仍是的偏离（摘要，不是全部）**：confidence 仍未接（`isHistoryConfidenceAvailable=false`）；
    半分辨率 remod 的边缘暗斑见上；
    radiance `.w` 仍是 pack 的 hitDist 0.5 占位；没有真 confidence。速度场本身的三处接线
    （同帧性 / 图边、`historyValid` 门掉自旋、跳切 reset）已于 2026-11-11 修掉（见 §2.5），
    剩下的 MV 偏离只有**逐物体运动**（债-35）。**完整逐项对账见 §2.6**：还有
    denoiser 类型（`REBLUR_DIFFUSE` vs `REBLUR_DIFFUSE_SPECULAR`）、diffuse/specular 合并、
    `AREA_3X3` 未开、半分辨率尾、逐物体 MV、`denoisingRange` 固定 1e4、quad intrinsics
    关闭等。不能把 62.0 当成“NRD 已正确接入”的最终结论。
- 已落地：pack 产出 radiance + guides0（真 viewZ/roughness）+ guides1（真世界法向）+ motion；
  第四刀起 motion `.xy` 是 `velocity.frag` 的真 MV（`deriveVelocityField` 的第二来源 =
  `rtgi.denoise_shape`，`aa=off` / `taa` 下也有速度场；只含相机运动 + 场景自旋 + 渲染原点差，
  无逐物体运动），`.z` 仍是假 0（NRD 在 `motionVectorScale.z = 0` 时自算 `mv.z`，不读它）。`rtgi_denoise_temporal` 的 EMA 是 `alpha = max(alphaBase, 1/n)`（第六刀起带逐像素
  history length 爬坡，`n ≤ 10`；`alphaBase` 今天恒 0.1 ⟹ 稳态 alpha 与爬坡前是**同一个 float**；
   2026-11-14 在这条 pass 上试过**方差界**与**时域 confidence** 两刀，两刀都被读数否决、
   代码已全部回退 ⟹ 今天仍是"历史直接混进来"（负结果与读数 → §6.1.0.5）），
  m1/m2 共用同一条 disocclusion/alpha/n，帧末三条 commit；à-trous 的 m1/m2/round0 prev 都读
  temporal 输出（m2 = rgba32f，len = rgba16f）。
- 已修：round0 `g_m1` 换成 `denoise_accum` 时 `g_prev` 必须同步，否则中心 tap 的亮度项误杀、
  画面变暗（p50 58.5→33.4）；修后 58.6。回归时先看这一条。
- 最新 burst（用户机位 64 帧）：全图 p99 2.106→0.431、白墙 p99 0.789→0.418、全图 W8 0.726→0.167、
  白墙 W8 0.481→0.146；均值 −0.404 LSB 已归因（§6.1.0.3）：**不是历史拒绝/边缘、也不是 denoise 尾
  丢能量**，是 EMA 混合在显示域的分布效应。**这不是“可替换 EMA”的结论**。
- 验证（第五刀读数）：`just test` 1208/1208、**516697** 断言；`just test-gpu` 65/65；
  `just gates` 五绿（门关锚）。门开 `just shot` errors=0，`warnings=1` 是既有的天空亮格/美术灯方向不一致。
  第六刀（主 agent 复测）：`just test` 1208/1208 / **516752**、`just test-gpu` 65/65、
  `just gates` 五绿；门开 `just shot` PASS（errors=0）、门关 PASS 且无 velocity/denoise。
- 第四刀真 MV 的移动机位读数见 §6.1.0.1。⚠ `rtgi-motion` **没有 GT、没有画质阈值**：
  它证明通道生效、行为变了，**不**证明“拖影更小”。下一刀要专门的 ghosting 判据。

### 2026-11-11 第四检查点（当前形态，细节在上面「split/demod 第一版」）

- NRD 后端已从 `REBLUR_DIFFUSE` 换成 **`REBLUR_DIFFUSE_SPECULAR`**：permanent **13** /
  transient **8**（不是第二检查点的 7/5）；设备测试两帧 dispatch **31 / 7**（不是 21/7）。
- `restir_resolve` 在 `rtgi.nrd_external` 下写两路 demodulated 信号：
  `rtgi_fixed = diffuseDemod`、`rtgi_fixed2 = specularDemod + .a normHitDist`；
  `splitSpecular=0`（自研尾）时两条输出的算式保持改前形态，**自研尾逐像素不变**。
- `DenoiseFrameParams` 加 specular 输入/输出；`hitDistanceReconstructionMode = AREA_3X3`；
  hitDist = `REBLUR_FrontEnd_GetNormHitDist`（`rtgi_denoise_shape.slang::denoiseNormHitDist`）。
- external_unpack 用逐像素 albedo/F0 乘回；已知半分辨率 remod 边缘暗斑，下一步
  **full-res remod / full-res NRD**，不是 `ReblurSettings` 调参。
- 验证（`b91c5b5`）：`just test` 1225/1225、517587 断言；`just test-gpu` 72/72、31124；
  `just gates` 五绿。静态 64 帧读数与自研对照见上面「split/demod 第一版」表。
- 移动读数（2026-11-11 落地）：`just imgqa rtgi-dolly`（doorframe + RPC 推拉，全屏逐帧
  `meanLuma` / 相邻 `|Δluma|`；A/A 两臂 + 七道仪器守卫，只出数、无画质线）。`--denoise` 需
  `RGL_NRD=ON`；同一默认计划（step 0.002 / 8 跳往返 / stride 32 / dwell 8 / ref-warm 48）：
  全屏相邻 `|Δluma|` mean **14.12** / p99 **15.57** LSB、Δ(a) absMean **0.5685**、
  lag/signal p50 **0.0645**、Δ(b) absMean **0.4952** / max **0.8975**（自研尾同批
  19.35 / 20.99、0.7347、0.0811、0.3387 / 0.8602）。🔴 只出数；G6 历史在场性在本场景
  **判不了**（探针 spN 不随历史被切而抬），不能拿它当「历史活着」的证明。口径与限制 →
  `tools/imgqa/rtgi_dolly.cpp` 头注 + `imgqa -h rtgi-dolly`。

### 2026-11-12 尝试：confidence v1 与 full-res remod（均未落地）

- **confidence v1（空间梯度）**：adapter 里用当前 demod 的 4 邻域亮度梯度 + 标准实现的默认
  `exp2(-12)` / sensitivity 8 写两张 R8_UNORM，`isHistoryConfidenceAvailable=true`。
  静态 64 帧读数：p99 **0.4737→2.4863**、W8 **0.5507→2.5513**、p99.9 **3.1494→7.4191**、
  相邻帧 **0.0130→0.2223**、mean 124.29→125.59；dolly 的 Δ(a)/lag/Δ(b) 反而大幅下降。
  根因：标准实现的 confidence 吃的是**跨帧**梯度——按灯索引跨帧比较算梯度 → 梯度滤波 →
  confidence pass（含 `confidenceHistoryLength=0.75` 时域滤波），
  不是当前帧逐像素空间梯度；逐像素噪声让 `c^8` 落到接近 0，NRD 每帧重置历史。
  **裁决：不落地**。下一步要接就先 port 梯度管线（或至少用上一帧数据做 temporal gradient），
  不要在空间梯度上继续调 sensitivity/darknessBias。
  读数落盘：`/tmp/opencode/restir_spike/readings/denoise_confidence_static.json`；
  dolly `build/rgl/build/rgl/rtgi_dolly/result.txt`。
- **full-res remod v1/v2（v2 加材质权重）**：external_unpack 改全分辨率 dispatch，2×2 tent +
  深度/法向（v2 再加材质）gather demod，再按当前全像素材质 remod；upsample 走全分辨率拷贝。
  静态读数：p99 **0.4737→0.5770→0.5761**、W8 **0.5507→0.6163→0.6146**、p99.9
  **3.1494→4.7780→4.8088**、相邻帧 0.0130→0.0220、mean 124.29→124.14；dolly 基本同档。
  **直接图像对账（同一帧 063）**：暗像素（<40）里变亮 >5 的 1296 个、变暗 >5 的 791 个；
  `luma<30` 的像素 44355→44532；强边缘上的暗像素 2615→2635 —— **没有证据显示边缘暗斑被消掉**。
  **裁决：不落地**。全局 p99.9 不是边缘局部判据；下一刀要么先做一个 edge-local 判据，
  要么直接 full-res NRD（需要改信号链），不要在半分辨率 NRD 出口上继续加权重。
  读数落盘：`/tmp/opencode/restir_spike/readings/denoise_fullres_remod{,_mat}.json`。
- **保留的改动**：`restir_resolve` 的 DEP 补登 `rtgi_denoise_shape`（`e0a5e65`），只修构建依赖
  （改 `rtgi_denoise_shape.slang` 时 resolve SPV 不重编，gate-on smoke 会误报陈旧 SPV）。

### 2026-11-14 自研补齐 A：variance clip + 时域 confidence（**两刀都试过、两刀都已回退**）

只改自研尾、没接厂商库。**现场**：`rgl/` 与 `tests/` 已全部还原到 `349006cf`，树里**不留**
任何这一刀的代码、常量、纯函数或判据（本仓不许"未使用但已测"的死代码）。留这一节是因为
**两刀的负读数本身是资产** —— 下一条动这条 pass 的刀必须先读它，别把同两条路再走一遍。

**试过什么**（式子留在这里，重做时不必重新推）：

- **A1 = 邻域 clamp 的第一版（逐像素方差界）**：混历史之前把 `g_history` 那一格钳进
  `[cur − k·σ, cur + k·σ]`（逐通道），`σ = sqrt(max(m2 − m1², 0))` 吃**本帧**两条矩，`k = 3.0`。
  接线点在 `rtgi_denoise_temporal` 的 `if (mvOk && depthOk && normalOk)` 块内、两个 `lerp` **之前**；
  二阶矩那条**不**跟着钳（否则 `var = m2 − m1²` 的口径被自己钳小，p99 的读数掺两件事）。
- **A2 = 时域 confidence**：`conf = saturate(1 − 2·最坏通道 |hClamped − cur|/(σ + 1e-3))`，
  `alphaBase = lerp(0.25, 0.1, conf)`（Slang 只认 `lerp`，`mix` 编译不过），并删掉乘 pack 那枚
  假 1.0 的 `guides0.z`；二阶矩仍共用同一个 alpha。

**读数**（三档、同一批构建；全表 → §6.1.0.5）：

| 轴 | A1 相对改前 | A2 相对 A1 |
|---|---|---|
| 静态 p99 / p99.9 / 低频 W8max / 相邻帧 | **全变差** +13% / +42% / ×2.8 / +15% | 继续变差（p50 再 ×2.3、相邻帧再 +63%） |
| 运动 P1 边缘带残差 / S1 整帧噪声 | **变差** +17% / +11% | 继续变差 |
| 运动 S2 边宽（防"糊掉的改善"那列） | 3.995 → 3.887 px（更锐 ⟹ 前面的差不是换来"更糊"） | 3.887 → 3.519 px |
| **拖影（这两刀的目标）** | 阶跃 AUC 1.531 → 1.526（**−0.3%，在对照臂 N0 自己 1.529–1.531 的跨批散布里 = 读不出**） | 1.526 → 1.507（−1%，同一量级） |

**两条死因**（这条是这一节的存在理由；两条都指向"σ 这个量现在不可用"，不是"clamp 这个概念不行"）：

- **A1 死于 σ 的口径**：σ 由 **fp16 的 `cur`**（`rtgi_fixed` = rgba16_sfloat）与 **fp32 的 `m2`**
  （`rtgi_fixed2` = rgba32_sfloat）相减得到 `m2 − cur²`。收敛像素上 `var·weightSum²` 本来就小，
  而 fp16 舍入给 `cur²` 带来的误差是 `~2·O²·2⁻¹¹` 量级、**符号随那一格的舍入方向摆** ⟹
  差的符号是随机的，`max(0,·)` 把一部分真方差直接抹成 0 ⟹ **方差盒塌成一点** ⟹ 那格每帧被改成本帧
  = 时域累积作废。症状形状与此完全吻合：p50 只 +7%，而尾部与低频炸掉（p99.9 +42%、W8max ×2.8）
  = "大面积像素不再累积"，不是"少数离群格被裁"。⚠ 同一个差 `à-trous` 也在吃（它的 σ_l），
  但那里只决定边缘停止权重、不决定"历不混"，所以那边没暴露。
- **A2 死于分子的尺度**：`|hClamped − cur|` 里历史是 ~10 帧的加权均值、本帧是 1 帧，
  两者之差的**期望尺度天然 ≈ 1 个本帧 σ**，与"历史对不对"这件事基本无关；`kConfK = 2.0`
  在 ratio ≥ 0.5 就把 conf 打到 0 ⟹ 静态下**大部分像素 conf 恒 0**，A2 于是约等于
  "把稳态 alpha 从 0.1 抬到 0.25"（读数证实：p50 0.126 → 0.293、相邻帧 0.072 → 0.116）。
  这与 2026-11-12 那版**空间**梯度 confidence 是同一个病的两面：分子里混着单帧噪声，
  空间版混空域噪声、时域版混时域噪声，两者都把"噪"读成"历史不可信"。

**判据的去向**：探针 op22（8 档，直测真模块）与 `test_restir_gi.cppm` 的源树锚点（37 断言）
随代码一起删了 —— 纯函数不在场，判据留着就是给不存在的契约站岗。**它们当时真红过**，
变异实测记录留在 §6.1.0.5（`kClipSigma=0` 红 1 / `lerp` 改回吃 `h.rgb` 红 2 / m2 跟着钳红 2 /
方差盒写成单侧红 1 / 半宽写成 `k·σ²` 只有探针红）。重做时那批用例可以照抄，不必再验一遍判据有效性。

**下一步（两选一，顺序由主 agent 定；不要先扫 `kClipSigma`）**
—— 🔴 **2026-11-14 当天更新：① 已经按原样重试过（= 下面 A′ 那节），也退了。** 下面这段保留是因为
它记着当时的消费面现查结果（那一格能不能搬 = 通，仍然有效），但**别再把它当成待办**。

1. ~~**先修 σ 的单一来源**（A1 重做的前提）~~ **已试过并退**（→ 下面「A′」节：fp16 抹零这条确实被
   消掉了，静态尾部仍 +35.8%，病根是 σ 的**定义**而不是它的精度）。原文：候选是 `restir_resolve` 把
   **逐像素方差**直接写进 `rtgi_fixed2.a`（自研尾那一格今天恒 0），temporal 读它而不是用 fp16 的 m1 反解。
   `.a` 的消费面已现查：自研尾分支里写者只有 `restir_resolve:454`（`g_out2[px] = float4(O*O + var*varScale, 0.0)`），
   读者是 `rtgi_denoise_temporal` 的 `g_moments`（整条 float4 lerp 进 accum2，今天 `.a` 两边都是 0）与
   `rtgi_atrous` 的 `g_m2`（**只取 `.rgb`**）—— 也就是说这条候选**技术上通**；
   ⚠ 代价是 `rtgi_fixed2` 这张附件在**三档尾**里有三种 `.a` 语义（自研尾 = 方差 / 真 NRD 尾 =
   normHitDist / 门关对照 = 0），而"尾相关语义"这件事此前只写在 `kRtgiFixed2Name` 的注释里、
   没有机器判据 —— 要动就得连那条注释与按名断言一起加，否则就是把第三种语义藏进一张看起来
   只有一种语义的图（`AGENTS §项目哲学` 第 1 条）。
2. **先做空间核**（§0.5 原第 4 条）：邻域包围盒 clamp + 颜色校正。它的判据**不依赖**上面那个
   fp16/fp32 之差（邻域统计本来就要在 shader 里现算），所以是更稳的一刀；而且它才是
   "遮挡边缘拖影"的正主 —— 本轮另一条物证是：**brickfence 那台阶跃量具对去噪尾几乎不敏感**
   （N1−N0 只差 0.3%）。
   🔴 **2026-11-14 当天更新：这条"先把拖影判据做灵敏"的待办已完成** —— 换成
   `just imgqa temporal-tail --motion step --denoise --camera doorframe` 之后，同一把尺对自研尾有
   **+6.2%** 的分辨率（N1 3.000 vs N0 2.824 帧；`--motion step` 确实消费 `--camera`），
   下一刀不必再为"量具读不出"背书。读数与命令 → 上面的 A′ 节。

### 2026-11-14 自研补齐 A′：把 σ 换成单一来源之后重试（**也退了**；死因换了半条）

按上面「下一步 ①」做：只修 σ 的**输入**（不再由 `m2 − fp16(m1)²` 反解），然后把 A1 那一刀重做一遍。
**不重做 A2**（时域 confidence 保持回退状态，本轮只把它钉成"不许半套回来"的反向锚点）。
现场已还原：`git diff 300cfcf9 --stat -- rgl tests` 为空，只剩本文件。

#### 改了什么（四处；代码与判据全部随本刀退掉）

1. `restir_resolve` 自研尾分支 `g_out2[px] = float4(O*O + var*varScale, **var*varScale**)`
   —— `.a` 从恒 0 换成**同一个标量方差**（`O` 的刻度，已乘 `weightSum²`），走 fp32 附件。
   真 NRD 分支的 `.a` 仍是 `normHitDist`（一个字没动）；`rtgi_atrous` 仍只读 `.rgb`（没动）。
   🔴 `rtgi_fixed2` 的 `.a` 从此是**按门变的三种语义**（自研尾 = 方差 / 真 NRD 尾 = normHitDist /
   门关对照臂 = 0），而这张附件只有一个名字 ⟹ 三种语义各钉一条按名断言，其中"à-trous 读 `m2C.a`
   必须 0 次"这条才是"给 `.a` 加语义不会静默漏进第二个消费者"的机器判据（上一节担心的正是这件事）。
2. `rtgi_denoise_shape.slang` 两条纯函数：`denoiseSigmaFromVariance(v) = sqrt(max(v, 0))`、
   `denoiseVarianceClip(hist, cur, σ, k) = clamp(hist, cur − kσ, cur + kσ)`。
   🔴 与回退掉的 A1 版**唯一的形变** = σ 的入参是**一个方差标量**，不是 `m2`/`m1` 两条矩。
3. `rtgi_denoise_temporal`：在 `if (mvOk && depthOk && normalOk)` 块内、两个 `lerp` **之前**
   `σ = denoiseSigmaFromVariance(m2Cur.a)` → `hClamped = denoiseVarianceClip(h.rgb, cur, σ, kClipSigma)` →
   `accum.rgb = lerp(cur, hClamped, 1 − α)`；`kClipSigma = 3.0`（本仓第一档，不是任何标准默认，
   可扫 2 / 2.5 / 3 / 4）。`alpha` / `n` / `kAlphaScale` / `kMaxHistoryLength` / 两条 disocclusion
   阈值 / m2 那条 lerp **一条没动**（m2 仍混**未钳**历史；`.a` 跟着同一条 lerp 不额外处理，
   方差界只读**本帧**那一格，`g_history2.a` 不读）。`rgl/CMakeLists.txt` 给本 pass 补登 DEP。
4. 判据两批：源树锚点「denoise 自研尾时域源树契约」57 断言（σ 的来源 + 三种 `.a` 语义按名各钉 +
   钳位先于 lerp + m2 不吃钳位后的历史 + `kClipSigma > 0` + A2 那四个名字 0 次）；GPU 探针 **op22**
   9 档 / 598 断言（σ 的 `max(0,·)` 与反查格、方差盒两条边、σ=0 逐位等于 `cur`、半宽 = `k·σ`、
   未知子模式恒 0）。

#### 读数（**before = 本轮现测重跑**：代码还原到 `300cfcf9` 重编一次再量）

现测的 before 与 §6.1.0.5 那行**七个数逐个相同**（p50 0.1174 / p90 0.4323 / p99 2.7998 /
p99.9 9.3006 / 最坏单像素 std 48.3630 / 块 std max 1.2793 / 相邻帧 mean 0.0621）⟹ 静态与运动这两台是**帧驱动**的，跨构建确定，差值可直接归因代码；
门洞那台的 N0 臂（`denoise_shape` 关）**跨批不逐位**：后续实测 2.824 → 2.816（散布约 ±0.4%），
连 TAA 那六条臂的掩膜占比也动过 ⟹ 这台只读**配对** Δ(N1−N0)，不读 N0/N1 的绝对值。
配置 = `restir=true + restir_spatial=false + denoise_shape=true + sky_nee=true`、`aa=off`；
落盘 `/tmp/opencode/nrd_b/logs/{head_recheck,aprime,k30,k30b}_static.log` +
`/tmp/opencode/restir_spike/readings/{head_recheck,aprime,k30,k30b}_static.json`。

##### 静态（用户机位 1566×1080，`start_frame=128`，`n=64`；量具 = 构建产物 `build/rgl/restir_gi/tools/burst_measure.py`）

| 臂 | p50 | p90 | p99 | p99.9 | 32×32 块 std **max** | 相邻帧 mean\|Δluma\| | 全帧均值 |
|---|---:|---:|---:|---:|---:|---:|---:|
| **before**（`300cfcf9` 现测重跑） | 0.1174 | 0.4323 | **2.7998** | **9.3006** | 1.2793 | 0.0621 | 125.2731 |
| **A′**（`kClipSigma=3`） | 0.1277 | 0.4373 | **3.1767** | **12.6278** | **1.7863** | 0.0726 | 125.2332 |
| 差 | +8.8% | +1.2% | **+13.5%** | **+35.8%** | **+39.6%** | +16.9% | −0.04 |
| 上一轮的 A1（同基线，供对照） | 0.1262 | 0.4362 | 3.1525 | 13.2247 | 3.5995 | 0.0716 | 125.235 |

🔴 **判据线（p99 / p99.9 不许比 before 差）两条都红 ⟹ 本刀回退。**
形状与 A1 同族（中位数几乎不动、尾部与低频炸），但**比 A1 轻一档**：低频块 std 是 ×1.40 而不是 ×2.81，
p99.9 是 +35.8% 而不是 +42%，连最坏单像素 std 都从 48.36 降到 45.10（A1 没降到）——
**σ 不再是"一半像素恒 0"了，可它仍然太小。**

##### 诊断档（不是调参：用来看死因的，跑完就把常数改回 3 并随本刀一起退）

把同一份代码的 `kClipSigma` 从 3 抬到 **30**（盒子宽 10 倍），连跑两次逐位相同
（`k30_static.log` / `k30b_static.log`）：

| 档 | p50 | p90 | p99 | p99.9 | 块 std max | 相邻帧 |
|---|---:|---:|---:|---:|---:|---:|
| before | 0.1174 | 0.4323 | 2.7998 | 9.3006 | 1.2793 | 0.0621 |
| **k=30** | **0.1174** | 0.4322 | 2.9572 | **11.7396** | **1.2425** | 0.0666 |
| k=3（A′） | 0.1277 | 0.4373 | 3.1767 | 12.6278 | 1.7863 | 0.0726 |

p50 / p90 / 块 std max **三格全部回到 before**，而 p99 / **p99.9 仍然 +5.6% / +26.2% 下不来**：
`k` 从 3 抬到 30 只把 p99.9 从 12.63 拉回 11.74 ⟹ **尾部那批像素吃的不是"盒子不够宽"**，
对它们 `σ ≈ 0`，`kσ` 再乘 10 也还是 0 ⟹ 那格每帧被钉成本帧。

🔴 **这就是本轮换掉的半条死因**：`.a` 里那个标量是**本帧 K 个候选的样本散布**（口径 →
`restir_resolve` 文件头「二阶矩」与 `restir_gi.slang`「候选集的样本方差」；`visibility` 刻意没乘进去），
它**不是**「交付值 `O` 的跨帧散布」。交付值跳得最狠的那批像素，跳变来自 *reservoir 选中了哪条样本*
与 *时域复用带进来的旧样本*，与"这帧 K 条候选彼此像不像"不同源 ⟹ 于是**恰恰在最需要历史的像素上 σ≈0**。
A1 的 fp16 抹零是**同一个病的第二种抹法**，不是病根；病根是 **σ 的定义**。
（对照：`rtgi_atrous` 的 σ_l 吃同一个量却没出事，因为它只决定"敢不敢混邻居"，混错邻居不会让那格停止累积。）

#### 运动（`imgqa rtgi-motion --dolly 0.001 --burst 16 --warm 0 --attachment rtgi_diffuse_full --config <denoise 副本>`）

帧号纯函数那台（可逐位复现）。本轮在 A′ 构建上这批：六条守卫全绿、G5 A/A 两臂 changed 恰 0；
before 那列取自 §6.1.0.5 的同表同量具（同日同机、代码 = `349006cf` = 本轮 before），
跨构建确定性由上面那台静态的七数逐个复现撑着——**本轮没有重跑运动那台的 before**。

| 列 | before | A′ | 方向 |
|---|---:|---:|---|
| **P1** 边缘带 temporalResidual 本底 p50 | 4.6540 | **5.4800** | 变差 +17.7% |
| **P2** 边缘带 max/median | 1.025 | 1.049 | 略变差 |
| 整帧 tr 本底 p50 ｜ max/median | 0.6585 ｜ 1.040 | 0.7761 ｜ 1.108 | 变差 |
| **S1** 整帧 spatialNoise（16 帧均值） | 1.0763 | **1.2009** | 变差 +11.6% |
| 边缘带 spatialNoise（16 帧均值） | 11.6115 | 12.9737 | 变差 |
| **S2** 边宽 10–90% 中位｜可测条数 | 3.995 px｜53/560 | 3.740 px｜47/560 | **更锐** |
| meanLuma（16 帧均值） | 48.6291 | 47.3808 | 暗 1.25 |

两列并排读（口径 = `docs/restir_cleanroom_plan.md` §10.10）：P1/S1 同向变差、S2 同向**变锐**
⟹ 变差不是"糊出来的改善被反向抵消"，而是**时域累积真的少了**（方差盒把历史拽向本帧）——
与 A1 那次逐字相同，与静态的形状自洽。落盘 `logs/{aprime_motion.log}`（before 列 = §6.1.0.5 同表同量具，
本轮另跑 `logs/head_recheck_static.log` 证过这两台的跨构建确定性）。

#### 门洞机位三台（用户报障机位：门框缝 / 门板斜边 / 窗棂的 1px 高亮细线）

**① 门洞推拉** `just imgqa rtgi-dolly --camera doorframe --attachment rtgi_diffuse_full --config <denoise 副本>`
（RPC 逐档写机位 + 静态参考腿 + 往返腿；默认计划 step 0.002 / stride 32 / dwell 8 / frames 8 /
warm 256 / ref-warm 48；退出码只吃七道仪器守卫，两批都 rc=0；**只出数、无画质线**，
口径与限制 → `docs/restir_standard_adoption.md` 第 11 条）

| 列 | before | A′ |
|---|---:|---:|
| 全屏 相邻\|Δluma\| mean｜p99 | 15.2916｜15.6773 | 15.3387｜15.7274 |
| 边缘带 相邻\|Δluma\| mean｜p99 | 40.2644｜41.0946 | 40.2799｜41.1114 |
| Δ(a) 动态−同档参考 mean｜absMean | −0.0117｜0.0197 | −0.0303｜**0.0306** |
| lag/signal 滞后比 mean｜p50 | 0.0288｜0.0286 | 0.0309｜0.0308 |
| Δ(b) 进场−出场 mean｜absMean（\|max\|） | −0.0181｜0.0316（0.0400） | −0.0199｜0.0364（0.0445） |
| meanLuma 全程｜削顶 ≥254 占比 | 153.2946｜0.0031 | 153.3804｜0.0032 |

绝对值都在零点几 LSB（这台是只出数的旁证台），方向一致地略变差：滞后与往返差都涨
（Δ(a) absMean +55%、Δ(b) absMean +15%）——与"累积变少"不矛盾（历史被拽向本帧 ⟹ 该跟住的没跟住）。
落盘 `dolly_{head_before,aprime}/result.txt`。

**② 门洞鬼影** `just imgqa temporal-tail --motion step --denoise --camera doorframe --burst 32 --warm 64 --tau 0.05 --margin 8`
🔴 **`--motion step` 这条模式确实消费 `--camera`**（现查两批日志：门洞掩膜 20.92% vs brickfence 的
12.41%，N0 的 AUC 2.824 vs 1.531 ⟹ 换机位=换激励），两枚 NRD 守卫全绿，不必写"该模式不吃机位筛选"。
**这台比 brickfence 灵敏得多**：N1（自研尾）比 N0（`denoise_shape` 关）**更鬼** +6.2%，而 brickfence 两臂只差 0.1%。

| 臂 | before | A′ |
|---|---:|---:|
| N0 AUC（restir 开 / denoise 关） | 2.824 帧 | 2.824 帧（**逐位同** ⟹ 激励与仪器都没漂） |
| **N1 AUC**（restir 开 / denoise_shape 开） | **3.000 帧** | **2.995 帧** |
| Δ(N1−N0) | +0.176 | **+0.171** |
| N1 可见 AUC | 18.953 | 18.867 |
| N1 ghost(n) 0→24 | 0.140/0.128/0.119/0.106/0.094/0.089/0.087/0.086 | 同（末格 0.086） |
| N1 收敛地板 | 0.000787 | 0.000809 |
| （对照）brickfence 档 N1 AUC | 1.531 | 1.528；Δ(N1−N0) +0.000 → −0.003 |

**直说**：方差界在**它要修的那件事**（拖影）上，连这台灵敏十倍的门洞量具也只读出 **−0.17%**
（N1 AUC 3.000 → 2.995 = Δ(N1−N0) 从 +0.176 收到 +0.171），而静态 p99.9 付了 +35.8%、
运动 P1/S1 付了 +17.7%/+11.6%。**收益读不出、代价是实的。**

**③ 门洞闪烁（旁证，不是判据）** `just imgqa temporal-flicker --target doorframe`：
闪烁比 flicker(on)/flicker(off) = **0.5235**，闭式刻度 G=1.0000（理想 AA）/ 4.4254（完全无 AA），
TAA 开组 ρ实测 0.36795、ζ=0.4117 —— **两批日志逐字节相同**。这条跑的是**交付配置**（本尾不在图里），
所以它给的正是"本轮没漏进交付档"的旁证；按任务书口径，它**不参与**去噪尾的优劣判决。

#### 判据与变异实测（两批判据都真红过；随代码一起删）

源树锚点 57 断言（σ 的来源 + 三种 `.a` 语义按名各钉 + 钳位先于 lerp + m2 不吃钳位后的历史 +
`kClipSigma > 0` + A2 那四个名字 0 次）；GPU 探针 **op22** 9 档 / 598 断言（σ 的 `max(0,·)`、
方差盒两条边、σ=0 逐位等于 `cur`、半宽 = `k·σ`、未知子模式恒 0）。改动在场时
`just test` 1250/1250 · 520249 断言，`just test-gpu` 77/77 · 35386，`just test-all` 1327/1327 · 555635。
锚点那批只读源文件文本 ⟹ 变异**不需要重新编译**（上一轮同口径）；探针那批要把那张测试 SPV 重编，
而变异改了 `.slang` 的 SHA1 ⟹ 连 `just reflect` 一起走，还原后再逐字节校验 manifest 相同。

| 变异 | 源树锚点红几条 | op22 探针红几条 |
|---|---|---|
| σ 改回「两条矩相减」的反解（= A1 的死法，本轮唯一改掉的输入） | **7** | — |
| σ 改读 `g_history2.a`（把"已经平滑过"当"很确定"） | **5** | — |
| `lerp` 改回吃未钳的 `h.rgb` | **2** | — |
| 二阶矩那条也吃钳位后的历史 | **2** | — |
| 钳位挪到 lerp **之后**（钳已混过的值 = 第二条递推） | **5** | — |
| σ 写成 `float3`（重新打开逐通道反解的口子） | **2** | — |
| 写者 `.a` 漏乘 `varScale` ／ 写回 0 | **2** ／ **2** | — |
| 真 NRD 分支的 `.a` 被顺手改成 0（本轮不该动它） | **1** | — |
| `kClipSigma = 0` | **1** | — |
| 半宽写成 `k·σ²` | **1**（本轮锚点钉了 `const float box = clipSigma * sigma;` 那一行，**不再像上一轮那样失明**） | **3**（期望 7 实到 10 / 期望 −5 实到 −10 / 期望位移 6 实到 9） |
| 方差盒写成单侧（只压上界） | **1** | **4** |
| σ 去掉开方前的 `max(0,·)` | **1** | **2**（GPU 上 `sqrt(−3)` 给 `-nan`，反查格给 3） |
| σ=0 时干脆不钳 | 不红（结构性失明，与上一轮同） | **4** |
| 已回退的 A2 半套请回来 | **4** | — |

⟹ 上一轮那条「文本锚钉接线次序、探针钉算出来的数，缺一个就有洞」**照抄成立**；本轮把
"半宽写成 `k·σ²` 只有探针看得见"这个洞也补上了（源树侧也红了）。日志：
脚本与日志在 `/tmp/opencode/nrd_b/logs/`（源树锚点 14 条 = `mut_*.log`，探针 4 条 = `mutprobe_*.log`），变异脚本 = `/tmp/opencode/nrd_b/mutate_source_anchors.py`。

#### 裁决：**退**（判据线红 = p99 与 p99.9 双双变差；要修的那件事在灵敏量具上也只动 0.17%）

本轮全部代码（`restir_resolve` 的 `.a` / `rtgi_denoise_shape` 两条纯函数 / `rtgi_denoise_temporal` 的方差界 /
CMake DEP 补登 / 两批判据 / 三处 C++ 侧注释与运行期日志行）**全部还原到 `300cfcf9`**，只留这一节。
按 §0.5「不留未使用但已测的死代码」那条：方差界一退，`.a` 的方差语义就**没有读者**了，
所以它跟着退（不是"先留着以后用"）。

**回退后现场实测**（`300cfcf9` + 本文档）：`just test-all` **1325/1325 用例 · 554980 断言**、
`just gates` 五道逐条退出码全 0（`/tmp/opencode/nrd_b/logs/reverted_{testall,gates}.log`）；
三枚锚 ×2 独立进程全部复现（`logs/anchors.txt`）= `a7f66306a94ffb6e`（出厂）/
`eb35e367f7de1fc7`（`rtgi.restir=true`）/ `54ce5bd9e64d16ef`（再加 `restir_spatial=true`）。
改动在场那批构建的同款读数：`just test-all` 1327/1327 · 555635、`just gates` 全绿、
三枚锚 ×2 同样逐位不变（`logs/aprime_{testall,gates}.log`、`logs/shot_*.log`）——
**门开路径之外本来就不吃 `.a`**（三枚锚的 `denoise_shape` 都是关的，而那三档里读 `rtgi_fixed2` 的
只有 à-trous 的 `.rgb`），锚不动是结构上的必然，不是侥幸。

**是否值得再动 alpha / 窗长？不值得。**（任务书要的那句结论，三条理由）

1. 方差界要成立，得先有一个**能描述交付值跨帧散布**的 σ。在那之前动 `alpha` / `kMaxHistoryLength`
   只是在同一个坏界上换混法。A2 与 A1/A′ 三次都摔在同一类东西上：**式子里混进了单帧自己的噪声**
   （空间版混空域噪声、时域版把"候选彼此像"当成"这格很确定"），于是"噪"被读成"历史不可信/历史该扔"。
2. 加长窗长（10→30）会把稳态 alpha 从 0.1 拉到 0.033 = **同时改了稳态**（第二个自由度），
   而本轮定住的代价恰恰是"尾部那批像素每帧不累积"——窗长只会放大它，不会把归因分开。
   （`kMaxHistoryLength=10` 存在的理由就是"只动爬坡不动稳态"，见 `rtgi_denoise_temporal` 文件头。）
3. 真要修 σ，路是现成的：本轮已证明**这一格能干净地搬**（写者换语义、读者只换一处、à-trous 结构性
   无感、三枚锚不动）。要"合并后的散布"就得走 MIS（`restir_resolve` 文件头早就挂着这条：换成真时域
   方差要 MIS，属 ReSTIR 第 3 段）。⚠ 但**别再顺手把 clamp 加回来**：A1 / A′ / A′+k30 三档读数
   都表明这个界的代价先于收益。

**下一刀（顺序不变，但两条前提已经落地）**：§0.5「下一步 ②」= **空间核**（邻域包围盒 clamp + 颜色校正）。
它的界来自 shader 里现算的**邻域**统计，与"本帧 K 个候选的散布"不同源，正好绕开本轮定住的病根。
量具改吃**门洞那台**（`just imgqa temporal-tail --motion step --denoise --camera doorframe`）：
本轮实测它对自研尾有 **+6.2%** 的分辨率（N1 vs N0 = 3.000 vs 2.824），而 brickfence 只有 0.1%
⟹ 上一节写的"**先把拖影判据做灵敏**"这条待办**已完成**，下一刀不必再为"量具读不出"背书。

**本轮留下的可用资产**（代码已退，写法在这里）：`.a` 那格的三种按门语义 + 三档各钉一条按名断言的
写法（含"à-trous 读 `m2C.a` 必须 0 次"）；`σ=0 塌成一点` / `半宽 = k·σ` / `钳位先于 lerp` /
`m2 不吃钳位后的历史` 四条判据的红点位置；门洞量具的灵敏度标定；
以及"改 `.slang` 做变异时要连 `just reflect` 一起走，还原后逐字节校验 manifest"这条操作口径。

### 2026-11-14 自研补齐 B：空间邻域包围盒（**留用**）

A1 方差界、A2 时域 confidence、A′ σ 单一来源三次都退回之后，B 把"界"的来源换成**本帧 5×5
空间邻域**：邻居取自 `g_radiance`（与 `cur` 同一张图），坐标先 `clamp` 进 `[0, half-1]²`，
天空/无效邻居（`guides0.w <= 0.5`）**不并盒**；盒与历史都在 YCoCg 里逐通道 min/max 与钳位，
转回线性之后才进 `lerp`。算式在 `rtgi_denoise_shape.slang`（`denoiseYccBoxFrom/Merge/Clamp`），
采样形状在 temporal；`kAabbRadius = 2`、`kAabbGamma = 1.0`；`alpha` / `n` / 二阶矩的 `lerp`
一字未动。

**为什么与前三刀不同**：前三刀的界来自"本帧 K 条候选的散布"，那不是交付值的跨帧散布；
邻域散布与它**不同源**，所以在最需要历史的像素上不会塌成一点。

**裁决：留用。** 主判据（门洞阶跃鬼影）配对 Δ(N1−N0) 从 +0.195 / +0.176 降到 +0.154 / +0.146
（−21% / −17%）；静态 p99 −0.15%、p99.9 −0.69%、低频块 std max −15.6%。代价 = p50 +7.2%、
相邻帧 +5.6%，**记为代价**，不许为了它调 `kAabbGamma` / `kAabbRadius` / alpha / 窗长。

**仪器口径**：门洞那台的 N0 跨批不逐位（2.824 → 2.816，散布约 ±0.4%），只读**配对** Δ；
本刀效应是这家地板的 3–4 倍，不是"一眼可读"。静态 / 运动 / 推拉 / 闪烁四台逐位稳定。

**未覆盖**：探针只覆盖 dyadic 值（逐位判），不覆盖一般 fp32 舍入；"天空不排除"的产品侧红点
目前只有源树文本级；before 只有 1 个样本（after 2 个）。读数明细 → §6.1.0.6。

**下一步**（不在这把刀里）：① ~~上一帧法向历史~~ **试过并回退（2026-11-14，见下节 C1/C2）**；
② ~~相机跳切重置~~ **已于 2026-11-14 接上**：
`RtgiDenoiseTemporal` 的构造多收一个 `SceneDataService&`，`record` 里 push 的 `historyValid` 变成
`frameIndex > 0 && histSameImage && sceneData.denoiseCamera().historyValid` 三条合取（与真 NRD 那条
`resetHistory = firstFrame || !cam.historyValid` 吃**同一个位**，来源 `ecs_impl.cppm` 的
`taaHistoryUsable(enabled=true, …)`，**不随 aa 开关**）。**不新增 shader 绑定**：SPV 里仍无
`sceneHeader`，那一位只走已有的 push。判据 = `tests/test_restir_gi.cppm` 的「denoise 自研尾历史判据
源树契约」（三个操作数 + 两枚 `&&` + 来源那一行 + 装配体里不许出现 `sceneHeader`/`headerSlot`，
删掉 `cameraOk` 即红，实测读数见本节末）。🔴 **端到端跳切的图像读数仍未验**：量具造不出那条激励
（`temporal-tail --motion step` 的超阈值跳切被 imgqa 守卫拒跑），所以今天证明的是"接线在、判据齐"，
不是"跳切画面变好了"。

**这一条的实测读数**（2026-11-14，全部落盘 `/tmp/opencode/nrd_cam/logs/`，机器 = strixhalo-gentoo /
AMD Radeon 8060S）：

| 项 | 命令 | 读数 |
|---|---|---|
| 门关三枚锚 | `just shot --start-frame 64` ×（三档 ×2 独立进程） | `a7f66306a94ffb6e` / `eb35e367f7de1fc7` / `54ce5bd9e64d16ef` **全部逐位复现**（`anchors.txt`，6/6）⟹ 那三档 `denoise_shape` 都是关的，锚不动是结构必然，只证明"门关没被改坏" |
| 门开静止档 | `just smoke --set rtgi.restir=true --set rtgi.denoise_shape=true` | PASS `errors=0`（`warnings=1` = 既有的天空亮格/美术灯方向不一致）；**新加的诊断行 0 次**（`engine_denoiseon.log`）⟹ 这一位**没有**把正常帧的历史关掉 |
| 门开跳变激励 | 同上 + `--set camera:frame_yaw=1.0`（≈57°/帧 > `cameraJumps` 的 45°） | PASS `errors=0`；诊断行 **14 次**，每条都是 `histSameImage=true` 而 `cameraHistoryValid=false`（`engine_denoiseon_yaw.log`）⟹ generation 完全看不出问题的纯跳变激励下，这一位逐帧把历史关掉。**这是日志读数、不是图像读数** |
| 变异（源树锚只读文本，不必重编） | 删 `&& cameraOk` / 改 `\|\| cameraOk` / `cameraOk = true` | 分别 **3 / 2 / 1** 条断言红（`mut1.log`、`mut2.log`、`mut3.log`）；删操作数那档跑全量 = 1329 例里**只**红本用例（3 断言，`mut1_full.log`）⟹ 判据只咬该咬的地方 |
| 门禁 | `just test` / `just test-gpu` / `just gates` | 1251 例 / 520265 断言（新增本用例 = +1 例 / +15 断言）· 78 例 / 36157 断言 · 五步全绿（`GATES_EXIT=0`；第五步的门开逐位锚 `a7f66306a94ffb6e` 一并复现） |

🔴 **本刀自己撞到的教训（写不出断言，就近记这里）**：那条诊断日志的格式串我写成 `cameraHistoryValid={{})`
（多一个 `}`），静止档跑 8 帧**一次都没执行到那一行**所以全绿；换成跳变激励后第一次真格式化就在
`record` 里抛 `unmatched '}' in format string`，引擎 255 退出。⟹ **加"只在异常分支出声"的日志时，
必须顺手造一次激励让它真出声**，否则那行日志本身就是没跑过的代码——而它恰恰是唯一会在那个时刻
执行的路径。修好后的跳变档就是这条的复现命令（上表第三行）。

### 2026-11-14 自研补齐 C1/C2：上一帧法向历史（**试过，已回退**）

**C1 接线**：新增半分辨率历史 `rtgi_denoise_hist_nrm`（图侧 12 附件 / 4 条 commit；源 = pack 的
`guides1`，目的 = 新历史），`kRtgiDenoiseHistNames` 3→4；temporal 新增 binding 11 `g_historyNrm`，
去遮挡的法向判据从"当前帧 `guides1` 在 `prevPx`"改成"上一帧法向在 `prevPx`"。
**C2 阈值对表**：`kNormalThreshold` 0.9 → 0.8 → 0.7 → 0.6，每档独立 `reflect`+`build`+四台读数。

读数（`restir=true + restir_spatial=false + denoise_shape=true + sky_nee=true`、`aa=off`；落盘
`/tmp/opencode/nrd_nrm/logs/t0{6,7,8,9}_*`）：

| 阈值 | 运动 P1（边缘带 tr 本底） | 整帧 S1 | 边宽中位 / 可测 | 门洞 N1 | 门洞配对 Δ |
|---|---:|---:|---:|---:|---:|
| 改前（无此历史） | 4.6342 | 1.0703 | 3.996 / 54 | 2.969 / 2.971 | +0.149 / +0.154 |
| **0.9** | **8.0157** | **1.5640** | 3.093 / 38 | 2.944 | **+0.122** |
| 0.8 | 7.7168 | — | 3.088 / 37 | 2.931 | +0.108 |
| 0.7 | 7.4016 | — | 3.580 / 39 | 2.945 / 2.946 | +0.126 / +0.122 |
| 0.6 | 7.1738 | 1.4694 | 3.953 / 42 | 2.931 | +0.109 |

- **静态**：p50 全档 0.1258；p99 在 2.7955–2.7963（末位抖动），无系统性差。
- **dolly**：Δ(a) absMean 0.0188 → 0.0155（0.9 档），滞后比不变，Δ(b) 0.0261 → 0.0264。

**判决：回退。** 鬼影稳定改善 18–29%（配对 Δ），但运动 P1 从 4.63 抬到 7.17–8.02（+55%～+73%），
**阈值扫到底也救不回**；而这一阶段的主诉是"噪"。机制也清楚：旧的"当前帧法向在 prevPx"在 dolly
下几乎恒等 1（等于没判），真历史法向第一次真在拒，硬阈值同时拒掉了大量合法历史。

- 回退后代码 = `f5d8426a`（相机跳切那一刀保留）；C1/C2 全文 patch =
  `/tmp/opencode/nrd_nrm/c1_c2.patch`（1230 行）。
- **下一步不是继续扫这个阈值**：① 把法向差做成 alpha 的**软权重**（同时动"拒不拒"与"混多少"
  两个自由度，必须单独一刀 + 判据）；② 或**只在深度判据模棱两可时**才用上一帧法向；③ 或先修
  重投影的半像素/边缘对齐（这次运动噪声的放大很可能有它一份）。三条都要独立读数。

### 2026-11-15 自研补齐 C′：上一帧法向从**硬否决**改成**软权重**（判决：**两档都退让 → 已回退**）

「接线（第 12 张历史）+ 软权重 + 两档读数」这一整套**已整体回退**，`rgl/` 与 `tests/` 回到 `9403a452`
（= 现在 HEAD 里那两层的原样，`dd827070` 只动了 skill）；留档与可重放方式见本节最后一条。
改动分两步（先接线、再改判据），判决是**两步都退**，理由在本节末尾。

C1/C2 那节留的第 ① 条：「把法向差做成 alpha 的**软权重**（同时动"拒不拒"与"混多少"两个自由度，
必须单独一刀 + 判据）」。对齐（「自研补齐 D」）已落地 ⟹ 这一刀跑在**正确输入**上，只回答一件事：
**软权重能不能在保住鬼影改善的同时，把 C1 赔掉的噪声拿回来。**

#### 改了什么（两步；第二步才是行为改动）

1. **接线（行为中性）**：把 C1 那把的 plumbing 重新接上 —— 第 12 张附件 `rtgi_denoise_hist_nrm`
   （`.xyz` = 上一帧世界法向，signal 档 = 与它的源 `rtgi_denoise_guides1` **同档**，判据是"同一条 blit
   的两端同格式"而不是"跟大多数"）、第 4 条帧末 commit（源 = pack 的 `guides1`，**不是** temporal
   的输出）、`kRtgiDenoiseHistNames` 3→4 ⟹ 换代判据**四枚** generation 一起判、temporal 多一条跨帧读
   边 + binding 11 `g_historyNrm`。
   🔴 中性是**现测**的，但证据不是"四台都相同"：`plumb` 那一档的 `rtgi-motion` **自己的 A/A 守卫红了**
   （两臂 16 张 PNG 有 12 px 不同、max meanD 2.7e-5 LSB > 地板 8 px / 1e-2 ⟹ 日志原话「本批读数不可用」），
   所以那张 P1 = 5.0466 只是参考。真正钉住中性的是另外三条：**静态 burst 的 18 个字段与 `before` 逐位
   相同**（比的是 JSON 里的 float 原值，不是报表 4 位 → `logs/static_exact_diff.txt`）、推拉逐项相同、
   三枚锚各两遍逐位复现 + 门开冒烟 `errors=0`。
   ⚠ 这一档 `g_historyNrm` **声明并映射但不读**（判据仍吃旧近似）⟹ "接线"与"行为"两个风险被分到
   两次构建里各测一次。顺带记一条反射口径：slang 的反射对**未使用**的纹理照旧输出 binding
   （`{"g_historyNrm", 11, false, true}`），所以"接了没吃"这种状态在绑定面判据里**看不出来**——
   它必须靠源树锚钉（本刀 ③⑤ 两条）。
2. **软权重（本刀唯一的行为改动）**：`normalOk` 这个布尔**从 `if` 里拿掉**，换成只有法向的一条权重：
   ```
   dotN     = dot(nCur, nPrev)                          // nPrev = g_historyNrm 在 prevPx
   normalW  = denoiseNormalSoftWeight(dotN, kNormalSoftLo)   // clamp01((dot − lo) / (1 − lo))
   alphaEff = 1 − (1 − alpha) × normalW                  // normalW=1 逐位退回原式；0 = 纯本帧
   ```
   两条矩**共用同一个 `alphaEff`**（第三刀立的"同一个数"契约：不改名、不换人）。
   `depthOk` / `mvOk` **保持硬否决**——几何错位那一格历史根本不属于这个表面，"半格别人的历史"没有
   物理意义；只有"同一表面的朝向变化"是连续量，才配得上连续权重。
   `kNormalSoftLo` = **本仓第一档，不是任何标准默认**（也不是旧 0.9 那句"≈25.8°"的换算——那个说法
   属于布尔判据，随它一起删）。`historyLen` 爬坡 / `kAlphaScale` / `kMaxHistoryLength` /
   `kAabbRadius` / `kAabbGamma` / 空间核**一字未动**。
   ⚠ 一条**语义变化**照实写：`n` 仍只在两条硬判据全过时涨 ⟹ "法向对不上"的那格历史里 `n` 接着涨、
   而每帧混进来的都是纯本帧；旧布尔判据下那里会被打回 `n = 1` 重新爬坡。本刀不动这条（动了就是
   第二个自由度，得连读数重测）。
3. **阈值对表**：`kNormalSoftLo` 试 w06 / w08，每档只改这一枚常数，独立 `reflect`+`build`+四台。

#### 判据（两半，都真红过）

- **数值** = 设备探针 **op24**（`tests/shaders/restir_gi_algebra.comp.slang`，import 真模块）：
  折线上端 / `dot = lo` / **两档中点线性** / 下端与背面 / 上端 `dot > 1` / `lo → 1` 给 **0 而不是
  NaN**；再加 `alphaEff` 的**两个退化端逐位**（⑩ `normalW = 1` ⟹ lerp 的第三参数逐位等于旧的
  `1 − alpha`；⑪ `normalW = 0` ⟹ 逐位 = 0 = 纯本帧）。每条"抓布尔变异"的 case 在测试侧先把被变异
  那份写法算一遍并 `REQUIRE` 它与期望**不同** ⟹ 区分不了就当场红。期望值出处 = 手推的二进分数 +
  `python3` 现算 fp32（`/tmp/opencode/nrd_soft/ulp_check.out`）。
- **接线** = `tests/test_restir_gi.cppm`「denoise 自研尾历史法向与软权重源树契约」九条（`nPrev` 吃
  `g_historyNrm` 且旧近似不许回来 / `normalW` 是权重不是布尔 / 合取**只剩两条**硬否决 /
  `alphaEff` 定义式 / 两条矩共用（两行逐字 + `countAll` 计数）/ 读取与混合的先后 / 式子住在 shape
  而 temporal 不许留副本 / 四处接线各钉一次 / `historyLen` 那条式子一字未动）。
- 🔴 **顺手修掉一条假锚**：B 刀那条 `m2Line.find("1.0 - alpha")` 在新写法下成了 `1.0 - alphaEff`
  的**子串** ⟹ 恒真。已收紧成 `find("1.0 - alphaEff")`。这类"改动让旧判据静默变成恒真"不会红，
  只会安静地不再承重 —— 比缺判据更危险。

#### 判决（四台 + 三枚锚，同批现测；明细 → §6.1.0.8）

| 判据（与 **同批** before 比） | before | plumb | w06 | w08 |
|---|---:|---:|---:|---:|
| 运动 **P1** 边缘带 tr 本底 p50（越小越干净） | 5.0467 | 5.0466 | 7.4183 | 7.8516 |
| 运动 P2 max/median | 1.034 | 1.034 | 1.036 | 1.038 |
| 运动 整帧 tr 本底 p50 | 0.7215 | 0.7215 | 1.0199 | 1.0742 |
| 运动 **S1** 整帧 spatialNoise | 1.1095 | 1.1095 | 1.4986 | 1.5533 |
| 运动 S2 边宽中位 px / 可测条数 | 3.996 | 4.008 | 3.726 | 3.025 |
| 推拉 Δ(a) 动态−同档参考 absMean | 0.0167 | 0.0167 | 0.0168 | 0.0157 |
| 推拉 滞后比 p50 | 0.0287 | 0.0287 | 0.0286 | 0.0285 |
| 推拉 Δ(b) 进场−出场 absMean | 0.0264 | 0.0264 | 0.0280 | 0.0259 |
| 鬼影 **配对 Δ(N1−N0)**（run2） | 0.140 | — | 0.119 | 0.109 |
| 鬼影 N1 AUC（run2） | 2.964 | — | 2.943 | 2.927 |
| 静态 p50 | 0.1258 | 0.1258 | 0.1303 | 0.1341 |
| 静态 p99 | 2.7955 | 2.7955 | 2.8102 | 2.8269 |
| 静态 p99.9 | 9.2363 | 9.2363 | 9.2820 | 9.3054 |
| 静态 32×32 块 std max | 1.0802 | 1.0802 | 1.0796 | 1.0803 |
| 静态 相邻帧 mean\|Δluma\| | 0.0656 | 0.0656 | 0.0663 | 0.0670 |

**判决：0.6 / 0.8 两档都按判据回退；工作树退回 `9403a452`，plumbing 一并退。**

判据线是"运动 P1 / 整帧 S1 不许比同批 before 差"。实测（现算自 `logs/`，落盘
`logs/verdict_deltas.txt`）：

| 读数 | before | 0.6 | 0.8 |
|---|---:|---:|---:|
| 运动 P1 边缘带 tr 本底 p50 | 5.0467 | 7.4183（**+47.0%**） | 7.8516（**+55.6%**） |
| 运动 整帧 tr 本底 p50 | 0.7215 | 1.0199（+41.4%） | 1.0742（+48.9%） |
| 运动 S1 整帧 spatialNoise | 1.1095 | 1.4986（**+35.1%**） | 1.5533（**+40.0%**） |
| 鬼影 配对 Δ(N1−N0) run1 / run2 | 0.138 / 0.140 | 0.120（−13.0%）/ 0.119（−15.0%） | 0.117（−15.2%）/ 0.109（−22.1%） |
| 静态 p50 | 0.1258 | 0.1303（+3.5%） | 0.1341（+6.5%） |

四台里：运动三轴与静态**全部同号退让**；只有鬼影那台变好（同批两遍同号）；推拉那台两档与 before
差在 1e-4 量级（Δ(a) 0.0157~0.0168 vs 0.0167）= 没有可用信号；三枚逐位锚照旧复现，但那三档的
`rtgi.denoise_shape` 都是**关**的（连 §gates 第五步那枚门开锚也是出厂档）⟹ **锚只证明"没被改坏"，
对本刀的结构变化本身是失明的**，不能拿来当"改动无害"的证据。S2 那两行也不能用：可测条数从 54 掉到
40 / 38，样本少了 26%~30% 之后再比"边宽中位数"没有意义。

**本刀真正的信息量 = 把它摆到 C1 那把旁边看**（`/tmp/opencode/nrd_soft/logs/pareto_vs_c1.txt`；
两批不同基线
⟹ 绝对值不可比，只比"÷各自同批基线"的比值，且该比值仍带 ±8% 的批间散布，只能定性、不能拿来排档位）：

| 档 | P1 ÷ 同批基线 | 鬼影 Δ ÷ 同批基线 |
|---|---:|---:|
| C1 布尔 0.9 / 0.8 / 0.7 / 0.6 | 1.730 / 1.665 / 1.597 / 1.548 | 0.819 / 0.725 / 0.846 / 0.732 |
| 本刀软折线 0.8 / 0.6 | 1.556 / 1.470 | 0.848 / 0.870 |

**P1 的数值区间几乎重合**（本刀 0.6 档 7.4183 ≈ C1 0.7 档 7.4016；本刀 0.8 档 7.8516 落在 C1 0.8~0.9 之间），
而同一噪声水位上换来的鬼影改善**反而更小**（本刀 0.85~0.87 vs C1 0.73~0.85）。
⟹ **把布尔否决换成连续折线不是另找一条路，它测出来就是同一条曲线上的另外两个点**；机制与 C1 记录的
同一条：只要"按角度削历史"，边缘带可用的历史帧数就变少，时域残差本底立刻抬起——连续权重并不能把
已经让出去的历史换回来。

**静态不是"按构造不动"**（本刀与 C1 唯一一处形状不同的读数）：C1 那批记的是「静态 p50 全档 0.1258、
无系统性差」，本刀两档都抬 (+3.5% / +6.5%)。差别就在写法：布尔判据在静止画面上恒通过（`dot` 过阈值
⟹ 权重完全不动），折线则**每一格都要乘一次 `normalW`**，于是 `dot` 里那点归一化误差被拿进来了。
证据两条：① `plumb` 那一档静态 18 个字段与 `before` **逐位相同**（JSON 原值，不是报表 4 位），
所以不是仪器漂；② 两档的退化份额与折线斜率 `1/(1−lo)` 成正比（比值 1.86 / 2.25 / 2.14 / 2.01，
斜率比恰为 2）。按纯 EMA 反解，两档独立给出的 `1 − dot` 都是 **0.003** 量级 ⟹
**静态画面里 `dot(nCur, nPrev)` 并不是 1**。算式与逐位比对 → §6.1.0.8（落盘
`logs/static_exact_diff.txt`、`logs/soft_slope_check.txt`）。
🔴 可迁移的一句话：**任何"把某个 `dot` 从布尔改成连续权重"的想法，都要先问静态里那个 `dot` 到不到 1**——
布尔写法下"差一点点"是免费的，折线写法下它会按斜率放大成整幅画面的降权。

**这一刀没有证明的事**（两条，别把回退读成"法向历史没用"）：
① 四台的激励里**没有**"同一表面自己转过去"（门洞那台是 target 同步横移、不转朝向），
所以"法向取的是上一帧"这件事几乎不被激励到；把 C1 那条"② 只在深度判据模棱两可时才用上一帧法向"
也一起测干净，得先有那台转向量具。
② 也没证明鬼影那点的改善归法向——`alphaEff` 顺带把**深度判据模棱两可**那一片的历史也降了权，
本轮读数分不开这两份。
所以本轮结论只到：**在本链当前形态（空间核仍是 5×5×3 固定 step）下，时间侧再加权没有净收益**；
要往下走得先给噪声侧补东西（空间核 = 下面第 4 条），或先造出能把收益测出来的量具。

- **plumbing 也一起退**（按"不留半成品"裁决）：它自己是中性的（静态 18/18 逐位相同 + 推拉逐项相同 +
  三枚锚复现 + 门开冒烟 `errors=0`），但**没有判据支持的 plumbing 留着 = 第 12 张没人读的附件 +
  一条没人吃的跨帧读边 + 帧末多一次半分辨率历史的 commit**（结构事实，本轮**没测**它的 GPU 开销），
  下一个读代码的人得重新推一遍它为什么在那儿。
- 全套改动与判据留在仓库外：`/tmp/opencode/nrd_soft/`（`plumbing.patch` / `comment_fix.patch` /
  `step2_shape.patch` / `/tmp/opencode/nrd_soft/apply_soft.py`（16 处锚点）/ `P4_step2_tests.patch` / `run_all.sh` 五步一键
  重放；`ulp_check.out` = `normalW ∈ {0,1}` 两端 `1 − alphaEff` **逐位**退化成立与否的现算出处；
  `/tmp/opencode/nrd_soft/judge.py` = 判据机器）。🔴 **重放不是"应该能编"，是跑过两遍**：
  ① 文本级——从干净 HEAD 起按上述顺序在 `/tmp/opencode/nrd_soft/state2`、`state4` 全链应用，
  源树锚要求的计数（`1.0 - alphaEff` = 2 处、`normalW` = 2 处、`if (mvOk` = 1 处）逐项对得上；
  ② 编译级——同一套 patch 在真树上重放后 `just reflect` + `just build` + `just test` +
  `just test-gpu` **全绿**：非设备套件 **1253 例 / 520369 断言**（HEAD 是 1252 / 520284，差的就是
  本刀新增的两条用例与其断言）、设备套件 **79 例 / 37156 断言**（HEAD 是 78 / 36350），
  日志 `logs/rp_test.log`、`logs/rp_testgpu.log`（03:36 那一轮）；跑完 `git checkout -- rgl tests`
  + `just reflect` + `just build` 无条件退回，退回后的 `build/rgl/rgl` 指纹与门禁那次**同一个**
  （`d754edc65f901057`，见 `logs/after_replay_binary.txt`）⟹ 上面那五个 `ok` 仍绑这份产物。
  🔴 这一步不是保险，是**它抓出了 patch 的缺陷**：第一版 `P4_step2_tests.patch` 缺两处编译修正
  （中文提示串里的 ASCII 双引号被当成字符串字面量的后缀；`CHECK_MESSAGE` 吃了 `a > 0 && a < 1`
  这种复合条件，doctest 直接 `static_assert "Expression Too Complex"`）⟹ 新用例**没进二进制**，
  四条变异全部"匹配 0 例 / rc=0"看着全绿。修正已并回那份 patch（重放后 grep 到「通过」1 处、
  `softLoInRange` 2 处），而"匹配 0 例 = 假绿"这条已经写进上面第 4 条口径。
- 回退时**一并退掉**本刀顺手收紧的那条 B 刀锚（`m2Line.find("1.0 - alphaEff")`）：它钉的名字在回退后的
  代码里不存在，留着就是把测试钉死在一个不存在的字符串上。🔴 但**这条发现要留下**：原锚
  `find("1.0 - alpha")` 是 `1.0 - alphaEff` 的**子串** ⟹ 恒真。"改动让旧判据静默变成恒真"不会红，
  只会安静地不再承重——比缺判据更危险，而这条与本轮留不留软权重无关。

### 2026-11-14 自研补齐 D：重投影的半像素/边缘对齐（**已落地**）

C1/C2 那节列的第 ③ 条：「先修重投影的半像素/边缘对齐（这次运动噪声的放大很可能有它一份）」。
本刀只回答一件事：**自研尾重投影时取到的那一格历史，是不是它该取的那一格**。不接权重、不动空间核。

#### 坐标链（事实，逐条给出处；这一节是 durable 的，别重新推一遍）

| 环节 | 出处 | 口径 |
|---|---|---|
| 速度场生产 | `rgl/shaders/velocity.frag.slang`（文件头 + :85） | **全分辨率逐像素**的 `prev − cur`（像素单位、y 向下、基空间）；像素 `p` 那一份描述的是重建 `baseUv = (p+0.5)/full` 的那个世界点 |
| 半分辨率 pack | `rtgi_denoise_pack.comp.slang:137` | `gpix = min(px * 2, full-1)` = **取 2×2 块左上纹素**；uv 取**那个纹素自己的中心** `(gpix+0.5)/full`；深度/法向/roughness/速度**四张全读同一个 `gpix`**（`int3(gpix, 0)` 共 4 处）⟹ 四格说的是同一个世界点 |
| 半分辨率 radiance | `restir_resolve.comp.slang:251`（`rtgi_fixed` 唯一写者）、`rtgi_trace:146`、`restir_init:172` | 同一个 `gpix = px * 2` 口径 |
| 时域重投影（改前=现状） | `rtgi_denoise_temporal.comp.slang:301` | 原点写 `(px + 0.5)/halfSize` = **块中心**假设 |
| 半分辨率对照 | `restir_temporal.comp.slang:386` | "floor 而不是 round：半像素 h 的代表纹素是全像素 2h，其 uv 中心 = (h + 0.25)/halfW" ⟹ ReSTIR 时域按**左上代表纹素** |
| 上采样对照 | `rtgi_upsample.comp.slang` 文件头「对齐契约」 | "样本位置 = `i`，查询像素 `p` 的位置 = `p / downscale`"，并警告不要退化成 `(p + 0.5) * scale` 那类纹理中心公式 |

**整条生产链（trace / skynee / restir_init / restir_resolve / pack / upsample / restir_temporal）
都按「半 texel `i` 的样本 = 全像素 `2i` 的中心」写；只有去噪尾的重投影按块中心理解自己的数据**
⟹ 原点比数据所在的位置偏 **0.25 半纹素 = 0.5 个全像素**（x、y 各一半）。这条错位是真的。

#### 三条假设逐条判决

- **H1（差半个全像素）= 真，但错不在 pack。** 任务书把 H1 写成"pack 在 `px*2` 取速度、而半
  分辨率像素代表 2×2 块中心"——前半句是事实，后半句在本仓**不成立**（上表三处对照）。pack 的
  `px * 2` 与它同一格的 radiance/guides/velocity 说的是同一个点。真因在消费者的原点，
  **修法只能在消费者侧**：任务书给的两种 pack 侧改法（`gpix = px*2+1`、或 2×2 取平均后按块中心）
  会把 radiance 与它的 guides/velocity 拆成两个世界点（四张输出不再说同一个点）——变异 C 实测
  这种改法**只有源树锚红、数值探针不红**（§6.1.0.7 的变异表），正是它危险的地方。
- **H2（`floor` 与"GI 链的 `round`"不一致）= 排除。** 样本点口径下 `floor(uv·halfSize)` 是它的
  **精确反函数**（半 texel `h` 含住全像素 `[2h, 2h+2)`）。"GI 链用 round"那一条住在
  `rtgi_di_temporal.comp.slang:273` 的**全分辨率 DI** 链（规格 §4.2 的 `prevPos = round(px + motion.xy)`，
  那里 `px` 是整数像素下标），不是半分辨率去噪尾的同一条量化问题；半分辨率那侧本仓自己写的就是
  `restir_temporal:386` 的"floor 而不是 round"。把 `round` 换到 temporal 上反而**再多偏 0.25 半纹素**
  （负向换格阈值从 0.5 全像素推到 1.0），变异 B 就是这一条的红点。
  ⚠ **顺带查到一条可疑点，本刀没动**（它在全分辨率 DI 那条链上，本刀不碰；留给 DI 那一刀）：`rtgi_di_temporal:273` 用
  `round(prevUv·extent)` 而规格写的是 `round(px + motion)`——前者从 uv 反算，恒带一个 +0.5 的
  相位（静止时 `round(p + 0.5) = p+1`，整整偏一格），后者是整数下标加位移。两条不等价。
- **H3（`mv` 的归一化用错 extent）= 排除（验算过）。** `velocity.frag` 的 `.xy` 已是渲染网格像素
  （除以 `fwidth(uv)` = 1/渲染网格），pack 的 `denoiseMotionVectorUV` 除的是执行器给的**本帧渲染网格**
  （`RtgiDenoisePack::record` 的 `renderExtent`），velocity RT 的 extent 也是渲染网格
  （`render_graph_rtslot.cppm::ensureVelocitySlot` 用 `getRenderExtent()`）⟹ 同一个分母；
  半分辨率 UV 与全分辨率 UV 是同一个无量纲量，`prevUv = uv + mv` 不引入 2 倍误差。
  ⚠ 一条**未修**的同族前提：`half = floor(full/2)`（`scaleRtExtent`）⟹「full == 2·half」只在
  **偶数**渲染网格下精确；奇数档下最后一列全像素没有对应半纹素，链上所有 2× 假设
  （含 `restir_temporal` 的 `floor(uv·halfW)`、`rtgi_upsample` 的整数 `downscale`）一起失配，
  尾部最多差一整个全纹素。真要支持得把 `fullW/fullH` 传进消费者 push（temporal 今天只有
  halfW/halfH）——独立的一刀。

#### 改了什么（一处）+ 判据

改：`rtgi_denoise_shape.slang` 新增对齐口径的单一来源（`kDenoiseHalfDownscale` + `denoiseHalfSampleUv` +
`denoiseHalfTexelAt`，零绑定纯函数层），`rtgi_denoise_temporal` 重投影那两行改成吃它俩；**生产侧一个字没改**。
判据两半（缺一就有"探针绿、产品错"的洞）：

- **数值** = 设备探针 **op23**（`tests/shaders/restir_gi_algebra.comp.slang`，import 真模块；
  三档子模式：只算样本点 UV / 只算取整 / 与产品同一条组合式；dyadic 取值 ⟹ 逐位判；
  每条 case 自带"能区分被变异写法"的自证：区分不了就 `REQUIRE` 当场红，不给"看起来有期望表"
  留活路）。
- **接线** = `tests/test_restir_gi.cppm`「denoise 自研尾半像素对齐源树契约」五条：消费者必须吃这两个
  函数 + 旧的块中心式子与手抄 `floor` 不许回来 + temporal 整个 pass 不许出现 `round(` +
  **生产侧不许跟着挪**（`gpix = min(px * 2, …)` 与四处 `int3(gpix, 0)`）+ 两侧的"2"必须是同一个数。

#### 判决：**落地（正确性优先）**（错位**不是** C1 运动噪声放大的主因；那半格一直在当免费平滑，代价现在记成真实基线）

A/B/A 三台对照（同一台机器、同一会话、串行；日志见 §6.1.0.7）：

| 读数 | 改前 | 落地后 | **撤掉改动后复现（= 落地前）** |
|---|---:|---:|---:|
| 运动 P1（边缘带时域残差本底） | 4.6342 | 5.0467（**+8.9%**） | 4.6342 |
| 运动 S1（整帧 spatialNoise） | 1.0703 | 1.1095（**+3.7%**） | 1.0703 |
| 运动 S2（边宽中位 px / 可测条数） | 3.996 / 54 | 3.996 / 54 | 同改前 |
| 门洞鬼影 配对 Δ(N1−N0)（主判据，两遍） | 0.138 / 0.138 | 0.139 / 0.139 | — |
| 门洞推拉 Δ(a)（动态−同档参考） | 0.0188 | 0.0167（-11.2%） | — |
| 静态 p99（其余五项逐项相同） | 2.7955 | 2.7956 | — |
| 三枚锚（×2 遍） | 6/6 逐位复现 | 6/6 逐位复现 | — |

1. **效果是真的、且可归因**：改后运动档 P1 +8.9%、S1 +3.7%、整帧 tr +10%；把这一行退回 HEAD 重跑，
   P1/S1 **逐位回到 4.6342 / 1.0703**（`logs/revert_motion.log`）⟹ 这台量具对这一行有反应，
   差不是跨批散布（该量具改前的 4.6342 与四小时前另一批同码读数完全相同）。
2. **方向与主诉相反，但这是正确性的代价**：修掉之后**噪声与时域残差都涨**。
   ⟹ 它不是 C1 运动噪声放大的主因；**恰恰相反，那半个全像素一直在当一档免费的平滑**
   （错位让"取到的那一格"系统性偏到更"贴近本帧"的位置，历史与本帧更相关 ⟹ tr/spatialNoise 都更低、
   代价是滞后与边缘上的错配）。鬼影主判据没改善（0.138 → 0.139，
   在本机同批散布 ±0.001 之内），推拉那台的 Δ(a) 倒是好了 11%——即"少一格滞后"换来"多一档噪声"。
3. **边宽不变**（3.996 / 54 条 → 3.996 / 54 条）⟹ 这一行没把
   边缘做糊，也没有做锐；变的只是历史落在哪一格。静态与三枚锚按预测不动（mv=0 时两种写法
   的 `floor` 都回到 `px`）。

**为什么还是留**：这一行的正确性是明确的（整条生产链都按左上代表纹素，见坐标链）。
"留着免费平滑"等于在**已知错位的输入**上调下一刀的权重——那正是软权重/条件用法向要先消除的
说不清。所以：**对齐落地、+8.9% 记为真实基线**；下一刀（软权重 / 条件用法向）在正确输入上跑，
目标是把这 8.9% 用**有理由的权重**赚回来，而不是靠保留 bug 赚回来。
撤回路径 = `git apply -R /tmp/opencode/nrd_mv/D_code.patch`（patch 在仓库外留档）。

### 下一步（按顺序，不跳步）

1. ~~`render_graph.cppm` 契约常量拆分~~ **已完成**：新分区 `render_graph:contracts`，
   主接口 485→350 代码行；导出名与门关行为不变，门开截图与拆分前逐位相同；`just gates` 五绿。
2. ~~真 MV（把假 0 换掉）~~ **已完成（第四刀）**：`deriveVelocityField` =
   `aa=fsr || (rtgi.enabled && denoise_shape)`；pack 读 `velocity`，temporal 把 `.w` 也当否决票。
   静态读数不变；移动机位 A/B 见 §6.1.0.1（通道生效，但该量具无 GT，不判优劣）。
   **剩余**：mvZ 接 `denoise_hist.a − viewZ`；逐物体运动（债-35 另一半）未接。
3. ~~history length~~ **已接（第六刀）**：`alpha = max(alphaBase, 1/n)`、`n ≤ 10`、逐像素 ping-pong
   （`rtgi_denoise_len` / `rtgi_denoise_hist_len` / `rtgi_denoise_commit_len`），稳态那格一字未动。
   **confidence / 邻域 clamp 两刀于 2026-11-14 都试过、都被读数否决并全部回退**，方差界又在同一天
   换掉 σ 的来源之后重试一次（A′）**同样回退**（今天仍是 `alphaBase` 恒 0.1 + 历史不钳）。
   三条死因与可复用的式子/判据 → §0.5「2026-11-14 自研补齐 A」与「A′」两节、§6.1.0.5；
   均值偏暗那条已按 §6.1.0.3 收口（别拿 clamp 去修显示域均值）。
   🔴 下一刀**不是扫阈值**，也不是"再修一次 σ"：①「把逐像素方差写进 `rtgi_fixed2.a` 再重试方差界」
   已于 2026-11-14 当天按原样做完并退掉（→ §0.5「A′」节：静态 p99 +13.5% / p99.9 +35.8%，
   把 `kClipSigma` 抬到 30 也只收回一半 ⟹ 病根是 σ 的**定义**，不是它的精度）。
   ⟹ **B 刀（空间邻域包围盒）已于 2026-11-14 落地并留用**（→ 上面「自研补齐 B」与 §6.1.0.6：
   门洞配对鬼影 −21%/−17%，p99/p99.9 不差，p50/相邻帧 +6~7% 记为代价）。
   ⟹ 剩下的是 **颜色校正 + 空间核**（盒只改"混进来的历史值"，不改"混多少"；à-trous 仍是
   5×5×3 固定 step）。"先把拖影判据做灵敏"这条前置**已完成**：门洞机位那台
   （`temporal-tail --motion step --denoise --camera doorframe`）对自研尾有 +6.2% 的分辨率。
   另两条更底层的移动态历史语义：上一帧法向历史、相机跳切重置（见「自研补齐 B」末段）。
   ⟹ **2026-11-15 凌晨追加：~~先修重投影的半像素/边缘对齐~~ **已落地（正确性优先）**（→ §0.5「自研补齐 D」与
   §6.1.0.7：错位是真的（`rtgi_denoise_temporal` 按块中心取原点，生产链按左上代表纹素，差 0.5 个
   全像素），但**修它让噪声轴变差**（P1 +8.9% / S1 +3.7%），鬼影主判据不动 ⟹ 它不是 C1
   运动噪声放大的主因，那半格一直在当免费平滑）。**仍然落地**：在已知错位的输入上调软权重
   等于把 bug 当基线；+8.9% 记为真实基线。当时写的"下一刀用有理由的权重把它赚回来"当天就被
   软权重那一刀**否决**（→ 下面那条与 §6.1.0.8：软权重的 P1 比同批基线还高 47%~56%，
   这 8.9% 不在时间侧能拿回来的位置上）。
   撤回 = `git apply -R /tmp/opencode/nrd_mv/D_code.patch`（patch 在仓库外留档；四条变异已验红）。
   ⟹ **2026-11-15：C1 留的第 ① 条（法向差做成 alpha 的软权重）也试过了、同样回退**（→ 上面
   「自研补齐 C′」与 §6.1.0.8：折线起点 0.6 / 0.8 两档的运动 P1 都**高于**同批 before
   （7.4183 / 7.8516 vs 5.0467，即 +47.0% / +55.6%；整帧 tr +41.4% / +48.9%、S1 +35.1% / +40.0%），
   鬼影那台同批配对 Δ 确实好了 −13.0%~−15.0%（run1）/ −15.2%~−22.1%（run2），静态还退了
   +3.5% / +6.5% —— 与 C1 的布尔那把（P1 +55~73%）落在**同一条帕累托曲线**上，
   只是沿着曲线滑了一点，不是换了一条）。
   ⟹ 于是"按角度削历史"这一族（布尔 / 折线）在此刻的链上**都**要先付噪声；下一刀不在时间侧，
   在空间核（下面第 4 条）或"转向量具"——**先把这一族的收益测得出来**（门洞那台的激励是纯横移，
   对"上一帧法向"本就不灵敏），再谈要不要。
4. ~~**spatial kernel**：仍是 5×5×3 轮、固定 step；RELAX-like 的 3×3 变半径是后一步。先确认
   temporal+m2 读数稳定，再换核。~~ **2026-11-15 试过了、已回退**（→ §6.1.0.9）。做的那版 =
   5×5(25 抽头)×3 → **3×3(9 抽头)×3 + 逐像素变半径**
   （`step = clamp(round(基数 · k·σ/grad), 1, 4)`，σ = 累积亮度 std、grad = `g_prev` 亮度两 texel
   跨度；唯一旋钮 `kAtrousRadiusK=1.0`；权重三项一字未改、绑定与 push 布局不变）。
   **收益侧是真的**：边宽 3.996→3.277 px（−18.0%）、门洞配对鬼影 Δ −16%/−30%、Δ(a)/Δ(b) −3%/−5%。
   **代价侧是全轴**：S1 +23.7%、P1 +11.5%、静态 p50 ×3.15、相邻帧 ×2.28、滞后比 ×1.79 ⟹ 跷跷板，
   按"不能靠'至少边宽降了'收口"的口径回退。
   🔴 **回退的依据不是"没调好 k"，而是两条量出来的机理**（下一位别再从 `k` 起步）：
   ① `k=1` 时 68–82% 的非天空像素**三轮都已经**顶到步长上界 4（逐轮 alpha 编码诊断实测）⟹ 半径
   这一维**已用尽**，往上只动结构处（把边宽涨回去）、往下只减参与抽头；
   ② à-trous 级联对独立噪声的方差缩减 = `∏ 1/(每轮抽头数)`，**与 step 无关** ⟹ 25→9 抽头的残余
   std 地板 = `(25/9)^1.5 = 4.68×`，实测 ×3.15 在其内（差的一截 = 边缘停止本来就在削远 tap）。
   ⟹ 要同时要"边宽降 + 噪声不抬"，缺的是**抽头数**（等模糊预算下把单轮抽头做回来）或换不靠
   多抽头平均的路径（remod / full-res 信号链），**不是**半径参数。另记一条同 §6.1.0.5 病根的独立
   证据：`sqrt(m2−m1²)` 量的是**单样本** σ（α=0.1 时 EMA 自身残余 ≈0.23σ_s）⟹ 凡拿它当"噪声尺度"
   去除以空间量都系统性偏大 ~4 倍。整份 patch + 四台读数 + 诊断 + 变异红点留档在仓库外
   /tmp/opencode/nrd_sk/（spatial_knife.patch / logs/readings_diff.md / logs/diag_scale.out /
   logs/mutation_probe_fixed.log）。
5. **真 NRD 接线（第一版已完成，2026-11-11）**：vendor + descriptor-set 后端 + 资源池/描述符/
   dispatch + 图内 `rtgi.nrd_external` 门控替换旧 tail 已落地；MV 同帧性/图边/自旋门控/跳切
   reset、CommonSettings 矩阵语义、specular 分离 + demodulation + 归一化 hitDist + AREA_3X3
   已修/已接。**confidence v1 与 full-res remod 已于 2026-11-12 尝试并均未落地**（读数与裁决
   → 上面「2026-11-12 尝试」节）：confidence 要先接标准的梯度管线（按灯索引跨帧梯度 →
   梯度滤波 → confidence pass，或 temporal gradient），full-res remod 要先有 edge-local
   判据或改 full-res NRD 信号链。**下一刀不是调 ReblurSettings**；门关仍走自研尾。
   但**排期不在本文件**：confidence 要吃按灯索引跨帧比较的梯度，得等
   `docs/restir_di_plan.md` 的 DI 4c/Stage 5 把灯索引样本接进 GI 消费面之后再谈（路由 →
   `docs/restir_standard_adoption.md` §0.5）。
   移动读数已由 `imgqa rtgi-dolly` 补上（见第四检查点）。
   - **descriptor set 模式**：NRD shader 用 set0 资源 / set1 CB+samplers；本仓 nrd_backend
     走 `pSetLayouts`（不带 `VK_SHADER_CREATE_DESCRIPTOR_HEAP_BIT_EXT`），与主路径的
     descriptor heap 分离。检查器对 nrd_backend 模块给窄豁免（钥匙 = 代码里出现
     `denoise::CreateInstance`，不是注释）。
   - **许可**：本轮保留 NVIDIA license；重写去 license 是后续独立阶段，不阻塞接线。
   - **quad intrinsics**：第一版 `NRD_SUPPORTS_QUAD_INTRINSICS=OFF`，先不依赖
     `VK_KHR_compute_shader_derivatives`；RADV 帧后再开并测。

### 接续要读的文件

- 本文件 §2.5（FSR/velocity）、§4（假数据）、§5（风险）、§6.1.0/§6.1.0.0（读数）。
- `rgl/shaders/rtgi_denoise_pack.comp.slang` / `rtgi_denoise_temporal.comp.slang`（真/假数据边界在文件头）。
- `rgl/frame/rtgi_denoise.cppm` / `_impl.cppm`（pack/temporal/unpack 节点体）、`rgl/frame/rtgi_realtime_denoise.cppm`
  （à-trous/upsample 选槽）、rgl/rtgi_nrd_external.cppm / `_impl.cppm`（adapter/external/unpack）、
  `rgl/frame/rtgi_restir.cppm` / `_impl.cppm`（resolve 的 splitSpecular）。
- `git:rgl/scene/render_graph_decorate_rtgi_denoise.cppm`（附件/ pass / commit 的唯一图声明）。
- `rgl/scene/render_graph_contracts.cppm`（纯契约常量分区；主接口 350 行）、
  `git:rgl/scene/render_graph_decorate_rtgi_denoise.cppm`（denoise 尾的图声明）。

### 文档分工（本次规划各写在哪）

- **本文件** = NRD 去噪尾的**唯一活动台账**：当前状态、读数、假数据、FSR/velocity 依赖、
  下一步顺序。状态与读数只住这里。
- `docs/restir_standard_adoption.md` = ReSTIR 标准对账台账（偏差表 / 标准承认缺陷 / 读数表）；
  对 NRD 只留一行指针与最终读数，不复制本文件的实现细节。
- `docs/架构.md` = 模块/分区的**职责表**（名字与职责）；不写“当前做到哪”“哪一档读数多少”。
- `AGENTS.md` = 每次开工会需要的路由/硬约束/决策结论；**不写**本次实验状态、读数、进行中的 worker。
- `docs/还债总账.md` = 只有**正式开的债**才写；`render_graph.cppm` 贴线是结构维护事项，
  拆完即消，不先开债号。

### 复现命令

```bash
just build && just test && just test-gpu && just gates
# 门开单帧（静态）
just shot --name denoise_on --start-frame 64 \
  --set 'rtgi.restir=true' --set 'rtgi.restir_spatial=false' \
  --set 'rtgi.restir_history=8' --set 'rtgi.denoise_shape=true'
# 64 帧 burst（用户机位）→ build/rgl/doorway_metric/<tag>/
python3 build/rgl/restir_gi/tools/burst_measure.py --tag denoise_on --start-frame 128 --n 64 \
  --size 1566x1080 --outdir build/rgl/doorway_metric/user_wall \
  --set 'camera:mode="fps"' \
  --set 'camera:position={ 0.628196, 0.174497, 0.305885 }' \
  --set 'camera:target={ 0.267147, 0.016088, -0.103488 }' \
  --set 'camera:fovDegrees=45' --set '旧 GI 来源选路键（已删除）="sh9"' \
  --set 'rtgi.realtime=true' --set 'rtgi.restir=true' \
  --set 'rtgi.restir_history=8' --set 'rtgi.restir_spatial=false' \
  --set 'rtgi.denoise_shape=true' --set 'rtgi.sky_nee=true'
```

## 1. NRD v4.18 契约要点（已对源码复核）

| 项 | 事实 | 出处 |
|---|---|---|
| 资源名 | `IN_DIFF_RADIANCE` / `IN_SPEC_RADIANCE` 是 v2 旧名；v4.18 用合并的 `IN_DIFF_RADIANCE_HITDIST` / `IN_SPEC_RADIANCE_HITDIST`（RGBA16F，`.xyz`=radiance、`.w`=hitDist） | `NRD/Include/NRDDescs.h:71-80` |
| denoiser | REBLUR / RELAX / SIGMA；GI diffuse 推荐 `REBLUR_DIFFUSE`（RELAX 内部 FP16 二阶矩，HDR 天空 L~400 有溢出风险） | `NRD/README.md:13-27,880,940` |
| 宿主职责 | NRD **不发任何 GAPI 调用**；宿主负责 descriptor、barrier、dispatch、shader pipeline、历史纹理分配 | `NRD/README.md:131-138` |
| 着色器 | 构建期由 ShaderMake/DXC 编成 SPIR-V 并**嵌进库**（`InstanceDesc::pipelines[i].computeShaderSPIRV`） | `NRD/Include/NRDDescs.h:436-455`、`NRD/CMakeLists.txt:401-403` |
| Slang | `NRD.hlsli` 显式有 `__SLANG__` 分支，但**未实机验证** NRD 全部 HLSL 能被 Slang 编过 | `NRD/Shaders/NRD.hlsli:136,351` |
| 绑定 | 两个 space：resources=0、CB+samplers=1；binding offset 由构建档给（sampler 0 / CB 2 / UAV 3 / texture 20） | `NRD/Shaders/NRD.hlsli:81-85`、`NRD/CMakeLists.txt:90-94` |
| 历史 | 住在 NRD 的 `PERMANENT_POOL`，由 NRD 中途覆写，**不是**本仓 history 附件 + 帧末 commit | `NRD/Source/Denoisers/Reblur_Diffuse.hpp:19-49,160-198` |
| MV 回写 | REBLUR 的 Temporal stabilization 会**写回 `IN_MV`**；不想要就把 `maxStabilizedFrameNum` 设 0 | `NRD/Source/Denoisers/Reblur_Diffuse.hpp:223` |
| 设备扩展 | `NRD_SUPPORTS_QUAD_INTRINSICS=ON` 时 Vulkan 需要 `VK_KHR_compute_shader_derivatives`；RADV 是否可用**未验** | `NRD/CMakeLists.txt:14` |
| 分辨率 | 没有 resize 能力；改分辨率 = 销毁 instance 重建 | `NRD/README.md:142` |
| 单位 | 喂 NRD 的是**已 demodulate 的出射 radiance**，不是本仓的入射 L | `NRD/README.md:578-589`、`NRD/Shaders/NRD.hlsli:752-763` |

## 2. 当前 à-trous 的实际形态（RGL 源码事实）

- 3 轮 5×5 孔洞核，step 1/2/4；半分辨率；纯逐帧、无 history、无 commit；
- 输入 = `rtgi_fixed`（L）、`rtgi_fixed2`（L²+方差）、depth、gbuffer_normal；
- 输出 = A/B/`rtgi_diffuse`，再由 `rtgi_upsample` 写全分辨率 `rtgi_diffuse_full`；
- 只有入射 L / diffuse，没有 specular、viewZ、normal+roughness 合并图、MV、hitDist、confidence。
- 接线表单一真相源 = `rgl/scene/render_graph.cppm` 的 `kRtgiAtrousStages`；节点体实际吃
  `rtgi_fixed`/`rtgi_fixed2`（`rgl/frame/rtgi_realtime_denoise.cppm:531-541`）。shader 文件头仍写
  `rtgi_accum/accum2`，是过期注释。

## 2.5 FSR / velocity 依赖（为什么 MV 现在还是假 0）

本仓有 **`aa` 三态**（`RuntimeConfig::AaMode`：`off` / `fsr` / `taa`），`velocityField` 是
**派生件**，不是独立配置键：

- `deriveVelocityField`（`rgl/base/runtime_config_impl.cppm`，所有键解析完后调一次）今天有**两条**
  来源：`aa = "fsr"` **或**（`rtgi.enabled && rtgi.denoise_shape`）。旧的 `velocity_field` lua 键已撤并。
- 图侧只在 `runtime.velocityField` 为真时落 `velocity` pass（门在目录：`velocityField` 不置位 =
  该特性不生效 = `compileFeatures` 不落它）；
  装配层 `assembleHdrAoChain` 也只在 `velocityDecorated` 时创建 velocity RT/条目。
- `velocity.frag.slang` 输出「渲染分辨率像素 · prev−cur · y 向下」，消费 scene data 的
  `prevViewProj` / `motion` / 本帧与上一帧内容位移；`fillTaaData` **无条件**填这些字段
  （门关写 0），所以速度场本身不依赖 TAA/FSR 是否开着。
- **FSR 3.1 upscaler 把 motion vectors 当硬要求**（`docs/FSR输入契约.md` / `main_scene.cppm`
  的 FSR 生效判据）；TAA 走自己的 `prevViewProj` 重投影，不读 velocity 图。
- **真 NRD 也把 `IN_MV` 当硬要求**（REBLUR 的重投影与 disocclusion 都吃它），所以
  `rtgi.denoise_shape` 是 velocity 的第二来源；`rtgi.nrd_external` 启用时同一张 motion 图直接进
  NRD 后端。

### 2026-11-11 的 MV / 矩阵修复（这四条不修，NRD 的时域读数不可信）

1. **同帧性 / 图边**：`rtgi_denoise_pack` 在 shader 里读 `velocity`，但图侧最初**没有**这条输入边，
   而 velocity pass 当时被 velocity 装饰插在 tonemap 之前（pack 在 light 之前）⟹ pack
   实际读到的是**上一帧**的速度场，且没有任何 barrier。现已把 `velocity` 声明成 pack 的
   输入边（排最后 = 最新写），并让 velocity 的落图点在图里有 `rtgi_denoise_pack` 时改到
   velocity pass 插在 pack **之前**。变异自检：删除这条边 → `reads 'velocity' before any
   write in the frame`；删除插入点特判 → `velocityIdx + 1 == packIdx` 红。
2. **自旋补偿不再被 `historyValid` 门掉**：`payloadMotion` 原来是
   `(taaMotionCompensation && historyValid) ? spinRatio : I`，而 `aa=off` 时 `historyValid`
   恒 false ⟹ `scene.spin` 在速度场里整段丢失（NRD 把静止表面判成运动）。现在只看
   `taaMotionCompensation`；TAA 在 `historyValid=false` 时本来就输出本帧、不看 motion，所以
   对 TAA 逐位无影响。判据 = `tests/test_taa_cross_frame.cppm` 的「自旋补偿不许被
   historyValid 门掉」。
3. **历史 reset 接上相机跳切**：`DenoiseFrameParams.resetHistory` 原来只在首帧 / resize 重建时
   置真。现在 `taaSystem` 每帧算 `denoiseHistoryValid`（判据与 TAA `historyValid` 同源，但**不看
   `aa` 开关**），经 `FrameDrawList → SceneDataService::DenoiseCameraSnapshot` 传给
   `RtgiDenoiseExternal`；相机跳切 / 首帧 / resize 三种形态都会清 NRD 历史。
4. **CommonSettings 矩阵语义**：`viewToClipMatrix` 之前误传 `proj·view`（world→clip），而
   NRD 契约是**投影**（view→clip，NRD 官方集成示例）；`worldToViewMatrixPrev`
   之前只传 `prevView`，现在传 `prevView · payloadMotion`（当前世界→上一帧 view，复合场景
   自旋与渲染原点差）。两条都喂 NRD 的 `gFrustumPrev` / `mv.z` / `Xprev` 重建；矩阵错时
   2D MV 的屏幕位置仍对，但深度/平面 disocclusion 会系统性错。静态 64 帧重测读数 →
   §0.5「MV/矩阵修复后」表（p99 0.4551→0.449，低频 max 0.5496→0.77，均值 −1.09→−0.79 LSB）。

验证：`just test` **1225/1225、517552 断言**（新增 2 条判据 + 1 条 denoiseHistoryValid 用例）；
`just test-gpu` **72/72、31120**；`just gates` 五绿。带自旋激励的单帧
`just shot ... --set scene:spin_frame_angle=0.003` PASS、errors=0（warnings=1 是既有的
天空亮格/美术灯方向不一致，另加一条 `dynamic_tlas` 关着而场景在动的诊断 WARN 属预期）。
⚠ 这**不是**画质读数：当前 burst 量具没有运动 GT，静态 64 帧那组读数在 spin=off 下
重测过（§0.5 的「MV/矩阵修复后」表）；MV 修复的判据是图边/顺序/门控的机器判据，不是
「拖影降低了多少」。矩阵修正让静态 p99 略降、低频 max 变差，两次读数都如实留在 §0.5。

### 尚未做的 MV 项

- **逐物体运动**：`velocity.frag` 只重建相机 + 场景自旋 + 渲染原点差；实体级动画（`Transform`
  逐帧变化）没有进速度场。这是债-35 的另一半，等实体动画落地后再接（TAA 侧的 3×3 max 移动
  边缘拒绝也同一条前置）。
- **半分辨率 MV 的边界 dilation**：pack 取 2×2 足迹的左上纹素，与 `restir_resolve` 的半分辨率
  信号口径一致；换全分辨率 NRD 或换半分辨率重建口径时再谈 dilation，现在单独做会与
  radiance/guides 的表面归属不一致。
  ⟸ 2026-11-14 补：**消费者"该取哪一格历史"的口径已查明是错的**（`rtgi_denoise_temporal` 的重投影原点按 2×2 **块中心**
  写，而整条生产链按"左上代表纹素"，差 0.5 个全像素），**修过、按判据回退**——单独修它会让
  噪声轴先红（P1 +8.9% / S1 +3.7%），说明这半格错位一直在当免费平滑。坐标链事实、判据两半
  （数值探针 op23 + 源树锚）与整套 patch → §0.5「自研补齐 D」与 §6.1.0.7。
  🔴 **别顺手把 pack 挪到块中心去"对齐"**：那会把 radiance 与它的 guides/velocity 拆成两个世界点，
  而且数值探针看不见（§6.1.0.7 变异 C）。
- **奇数渲染网格下的半↔全换算**：`half = floor(full/2)`（`scaleRtExtent`）⟹「full == 2·half」
  只在偶数档精确，链上所有 2× 假设（`restir_temporal` 的 `floor(uv·halfW)`、`rtgi_upsample` 的
  整数 `downscale`）一起失配，尾部最多差一整个全纹素。要真按 full 归一，得把 `fullW/fullH`
  传进消费者 push（`rtgi_denoise_temporal` 今天只有 halfW/halfH）。
- **2.5D / 世界空间 MV**：NRD 在 `motionVectorScale.z = 0` 时用 `worldToViewPrev` 自算
  `mv.z`，pack 的 `.z` 占位不被读；将来切 2.5D 或世界空间 MV 时才需要真 `mvZ`。

### 接真 MV 的选项

- **A（已落地，2026-11-10 第四刀）把派生关系扩成 `velocityField = aaWantsFsr() || rtgiDenoiseShape`**：
  `deriveVelocityField` 收在 `runtime_config_impl.cppm`（所有键解析完后调一次；`applyAaKey` 不再
  自己写 `velocityField`）。`denoise_shape` 自己
  触发 velocity pass/RT，不经过 FSR、不做升频。`fillTaaData` 已经无条件写 `prevViewProj/motion`，
  所以理论上 `aa=off` 也能出速度；需要实测移动机位与 `aa=off` 的 velocity pass 产物。
  - 门关（`denoise_shape=false`、`aa=off`）仍不建 velocity pass ⟹ 出厂锚不变；
  - `aa=fsr` 原路径不变；`aa=taa` 仍不需要 velocity；
  - pack 的 motion 从假 0 换成 `denoiseMotionVectorUV(vel.xy, fullSize)`；`mvZ` 可继续 0，等
    ping-pong 历史接上后从 `denoise_accum.a`（viewZ）取。
- **B 让 denoise_shape 依赖 `aa=fsr`**：不推荐。FSR 升频会改变整图尺度和细节，NRD 的 p99/W8
  读数会被“升频器”混进来；且默认档不是 FSR。
- **C 单独写一条半分辨率 motion pass**：只服务 NRD，从 TAA 的 `prevViewProj` 在 pack 里现算
  上一帧 UV；工作量比 A 大，只在 A 的 velocity pass 在 `aa=off` 下确实不可用时才走。

### A 的验证清单

1. 门关（默认 `denoise_shape=false`）日志没有 velocity pass、`just shot` PASS —— ✅ 实测；
2. 门开但 `aa=off`：日志出现 velocity pass，pack 映射到 `velocity` 槽 —— ✅ 实测；
   移动机位读数见 §6.1.0.1（通道非零；该量具无 GT，不判“拖影更小”）；
3. `aa=fsr` 原路径 PASS；`aa=taa + denoise_shape` PASS（taa 与 velocity 第一次同时在图里，
   velocity 仍在 taa 之前，当时那条“防御性覆盖”从此可达；该谓词已随 §7 T9c 删除，今天次序由
   目录边承担）—— ✅ 实测；
4. 全 0 的排查未触发：移动机位的 spatialNoise / temporalResidual 明显变化 ⟹ 通道非零。

⚠ **这是一条架构决定，不是顺手改**：`velocityField` 在债-129 S2.5-C 被收成“纯 FSR 派生”，
扩派生关系会新增一个 velocity 消费者；必须用门关/门开两档截图和移动机位读数证明没把
工厂默认路径带脏。

## 2.6 真 NRD 对账表（2026-11-11）

> 这一节回答「我们和标准实现的 NRD 接线到底差多少」。**不要把 §0.5 的四条当成全部**
> ——那四条只是当时随手记下的 NRD adapter 缺口；下面是按标准实现逐项对过的表。
> 对照物 = NRD 官方集成示例与 NRD 自己的头文件；版本 = §0 钉的 submodule（v4.18.0）。

| 特性 | 标准行为 | 本仓当前（文件:行） | 判决 | 状态 / 影响 |
|---|---|---|---|---|
| denoiser 类型 | `REBLUR_DIFFUSE_SPECULAR` | `REBLUR_DIFFUSE_SPECULAR`（nrd_backend_impl.cppm）；两路信号见下 | **已对齐（2026-11-11）** | 高：原先镜面被当漫反射去噪 |
| diffuse/specular 输入 | 两张信号 `IN_DIFF/IN_SPEC_RADIANCE_HITDIST` | `restir_resolve` split 模式写两路 demodulated 信号（`rtgi_fixed` / `rtgi_fixed2.rgb`）；adapter 转两张 YCoCg | **已对齐（2026-11-11）** | 高：原先没有 specular 通道 |
| material demodulation | specular 用 `DemodulateSpecular`，合成时乘回 albedo/specularF0；diffuse 的 `Lambert` 是去 albedo 的 BRDF 因子 | 两路都在 `restir_resolve` 里用**同一个样本的 BRDF** 拆出：diffuseDemod（不含 albedo）/ specularDemod（除 F0）；unpack 用逐像素 albedo/F0 乘回（rtgi_nrd_external_unpack.comp.slang） | **已对齐（2026-11-11；半分辨率 remod 边缘待修）** | 高：原先 NRD 在带 albedo 的域里滤波，颜色被抹灰 |
| hit distance | `REBLUR_FrontEnd_GetNormHitDist` 用真实 diffuse/spec hitT + viewZ + roughness | `restir_resolve` 用被选中 final 样本到接收面的距离 + `denoiseNormHitDist`（`rtgi_denoise_shape.slang`，默认 A=3/B=0.1/C=20）；写 `rtgi_fixed2.a`，两路共用 | **已接（2026-11-11）** | 高：不再用 0.5 占位；specular 的命中距离/跟踪仍需 confidence 才稳 |
| confidence | `enableConfidenceInputs` + `IN_DIFF/SPEC_CONFIDENCE` | `isHistoryConfidenceAvailable=false`（nrd_backend_dispatch.cppm:86）；2026-11-12 空间梯度 v1 尝试被静态读数否决（p99 0.47→2.49、W8 0.55→2.55），未落地 | **scope cut**（需要标准实现的梯度管线——按灯索引跨帧梯度 → 梯度滤波 → confidence pass——或 temporal gradient）。⚠ 自研尾这边 2026-11-14 也试过一版**时域**梯度 confidence，同样被读数否决并回退（§6.1.0.5）；那与本行的 `IN_DIFF/SPEC_CONFIDENCE` 不是同一个消费者，别混；两版**都已回退**，树里没有 confidence | 中：历史响应性靠 NRD 内部 anti-lag |
| history reset | 标准集成示例每帧 `CONTINUE`，由场景/相机/TAA 状态管理历史 | `taaSystem` 每帧算 `denoiseHistoryValid`（首帧 / resize / 相机跳切；**不看 aa 开关**），经 `DenoiseCameraSnapshot` 传给 `RtgiDenoiseExternal`；`resetHistory = firstFrame || !historyValid`（rtgi_nrd_external_impl.cppm）。**同一个位自 2026-11-14 起也喂自研尾**（`RtgiDenoiseTemporal::record` 的 `historyValid` 三条合取，只走 push、不绑描述符） | **已接（第一版 + 自研尾 2026-11-14）** | 低：跳切不再拖影；判据 = 两条尾各一条源树锚（`test_restir_gi.cppm`）+ 自研尾那条运行期诊断行（**尚无跳切图像读数**） |
| hitDist reconstruction | `hitDistanceReconstructionMode = AREA_3X3` | `AREA_3X3`（nrd_backend_dispatch.cppm） | **已对齐（2026-11-11）** | 中：对当前占位/归一化 hitDist 的读数见 §0.5；不改变边缘暗斑 |
| denoising resolution | 标准集成示例的 NRD 输入走渲染分辨率 | pack/adapter/NRD 全部半分辨率；unpack 用全分辨率 albedo remod ⟹ 边缘暗斑。2026-11-12 full-res remod v1/v2（含材质权重）尝试被读数否决（p99.9 3.15→4.78/4.81、暗边缘像素未减少），未落地 | **架构 + scope**（本仓 GI 信号本来就是半分辨率；要全分辨率得改信号链/加 edge-local 判据后重做 full-res NRD） | 高：当前 split/demod 的暗斑即由此而来 |
| denoising range | `1000.0f`（NRD 官方集成示例） | 固定 `1.0e4f`（rtgi_nrd_external_impl.cppm:152） | **参数偏离** | 低：远场景可能提前失效；没有按场景 far 推导 |
| **MV 同帧性 / 图边** | 同一 G-buffer pass 产出 MV | `rtgi_denoise_pack` 的 `velocity` 输入边 + velocity 的落图点在 pack **之前**（`render_graph_feature_compiler_plans.cppm::planVelocity`）；此前无图边、pack 读上一帧速度场 | **已修（2026-11-11）** | 高：相机一动即按旧位移重投影 |
| motion vector 内容 | gbuffer 的逐像素 MV（含动态物体） | `velocity.frag` 的相机运动 + 场景自旋 + 渲染原点差，**无逐物体运动**（`rtgi_denoise_pack.comp.slang` 文件头）；自旋补偿原先被 `historyValid` 门掉，2026-11-11 已修 | **架构/既有债**（债-35 的另一半） | 中：动态物体历史会被错误复用；静态/自旋场景已正确 |
| mvZ | 标准实现的 2D/2.5D 约定 | `kPlaceholderMvZ = 0`（`rtgi_denoise_pack.comp.slang`）；NRD 在 `motionVectorScale.z = 0` 时用 `worldToViewPrev` **自算** `mv.z`，不读 pack 的 `.z` | **等价（当前 2D MV）** | 低：切 2.5D / 世界空间 MV 时才需要真 `mvZ` |
| normal/roughness encoding | `normal*0.5+0.5` + roughness | R10G10B10A2/OCT + LINEAR（rtgi_nrd_adapter.comp.slang:92，nrd_backend_impl.cppm 构造期复核） | **已对齐（build 档不同，语义一致）** | 低；materialID 固定 0（`denoisePackNormalRoughness101010(...,0u)`），无材质分离 |
| viewZ | `primarySurface.viewDepth`（线性视深） | adapter 用 `dot(P − eye, viewForward)`（rtgi_nrd_adapter.comp.slang:71-78） | **已对齐** | — |
| motionVectorScale | 标准集成示例用像素 MV + `1/size` | 本仓 pack 已转 UV，scale = 1（nrd_backend_dispatch.cppm 的 `motionVectorScale`） | **等价（数据域不同）** | — |
| CommonSettings 矩阵语义 | `viewToClipMatrix` = **投影**（view→clip，NRD 官方集成示例）；`worldToViewMatrixPrev` = 上一帧 view | 第一版误传 `proj·view` 到 `viewToClipMatrix`、只传 `prevView` 到 `worldToViewPrev`；2026-11-11 改为 `projUnjittered` 与 `prevView · payloadMotion` | **已修（2026-11-11）** | 高：NRD 的 `gFrustumPrev` / `mv.z` / `Xprev` 重建都吃这两条 |
| camera jitter | `view.GetPixelOffset()`（NRD 官方集成示例） | `ViewProjection::jitterPx`（`fillDenoiseCamera`），单位 = 像素；NRD 的 `gJitter` 也是像素 | **已对齐（符号/单位未实机验）** | 低：aa=off 恒 0；TAA/FSR 档要专门对 |
| quad intrinsics | NRD 默认 `NRD_SUPPORTS_QUAD_INTRINSICS=ON`（NRD `CMakeLists.txt:14`） | 本仓 ON 构建显式设 `OFF`（`CMakeLists.txt` 的 `RGL_NRD` 段） | **设备/构建约束 + scope** | 中：RADV 的 `VK_KHR_compute_shader_derivatives` 未验；影响质量/性能 |
| NRD validation / debug | `enableValidation` 可开（NRD 官方集成示例） | 固定 false（nrd_backend_dispatch.cppm:88） | 诊断缺口 | 低：不判画质，但排查少一层 |

**这张表怎么用**：逐行「scope cut」才是可以按顺序接回来的；「架构」行要先解决它点名的子系统，
不能靠调参。2026-11-11 已把 MV / specular 分离 / demodulation / 归一化 hitDist / AREA_3X3
接上；当前第一优先级变成 **半分辨率 remod 的边缘暗斑**（需要 full-res remod 或 full-res NRD）
与 **confidence**（`IN_DIFF/SPEC_CONFIDENCE`，specular 的时域稳定性靠它）。这两条都不是
`ReblurSettings` 强度能修的。

## 3. 改造顺序

### 第一步：数据契约层（本文件落地）

- `rgl/shaders/rtgi_denoise_shape.slang`：denoise 形状的纯函数单一来源
  （normal+roughness / radiance+hitDist / motion / confidence / demodulation）。
- `tests/shaders/restir_gi_algebra.comp.slang` 新增 op 8..12，GPU 探针直接 import 真模块；
  `tests/test_restir_gi_algebra.cppm` 新增「denoise 形状契约」用例。
- **注意**：这一层是**语义原型**，不是 NRD ABI：R10G10B10A2/OCT、YCoCg、归一化 hitDist、
  `NRD_MaterialFactors` 的 `(1−Fenv)` 都留到真 NRD adapter。

### 第二步：生产 pack/unpack（2026-11-10 落地；⚠ pack 的形态已被第三步改掉）

- `rtgi_denoise_pack`：读 `rtgi_fixed`，写 `rtgi_denoise_radiance = (L.rgb, 0.5)`；`.w` 是**假 hitDist**。
  🔴 **第三步起本行已过时**：pack 现在是**一入四出**（radiance / guides0 / guides1 / motion），
  输入另加 depth / gbuffer_normal / gbuffer_metalrough 三张全分辨率 G-buffer。
- `rtgi_denoise_unpack`：读 `rtgi_diffuse`，逐字节拷贝到 `rtgi_denoise_diffuse`。（**未变**，仍是恒等出口。）
- 中间保留现有三轮 à-trous：m1 换读 ~~`rtgi_denoise_radiance`~~（第三步起 = `rtgi_denoise_accum`），
  m2 仍读 `rtgi_fixed2`；upsample 换读 `rtgi_denoise_diffuse`，输出 `rtgi_diffuse_full` 不变。
- 门 = **bool `rtgi.denoise_shape`**（默认 false，蕴含 `restir`）；enum `rtgi.denoiser` 留到真 NRD
  那一刀再换（现在只有两个档，再加 enum 是过早抽象）。
- 已验：门关/门开同帧截图**逐位相同**（SHA256 `874b2d0a…`）；门关 18 pass/31 附件、
  门开 20 pass/33 附件；`just test` 1207/1207、`just test-gpu` 65/65、`just gates` 五绿。
- **尚未接**：depth/normal/metalrough/velocity 的 guides、真实 hitDist、confidence、MV。
  这些是第三步 RELAX-like 的输入，不是本刀的脚注。

### 第三步：RELAX-like 自研尾（**temporal 已接、空间 kernel 未改**，2026-11-10 第二刀）

- **已接（第二刀）**：`rtgi_denoise_temporal`（最小 RELAX-like 时域累积）进图。
  **已接（第三刀）**：二阶矩也走同一条 EMA，形态 =
  `restir_resolve → rtgi_denoise_pack（一入四出）→ rtgi_denoise_temporal（**三出八入**：accum + accum2 +
  len ← pack 四张 + fixed2 + hist + hist2 + hist_len，第六刀起）→
  rtgi_atrous0/1/2 → rtgi_denoise_unpack → rtgi_upsample → …→ 帧末**三条** commit
  （rtgi_denoise_commit: accum→hist、rtgi_denoise_commit2: accum2→hist2、rtgi_denoise_commit_len: len→hist_len）`。
  à-trous 的 `g_m1` 读 **`rtgi_denoise_accum`**、`g_m2` 读 **`rtgi_denoise_accum2`**（第三刀起两条矩
  同口径），都不再是 `rtgi_fixed` / `rtgi_fixed2`。

#### 第三刀：累积二阶矩（**这是对白墙 p99 反升的修法**，2026-11-10）

- **为什么要有这一刀**（读数，用户机位 64 帧 burst，第二刀之后）：低频 W8 全图 0.726→0.260、
  白墙 0.481→0.169（都变好），但**白墙逐像素 p99 0.789→1.598（变差）**。机制：à-trous 的方差项
  吃 `var = max(0, m2 − m1²)`（`rtgi_atrous.comp.slang`），第二刀只把 m1 换成时域平滑过的 accum、
  m2 仍是瞬时的 `rtgi_fixed2` ⟹ 那个差里混进「本帧 L 相对其时域均值的偏离」这一项，
  大面积低频面（白墙）上被系统性放大。
- **改了什么**：`rtgi_denoise_temporal` 多三个 binding（`g_moments` = 本帧 fixed2、`g_history2` =
  上一帧 accum2、`g_out2` = accum2），在**同一个** `if (depthOk && normalOk)` 块里用**同一个**
  alpha 做 `accum2 = lerp(m2cur, m2hist, 1−alpha)`；图侧多两张附件（accum2 storage + hist2
  history）与一条 `rtgi_denoise_commit2`；à-trous 的 m2 输入名与 m1 由**同一个** `denoiseTail` 选。
- 🔴 **没有**给二阶矩单独立 alpha / 判据 / 阈值 —— 本刀的 alpha、两条 disocclusion 阈值、
  历史语义**一字未动**。理由：拆成两条独立递推之后，「m1 混了几帧」与「m2 混了几帧」是两个
  自由度，p99 的读数就说不清是哪条改的（本仓反复踩的"按下葫芦浮起瓢"）。
- 🔴 **两张历史的换代判据是两枚一起判**（任一代变 → `historyValid = 0`）。只判一枚的话，另一枚
  换代那一帧会把 m1（同帧）与 m2（来自一张已作废的旧图）混进同一个 alpha——同一个病的反向版本。
- ⚠ **第三刀第一版留了两个混淆项，第四刀已消掉**（2026-11-10 同日，读数前必读这段的终态）：
  第一版把 accum2/hist2 按 `rgba16_sfloat` 存（理由"与 denoise 尾其余各张同格式"，当时主 agent 拍板），
  于是同一次 p99 差里掺着两件事：① 门开路径的 m2 比门关路径（直读 rgba32f 的 fixed2）**低一档
  精度**；② fp16 上限 65504 而 accum2 存的是 `L² + var` ⟹ **L > 256 的亮面溢出成 inf**
  （本文件 §1 早记过「RELAX 内部 FP16 二阶矩，HDR 天空 L~400 有溢出风险」，同一条）。
  **第四刀把 accum2/hist2 改回 `kRtgiMomentFormat`（rgba32_sfloat，与源 fixed2 同精度）**，
  两条混淆项一起消失：本场景天空 L~400 ⟹ L² ≈ 1.6e5 > 65504，fp16 装不下，这不是"精度略降"
  而是**直接 inf**。裁决理由与"为什么这条改过两次"写在 `kRtgiDenoiseAccum2Name` 声明处。
  ⟹ 复测 p99 现在**只**归因于「m2 是否累积」一件事。
- **空间 kernel 仍未改**：三轮 5×5 à-trous（step 1/2/4），没换成 RELAX 的 3×3 变半径。
  二阶矩整条链（源 `rtgi_fixed2` → denoise 尾累积副本 accum2/hist2 → à-trous 的 `g_m2`）
  **全程 rgba32_sfloat**，门关与门开在 m2 上只差"是否累积"，不差精度、不差格式。
- 测试：`tests/test_render_graph.cppm` 的 `rtgi.denoise_shape 的门控` 钉「m2 换 accum2 且 fixed2
  **不在**」「temporal 三条输出按名按序」「三条 commit 的三元组配对」「十一张附件**逐行连格式**」
  「每条 commit 源/目的同格式」；`tests/test_compute_bindings.cppm` 钉 temporal 的 11 枚绑定面 +
  「恰好三条写者」「三条历史成对」；`tests/test_restir_gi.cppm` 钉节点体侧的 m2 选图与
  **两侧格式表逐行一致**（跨 TU 的编译期判据写不出来，见下）。
  变异实测（m2 退回 fixed2 / commit2 源写错成 accum / accum2 漏申报 / 装饰器不读格式表 /
  节点体 hist2 格式与图侧漂 / accum2 走错 ensure）**全部红**。
  **画质读数（主 agent 复测，2026-11-10）**：白墙 p99 从只累积 m1 的 **1.598 → 0.418**
  （回到 ≤0.789 的目标内），全图 p99 **2.106 → 0.431**；低频 W8 全图 **0.726 → 0.167**、
  白墙 **0.481 → 0.146**。均值略暗 0.15–0.65 LSB，未定因（history length/confidence/邻域
  clamp 下一刀一起量）。⟹ 第三刀成立：m1/m2 口径不一致就是 p99 反升的根因。
- 🔴 **格式失配是"静默关闭"型失效，不是报错型**（第四刀实测出来的机制，值得单独记）：
  `RenderTargetCache::ensure` 对同名附件的 format 失配走**重建**（waitIdle + generation+1），
  不走错误分支。所以图侧附件表与节点体 `kRtgiDenoiseHistSpecs` 一旦漂了，现场是**每帧**执行器按
  A 建、节点体按 B 重建 ⟹ generation 每帧变 ⟹ 换代判据**恒** `historyValid = 0` ⟹ 时域累积
  **静默关闭**，而画面"能动"、compile 照过、VVL 照静默，唯一痕迹是启动行里的格式列。
  图侧那条 `static_assert`（commit 源/目的同格式）只咬它自己那张表，**跨不了 TU**；
  真正的结构修法是导出附件表让节点体消费，但那要把表搬进已 483/500 代码行的
  `render_graph.cppm`（连续两刀贴线，拆它是独立裁决）。当前用源文本锚两侧各钉一次顶上。
- 🔴 **本门的验收判据随这一刀换了口径**：第一刀那条「不接滤波时逐位不变」在门开态**不再成立**
  （temporal 有跨帧状态，同一份场景跑两遍只有在历史也逐位相同时才逐位相同）。门关仍是**构造性**
  逐位不变（十一张附件不申报、三条 pass 与三条 commit 不插、节点体不注册）。门开的判据 = 统计读数
  （时域方差 / 边缘保持 / 拖影长度），逐位锚只对 **unpack** 与 **pack 的 radiance `.rgb`** 仍成立。
- 🔴 **真数据 / 假数据的逐格边界**（下一刀的判据只能建在「真」那几格上）：
  - **真**：guides0.x = viewZ（`worldFromDepth` + 眼位欧氏距离）、guides0.y = 线性 roughness
    （G-buffer `.g`）、guides1.xyz = 世界法向（`octDecode` 单一来源）。
  - **假 hitDist = 0.5**：radiance `.w`。真命中距离住在 `rtgi_trace` 的命中记录里，本 pass 不追
    射线就拿不到；🔴 也**不许**拿 viewZ 冒充（那是相机到表面的距离，不是表面到命中的距离）。
  - **假 confidence = 1.0**：guides0.z。真 confidence 要「本像素本帧有多少独立样本」这类量
    （trace 的 spp / 方差）。它今天唯一的作用是让 temporal 的 `alpha = clamp(kAlpha·confidence,…)`
    有格可乘 ⟹ **alpha 今天恒等于 0.1**，那条乘法是接口形状，不是已生效的自适应
    （2026-11-14 试过用**时域**梯度替掉它，被读数否决并回退 → §6.1.0.5）。
  - **假 MV = 0**：motion `.xy`。本仓 `velocity` 图只在 `aa=fsr` 时派生存在，把本门绑到 FSR 会
    换掉默认档的验收面 ⟹ 静止机位语义正确、**运动机位会拖影**（已知，不是 bug）。
  - **假 mvZ = 0**：motion `.z`。缺的入参是「上一帧 viewZ」，而那个量就在这条 pass 输出的 `.a`
    里——接成 ping-pong 之后才有真 mvZ。
  - ~~无 history length~~ **已接（第六刀，只改爬坡）**：`alpha = max(alphaBase, 1/n)`，`n` 逐像素
    存在 `rtgi_denoise_len.r` 里 ping-pong，上限 `kMaxHistoryLength = 10`。取 10 是为了让稳态
    （`n` 饱和）时 `1/n` 与 `0.1f` 是**同一个 float** ⟹ 静态长跑读数应当逐位不变；会变的是门刚开
    的前 10 帧、换代帧、去遮挡处（那三处 `n` 重置成 1 ⟹ `alpha = 1` ⟹ 纯本帧）。
    ⚠ 本刀的静态读数**待主 agent 复测**（预期逐位不变；若变了就是本刀写错，不是画质变了）。
  - **无邻域 clamp / 颜色校正**：历史直接混进来，不做"把历史钳进本帧邻域颜色包围盒"那一类
    防拖影后处理。（2026-11-14 试过第一版**逐像素**方差界，被读数否决并回退 → §6.1.0.5。）
  - **上一帧法向未接**：disocclusion 的法向判据两侧都取**当前帧** guides1，只挡"重投影落到了
    另一个面上"，挡不住"表面自己转过去了但位置没变"。阈值刻意取严的 0.9（不是 restir_temporal
    那档 0.6），理由就是一条：近似判据不配松阈值。
- **未改**：空间 kernel 仍是三轮 5×5 à-trous（step 1/2/4），没换成 RELAX 的 3×3 变半径；
  FP32 二阶矩（`rtgi_fixed2`）保留，不引入 NRD 的 FP16 限制。
- 历史用本仓 `history=true` 附件 + 帧末 commit blit（`rtgi_denoise_accum → rtgi_denoise_hist`），
  不与 NRD 的常驻池混用。
- 测试：`tests/test_render_graph.cppm` 的 `rtgi.denoise_shape 的门控` 钉图形态（七张附件、四条
  pass 的下标全序、commit 的源/目的方向、m1=accum 且**不是** radiance）；
  `tests/test_compute_push_layout.cppm` 钉三枚同尺寸 push 的字段名分家。
  **尚未做**：静态/运动两档的统计读数、reset 测试、门关逐位截图锚复测（主 agent 跑）。

### 第四步：真 NRD 接线（vendor + descriptor-set spike 已完成，2026-11-11）

- 用 Slang 编一个 NRD pass（如 `REBLUR_ClassifyTiles`）成 SPIR-V，在 tests gpu 套件 1×1
  dispatch 回读；同时检查 RADV `VK_KHR_compute_shader_derivatives`。
- 检查本仓 `makeMappedCompute` 的 `descriptorSet=0 能否通过 NRD 自定义宏映射到两个 space，
  或需要新增 blob/space 入口。
- 通过才谈 third_party/nrd（尚未入库）与许可；不通过就停在自研 NRD-like。

## 4. 假数据清单（只用于接线/形状验证，不用于画质验收）

> 第二刀（2026-11-10）后的状态列已就地改过一遍——**被实测推翻的旧结论直接删**，不留"旧值 + 更正"
> 双层误导后来者（AGENTS §其他文档` 那条「教训写哪」的纪律）。逐格的机制与"为什么是这个数"
> 以 `rgl/shaders/rtgi_denoise_pack.comp.slang` 文件头那张真/假表为权威，本表只是台账。

| 缺什么 | 假值 | 能接受的原因 | 什么测试会暴露 |
|---|---|---|---|
| ~~MV~~ | **已接真数据**（第四刀：`velocity.frag` 的 prev−cur 像素 ÷ 全分辨率；来源 = `aa=fsr` 或 `rtgi.denoise_shape`） | 只补相机运动 + 场景自旋，**没有逐物体运动**（per-entity 动画 = 债-35 的另一半）；`.w=0` 的像素被 temporal 拒绝混历史 | 有动画/位移的物体仍会拖影 |
| ~~viewZ~~ | **已接真数据**（第二刀：`worldFromDepth` + 眼位欧氏距离，写进 guides0.x） | — | — |
| normal/roughness | **已接真数据**（第二刀：oct 法向 → guides1.xyz；G-buffer `.g` → guides0.y） | — | 开 specular 后金属/玻璃边缘糊（specular 仍未跑） |
| hitDist | 0.5 | 等价于固定空间半径 | 改 0.05/0.95 输出必须变化；不变说明通道没接上 |
| confidence | 1.0 | 等价于暂时关自适应 alpha（temporal 的 `alphaBase` 今天恒 = 0.1）。⚠ 2026-11-14 试过让 temporal **不吃这格**、自己算时域梯度，被读数否决并回退（§6.1.0.5）⟹ 这枚假 1.0 今天仍然被乘；通道本身留给真 NRD 的 `IN_*_CONFIDENCE` | 改 0.1 输出必须变化（锚点随 A2 回退一起删了；重做 A2 时要连锚点一起加回来，见 §6.1.0.5 的变异表） |
| mvZ | 0 | `denoise_hist.a` 里已经有上一帧 viewZ，`mvZ = h.a − viewZ` 今天就算得出来；不接是因为两条 disocclusion 判据还没消费它 | 接消费者时一起换真值 |
| ~~history length~~ | **已接**（第六刀：`alpha = max(alphaBase, 1/n)`，`n` 逐像素 ping-pong，上限 10） | **steady-state 仍 0.1**（`n` 饱和时 `1/n` 与 `0.1f` 同一个 float），只改前 10 帧与去遮挡处 | 门刚开/刚 resize 的前若干帧收敛不可控；`len` 那条 commit 错位 → 图侧「源/目的同格式」static_assert 红 |
| 邻域 clamp | **未接**（2026-11-14 试过"逐像素方差界"第一版，读数 = 噪声变差、拖影读不出，**已回退** → §6.1.0.5） | 那一版的死因是 σ 的口径（fp16 的 m1 与 fp32 的 m2 相减，`max(0,·)` 把一部分真方差抹成 0 ⟹ 盒子塌成一点），**不是**"clamp 这个概念不行" | 遮挡边缘拖影长度不可控；而本轮另一条物证是这台阶跃量具对去噪尾只有 0.3% 的分辨率（先做灵敏判据，再谈接 clamp） |
| 颜色校正（color space correction） | 未接 | 与邻域包围盒同一刀做（两者都要邻域统计） | 低频整体漂移挡不住：逐像素的界**结构上**就挡不住"整块区域一起漂" |
| specular | 不跑 specular 变体 | 没有真 spec 信号，假数据比不喂更坏 | 无（刻意不做） |
| 历史 | **已接**（第二刀：`rtgi_denoise_hist` + 帧末 commit blit + 一枚 generation 换代判据） | — | resize 帧若仍混历史 = 换代判据失效 |

## 5. 风险与未验

1. **NRD 许可**：proprietary；真接库前需要用户明确同意分发条款。
2. **Slang 编 NRD HLSL**：只有 `__SLANG__` 分支，未实机编译。
3. **两个 descriptor space**：RGL 当前写死 `descriptorSet=0`（`rgl/gfx/shader.cppm:142`）。
4. **`VK_KHR_compute_shader_derivatives`**：RADV STRIX_HALO 未验；不可用则 quad intrinsics 关档。
5. **hitT 语义**：NRD 对 ReSTIR 选中样本的 hitT 有“in-lobe/概率性接受”要求
   （`NRD/README.md:521-522`）；本仓 `length(reservoir.position−P)` 是否满足**未验**。
6. **格式词表**：`render_graph_formats.cppm` 只有 15 档；真 NRD 需要 `r16_sfloat` /
   `r10_g10_b10_a2_unorm` 等，要按“格式词表 + captureBpp + 截图通道转换”三处挂号。
7. **MV 回写**：REBLUR stabilization 会写 `IN_MV`，与 FSR/velocity 的现有消费者可能冲突；
   可先设 `maxStabilizedFrameNum=0` 绕过。

## 6. 实测

### 6.1.0 第三刀（2026-11-10，累积二阶矩）

- 图形态（**由 `tests/test_render_graph.cppm` 的 `rtgi.denoise_shape 的门控` 那条用例现测**：
  临时加 MESSAGE 打印、取数后已还原文件）：
  - 门开（`restir=true / denoise_shape=true / spatial=false`）= **23 pass / 40 附件**；
  - 对照档（`restir=true / denoise_shape=false`）= **18 pass / 31 附件**（与第二刀逐字同，
    门关路径没被本刀动过一个字节）；
  - 出厂档（全关）= **14 pass / 20 附件**（同上）。
  ⟹ 本刀差值 = **+1 pass**（`rtgi_denoise_commit2`）、**+2 附件**（accum2 storage + hist2 history）。
- 门禁：`just build` RC=0、`just test` **1208/1208 用例 / 516677 断言**全绿、
  `just checks --strict` RC=0。
- 变异实测（三条，全部红 → 证明新锚不是恒绿）：
  - 图侧 m2 换名退回 `rtgi_fixed2`（模拟"只换 m1 没换 m2"，正是本刀要修的形态）→ 6 条断言红
    （3 轮 à-trous × 正反两条）；
  - `rtgi_denoise_commit2` 的源写错成 `rtgi_denoise_accum`（交叉错位）→ 1 条红，**且 compile 照过**
    （印证了"这种错不响亮，只有按名断言抓得到"）；
  - temporal 漏申报 `rtgi_denoise_accum2` 输出 → 1 条 FATAL 红。
- 🔴 **画质读数待主 agent 复测**（本刀没跑截图）：要看的是白墙逐像素 p99 能否从 1.598 回到
  ≤0.789（第二刀之前的基线），同时低频 W8 保持 ~0.26 不回弹。
  ⚠ 本条原写"复测前先读两条混淆项"——**那两条已被下面的第四刀消掉**，读数现在只归因一件事。

### 6.1.0.0 第四刀（2026-11-10，accum2/hist2 改回 rgba32f）

- **只改格式，不改任何接线**：`rtgi_denoise_accum2` / `rtgi_denoise_hist2` 从 `kRtgiSignalFormat`
  （rgba16_sfloat）改成 `kRtgiMomentFormat`（rgba32_sfloat）= 与它们各自的源 `rtgi_fixed2` /
  累积内容 `L²+var` 同精度。裁决理由：本场景天空 L~400 ⟹ L² ≈ 1.6e5 **超过 fp16 上限 65504**，
  存 fp16 不是"精度降一档"而是**溢出成 inf**；且那样复测 p99 会把「m2 是否累积」与
  「fp16 是否溢出」两件事混进同一个读数。
- **图形态与第三刀逐字同**（现测，同一批临时 MESSAGE 取数后已还原）：门开 **23 pass / 40 附件**、
  对照档 **18 / 31**、出厂档 **14 / 20**。差值 = 0，只有两行的 format 变。
- **连带的结构变化**（不是顺手改的，是这条格式的推论）：
  1. 图侧附件表从「名字数组」变成 `(名字, 格式, 是否历史)` 三元组数组，申报循环体里
     **不再出现任何格式常量**——九张两种格式若还共用一枚常量就是把两种格式藏成一种。
  2. 新增 `static_assert`：**每条 commit 的源与目的必须同格式**（1:1 blit 的前提）。
     实测它真拦得住——把 accum2 改回 signal 后**编译失败**，而不是等到运行期。
  3. à-trous 的 `g_m2` 两档（门关 fixed2 / 门开 accum2）**同格式**了 ⟹ 第三刀那个
     `m2IsMomentFormat` 分叉参数**整个删除**，领槽收成一次 `ensureRtgiDenoiseMomentSlot(…, names.m2)`
     按名参数化。"两档只差名字、不差规格"从此由格式常量相同**保证**，不靠注释。
  4. 新增导出 `ensureRtgiDenoiseMomentSlot`（`ensureRtgiMomentSlot` 的按名薄壳，与
     `ensureRestirStorageSlot` 同型）。不复用后者的理由只有归属：从 NRD 节点体调
     `ensureRestir*` 会让"这张 RT 属于哪条链"在代码里说不清。
- 🔴 **实测出来的机制**（值得单独记，见上面第三刀那节的同名条目）：RT 缓存对同名附件的
  **格式失配是重建、不是报错**（waitIdle + generation+1）。图侧表与节点体表若漂 ⟹ 每帧重建
  ⟹ generation 每帧变 ⟹ 换代判据恒 `historyValid=0` ⟹ **时域累积静默关闭**，画面照动、
  compile 照过、VVL 照静默。跨 TU 的编译期判据写不出来（图侧表住在 `render_graph` 的分区里，
  外部 import 不到），所以两侧各钉一次源文本锚。
- 门禁：`just build` RC=0、`just test` **1208/1208 用例 / 516669 断言**全绿、
  `just checks --strict` RC=0。反射：只改了 shader 注释 ⟹ `just reflect` 后**生成码位级不变**、
  仅清单哈希更新（`git diff --stat rgl/generated/` 与改注释前同一形状）。
- 变异实测（三条新的，全部红）：
  - 图侧 accum2 格式改回 signal → **编译失败**（新 static_assert），测试根本没机会跑；
  - 装饰器不读表（循环里硬编码 signal）→ 2 条格式断言红（accum2 + hist2）；
  - 节点体 hist2 格式与图侧漂 / accum2 走错 ensure（`ensureRtgiAtrousSlot`）→ **各自编译通过**，
    只有新加的源文本锚红。这两条正是"别的判据都够不着"的那个洞。
- 🔴 **画质读数仍待主 agent 复测**（本刀没跑截图、没跑 gates 第五步）。

### 6.1.0.1 第五刀（2026-11-10，真 MV）

- **改了什么**：`velocityField` 的派生从 `applyAaKey` 内一行改成 `deriveVelocityField`
  （`aa=fsr || (rtgi.enabled && denoise_shape)`，所有键解析完后调一次）；pack 的 binding 4 恢复为
  `velocity`（输出顺延到 5..8）；temporal 把 `g_motion.w` 也作为混历史的否决票。
- **门控实测**：默认档 `just shot` PASS、无 velocity pass；`denoise_shape+aa=off` PASS，日志有
  velocity pass 且 pack 映射到 velocity 槽；`aa=taa+denoise_shape` PASS（taa 与 velocity 同时在图里）；
  `aa=fsr+denoise_shape` PASS。门开截图与拆分前**逐位相同**（SHA256 `a1ad5ab1…`）。
- **静态 64 帧 burst（用户机位）**：全图 p99 **0.4311**、W8 **0.1665**、均值 127.833 —— 与
  MV=0 时（0.4312 / 0.1665 / 127.84）一致。静止机位下真 MV = 0，这是**应该**相同。
- **移动机位 `imgqa rtgi-motion`（yaw 0.2°/帧，A/A 两臂逐位相同、G1–G6 全绿）**：

  | 臂 | meanLuma | spatialNoise | temporalResidual | 边缘带 spatial | 边缘带 temporal |
  |---|---:|---:|---:|---:|---:|
  | MV=0（旧） | 79.979 | 1.242 | 2.254 | 14.404 | 15.140 |
  | 真 MV（第四刀） | 78.509 | 2.400 | 4.495 | 27.051 | 33.263 |

  🔴 **解读边界**：该量具**没有 GT、没有画质阈值**，上面的差只证明「motion 通道真的接上了、
  行为变了」。MV=0 的数字更“安静”是因为历史在同像素上反复累积 = 更糊/更滞后，不是更好；
  真 MV 让图像更锐（spatialNoise 上升）、同时去遮挡处更多拒绝历史（residual 上升）。要判
  “拖影是否更短”需要一条专门的 ghosting 判据（静态 GT 同机位、或运动前后边缘位移量），下一刀补。
- `just gates` 五绿；`just test` 1208/1208、516697 断言。
- 已知未接：mvZ（可从 `denoise_hist.a − viewZ` 取）、逐物体运动、history length/confidence/邻域 clamp。

### 6.1.0.3 均值偏暗归因（2026-11-10，只测量、不改代码）

**问题**：门开（`denoise_shape=true`）比门关对照的 64 帧全图均值低约 0.40 LSB（128.237→127.833）。
本刀的裁决是「先量它是不是来自历史拒绝/边缘，再决定接 confidence 还是邻域 clamp」。

**测量与结果**（全部是同一用户机位、start_frame=128、64 帧）：

| 实验 | 读数 | 说明 |
|---|---|---|
| 门关对照（`denoise_shape=false`） | 128.237 | 基线 |
| 门开完整 NRD | 127.833 | −0.404 LSB |
| 门开 + `historyValid=0`（时域只透传） | **128.237** | 与对照一致；p99/W8 也回到 2.106/0.726 |
| 完整 vs 透传逐像素 | **17.864% 像素逐位相同** | 这些是 n=1 的纯透传像素；**100% 的差值都在 EMA 混合像素上** |
| 完整 vs 透传，按控制臂时序 std 分桶 | std 0.5–2 → −0.75；std >2 → −1.24 | 越噪的像素被 EMA 拉得越多 |
| `rtgi_diffuse_full`（tonemap 前）A/B | NRD 开 meanLuma **217.5** vs 关 **213.1** | GI 链尾在显示编码域**没有变暗，反而更亮** |
| 旧 EMA 臂（`restir=false/denoise_shape=false`） | 126.17 | 时域累积在这条管线上普遍把 8-bit 均值往下带 |

**结论**：
1. **不是历史拒绝/边缘**：n=1 的透传像素与消融臂逐位相同，差值全部在 EMA 混合像素上。
2. **不是 pack/unpack/半分辨率往返的能量损失**：`historyValid=0` 回到对照均值，图形态/格式也
   回到对照读数。
3. **不是 denoise 尾独有的问题**：旧 EMA 臂同样偏暗且幅度更大；GI 链尾在 tonemap 前反而略亮。
   ⟹ `−0.404 LSB` 是时域累积在**显示域**（tonemap + 分布）上的效应，不是线性能量损失。
4. **不要用邻域 clamp / confidence 去修这个均值**：那会把“拖影保护”和“自适应权重”两个功能
   变成对显示域均值的假补偿，读数会绿、语义会错。
5. 真正的线性 HDR 能量对账需要 `/readback` 能读 `rtgi_diffuse_full` 的原始 half；当前
   `/readback` 固定 ao/position/normal 三项，这是一个**工具缺口**，不是本尾的缺陷。

**决策**：均值这条线到此收口（不再追“调平”）。下一件真正的质量项是**拖影**。
2026-11-10 复核发现：**ghosting 量具在 TAA 批次已建过**——`imgqa temporal-tail --motion step`
（债-63 的真鬼影量具，平移阶跃 + AUC），FSR 接入时已扩过六臂。不需要新造，直接给同一台仪器
加 NRD 臂（`--denoise`）：N0 = `aa=off + rtgi.restir=true + denoise 关`、N1 = 同上 + `denoise_shape=true`；
两臂共享 ReSTIR 时域历史，AUC 之差归因 NRD。接入与首跑读数 → §6.1.0.4。

在那之前不接邻域 clamp / 可变 spatial 半径——现在有量具了，但仍要先看 N0/N1 的拖影差再决定
（clamp 是修“历史颜色不对”，不是修“历史长度”）。

### 6.1.0.2 第六刀（2026-11-10，逐像素 history length 爬坡）

- **改了什么**（只改爬坡，**不改稳态**）：`rtgi_denoise_temporal` 的 alpha 从
  `clamp(kAlphaScale × confidence, 0.05, 0.25)` 改成 `max(alphaBase, 1/n)`，`n` 逐像素存在
  `rtgi_denoise_len.r` 里 ping-pong（新增 binding 9 `g_historyLen` / 10 `g_outLen`），上限
  `kMaxHistoryLength = 10`。图侧多一张 storage（len）+ 一张 history（hist_len）+ 一条 blit
  （`rtgi_denoise_commit_len`）；节点体 `kRtgiDenoiseHistSpecs` 涨到三条、换代判据涨到**三枚 generation
  一起判**（任一变 = `historyValid=0`）。
- 🔴 **稳态 alpha 与爬坡前是同一个 float**，靠两个数咬出来：`n` 饱和在 10 ⟹ `1/n = 1/10`，
  而 float 的 `1.0f/10.0f` 与字面量 `0.1f`（= `kAlphaScale`）是同一个数 ⟹ `max` 两侧相等。
  取 30 会把稳态拉到 0.0333 = **同时改了稳态**（第二个自由度），所以不取。
  会变的地方只有：门刚开的前 10 帧、换代帧、去遮挡处（那三处 `n` 重置成 1 ⟹ `alpha = 1` ⟹ 纯本帧）。
  ⚠ **实测不是整帧逐位相同**：静态 64 帧 burst 与上一刀逐帧比，**99.91%–99.94% 像素逐位相同**，
  其余像素最多差 6 LSB —— 那些是 `n < 10` 的像素（历史在边缘/法向判据处偶发被拒，n 被重置），
  这正是本刀要改的那部分；不要把它读成"稳态破了"。
- **图形态实测**（由 `tests/test_render_graph.cppm` 的 `rtgi.denoise_shape 的门控` 现测：临时加
  MESSAGE 打印、取数后已还原文件；落盘物 = 该用例里写死的差值断言 `+6 pass / +11 附件`）：
  - 门开（`restir=true / denoise_shape=true / spatial=false`）= **24 pass / 42 附件**（第五刀是 23/40）；
  - 对照档（`restir=true / denoise_shape=false`）= **18 pass / 31 附件**（与第三/四/五刀逐字同）；
  - 门关（两条臂都关）与 `restir=false + denoise_shape=true` = **14 pass / 20 附件**，两者逐字同，
    且 17 个 denoise 名字（6 条 pass + 11 张附件）一个都不在图里。
- **主 agent 复测（2026-11-10）**：
  - 运行期图形态：门开 `attachments=44`、对照档（`restir=true / denoise_shape=false`）= `32`，
    差 **+12** = denoise 尾 11 张 + velocity 1 张（真 MV 那刀）；门关出厂 `attachments=21`。
  - 静态 64 帧 burst（用户机位，start_frame=128）：p99 **0.4310**（上一刀 0.4311）、
    W8 **0.1665**（同）、均值 **127.833**（同）。逐帧像素比：99.91%–99.94% 逐位相同、其余 ≤6 LSB。
  - `just shot` 门开 PASS（errors=0、warnings=1 是既有天空亮格/美术灯方向）；门关 PASS 且
    日志无 velocity/denoise 行。
  - `just test` 1208/1208 / 516752 断言、`just test-gpu` 65/65、`just gates` 五绿。
  - temporal 绑定面 = **11 条**（`g_historyLen`=9 读、`g_outLen`=10 写），三条写者、三条历史。
- **画质读数：本刀未跑**（截图 / burst / `just gates` 第五步归主 agent）。**预期**静态长跑逐位
  不变（上面那条稳态论证），运动/去遮挡处才变——若静态档变了，先怀疑本刀写错，不要读成画质变了。
- 验证：`just build` RC=0（style 0 警告、doc 0 警告）、`just test` **1208/1208**、**516752** 断言
  （第五刀基线 516697，+55 来自本刀新增的按名/按格式/按方向断言）、`just checks --strict` RC=0。
- 已知未接：mvZ（可从 `denoise_hist.a − viewZ` 取）、逐物体运动、真 confidence、邻域 clamp。

### 6.1.0.4 复用阶跃鬼影量具（2026-11-10，`temporal-tail --motion step --denoise`）

**为什么不是新量具**：TAA 批次已建 `temporal-tail --motion step`（`tools/imgqa/temporal_step.cpp`，
债-63），主指标 `AUC = Σ ghost(n)`、掩膜来自 `|A−B∞| > τ` 再腐蚀、每臂三跑（A/B∞/阶跃）；
FSR 接入时已用 `--fsr` 扩过六臂（`temporal_step_fsr.cpp`）。本刀在**同一台仪器**上加
`--denoise` 两臂（`temporal_step_denoise.cpp`），不另写量具。

**两臂**：
- `N0` = `aa=off` + `rtgi.restir=true` + **显式 `rtgi.denoise_shape=false` 与
  `rtgi.denoise_split_tail=false`**（参考臂，共享 ReSTIR 时域历史；⚠ 交付配置自 2026-11-19 起
  `denoise_shape` / `denoise_split_tail` 默认 true，不能再靠"不写键 = 交付原值 false"——那样 N0/N1
  会变成同一条臂，2026-11-20 F2 批实测九个数逐位全同；split 蕴含 shape，两扇门必须一起关）；
- `N1` = 同上 + `rtgi.denoise_shape=true`。
- **两臂都显式关 `rtgi.denoise.wet_spec_filter` / `wet_spec_firefly`**（P4 后置滤波也蕴含
  `denoise_split_tail`；隔离 denoise 尾，不让它混进 A/B）。
两臂唯一差别 = denoise 尾 ⟹ AUC 之差归因 NRD。NRD **没有** TAA 的 `ghost(n)=(1−α)ⁿ` 闭式锚
（整条尾叠了空间滤波与 clamp-to-fast；只有慢历史分量在均匀无钳位 patch 上按 `(1−1/N)^n`
衰减，不能当整条尾的锚；推导 → `docs/nrd_shape_math_review.md` F1），
所以本臂**只出数**，只保留两条量具守卫（不进“谁更好”的判决）。

**首跑（brickfence / 阶跃 0.02 世界单位 / burst 32 / 阶跃后 32 帧；2026-11-10）**：

> ⚠ **2026-11-20 单位口径**：2026-11-18 的相机 ×100 单位归一后，`--step 0.02` 只剩 **1 px**
> 位移、τ/margin 腐蚀后掩膜为空。复现块改用 `--step 0.24`（按 0.02→1 px 线性折算回单位归一前
> ≈12 px，不是扫出来的）。上表是 2026-11-10 的旧单位读数，不能与当前默认混读。

| 臂 | 掩膜 | 分母 | AUC | 可见 AUC | max ghost | 地板 | 收敛态 max 偏离 |
|---|---:|---:|---:|---:|---:|---:|---:|
| N0（ReSTIR，NRD 关） | 10.015% | 0.3178 | 1.877 | 17.013 | 0.2107 | 0.0039 | 0.2202 |
| N1（ReSTIR + NRD） | 10.072% | 0.3185 | 1.916 | 19.256 | **0.1852** | 0.0007 | 0.1526 |

- `ΔAUC = +0.039`（N1/N0 = 1.021）、`max ghost −0.0256`（−12%）、`visAUC +2.243`（+13%）。
  读法：NRD 把**第一帧的峰值**压下去，但**可见尾巴更长**（它的历史窗口 10 帧 > ReSTIR 的 8 帧），
  所以 AUC 略升。**这是读数，不是优劣判决**；要与闪烁/噪声轴合看。
- 量具守卫：`temporal-tail-step-denoise-floor` PASS（地板 0.0039/0.0007 ≤ 各自 20%×ghost(0)）、
  `temporal-tail-step-denoise-stimulus` PASS（N0 max ghost 0.2107 ≥ 0.02，掩膜/分母非零）。
  两条已登记进 `tools/imgqa/data/judgments.lua`（判据总数 161→163，selftest 同步）。

> ⚠ **2026-11-20 当前工具态**：修好 N0 显式关门后，`--step 0.24` 的 N0/N1 两臂能起跑且
> 确实不同（AUC 0.605 vs 0.540、max ghost 0.0265 vs 0.0229），但 **N0 地板守卫红**
> （0.0088 > 0.0053）⟹ 按仪器纪律**本组 N0/N1 数字不许读**，要换更干净的 N0 参考/更大激励
> 再量。F2 的 A0/A1 用的是 **N1 臂**（N1 地板 PASS），不受这条影响。

**复现**：
```bash
build/tools/imgqa/imgqa temporal-tail --motion step --denoise \
  --camera brickfence --step 0.24 --burst 32 --warm 64 --tau 0.05 --margin 8
```

⚠ **已知仪器边界**：这次 TAA/FSR 臂的 `temporal-tail-step-zero` 红了（α=1 零锚 0.065 > 0.02）。
根因是 TAA/FSR 臂走 `restir=false` ⟹ 图里还有 legacy `rtgi_temporal` 的 EMA 历史，阶跃后 GI
本身带鬼影，不是 TAA 的历史。NRD 臂走 `restir=true`，所以不受这条污染，`--denoise` 的退出码只吃
NRD 自己的两条守卫。**若要重新信任 TAA/FSR 的阶跃读数，需要另开一刀处理 legacy `rtgi_temporal`
的历史污染**（不在本刀范围）。

### 6.1.0.5 自研补齐 A 的读数台账（2026-11-14；**两刀都已回退**，本节只留负结果）

🔴 **这一节记的不是现场，是一次失败**：A1（逐像素方差界）与 A2（时域 confidence）的代码、
常量、纯函数与判据**全部还原到 `349006cf`**（`git diff 349006cf --stat` 只剩本文件）。
两刀的死因与下一步的候选在 §0.5「2026-11-14 自研补齐 A」；这里留**怎么量的 + 量到什么 +
判据当时红在哪**，让下一刀不必重铺量具、也不必重验一遍判据是不是恒绿。

**三台量具、三档（改前 → A1 → A1+A2），同一批构建、同一份配置副本**（三档**都已不在树里**）
（`rtgi.restir=true` + `rtgi.restir_spatial=false` + `rtgi.denoise_shape=true`，`aa=off`）。
**别把下面的数与 §0.5 / §6.1.0 的表横向比**：那几档是 2026-11-10/11 的构建，而净室批 1–2 改过
ReSTIR 本体（同一份自研尾配置在本轮改前的全图 p99 就是 **2.7998**，不是当年的 0.431）。
本轮只读**同批改前 vs 改后**。

#### 静态（用户机位 1566×1080，`start_frame=128`，`n=64`；量具 = 构建产物 burst_measure.py，调用式见 §复现命令）

| 臂 | p50 | p90 | p99 | p99.9 | 32×32 块 std **max** | 相邻帧 mean\|Δluma\| | 全帧均值 |
|---|---:|---:|---:|---:|---:|---:|---:|
| 改前 | 0.1174 | 0.4323 | 2.7998 | 9.3006 | 1.2793 | 0.0621 | 125.274 |
| **A1** | 0.1262 | 0.4362 | **3.1525** | **13.2247** | **3.5995** | 0.0716 | 125.235 |
| A1+A2 | **0.2926** | 0.5775 | 3.4039 | 10.4094 | 3.3081 | **0.1164** | 125.454 |

**A1 在静态轴上全线变差**（p99 +12.6%、p99.9 +42%、低频 max ×2.8、相邻帧 +15%），均值基本不动。
A2 更差（p50 再 ×2.3、相邻帧再 +63%）。**这两档当初都回退了**（A2 先、A1 随后由主 agent 按同一批
读数裁决回退）。形状值得记：p50 只 +7% 而尾部/低频炸掉 = "**大面积像素不再累积**"，
不是"少数离群格被裁"——它后面那条 σ 口径的死因就是从这里推出来的（§0.5 那一节）。
落盘：`/tmp/opencode/restir_spike/readings/{a_before_static,a1_static,a2_static}.json`
+ `/tmp/opencode/nrd_a/logs/*_static.log`（含逐帧表），连拍 PNG 在 `build/rgl/doorway_metric/denoise_a/<tag>/`。

#### 运动（`imgqa rtgi-motion --dolly 0.001 --burst 16 --warm 0 --config <denoise 副本>`，六条守卫全绿，A/A 两臂逐字节相同）

| 列 | 改前 | A1 | A1+A2 |
|---|---:|---:|---:|
| **P1** 边缘带 temporalResidual 本底 p50 | 4.6540 | 5.4490 | 5.9803 |
| **P2** 边缘带 max/median | 1.025 | 1.051 | 1.060 |
| 整帧 tr 本底 p50 ｜ max/median | 0.6585 ｜ 1.040 | 0.7710 ｜ 1.107 | 0.8613 ｜ 1.124 |
| **S1** 整帧 spatialNoise（16 帧均值） | 1.0763 | 1.1950 | 1.3120 |
| 边缘带 spatialNoise（16 帧均值） | 11.6115 | 12.9193 | 14.1108 |
| **S2** 边宽 10–90% 中位｜可测条数 | 3.995 px｜53/560 | 3.887 px｜50/560 | 3.519 px｜54/560 |
| meanLuma（16 帧均值） | 48.6291 | 47.3797 | 47.5417 |

**两列并排读**（口径 = `docs/restir_cleanroom_plan.md` 的 §10.10：只看尖峰列会奖励「糊掉的改善」）：P1/S1 同向变差、S2 同向**变锐** ⟹ 变差的那部分不是"糊出来的
改善"被反向抵消，而是**时域累积真的少了**（方差盒把历史拽向本帧）。
`motion_a1final` 与 `motion_a1` 两次读数逐位相同（后者 = A1+A2 一起在场时跑的，前者 = 只还原 A2
之后重跑的，落盘 `/tmp/opencode/nrd_a/logs/{a1,a1final}_motion.log`）
⟹ 本表 A1 那列对应的是"只剩 A1"那份构建，不是三份构建各自的偶然相位。

#### 拖影（`imgqa temporal-tail --motion step --denoise --camera brickfence --burst 32 --warm 64 --tau 0.05 --margin 8`；NRD 两枚守卫全绿）

| 臂 | N0 AUC | N1 AUC | Δ(N1−N0) | N1 max ghost | N1 visAUC | N1 收敛地板 | N1 ghost(n) n=0 / 8 / 24 |
|---|---:|---:|---:|---:|---:|---:|---|
| 改前 | 1.531 | 1.531 | +0.001 | 0.054019 | 17.609 | 0.001372 | 0.054 / 0.048 / 0.047 |
| **A1** | 1.529 | 1.526 | −0.003 | 0.053516 | 17.621 | 0.001381 | 0.054 / 0.048 / 0.047 |
| A1+A2 | 1.530 | 1.507 | −0.023 | 0.052161 | 17.473 | 0.001942 | 0.052 / 0.047 / 0.046 |

🔴 **这一台量具读不出 A1 把拖影变短了**：`Δ(N1−N0)` 从 +0.001 动到 −0.003，而**同一个激励下对照臂
N0 自己跨批复现**就有 1.529–1.531 的散布；ghost(n) 曲线三档都是"几乎不衰减"（0→24 帧只降
13%–20%）。A2 的 −1% 也还在同一量级。**"没有变好"与"量具不敏感"这两种解释分不开**，
这是本轮最该记的一条工具缺口（处置见 §0.5 那一节的"下一步"③）。
落盘：`/tmp/opencode/nrd_a/logs/{before,a1,a2}_step.log`。

#### 三枚锚的现测对（HEAD 构建 vs A1 那版构建，逐位；A1 现已回退）

| 档（`--start-frame 64`） | 改前（`git stash` 后重编的 HEAD 构建） | 改后（当时那份 A1 构建） |
|---|---|---|
| 默认（restir 关 / denoise 关 = 出厂交付档） | `a7f66306a94ffb6e…` | **同一个** `a7f66306a94ffb6e…` |
| `rtgi.restir=true`（denoise_shape 关） | `eb35e367f7de1fc7…` | **同一个** `eb35e367f7de1fc7…` |
| `+ rtgi.restir_spatial=true` | `54ce5bd9e64d16ef…` | **同一个** `54ce5bd9e64d16ef…` |

⚠ 这三枚**都不是**当年 §6.1.0 那批的哈希（净室批 1–2 之后 ReSTIR 臂本来就换了一版），
这里的判据只是"同一台机器、同一批构建、改前 vs 改后逐位相同"。默认档还另外在**四种构建状态 × 六次独立进程**上都复现了同一个哈希
（HEAD 两次、A1、A1+A2、回退 A2 之后两次；PNG = `build/rgl/screenshots/` 下
`base_default64` / `head_default64b` / `a1_default64` / `a2_default64` / `a1final_default64` /
`a1final_default64b` 六张，全部 16 位前缀 `a7f66306a94ffb6e`）。
门开那三档的启动日志里 temporal 行都真出现（§6.1.0.5 上面那些读数不是跑在旧着色器上：
`imgqa` 的"SPV 疑似过期"守卫在本轮拦过两次，拦下后都是先 `just build` 再重跑）。

#### 机器判据与变异实测（**这批判据已随代码一起删除**；重做时可直接照抄，不必再验有效性）

- **op22 GPU 探针**（`tests/shaders/restir_gi_algebra.comp.slang`，直测 `rtgi_denoise_shape.slang`）：
  8 档 / σ 截非负 + 反查格、方差盒两条边、半宽单独交回、σ=0 塌成一点、2 号子模式（回退的
  confidence）按旧摆位喂进来必须恒 0。当时那份构建 `just test-gpu` = 77 用例 / 35317 断言。
  变异实测：半宽写成 `k·σ²` ⟹ `case[5] 方差盒档 2 / slot 2 actual=−7 expected=−3` 红
  → 还原后 529 断言绿（`/tmp/opencode/nrd_a/logs/mutation_probe.log`）。
- **源树锚点**（`tests/test_restir_gi.cppm` 的「denoise 自研尾时域源树契约」，37 断言）：
  钳位先于 lerp、m2 不吃钳位后的历史、`kClipSigma > 0`、A2 那三个名字在产品路径里 0 次、
  `alphaBase` 仍是那条乘假 confidence 的接口式子。变异实测 6 条 →
  `/tmp/opencode/nrd_a/logs/mutation_anchor.log`：
  `kClipSigma=0` 红 1｜`lerp` 改回吃 `h.rgb` 红 2｜m2 跟着钳红 2｜把 confidence 请回来红 3｜
  方差盒写成单侧红 1｜半宽写成 `k·σ²` **不红**（只有探针抓得到 —— 两者互补，缺一个就有洞）。
- A2 在**落地过程中**的阳性证据：A1 状态下这枚锚点曾**红 11 条**（缺 `conf` / 还乘 `g0.z` /
  缺 `kConfK`），A2 接上后转绿，A2 回退后改成钉"不许存在" → `logs/anchor_red_at_A1.log`。
- 变异实测全表（`logs/mutation_anchor.log`，每条变异只跑那一枚用例、不构建，因为锚点读源树文本）：

  | 变异 | 源树锚 | op22 探针 |
  |---|---|---|
  | `kClipSigma = 0`（等价没有 clamp） | **红 1** | — |
  | `lerp` 改回吃未钳的 `h.rgb` | **红 2** | — |
  | 二阶矩那条也吃钳位后的历史 | **红 2** | — |
  | 把已回退的 confidence 请回来 | **红 3** | — |
  | 方差盒写成单侧（只 `min`） | **红 1** | 预期红（当时只跑了源树侧） |
  | 半宽写成 `k·σ²` | **不红**（结构性失明） | **红**：`case[5] slot 2 actual=−7 expected=−3` |

  ⟹ 两批判据互补，缺一个就有洞：文本锚钉"接线次序"，探针钉"算出来的数"。
  这是本轮最耐久的一条产出，虽然那两份测试文件本身已经不在树里。
- **`rtgi_fixed2.a` 的消费面（下一刀的候选要用这个事实）**：写者只有 `restir_resolve`
  （自研尾分支 `g_out2[px] = float4(O*O + var*varScale, 0.0)` → `.a` 恒 0；真 NRD 尾分支写 normHitDist）；
  读者 = `rtgi_denoise_temporal::g_moments`（整条 float4 lerp 进 accum2，今天 `.a` 两边都是 0）与
  `rtgi_atrous::g_m2`（只取 `.rgb`）。把方差塞进 `.a` 技术上通，代价是让这张附件在**三档尾**里
  有三种 `.a` 语义，而"尾相关语义"目前只有注释、没有机器判据。
- **计数只对得上"当时那两份构建"**（回退后都不再是现场）：A1 在场时 `just test` = 1250 用例 /
  520229 断言（比 `349006cf` 多 1 枚源树锚点用例 = 37 条断言），op22 的 8 档在 gpu 套件里。
  **回退后的现场**（本节写完实测）：`just test` **1249/1249、520192 断言**、
  `just test-gpu` **76/76、34788 断言**、`just gates` 五绿、三枚锚见上面那张表。

### 6.1.0.6 自研补齐 B 的读数台账（2026-11-14；**留用**）

口径：`restir=true + restir_spatial=false + denoise_shape=true + sky_nee=true`、`aa=off`；
落盘 `/tmp/opencode/nrd_c/logs/`（同目录的 extract.py 从日志正则取数，不手抄）。before = `46cd4072`
的构建现测，after = 本刀。

**① 静态**（用户机位 1566×1080，`start_frame=128`，`n=64`）

| 列 | before | after | 差 |
|---|---:|---:|---:|
| p50 | 0.1174 | 0.1258 | **+7.2%** |
| p99 | **2.7998** | **2.7955** | −0.15% |
| p99.9 | **9.3006** | **9.2363** | −0.69% |
| 32×32 块 std max | 1.2793 | 1.0802 | **−15.6%** |
| 相邻帧 mean\|Δluma\| | 0.0621 | 0.0656 | **+5.6%** |
| 全帧均值 | 125.274 | 125.278 | +0.004 LSB |

**② 运动**（`imgqa rtgi-motion --dolly 0.001 --burst 16 --warm 0 --attachment rtgi_diffuse_full`）

| 列 | before | after |
|---|---:|---:|
| P1 边缘带 tr 本底 p50 | 4.6540 | 4.6342（−0.4%） |
| P2 max/median | 1.025 | 1.025 |
| S1 整帧 spatialNoise | 1.0763 | 1.0703（−0.6%） |
| S2 边宽中位｜可测 | 3.995 px｜53/560 | 3.996 px｜54/560 |

**③ 门洞推拉**（`imgqa rtgi-dolly --camera doorframe --attachment rtgi_diffuse_full`，七道守卫全 PASS）

| 列 | before | after |
|---|---:|---:|
| 全屏相邻\|Δluma\| mean | 15.2916 | 15.2555 |
| Δ(a) absMean | 0.0197 | 0.0188 |
| 滞后比 p50 | 0.0286 | 0.0285 |
| Δ(b) absMean（\|max\|） | 0.0316（0.0400） | 0.0261（0.0447） |

**④ 门洞阶跃鬼影**（`imgqa temporal-tail --motion step --denoise --camera doorframe`，NRD 两枚守卫全 PASS）

| 跑 | N0 AUC | N1 AUC | Δ(N1−N0) |
|---|---:|---:|---:|
| before | 2.816 | 3.011 | +0.195 |
| after run1 | 2.820 | 2.973 | +0.154 |
| after run2 | 2.817 | 2.963 | +0.146 |
| after_b | — | — | **作废**（`SPV 疑似过期`，未进读数） |

主判据 = 配对 Δ：−21% / −25%；N1 绝对值 −1.26% / −1.60%。**N0 跨批不逐位**（2.824 → 2.816，
±0.4%），只读配对；本刀效应是该地板的 3–4 倍。

**⑤ 门洞闪烁**（`imgqa temporal-flicker --target doorframe`）：两批逐字节相同，闪烁比 0.5235
—— 交付档不在本尾里，这条只当"没漏进交付档"的旁证。

**收尾时抓到的实现缺陷（已修）**：`denoiseYccBoxMerge` 收了 `valid` 参数却没判，天空邻居照样并盒。
证据 = 源树锚 2 条（找不到 `if (valid <= 0.5)`、`return box;` 计数 1≠2）+ 探针 case[5]/case[7]
共 7 条断言（差值恰 0.5 = 天空值）。修复后：`just test` **1250 / 520250**、`just test-gpu`
**78 / 36157**、`just gates` 五绿、三枚锚 ×2 复现（`a7f66306…` / `eb35e367…` / `54ce5bd9…`）。
这条同时充当"判据能红"的实测：删掉 valid 守卫 = 红。

**未验**：其余 15 条变异未跑（`run_mut_probe.sh` 是 8 档 × 2 次重编，耗时长，不是死循环）；
探针只覆盖 dyadic 值；before 只有 1 个样本；`after_b` 已作废。

### 6.1.0.7 自研补齐 D 的读数台账（2026-11-14：重投影半像素对齐；**已落地**）

同一台机器（strixhalo-gentoo / AMD Radeon 8060S）、同一会话**串行**跑完改前/改后/回退三档
（读数跨零点：2026-11-14 23:42 → 11-15 00:37）；
配置 = `rtgi.restir=true + restir_spatial=false + denoise_shape=true + sky_nee=true`、`aa=off`。
日志与脚本：`/tmp/opencode/nrd_mv/`（`/tmp/opencode/nrd_mv/arm.sh` 跑四台、`anchors.sh` 跑锚、`/tmp/opencode/nrd_mv/collect.py` 出
`logs/readings_final.txt`、`/tmp/opencode/nrd_mv/render_tables.py` 出下面这张表——**数字不手抄**，每格都能按
`grep` 回读到原始行）。工装：`/tmp/opencode/nrd_mv/apply_fix.py`（13 处锚点，命中数不符则整批不落盘）+ 同脚本
`--revert`；`mut.sh` + `mut_?.py` 跑四条变异。闭式核算：`/tmp/opencode/nrd_mv/align_calc.py` → `align_calc.out`。

#### 静态 burst_measure（用户机位 1566×1080 · start_frame=128 · n=64）

| 读数 | 改前 | 改后 |
|---|---:|---:|
| p50 | 0.1258 | 0.1258 |
| p90 | 0.4348 | 0.4348 |
| p99 | 2.7955 | 2.7956 |
| p99.9 | 9.2363 | 9.2363 |
| 最坏单像素 std | 45.0801 | 45.0801 |
| 32×32 块 std max | 1.0802 | 1.0802 |
| 相邻帧 mean\|Δluma\| | 0.0656 | 0.0656 |
| 全帧均值 | 125.278 | 125.278 |

#### 运动 rtgi-motion --dolly 0.001 --burst 16 --warm 0 --attachment rtgi_diffuse_full

| 读数（臂 A；臂 B 是同配置的重复臂） | 改前 | 改后 |
|---|---:|---:|
| P1 边缘带 tr 本底 p50 | 4.6342 | 5.0467 |
| P2 max/median | 1.025 | 1.034 |
| 整帧 tr 本底 p50 | 0.6560 | 0.7215 |
| S1 整帧 spatialNoise（16 帧均） | 1.0703 | 1.1095 |
| S1 臂 B（重复臂） | — | — |
| S2 边宽中位 px | 3.996 | 3.996 |
| S2 可测条数 | 54 | 54 |
| P1 臂 B（重复臂） | — | — |
| 守卫 FAIL 数 | 0 | 0 |
| A/A 两臂 changed px（地板 8） | 1 | 3 |
| A/A 两臂 max meanD（地板 0.01） | 0.000012 | 0.000059 |
| A/A 守卫 | PASS | PASS |

#### 门洞推拉 rtgi-dolly --camera doorframe --attachment rtgi_diffuse_full

| 读数 | 改前 | 改后 |
|---|---:|---:|
| 相邻\|Δluma\| mean | 15.2555 | 15.2454 |
| Δ(a) 动态−同档参考 absMean | 0.0188 | 0.0167 |
| 滞后比 p50 | 0.0285 | 0.0287 |
| Δ(b) 进场−出场 absMean | 0.0261 | 0.0264 |
| Δ(b) \|max\| | 0.0447 | 0.0486 |
| 守卫 PASS / FAIL | 10 / 0 | 10 / 0 |

#### 门洞鬼影 temporal-tail --motion step --denoise --camera doorframe（**主判据：配对 Δ**）

| 读数 | 改前 | 改后 |
|---|---:|---:|
| N0 AUC（run1） | 2.820 | 2.820 |
| N1 AUC（run1） | 2.958 | 2.958 |
| Δ(N1−N0)（run1） | 0.138 | 0.139 |
| N1/N0（run1） | 1.049 | 1.049 |
| N0 AUC（run2） | 2.820 | 2.820 |
| N1 AUC（run2） | 2.957 | 2.958 |
| Δ(N1−N0)（run2） | 0.138 | 0.139 |
| N1/N0（run2） | 1.049 | 1.049 |
| N1 max ghost（run2） | 0.133551 | 0.133648 |
| 掩膜占比 %（run2） | 21.132 | 21.132 |
| NRD 守卫 PASS 数（run2） | 2 | 2 |

#### 三枚逐位锚（`just shot --start-frame 64` × 每枚两次独立进程；三档都是 `denoise_shape=false`）

| 锚 | 改前 run a | 改前 run b | 改后 run a | 改后 run b |
|---|---|---|---|---|
| default（期望 `a7f66306a94ffb6e`） | a7f66306a94ffb6e | a7f66306a94ffb6e | a7f66306a94ffb6e | a7f66306a94ffb6e |
| restir（期望 `eb35e367f7de1fc7`） | eb35e367f7de1fc7 | eb35e367f7de1fc7 | eb35e367f7de1fc7 | eb35e367f7de1fc7 |
| spatial（期望 `54ce5bd9e64d16ef`） | 54ce5bd9e64d16ef | 54ce5bd9e64d16ef | 54ce5bd9e64d16ef | 54ce5bd9e64d16ef |

（回退后复现档：`logs/revert_motion.log` 臂 A 的 P1 本底 = **4.6342**、
S2 边宽中位/可测 = 3.996 / 54
⟹ 与改前逐位相同 ⟹ 上面"改后"那一列的差可归因到这一行，不是跨批散布。）

#### 判据与变异实测（四条，全部真红过）

加载机制按 skill `rgl-test-discipline` 的表选：**shader 函数体/常量的变异只重编消费它的 entry 的
SPV**（`restir_gi_algebra.comp.spv`，一次 slangc），不跑 `just reflect`、不重编 C++；源树锚点连
构建都不需要（它读源文件文本）。工装内置：备份用不带 `-p` 的 `cp`、构建 RC≠0 不读输出、
断言探针 SPV 哈希真的变了、**每条还原后重跑基线必须全绿**。

| 变异 | 改哪里 | 设备探针 op23 | 源树锚 | 还原后基线 |
|---|---|---|---|---|
| A | `denoiseHalfSampleUv` 的偏移改回块中心（`0.5 / kDenoiseHalfDownscale` → `0.5`）= M20/M21 | 1 例红 / 29 断言红 | 1 例红 / 2 断言红 | gpu绿 + src绿 |
| B | `denoiseHalfTexelAt` 的 `floor` → `round` = M22 | 1 例红 / 8 断言红 | 1 例红 / 2 断言红 | gpu绿 + src绿 |
| C | **错误修法**：把生产侧挪到块中心（pack `px * 2` → `px * 2 + 1`） | 不适用（探针不 import pack；探针也**不红**=数值判据看不见这种错） | 1 例红 / 1 断言红 | src绿 |
| D | `floor` → 裸 `int2(...)` 向零截断 = M23 | 1 例红 / 2 断言红 | 1 例红 / 1 断言红 | gpu绿 + src绿 |

🔴 **C 是这四条里最有信息量的一条**：把生产侧挪到块中心，数值探针一条都不红（它测的是 shape 层
的两个函数，而 shape 没动），只有源树锚红。也就是说"只看探针"会放过一个把 radiance 与它的
guides/velocity 拆成两个世界点的改法——这正是 ③④ 两条锚存在的理由。
（红点数与还原读数：`logs/mut_*.log`；四条全部还原后基线全绿。）

#### 门禁（最终落地状态实测）

`just reflect` → `just build` → `just test` **1252 例 / 520284 断言**（比落地前 1251/520265
多 1 例 / 19 断言 = 新增的源树锚点）→ `just test-gpu` **78 例 / 36350 断言**（落地前 78/36157；
op23 用例 +876 断言，同时删掉一条**同名同 op22 的重复用例** −683 断言，见下）→ `just gates`
**五绿**（第五步门开冒烟锚 `a7f66306a94ffb6e` 复现）→ `rtgi.restir` / `+spatial` 两锚
`eb35e367f7de1fc7` / `54ce5bd9e64d16ef` 各一次复现。日志 `final_reflect.log` /
`final_build.log` / `final_*`。

🔴 **顺手裁决的重复用例**：`tests/test_restir_gi_algebra.cppm` 里曾有两条**同名同 op22** 的
「NRD 邻域包围盒」用例（B 刀 `7f81c9d5` 带进来的两份副本）。保留带手推字面量自检的那份，
删掉另一份（141 行）；`just test-gpu` 从 79/37033 回到 78/36350。重复用例是测试纪律里
"用例数静默变多"的假象，别按文件行数判断有没有重复——按 `TEST_CASE` 名字数。

#### 这台仪器新记的两条口径（后来人别再拿错基准）

1. **门洞那台的配对 Δ 跨批不可比**：同一份代码（HEAD 的树）本会话测到 0.138 /
   0.138（N1 2.958 / 2.957），而 §0.5「C1/C2」表里记的"改前"是
   0.149 / 0.154（N1 2.969 / 2.971）。N0 只差 0.1%，但 Δ 是两臂之差，±0.4% 的散布落到 Δ 上
   就是 ±8%。**只有同会话的 before/after 能比**；拿别批的 Δ 当基线会把 ±0.01 的抖动读成效应。
2. **同批内重复性极好**：本会话改前两遍的 Δ 相同（0.138 / 0.138），N1 差 0.001
   ⟹ 同批噪声地板 ≲0.001（这也是为什么"改后 0.139"只算持平、不算改善）。
   `rtgi-motion` 的 A/A 自证本会话是 **changed 1 px**（max meanD
   0.000012 LSB，地板 8 px / 0.01 LSB；改后 3 px / 0.000059）⟹ "两臂逐字节相同"
   在本机**不是**保证，别拿它当 0 判据。
3. **改前的四台读数与 §0.5「C1/C2」表逐项相同**（P1 4.6342、S1 1.0703、S2 3.996/54、
   Δ(a) 0.0188、Δ(b) 0.0261、静态 p50/p99/p99.9 =
   0.1258/2.7955/9.2363）⟹ 静态/运动/推拉三台跨批**逐位可复现**，
   只有门洞那台的 Δ 不行（见 1）。

### 6.1.0.8 自研补齐 C′ 的读数台账（2026-11-15：上一帧法向的软权重）

同一台机器（strixhalo-gentoo / AMD Radeon 8060S / RADV STRIX_HALO）、同一会话**串行**；配置 =
`rtgi.restir=true + restir_spatial=false + denoise_shape=true + sky_nee=true`、`aa=off`，配置目录
`/tmp/opencode/nrd_a/cfg_nrd`。`before` = `9403a452` 现测；`plumb` = 只接线的中性档；
`w06` / `w08` = `kNormalSoftLo` 取 0.6 / 0.8。
⚠ 这批读数跑完之前 HEAD 就从 `9403a452` 前进到了 `dd827070`（02:25:37，只改
`.opencode/skills/rgl-test-discipline/SKILL.md`）⟹ 判定办法是
`git diff --stat 9403a452..HEAD -- rgl tests` **为空** = 这批读数绑的还是同一份代码，照旧有效；
同一条检查在别的批次里不成立就得整批作废（构建产物会跟着提交漂）。
工装：`/tmp/opencode/nrd_soft/`（`step1_plumbing.sh` / `step2_soft.sh` / `step3_sweep.sh` 一条命令
走完"落改动 → reflect → build → 测试 → 量具"；`arm.sh` = 四台 + 自证 + **臂头/臂尾 shader mtime
快照对账**，`arm3.sh` = 无 tail 版；`anchors.sh` 三枚×2；`/tmp/opencode/nrd_soft/collect.py` → `logs/readings_final.txt`；
`/tmp/opencode/nrd_soft/apply_soft.py` 16 处锚点批量落盘；`mut.sh` + `mut_m*.py` 四条变异；`ulp_check.out` = 探针期望值的
`python3` 现算出处）。**数字不手抄**：下面的表由 `/tmp/opencode/nrd_soft/collect.py` 从日志直接渲染，
每格可按 `grep -n '<字段>' /tmp/opencode/nrd_soft/logs/<tag>_<量具>.log` 回读原始行。

#### 静态 burst_measure（用户机位 1566×1080 · start_frame=128 · n=64）
| 读数 | before | plumb | w06 | w08 |
|---|---:|---:|---:|---:|
| p50 | 0.1258 | 0.1258 | 0.1303 | 0.1341 |
| p90 | 0.4348 | 0.4348 | 0.4358 | 0.4371 |
| p99 | 2.7955 | 2.7955 | 2.8102 | 2.8269 |
| p99.9 | 9.2363 | 9.2363 | 9.2820 | 9.3054 |
| 最坏单像素 std | 45.0801 | 45.0801 | 44.9928 | 44.9025 |
| 32×32 块 std max | 1.0802 | 1.0802 | 1.0796 | 1.0803 |
| 相邻帧 mean\|Δluma\| | 0.0656 | 0.0656 | 0.0663 | 0.0670 |
| 全帧均值 | 125.278 | 125.278 | 125.264 | 125.266 |

#### 运动 `rtgi-motion --dolly 0.001 --burst 16 --warm 0 --attachment rtgi_diffuse_full`（臂 A）
| 读数 | before | plumb | w06 | w08 |
|---|---:|---:|---:|---:|
| P1 边缘带 tr 本底 p50 | 5.0467 | 5.0466 | 7.4183 | 7.8516 |
| P2 max/median | 1.034 | 1.034 | 1.036 | 1.038 |
| 整帧 tr 本底 p50 | 0.7215 | 0.7215 | 1.0199 | 1.0742 |
| S1 整帧 spatialNoise | 1.1095 | 1.1095 | 1.4986 | 1.5533 |
| S2 边宽中位 px | 3.996 | 4.008 | 3.726 | 3.025 |
| S2 可测条数 | 54 | 54 | 40 | 38 |
| 守卫 FAIL 数 | 0 | 0 | 0 | 0 |
| A/A changed px | 0 | 12 | 0 | 0 |
| A/A max meanD LSB | 0.000002 | 0.000027 | 0.000002 | 0.000028 |
| A/A 守卫 | PASS | FAIL | PASS | PASS |

#### 门洞推拉 `rtgi-dolly --camera doorframe --attachment rtgi_diffuse_full`
| 读数 | before | plumb | w06 | w08 |
|---|---:|---:|---:|---:|
| 相邻\|Δluma\| mean | 15.2454 | 15.2454 | 15.2482 | 15.2551 |
| Δ(a) absMean | 0.0167 | 0.0167 | 0.0168 | 0.0157 |
| 滞后比 p50 | 0.0287 | 0.0287 | 0.0286 | 0.0285 |
| Δ(b) absMean | 0.0264 | 0.0264 | 0.0280 | 0.0259 |
| Δ(b) \|max\| | 0.0486 | 0.0486 | 0.0451 | 0.0429 |
| 守卫 PASS / FAIL | 10 | 10 | 10 | 10 |

> **`plumb` 那一列怎么读**：它那台 `rtgi-motion` 的 **G5 A/A 守卫自己红了**（两臂 16 张 PNG 里
> changed 12 px / max meanD 0.000027 > 地板 8 px / 0.01 LSB，日志原话「守卫红，本批读数不可用」），
> 所以 P1 = 5.0466 **只能当参考值**，不能当"接线不影响画质"的证据。接线那一档的中性证据换成更硬的
> 三条：① **静态 JSON 的 18 个可比字段与 `before` 逐位相同**（float 原值比，不是报表 4 位，
> 落盘 `logs/static_exact_diff.txt`）；② 推拉那台逐项相同；③ 三枚锚各两遍逐位复现 + 门开冒烟
> `errors=0`。🔴 顺带一条仪器事实：本机 `rtgi-motion` 的"两臂逐字节相同"**不是保证**（同构建 A/A
> 也会漂 12 px），拿它当"改动中性"的判据之前要先看这一条。

#### 静态这一栏：`plumb` 逐位不动、两档**都动**（推翻了本刀开工前的假设）

把 `sw_<tag>_static.json` 的 18 个字段与 `before` 比**原值**（不是报表 4 位）：

- `plumb`：逐位相同 **18/18**，不同 0 条（= 接线那一步确实中性）
- `w06`：逐位相同 **5/18**，不同 13 条：`std_p50`、`std_p90`、`std_p99`、`std_p999`、`std_max`…
- `w08`：逐位相同 **5/18**，不同 13 条：`std_p50`、`std_p90`、`std_p99`、`std_p999`、`std_max`…

两档的退化份额与折线斜率 `1/(1−lo)` 成正比 ⟹ 这不是散布，是**同一个 `dot` 缺口被放大**：

| 统计量 | Δ(0.6) | Δ(0.8) | 比值 | 斜率比 |
|---|---:|---:|---:|---:|
| `std_p50` | +0.004426 | +0.008221 | 1.857 | 2.000 |
| `std_p90` | +0.001015 | +0.002288 | 2.253 | 2.000 |
| `std_p99` | +0.014683 | +0.031378 | 2.137 | 2.000 |
| `adj_mean_abs_delta_mean` | +0.000736 | +0.001482 | 2.013 | 2.000 |

把静态稳态 `alpha = 0.1`（`kAlphaScale`，`kMaxHistoryLength = 10` 处饱和 ⟹ 等效窗口 10 帧）当成纯 EMA、用 `std ∝ 1/sqrt(N_eff)` 反解：`lo=0.6` 需要 `normalW ≈ 0.992`、`lo=0.8` 需要 `≈ 0.985` ⟹ 两档独立反解出的 `1 − dot` 都是 **0.003** 量级（相差 ~7%）。

⟹ **静态画面里 `dot(nCur, nPrev)` 并不是 1**（约缺 0.003），而静态**不是**「按构造不动」这一条在本仓的第一次实测。缺口从哪来（八面体编码的归一化误差？`guides1 → hist_nrm` 那条 blit？）**本轮没有直接量具**——要坐实就得把 `dotN` 编码进 debug 视图、统计静态画面里 `normalW < 1` 的份额。落盘：`logs/static_exact_diff.txt`（逐位比对）、`logs/soft_slope_check.txt`（比值与反解）。

顺带一条同向读数：静态那张表的**全帧均值**从 125.278 掉到 125.264（0.6）/ 125.266（0.8），
`plumb` 与 `before` 在这一格相同。时域窗口缩短为什么会带来 0.01 LSB 量级的变暗，本轮没有量具能
归因（候选：混进来的本帧样本占比变了 ⟹ 进 AABB 钳位的分布跟着变），照实记为**未归因**。

#### 门洞鬼影 `temporal-tail --motion step --denoise --camera doorframe`（主判据 = 同批配对 Δ）
| 读数 | before | plumb | w06 | w08 |
|---|---:|---:|---:|---:|
| run1 N0 AUC | 2.824 | — | 2.824 | 2.824 |
| run1 N1 AUC | 2.962 | — | 2.944 | 2.941 |
| run1 **配对 Δ(N1−N0)** | 0.138 | — | 0.120 | 0.117 |
| run1 N1/N0 | 1.049 | — | 1.042 | 1.042 |
| run1 N1 max ghost | 0.134764 | — | 0.128938 | 0.128652 |
| run1 掩膜 % | 21.125 | — | 21.135 | 21.110 |
| run1 NRD 守卫 PASS | 2 | — | 2 | 2 |
| run1 全表 FAIL 数 | 3 | — | 3 | 3 |
| run2 N0 AUC | 2.824 | — | 2.824 | 2.818 |
| run2 N1 AUC | 2.964 | — | 2.943 | 2.927 |
| run2 **配对 Δ(N1−N0)** | 0.140 | — | 0.119 | 0.109 |
| run2 N1/N0 | 1.049 | — | 1.042 | 1.039 |
| run2 N1 max ghost | 0.134608 | — | 0.128801 | 0.127430 |
| run2 掩膜 % | 21.132 | — | 21.124 | 21.125 |
| run2 NRD 守卫 PASS | 2 | — | 2 | 2 |
| run2 全表 FAIL 数 | 3 | — | 3 | 3 |

#### 三枚逐位锚（每枚两遍独立进程；这三档的 `rtgi.denoise_shape` 都是关的）
| 锚 | before | plumb | w06 | w08 |
|---|---|---|---|---|
| default（`a7f66306a94ffb6e`） | a7f66306a94ffb6e/a7f66306a94ffb6e 复现 | a7f66306a94ffb6e/a7f66306a94ffb6e 复现 | a7f66306a94ffb6e/a7f66306a94ffb6e 复现 | a7f66306a94ffb6e/a7f66306a94ffb6e 复现 |
| restir（`eb35e367f7de1fc7`） | eb35e367f7de1fc7/eb35e367f7de1fc7 复现 | eb35e367f7de1fc7/eb35e367f7de1fc7 复现 | eb35e367f7de1fc7/eb35e367f7de1fc7 复现 | eb35e367f7de1fc7/eb35e367f7de1fc7 复现 |
| spatial（`54ce5bd9e64d16ef`） | 54ce5bd9e64d16ef/54ce5bd9e64d16ef 复现 | 54ce5bd9e64d16ef/54ce5bd9e64d16ef 复现 | 54ce5bd9e64d16ef/54ce5bd9e64d16ef 复现 | 54ce5bd9e64d16ef/54ce5bd9e64d16ef 复现 |

#### 变异实测（四条，全部真跑；日志 `logs/mut_*.log`）

加载机制按 skill `rgl-test-discipline` 的表选：**shape 里函数体的变异只重编消费它的 entry 的
SPV**（`restir_gi_algebra.comp.spv`，一次 slangc），不跑 `just reflect`、不重编 C++；**temporal 里
的组合式变异连探针都不需要**（探针 import 不到入口单元），只走源树锚。工装内置：备份用不带 `-p`
的 `cp`、构建 RC≠0 不读测试输出、断言探针 SPV 哈希**真的变了**、**每条还原后重跑基线必须全绿**。

| 变异 | 改哪里 | 设备探针 op24 | 源树锚（本刀那条） | 源树锚（B 刀那条） | 还原后基线 |
|---|---|---|---|---|---|
| M25 | shape：`denoiseNormalSoftWeight` 写成布尔 `dotN >= lo ? 1.0 : 0.0` | **1 例红**（共 1 例）· 断言 7 红 | **1 例红**（共 1 例）· 断言 4 红 | — | 全绿（1 例 / 806 断言） / 全绿（1 例 / 44 断言） |
| M26 | shape：去掉 `denoiseClamp01`（权重可越界） | **1 例红**（共 1 例）· 断言 7 红 | **1 例红**（共 1 例）· 断言 1 红 | — | 全绿（1 例 / 806 断言） / 全绿（1 例 / 44 断言） |
| M27 | temporal：`alphaEff` 改回 `alpha`（算了没人吃） | **不适用**（探针 import 不到入口单元） | **1 例红**（共 1 例）· 断言 2 红 | — | 全绿（1 例 / 44 断言） |
| M28 | temporal：只有 m2 那条 lerp 退回裸 `alpha` | **不适用**（探针 import 不到入口单元） | **1 例红**（共 1 例）· 断言 3 红 | **1 例红**（共 1 例）· 断言 1 红 | 全绿（1 例 / 44 断言） / 全绿（1 例 / 61 断言） |

🔴 **M27 是这四条里最能说明"为什么必须两半都有"的一条**：把 `alphaEff` 的定义式改成 `= alpha`
（= 算了一堆没人吃）之后，**两条 lerp 那两行文本仍然写着 `1.0 - alphaEff`、`normalW` 仍然在算、
合取里仍然没有布尔阈值** ⟹ 这一档只红在"定义式那一行"上（实测 2 条断言红），
数值探针**结构上不可能知道**（temporal 不在探针的 import 闭包里，SPV 根本不变，所以连跑都不用跑）。
反过来 M25 / M26 那两条是探针的主场（各 7 条断言红）。**两半各管一半，缺哪半都留洞**——
与 §6.1.0.7 变异 C 的教训同一条，方向相反（那边是"数值对了但没接线"，这边是"接线在但算错"）。

#### 这台仪器本轮新记的四条口径

1. 🔴 **臂运行期间改 `rgl/shaders/**` = 半条臂**（本轮实测两次，代价是重跑 20 分钟）：imgqa 与
   `just shot` 的 SPV 新鲜度守卫按 `build/rgl/shader_deps.txt` 的**逐 spv 源闭包**比 mtime，所以改
   `rtgi_denoise_shape.slang` 这种"被多个入口 import"的文件会让**其后每一个**引擎启动当场拒跑
   （rc=3），而日志前面几台看着全绿 ⟹ 半条臂静默产生。`arm.sh` 现在臂头臂尾各存一份
   `rgl/shaders` 的 mtime 快照并 `diff`，不一致就 `exit 5` 判这条臂作废 ——
   **守卫只保证"不测旧着色器"，不保证"这条臂是完整的"**，后者要自己钉。
2. 🔴 **测量期间连 `cmake --build build --target rgl_tests` 都不行**：测试目标会把引擎四库
   重编一遍并**连带重链 `build/rgl/rgl`**（`rgl_tests` 链的就是那四库），于是跑到一半的量具
   后半程换成另一份二进制；如果那半份是"混搭态"（例如 C++ 已经有第 4 张历史而 SPV 还没有
   binding 11），引擎在门开档直接抛、整条臂当场死。本轮实测：一次"我只编测试不编引擎"的
   想法就废掉了 `before` 的 tail×2 + 三枚锚。**判据**：测量链与构建链**永不重叠**，
   一条 `run_all.sh` 串行到底。
3. 🔴 **`echo "[...] rc=$?"` 会把失败读成功**（本轮实测：一条红的 `just test` 被打成 `rc=0`，
   于是四条变异白跑一轮）。同一个 word 里的 `$(date +%T)` 先执行，`$?` 拿到的就是 `date` 的状态。
   工装一律改成「先 `local rc=$?` 再 echo」（`step3_fix.sh` / `step5_revert.sh` 已改）。
4. 🔴 **doctest 报「N 例匹配」为 0 时，`rc=0` 不是通过，是没跑**（本轮的第二层假绿）：上条 rc 谎报
   让 `just test` 的两条编译错误没被看见 ⟹ 新用例根本没进二进制 ⟹ `-tc="…软权重…"` 匹配 0 例，
   四条变异全部打印「1330 skipped / rc=0」。`mut.sh` 现在把每条测试调用包成 `run_tc`，
   匹配 0 例直接判废返回 1。**「基线全绿」必须写成「匹配 ≥1 例且 0 失败」**，否则变异工装可以
   永久地什么都不测。
5. ⚠ **测量期间 HEAD 会前进**（本轮实测：`dd827070` 在链跑到第 ④ 步时落库）。只改文档的提交不影响
   读数，但**要现算才知道**：`git diff --stat <本批基线>..HEAD -- rgl tests` 为空 ⟹ 同一份代码；
   非空 ⟹ 这批读数与当前工作树脱钩，重来。顺手一条后果：那枚提交把两条**仓库外**文件的裸名
   （mutate.py / readings.md，都在 `/home/robin/program/RGL-mutboost/mut_boost_spike/`）写进了 skill 的反引号里 ⟹ `just checks --strict` 从此红 3 条
   （反引号指针对账只认仓库内的基名索引），本轮 `just gates` 因此只到 **4/5** ——
   与本刀无关，但下一位跑 gates 的人会被它拦住。

### 6.1.0.9 自研补齐 E 的读数台账（2026-11-15：空间核 5×5×3 固定 step → 3×3 + 逐像素变半径；**已回退**）

口径：`restir=true + restir_spatial=false + denoise_shape=true + sky_nee=true`、`aa=off`，配置目录
`/tmp/opencode/nrd_a/cfg_nrd`；`before` = `88015581` 现测、`after` = 本刀（3×3 + `kAtrousRadiusK=1.0`），
同一会话**串行**同批（04:00–05:14；二进制两份都是 `d754edc65f901057`）。工装在仓库外
/tmp/opencode/nrd_sk/（arm.sh 四台 + tail×2 + 臂头/臂尾 `rgl/shaders` mtime 快照对账、anchors.sh 三枚×2、
collect.py / diff.py 从日志渲染下面全部表格、diag_run.sh = 逐轮 scale 诊断、mut.py + mut_all.sh +
mut_probe2.sh = 变异；落地整份 patch = 同目录 spatial_knife.patch）。**数字不手抄**：每格可按
`grep -n '<字段>' /tmp/opencode/nrd_sk/logs/<tag>_<量具>.log` 回读原始行。

**判决 = 回退**（`rgl/` 与 `tests/` 已 `git checkout` 回 HEAD，`just gates` 五绿、三枚锚 ×2 逐位复现，
`just test` 1252/520284、`just test-gpu` 78/36350 = §6.1.0.7 记的 HEAD 门牌逐字相同）。
**留下的是机理，不是一个失败的 k 值**（见下面「逐轮 scale 诊断」的第 2、3 条）。

#### 这一刀改了什么（两件事，一个旋钮）

| 项 | 改前 | 改后（本刀） |
|---|---|---|
| 核形状 | 5×5 = **25 抽头** × 3 轮 | 3×3 = **9 抽头** × 3 轮 |
| 步长 | 固定 1/2/4（`push.step` 就是步长） | `push.step` = **阶梯基数**；真实步长逐像素 = `denoiseAtrousRadius(基数, σ, grad, k)`，界 1..4 |
| 规则 | — | `step = clamp(round(基数 · k·σ/(grad+eps)), 1, 4)`；σ = `sqrt(dot(var, luma))`（与亮度权重同一个数），grad = `g_prev` 亮度的两 texel 跨度（两轴 max） |
| 权重三项 | `kSigmaDepth=0.001` / `kSigmaNormal=0.05` / `kSigmaLumaK=1.0` / `Eps=0.001` | **一字未改** |
| 绑定 / push 布局 / 轮数 | 6 枚 / 8 槽 / 3 轮 | **不变**（无采样器、无新统计图、取格永远是整数纹素、不会落在两格之间） |

选"噪声 ÷ 结构"而不是 RELAX 那条"深度/法向梯度限幅"的理由（全文见 patch 里 `rtgi_atrous.comp.slang`
文件头那段）：深度项已在权重里付过一次钱；没人管的是**纯亮度边缘**（阴影边界：深度法向连续 ⟹ 三项
权重全不拦）；σ 与 grad 同在亮度域 ⟹ 比值无量纲 ⟹ `k` 有可读含义。`k=1` 当时给的是**先验中性点**：
平坦噪声区 `E|L(x+1)−L(x−1)| = 2σ/√π ≈ 1.128σ` ⟹ `scale ≈ 0.885` ⟹ 三轮逐档回到 1/2/4。
**这个先验被实测否掉了**（见下面诊断表：真实 `scale` 的中位数 ≥4，不是 ≈0.885）。

#### 静态 burst_measure（1566×1080 · start_frame=128 · n=64 · LSB）

| 读数 | before | after（3×3，k=1） |
|---|---:|---:|
| p50 | 0.1258 | 0.3960 (+214.79%) |
| p90 | 0.4348 | 0.8216 (+88.96%) |
| p99 | 2.7955 | 3.1368 (+12.21%) |
| p99.9 | 9.2363 | 8.7301 (-5.48%) |
| 最坏单像素std | 45.0801 | 47.7210 (+5.86%) |
| 块std max | 1.0802 | 1.1395 (+5.49%) |
| 相邻帧mean | 0.0656 | 0.1494 (+127.74%) |
| 全帧均值 | 125.278 | 125.315 (+0.03%) |

#### 运动 `imgqa rtgi-motion --dolly 0.001 --burst 16 --warm 0 --attachment rtgi_diffuse_full`（臂 A）

| 读数 | before | after（3×3，k=1） |
|---|---:|---:|
| A·P1 边缘带tr p50 | 5.0467 | 5.6288 (+11.53%) |
| A·P2 max/median | 1.034 | 1.028 (-0.58%) |
| A·整帧tr p50 | 0.7215 | 0.9273 (+28.52%) |
| A·S1 整帧spN(帧均) | 1.1095 | 1.3723 (+23.69%) |
| A·S2 边宽中位px | 3.996 | 3.277 (-17.99%) |
| A·S2 可测条数 | 54 | 55 (+1.85%) |
| A·逐帧行数 | 32 | 32 (+0.00%) |
| 守卫FAIL数 | 0 | 0 |
| 守卫PASS数 | 14 | 14 (+0.00%) |
| A/A changed px | 0 | 0 |
| A/A max meanD | 0.000000 | 0.000003 |
| A/A 守卫 | PASS | PASS |

#### 门洞推拉 `imgqa rtgi-dolly --camera doorframe --attachment rtgi_diffuse_full`（七道+三道守卫全 PASS）

| 读数 | before | after（3×3，k=1） |
|---|---:|---:|
| Δ(a) absMean | 0.0167 | 0.0162 (-2.99%) |
| 滞后比 p50 | 0.0287 | 0.0512 (+78.40%) |
| Δ(b) absMean | 0.0264 | 0.0251 (-4.92%) |
| 守卫PASS | 10 | 10 (+0.00%) |
| 守卫FAIL | 0 | 0 |

#### 门洞阶跃鬼影 `imgqa temporal-tail --motion step --denoise --camera doorframe`（主判据 = 同批配对 Δ）

| 读数 | before | after（3×3，k=1） |
|---|---:|---:|
| run1 · N0 AUC | 2.824 | 2.810 (-0.50%) |
| run1 · N1 AUC | 2.961 | 2.925 (-1.22%) |
| run1 · Δ(N1−N0) | 0.137 | 0.115 (-16.06%) |
| run1 · N1/N0 | 1.049 | 1.041 (-0.76%) |
| run1 · N1 max ghost | 0.134735 | 0.133757 (-0.73%) |
| run1 · 掩膜% | 21.122 | 20.613 (-2.41%) |
| run1 · NRD守卫PASS | 2 | 2 (+0.00%) |
| run1 · 全表FAIL数 | 3 | 3 (+0.00%) |
| run2 · N0 AUC | 2.817 | 2.821 (+0.14%) |
| run2 · N1 AUC | 2.962 | 2.922 (-1.35%) |
| run2 · Δ(N1−N0) | 0.144 | 0.101 (-29.86%) |
| run2 · N1/N0 | 1.051 | 1.036 (-1.43%) |
| run2 · N1 max ghost | 0.134764 | 0.133773 (-0.74%) |
| run2 · 掩膜% | 21.125 | 20.590 (-2.53%) |
| run2 · NRD守卫PASS | 2 | 2 (+0.00%) |
| run2 · 全表FAIL数 | 3 | 3 (+0.00%) |

**收益侧确实是实的**：边宽 −18.0%（3.996→3.277 px，可测条数 54→55，不是靠"少几条测不到"换来的）、
鬼影配对 Δ −16.1% / −29.9%（同批 N0 地板 ±0.25%）、Δ(a) −3.0%、Δ(b) −4.9%、|max| −11.3%。
**代价侧是全轴开花**：S1 +23.7%、P1 +11.5%、整帧时域残差 +28.5%、静态 p50 ×3.15、相邻帧 ×2.28、
滞后比 p50 ×1.79。判据要求"S1/P1 不许差、静态 p99/p99.9 不许差" ⟹ **不能留**（"至少边宽降了"
不收口，用户口径）。

#### 🔴 逐轮 scale 诊断（回退的**决定性**依据；不是猜 k）

诊断态只把本轮 `scale` 编进 **alpha**（`clamp(scale,0,4)/4`；**rgb 逐字不动** ⟹ 后续轮次的输入仍是
真实滤波结果，round1/round2 的 scale 是在真输入上算的）。导出三张半分辨率附件
`rtgi_atrous_a` / `rtgi_atrous_b` / `rtgi_diffuse` 读 alpha（非天空 125556 像素，天空走早退分支会被
当成 scale=0 污染下尾）。落盘 /tmp/opencode/nrd_sk/logs/diag_scale.out：

| 轮次（基数） | p10 | p25 | p50 | 已饱和到上界（scale ≥4） | 塌到 step=1 的份额 |
|---|---:|---:|---:|---:|---:|
| round0（1） | 1.54 | 3.17 | ≥4.00（alpha 在 4 处截顶） | **68.0%** | 5.2% |
| round1（2） | 2.04 | 4.00 | ≥4.00 | **79.5%** | 1.5% |
| round2（4） | 2.26 | 4.00 | ≥4.00 | **82.2%** | 0.5% |

三条结论，一条比一条硬：

1. **开工前我自己提的「级联锁死」假设不成立**（提出→实测否定）：若 round0 塌小会让后续轮把噪声当
   结构接着塌，则 `scale` 应**逐轮变小**；实测是**逐轮变大**（p10 1.54→2.04→2.26、塌陷份额
   5.2%→1.5%→0.5%）。方向反了。
2. **半径这一维已经没有余量可换**：`k=1` 时 68–82% 的非天空像素在**三轮都**已经顶到上界 4。
   `k` 往上只能动剩下那 18–32%（它们恰是结构处 —— 动了就是把边宽涨回去）；`k` 往下直接减参与抽头
   = 更噪。所以「只调 k 一档」在这条链上**不是尚未尝试的自由度，而是已用尽的自由度**。
3. **真正的约束是每轮抽头数，而且它是闭式的**：à-trous 级联对独立噪声的方差缩减 =
   `∏_r (1/taps_r)`（复合核的 `Σw²`，**与 step 无关** —— step 只决定支撑范围，不决定可平均的独立
   样本数）。于是 5×5×3 → `1/25³`、3×3×3 → `1/9³`，残余 std 的比 = `(25/9)^1.5` = **4.68×**
   = 这条改法的**硬地板**，任何 `k` / 任何变半径规则都换不回来。实测 p50 ×3.15 落在 4.68 之内
   （差的那截 = 边缘停止权重本来就把远 tap 削掉了，所以基线的有效抽头数已低于 25³）——
   与"抽头账"完全自洽，与"半径不够大"不自洽。

⟹ 想同时要「边宽降」和「噪声不抬」，缺的不是半径旋钮，是**抽头数**：要么在同等模糊预算下把
单轮抽头做回来（例如 3×3 但把三轮的 step 拉开成不重叠支撑、或 5×5 的稀疏化变体），要么换一条
不靠"多抽头平均"的降噪路径（remod / full-res 信号链）。这两条都比"调 k"大得多，不是这一把刀能改的东西。

顺带一条与 §6.1.0.5 三条死因**同一病根**的独立证据：诊断量到 `median(k·σ/grad) ≥ 4`（k=1）
⟹ 该链上 **σ 系统性大于邻居间的实际起伏**，与"`sqrt(m2 − m1²)` 量的是**单样本** σ、而
`m1` 自身的残余 ≈ `sqrt(α/(2−α))·σ_s ≈ 0.23σ_s`（α=0.1）"的推导同向。凡拿这枚 σ 当"噪声尺度"
去除以空间量（本刀的半径、A/A′ 的方差界）都会**系统性偏大 ~4 倍**——这格口径值得在任何
"再试一次方差引导"的刀之前先钉死。

#### 判据（本刀造的，随回退一起摘掉；patch 留档在仓库外）

- **源树锚点** `tests/test_restir_gi.cppm` 的用例「denoise 自研尾空间核源树契约」：9 抽头且旧 25 抽头形态禁止回来 /
  步长必须吃 `denoiseAtrousRadius` 且四个实参一个不许少（含产品常数那格）/ 梯度必须读 4 条邻居且钳边 /
  σ 必须由 clamp 后的 `m2 − m1²` 开方 / 界是具名常数且 = 1..4 / 无 `Sample(`、绑定仍 6 枚 /
  权重四项常数一字未改 / 三轮基数仍 1/2/4（读接线表，不在测试侧抄）。47 条断言。
- **设备探针 op25** `tests/test_restir_gi_algebra.cppm` 的用例「NRD à-trous 逐像素变半径」：22 档 case 调
  **产品真函数**（真设备：AMD Radeon 8060S / RADV STRIX_HALO），期望 = 手推整数、逐位判；
  含"同输入不同 K 的对照组"⑦(b)/⑦(c) 与上界/下界/阶梯/单调四组性质断言。1538 条断言。
  期望表的出处与阳性锚点自证 = 仓库外脚本 /tmp/opencode/nrd_sk/op25_expect.py → op25_expect.out
  （纯 stdlib 可重跑；它会自己拒掉"声称能抓某错法却与该错法同值"的失明档 —— 第一版就被它拒了 4 次）。

变异**逐条真跑**（红点 = logs/mutation_spatial.log + logs/mutation_probe_fixed.log）：

| 变异 | 改哪里 | 源树锚点（`just test` 那一条） | 设备探针 op25（真设备） | 还原后基线 |
|---|---|---|---|---|
| M-A | shape：`kAtrousRadiusK = 0.0`（半径恒等于下界 = 退化成固定小核） | **红 2 条**（`k > 0`、`k == 1.0`） | **红 4 条**（①(b) ①(c) ④ ⑧(a)） | 锚点 47/47 绿 · 探针 1538/1538 绿 |
| M-B | atrous：3×3 改回 5×5（25 抽头） | **红 3 条**（① 两条计数 + 反向禁令 `oy<=2`） | 不适用：探针 import 的是 shape，**探针根本编不到核形状**（结构上不会红，见下面那条 🔴） | 锚点 47/47 绿 |
| M-C | shape：删掉 `clamp`（步长无界） | **红 1 条**（"那条式子逐字在场"） | **红 13 条**（②(a) ②(b) ⑥(0.5) ⑥(0) + 性质断言） | 探针 1538/1538 绿 |
| M-D | atrous：σ 不再由两条矩算（去掉方差项） | **红 1 条**（`sqrt(dot(varC, kLumaCoef))` 不在 σ 那行） | 不适用：σ 是探针的**入参**，探针喂不到"产品怎么算 σ" | 锚点 47/47 绿 |
| M-E | atrous：梯度四条取样全改成中心（半径不再看结构） | **红 1 条**（四条取样都不再钳边） | 不适用（同 M-D：梯度也是入参） | 锚点 47/47 绿 |
| M-F | shape：`round` → 裸 `int()` 向零截断 | **红 2 条**（式子在场 + 反向禁令） | **红 10 条**（①(b) ①(c) ④ ⑥(2) ⑥(1) + 阶梯性质那栏） | 探针 1538/1538 绿 |
| M-G | atrous：调用点写死 `1.0`（不吃产品常数 `kAtrousRadiusK`） | **红 2 条**（调用点在场 + 全文恰一处） | 不适用：探针的 ⑧ 档自己引 shape 的常数，看不见**调用点**写死 | 锚点 47/47 绿 |

🔴 **M-B/M-D/M-E/M-G 四条"探针不红"是结构性的、不是漏测**：op25 测的是 shape 里那个纯函数，
σ / grad 是它的入参、核形状与调用点都在入口单元里（探针 import 不到入口单元，与 §6.1.0.8 的
M27、§6.1.0.7 的变异 C 同一个洞）。这四条只能红在源树锚点上——**两半各管一半，缺哪半都留洞**。

工装自己的两条（记下来，别让下一位重踩）：

- 🔴 第一版 mut_all.sh 的 `baseline()` **忘了重编探针 SPV** ⟹ 三条探针变异的"还原后基线"读到
  磁盘上仍是变异那份 SPV，打印出来的失败数与变异态**逐字相同**（4/13/10）——这正是"陈旧产物"
  那一族的新形态（前三种是 `.o`/BMI/SPV 的 mtime，这里是"SPV 是变异的、源已还原"）。
  修法 = 还原后**必须**重编 + 断言 SPV 哈希回到 pristine，见 mut_probe2.sh。
- ⚠ 变异工装**不许**与量具链重叠：mut.py 会短暂改 `rgl/shaders/**`，而 imgqa / `just shot`
  按逐 SPV 源闭包比 mtime ⟹ 臂中途会当场拒跑（本轮实测过一次，代价 = 三枚锚重跑）。

#### 这台仪器本轮新记的三条口径

1. 🔴 **"三枚锚不变"对任何动 à-trous 的刀按构造不可能满足**（本轮实测，不是推测）：出厂
   `denoise_shape=false` 那条路**也在跑 à-trous** —— `appendRtgiDenoiseTail` 的 `else` 分支 =
   `appendRtgiAtrousOnly`（`git:rgl/scene/render_graph_decorate_rtgi.cppm:489`），`rtgi.realtime` 出厂
   `true`（`configs/runtime.lua:375`），本会话 gates 冒烟后的 `build/rgl/logs/gllog.txt` 里
   `rtgi: realtime atrous0/1/2` 三行都在。三枚锚与 `just gates` 第五步的门开锚**是同一枚**
   （`Justfile` 的 `rtgi-gate-on` 硬编码）。所以将来谁要把这刀捡回来：要么按 `Justfile` 自己写的流程换代出厂锚并
   同步 `docs/还债总账.md` 里那条"不许动出厂锚"的硬约束（那是主 agent/用户的决定，不是 worker 的授权面），
   要么把改动**只**接在 `denoise_shape=true` 那条尾上（`RtgiAtrousPush.pad0` 当年就是为"核形状进 push"
   留的格子）。本轮没有擅自动任何锚。
2. 🔴 **测量链 / 构建链 / 变异链三者永不重叠，且"臂头臂尾快照"要覆盖的通道不止 shader**：
   本轮在臂运行期间编辑了 `rgl/frame/rtgi_realtime_denoise.cppm`（没构建 ⟹ 二进制没变 ⟹ 臂的读数
   其实仍然有效），但 `just smoke` 的"二进制早于源"守卫从此**拒跑** `just shot`，把三枚锚挡了两次。
   还有一条同族新坑：`git checkout -- <file>` 会把恢复出来的文件写成**新 mtime** ⟹ 内容已是
   构建所用那份、守卫却认为它更新 ⟹ 照样拒跑；本轮靠把 mtime 改回诚实值才跑通。
3. 🔴 **变异工装的"还原后基线"必须重编被换的那个产物**（探针档）：第一版 mut_all.sh 的
   `baseline()` 只跑测试不重编探针 SPV ⟹ 三条探针变异的基线读到磁盘上仍是变异那份 SPV，
   打印的失败数与变异态**逐字相同**（4/13/10）——这是 skill 记的"陈旧产物"那一族的**新形态**
   （前三代是 `.o`/BMI/mtime，这代是"源已还原而 SPV 还是变异的"）。修法见 mut_probe2.sh：
   还原 → **重编** → 断言 SPV 哈希回到 pristine → 才准读基线。

### 6.1.0.9b 自研补齐 E 的第二把刀（2026-11-15：3×3 抽头 × **5 轮**固定 step；**已回退**）

§6.1.0.9 的结论 3 说"缺的是抽头数"，并把 `∏(1/taps_r)` 当成与 step 无关的闭式账 ⟹ 推论"把 3×3 的
轮数从 3 加到 5 就能付回来"（`9⁵ = 59049 > 25³ = 15625`）。本刀就是把这条推论**单独**测一遍：
只改核形状与轮数，**不碰半径**（`denoiseAtrousRadius` 那条已随上一把刀删掉，源树锚点钉住它不许回来）。

口径：`before` = HEAD `885f6d6e` 现测、`after` = 本刀，同一会话**串行**同批（05:23–07:04）。
工装在仓库外 `/tmp/opencode/nrd_r5/`：`arm_del.sh`（交付档四台）+ `arm_restir.sh`（ReSTIR 臂四台）+
`anchors5.sh`（三枚×2）+ collect5.py（下面全部表格由它从日志渲染，产物
`logs/readings_final.txt` / `.md`）+ land5.py / land5_tests.py（锚点式落盘，锚点数不符整批不落盘）。
**数字不手抄**：每格可 `grep -n '<字段>' /tmp/opencode/nrd_r5/logs/<tag>_<量具>.log` 回读原始行。

#### 这一刀改了什么（只有一个自由度）

| 项 | 改前 | 改后（本刀） |
|---|---|---|
| 核形状 | 5×5 = 25 抽头 | 3×3 = **9 抽头** |
| 轮数 / step | 3 轮，`step = 1/2/4`（支撑 ±7 半纹素） | **5 轮，`step = 1/2/4/8/16`**（支撑 ±31） |
| 轮数的存放处 | `kRtgiAtrousStages`（`render_graph.cppm`，表驱动 = 装饰器 / 节点体 / 装配层三处共用） | **同一张表 3 格 → 5 格**；三处消费者零改动（实测确认） |
| 新增附件 / state | — | `rtgi_atrous_c` / `rtgi_atrous_d`；词表 `kComputePassStates` 25 → 27 条 |
| 权重四项 / 6 枚绑定 / push 布局 / 上采样 / 时域 | — | **一字未改** |

运行期自证（`build/rgl/smoke_run.log`）：五条 pass 齐、步长逐条 = 1/2/4/8/16、存储槽 8299/8301/
8303/8305/8307 **各不相同**（若 C/D 撞到同一枚槽，症状就是"内容错但没人出声"，所以这行必须看）。

#### ReSTIR 臂（判据主档；`--attachment rtgi_diffuse_full`，其余同 §6.1.0.9）

| 读数 | before（5×5×3） | 3×3×**5** 轮 | 3×3×**4** 轮 |
|---|---:|---:|---:|
| 静态 p50 | 0.1258 | 0.1529 (+21.5%) | 0.1438 (+14.3%) |
| 静态 p90 | 0.4348 | 0.6503 (+49.6%) | 0.4651 (+7.0%) |
| 静态 p99 | 2.7955 | 4.2114 (+50.6%) | 3.0429 (+8.8%) |
| 静态 p99.9 | 9.2363 | 11.9271 (+29.1%) | 9.3093 (+0.8%) |
| 块std max | 1.0802 | 2.0176 (+86.8%) | 1.3089 (+21.2%) |
| 相邻帧 mean\|Δ\| | 0.0656 | 0.0808 (+23.2%) | 0.0705 (+7.5%) |
| 运动 P1 边缘带 tr p50 | 5.0467 | 5.3194 (+5.4%) | 5.2118 (+3.3%) |
| 运动 S1 整帧 spN | 1.1095 | 1.2288 (+10.8%) | 1.1733 (+5.8%) |
| 运动 S2 边宽中位 px | 3.996 | 4.139 (+3.6%) | 4.107 (+2.8%) |
| 运动 S2 可测条数 | 54/560 | 62/560 | 59/560 |
| 门洞 Δ(a) absMean | 0.0167 | 0.0171 (+2.4%) | 未测 |
| 门洞 滞后比 p50 | 0.0287 | 0.0304 (+5.9%) | 未测 |
| 门洞 Δ(b) absMean | 0.0264 | 0.0262 (-0.8%) | 未测 |
| 鬼影 run2 Δ(N1−N0) | 0.140 | **0.119 (-15.0%)** | 未测 |
| 鬼影 run1 Δ(N1−N0) | 0.137 | **0.119 (-13.1%)** | 未测 |

**五格全红、唯一改善的是鬼影**（时域那一头小了 15%，方向与"空间滤波参与的进场残差"一致）。
判据要求"P1 / S1 不许比 before 差、S2 不许变差" ⟹ **5 轮不能留**；4 轮同向且更靠近 before
（支撑从 ±31 收回 ±15 就收回一半），但**每一条仍劣于 5×5×3** ⟹ 也不留。4 轮只测了静态 + 运动
（判据失败项已在这两台上定死，省掉 25 分钟的推拉 / 鬼影 / 锚）。

#### 交付档（出厂 `restir=false` + `denoise_shape=false`；自研尾**照跑**，见 §6.1.0.9 那台仪器第 1 条）

| 读数 | before | after（3×3×5 轮） |
|---|---:|---:|
| 静态 p50 / p90 / p99 | 0.0000 / 0.8100 / 2.6979 | 0.0000 / 0.7092 / 2.6514 |
| 静态 p99.9 | 6.4974 | 7.3419 (+13.0%) |
| 块std max / p99 | 2.1281 / 1.2784 | **1.4587 / 0.9642**（−31.5% / −24.6%） |
| 相邻帧 mean\|Δ\| | 0.0634 | 0.0585 (−7.7%) |
| 全帧均值 | 81.112 | 81.126 (+0.02%) |
| 运动 P1 / S1 | 7.4312 / 1.2535 | 7.7142 (+3.8%) / 1.3335 (+6.4%) |
| 运动 S2 边宽中位 px（可测条数） | 2.238（125/560） | 2.194（107/560） |
| 闪烁比 on/off（TAA 口径，旁证） | 0.5235 | 0.5172 |

交付档**不是"明显变差"，但也没换来东西**：低频块状噪声 −31% 很好看，代价是运动 S1 +6.4%、
P1 +3.8% 和 p99.9 +13%（可测条数 125→107 = 更少的剖面能测，不是收益）。两档合起来 = **跷跷板
没有解开，只是换了个位置压**。

#### 🔴 逐级采集 = 回退的决定性依据（`--ladder`，同一台仪器、每面各一跑）

`imgqa rtgi-motion --ladder rtgi_fixed,rtgi_atrous_a,rtgi_atrous_b,rtgi_atrous_c,rtgi_atrous_d,
rtgi_diffuse_full,delivery`（臂 A，16 帧；落盘 `logs/after_ladder.log` → `logs/after_ladder_Aonly.txt`）：

| 采集面 | 整帧 spN | 相对上一级 | 边缘带 spN | 相对上一级 |
|---|---:|---:|---:|---:|
| `rtgi_fixed`（滤波前） | 9.3970 | — | 42.989 | — |
| `rtgi_atrous_a`（step 1） | 2.5917 | **0.2758** | 21.194 | 0.4930 |
| `rtgi_atrous_b`（step 2） | 2.2654 | **0.8741** | 20.782 | 0.9806 |
| `rtgi_atrous_c`（step 4） | 2.2412 | **0.9893** | 20.742 | 0.9981 |
| `rtgi_atrous_d`（step 8） | 2.3274 | **1.0385** | 21.002 | 1.0125 |
| `rtgi_diffuse_full`（上采样后） | 1.2288 | 0.5280 | 12.585 | 0.5992 |

`rtgi_diffuse_full` 那一行与本节主表 S1 = 1.2288 **逐字相同**（同一台仪器的同一面），所以这张表
与主表是同一批、可交叉核对。三条读数说明三件事：

1. **加轮次付不回抽头账**：step 8 那一轮只降 1.1%，step 16 那一轮**反而回噪 3.9%**。级联里
   `∏(1/taps_r)` 的 `taps_r` 必须是**有效**抽头数，而有效抽头数**随 step 塌**：step ≥8 时 3×3 的
   八格邻居绝大多数已经跨轮廓，深度/法向/亮度×方差三项把它们的权重压成 0 ⟹ 归一化加权平均退化成
   "只剩中心" = 恒等映射，剩下的只有钳边（±16 半纹素 = 32 个全像素）与错侧污染带来的小幅变差。
   §6.1.0.9 结论 3 里"与 step 无关"那句只在**没有边缘停止**的级联里成立；本链有 ⟹ **step 与有效
   抽头数强相关**，这条要更正过去。
2. **真正干活的是 step 1/2 两轮**（0.276 × 0.874）。所以 5×5→3×3 少掉的那 16 格恰好在**唯一值钱的两轮**
   里，而加回来的两轮恰好在**不值钱的远端**——这不是"轮数不够"，是**支撑分配**：钱要花在 step 小的
   那一头，而 step 小的那一头一屏之内本来就没多少可平均的独立样本。
3. **上采样自己做了 ≈0.53 的降噪**（2.3274→1.2288），与整条五轮空间级联（0.2758×0.8741×0.9893×1.0385
   ≈ 0.248）在同一量级。想再要降噪，联合双边那一步的权重/半径比"再加两轮远端 à-trous"值钱。

⟹ 这条链上"空间核"这一维的三个自由度**已全部实测过并全部关掉**：变半径（§6.1.0.9）、抽头数
（本刀 ×2 档：5 轮与 4 轮）、以及支撑分配（上面第 2 条）。下一把刀要动就得换机制（remod / 把
信号做到全分辨率 / 直接接真 NRD），不要再在 `taps` 与 `rounds` 两个数上找余量。

#### 三枚逐位锚（每枚两遍；本刀**没有**改任何锚）

| 锚 | before（= 现役） | after（3×3×5 轮） | 回退后 |
|---|---|---|---|
| `default`（= `Justfile` 的 `rtgi-gate-on` 门开那枚） | `a7f66306a94ffb6e` ×2 | `c824f2653d6c3fec` ×2 | `a7f66306a94ffb6e` ×2 |
| `restir` | `eb35e367f7de1fc7` ×2 | `921a0e504c49a67a` ×2 | `eb35e367f7de1fc7` ×2 |
| `spatial` | `54ce5bd9e64d16ef` ×2 | `d558ab94b3358762` ×2 | `54ce5bd9e64d16ef` ×2 |
| 二进制 sha16 | `d754edc65f901057` | `0f92bfd4770da16d` | `d754edc65f901057` |

回退后**二进制哈希与 before 逐字相同** ⟹ 回退是无损的（不是"看起来一样"）；`just test`
1252 用例 / 520284 断言全绿（比 5 轮态少一枚用例 = 本刀新造的那条，随回退一起摘掉），
`just gates` 五绿。整份 5 轮改动（引擎 7 文件 + 测试 3 文件）留档在仓库外
`/tmp/opencode/nrd_r5/knife5.patch`，已在回退后的干净树上 `git apply --check` 验过可原样落回。

#### 判据（本刀造的，随回退一起摘掉；patch 里带着）

- **编译期按字面量钉**：`tests/test_render_graph.cppm` 的 `REQUIRE(kRtgiAtrousStages.size() == 5u)`
  + `stages[0..4].step == 1/2/4/8/16` + 第 3/4 格输出 = `rtgi_atrous_c/d` + 表尾那格输出 =
  `rtgi_diffuse`。**故意不跟着表跑**——跟着表的判据对"把表改回 3 轮"这件事本身失明。
- **源树对账** `tests/test_restir_gi.cppm`「denoise 自研尾空间核源树契约」34 条断言：核两层循环各恰一处
  且 `oy <= 2` 禁止回来 / 接线表 5 格且 C、D 各出现两格 / 词表五条 state 齐且表长 27 /
  `stepS` 那行必须是 `int(push.step)` 且 `.step = 1u..16u` 各恰一次、不许出现 32u /
  `denoiseAtrousRadius`、`atrousLumaSpan` 禁止回来 / 权重四项一字未改 / 无 `Sample(`、绑定仍 6 枚。
  ⚠ 写这类锚点时 `CHECK_MESSAGE` 里流式输出的 `const char*` 会被 doctest 打成**地址**
  （实测 `0x5560...`，日志里读不出是哪一格）⟹ 循环变量声明成 `std::string`；patch 里已改。

变异**逐条真跑**（红点原始行 = 本轮 `logs/`，未单独归档，因为判据本身随回退摘掉了）：

| 变异 | 改哪里 | 结果 |
|---|---|---|
| M-A | `rtgi_atrous.comp.slang`：3×3 改回 5×5 | 源树锚点**红 3 条**（两条计数 + 反向禁令），31/34 通过；还原后 **34/34 绿** |
| M-B | 同上：`stepS = int(push.step)` 写死成 `4` | **红 1 条**（消息把那一行原文打出来）；还原后 **34/34 绿** |
| M-C | `render_graph.cppm`：接线表 5 格 → 4 格（= 4 轮档，测试**不动**） | 重编测试后 **5 条用例红**（`REQUIRE(a4 != passes.size())` FATAL / 三处 `kRtgiAtrous4PassName` 下标 / 源树锚点 ②）。⚠ 该用例里 `REQUIRE(size() == 5u)` 那条**没跑到**——同一个用例更早的 FATAL 已把它截断，所以"编译期字面量钉住轮数"这一条本轮只算**设计成立、未单独取到红点** |

#### 这台仪器本轮新记的两条口径

1. 🔴 **ReSTIR 臂的 `G5 A/A 确定性` 地板（8 px）比这台机器上该臂的真实抖动窄**。同一构建、同一配置
   连跑四次 `rtgi-motion`：`changed px` = 28 / 14 / 0 / 44（before 那台 3、4 轮那次 0、交付档
   before/after 都是 1）。imgqa 自己会判"守卫红，本批读数不可用"，所以本刀的 ReSTIR 运动读数在
   口径上带这条旗。**但读数本身是稳的**：那四次里 S1 恒 = 1.2288、S2 中位恒 = 4.139、
   P1 = 5.3194/5.3195 ⟹ 差异只落在"稀有单像素 >1 LSB"那一族，量级 `max meanD 1.5e-4 LSB`。
   要不要把地板重标定（或按臂分档）= 主 agent 的决定，本轮没动 `tools/imgqa`。
2. ⚠ **逐级采集（`--ladder`）的边宽列在半分辨率附件上整列不给数**（窗口按 1280×720 标定，
   640×360 上"列 712"不是同一条边，工具拒绝按比例缩放），只有 `rtgi_diffuse_full` 与
   `delivery` 两行有边宽。所以逐级这张表能读噪声、读不了"哪一轮开始糊"——要读那一格得先把
   窗口标定做成按采集面尺寸给参数。

### 6.1.0.10 自研补齐 F 的读数台账（2026-11-15：σ 换成**空间滤过的方差**；**已回退**）

§6.1.0.9 / §6.1.0.9b 把空间核的三个自由度（核形 / 半径 / 轮数）实测关完之后，本刀**换机制**：
按 SVGF 的做法，**方差先空间滤波、再当边缘权重**。此前喂给 σ_l 的一直是逐像素 `m2 − m1²` 的
**反解**，而那次减法吃的是 **fp16 一阶矩**的舍入误差（`restir_resolve` 文件头 ⚠精度口径：`O≈1`
时约 1e-3，与 à-trous 的 `kSigmaLumaEps` 同量级），加上它本来就是**单样本**的散布 ⟹ 这个估计量
自己就逐格乱跳，而 σ_l 由它开 ⟹ "敢不敢混邻居"这件事自己在抖。A / A′ 两刀把死因写成"σ 的定义"
（§0.5 那两节），本刀就是把那个定义换成**邻域统计**。

**只回答一个问题：σ 换成空间滤过的方差之后，S1（整帧残余噪声）与 S2（边宽）能不能同向改善。**
不动核形（5×5）、不动轮数（3）与 step（1/2/4）、不动四项权重阈值、不动 alpha / 窗长、不动时域。

口径：`restir=true + restir_spatial=false + denoise_shape=true + sky_nee=true`、`aa=off`，配置目录
`/tmp/opencode/nrd_a/cfg_nrd`；`before` = `5ba0cad2` **本轮现测**（二进制 `d754edc65f901057`）、
`after` = 本刀（`8ff929e825881e2c`），同一会话**串行**同批（07:27–08:25）；另有一档
**对照 C1**（σ² 仍读 `.a`、但半径 0 = 不空间平均）用来分开"换口径"与"做平均"两件事。
工装在仓库外 `/tmp/opencode/nrd_vf/`（下面除首条外都相对该目录）：

- `arm_restir.sh`（ReSTIR 臂四台，tail 两遍）｜`arm_del.sh`（交付档：锚 ×2 + 静态 + 运动 + 闪烁）｜
  `anchors.sh`（三枚 ×2）｜`ctl_arm.sh`（对照臂 C1）｜`segA.sh` / `segB.sh`（还原 → 散布 → gates →
  M2 → 回退 → 复验）｜`spv_fingerprint.sh`（SPV 逐位指纹）｜`knife_vf.patch`（**整份改动留档**，622 行）
- `/tmp/opencode/nrd_vf/collect_vf.py` + `/tmp/opencode/nrd_vf/judge.py`：读数与判据线
  → `logs/readings_*.{txt,md}`、`logs/judge.txt`；`/tmp/opencode/nrd_vf/gen_doc_tables4.py` =
  下面表体（全部从日志 grep，不手抄）
- `/tmp/opencode/nrd_vf/land.py` + `/tmp/opencode/nrd_vf/land_tests.py`：锚点式落盘（19 条锚点 / 6 文件）
- `/tmp/opencode/nrd_vf/ctl1.py` + `/tmp/opencode/nrd_vf/ctl_switch.py`：对照档开关——`.slang` 改动
  连 `just reflect` 一起走，并按快照逐字节还原 `rgl/generated`
- `/tmp/opencode/nrd_vf/synctest.py`（落地前用 slangc 在沙箱里编三份 shader）+
  `/tmp/opencode/nrd_vf/anchors_selfcheck.py`（落地前把 49 条源树断言逐条预跑）
- `/tmp/opencode/nrd_vf/mut_vf.py` + `mut_shader.sh`：变异与对照档逐条真跑

**数字不手抄**：每格可 `grep -n '<字段>' /tmp/opencode/nrd_vf/logs/<tag>_<量具>.log` 回读原始行
（`<tag>` ∈ `before` / `after` / `ctl`；统计读数在**工具 stdout**，各目录下的 `burst.log` 是引擎日志）。

**跨批确定性**：本轮 `before` 的静态七数与运动三量、门洞推拉三格与 §6.1.0.9 / §6.1.0.9b 的
before 列**逐字相同**（都是 HEAD `5ba0cad2` 那一份源）⟹ 这三台量具跨批可比；门洞鬼影那台的 N0/N1
绝对值跨批仍带 ±0.4% 抖动（`2.822 / 2.817` vs 上一代的 `2.824 / 2.817`）⟹ 照旧**只读同批配对
Δ(N1−N0)**。（"同源码 = 同产物"这件事只在**回退重编**那一步被逐位验过，见下面「逐位指纹」那节：
HEAD 源两次编译的 `rgl` 与 atrous SPV 哈希逐位相同；`before` 批本身没有单独记 SPV 哈希。）

#### 这一刀改了什么（只有一个自由度：σ² 的**输入**）

| 项 | 改前 | 改后（本刀） |
|---|---|---|
| `restir_resolve` 自研尾的 `g_out2.a` | 恒 `0.0` | `var * varScale`——**与加进 `.rgb` 的那一项同一个表达式**（逐位同） |
| à-trous 的 σ² | 只有 `max(0, m2 − m1²)` 一条 | 加一条**按门的分支**：`push.varFilterOn = 1` ⟹ `g_m2.a` 的 **3×3 邻域平均**（半径具名 `kVarRadius = 1`）；`= 0` ⟹ 旧式子**逐字不动** |
| 有效格 | — | 天空邻居（`d >= kFarDepth`，与主函数早退**同一个数**）**不并入**，分母 = 有效格计数；全无效 ⟹ 回退本像素（今天结构性走不到的除零闸门） |
| 门 | — | `RtgiAtrous::varFilterOn = denoiseShape`（**不是第二枚配置键**）；交付档 / legacy 尾 = 0 |
| `RtgiAtrousPush` 第 5 格（@20） | `pad0`（保留） | `varFilterOn`（改名由反射生成物承载，`tests/test_compute_push_layout.cppm` 那条按名 offsetof 是唯一被机器盯住的地方） |
| 核形状 / 步长 / 轮数 / 四项权重阈值 / `upsample` / `pack` / `temporal` 的行为 / `resolve` 其它通道 | 5×5、`step = 1/2/4`、3 轮、`0.001 / 0.05 / 1.0 / 0.001` | **一字未改**（`temporal` 侧只改两条**注释**：`.a` 不再是 0 —— 非注释行 94 → 94、差集为空） |

🔴 **门为什么只准开在 denoise_shape 尾**：`rtgi_fixed2.a` 从此是**按尾变的三种语义**（自研 denoise 尾 =
方差 / 真 NRD 尾 = `normHitDist` / 交付档与 legacy 尾 = **恒 0**，写者 `rtgi_history_fix`）。在那里
打开它 = 全体像素 σ_l 塌到 eps = `restir_resolve` 文件头那条**实测过**的火点病（var=0 不是"更敢混"
而是**几乎不混**）。这条有读数，不是推测：M2 变异（门写死 `1u`）下出厂锚**当场改掉**（`a7f66306…` →
`23e7d5d3…`），交付档静态的 p99 从 `2.6979` 涨到 `10.4695`——见下面「M2 为什么不能只钉源码」那一节。

⚠ **归因口径（读表前先记住）**：denoise_shape 尾的 à-trous 读的是 `rtgi_denoise_accum2.a`，而那张图由
`rtgi_denoise_temporal` 的"**整条 `float4` 一起 lerp**"写 ⟹ `.a` 已是方差的**时域 EMA**（本刀没给它另开
第二条递推，锚点 ⑥ 钉着那条 lerp）。所以本刀的读数 = "空间 3×3" 与"它顺路吃到的时域平滑"合起来；
**"换口径"与"做平均"这两件事由对照档 C1（半径 0）分开**。

#### 量具先自证：门到底开在谁身上（不靠读代码下结论）

节点体的构造日志本轮多打了一格「σ² 来源 =」，于是"这一跑用的是哪条 σ"成了**运行期**事实：

| 档 | 引擎启动日志里的 à-trous 行 | 落盘物 |
|---|---|---|
| ReSTIR 臂（denoise_shape 开） | `m2 rtgi_denoise_accum2` … `σ² 来源 = g_m2.a 的 3×3 平均` | `build/rgl/doorway_metric/denoise_vf/vf_after_restir_static/burst.log` |
| 交付档（legacy 尾） | `m2 rtgi_fixed2` … `σ² 来源 = max(0, m2 − m1²)` | `build/rgl/doorway_metric/denoise_vf/vf_after_del_static/burst.log` |

⚠ 这一行日志是**本刀新加的** ⟹ 回退之后它就没有了（实测：`vf_reverted_del_static_r3/burst.log` 里
`σ² 来源` 出现 0 次，那行仍写"方差引导边缘停止，本 pass 自身纯逐帧无历史"）。
所以这条运行期自证只在"改动在场"的构建上可用；要复现它得先 `git apply knife_vf.patch`。

⚠ **这行日志按门（`varFilterOn`）打文案，不编码半径** ⟹ 对照档 C1（半径 0）打出来的**还是**
`g_m2.a 的 3×3 平均`（实测：`logs/ctl_arm.out` 末行）。读 C1 那批时别拿这句话当"平均开了"的证据。
下一刀若还要用这行日志自证，得把半径写进文案。

四份 `just shot` 锚日志（`logs/shot_after_*.log`）里 `[error]` 与 VVL 行数都是 0。
三台运动学量具的仪器守卫在两批里 PASS/FAIL 计数**逐行同种类**：`rtgi-motion` 14 PASS / 0 FAIL、
`rtgi-dolly` 10 PASS / 0 FAIL、`temporal-tail` 4 PASS / **3 FAIL**——那 3 条 FAIL 是这台量具的
**常驻现状行**（`step-zero` / `step-clip-holds` / `step-arm13-fixes`，说的是"交付臂比现行盒更鬼"这类
既有事实，见 §6.1.0.4），before / C1 / after 三档六跑种类完全一致（`sed 's/[0-9.]//g'` 后对账）
⟹ 不是本刀引入的。

**唯一一次踩地板**：after 批的**交付档**运动那台，A/A 自检（两臂同配置、逐字节比对）=
`changed 24 px / max meanD 0.000128 LSB`，超出 8 px 地板 ⟹ 那一台的该批读数只作"与 before 同量级"用。
before 批同一台是 3 px / 0.000026 LSB（在地板内）。`max meanD` 只有 0.00013 LSB，是量化前的浮点
路径抖动，不是画面级别的差；ReSTIR 臂那台的 A/A 在两批里都是 **0 px**。

#### 静态 `burst_measure`（用户机位 1566×1080 · start_frame=128 · n=64 · LSB）

| 读数 | before（反解·不平均） | C1（`.a`·不平均） | **after（`.a`·平均＝本刀）** |
|---|---:|---:|---:|
| p50 | 0.1258 | 0.1268 | 0.1109 |
| p90 | 0.4348 | 0.4359 | 0.4201 |
| p99 | 2.7955 | 2.8627 | 2.6541 |
| p99.9 | 9.2363 | 9.3037 | 10.5969 |
| 最坏单像素std | 45.0801 | 45.0847 | 49.8162 |
| std>0.01 像素% | 81.606 | 81.643 | 81.231 |
| 块std max | 1.0802 | 0.9815 | 1.6048 |
| 块std p99 | 0.4901 | 0.5049 | 0.9487 |
| 相邻帧mean | 0.0656 | 0.0660 | 0.0648 |
| 全帧均值 | 125.278 | 125.280 | 125.558 |

| Δ% 对 before | 基准 | C1（`.a`·不平均） | **after（`.a`·平均＝本刀）** |
|---|---:|---:|---:|
| p50 | 基准 | +0.8% | -11.8% |
| p90 | 基准 | +0.3% | -3.4% |
| p99 | 基准 | +2.4% | -5.1% |
| p99.9 | 基准 | +0.7% | +14.7% |
| 最坏单像素std | 基准 | +0.0% | +10.5% |
| std>0.01 像素% | 基准 | +0.0% | -0.5% |
| 块std max | 基准 | -9.1% | +48.6% |
| 块std p99 | 基准 | +3.0% | +93.6% |
| 相邻帧mean | 基准 | +0.6% | -1.2% |
| 全帧均值 | 基准 | +0.0% | +0.2% |

#### 运动 `imgqa rtgi-motion --dolly 0.001 --burst 16 --warm 0 --attachment rtgi_diffuse_full`（臂 A）

| 读数 | before（反解·不平均） | C1（`.a`·不平均） | **after（`.a`·平均＝本刀）** |
|---|---:|---:|---:|
| A·P1 边缘带tr p50 | 5.0467 | 5.0710 | 4.8716 |
| A·P2 max/median | 1.034 | 1.031 | 1.032 |
| A·整帧tr p50 | 0.7215 | 0.7261 | 0.6949 |
| A·S1 整帧spN(帧均) | 1.1095 | 1.1229 | 1.0540 |
| A·S2 边宽中位px | 3.996 | 4.211 | 4.073 |
| A·S2 可测条数 | 54 | 58 | 60 |
| 守卫PASS数 | 14 | 14 | 14 |
| 守卫FAIL数 | 0 | 0 | 0 |
| A/A changed px | 0 | 0 | 0 |

| Δ% 对 before | 基准 | C1（`.a`·不平均） | **after（`.a`·平均＝本刀）** |
|---|---:|---:|---:|
| A·P1 边缘带tr p50 | 基准 | +0.5% | -3.5% |
| A·P2 max/median | 基准 | -0.3% | -0.2% |
| A·整帧tr p50 | 基准 | +0.6% | -3.7% |
| A·S1 整帧spN(帧均) | 基准 | +1.2% | -5.0% |
| A·S2 边宽中位px | 基准 | +5.4% | +1.9% |
| A·S2 可测条数 | 基准 | +7.4% | +11.1% |
| 守卫PASS数 | 基准 | +0.0% | +0.0% |
| 守卫FAIL数 | 基准 | — | — |
| A/A changed px | 基准 | — | — |

⚠ S2 的**可测条数在各档之间不同** ⟹ 中位数算在不同的剖面子集上；这一列只读方向，别把 1–2% 当结论（同 §6.1.0.9b 那台仪器的第 2 条口径）。

#### 门洞推拉 `imgqa rtgi-dolly --camera doorframe --attachment rtgi_diffuse_full`

| 读数 | before（反解·不平均） | C1（`.a`·不平均） | **after（`.a`·平均＝本刀）** |
|---|---:|---:|---:|
| 相邻\|Δluma\| mean | 15.2454 | 15.2478 | 15.1369 |
| Δ(a) absMean | 0.0167 | 0.0166 | 0.0180 |
| 滞后比 p50 | 0.0287 | 0.0289 | 0.0260 |
| Δ(b) absMean | 0.0264 | 0.0259 | 0.0259 |
| Δ(b) \|max\| | 0.0486 | 0.0483 | 0.0516 |
| 守卫PASS | 10 | 10 | 10 |
| 守卫FAIL | 0 | 0 | 0 |

| Δ% 对 before | 基准 | C1（`.a`·不平均） | **after（`.a`·平均＝本刀）** |
|---|---:|---:|---:|
| 相邻\|Δluma\| mean | 基准 | +0.0% | -0.7% |
| Δ(a) absMean | 基准 | -0.6% | +7.8% |
| 滞后比 p50 | 基准 | +0.7% | -9.4% |
| Δ(b) absMean | 基准 | -1.9% | -1.9% |
| Δ(b) \|max\| | 基准 | -0.6% | +6.2% |
| 守卫PASS | 基准 | +0.0% | +0.0% |
| 守卫FAIL | 基准 | — | — |

#### 门洞阶跃鬼影 `temporal-tail --motion step --denoise --camera doorframe`（**只读同批配对 Δ(N1−N0)**，绝对值跨批带 ±0.4% 抖动）

| 档 | run1 N0 / N1 / Δ | run2 N0 / N1 / Δ |
|---|---|---|
| before（反解·不平均） | 2.822 / 2.965 / **0.143** | 2.817 / 2.965 / **0.148** |
| C1（`.a`·不平均） | 2.820 / 2.942 / **0.123** | 2.820 / 2.942 / **0.123** |
| **after（`.a`·平均＝本刀）** | 2.824 / 2.860 / **0.036** | 2.817 / 2.858 / **0.041** |

#### 交付档（出厂 `restir=false` + `denoise_shape=false`；本刀的门在这一档**关着**）

| 读数 | before（反解·不平均） | C1（`.a`·不平均） | **after（`.a`·平均＝本刀）** |
|---|---:|---:|---:|
| p50 | 0.0000 | — | 0.0000 |
| p90 | 0.8100 | — | 0.8100 |
| p99 | 2.6979 | — | 2.6979 |
| p99.9 | 6.5018 | — | 6.4974 |
| 最坏单像素std | 32.5710 | — | 32.5710 |
| 块std max | 2.1281 | — | 2.1281 |
| 相邻帧mean | 0.0634 | — | 0.0634 |
| 全帧均值 | 81.112 | — | 81.112 |

| Δ% 对 before | 基准 | C1（`.a`·不平均） | **after（`.a`·平均＝本刀）** |
|---|---:|---:|---:|
| p50 | 基准 | — | — |
| p90 | 基准 | — | +0.0% |
| p99 | 基准 | — | +0.0% |
| p99.9 | 基准 | — | -0.1% |
| 最坏单像素std | 基准 | — | +0.0% |
| 块std max | 基准 | — | +0.0% |
| 相邻帧mean | 基准 | — | +0.0% |
| 全帧均值 | 基准 | — | +0.0% |

#### 交付档那台运动量具（同一档、不同构建；A/A 自检 = 两臂同配置逐字节比对）

| 读数 | before（反解·不平均） | C1（`.a`·不平均） | **after（`.a`·平均＝本刀）** |
|---|---:|---:|---:|
| A·P1 边缘带tr p50 | 7.4315 | — | 7.4312 |
| A·S1 整帧spN(帧均) | 1.2535 | — | 1.2535 |
| A·S2 边宽中位px | 2.238 | — | 2.238 |
| A/A changed px | 3 | — | 24 |

（C1 那列空着 = 对照档是**带变异的重编**，只跑了 ReSTIR 四台，没跑交付档那一套 ⟹ 它不参与
「交付档动没动」这条判据；那条判据的证据 = 上面两张表的 before / after 两列 + 回退态的重复）

#### 逐位锚（每枚两遍独立进程；这四档的 `rtgi.denoise_shape` 都是**关**的）

| 锚 | before（反解·不平均） | C1（`.a`·不平均） | **after（`.a`·平均＝本刀）** |
|---|---:|---:|---:|
| `default` | a7f66306a94ffb6e/a7f66306a94ffb6e | — | a7f66306a94ffb6e/a7f66306a94ffb6e |
| `restir` | eb35e367f7de1fc7/eb35e367f7de1fc7 | — | eb35e367f7de1fc7/eb35e367f7de1fc7 |
| `spatial` | 54ce5bd9e64d16ef/54ce5bd9e64d16ef | — | 54ce5bd9e64d16ef/54ce5bd9e64d16ef |
| `del` | a7f66306a94ffb6e/a7f66306a94ffb6e | — | a7f66306a94ffb6e/a7f66306a94ffb6e |
| 二进制 sha16 | d754edc65f901057 | — | 8ff929e825881e2c |

#### 2×2 归因里缺的那一格：**"换口径"与"做平均"在这把刀里符号相反**

本刀一次动了两件事：① σ² 不再由 `m2 − m1²` 反解（换口径：不再吃 fp16 抵消，而这个标量本来就比
反解值**大**）；② 把它 3×3 平均（空间滤波）。判据读的是 `before → after`，两件事的账混在一起，
所以补跑一档 **C1 = 只换口径、不平均**（`kVarRadius` 1 → 0，其余一字不动；同一份构建、同一会话、
四台量具全跑）。静态那台跨构建逐位可复现（本轮 before 的七个数与 §6.1.0.9b 的 before 列逐字相同）
⟹ 三档可以直接并排读；运动/推拉/鬼影那三台在 C1 档同样跑了同批 A/A 与守卫。

**把三个方向分开算**（数字 = 上面表里 before / C1 / after 三列，Δ% 那两张子表就是它算出来的）：

| 这一步自己 | S1（残余噪声） | S2（边宽） | 静态 p50 | 静态 p99 | 静态 p99.9 | 块 std max | 门洞滞后比 |
|---|---:|---:|---:|---:|---:|---:|---:|
| **① 换口径**（before → C1） | **+1.2%** | **+5.4%** 🔴 | +0.8% | +2.4% | +0.7% | −9.1% | +0.7% |
| **② 加 3×3 平均**（C1 → after） | **−6.1%** ✓ | **−3.3%** ✓ | −12.5% | −7.3% | **+13.9%** 🔴 | **+63.5%** 🔴 | −10.0% |
| 合起来（before → after，判据读的那一对） | **−5.0%** | **+1.9%** 🔴 | −11.8% | −5.1% | **+14.7%** 🔴 | **+48.6%** | −9.4% |

**三句话，和本刀表面的结论不一样，要记准**：

1. **① 换口径单独跑是净坏**：主判据两列**一起变差**（S1 +1.2%、S2 +5.4% = 明显更糊），静态七格
   几乎不动。⟹ `.a` 那个标量比反解值系统偏大（反解那侧被 fp16 抵消和 `max(0,·)` clamp 压小），
   抬上去的效果就是"整条链更敢混"，**最先付出的是边缘**，而尾部没换到任何东西。
2. **② 空间平均在自己口径下是把两个主列一起压下去的**（S1 −6.1% **且** S2 −3.3%），P1 / 静态 p50 /
   p99 / 门洞滞后比同向变好——**这一步没有踩"跷跷板"**。它的代价全在**尾部与低频**：
   p99.9 +13.9%、块 std max +63.5%、最坏单像素 +10.5%。
3. **所以 before→after 那个"S1 降 / S2 升"的反向，糊的那部分来自①，不是②。** 判据按预登记的口径
   仍然红（它读的就是 before→after），回退照做；但**把本刀读成"σ 空间滤波没用"是错的**——
   这一格读错，下一刀就会去关那条本来有效的路。

**机制（推断，与三档读数自洽）**：σ² 被空间平均之后，一片邻居的混权重变得**相关**，残差跟着相关
⟹ 逐像素（高频）噪声降、块尺度（低频）的时序漂移涨（块 std max / p99.9 / 最坏单像素同向变差）。
也就是这一步买到的是**"把噪声从高频搬到低频"，不是"方差估得更准"**。SVGF 那一脉在空间滤波之后还要
补 **remod / 色彩校正**，正是为了付这笔低频账——本刀没有那一半，所以只看到搬移、没看到消失。

**拖影那一步的账跟着谁**（同一台 `temporal-tail`，同批配对 Δ(N1−N0)，两遍独立进程）：
Δ(N1−N0)（run1 / run2）：before `0.143` / `0.148` → C1（只换口径、**不平均**）`0.123` / `0.123`
= **−14.0% / −16.9%** → after（换口径 + 3×3）`0.036` / `0.041` = −74.8% / −72.3%。
⟹ **这一步里 −70.7% / −66.7% 的降幅来自 3×3 平均（②），只有 −14.0% / −16.9% 来自换口径（①）**
——拖影那笔账**记在空间滤波头上**，与 S2 那笔（糊掉边缘）记在口径头上正好相反。

⚠ **本刀没跑的格子**：`C2 = 只平均、不换口径`（3×3 作用在反解 σ² 上，用来确认"块噪声暴涨"是
滤波固有的、还是被更大的 σ 放大出来的）。变异体已写好并在沙箱里过过 slangc
（`/tmp/opencode/nrd_vf/mut_vf.py` 的 `C2_reverse_solved_filtered`，SPV 9064B 编译通过），**但没有实机读数** ⟹ 上面
第 2 条只覆盖"σ² 取 `.a`"这一个前提下的空间滤波。别把那句话外推到反解口径上。

#### 判决线逐条（跑前写死在任务书里，这里只对着读）

| 线 | 读数（原始行见上表） | 结论 |
|---|---|---|
| **S1 与 S2 同向改善**（本刀的目的；反向 = 跷跷板 → 回退） | S1 `1.1095 → 1.0540`（−5.0% 好）；S2 边宽 `3.996 → 4.073` px（+1.9% = **更糊**） | 🔴 **反向** |
| P1 不许差 | `5.0467 → 4.8716`（−3.5%） | ✓ |
| 门洞 Δ 不许明显变差 | Δ(a) absMean `0.0167 → 0.0180`；滞后比 `0.0287 → 0.0260`（−9.4%）；Δ(b) `0.0264 → 0.0259` | ✓（这台是旁证台，量级在 0.02 LSB；方向上一好一坏一平） |
| 静态 p99 / p99.9 不许差 | p99 `2.7955 → 2.6541`（−5.1% 好）；**p99.9 `9.2363 → 10.5969`（+14.7%）** | 🔴 |
| 交付档与三枚锚不变 | 四枚锚 ×2 逐位相同 + 回退态三枚 ×2 逐位相同（见上表）；交付档静态那两批的第四位小数（`p99.9 6.5018 → 6.4974`）经**回退重编三遍**对账后判定为**该量具的运行间散布**，与本刀无关 | ✓（口径见下面「运行间地板」那节） |
| （任务书未列线，但记下来）低频块状噪声 | 块 std max `1.0802 → 1.6048`（+48.6%）、块 std p99 `0.4901 → 0.9487`（+93.6%）、最坏单像素 std +10.5% | 与 p99.9 同族、同一个来源 |

**两条独立的硬条件（主判据反向 + 静态 p99.9）⟹ 回退。**

**收益侧要如实记下**：门洞阶跃鬼影的**同批配对** Δ(N1−N0) 从 `+0.143 / +0.148` 帧降到
`+0.036 / +0.041` 帧（**−74.8% / −72.3%**，两遍同向；同批 N0 地板 `2.822/2.817 → 2.824/2.817`
逐位不动 ⟹ 不是仪器漂），N1 max ghost −14.7%，比值 N1/N0 从 1.051/1.052 收到 **1.013/1.014**。
**"自研尾比门关那条尾更鬼"这件事几乎被抹平** —— 这是这台量具自 §6.1.0.4 建成以来最大的一次移动
（当年它的分辨率只有 +6.2%）。

#### 判据（源树锚点 49 断言）与变异实测（五条逐条真跑）

判据住 `tests/test_restir_gi.cppm`「denoise 自研尾方差空间滤波源树契约」六组：
① 写侧 `.a` 与 rgb 里的方差项**同一个表达式**（`countAll("var * varScale") == 2`：rgb 与 `.a`
各一次）+ 真 NRD 分支照旧写 `normHitDist` + legacy 尾的写者照旧写 `0`（= 同一张附件的**三种按尾
语义**各钉一条）+ 天空 / 空 reservoir 两处仍写全零；② `push.varFilterOn` 是代码里**唯一**选择点 +
旧路径 `max(0, m2 − m1²)` 逐字还在（门关的两条尾必须与置门前逐位同）+ `filteredVariance` 不许回头
读一阶矩；③ `kVarRadius` 具名 = 1 且计数恰 5（1 处声明 + 两条循环各 2 处界）+ 窗口**不许**吃
`push.step` + 必须是 `sum / float(count)`；④ 剔天空**吃深度**（`g_depth… >= kFarDepth` 配
`continue`）、**不许**拿方差自己当有效性、`count > 0` 回退闸门在场；⑤ 节点体
`varFilterOn ? 1u : 0u`（不许写死）+ 构造期 `varFilterOn = denoiseShape` + 只剩 `upsample` 那一枚
`.pad0 = 0u`；⑥ 反向钉：核形状两层界 / `stepS = int(push.step)` / 四项权重阈值 / σ_l 那条式子 /
`accum2 = lerp(` 一字未改、无 `Sample(`。

**为什么这一档只有源树锚、没有设备探针**：3×3 平均的主体是**纹理读取**（9 格 `.a` + 9 格深度），
硬抽成纯函数只剩一个 `sum / count` 的壳，探针测的是壳，而真正的失效面（读哪几格、剔哪几格、门开在
谁身上）全在壳外。先例 = §6.1.0.9b 那把空间核的刀同样只靠源树锚 + 变异。
落地前先在沙箱里把这 49 条用 Python 复刻逐条预跑（`/tmp/opencode/nrd_vf/anchors_selfcheck.py`），并用 slangc 把改后的
三份 shader 编一遍（`/tmp/opencode/nrd_vf/synctest.py`）——**别拿真构建去试锚点自己有没有写错**。

| 变异 | 改哪里 | 红点（原始行 → `logs/mut_*.log`） |
|---|---|---|
| M1 | `restir_resolve`：`.a` 写回 `0.0` | `test_restir_gi.cppm:4862` **FATAL REQUIRE**（消息把变异后的原文打出来：`float4(O * O + var * varScale, 0.0)`）；用例停在 7 条断言 |
| M2 | 节点体：门写死 `1u` | `:4935` FATAL REQUIRE( pushLine.find("varFilterOn ? 1u : 0u") != std::string::npos ) is NOT correct!（值 `REQUIRE( 18446744073709551615 != 18446744073709551615 )`）（+ 一枚污染读数，见下一节） |
| M3 | `rtgi_atrous`：`kVarRadius` 1 → 0 | `:4907` `CHECK( radius == 1.0 )` 值 **`0 == 1`** |
| M4 | `rtgi_atrous`：删掉"深度剔天空"那两行 | `:4920`（判据不再是深度）+ `:4921`（少了 `continue`）**红 2 条** |
| M5（附加） | `rtgi_atrous`：邻域取值换成 `m2.a − m2.r`（偷偷反解） | `:4922` `countAll(varFn, "g_m2.Load(int3(q, 0)).a") == 1` 值 **`0 == 1`** |

M1/M3/M4/M5 只改 `.slang` ⟹ 源树锚点是**运行时**读源文件 ⟹ 不必重编，也不必 `just reflect`
（没跑构建，反射护栏不参与）。同一条脚本里每条前后各跑一次：**基线 49/49 绿 → 变异红 → 还原
49/49 绿**，且整批前后 `git status --porcelain rgl/shaders` 逐字一致。
M2 改的是 `.cppm` ⟹ 要重建；它除了红点还额外取一枚**污染读数**——因为 ⑤ 那条判据声称的是
"门开错档 = 画面真的坏"，只红一条断言撑不起那句话。

#### M2 为什么不能只钉源码：门开错档的**读数**

M2 把 `record` 里的门写死成 `1u`（= 违反本刀"改动只在 ReSTIR 臂生效"那条承诺的那一档）。
重建之后（`rgl/frame/*.cppm` 的改动要重建才生效，其余四条变异不用）：

- **锚点红**：`test_restir_gi.cppm:4935` `REQUIRE( pushLine.find("varFilterOn ? 1u : 0u") )` 红
  （FATAL ⟹ 用例停在 34 条断言）—— 原始行 `logs/mut_M2_gate_hard1.log`
- **出厂锚当场改掉**：`just shot --start-frame 64` 的 sha16 = **`23e7d5d311d2497f`**，而现役是
  `a7f66306a94ffb6e` ⟹ 门开错档**动了交付面**。
- 🔴 **但那行运行期自证抓不到 M2**：M2 之下引擎日志**照旧**打
  `σ² 来源 = max(0, m2 − m1²)`（实测 `build/rgl/doorway_metric/denoise_vf/vf_mutM2_del_static_r1/burst.log`）。
  原因就在那行字的位置——它打的是**构造期成员** `RtgiAtrous::varFilterOn`，而 M2 改的是 `record`
  往 push 常量里写的**那一格**（`253: .varFilterOn = 1u`）。日志与真值就此分岔，**画面已经坏了、
  日志还说没事**。所以这条自证能覆盖的范围是"证明门开在对的档"，**不是**"证明门没被别处改写"；
  后者只有出厂锚 + 静态读数能拦。
- **画面真的坏**：交付档静态变成 p99 `10.4695`／p99.9 `15.2938`／最坏单像素 `32.5710`／相邻帧 mean `0.2275`（门=0 时是 `0.0634`），量级是**噪声翻三倍**（门=0 时 p99 是 `2.6979`、
  p99.9 `6.4974`），burst_measure 自己的判据线（p99 ≤ 0.5 LSB、低频 max ≤ 0.5）两条同时红。
  机制与 `restir_resolve` 文件头那条火点病完全一致：交付档的 `.a` 恒 `0` ⟹ 平均出来还是 `0`
  ⟹ 每个像素 `σ_l` 塌到 `kSigmaLumaEps` = "几乎不混"。

⟹ 这一格把"锚点 ⑤ 不许写死"从**文本判据**升级成**画面判据**：门开错地方不是风格问题，它立刻动交付面。
日志 = `logs/mut_M2_gate_hard1.log`、`logs/mut_M2_shot.log`、`logs/mutM2_del_static_r1.log`。
还原 M2 并重建后二进制回到落地态 `8ff929e825881e2c`、锚点回到 49/49 绿。

#### 一条我判错了两次的东西：交付档静态的**运行间地板**（本轮最该记的一条）

开工前我复述的验收里有"交付档分毫不动"。跑完之后我发现两批的交付档静态对不上：
`p99.9 6.5018 → 6.4974`（第四位）+ 逐帧序列里 6/63 个不同。**这条差的归因我连判错两次**，
过程值得写下来，因为它就是"把预期写成读数"的标准样本：

1. **第一次**：随口判成"机器抖动"——**没跑过任何东西**，纯预期。
2. **第二次**：同构建连跑两遍，三格汇总表（p99 / p99.9 / 最坏单像素）逐字相同 ⟹ 我据此**反过来**
   判"不是抖动，是我的改动动了交付路径的浮点位（同一份 `rtgi_atrous` 重编过，codegen 变了）",
   还把它写成一条口径纠正。**这一版同样错**：我只比了汇总表，没比逐帧序列，
   而"同一构建两遍的逐帧序列"恰恰是**能证伪它**的那一格。
3. **判据到位的一跑**：回退后把 HEAD 源**重新编译**再跑三遍，并比对逐帧序列：

| 哪一批跑的 | 源码状态 | 二进制 | 第几遍 | p99 | p99.9 | 最坏单像素 | 块 std max |
|---|---|---|---|---:|---:|---:|---:|
| before 批 | HEAD 源 | `d754edc6…` | 1 | `2.6979` | `6.5018` | `32.5710` | `2.1281` |
| after 批 | 本刀 | `8ff929e8…` | 1 | `2.6979` | `6.4974` | `32.5710` | `2.1281` |
| C1 还原后重编 | 本刀 | `8ff929e8…` | 2 | `2.6979` | `6.4974` | `32.5710` | `2.1281` |
| C1 还原后重编 | 本刀 | `8ff929e8…` | 3 | `2.6979` | `6.4974` | `32.5710` | `2.1281` |
| 回退后重编 | HEAD 源 | `d754edc6…` | 2 | `2.6979` | `6.4974` | `32.5710` | `2.1281` |
| 回退后重编 | HEAD 源 | `d754edc6…` | 3 | `2.6979` | `6.4974` | `32.5710` | `2.1281` |
| 回退后重编 | HEAD 源 | `d754edc6…` | 4 | `2.6979` | `6.4974` | `32.5710` | `2.1281` |
| M2 变异态（门写死 `1u`） | 本刀 + M2 | `40f95fae…` | — | `10.4695` | `15.2938` | `32.5710` | `2.7221` |

**本刀构建与回退后的 HEAD 构建给出同一个数**：`p99.9` 本刀态三次都是 `6.4974`、回退态三次也都是 `6.4974`；两态之间逐帧均值不同 = **0/63**（零 = 没有差别）。⟹ 我原先担心的那条 `6.5018 → 6.4974` **不是本刀造成的**，它出在**同一份 HEAD 源的跨批比较**上：before 批那一次是 `6.5018`，而今天重编 HEAD 源跑的三遍全是 `6.4974`（二进制哈希两批相同 = `d754edc65f901057`）。

**但这台的运行间地板不是零**（这才是那条差的真正来源）：同一构建、同一批里连跑两遍，逐帧均值就有 **4/63** 个不同（汇总数落到 4 位小数后恰好还相同 ⟹ 只看汇总表会误判为「逐位可复现」）。before 批 vs 回退批（同一份源、跨批）差 **6/63**，比同批内两遍的 4/63 只多两个。⟹ **以后拿交付档静态做跨批比较，必须先在同构建上重复一遍取散布**；只有 8-bit 锚（`just shot` 的 PNG 逐字节）才是逐位证据。

**三条可复用的口径**：

- **交付档静态那台不是逐位确定的**：同构建两遍之间逐帧序列就不同（汇总表落到 4 位小数会把这件事
  藏起来）。**跨批比第四位小数之前，必须先在同构建上重复一遍取散布**，而且要比**逐帧序列**、
  不能只比汇总行。逐位证据只认 8-bit 锚（`just shot` 的 PNG 逐字节：本轮 4 枚 ×2 + 回退态 3 枚 ×2
  全部相同）。
- **引擎二进制哈希盖不住着色器**（这条独立成立，本轮只是没用上它当判据）：`build/rgl/rgl` 的 sha16
  只说明 C++ 那侧是哪一份，SPV 是运行时加载的独立文件。⟹ "哪一份着色器在跑"的抓手是
  `rgl/generated/reflection_manifest.txt` 的 SHA1 护栏（改 `.slang` 不 `just reflect` 直接建不过去）
  + 臂脚本的 mtime 快照（`logs/{before,after}_shaders_{before,after}.txt`）+ 下面那枚逐位指纹。
- **归因要跑到"两种解释分岔的那一格"为止**：这里分岔点就是"同一状态跨批能否复现"，
  只有回退重编那一跑能分开"抖动"与"改动"。在那之前写下的任何一边都是猜测，不该带读数。

**逐位指纹**（三种源码状态下 `rtgi_atrous` 的 SPV 哈希；跑法 `bash spv_fingerprint.sh`，
每步只 build，日志 `logs/spv_fingerprint.txt`）：

  - `A_HEAD`：rgl=d754edc65f901057 spv=c43faef28ff04c45 size=6668 manifest=bff6a5f6ab4d6698
  - `B_patched`：rgl=8ff929e825881e2c spv=4f0f6a472fdc43df size=8880 manifest=472eec0ec1429e4d
  - `C_HEAD_again`：rgl=d754edc65f901057 spv=c43faef28ff04c45 size=6668 manifest=bff6a5f6ab4d6698

（另有对照档 C1 的一枚顺手记着：`atrous SPV = ee35347c7bebd052` / 8864 B，08:37 现测于
`logs/ctl_arm.out` 那批。它和上面任何一枚都不同 ⟹ 半径这一档确实进了代码，不是被优化掉的死支。）

**这张指纹同时说明两件事**：① `A_HEAD` 与 `C_HEAD_again` **逐位相同** ⟹ 编译可复现，"回退 = 回到
原产物"是**验过**的（`rgl` 与 SPV 两枚都回来，`just shot` 的三枚锚也回来）；② 本刀那一份 SPV 从
6668 B 涨到 8880 B、哈希完全不同 ⟹ **交付档跑的确实是另一份二进制级别的代码**，只是在这条场景上
它给出的数与 HEAD 那份一致（逐帧 0/63 不同）。所以"门是关的"这件事**不能**当"交付路径没被重编"讲——
它只保证语义走的是旧式子，不保证产物逐字未动。

#### 门禁（改动在场那批）与回退后的现场

改动在场时（`rgl/` + `tests/` 带本刀）：`just gates` `build → test → tools-check → checks --strict → rtgi-gate-on` 五步全 ok、`[gates] 全绿`（rc=0，`logs/landed_gates.log`；当时的 `just test` = 1253 用例 / 520333 断言，比 HEAD 多 1 用例 / 49 断言 = 本刀那组源树锚点；`just test-gpu` = 78 / 36350）。
回退后（`git checkout -- rgl tests` 之后）：`just gates` `build → test → tools-check → checks --strict → rtgi-gate-on` 五步全 ok、`[gates] 全绿`（rc=0，`logs/reverted_gates.log`）；`just test` 回到 1252 / 520284、`just test-gpu` 78 / 36350；三枚锚两遍逐位 = `default` `a7f66306a94ffb6e`×2；`restir` `eb35e367f7de1fc7`×2；`spatial` `54ce5bd9e64d16ef`×2；
二进制回到 `d754edc65f901057`（= before 批那枚 ⟹ C++ 侧产物也回到 HEAD 的样子，SPV 那侧见上面指纹的 `A_HEAD` / `C_HEAD_again`）。
**本节落盘之后再跑一遍 `just gates`：五步全 ok、`[gates] 全绿`**（`/tmp/opencode/nrd_vf/logs/gates_very_final.log`，
`just checks --strict` 与 `just doc-check` 各 0 警告）。

**处置 = 回退**（两条独立的硬条件：主判据反向 + 静态 p99.9）。改动整份留在 `/tmp/opencode/nrd_vf/knife_vf.patch`
（`git apply --check` 在回退后的干净树上通过 ⟹ 可原样落回），全部日志在同目录 `logs/`。
回退后仓库里只剩两处改动：**本节所在的 `docs/denoise_shape_plan.md`**（台账本身留用）+ 既有的
`.opencode/agents/worker.md`（不是本刀的）。

#### 留给下一刀的三条（按本刀读数排，不按麻烦程度排）

1. **要吃这条链的拖影收益（−70% 那个量级），路是"空间统计量 + 逐像素去相关"**：σ² 用邻域统计，
   但混权重仍要有**每像素自己的那一份**（例如 `σ² = mix(邻域均值, 本格值, w)`，`w` 由深度/法线差定），
   而不是整片共用一个数。**别再单纯调半径**——半径 1 已经把"点噪声更干净"和"块噪声 ×1.5"同时给出，
   半径 2 只会把两端都推得更远。
2. **任何"换 σ² 口径"的刀都必须先单独量口径**：本刀的 `.a` 比反解值系统偏大，单跑就把 S2 糊掉
   +5.4%。要压住这个（`kSigmaLumaEps` 那侧的阈值也要重标），或者给方差配一个**尺度归一**
   （例如除以本像素反解值的邻域均值）再进权重。
3. **低频那笔账得同刀或先刀结**：块 std max / p99.9 是同一族（本刀 +48.6% / +14.7%）。
   空间滤波之后不接 remod / 色彩校正，就只是把噪声搬到判据看不见的频段——`burst_measure` 的
   `32×32 块 std` 那一行现在是这条链上唯一看得见它的格子，**任何后续刀的读数表都得带上它**。

⚠ 别把本刀读成"自研补齐 F（把方差塞进 `.a` 当单一来源）失败"。四枚锚 + 运行期门自证说明**接线是干净
的**（交付面分毫不动，`MUT:25` 那条"一份实现两条尾"的不变式换成了显式门 + 三种按尾语义各钉一条锚）；
坏的是**权重那一侧的用法**。要重开这条线，从 `knife_vf.patch` 落回比重写快。

### 6.1.0.11 P1 第 1 刀：à-trous 抽头级**火点单边限幅**（2026-11-15；**已回退**）

P1 第 1 条（`docs/denoiser_completion_plan.md` §3）要接的是 P0 那笔真账：去噪尾之前的
`rtgi_fixed` 有 **136× 重尾**（max/p99.9 = 91.6/0.673）。本刀按任务书的做法是**抽头级单边限幅**：
5×5 核里每个邻居在**进权重与平均之前**，亮度超过「中心的 `kFireflyRatio` 倍」的先**等比**压回上限
（保色相），中心那一格不特殊处理。机理上的赌注：火点是作为**邻居**才把能量摊开的，而它自己那一格
（当中心时 25 格全都比它暗）逐字不动 ⟹ "1 像素火点"不该再被摊成"30 像素斑块"。

门 = `RtgiAtrousPush` 第 5 格（原 `pad0` → `fireflyClampOn`），节点体按 `rtgi.denoise_shape` 给 ⟹
交付档 / legacy 尾走三目的 `: cQ0.rgb` 那支 = 旧路径逐字不动。算式与两枚具名常量
（`kFireflyRatio = 8`、`kFireflyLumaFloor = 0.001`）+ 亮度系数 `kDenoiseLumaCoef` 都住
`rtgi_denoise_shape.slang`，与设备探针 **op24** 吃同一份。

**判决线跑前写死** = 仓库外 `/tmp/opencode/p1_firefly/judge_lines.md`：主判据 A1/A2/A3 = 尾后
`rtgi_diffuse_full` 的「`32×32` 块 std max / 残差一阶自相关 / 贴几何边脉冲占比」相对 before
**各降 ≥5%**；B 组（静态 p50/p99、S1/P1、S2、门洞配对 Δ、推拉滞后）不许变差；C 组能量照实报；
D 组三枚锚 + 交付档静态不动。
🔴 **结果：A 组在 k=8 是 +0.0% / +0.0% / +0.0%，在 k=4 是 +0.0% / +0.5% / +0.1%（方向反），
而 k=4 的静态 p99/p99.9 反而 +5.6% / +6.9% ⟹ 按止损线回退。**

口径：`restir=true + restir_spatial=false + denoise_shape=true + sky_nee=true`、`aa=off`，配置目录
`/tmp/opencode/nrd_a/cfg_nrd`；`before` = HEAD `b1ed02dc` **本轮现测**（rgl `b957fa4f552e98e5`），
`after` = 本刀 k=8（rgl `1e3aa6cae34ba191`）与 k=4（同一个 rgl、à-trous SPV
`ec926b589fe85ba4`，`logs/sweep_k4_hash.txt`），同一会话**串行**同批（14:02–15:2x）。工装在仓库外 `/tmp/opencode/p1_firefly/`（下文所有 `logs/x` 都指该目录下的 `logs/x`）：
`{arm_restir,arm_del,sweep_k,mut}.sh` 负责跑臂 —— 读回 + 四台（鬼影那台两遍）｜三枚锚 ×2 + 交付档
静态与运动｜换档 = 改常量 + reflect + build + 读回 + 静态｜变异逐条真跑；
`{readback,shape_read,shape_table,diff_bins,collect_ff}.py` 负责形状与能量账（判据只吃 `.bin`，统计
函数 **import** `/tmp/opencode/p0_raw/` 那三份 P0 脚本、不抄第二份；下面几张表体的数字全部 grep 自
日志）；落地与还原靠 `{apply_knife,mutate,reverse_mut}.py`（14 条替换先全表校验再统一写、`--root`
可指沙箱｜六条变异｜按替换对反向还原。⚠ 这个 `mutate` 不是仓库里的 `tools/mutation/mutate.py`）；
落地**之前**先跑的两条自检 = `{anchors_selfcheck,synctest}.py`（源树判据的 Python 复刻、slangc 沙箱
预编三份 shader，先例 = §6.1.0.10）。

**本批白捡的三条确定性读数**：① `before` 的静态七数 / 运动八数 / 推拉五数与 §6.1.0.10 的 before
列**逐字相同**（同一份 HEAD 源）⟹ 这三台跨批可比；门洞鬼影 N0 仍 `2.820`（上一代 `2.822 / 2.817`）
⟹ 照旧只读同批配对 Δ。② 同一二进制、同一目标帧 64 的**两次独立 `/readback`**，六个共同附件的
SHA 逐一相同（`logs/before_readback_determinism.txt`），且 `raw_rtgi_fixed.bin = 9ed10b6d0cbc6287…`
与 P0 台账记的那枚**同一个数** ⟹ 形状判据的分母跨批逐位可复现，A 组那条"+0.0%"不是采出来的。
**第三条**（补测于变异扫之后）：把落过的变异按替换对**反向**还原、重编，rgl 的 sha256 前 16 位回到
`1e3aa6cae34ba191`，再跑一次 `/readback`，七个附件与 k=8 那批的 `.bin` **逐位相同**
（`logs/k8_restore_vs_k8.txt`）——同一份改动隔着 1 小时、重编、重跑，GPU 侧输出可复现。
⚠ **别拿 shader 产物的哈希当状态指纹**：本批没有给 à-trous 的 SPV 逐次记哈希，事后补测同一份刀态
源两次重编都给 `78c70abf3a5d5510`（`logs/spv_det_1.log` / `spv_det_2.log`），而中间某次重编给的是
另一个数——那次编译吃的到底是哪一版源已无法判定（当时树里还有变异残余）。**能当指纹的是回读图内容
与引擎二进制哈希**（`build/rgl/rgl` 的 sha256 前 16 位在两轮构建里逐字回到记录值 ⟹ 它可复现）；
SPV 只被 `arm_restir.sh:46-47` 那两条"SPV 必须比两份源都新"的新鲜度守卫护着（本轮它没报错）。
下一批的抽头级刀：**每台量具的日志里都得写 SPV 哈希**，别再靠事后补测。

#### 这一刀改了什么（只有一个自由度：邻居值进核之前先钳上限）

| 项 | 改前 | 改后（本刀） |
|---|---|---|
| 抽头取值 | `const float4 cQ = g_prev.Load(...)`，直接进亮度项与加权平均 | `cQ0` = 读到的原值；`cQ` = 门开时 `denoiseFireflyClampNeighbor(cQ0.rgb, lumaC)`、门关时 **`: cQ0.rgb`**（逐字旧路径）。`dl` 与 `sum` 都吃 `cQ` |
| 上限 | 无 | `kFireflyRatio · max(中心亮度, kFireflyLumaFloor)`；中心亮度 = `denoiseLuma(m1)`，**每像素算一次、25 格共用** |
| 命中时怎么压 | — | **等比**缩放（`tap × limit / luma`）：三通道同乘 ⟹ 色相不动。**不是**逐通道 `min`（那会把高饱和火点削成灰，还把"亮度上限"与"通道上限"混成一件事） |
| 未命中时 | — | **原样返回**（直接 `return tapLinear`，不乘 1.0）⟹ 门开了但不该动的格子逐位不变（探针按喂进去的原值**逐位**判这一条） |
| 门 | `pad0 = 0u` | `fireflyClampOn = fireflyClampOn ? 1u : 0u`，成员在构造期 = `denoiseShape`（**不新开配置键**：一条尾的输入口径与它的邻居钳位不该有两个开关，两个门就有四种组合、其中两种没人量过） |
| 亮度系数 | `rtgi_atrous` 自己写一份 Rec.709 | 数值搬进 `rtgi_denoise_shape.slang::kDenoiseLumaCoef`，`rtgi_atrous` 的 `kLumaCoef` 改成它的**别名**（边缘停止与上限必须同一个"亮度"）。⚠ `restir_gi.slang::kRestirGiLuma` 与 `探针 GI 辐照度混合::kLuma` 那两份同值系数**本刀不并**：那两处不在去噪尾的读路径上，并它要给它们添 import 边 = 第二个自由度 |
| 核形 / 轮数 / step / 方差来源 / 四项阈值 / `upsample` / `pack` / `temporal` / `resolve` | 5×5、3 轮、`1/2/4`、`m2−m1²`、`0.001/0.05/1.0/0.001` | **一字未改**（源树锚点 ⑤ 反向钉；另有 DEP 一条：à-trous 的 `rgl_shader` 多列了 `rtgi_denoise_shape`） |

#### 量具先自证：门开在谁身上（不靠读代码下结论）

| 档 | 三轮 à-trous 的启动日志 | 落盘物 |
|---|---|---|
| ReSTIR 臂（denoise_shape 开） | `… 邻居火点限幅 = 开（单边上限，比值档见 shader 的 kFireflyRatio）` ×3 轮 | `build/rgl/doorway_metric/p1_ff/ff_k8_restir_static/burst.log` |
| 交付档（legacy 尾） | `… 邻居火点限幅 = 关（旧路径逐字不动）` | `build/rgl/doorway_metric/p1_ff/ff_k8_del_static/burst.log` |

⚠ 与 §6.1.0.10 同一条限制：这行日志打的是**构造期成员**，不是 `record` 写进 push 的那一格 ⟹
它只证明"门开在对的档"，不证明"push 那格没被别处改写"；后者只有出厂锚与静态读数拦得住。

#### A 组（主判据）：P0 那三条形状读数 + 逐位差（同帧 64、静态机位、判据只吃 `.bin`）

| 读数 | before | k8 | k4 | 末列对 before |
|---|---:|---:|---:|---:|
| 块 std max（低频斑块） | 0.19303 | 0.19303 | 0.19303 | +0.0% |
| 块 std p99 | 0.15474 | 0.15474 | 0.15496 | +0.1% |
| 残差一阶自相关 | 0.22442 | 0.22444 | 0.22556 | +0.5% |
| 残差 absmax（单像素最大残差） | 0.43002 | 0.43002 | 0.43002 | +0.0% |
| 贴边脉冲占比 | 0.45324 | 0.45324 | 0.45367 | +0.1% |
| 脉冲占比（全体） | 0.00273 | 0.00273 | 0.00270 | -0.8% |
| 最大连通块占全部脉冲比 | 0.01074 | 0.01074 | 0.01083 | +0.8% |
| ·半分辨率尾（rtgi_diffuse）块 std max | 0.17398 | 0.17398 | 0.17398 | +0.0% |
| ·半分辨率尾 残差一阶自相关 | 0.21733 | 0.21734 | 0.21487 | -1.1% |
| ·半分辨率尾 贴边脉冲占比 | 0.35780 | 0.35780 | 0.35961 | +0.5% |
| ·半分辨率尾 luma max | 0.75252 | 0.75252 | 0.75252 | +0.0% |
| luma max（尾后） | 0.75252 | 0.75252 | 0.75252 | +0.0% |
| luma p99.9（尾后） | 0.44579 | 0.44579 | 0.44579 | +0.0% |
| 全帧 luma 均值（能量账） | 0.06503 | 0.06503 | 0.06505 | +0.0% |
| —— rtgi_fixed luma max（本刀不该动） | 91.60223 | 91.60223 | 91.60223 | +0.0% |
| —— rtgi_fixed luma p99.9（不该动） | 0.67250 | 0.67250 | 0.67250 | +0.0% |
| —— rtgi_fixed 全帧均值（不该动） | 0.06734 | 0.06734 | 0.06734 | +0.0% |
| 输入侧命中 tap 占比（**按各档 k** 在同一张输入图上离线数） | — | 0.00396 | 0.00735 | — |
| 输入侧命中像素占比 | — | 0.01781 | 0.03665 | — |
| 输入侧限幅后保留能量占比 | — | 0.98981 | 0.98492 | — |

最后三行不该按"相对 before 变化"读：`before` 那一档根本没有钳位，这三格是**拿各档的判据去数同一张
输入图**（`before/raw_rtgi_denoise_accum.bin`，两遍读回逐位相同），只说明"这一档会碰多少格、赔多少能量"，
与 A 组三条形状读数不是同一类量。四档（含没实跑的 16 与 2）的整条曲线：`logs/hit_curve_k.md`
（2026-11-15 16:36 现跑，数与本节两张表逐格相同）。

逐位差（`/tmp/opencode/p1_firefly/diff_bins.py`，同一批、同一目标帧）：

| 附件 | before → k8 不同像素 | max\|Δ通道\| | 全帧 luma 均值（比） |
|---|---|---:|---|
| `rtgi_diffuse`（半分辨率尾后） | 748 / 230400（0.325%） | 0.005707 | 0.065072 → 0.065073（1.00001） |
| `rtgi_diffuse_full`（尾后 = A 组本体） | 3941 / 921600（0.428%） | 0.005707 | 0.065033 → 0.065034（1.00001） |
| `rtgi_denoise_accum`（à-trous 的**输入**） | **0**（0.000%） | 0 | 0.066715 → 0.066715（逐字同） |
| `rtgi_fixed`（尾前 = P0 那 136×） | **0**（0.000%） | 0 | 0.067341 → 0.067341（逐字同） |
| 同一组在 k=4：`rtgi_diffuse` / `_full` | 8172（3.547%）/ 37175（4.034%） | 0.142944 | 比 1.00028 |

落盘 = `logs/diff_bins_all.txt`（16:21:56 现算三对，含 k8↔k4），批内首测的数与它逐字相同。
最后两行的含义：**尾前与 à-trous 的输入都一格没动** ⟹ 门没有往尾前漏，改动的作用面就是抽头那一步。

**作用面核对**（离线复刻 round 0 的命中集，按三轮 step 1/2/4 的最大影响半径膨胀 ±8 格）：
round 0 命中 43065 格（18.7%），实际变的 748 格里 **733 格落在预测集内**；另 15 格只能由
round 1/2 各自的输入（上一轮**滤过**的图）解释——脚本只复刻了 round 0 ⟹ 改动的作用面与判据
吻合，不是"钳了不该钳的格子"那种越界。

#### B/D 组：四台 + 交付档（k=8 那批，同批串行）

**静态 burst（1566×1080 · start_frame=128 · n=64 · LSB）**

| 读数 | before | k8 | 变化 |
|---|---:|---:|---:|
| p50 | 0.1258 | 0.1260 | +0.2% |
| p90 | 0.4348 | 0.4350 | +0.0% |
| p99 | 2.7955 | 2.8051 | +0.3% |
| p99.9 | 9.2363 | 9.2861 | +0.5% |
| 最坏单像素std | 45.0801 | 42.9376 | -4.8% |
| std>0.01 像素% | 81.606 | 81.608 | +0.0% |
| 块std max | 1.0802 | 1.1041 | +2.2% |
| 块std p99 | 0.4901 | 0.4901 | 逐字同 |
| 相邻帧mean | 0.0656 | 0.0656 | 逐字同 |
| 全帧均值 | 125.278 | 125.278 | 逐字同 |

**运动 rtgi-motion（--dolly 0.001 --burst 16 --warm 0 --attachment rtgi_diffuse_full）**

| 读数 | before | k8 | 变化 |
|---|---:|---:|---:|
| A·P1 边缘带tr p50 | 5.0467 | 5.0454 | -0.0% |
| A·P2 max/median | 1.034 | 1.034 | 逐字同 |
| A·整帧tr p50 | 0.7215 | 0.7214 | -0.0% |
| A·S1 整帧spN(帧均) | 1.1095 | 1.1095 | 逐字同 |
| A·S2 边宽中位px | 3.996 | 3.996 | 逐字同 |
| A·S2 可测条数 | 54 | 54 | 逐字同 |
| 守卫PASS数 | 14 | 14 | 逐字同 |
| 守卫FAIL数 | 0 | 0 | 逐字同 |
| A/A changed px | 0 | 1 | — |

**门洞推拉 rtgi-dolly --camera doorframe --attachment rtgi_diffuse_full**

| 读数 | before | k8 | 变化 |
|---|---:|---:|---:|
| 相邻|Δluma| mean | 15.2454 | 15.2454 | 逐字同 |
| Δ(a) absMean | 0.0167 | 0.0167 | 逐字同 |
| 滞后比 p50 | 0.0287 | 0.0287 | 逐字同 |
| Δ(b) absMean | 0.0264 | 0.0264 | 逐字同 |
| Δ(b) |max| | 0.0486 | 0.0486 | 逐字同 |
| 守卫PASS | 10 | 10 | 逐字同 |
| 守卫FAIL | 0 | 0 | 逐字同 |

**门洞阶跃鬼影 `temporal-tail --motion step --denoise --camera doorframe`（只读同批配对 Δ(N1−N0)）**

| 臂 | run1 N0 / N1 / Δ | run2 N0 / N1 / Δ |
|---|---|---|
| before | 2.820 / 2.958 / **0.138** | 2.820 / 2.974 / **0.154** |
| k8 | 2.820 / 2.955 / **0.135** | 2.820 / 2.955 / **0.135** |

**D 组三枚逐位锚（每枚两遍独立进程）**：`default` `a7f66306a94ffb6e`×2、`restir`
`eb35e367f7de1fc7`×2、`spatial` `54ce5bd9e64d16ef`×2 —— 与 §6.1.0.10 回退态那三枚逐字相同
（`logs/anchors_k8.txt`）。⚠ **这三档的 `rtgi.denoise_shape` 在配置里都是 `false`**（门位逐条记在
`logs/reverted_del_proof.txt` 的「cfg_del 的门位」）⟹ 它们拦的是"别动交付面、别动别的档"，
**不**证明"门开那一档的画面可以拿锚去读"；门开那一档的画面证据只有 A 组的回读图与门自证日志。
交付档静态（p99 `2.6979`、p99.9 `6.4974`、块 std max `2.1281`、相邻帧 `0.0634`、全帧均值
`81.112`）在 before 两遍 + k8 一遍之间逐字相同；**回退后又跑了一遍**，只 `p99.9` 落到 `6.4985`
⟹ 这台量具同源码的运行间散布约 0.017%（见本节末"回退后现场"）。
交付档运动三量也逐字同（P1 `7.4312` / S1 `1.2535` / S2 `2.238`），A/A 自检 4 px（§6.1.0.10
量过这台的地板是 3–24 px，在带内）。

#### C 组：能量账（照实报）

| 读数 | before | k=8 |
|---|---:|---:|
| 尾后 `rtgi_diffuse_full` 全帧 luma 均值 | 0.065033 | 0.065034（**+0.001%**） |
| `burst_measure` 的全帧均值（LSB，另一台量具） | 125.278 | 125.278（逐字同） |
| 输入侧（`rtgi_denoise_accum`）被限幅命中的 tap / 像素占比 | — | 0.396% / 1.781% |
| 输入侧限幅后**保留**的能量占比 | — | 98.981% |
| 上游 `rtgi_fixed` 的 mean / p99.9 / max | 0.06734 / 0.6725 / 91.60 | **逐字不动**（0 格不同 ⟹ 门没往尾前漏） |

能量这条**没有代价**（0.001%）——代价是"什么都没买到"。输入侧的命中占比是**离线复刻**（读
à-trous round 0 的输入图按同一条判据逐格数），不是 GPU 计数器 ⟹ 它是上界（round 1/2 的输入是
滤过的图，命中的只会更少，曲线见 `logs/hit_curve_k.md`），也不含深度/法向权重。

#### 档位：8 与 4 实跑，16 只算曲线

| 档 | 形状 A1 / A2 / A3 | 静态 p50 / p99 / p99.9 / 块 std max | 尾后逐位差（格数 / max\|Δ\|） | 输入侧命中 tap / 像素 / 保留能量（离线曲线，k 越大越松） |
|---|---|---|---|---|
| 16 | 未实跑 | 未实跑 | 未实跑 | 0.343% / 1.461% / 99.092% |
| **8** | **+0.0% / +0.0% / +0.0%** | 0.1260 / 2.8051 / 9.2861 / 1.1041（before 0.1258 / 2.7955 / 9.2363 / 1.0802） | 748（0.33%）/ 0.0057 | 0.396% / 1.781% / 98.981% |
| 4 | +0.0% / **+0.5%** / **+0.1%** | 0.1278 / **2.9521** / **9.8730** / 1.0898（+1.6% / **+5.6%** / **+6.9%** / +0.9%） | 8172（3.55%）/ 0.1429 | 0.735% / 3.665% / 98.492% |
| （参考）2 | 未实跑 | 未实跑 | 未实跑 | 1.781% / 7.450% / 96.777% |

**为什么不跑 16**：`limit` 与 `k` 成正比 ⟹ k=16 的命中集是 k=8 的**真子集**（离线曲线：命中 tap
0.343% < 0.396%），而 k=8 已经把"命中"这件事做到只在 0.33% 的像素上留下 1% 亮度量级的改动；
把杠杆调得更松只会更接近 before。k=2 反过来（比 4 更狠）也没跑：k=4 已经在"真的动了 3.5% 的格子"
的前提下让 p99/p99.9 变差 5.6%/6.9%，方向不对，没必要再加码。
⚠ **换档必须连判据一起改**这件事本轮**单独量过**（干净树、变异扫之外：`logs/k4_probe_clean.log`）：
把 shader 里的常量改成 4、`just reflect` + 重编，**设备探针当场红 34/803**（常量回显那档
`actual=4 expected=8`、`上限之下` 的两档被压、彩色档 `expected 6.8032 → 3.4016` 恰是 ratio 折半），
而**源树锚点 41/41 仍绿**（4 落在 `(1,64]` 内 ⟹ 锚点钉的是"有界"，不是"等于 8"，它不该红也不红）。
测试侧那枚 `kTestFireflyRatio` 是**独立声明的第二份**，产品漂档它就红（先例 = `kTestAabbGammaDefault`）。
还原成 8 之后探针复验 803/803 绿。
⚠ 同一条读数在 15:18 也见过一次（`logs/k4_probe_red.txt`），但那次与变异扫**并发**、树里带着别的变异
⟹ 只有"探针红了"这半句可复用，**条数以干净那次为准**。

#### 为什么没用（本刀真正的产出 = 把一条路量死）

1. **门是开的、钳的也是该钳的那片格子**：运行期自证 + 逐位差 + 作用面核对三条都在上一节。
   ⟹ "读数不动"不是接线坏了。
2. **它钳的那批邻居本来就不进平均。** à-trous 的亮度项是 `exp(-ΔL²/2σ_l²)`、`σ_l =
   sqrt(var)+eps`：一个"比中心亮 8 倍以上"的邻居，`ΔL` 至少是中心亮度的 7 倍，而 `σ_l` 是本像素
   **自己的**时域标准差量级 ⟹ 它的权重本来就已下溢到 0；钳到上限后 `ΔL` 仍远大于 `σ_l` ⟹ 权重还是
   0。"命中 1.78% 的像素、只有 0.33% 真的变了、变的幅度不到亮度 1%"就是这个机制的数值形状。
3. **到 à-trous 手里时那条 136× 的重尾已经被时域那一环削完了**（同一帧、同一条链、`before` 档）：

   | 阶段 | luma max | p99.9 | 块 std max | 残差自相关 | 贴边脉冲占比 |
   |---|---:|---:|---:|---:|---:|
   | `rtgi_fixed`（尾前 = P0 那 136×） | 91.60 | 0.6725 | 2.857 | 0.0034 | 0.176 |
   | `rtgi_denoise_accum`（= 本刀的输入） | 9.20 | 0.5917 | 0.311 | 0.167 | 0.270 |
   | `rtgi_diffuse`（à-trous 后） | 0.753 | 0.4559 | 0.174 | 0.217 | 0.358 |
   | `rtgi_diffuse_full`（upsample 后） | 0.753 | 0.4458 | 0.193 | 0.224 | 0.453 |

   进 à-trous 时已经是 `9.2 / 0.59 = 15.6×`，出 à-trous 时 max 只剩 0.753。
   P0 那组"斑块"读数（块 std max 2.86→4.31、自相关 0.003→0.757、贴边 17.6%→43.8%）量的是
   **legacy 尾**（P0 的 B 臂 = `restir=true + denoise_shape=false`），而本刀的门按任务书**不许**往那儿
   开。在能开的那条尾上，火点这条路已经被 `rtgi_denoise_temporal` 的邻域盒（§6.1.0.6 B 刀）走完了。
4. **k=4 这一档才是决定性的**：它真的动了（3.55% 的格子、`max|Δ|` 比 k=8 大 25 倍），而 A 组三条
   一动不动（其中两条方向反），换来的是静态 p99/p99.9 +5.6%/+6.9%。⟹ 不是"档没调对"，
   是**这条路本身不通**：抽头钳位改变的只有"极亮邻居的少数格"，而斑块是**成片格子的共同偏移**，
   它的来源在时域（`0.0034 → 0.167` 那一步），不在抽头。
5. 顺带钉住"自相关是谁造的"：`0.0034 →(时域) 0.167 →(à-trous) 0.217 →(upsample) 0.224`。
   本刀的杠杆对这三步一步都插不上手。

#### 判据（源树 41 条 + 设备探针 op24）与变异实测

分两半是刻意的（§6.1.0.10 的教训：只钉源码 ⟹ 算式改错没人红；只钉探针 ⟹ 产品把式子抄回 pass
里照样绿）。源树锚点 = `tests/test_restir_gi.cppm`「denoise 自研尾火点限幅源树契约」六组 **41 条**：
① 算式只在 `rtgi_denoise_shape.slang`（`denoiseFireflyClampNeighbor` 在 à-trous 里恰一处、上限函数不许被
抄进 pass、函数体里只有一处除法 / 恰好两个出口 / 不许出现逐通道 `min`·`clamp`、"原样返回"必须**先于**
缩放）；② **限幅早于亮度项与加权平均**（在 main 函数体里按 `find` 的**位置**比，不数行号）+ 反向钉
"平均与亮度项都不许回头吃 `cQ0`"；③ 门在 shader 里只有一处选择点 + 关着那一支逐字 `: cQ0.rgb` +
`pad0` 已退役；④ 节点体按成员给门（不许写死）+ 来源 = `denoiseShape` + 只剩 `upsample` 那一枚
`.pad0 = 0u` + 接口成员默认 `false`；④b 比值档**有界**（`slangNum` 读出 `kFireflyRatio ∈ (1,64]`、
地板 > 0、地板只在一条式子里）；④c 亮度单一来源（Rec.709 只在 shape 出现一次、à-trous 里是别名）；
⑤ 反向钉：核形两层界 / `step` 取法 / 四项阈值 / 方差来源 / 归一化写出 / 无采样器调用 一字未改，
且 `upsample`/`denoise_temporal`/`denoise_pack`/`denoise_unpack`/`restir_resolve` 五份 shader 里不许出现
firefly 字样。设备探针 = `tests/shaders/restir_gi_algebra.comp.slang` 的 **op24**（子模式：中心
亮度 / 中心 radiance / 回显两枚常量 / 未知恒 0），用例 = `tests/test_restir_gi_algebra.cppm`
「NRD 火点单边限幅…」，钉住：亮邻居压到上限且**与它原来多亮无关**、暗邻居**逐位**不动（含
`luma = 0` 不许出 NaN）、黑中心有地板（上限 = `8×floor` 而不是 0）、上限"之下但很近"不动、
中心走 radiance 那一档（把中心亮度改成"取通道 max"会红）、彩色火点通道比不动（逐通道 `min` 会红）、
两枚常量回显。另有 `tests/test_compute_push_layout.cppm` 的按名 `offsetof(fireflyClampOn) == 20`：
换名/调顺序 ⟹ 编不过，而不是"字段还在、值进错格"。

落地态实测：源树锚点 **41/41 绿** + 探针 **803/803 绿**（12 个 case，设备 = AMD Radeon 8060S）。
⚠ 这两枚数**第一次跑的时候没单独落盘**（只在会话里看过），能被复核的原始记录 = 六条变异各自的
「--- 还原后复验 ---」尾段（还原后的树与落地态逐字节相同，见下面"可复现性"那条）+
`logs/k4_probe_clean.log` 尾段。**教训不是"要跑"而是"跑完立刻落盘"**：本轮所有关键读数都改成
脚本内重定向，不靠会话复述。落地**之前**先把判据在沙箱里预跑：`/tmp/opencode/p1_firefly/anchors_selfcheck.py` 在改前树
**19/46**、改后沙箱 **46/46** ⟹ 这批判据既不是恒真、needle 也没拼错；`/tmp/opencode/p1_firefly/synctest.py` 用与构建同一组
slangc flag 在沙箱里编三份 shader（à-trous：HEAD 6668 B → 刀态 7228 B，两侧现测
→ `logs/spv_size.txt` + `logs/synctest_final.log`）。

| 变异 | 改哪里 | 红点（原始行 → `logs/mut_<id>.log`） |
|---|---|---|
| M1 | shape：`kFireflyRatio` 8.0 → 0.0 | 源树 **1/41** 红：`test_restir_gi.cppm:4933 CHECK(ratioBounded)`（「kFireflyRatio = 0：≤1 等于把所有邻居压成中心亮度」）｜探针 **43/803** 红：`test_restir_gi_algebra.cppm:3387`（黑中心邻居被压成恰 0）、`:3396`（彩色档 `b/g = -nan`）、`:3403`（单边下半边失效）+ 常量回显 `actual=0 expected=6.8032` |
| M2 | 节点体：门写死 `1u` | 源树 **2/41** 红：`:4909` 要求「按成员给门」那一行恰一处，实得 0；`:4913 gateNotHardcoded`｜探针 **803/803 不红**（它不吃 `.cppm` ⟹ 这一半只有锚点拦得住）｜**画面**：出厂锚 `a7f66306a94ffb6e` → **`64abe685ca2c5fb5`**，交付档静态 `p90 0.8100→0.8097`、`p99.9 6.4974→6.4901`、逐帧全帧均值 6 处不同（`logs/mut_M2_del_static.log` ↔ `logs/k8_del_static.log`） |
| M3 | shape：单边改成**双向**盒（加下界那一支） | 源树 **3/41** 红：`:4870`「原样返回」位置排到缩放之后（309 < 225）、`:4872` 限幅函数里除法 3 条 ≠ 1、`:4874` 出口 3 条 ≠ 2｜探针 **8/803** 红：下界那支在 `luma = 0` 上除零 ⟹ `:3404`「零邻居变成 -nan」、`:3403` 未命中格被改（1 / 1 / 7） |
| M4 | shape：`denoiseFireflyLumaLimit` 去掉 `max(center, floor)` | 源树 **1/41** 红：`:4940` 要求 `max(centerLuma, kFireflyLumaFloor)` 恰出现一次，实得 0｜探针 **10/803** 红：`:3387` 黑中心上限退化成 0（邻居压成恰 0）、`:3390`「中心 0 与 0.0005 的上限不同（0 vs 0.004）」 |
| M5 | atrous：`sum += w * cQ` 回头吃 `cQ0.rgb`（钳了权重、没钳平均） | 源树 **1/41** 红：`:4897 noRawInSum`（「平均或亮度项回头吃了未限幅的那份 ⟹ 钳了个寂寞」）｜探针 **803/803 不红**：算式本身没变 ⟹ 只有源树锚点看得见产品侧接线 |
| M6 | atrous：亮度系数在 pass 里再抄一份（"单一来源"退化成副本） | 源树 **2/41** 红：`:4946` 要求 à-trous 里 `0.2126` 出现 0 次，实得 1；`:4948` `kLumaCoef` 不再是 `kDenoiseLumaCoef` 的别名｜探针 **803/803 不红**（同上） |

六条**都是真跑**：`.slang` 那几条走 `just reflect` + 重编 `rgl_tests`（测试 SPV 的 DEPENDS 里
有 `rtgi_denoise_shape.slang`），M2 走 `just build`（门在 `.cppm` 里 ⟹ 要重编引擎才有画面）。
每条还原后都复验：锚点 41/41 + 探针 803/803 **全绿**、`mutate.py status` 三份文件与快照逐字节相同
（各日志尾段 `--- 还原后复验 ---`）。

**分工有了实测**（上一节"两半"那句原本只是设计意图）：M2 / M5 / M6 三条**只有源树锚点红** ——
它们改的是产品侧接线（哪一格用、门从哪来、系数从哪来），设备探针按定义看不见；M1 / M3 / M4 两条
都红，因为改的是算式本身。**只钉探针**（§6.1.0.10 那批的形态）在这三条上会全绿放过去。

🔴 **本轮第一个工装故障恰好就是"还原没生效还继续跑"**：`/tmp/opencode/p1_firefly/mutate.py`
的还原走 `mutbak/` 快照，而
第一轮扫之前**漏跑 `backup`** ⟹ `restore` 抛 `FileNotFoundError`，shell 端 `>> log 2>&1` 把退出码
吞了继续下一条 ⟹ **变异累积在同一棵树里**（`ratio=0.0` + "双向盒" + "门写死 1u" 同时在场），
且两轮扫在同一段时间**并发**动同一棵树。后果 = 第一轮 M2/M3 的日志作废（留证
`logs/tree_contaminated_at_1532.diff`），六条红点全部来自重跑那轮（`logs/mut_M*_mut.txt` 只截
变异态那一段，不复用整份日志）。两处已改在代码里：`restore` 快照缺失即返回 4、整轮中止；还原改用
`write_bytes` 而不是 `copy2` —— `copy2` 会把**快照的旧 mtime** 带回源文件，ninja 只看 mtime
⟹ "还原后重编"变成 `no work to do`、复验跑的仍是带变异的旧二进制，**看着像锚点没还原成功**。
累积下来的变异是靠"按替换对反向还原"清掉的（`/tmp/opencode/p1_firefly/reverse_mut.py`），清完之后二进制哈希与回读图内容
都对得上（见上面那三条确定性读数）。

#### 门禁（改动在场那批）

改动在场那批（k=8 落地态）：`just reflect` → `just build`（source_checks 与 doc-check 各 0 警告，
见 `logs/knife_restore_build.log` 尾段）→ `just test-gpu` **79 case / 37153 断言全绿**（比回退后的
78 / 36350 恰好多 op24 那一枚 case；`logs/knife_testgpu.log`）→ **`just gates` 五步逐条 ok、
`[gates] 全绿`**（`logs/knife_gates.log`：build / test / tools-check / checks --strict /
rtgi-gate-on 门开冒烟）。

**处置 = 回退**（止损线 = 任务书"若 8/16/4 都只把火点压小、斑块不降 ⟹ 回退"；本刀比那句话还弱：
k=8 连火点都没压出可见差，k=4 压出来了但 A 组不动、p99/p99.9 反升）。改动整份留在仓库外
`/tmp/opencode/p1_firefly/{apply_knife,mutate}.py`（14 条替换，先校验后写｜六条变异）+
`logs/` 与 `/tmp/opencode/p1_firefly/judge_lines.md`（跑前写死的判决线），重开这条路比重写快。

**回退后现场**：`git checkout -- rgl tests`（11 份文件）+ `just build` 之后：`just test`
**1256 case 全绿**、`just test-gpu` **78 case / 36350 断言全绿**、`just gates` **五步全绿**（同一份日志
`logs/revert_gates.log`，16:27–16:31）；三枚出厂锚各**两遍独立进程**逐字复现（default
`a7f66306a94ffb6e`×2、restir `eb35e367f7de1fc7`×2、spatial `54ce5bd9e64d16ef`×2，
`logs/anchors_reverted.txt`）；`build/rgl/rgl` 的 sha256 前 16 位**逐字回到** `before` 那批记的
`b957fa4f552e98e5` ⟹ 回退是内容级的，不是"文件看着恢复了"。

交付档静态与运动三批对照（before / k8 / reverted，`logs/*_del_static.log`、`*_del_motion.log`）：
`p50` `p90` `p99` `块 std max` `p99(第10大)` `mean` `相邻帧` 与运动三量、A/A 自检**全部逐字同**；
唯一动的一格是 `p99.9 = 6.4974 / 6.4974 / 6.4985` ⟹ **同一台量具、同一份源码的运行间散布约
0.017%**，这一格 0.1% 以内的差不能当证据（上一段"交付档静态十格逐字不动"那句据此收窄）。
后果落在 M2 那条读数上：它 `p99.9` 的 −0.11% 虽然大于这个散布，但承重的那半句改用出厂锚那枚 8 位
哈希（`a7f66306a94ffb6e` → `64abe685ca2c5fb5`，逐位判据、无地板）。

可复现性另有两条：把 HEAD 六份文件放进沙箱跑 `/tmp/opencode/p1_firefly/apply_knife.py` ⟹ 与测量时的树**逐字节相同**
（`logs/sandbox_vs_tree.txt` 6/6 ✅，含本轮补的一处注释改写）；回退后 `git apply --check
knife_ff.patch`（901 行）**通过** ⟹ 想重开这条路，落补丁 + `just reflect` + `just build` 就回到现场。
仓库里此后只剩两处改动：**本节所在的 `docs/denoise_shape_plan.md`** 与
`docs/denoiser_completion_plan.md` §3 第 1 条的处置行（既有的 `.opencode/agents/worker.md`
不是本刀的，照原样留着）。

#### 留给下一刀的三条（按本刀读数排）

以下三条都是**负知识**，按"作用域 / 仍然要做的事 / 什么实验会推翻它"三件套写，别读宽。

1. **抽头级邻居钳位在这条链的这一档上不是杠杆**（作用域：`restir=true + restir_spatial=false +
   denoise_shape=true` 那条尾的 à-trous pass；k ∈ {8, 4} 两档实跑、16 与 2 只有离线曲线；判据 =
   同帧 64 静态机位 + 64 帧静态 burst + 16 帧推拉 + 门洞阶跃）。**仍然要做**：P1 第 1 条的火点账
   没结，只是换了要去改的那一环——136× 重尾住在 `rtgi_fixed`（max/p99.9 = 91.6/0.673），到 `rtgi_denoise_accum`
   只剩 15.6× ⟹ 要按住它得去**写 `rtgi_fixed` 那一环**（`restir_resolve` 的 final shading，或
   pack 之前）。那一刀的门也别再叫"去噪刀"：它改的是采样/着色输出，判据要换一套（`rtgi_fixed`
   自己的形状读数 = P0 那批的口径）。**什么实验推翻它**：若在 `rtgi_fixed` 侧压住重尾之后，同一组
   A 组读数还要求空间核补一刀（比如尾后块 std max 反弹），那"抽头钳位无效"就只在"上游没治"这个
   前提下成立 ⟹ 本条须就地改写；或者把 `σ_l` 的来源换掉之后重跑 k=4，A 组开始动 ⟹ 失效的是第 3 条。
2. **别用这条尾的读数给 legacy 尾的病开药**（作用域：只说"两条尾的 A 组绝对值差 22 倍"这件事
   ——denoise 尾块 std max 0.193 / P0 的 legacy 尾 4.31，同一场景同一帧）。**仍然要做**：P0 定案的病灶
   在 legacy 尾，那一档受三枚出厂锚保护 ⟹ 要动它得先谈换代锚（`docs/denoiser_completion_plan.md`
   §4 第 3 条），不是先加杠杆；换到那一档之后本刀的代码可以原样落回（`/tmp/opencode/p1_firefly/apply_knife.py` /
   `knife_ff.patch`），**变的只是门开在哪条尾**。**什么实验推翻它**：若换代锚被批准、且钳位在
   legacy 尾上把块 std max 压下来了，那"回退"这个处置只适用于 denoise 尾，本条要改成"同一把刀两种
   门态"。
3. **"只改邻居进核前的值"这一族被 `σ_l` 挡在门外**（作用域：当前权重式
   `exp(-ΔL²/2σ_l²)`、`σ_l = sqrt(m2−m1²)+eps` 取自**本像素自己**的时域方差，且本批 k=8/k=4 的
   命中面 0.33% / 3.55% 都试了）。机理见上面「为什么没用」第 2 条，这里只留一句：`σ_l` 取的是
   **本像素自己**的时域标准差，钳位改不动它 ⟹ 该下的权重本来就下溢到 0。**仍然要做**：真有杠杆的两处是改 `σ_l` 的**来源**（P1 第 2 条的逐像素方差 mix）或改
   **时域**那一环的盒（§6.1.0.6）。本轮新增的可用事实：斑块那笔账的时间顺序已经量出来（自相关
   时域 +0.164 ≫ à-trous +0.050 ≫ 上采样 +0.007，见上面那张阶段表）。**什么实验推翻它**：若方差
   mix 把 `σ_l` 换成邻域口径后，同一批钳位开始让 A 组下降（阈值：≥5%），那本条失效的是"挡在门外"
   这半句，钳位要重新排队——**先跑方差 mix，再回来重跑本批的 A 组表**，不要顺手加回来。

### 6.1 第二刀（2026-11-10，RELAX-like temporal 接图）

- 图形态（**由 `tests/test_render_graph.cppm` 的 `rtgi.denoise_shape 的门控` 那条用例现测**：
  临时加 MESSAGE 打印、取数后已还原文件）：
  - 门开（`restir=true / denoise_shape=true / spatial=false`）= **22 pass / 38 附件**（已被 6.1.0 的
    23/40 取代）；
  - 对照档（`restir=true / denoise_shape=false`）= **18 pass / 31 附件**；
  - 出厂档（全关）= **14 pass / 20 附件**。
  ⟹ 本刀的差值 = **+4 pass**（pack / temporal / unpack / commit）、**+7 附件**
  （六张 storage + 一张 history）。
- 门禁：`just build` RC=0、`just test` **1208/1208 用例 / 516596 断言**全绿、
  `just checks --strict` RC=0（style 0 警告 / doc-check 0 警告）。
- 门开运行期（`just shot --start-frame 16/64`，`restir=true / spatial=false / history=8 /
  denoise_shape=true`）：**PASS errors=0**，`warnings=1` 是既有的天空亮格/美术灯方向不一致；
  日志确认 `pack（四出）→ temporal（读 hist）→ atrous（m1/prev=accum）→ unpack → upsample`。
- 🔴 **接图首版发现并修掉一个真实 bug**：round0 的 `g_m1` 已换成 `denoise_accum`，但 `g_prev`
  仍绑 `rtgi_fixed`。à-trous 用 `g_m1` 算中心亮度 `lumaC`、用 `g_prev` 取中心颜色 `cQ`，
  中心 tap 的亮度项变成 `exp(-(luma(cQ)-lumaC)²/2σ²)`，两者不同图 ⟹ 中心被误杀。
  实测 p50 58.5→33.4、纯黑 30.8%；修法 = round0 的 `g_prev` 也读 `denoise_accum`（节点体
  `rtgi_realtime_denoise.cppm`），修后 p50 58.6、纯黑 0.088%。图侧只声明 m1 一条边，`g_prev`
  的槽不在编译期判据里——这是本刀最贵的教训。
- **64 帧静态 burst（用户机位，start_frame=128；单位 LSB）**：

  | 臂 | 白墙 p99 | 白墙 W8 | 门板 p99 | 全图 p99 | 全图 W8 | 全图均值 |
  |---|---:|---:|---:|---:|---:|---:|
  | denoise_shape=false（ReSTIR+旧尾） | 0.789 | 0.481 | 1.292 | 2.106 | 0.726 | 128.24 |
  | +最小 EMA（只累积 m1） | 1.598 | 0.169 | 0.861 | 1.860 | 0.260 | 127.86 |
  | +EMA 累积 m1 **和 m2**（最终） | **0.418** | **0.146** | **0.361** | **0.431** | **0.167** | 127.84 |

  读数解读（第三刀后的最终档）：
  - 只累积 m1 时低频 W8 下降、但白墙 p99 反升；把 m2 也按同一个 alpha/同一组 disocclusion
    累积（`denoise_accum2`/`denoise_hist2`，**rgba32f**，与 `fixed2` 同精度）后，白墙 p99 从 1.598
    降到 0.418、全图 p99 2.106→0.431，W8 保持 0.146/0.167。⟹ m1/m2 口径不一致就是那条
    p99 反升的根因；这组读数同时验证了“只修 m1 不够”。
  - 均值略暗：白墙 −0.15 / 门板 −0.65 / 全图 −0.40 LSB。尚未定因（历史拒绝/边缘/EMA 初始相位
    都可能），下一刀带 history length/confidence/邻域 clamp 时一起量；**不是“能量已对平”的结论**。
  - 这仍是**实验门**（默认 false）；它比“无 NRD 的 ReSTIR 尾”明显好，但还不能拿来宣布
    “ReSTIR 可替换 EMA”——EMA 的白墙 p99 0.378 / W8 0.064 仍是更低的一档。
- 门关态逐位不变仍是**构造性**的（七张附件不申报、三条 pass 与 commit 不插、节点体不注册），
  但门开态不再与门关逐位相同——第一刀那条锚在门开态已随 temporal 作废。

### 6.1.0.12 P2 的 P0：**细节保真度量具**（面内中频带）+ 四臂阶段表与归因（2026-11-15；**只做诊断，零代码改动**）

**要回答的问题**（用户裁决给的口径）：`restir+denoise 尾` = 可用，只剩「略微模糊」。
而 P0 的**配对边宽**已证明尾后边**没有**被糊宽（三条臂都 = 3.0 全分辨率当量像素，
`/tmp/opencode/p0_raw/edges.json`）⟹ 「略微模糊」不在边宽上，在**面内细节 / 微对比**上——这一维
此前**仓库里没有任何读数**。本刀只回答：**模糊是哪一个阶段丢的、丢的是哪个频段、丢了多少**。
没有这个读数，P2 的 specular 分离 / full-res 都是猜的。

`rgl/` 与 `configs/` **一字未动**；量具与全部读数落仓库外 **`/tmp/opencode/p2_detail/`**
（`README.md` = 文件清单与复现；**口径只写在一处 = `/tmp/opencode/p2_detail/detail.py` 的文件头**，本文只指过去不复抄公式）。

#### 6.1.0.12.1 量具（一句话）与五条自证

`DCR`（细节对比保留度）：对附件的 Rec.709 luma 先**两级去脉冲**（3×3 中值 → 2×2 均值），取
**中频带** `band = S(d,r_s) − S(d,r_b)`（`S` = 可分离盒平滑跑 2 遍 = 帐篷核；全分辨率列半径
(1,4)、半分辨率列 (1,2)），报 `DCR_rms = rms_mask(band) / mean_mask S(d,r_b)` —— **除以局部均值**，
所以亮度/曝光/域的量级差不进这个数。`DCR_med`（逐像素比值的 p50）只当分布形状诊断列，**不是判据**
（判据 1 给出实证：`med` 在尾前那一格对噪声敏感 71%，`rms` 同处 15%）。

🔴 **算子不是先定下来再找证据的**：第一版（只中值 + (1,3)）的**阳性锚点红**——对交付档做 3×3 盒模糊，
`DCR_rms` **反涨 3.05%**（把「糊」读成「清晰」= 量具作废）。`/tmp/opencode/p2_detail/anchor_diag.py` 的分波长能量账给出机理：
盒模糊把 λ≈2 的能量**重分布**进 λ≈5–6，而当时带通在 λ=5 还有 0.171 通过率。⟹ 补「2×2 均值」把
**自有 λ=2 钉成恒等零点**（线性带通在那儿只能衰减 = 一直在漏；2×2 均值在该波长上是与内容无关的
恒等零）。选型表 = `operator_selection.json`（**8 个候选 × 判据 1/2 逐条实测**）：

| 候选（去脉冲 / 全分辨率｜半分辨率 半径对） | 阳性 keep r1 | r2 | 判据 1 maxΔ | 全判据 |
|---|---|---|---|---|
| 中值 / (1,3)｜(1,2) | **1.0305** | **1.0232** | 17.71% | ❌ r1 反涨 |
| 中值 / (1,4)｜(1,2) | **1.0131** | 0.9955 | 17.71% | ❌ r1 反涨 |
| 中值 / (2,4)｜(1,2) | 0.9669 | 0.9063 | 17.71% | ✅ |
| **中值+2×2 / (1,4)｜(1,2)（定稿）** | 0.9904 | 0.9483 | 15.34% | ✅ |
| 中值+2×2 / (1,4)｜(1,3) | 0.9904 | 0.9483 | **9.26%** | ✅ |
| 中值+2×2 / (1,3)｜(1,2) | 0.9919 | 0.9463 | 15.34% | ✅ |
| 中值+2×2 / (2,4)｜(1,2) | 0.9641 | 0.8967 | 15.34% | ✅ |
| 中值+2×2 / (2,5)｜(1,3) | 0.9721 | 0.9179 | 9.26% | ✅ |

**为什么定稿不选噪声余量更大的 `|(1,3)`（9.26%）**：半分辨率列换 (1,3) 会把通带整体推向更粗的 λ，
而「面内细节」正在短波那一侧。余量小这件事**不靠说理了结**，靠**伴生带**（全列 (2,4) / 半列 (1,3)）
把每条 keep 都在另一把尺子下重算一遍（`/tmp/opencode/p2_detail/companion_keeps.py` 现算，**13 条 keep 全部换带重算**）：
时域 0.9705→0.9882、à-trous 0.8178→0.8457、B 尾 0.8343→0.8715、A 的 à-trous 0.6533→0.7302、
D 时域 0.8420→0.9044、边际往返 C 0.9888→0.9541 / A 0.9783→0.9463 / B 0.9824→0.9523、
C/A 成品 2.7375→2.7922、C/B 0.9223→0.9385 ⟹ **方向全部同向**，最大偏离 11.8%（A 的 à-trous）。
🔴 **唯一一条跨带翻符号的**：上采样「引擎联双边 / 最近邻」定稿带 1.0053 / 伴生带 0.9899 ——
两边都 ≈1.00 ⟹ 该级的读数本来就是零，不构成矛盾，但**记下来**（别再拿"上采样略涨"当发现）。

**五条自证的数**（每条都给落盘物，主 agent 复核方式是打开那个文件）：

1. **只量结构不量噪声**（阈值 20%）——两半都跑。
   · 真数据半边 = **C 臂（`restir_history=8` 默认）vs D 臂（同一份配置只差这一枚键写 0 = k4n，
     无 ReSTIR 时域历史）**，逐附件 `DCR_rms` 之差：`rtgi_fixed` **15.34%**、`rtgi_denoise_accum`
     **0.08%**、`rtgi_diffuse` **1.38%**、`rtgi_diffuse_full` **1.54%** ⟹ **全过**，且**余量几乎全在
     去噪之后**（≤1.5%）；唯一勉强的是 `rtgi_fixed` 那一格——它本身就是 1 格脉冲主导的图
     （脉冲占比 C 0.01525 vs D 0.03918 = **2.56×**，而块 std max 只差 2.8567 vs 2.8731）——那一格离 20% 的线只剩 4.66 个百分点，别把 15.34% 说成「余量」。
     换前处理的账：`median3` 17.71% → `median3+2x2` **15.34%** → 粗一档带 9.26%（落盘 `noise_pair.json`）。
   · 频段半边 = 算子（**含去脉冲那两级**）直接吃正弦光栅、4 个亚相位取包络（`band_response.txt`）：
     恒等零点自有 λ=2、3 → **0.000**；全分辨率列 (1,4)p2 峰在 λ=10（0.710）、通带（≥0.4×峰）λ∈[6,22]；
     半分辨率列 (1,2)p2 峰在自有 λ=6（=12 当量像素）、通带自有 λ∈[5,16] = **10–32 当量像素**。
2. **阳性锚点**（已知箱式模糊 ⟹ 必须单调下降 + 幅度可复现）：
   全分辨率列 `A_delivery/rtgi_diffuse_full` 0.021968 → r=1 **0.021756**（keep **0.9904**）→
   r=2 **0.020831**（keep **0.9483**），两次独立计算**逐位**相同；半分辨率列 `A_delivery/rtgi_diffuse`
   0.015880 → **0.014231**（keep **0.8962**）→ **0.011901**（keep **0.7495**）。
   ⟹ 标度在这里（**同一张表内**才可比）：半分辨率列上，本刀量到的最大单级损失（à-trous **0.8178**）
   落在「一次 3×3 盒（0.8962）与一次 5×5 盒（0.7495）之间」⟹ 相当于把整个面内区再糊一次 3×3~5×5。
3. **阴性锚点**：同图重算 / 与自己的**字节副本**比 ⟹ `DCR` **逐位相同**（`repr_rms` 两边同为
   `"0.021968059618161406"`，`recompute_bits_equal` 与 `byte_copy_bits_equal` 均 true）。
   流水线级别的跨进程复现另有两条：p2 与 p0_raw 两批**重叠的 16 枚 `.bin`**（A 4 + B 5 + C 7）
   **逐枚 sha256 全同**（18:3x 现核）；本刀在
   18:15–18:20 **重跑整条流水线**（6 脚本 `rc=0`，4m26s）后 **9 份读数 JSON 与首轮逐字节相同**，
   18:23 重构 `/tmp/opencode/p2_detail/detail.py`（掩膜中间量拆成 `_mask_arrays` / `to_half`，`build_mask` 变薄壳；
   **只搬代码不改算式**）之后重跑：**9 份 JSON 仍逐字节相同**、掩膜本体
   `5eef91ebf96d5f3f` / `a8efcf3208ab4a28` 不变（`stage_x_band` / `shares` 两条有显式 `rc=0` 回显；
   `operator_select` / `tables` / `footprint_emul` 三条的 rc 回显被后台 shell 截断，凭据 =
   输出 mtime（18:27:04 / 18:27:58 / 18:28:12）均**晚于**重构时刻 18:23:31 且与重构前逐字节相同）。
   原始 stdout = `/tmp/opencode/p2_verify/{rerun,post_refactor,pr2,pr3}_*.log`。
4. **区域掩膜从几何来**（`_mask_arrays`，三条判点**没有任何亮度阈值**）：有效 =
   `gbuffer_position != 0`；轮廓 = 相邻像素**相对 viewZ 跳** >5%（viewZ 由 manifest 的相机
   position/target + renderOrigin 把渲染相对位置投到视向）；折角 = 相邻**法向夹角** >30°
   （oct 解码后点积）；有效/无效交界本身算轮廓；并集后 Chebyshev 膨胀 2 全像素。
   **占屏账**（`mask_info.json`）：本帧有效几何只占屏 **34.27%**（其余 65.73% 未写 = 天空/无效），
   离边过滤后 **9.78% 屏 = 有效几何的 28.52%**（90088 px）；半分辨率列 8.86% 屏（20416 px）。
   剔除理由分解（像素对）：**法向折角 119939** / 深度跳 14306 / 轮廓 4904。
   四臂的 `gbuffer_position` / `normal` / `ao` **逐字节相同**（`92a6943b…` / `15af62da…` / `a841493b…`）
   ⟹ 掩膜与臂无关，比值不会被区域选择带偏。
   **两档敏感性**：① 阈值换档（dilate 1/2/3）四条 keep 散布 ≤**2.6%**、法向 20°/45° 档 `DCR` 变
   ≤0.2%；② **换成"被剔掉的那条带"和"含边的全部有效几何"重算**（`/tmp/opencode/p2_detail/mask_sweep.py`，18:25 现跑）——
   C 的 à-trous keep：面内 **0.8178** / 被剔带 **0.7900** / 含边全部 0.8228；A 的 à-trous keep：
   0.6533 / 0.7370 / 0.6949；时域 keep：0.9705 / 0.9594 / 0.9659
   ⟹ **掩膜不是盲区**：剔掉的那条带上同一级拿走的**更多**（21.0% vs 18.2%），所以定稿读数是
   **保守下界**；「哪一级最狠」的排序在三档掩膜下不变（落盘 `mask_sweep.{json,txt}`）。
5. **半/全分辨率不混算**：半分辨率列自有网格 + (1,2) + `mask_half`；全分辨率列 (1,4) + `mask_full`；
   **两列通带不同**（上表），跨表**只有一条合法路径** = 半分辨率图重采样到全分辨率网格、
   再用全分辨率那把尺子重算（= 表 2 的「×上采」行，双线性 / 最近邻 / ×2 三种都给了）。

#### 6.1.0.12.2 采集（四臂，绝对帧 64、静态机位、串行同批）

`/tmp/opencode/p2_detail/run_arms_p2.py`（**复用** p0_raw 的驱动本体）经 `/readback` 逐臂落 `.bin`；配置目录 `cfg_<臂>/`
从仓库 `configs/` 复制，只写 `restir` / `denoise_shape` /（D 臂）`restir_history`：

| 臂 | `restir` / `denoise_shape` | 别的键 | 取用附件 |
|---|---|---|---|
| `A_delivery` | false / false | 交付档 | `rtgi_fixed` `rtgi_diffuse` `rtgi_diffuse_full` |
| `B_restir_legacy` | true / false | legacy 尾 | 同上三枚 |
| `C_restir_nrd` | true / true | **主对象** | `rtgi_fixed` `rtgi_denoise_radiance` `rtgi_denoise_accum` `rtgi_diffuse` `rtgi_diffuse_full` |
| `D_restir_nrd_k4n` | true / true | **只有** `restir_history = 0` | 同 C |

四条**跑出来的**一致性核对：`diff` 只有一枚键（B↔C 仅 `denoise_shape`、C↔D 仅 `restir_history`）；
四臂 `manifest.json` 的 `frame` 全 = **64**、相机与 renderOrigin 全同；四臂 `errors=0`；
**B 与 C 的 `rtgi_fixed` 逐字节相同**（sha256 前 16 位都是 `9ed10b6d0cbc6287`）⟹ 「同输入、两条尾」
是**配对**对照而不是两条独立臂；`rtgi_denoise_radiance` 与 `rtgi_fixed` **rgb 全等、只有 alpha 不同**
（pack 把 `.w` 写成假 hitDist 0.5）⟹ 只看 luma 的量具里这两行必须同值，表 1 里
`denoise_radiance/fixed` = **1.0000** 就是量具在真数据上的**内部对照**（读不到 1.0000 = 脚本自己错了）。

#### 6.1.0.12.3 表 1 · 半分辨率列（640×360 / 半径 (1,2) / 掩膜 20416 px）

`keep` = 相对上一级；`伴生` = 粗一档带 (1,3) 的同一条比值。噪声列口径 = P0 的 `/tmp/opencode/analyze.py` 同一把。

| 阶段（臂/附件） | `DCR_rms` | keep | 伴生 | 块 std max | p99.9 | 脉冲占比 | mean |
|---|---|---|---|---|---|---|---|
| C `rtgi_fixed`（**结构上界**，含 1px 脉冲） | 0.053444 | — | — | **2.8567** | 0.6725 | 0.01525 | 0.0673 |
| C `rtgi_denoise_radiance`（pack 恒等 = **内部对照**） | 0.053444 | **1.000** | 1.000 | 2.8567 | 0.6725 | 0.01525 | 0.0673 |
| C `rtgi_denoise_accum`（**时域** `rtgi_denoise_temporal`） | 0.051865 | **0.9705** | 0.9882 | **0.3113** | 0.5917 | 0.00912 | 0.0667 |
| C `rtgi_diffuse`（**à-trous 5×5×3** 后） | 0.042417 | **0.8178** | 0.8457 | **0.1740** | 0.4559 | 0.00720 | 0.0651 |
| B `rtgi_fixed`（与 C **逐字节同**） | 0.053444 | — | — | 2.8567 | 0.6725 | 0.01525 | 0.0673 |
| B `rtgi_diffuse`（legacy 尾一步到尾） | 0.044590 | **0.8343** | 0.8715 | **2.8506** | 0.4955 | 0.00926 | 0.0649 |
| A `rtgi_fixed`（= **legacy 时域**输出） | 0.024306 | — | — | 0.5829 | 2.5013 | 0.00306 | 0.3038 |
| A `rtgi_diffuse`（**同一把** à-trous） | 0.015880 | **0.6533** | 0.7302 | 0.5232 | 1.4318 | 0.00042 | 0.3035 |
| D `rtgi_fixed`（k4n：ReSTIR 时域窗 = 0） | 0.061644 | — | — | 2.8731 | 0.9047 | **0.03918** | 0.0673 |
| D `rtgi_denoise_accum` | 0.051905 | **0.8420** | 0.9044 | 0.3130 | 0.5872 | 0.00909 | 0.0667 |
| D `rtgi_diffuse` | 0.041833 | 0.8060 | 0.8351 | 0.1741 | 0.4505 | 0.00679 | 0.0651 |

**读法**：C 链上**时域只拿走 3.0%**（0.9705）、**à-trous 拿走 18.2%**（0.8178）——一步顶六级。
「A 的 `rtgi_fixed` 已是时域输出」是**代码事实**：legacy 路径那一格的写者是
`rgl/shaders/restir_resolve.comp.slang`，restir 臂那一格由 `restir_resolve.comp.slang` 写
⟹ A 臂 `fixed→diffuse` **就是纯空间那一步**。而「同一把 à-trous」也是**代码事实**：两档走
**同一份** `rtgi_atrous.comp.spv` 与同一组 step，`denoise_shape` 只换**喂哪三张图**
（`rgl/frame/rtgi_realtime_denoise.cppm` 的 `atrousInputNames(stage.prevName, denoiseShape)`，
step 1/2/4 见 `rgl/base/pass_vocabulary.cppm`）⟹ **同一把 à-trous、四臂各算各的比值**
（分子分母同域同网格同掩膜 ⟹ 域差被除掉）：

| à-trous 那一步的 keep | A 交付档 | B legacy 尾 | **C denoise 尾** | D（输入噪声 2.6×） |
|---|---|---|---|---|
| 定稿带 / 伴生带 | **0.6533** / 0.7302 | 0.8343 / 0.8715 | **0.8178** / 0.8457 | 0.8060 / 0.8351 |

⟹ **C 的空间级并不比交付档更狠**（交付档自己那一步拿走 34.7%，C 拿走 18.2%）——「C 的核开太大」
这个嫌疑被读数排除。同一枚对照也给出**价签**：C 的 à-trous 把块 std 从 0.3113 压到 0.1740（**−44%**），
而 B 的 legacy 尾一整条下来块 std 几乎不动（**2.8567 → 2.8506**）⟹ 那一记 18.2% 是**拿细节换噪声**，
B 不付这笔钱所以也没降噪（用户判它「完全不可用」，与读数同向）。

#### 6.1.0.12.4 表 2 · 全分辨率列（1280×720 / 半径 (1,4) / 掩膜 90088 px）

| 图 | `DCR_rms` | 相对 | 块 std max | p99.9 | 脉冲 | mean |
|---|---|---|---|---|---|---|
| **C** `rtgi_diffuse_full`（成品） | **0.060138** | — | **0.1930** | 0.4458 | 0.00276 | 0.0650 |
| C `rtgi_diffuse` **双线性**上采 | 0.060061 | 引擎联双边 / 双线性 = **1.0013** | 0.1869 | 0.4294 | 0.00098 | 0.0651 |
| C `rtgi_diffuse` **最近邻**上采 | 0.059821 | 对最近邻 = 1.0053（**换带翻符号** 0.9899） | 0.1933 | 0.4559 | 0.00474 | 0.0651 |
| C `rtgi_diffuse` **双线性×2**（多抹一次） | 0.059359 | 0.988 | 0.1837 | 0.4220 | 0.00081 | 0.0651 |
| C `rtgi_diffuse_full` **再半分辨率往返** | 0.059467 | **边际往返 = 0.9888** | 0.1848 | 0.4208 | 0.00081 | 0.0650 |
| **A** `rtgi_diffuse_full`（**交付档参考**） | **0.021968** | C/A = **2.7375** | **0.5167** | **1.4258** | 0.00030 | 0.3038 |
| A + **同一把 3×3 盒** / C + **同一把 3×3 盒** | 0.021756 / 0.059950 | 同后处理后 C/A = **2.7555** | 0.5008 / 0.1863 | 1.4194 / 0.4222 | 0.0002 | ~0.30 / 0.065 |
| **B** `rtgi_diffuse_full`（legacy 尾） | **0.065201** | C/B = **0.9223** | **4.3080** | 0.4742 | 0.00338 | 0.0649 |
| A `rtgi_diffuse` 双线性 / 最近邻 / ×2 上采 | 0.020143 / 0.020225 / 0.019852 | 往返 0.9783 | 0.4953 / 0.5097 / 0.4877 | ~1.42 | 0.0008 | 0.3035 |
| B `rtgi_diffuse` 双线性 / 最近邻 / ×2 上采 | 0.065068 / 0.065190 / 0.064017 | 往返 0.9824 | 3.5452 / 5.6955 / 2.5853 | ~0.44 | 0.0011 | 0.0649 |

🔴 **A 行不能读成「交付档比 C 糊 2.7 倍」**：`rtgi_diffuse_full` 在 **A 臂装入射 L**、在 B/C 装
**出射 radiance**（×BRDF·vis），消费侧 `readRtgiFinalBrdf` 分岔（P0 定案的**域差**，
`docs/denoiser_completion_plan.md` §6）。`DCR` 除以局部均值只除掉**量级**，除不掉出射域多出来的
**albedo 调制** ⟹ 跨臂**绝对值**系统性偏袒 ReSTIR 臂。所以本刀主判据一律是**同臂、相邻两级之比**；
A/C 并排只作参考并标出偏袒方向（两臂过**同一把 3×3** 之后比值 2.7375→2.7555，方向不变）。
A 的噪声底（块 std max **0.5167**、p99.9 **1.4258**）**高于** C（0.1930 / 0.4458）——
「交付档更噪」与「交付档带内对比更低」是同一枚硬币的两面（EMA 尾也在抹），本刀**不据它排交付档**。

**上采样这一级实测 ≈ 不吃细节**：引擎的联合双边与**普通双线性**同网格同尺子比 = **1.0013**
（掩膜三档 1.001–1.023、伴生带 1.0174、对最近邻那条在 1.00 两侧翻符号）⟹ **滤波器损失读不出来**。
**半分辨率网格本身**只能探边际（在已到全分辨率的成品上再打一次 2×2 降 + 双线上）：
C **0.9888** / A 0.9783 / B 0.9824 ⟹ 在**已被去噪抹平**的图面上再付一次网格代价只值 ~1%。

#### 6.1.0.12.5 丢的是哪个频段（`stage_x_band.json`，逐级每档保留率）

半分辨率链，λ 已 ×2 折成**全分辨率当量像素**；每档 = 单遍盒半径 r=λ/2 刚能挡住的那部分能量
（**先去脉冲再算** ⟹ 短波档已不含 1 格脉冲）：

| 当量 λ（全像素） | 4 | 8 | 12 | 16 | 24 | 32 | 48 |
|---|---|---|---|---|---|---|---|
| **时域** `fixed→accum` | 0.747 | 0.903 | 0.983 | 1.004 | 1.003 | 1.000 | 1.002 |
| **à-trous** `accum→diffuse` | **0.454** | **0.743** | **0.858** | **0.886** | 0.912 | 0.947 | 0.982 |

⟹ **时域只吃带通下沿**（λ≤8 当量像素；λ≥12 在 1.00 附近摆动 = 同一张图两次数）——「静态图里时域
只该引入慢变」**被读数支持**。**à-trous 吃整条带**，越短越狠（λ=8 拿掉 26%、λ=16 拿掉 11%），
且**连 λ=32–48 也压掉 2–5%**（与块 std 0.311→0.174 同向 ⟹ 它同时在削低频斑块，不是纯高频操作）。

#### 6.1.0.12.6 归因（占比 + 四条候选）

à-trous 的真实支撑（代码事实：5×5 孔洞核 `offset ∈ [-2,2]×step`、step 1/2/4，见
`rtgi_atrous.comp.slang:158` 与 `pass_vocabulary.cppm:236`）= **75 抽头、复合支撑 ±14 半像素
= ±28 全像素当量**。⚠ 该 shader 头注释写「3 轮等效 9×9」，只数了单轮最大偏移（8），与复合支撑
不一致——**注释漂了**，本刀不改代码，只登记在这里。

链上乘积（C 臂 `fixed → diffuse_full`，逐因子同表同域）= `0.9705 × 0.8178 × 1.0013` = **0.7947**；
按 `-ln(keep)` 分份额（`attribution_shares.json`）：

| 阶段 | keep | **占总损失** | 一句话 |
|---|---|---|---|
| **à-trous**（5×5×3，支撑 ±14 半像素 = ±28 全像素当量） | 0.8178 | **87.5%** | 主账 |
| **时域 EMA**（`rtgi_denoise_temporal`，10 帧窗） | 0.9705 | **13.1%** | 只吃 λ≤8 |
| **上采样滤波器**（联双边 vs 双线性） | 1.0013 | **−0.6%** | 读数上为零 |
| 半分辨率网格（边际往返，**不进乘积**） | 0.9888 | — | 见下「不正交」 |

⚠ **这四条不正交**：占比只在「链上哪一级」这个意义下成立——à-trous 就跑在半分辨率网格上，
所以那 87.5% 是「**à-trous 支撑 + 半分辨率网格**」的**合并**账。把网格单独摘出来只有一条路
（在已是全分辨率的成品上再打一次网格 = 0.9888），那是**边际界**，不是绝对代价：链上那一级的绝对
代价需要一枚**全分辨率 GI 参考**，本判据给不出。⟹ 正文只说「模糊主要是 à-trous 这一级拿走的」，
**不说**「半径就是元凶」。

**半径是不是元凶？离线盒模糊对拍给了硬答案**（`footprint_emul.json`：同半径**纯盒**直接作用在
à-trous 的真实输入 `rtgi_denoise_accum` 上，自有半像素）：

| 纯盒半径 | r=1 | r=2 | r=4 | r=7 | **r=14（= 复合支撑）** |
|---|---|---|---|---|---|
| keep | 0.908 | 0.732 | 0.427 | 0.241 | **0.106** |

引擎 à-trous 实测 keep = **0.8178** ≫ 同复合支撑纯盒的 **0.106**（连一半支撑的 r=7 也只有 0.241）
⟹ **它根本不是「一趟大平均」**：深度 / 法向 / 亮度×方差**三门边缘停止在大量拒混**，那 18% 是
「它愿意混的那部分」的代价。⟹ **缩半径不是便宜杠杆**（纯盒 r=2 就只剩 0.732 = 只靠缩半径保细节
等于放弃降噪）。A/B 两臂同一把对拍同形（r=7 时 0.243 / 0.237）。

#### 6.1.0.12.7 候选排序（只排序，**本刀不实现任何东西**）

| # | 候选 | 读数依据 | 修法（一句话） | 代价 | 会不会把噪声换回来 |
|---|---|---|---|---|---|
| **1** | **à-trous 的引导判点（σ / 三门松紧）重扫**——**不是**缩半径 | 占总损失 **87.5%**；同复合支撑纯盒只留 **0.106**、引擎留 **0.818** ⟹ **判点决定混多少**；掩膜三档下这一级都是最狠的一级 | 把深度/法向/亮度×方差三门阈值在**新判据**下重扫，验收线「`DCR`↑ **且** 块 std ≤ 现档 1.2×」 | **最小**：四枚阈值现在是 `rtgi_atrous.comp.slang:106–115` 的 `static const`（`kSigmaDepth=0.001` / `kSigmaNormal=0.05` / `kSigmaLumaK=1.0` / `kSigmaLumaEps=0.001`，**不在 push 也不在配置**）⟹ 改常量 + reflect + build 即可扫（先例 = §6.1.0.11 的换档循环）；不动数据面、不加附件 | 🔴 **会**——这一级就是噪声底的主要来源（0.3113→0.1740，−44%）。必须与噪声列**同批**读 |
| **2** | **specular 分离（diffuse/spec 各自带通）** | 本刀量的是 **combined**：spec 细节与 diffuse 噪声**共用一把尺子**，所以 87.5% 里有多少是「spec 被 diffuse 的核拖走」**测不出**——这是**量具的边界**，不是结论 | 按外部 NRD 的 split + `demod`→`remod` 形状把两路分开滤 | 中—大：`rtgi_resolve` 的 split 与 rtgi_nrd_adapter/external_unpack 已有形状可借，但要 2 枚附件 + 2 条 pass | 🔴 **会**（每路样本数减半）⟹ 先做 #1 再谈 |
| **3** | **full-res 尾（换网格、核不变）** | 链上 à-trous 那一级 = 支撑**与**半分辨率网格的**合并**账（87.5%）；网格**单独**份额只探到边际 **0.9888**（A 0.9783 / B 0.9824）= 下界 | 尾在全分辨率跑，半径按**等物理面积**折成 28 格（或按等抽头数 = 14 格） | 大：全分辨率 5×5×3 抽头量 ×4 + 附件代际。**但**引导不必新建：à-trous 现在就读**全分辨率** `g_depth`/`g_normal`（`q*2` 采样）⟹「需要全分辨率引导」这条常见理由是**错的** | **等面积版不换、等抽头数版换** |
| **4** | **上采样权重（联双边 → 更保边）** | keep **1.0013**（掩膜三档 1.001–1.023、伴生带 1.0174）——**这一级没有可拿的细节** | **不做** | — | — |
| **5** | **时域窗长 / alpha** | keep **0.9705**，频段账显示只吃 λ≤8、λ≥12 逐字不动；**D 臂（history=0）同处掉到 0.8420** ⟹ 那 3% 不是时域在动结构，是它在**吃噪声** | **不动** | — | 🔴 **减窗必换**（脉冲占比 0.01525 → 0.03918 = 2.56×） |

**「便宜且不换回噪声」的那一条**：按本刀读数，**四条里没有一条**同时满足「便宜」+「不换回噪声」——
唯一在带通里白送的级是 #4 上采样，而它**本来就没在吃细节**（1.0013）。最便宜的可动旋钮是 **#1 的
三门阈值**（单文件、无新附件、可把 `DCR` 与块 std 一并挂进判据），但它的代价明确写着**可能换回噪声**。
⟹ 这就是 P2 的真实形状：**没有免费的那一刀**，只能按 `DCR` 与块 std 两列同批挑折中点。

#### 6.1.0.12.8 边界与未做（下一条量具该补什么）

- **不能定**「C 相对**交付档**糊在哪」：唯一合法的跨臂比较是同臂比值，而它说交付档自己的空间那一步
  拿走**更多**（0.6533 vs 0.8178）；绝对值被域差污染（§6.1.0.12.4 的 🔴）。⟹ 要回答用户那句
  「略微模糊」需要一枚**同域参考**：要么给 A 臂也读**出射域**那枚附件（= 改读回语义 = 代码改动，
  本刀按「不改代码」的约束不做），要么走 `imgqa` 闭式解/区域归因在交付图上定「这块面内**该**有多少微对比」。
- **带通覆盖不到的那一侧**：定稿带通只覆盖 λ≈6–22（全分辨率列）/ 10–32（半分辨率列）当量像素。λ 更长那一侧
  用**频段账**探过：à-trous 在 λ=32–48 只拿 2–5% ⟹ **不支持**「模糊是更大尺度的平坦化」。
  λ<6 那一侧被去脉冲钉死（恒等零点），本刀**看不见**，也不该拿来解释面内微对比。
- **掩膜只覆盖屏 9.78%**（有效几何的 28.52%），剔掉的是法向高频那一堆；`mask_sweep` 已证明这使绝对
  读数**偏保守**而非偏乐观（被剔带上同一级拿得更多）。
- **域**（`rtgi_diffuse_full` 入射 L vs 出射 radiance）、**单帧单机位**、**没有 specular 通道**、
  **没有全分辨率 GI 参考**：四条都是量具边界，登记在案，不在本刀修。
- **现场自证**：`rgl/` 与 `configs/` 一字未动；出厂锚 `just shot --start-frame 64` **连跑两次**均
  `a7f66306a94ffb6e5157a60a18e6a7f3e6b7342e6e4131ea36babf796381baff` = 出厂逐位锚（落盘
  `/tmp/opencode/p2_detail/anchor_recheck.txt` + 两份 PNG 副本）；出场 `just test` **1256/1256 通过 /
  0 失败 / 78 跳过（520368 断言）**、`--only style` 与 `--only style --strict`、`--only doc` 全部
  **0 警告 0 ERROR**（日志在 `/tmp/opencode/p2_verify/`）。
- 🔴 **本节每个数都过了一遍自动对账**：`/tmp/opencode/p2_detail/audit_doc_numbers.py` 把正文里的
  **54 项**承重数字（两张表 / 归因份额 / 判据 1–4 / 盒模糊对拍 / 频段账 / 候选数）逐条与落盘 JSON
  对值，**54/54 全过**（输出 = `/tmp/opencode/p2_verify/audit_run.txt`）。
  ⟹ 这条是给「子 agent 把预期写成读数」这个失败模式准备的：正文改一个数，脚本就得红。
  ⚠ 本目录 17:2x 那一版把锚的凭据写成 `anchor_shot.log`，而**那个文件里没有任何 sha256**
  ——那是一笔**没留落盘物的读数**，已就地更正（`README.md` 已改指 `anchor_recheck.txt`）。
- **落盘物清单**：`detail_tables.{json,txt}`（两张表 + 频段账 + 归因）· `attribution_shares.json`
  （占比）· `anchors_detail.json`（判据 2/3 + 掩膜阈值敏感性）· `mask_sweep.{json,txt}`（判据 4 的
  换档重算）· `noise_pair.json`（判据 1 真数据半边）· `band_response.{json,txt}`（判据 1 频段半边）·
  `operator_selection.json`（算子选型 8 候选）· `footprint_emul.json`（盒模糊对拍）·
  `stage_x_band.{json,py}`（逐级每频段）· `/tmp/opencode/p2_detail/companion_keeps.py`
  （每条 keep 的换带重算）· `/tmp/opencode/p2_detail/audit_doc_numbers.py`（正文↔读数对账）·
  `mask_info.json` + `mask_view.png` · 四臂产物 +
  `manifest.json` + `run_<臂>.log` + `errors_<臂>.txt`；跨进程复现的原始 stdout 在
  `/tmp/opencode/p2_verify/`。

#### 6.1.0.13 D0：把「ReSTIR 臂在推拉相机下烂」变成可读的数（2026-11-15；**只做测量，零代码改动**）

任务与口径 = `docs/denoiser_completion_plan.md` §2。设备 = AMD Radeon 8060S Graphics
（RADV STRIX_HALO）；这批读数全部绑本机，跨机先复测再比。

**两臂**（只差 `rtgi.denoise_shape` 一枚键，其余全出厂：`aa=off` / `restir_history=8` /
`restir_spatial=false` / `restir_candidates=4`）：

| 臂 | 键 | 用户肉眼 |
|---|---|---|
| **A** | `rtgi.restir=true`、`rtgi.denoise_shape=false`（= legacy à-trous 尾，也就是今天打开 `restir=true` 之后实际走的那条尾） | 不可用：纯扭曲噪点 |
| **B** | `rtgi.restir=true`、`rtgi.denoise_shape=true`（= 自研 denoise 形状尾） | 基本可用 |

两臂的 `nrd_external` 都是 `false`，**全程没用 `--denoise` 旗标、没碰真 NRD**。臂身份不是靠命令行
猜的：量具自己铺出来的两份配置副本 `runtime.lua` 逐字只差那一枚键（差 2 行 = 同一行的 `<`/`>`），
而引擎日志按臂各自现形——臂 A 的 `rtgi: denoise_shape pack/temporal/unpack` = **0 行**、à-trous 那三行
喂的是 `rtgi_fixed / rtgi_fixed2`；臂 B 三条各 1 行、同一位置喂 `rtgi_denoise_accum / rtgi_denoise_accum2`，
`rtgi: nrd_external` 两臂都是 0 行（`logs/arm_tail_evidence.txt`）。⟹ §1 结构事实 1
「两条尾共用同一份 à-trous SPV、只换喂进去的图」这次是在日志里读到的，不是推的。

**量具与激励**（同批串行、单实例、绝对帧锚；机位 `doorframe` = 用户报障机位、`wetground` = 湿面）：

| 量具 | 形态 | 采集面 |
|---|---|---|
| `imgqa rtgi-dolly --camera <机位> [--attachment rtgi_diffuse_full \| swapchain]` | RPC 逐档平移，`--step 0.002`（= 6.4 px@门洞）× 8 跳 + 往返 + 每档沉降 48 帧 | GI 链尾 / 交付后缓冲（这台里交付面叫 **`swapchain`**） |
| `imgqa rtgi-motion --dolly <米/帧> --burst 16 --warm 0 [--attachment rtgi_diffuse_full \| delivery]` | `camera.lua frame_dolly` = 帧号纯函数，**零 RPC 写相机** | GI 链尾 / 交付面（这台里叫 **`delivery`**） |

🔴 **三条与任务单不同的实测口径**（不动代码就没法按原样跑，改的是命令不是量具）：

1. `rtgi-motion --dolly 0.001` 在 doorframe **跑不通**：锚点 = 512 + `--warm`，而位移 = 每帧量 ×
   帧号 ⟹ 到锚点已走 0.512 m，超过该档的视线深度 0.271 m（相机越过取景中心）⟹ G6 当场红、
   附件 **100% 压黑**（`logs/aa_motion.txt`，读数全 0）。实跑档 = `--warm 0 --dolly 0.0003`
   （整段位移 0.0813 m，六条守卫全绿）。**wetground 只能取负**（`--dolly -0.0003`）：同幅度推进把
   相机压到地面以下，同样 G6 红（`logs/wet_motion.txt`）。
2. `rtgi-motion` **没有** `--camera` 旗标（机位吃配置里的 `camera.lua`）。要用 kBistroCams 的机位
   就得把机位写进配置副本，且 `mode` 必须 `"trackball"`：fps 档下 `target` 不参与朝向
   （`cameraView` 走 yaw/pitch），而本量具零 RPC 写相机 ⟹ 坐标写对了也会拍到别的方向。
   推拉方向已核对：G1 侧向残差 0.00000000 m/帧、Δyaw/Δpitch = 0.000000°。
3. 两台量具的激励**不是同一档**：dolly 全阶梯累计只有 +0.016 m，motion 门洞 0.0813 m、
   湿面 0.0816 m，方向还不一致（门洞推进 / 湿面拉远）⟹ **跨量具只读同一台内的 A/B 比值**，
   不跨台比绝对数。

**仪器自证（先证尺子，再谈画质）**

- **A/A**（`--config-b` 缺省 = 同一份配置跑两次进程）：dolly 的 G7 两档采集面都全绿——静态参考腿
  9 档跨进程 mean\|Δluma\| = **0.0000**（max 0.0000）、动态腿 17 行 = 0.0002（GI 面 max 0.0010、
  交付面 max 0.0008），且两臂 **17/17 行同绝对帧号**（`rtgi_trace` 的样本序列逐行相同）；motion 的 G5 判两臂 16 张 PNG
  **逐字节相同**（0 px changed，地板 8 px / 0.010 LSB），这一条在两批里各复现一次
  （`aa_motion_push3`、`aa_motion_legacy2`）。
- **PNG 级地板**（独立第二实现 `/tmp/opencode/p2_restir_dolly/pngdiff.py`，stdlib 解 PNG，不吃 OpenCV 那两条算子）：dolly 两档
  采集面的**静态参考图与出场末行两臂逐字节相同**；交付面动态末行差 1898 格 = 0.206%，其中
  >1 LSB 的**只有 10 格**。唯一的大例外 = GI 面**探针腿**那两行（46.273% / 46.211% 像素不同，
  即 426 450 / 425 878 格，其中 >1 LSB 的 18.408%（169 648 格）/ 17.863%（164 627 格））——
  它的锚点由上一腿落帧往后推，两臂本来就不是同一内容，且**不进任何 Δ 列**（量具自己写着
  「这一腿不是被测量」）。
- **跨批复现**：`ab_gi` 与 `ab_gi_verify` 是同一条命令的独立两批，七列读数四到五位小数一致
  （最大偏离 0.0006 LSB：相邻\|Δluma\| B 臂 15.2448 → 15.2454）⟹ 下面的 B/A 倍数不是单次采样。
- 🔴 **阳性对照过了，但只过了一半**：A 臂（已知最坏那一档）在**逐帧列**与**归一化列**上被稳定
  读出更坏（表 2 整帧残差 3.14×、表 1 滞后比 2.96×）；而 dolly 的 **Δ(a)/Δ(b) 两列把 A 臂读得
  比 B 臂"好"**（门洞 0.0116 vs 0.0168）。原因在实现而不是在画质：这两列是**全帧均值亮度之差**
  （`rtgi_dolly_report.cpp::fillRefStats` 的 `r.delta = r.mean − r.refMean`），两臂都贴在
  0.01–0.07 LSB ⟹ 它对"用户说的那种坏"**不敏感**。按 §2 的免责条款：这条只登记为
  「该列不合格」，**不**构成"两条尾一样"。

**表 1 · `imgqa rtgi-dolly`（LSB；每格 = A 臂 → B 臂）**

| 机位·采集面 | 相邻\|Δluma\|（逐像素） | Δ(a)（全帧均值差） | Δ(b)（全帧均值差） | **lag/signal** | 全屏 spN | 边缘带 spN | meanLuma |
|---|---|---|---|---|---|---|---|
| doorframe·GI | 15.7706 → 15.2448 | 0.0116 → 0.0168 | 0.0120 → 0.0266 | **0.0850 → 0.0287** | 2.3276 → 2.0356 | 20.6992 → 19.6077 | 153.0495 → 153.2838 |
| doorframe·交付面 | 13.3963 → 13.0527 | 0.0093 → 0.0133 | 0.0096 → 0.0197 | **0.0834 → 0.0274** | 3.1255 → 2.9394 | 19.7937 → 19.4276 | 137.1550 → 137.3481 |
| wetground·GI | 15.6732 → 9.4765 | 0.0543 → 0.0381 | 0.0456 → 0.0307 | **0.5346 → 0.2768** | 6.1143 → 3.0265 | 36.2587 → 19.1309 | 96.2993 → 97.9236 |
| wetground·交付面 | 25.9511 → 23.4188 | 0.0273 → 0.0215 | 0.0289 → 0.0197 | **0.1943 → 0.0643** | 13.1726 → 11.9187 | 58.3143 → 53.7212 | 108.3187 → 109.5935 |

口径：**相邻\|Δluma\|** = 逐像素 \|Δluma\| 均值（相邻两档动态行之间，**含**几何位移的真实变化）；
**Δ(a) / Δ(b)** = 全帧均值亮度之差（标量），(a) 动态行−同档沉降参考、(b) 同档位姿 进场−出场；
**lag/signal** = 逐像素 lag ÷ 逐像素 signal（signal = 相邻两档**沉降后**参考之间的逐像素差）
= 「这一行离它的收敛态有几档远」。Δ(b) 最大那一格：门洞 GI 0.0255（档 5）→ 0.0486（档 1）、
门洞交付 0.0194（5）→ 0.0393（1）、湿面 GI 0.1201（2）→ 0.0735（4）、湿面交付 0.0642（2）→
0.0430（4）。四跑守卫：G1/G3/G4/G5 全 PASS、锚点被后移的行数 = 0、G6 一律「无法判定」
（探针两点标定本来就不成立，见量具 -h，**不是本批新问题**）。

**表 1b · 门洞·GI 的逐行读数**（`ab_gi` 那一批；A = legacy 尾、B = 自研尾；每行 = 一次 `POST /camera` 写位姿 + 一次绝对帧锚采集。「相邻Δ」首行没有前一行 ⟹「—」；「lag/sig」首档没有前一档的沉降参考、分母无从取 ⟹ 也出「—」。另外三台的逐行表形态与这张逐字相同，在 `logs/ab_swap.txt`、`logs/wet_gi.txt`、`logs/wet_swap.txt`，不在正文重复。）

| 行 | 腿 | 档 | 帧号 | A meanLuma | B meanLuma | A 相邻Δ | B 相邻Δ | A spN | B spN | A Δ(a) | B Δ(a) | A lag/sig | B lag/sig |
|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 0 | 进场 | 0 | 768 | 151.4764 | 151.6969 | — | — | 2.5191 | 2.2507 | 0.0121 | -0.0004 | — | — |
| 1 | 进场 | 1 | 800 | 152.8435 | 152.9952 | 16.1530 | 15.6449 | 2.4990 | 2.2019 | 0.0192 | -0.0960 | 0.0842 | 0.0323 |
| 2 | 进场 | 2 | 832 | 152.9820 | 153.2418 | 15.1899 | 14.6372 | 2.4146 | 2.1364 | -0.0003 | 0.0023 | 0.0961 | 0.0332 |
| 3 | 进场 | 3 | 864 | 153.5055 | 153.7447 | 15.7811 | 15.2610 | 2.3974 | 2.0914 | -0.0052 | -0.0305 | 0.0808 | 0.0286 |
| 4 | 进场 | 4 | 896 | 153.6351 | 153.8763 | 16.1340 | 15.6050 | 2.3118 | 2.0124 | -0.0057 | -0.0004 | 0.0850 | 0.0271 |
| 5 | 进场 | 5 | 928 | 153.9328 | 154.1537 | 15.8695 | 15.3650 | 2.2610 | 1.9592 | 0.0241 | -0.0142 | 0.0875 | 0.0291 |
| 6 | 进场 | 6 | 960 | 153.7050 | 153.9647 | 15.4433 | 14.9357 | 2.1934 | 1.9033 | -0.0140 | 0.0128 | 0.0678 | 0.0253 |
| 7 | 进场 | 7 | 992 | 152.5968 | 152.8480 | 16.0113 | 15.5262 | 2.1471 | 1.8643 | -0.0214 | 0.0159 | 0.0880 | 0.0275 |
| 8 | 进场 | 8 | 1024 | 152.5009 | 152.7267 | 15.5424 | 15.0230 | 2.0723 | 1.7896 | -0.0194 | -0.0144 | 0.0812 | 0.0288 |
| 9 | 出场 | 7 | 1056 | 152.6148 | 152.8302 | 15.5507 | 15.0109 | 2.1478 | 1.8620 | -0.0035 | -0.0019 | 0.0879 | 0.0280 |
| 10 | 出场 | 6 | 1088 | 153.7059 | 153.9161 | 16.0193 | 15.5102 | 2.1971 | 1.9000 | -0.0130 | -0.0358 | 0.0729 | 0.0265 |
| 11 | 出场 | 5 | 1120 | 153.9073 | 154.1584 | 15.4722 | 14.9652 | 2.2517 | 1.9616 | -0.0014 | -0.0095 | 0.0870 | 0.0278 |
| 12 | 出场 | 4 | 1152 | 153.6358 | 153.8726 | 15.8726 | 15.3846 | 2.3129 | 2.0159 | -0.0049 | -0.0041 | 0.0882 | 0.0287 |
| 13 | 出场 | 3 | 1184 | 153.5151 | 153.7589 | 16.1568 | 15.6028 | 2.4015 | 2.0868 | 0.0044 | -0.0163 | 0.0797 | 0.0295 |
| 14 | 出场 | 2 | 1216 | 152.9699 | 153.2453 | 15.8142 | 15.2313 | 2.4207 | 2.1334 | -0.0124 | 0.0058 | 0.0969 | 0.0339 |
| 15 | 出场 | 1 | 1248 | 152.8549 | 153.1066 | 15.1871 | 14.6007 | 2.5049 | 2.2046 | 0.0307 | 0.0154 | 0.0824 | 0.0297 |
| 16 | 出场 | 0 | 1280 | 151.4589 | 151.6880 | 16.1316 | 15.6126 | 2.5171 | 2.2317 | -0.0055 | -0.0092 | — | — |

**表 2 · `imgqa rtgi-motion`（推拉激励，16 帧连拍；每格 = A 臂 → B 臂，括号里是 B÷A）**

| 机位·采集面 | 全屏 spN 中位 | 边缘带 spN 中位 | **整帧 tr 中位** | 边缘带 tr 中位 | 尖峰 max/median（整帧） | 尖峰 max/median（边缘带） | ≥1.8× 本底的帧数（整帧 → B / 边带 → B） | A/B 配对 changed 像素 |
|---|---|---|---|---|---|---|---|---|
| doorframe·GI | 1.4407 → 0.6149（**0.43×**） | 10.8399 → 5.1473（0.47×） | 2.0191 → 0.6429（**0.32×**） | 9.0978 → 3.7143（0.41×） | 2.236 → 1.203 | 1.863 → 1.112 | 2/15 → **0/15** ／ 1/15 → 0/15 | 6 201 642 |
| doorframe·交付面 | 2.8208 → 2.0940（0.74×） | 14.9194 → 12.1713（0.82×） | 2.3404 → 1.0755（**0.46×**） | 7.3332 → 3.6519（0.50×） | 2.236 → 1.843 | 1.949 → 1.477 | 2/15 → 1/15 ／ 2/15 → 0/15 | 6 213 663 |
| wetground·GI | 2.3559 → 1.5492（0.66×） | 16.8676 → 12.4602（0.74×） | 4.2467 → 2.9519（0.70×） | 17.3456 → 14.5832（0.84×） | 1.625 → 1.188 | 1.247 → 1.062 | 0/15 → 0/15 ／ 0/15 → 0/15 | 8 845 268 |
| wetground·交付面 | 2.7145 → 2.1192（0.78×） | 18.8965 → 16.1453（0.85×） | 4.4413 → 3.4010（0.77×） | 18.6435 → 16.3462（0.88×） | 1.581 → 1.247 | 1.248 → 1.123 | 0/15 → 0/15 ／ 0/15 → 0/15 | 7 992 483 |

亮度比 meanLumaB/meanLumaA = 1.005064 / 1.005029 / 1.006307 / 1.006555（两臂同域，都在 ReSTIR
生产段上，`rtgi_diffuse_full` 不是"入射 L vs 出射 radiance"那一格域差）。

🔴 **边宽列（10–90% 上升宽度）本批判不了事**：窗口（屏幕列 712、行 [320,600)）是按**交付机位**
那条门框竖边写死的，本批两个机位都不是它 ⟹ 可测条数只有 6/560–61/560。原始读数照登：
门洞 GI 中位 0.740 px（7/560）→ 0.768 px（6/560）、门洞交付 0.903 px（9/560）→ 0.921 px
（10/560）、湿面 GI 2.218 px（43/560）→ 2.152 px（61/560）、湿面交付 2.674 px（28/560）→
2.764 px（42/560）。样本这么少，"谁更糊"这一格**没数**——要判得先把窗口挪到本机位的边上
（= 改量具，不在本刀）。也就是说：本批**没有**排除"自研尾靠变糊换低残差"这一种解释，
只有边宽列补上之后才排得掉（尖峰那一列对面的秤砣这批是空的）。

**表 2b · 门洞·GI 的逐帧读数**（`ab_motion` 那一批，采集窗口 = 绝对帧 512–527；「—」= 首帧没有前帧 ⟹ 时域残差无定义。spN = 逐帧空间噪声、tr = 逐帧时域残差（两者都是「逐像素亮度差的绝对值取均值」，字节域 LSB），「带」= 梯度 ≥ p90 的边缘带。A/B 各列并排放，便于看 B 臂是不是**每一帧**都更稳，而不只是中位数更稳。）

| 帧 k | A meanLuma | B meanLuma | A spN | B spN | A tr | B tr | A 带spN | B 带spN | A 带tr | B 带tr |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 0 | 113.116 | 113.544 | 1.4313 | 0.6037 | — | — | 10.6884 | 4.9952 | — | — |
| 1 | 112.105 | 113.642 | 2.2523 | 0.5978 | 4.0951 | 0.74 | 15.4076 | 5.0847 | 15.5435 | 3.8778 |
| 2 | 112.977 | 113.692 | 1.7589 | 0.6096 | 2.9637 | 0.6676 | 12.7639 | 5.171 | 11.7052 | 3.7868 |
| 3 | 113.359 | 113.76 | 1.5641 | 0.614 | 2.322 | 0.6569 | 11.6098 | 5.2206 | 10.0908 | 3.7894 |
| 4 | 113.579 | 113.824 | 1.4785 | 0.6113 | 2.104 | 0.6412 | 11.0673 | 5.1065 | 9.4669 | 3.7073 |
| 5 | 113.679 | 113.888 | 1.4433 | 0.6159 | 1.9831 | 0.6343 | 10.8451 | 5.1408 | 9.0978 | 3.6424 |
| 6 | 113.718 | 113.936 | 1.4337 | 0.6219 | 1.969 | 0.6429 | 10.7657 | 5.1902 | 9.0181 | 3.7143 |
| 7 | 113.781 | 113.997 | 1.4232 | 0.6315 | 1.9715 | 0.6514 | 10.732 | 5.2799 | 9.0827 | 3.7309 |
| 8 | 113.814 | 114.051 | 1.4238 | 0.6284 | 1.941 | 0.6535 | 10.7608 | 5.1863 | 9.0447 | 3.7491 |
| 9 | 113.845 | 114.097 | 1.4225 | 0.6271 | 1.9413 | 0.6404 | 10.6403 | 5.1289 | 8.9227 | 3.656 |
| 10 | 113.824 | 114.135 | 1.4382 | 0.6304 | 1.9521 | 0.6405 | 10.8595 | 5.1605 | 9.0711 | 3.6322 |
| 11 | 113.878 | 114.183 | 1.4119 | 0.6278 | 1.9385 | 0.6357 | 10.6291 | 5.1033 | 8.9151 | 3.5732 |
| 12 | 111.856 | 114.056 | 2.3339 | 0.6181 | 4.5142 | 0.7734 | 15.1752 | 5.2681 | 16.9468 | 4.1307 |
| 13 | 113.024 | 114.045 | 1.6407 | 0.6115 | 3.0424 | 0.6751 | 11.6589 | 5.1539 | 11.6143 | 3.8596 |
| 14 | 113.536 | 114.075 | 1.4641 | 0.607 | 2.2587 | 0.6395 | 10.8347 | 5.0728 | 9.4123 | 3.6576 |
| 15 | 113.772 | 114.124 | 1.4138 | 0.6109 | 2.0191 | 0.6301 | 10.6362 | 5.1049 | 9.0236 | 3.5973 |

**差异归因：哪一列把两条尾分开了**

1. **`lag/signal`（dolly 的滞后比）是唯一四格同向、且分得开的列**：门洞 GI 0.0850 → 0.0287
   = **2.96×**、门洞交付 0.0834 → 0.0274 = **3.04×**、湿面交付 0.1943 → 0.0643 = **3.02×**、
   湿面 GI 0.5346 → 0.2768 = 1.93×。A/A 地板 = 逐字节相同 ⟹ 倍数里没有噪声成分。
2. **逐帧时域残差 `temporalResidual` 中位（motion）分得最开**：门洞 GI 2.0191 → 0.6429
   = **3.14×**；门洞交付 2.18×；湿面 GI 1.44×；湿面交付 1.31×。空间噪声同向：门洞 GI 全屏 spN
   **2.34×**、边缘带 2.11×；交付面上小得多（门洞 1.35×、湿面 1.28×）。dolly 侧（阶梯跳变下）
   同向但也没 motion 那么开：门洞 GI 全屏 spN 1.14×、门洞交付 1.06×、湿面交付 1.11×、
   **湿面 GI 2.02×**（motion 侧同一格是 1.52×）。
3. **尖峰突出度只在门洞分开**：整帧 max/median 2.236 → 1.203，且「≥1.8× 本底的帧数」
   门洞 GI **2/15 → 0/15**、门洞交付边缘带 2/15 → 0/15；**两档湿面两臂都是 0/15** ⟹ 这一列在
   湿面上没有动态范围（与量具自己的话一致：时域闪烁是少数几帧的尖峰，摊在均值上看不见）。
4. 🔴 **不合格的那两列**：Δ(a)（门洞 1.45×、湿面 GI 0.70×，两格**反向**）、Δ(b)（门洞 2.22×、
   湿面 GI 0.67×，同样反向）。绝对量都在 0.01–0.07 LSB（= 字节域最小格的零头，全帧亮度差 ≤1.7%），
   而门洞上被读成"更坏"的恰恰是 B 臂。⟹ **§3 第 1 件原本写的验收线「D0 的两列
   （Δ(a) / 往返 Δ(b)）」按这批读数作废**，改用 `lag/signal` + motion 的逐帧残差/尖峰
   （已就地改在该节，判据本身不变：仍要成对证明）。
5. **两臂的差不是"时域才有"**：静态同锚点参考图（档 8，两臂位姿逐位相同）在门洞 GI 上就有
   82.893% 像素不同（31.541% 差 >1 LSB），湿面 GI 89.007%（**72.164% >1 LSB**），而 A/A 同一格
   = **0 像素**。静态参考档的原始计数（`/tmp/opencode/p2_restir_dolly/pngdiff.py` 独立解码）：
  门洞 GI 763 946 格不同 / 290 682 格 >1 LSB，门洞交付 717 837 / 212 101（= 77.890% / 23.014%），
  湿面 GI 820 291 / 665 066，湿面交付 792 456 / 573 869（= 85.987% / 62.269%）。
  所以"尾不同 ⟹ 图不同"这件事在**静态**下已被逐位证死，推拉读的是它的时域形状。

**水膜地面色块的原始材料**（按任务口径：只报数，不解释成因）

- 图（`rtgi-dolly` 静态参考腿**档 8**，位移 +0.016，帧 2072，两臂同位姿同帧锚）：
  交付面 A `/tmp/opencode/p2_restir_dolly/wet_swap/arm_a/rf000.png`（sha256 `6f4d00193875e4ff…`）
  vs B `…/wet_swap/arm_b/rf000.png`（`7fc6836bb781e592…`）；GI 链尾 A `…/wet_gi/arm_a/rf000.png`
  （`203067d519972a62…`）vs B `…/wet_gi/arm_b/rf000.png`（`edf55d9aa8aa7e57…`）。全值 =
  `logs/wet_png_sha256.txt`。**目视核对**（只用来证「这两张确实是用户说的那片湿石路面、取景没跑偏、
  不是黑屏」，**不是**画质判据）：两臂同一条湿鹅卵石路，A 那张石面的湿高光更碎、B 更成整片——
  这条观感**不采信**（先例 = §6.1.0.12 的教训：肉眼会把「更糊」读成「更清晰」），色块的定位仍走
  上面那两条算子的数。
- `imgqa diffblock --a <A> --b <B> --r 2 --tau 1`：**交付面 M = 791 804 = 85.916%，U(r=2) =
  530 435 ⟹ FAIL（差异里确有"整块"）**；最大连通域 791 083 像素、bbox `0,0,1280,686`（几乎整幅）、
  最大厚度 22.54 px，共 267 个连通域。GI 链尾 M = 819 725 = 88.946%，U(2) = 659 115，
  最大连通域 819 562 像素 / 厚度 **47.53 px**，共 59 个。同一算子跑 A/A 地板那一对 =
  **U(2) = 0（PASS）**、最大块 39 像素 / 1.91 px。
- `imgqa diffstruct --a <A> --b <B>`（Δ = lum(A) − lum(B)，线性亮度）：交付面差分像素
  792 445 = **85.99%**，\|Δ\| p10/p50/p90 = 0.000518 / 0.005423 / 0.032904，**p90/p10 = 63.47**；
  GI 链尾 820 282 = 89.01%，p50 = 0.006796，**p90/p10 = 84.40**。方向：交付面 67.12% 的差分像素
  是「legacy 臂比自研尾暗」（占全画面 57.71%），GI 链尾 66.74%（占 59.41%）。A/A 那一对
  p90/p10 = 15.49（\|Δ\| p50 = 0.000912），变暗 953 格 = 占差分 50.21% / 占画面 0.103%，
  但差分集合本身只占 0.206% 像素 = 1898 格。同一条算子跑在**门洞**那两对上作对照：
  交付面 717 836 格 = 77.89%、\|Δ\| p50 = 0.003370、p90/p10 = **27.09**、M = 717 672 = 77.872%、
  U(2) = 277 158、最大块 707 843 像素 / 厚 20.92 px（2381 个连通域）、变暗占差分 62.87% /
  占画面 48.973%；GI 链尾 763 936 格 = 82.89%、p50 = 0.004050、p90/p10 = **35.34**、
  M = 763 738 = 82.871%、U(2) = 390 413、最大块 759 531 像素 / 厚 23.33 px（1360 个）、
  变暗占差分 62.86% / 占画面 52.106%。湿面 GI 的变暗占画面 = 59.407%。
  ⟹ 这批只回答"差异里**有没有**整块 / 是不是结构"：**有整块**（U(2) ≫ 0，块厚 22–48 px）、
  **有结构**（p90/p10 = 63–84，同型对照门洞 27–35）。色块为什么在那儿不归本刀。

**边界与未做（别把这几条读成结论）**

- **没有 GT、没有闭式解、没有任何画质阈值**：两台量具非零退出的唯一途径是仪器守卫，
  A/B 谁好谁坏由读表的人结合守卫结论判。这批只把 A 读得比 B 坏这件事变成可复核的数。
- 两台的激励幅度/方向不同档（见上第 3 条）；`--attachment` 两台的交付面名字不同；
  motion 的边宽列在这两个机位没数。
- `rtgi-dolly` 的静态参考腿**每档只留最后一行的 PNG**：`/shotburst` 的产物名 = 前缀 + 帧内下标
  （`count=1` ⟹ 下标恒 0），跨行同名互相覆盖。表里 Δ(a) 有逐档数，磁盘上只有档 8 的图。
  要逐档图做区域归因得改采集（不在本刀）。
- 没跑 `--ladder`（逐级采集）⟹ "两臂的差异从**哪一级**开始出现"没数——按 §3 第 2 件（水膜色块）
  的定位需求，这是下一步最便宜的一格（一条命令、共用同一张锚点表）。
- 没跑 `rtgi_diffuse`（全分辨率那一级）与 `rtgi_fixed`（两臂共同的第一格）：这两格才分得开
  「尾在动」与「上游 `rtgi_fixed` 在动」，本批只证明了尾的选择能把逐帧残差降 2–3 倍。
  止损线（`docs/denoiser_completion_plan.md` §6 第 2 条）要的正是这一格，**没触发也不判**。

**现场自证**：`rgl/`、`configs/`、`tools/` 一字未动（出场 `git status --porcelain` 只有
`.opencode/agents/worker.md` 的既有改动）；出厂锚 `just shot --start-frame 64` **连跑两次**均
`a7f66306a94ffb6e5157a60a18e6a7f3e6b7342e6e4131ea36babf796381baff` = 出厂逐位锚（`logs/anchors.txt`）；
出场 `just test` **1256/1256 通过 / 0 失败 / 78 跳过（520 368 断言）**；
`python3 tools/checks/main.py --only style`、`--only style --strict`（**0 警告**）、`--only doc`
（0 警告 / 3179 声明）全部 rc=0（`logs/just_test.txt`、`logs/style_check.txt`、
`logs/style_check_strict2.txt`、`logs/doc_check.txt`）。
正文每个数都由 `/tmp/opencode/p2_restir_dolly/audit_doc_numbers.py` 与 `summary.json` **双向**对账
（587 项正向：表 1 与表 2 的每一格、表 1b 的 17 行、表 2b 的 16 帧、PNG 算子与仲裁计数全部现算；另加表内反向检查 = 0 项无来源；输出 = `logs/audit.txt`）。
⚠ 中途有一笔**当场作废的读数**：我先用 `diffstruct` 读 A/A 探针腿那一对得到「17198 格 = 1.87%、
全在 ±1 LSB」，与随后 `diffblock` 在同对上读到的 46.207% 相差 25 倍 ⟹ 用 stdlib PNG 解码
独立仲裁（`/tmp/opencode/p2_restir_dolly/pngdiff.py`）后确认**正确值是 425 878 格（46.211%）、其中 164 627 格 >1 LSB**，
前者是一笔归属不明、不可复现的读数，已弃用；本批所有"两臂是不是真的不同"的计数都过过这个仲裁。

**落盘物**：`/tmp/opencode/p2_restir_dolly/`（`README.md` = 本目录索引，含每跑的命令行与守卫结论）——
每次运行的 stdout 副本 =
`logs/<跑名>.txt`，PNG = `<跑名>/arm_{a,b}/`；跑名 `aa_gi` `aa_swap`（A/A）·
`ab_gi` `ab_swap` `wet_gi` `wet_swap`（dolly A/B，门洞 / 湿面 × GI / 交付）· `ab_gi_verify`
（跨批复现）· `ab_motion` `ab_motion_del` `wet_motion_pull` `wet_motion_pull_del`（motion A/B）·
`aa_motion_push3` `aa_motion_legacy2`（motion A/A）· `aa_motion` `wet_motion`（**G6 红**的两批，
留作"这档激励跑不通"的反例）。`summary.json` + `/tmp/opencode/p2_restir_dolly/tables.md` 由 `/tmp/opencode/p2_restir_dolly/parse_results.py` 从 result.txt
直接生成（正文表格的抄数来源）· `/tmp/opencode/p2_restir_dolly/pngdiff.py` + `logs/pngdiff_{aa,ab}.txt`（独立仲裁）·
`logs/diff{block,struct}_*.txt`（PNG 算子原文）· `logs/arm_tail_evidence.txt`（两臂门位 +
引擎日志指纹）· `logs/wet_png_sha256.txt` · 配置副本 `cfgs/restir_{legacy,denoiseshape}`、
`cfgs/motion_{legacy,denoiseshape}`、`cfgs/motion_wetground_{legacy,denoiseshape}`（两臂只差 `denoise_shape`
一行，已 `diff` 核对）· `/tmp/opencode/p2_restir_dolly/audit_doc_numbers.py` + `logs/audit.txt`（正文 ↔ `summary.json` 对账）。

#### 6.1.0.14 机制规格的第一刀：**递归历史**（2026-11-15；已实现并全列读数 → **按预登记判据回退**）

规格 = `docs/denoiser_mechanism_spec.md` §2（只授权这一刀）。本刀**只改一件事**：temporal 的
**颜色历史**从"上一帧 `rtgi_denoise_accum`"改成"上一帧 **à-trous 第 0 轮**的输出"。矩历史仍读
**未滤波**的 `accum2`，`len` 不变；核形 / 半径 / 轮数 / 四枚权重阈值 / AABB 盒 / alpha / n /
两条 disocclusion 阈值 / 天空写 0 **一字未动**；legacy 尾与出厂档逐位不变（三枚锚见下）。

**处置先说**：主指标与六列里的大多数列大幅变好，但**两条成对守卫变差**（`lag/signal` ↑9.0%/+26.9%、
面内中频带 DCR ↓9.9%）⟹ 按 §0 与规格 §0 那句「任何一列变差 = 跷跷板 = 回退」执行
`git checkout -- rgl tests`。patch 与全部读数保留（复现命令在下面），要不要为重递归改守卫口径
是主 agent/用户的决定，不是 worker 的授权面。

##### 接线（改了什么，为什么改在这四处）

| 改在哪 | 改动 |
|---|---|
| `render_graph.cppm` | 新增单一真相源 `kRtgiDenoiseRecursionRound = 0u` + `rtgiDenoiseRecursionOutName()`（从接线表第 k 轮现取 outName）。**"哪一轮"只此一处**，装饰器与节点体各自取它。 |
| `git:render_graph_decorate_rtgi_denoise.cppm` | `kRtgiDenoiseCommits` 第一条的**源**：`rtgi_denoise_accum` → `rtgiDenoiseRecursionOutName()`。目的端三张都没换 ⟹ `kRtgiDenoiseHistNames` 与节点体三枚 generation 的**"同生同死"判据一字未改**（没有引进第四张历史）。 |
| `rtgi_atrous.comp.slang` + `rtgi_realtime_denoise.cppm` | push 的保留格 `pad0` 升成**语义位** `outAlphaViewZ`（布局未变：@20、32B 零 padding），决定点 = `atrousOutCarriesViewZ(round, denoiseShape)`（`denoiseShape && round == kRtgiDenoiseRecursionRound`）。**为什么必须动它**：第 0 轮的输出从此跨帧，而 temporal 的深度判据吃 `g_history[prevPx].a` = 上一帧那格的 **viewZ** —— 那张图不再由 temporal 写，通道契约就跟着跨环了。 |
| `rtgi_denoise_temporal.comp.slang` | **只改注释**（绑定面表 + 「输出格式」+ 新增「已接（第七刀）」那节）。逐像素算式一字未动。 |

三张历史里**只有源变了**，所以"新增/复用一枚半分辨率 rgba16f 持久附件、跨帧 ping-pong"这一条走的是
**复用**：`rtgi_denoise_hist`（signal / 半分辨率 / `history=true`）不动，换的是喂它的那条 blit。
给它换名 = 三条 à-trous 的 `outName` 与 round 1 的 `prevName` 全要分叉，而那三条 pass 是两条尾共用
一份 SPV 的（`denoiser_completion_plan.md` §1 结构事实 1）。

##### 判据（两条源树锚 + 一档设备探针）

源树锚 = `tests/test_restir_gi.cppm` 新增用例「**denoise 自研尾递归历史源树契约**」，共 5 组：
① 颜色历史的源 = `rtgiDenoiseRecursionOutName()` 且**不是** accum（反向半边）+ 该名字真的由
   `kRtgiAtrousStages[kRtgiDenoiseRecursionRound].outName` 现取 + 节点体的轮次判据吃同一枚常量；
② `.a` 透传 viewZ（正向式子 + 反向半边：旧的常数 1.0 写回不许回来）；③ 天空分支写全零；
④ 矩历史 = 未滤波 accum2（commit2 的源里不许出现任何滤过的图 + `g_history2`/`histSlots[1]` 配对 +
   shader 侧 `accum2 = lerp(m2Cur, g_history2.Load(...))` 不吃钳位）；⑤ 本刀边界：alpha 的稳态式子
   仍是 `max(alphaBase, 1.0 / historyLen)`（换历史来源 ≠ 调权重）。
图侧另加两条：`wantCommits` 的第一条按新源钉（+ 源不许是 accum），以及
`commitIdx > atrous0Idx`（commit 的**源**的写者必须在它之前，否则颜色历史整帧滞后）。

**设备探针（递归开/关两档，绝对帧锚）**——两版，第一版**作废**：

- 🔴 第一版（`frame_dolly = 0.35` 米/帧造"每帧跳切"）判据不成立：两臂在 frame 65 的
  `rtgi_diffuse_full` 与 `rtgi_fixed` 的 `.bin` 确实逐位相同，但那是**两张全零图**（相机已飞离场景，
  实测 mean luma = 0.0000 / block std = 0.00000）= 「0 差异」的第二种解释。产物留在
  `/tmp/opencode/rec_hist/before_nohist/` 与 `.../after_nohist/`，只作为"这条激励不可用"的反例。
- ✅ 第二版 = `fps` 交付机位 + `frame_yaw = 1.0` rad/帧（朝向每帧变 57° > `cameraJumps` 的 45° 判据
  ⟹ 引擎日志每帧一行「历史作废」，实测 88 / 89 行），采集走 **`/shotburst` + `start_frame`**
  （`startFrame` 回显 56/72/88 逐字兑现）：HEAD 二进制与 patch 二进制**三条锚点全部逐位相同**
  （PNG sha16 `895b71136b27124d` / `2538976d9f4540eb` / `26f752a69add9613`）。画面**有内容**
  （同配置的 `/readback` 实测 block std max 0.12–0.19、mean luma 0.006–0.04，非全零）。
  灵敏度对照：历史在场（静止腿）时两臂**不同**（`8abef591912a6483` vs `194a9f45fb0b1f3e`）。
  ⟹ 两臂的全部差异只来自历史路径，非历史路径没被本刀碰过。
- ⚠ **口径新记一条**：`/readback` 落的是"请求之后的下一个帧边界"，同 anchor 同配置的两次进程在
  frame 65 出现过**字节不同而统计列一致**（revert 复跑 `468884d86b4db588` vs before
  `8abef591912a6483`，而 max/p99/mean 到 5 位小数全同；frame 257 那格两边逐位同）。⟹ **逐位类判据
  一律走 `/shotburst` 的 `start_frame`，`/readback` 只准用于统计列。**

##### 变异（四条，全部真跑；每条 = 改 → 重编 → `just test` 记红点 → 湿面读数 → 还原 → 再重编）

| # | 变异 | 红点（文件:行） | 湿面 `rtgi_diffuse_full` 块 std |
|---|---|---|---|
| M1 | commit 源接回 `accum`（= 关掉递归） | **3 条**：`test_render_graph.cppm:3246`、`test_restir_gi.cppm:4785`（正向）、`:4792`（反向半边"源里不许出现 accum"） | f64 p99 **0.74180**、f256 **0.76876**；`.bin` 与 before **逐位相同**（`8abef591…` / `e29783e9…`）⟹ 本刀的读数差**整份**归因到这一行接线 |
| M2 | `g_history2` 绑到**滤过的**颜色历史（`histSlots[0]`）= 矩历史跟着滤 | **1 条**：`test_restir_gi.cppm:4852` | f64 p99 0.79153（比 before 0.74180 更差）、p99.9 2.0103（before 1.7387）；f256 p99 0.76849 ⟹ 递归的收益全丢且火点反升 |
| M3 | à-trous 天空分支 `.a` 写 1.0（不写 0） | **2 条**：`test_restir_gi.cppm:4829` / `:4831` | 静态腿 `.bin` 与未变异**逐位相同** ⟹ 这条判据在**静态**档画面上不可观测（天空那格在 temporal 的天空早退里从不读历史），只有源树锚拦得住；将来若有人把天空早退改成"也读历史"，它就是唯一的网 |
| M4 | 第 0 轮不再透传 viewZ（`.a` 恒 1.0） | **1 条**：`test_restir_gi.cppm:4817` | **灾难**：f256 块 std max 6.36186 → **60.71650**、mean 0.03814 → 0.25296、p99.9 0.5320 → 3.2635、luma std 0.2447 → 2.4391、over_top 50 → 289 ⟹ 每条历史帧被判死 = 连原有时域累积都没了。这条变异是**必须有的**：没有它，"递归没用"与"`a` 接错"在画面上同形，那批读数根本没法归因 |

另记一条**编译期**红（没跑设备，只到构建）：把 commit2 的源换成 `rtgiDenoiseRecursionOutName()`
（矩历史接滤过图的另一种写法）被装饰器那条「每条 commit 源/目的同格式」的 static_assert 当场挡下
（signal vs moment），构建立红 ⟹ 同一件事的两种错形各有判据（源树锚 ④ 与编译期断言）。

##### 读数（before = HEAD 现测；同批串行、单实例、绝对帧锚；全部落盘）

**主指标** = 湿面 wetground 静态腿 `rtgi_diffuse_full` 的 32×32 块 std（880 块，口径 =
`/tmp/opencode/p0_raw/analyze.py` 的 `block_std`，**import 不抄**）：

| 帧 | 列 | before（HEAD） | after（patch） | 比值 |
|---|---|---|---|---|
| 64 | max | 6.37115 | 6.37177 | 1.00 |
| 64 | **p99** | 0.74180 | **0.56438** | **0.76×** |
| 64 | mean | 0.05660 | 0.04276 | 0.76× |
| 256 | max | 6.36186 | 6.36239 | 1.00 |
| 256 | **p99** | 0.76876 | **0.19316** | **0.25×** |
| 256 | mean | 0.05699 | 0.03814 | 0.67× |

`max` 那格两臂都 ≈6.37：它是**结构块**（取景里的高对比边），不是噪声斑块 —— 块 std 的 `max`
在湿面这一取景下由内容主导，能动的只有 p99/mean。长跑（256 帧）比 64 帧的增益大得多（0.76× → 0.25×）
= 递归的等效空间支撑在**累积**，这正是机制规格要的那条机制在场证据。

**守卫列**（同一批；⚠ = 变差）：

| 列 | 量具 | before | after |
|---|---|---|---|
| 火点 p99.9（f64 / f256） | 同一份 `.bin` | 1.7387 / 1.8039 | **0.5756 / 0.5320** ✓ |
| 削顶 over_top（>16）f64 / f256 | 同一份 `.bin` | 70 / 70 px | 53 / 50 ✓ |
| DCR 成品面 `rtgi_diffuse_full` rms / med | `/tmp/opencode/p2_detail/detail.py`（掩膜 = 湿面 gbuffer 几何面内，`frac_screen` 3.72%，两臂同掩膜） | 0.050092 / 0.015279 | **0.045117 / 0.013326** = **−9.9% / −12.8%** ⚠ |
| DCR 逐级（fixed→accum→diffuse） | 同上 | keep_temporal 0.984 · keep_tail(rms) 0.679 | keep_temporal **0.718** · keep_tail 0.652 ⚠（尾输入 `rtgi_fixed` 两臂 DCR **逐位同** = 差全在尾内） |
| `lag/signal` 湿面 | `imgqa rtgi-dolly --camera wetground --attachment rtgi_diffuse_full`（A/A 两臂各一次） | 0.2775（p50 0.2768） | **0.3026**（+9.0%）⚠ |
| `lag/signal` 门洞 | 同上 `--camera doorframe` | 0.0290（p50 0.0287） | **0.0368**（+26.9%）⚠ |
| 推拉 全屏 / 边缘带 相邻绝对值 Δluma（湿面） | 同一台 dolly | 9.4776 / 22.9954 | 7.6923 / 16.3652 ✓ |
| 空间噪声 spN 全屏 / 边缘带（湿面） | 同一台 dolly | 3.0270 / 19.1335 | 2.1392 / 13.1875 ✓ |
| 削顶占比（湿面 dolly 17 行均值） | 同上 | 0.0016 | 0.0001 ✓ |
| 门洞块 std max / p99（静态） | 本批 `.bin` | 0.36984 / 0.32493 | 0.36256 / 0.31063 ✓ |
| 门洞块 std max / p99（推拉 0.0003） | 本批 `.bin` | 0.35311 / 0.29635 | 0.35446（+0.4%）/ 0.29165 ✓/≈ |
| 门洞逐帧残差 p50（边缘带 / 整帧）+ 突出度 | `imgqa rtgi-motion --dolly 0.0003 --warm 0 --burst 16` | 3.7143 / 0.6429；1.112 / 1.203 | 3.6003 / 0.6103；1.098 / 1.180 ✓ |
| 三枚逐位锚 ×2 | `just shot --start-frame 64`（default / restir / spatial） | `a7f66306a94ffb6e` / `eb35e367f7de1fc7` / `54ce5bd9e64d16ef` | **6/6 逐位复现** ✓（patch 态与回退态各一轮） |
| 门禁 | `just reflect`（动了 push schema）→ `just build` → `just test` → `just test-gpu` → `just gates` | — | patch 态：`just test` **1257 / 520409** 全绿（+1 例 +47 断言）、`test-gpu` **78 / 36350**、`gates` **五绿**；回退态：`gates` 五绿 + 三枚锚 6/6 + 湿面读数回到 before（f64/f256 三列逐字同） |

**判决与处置**：**回退**。理由不是"收益不够"（块 std p99 在长跑后 0.25×、火点 p99.9 0.30×，
是这一族里最大的一次单项收益），而是两条**预登记**守卫同时变差：

1. `lag/signal` 湿面 +9.0%、门洞 +26.9% —— **规格 §2 那句"滞后由 alpha/disocclusion 决定、不变"
   实测为假**。机制上讲得通但当时没算：滤波过的历史本身带着邻居的颜色跨面移动，等效支撑变大的
   同时**跨面的那条尾巴也变长**（alpha 与 n 一个字没动，滞后仍然升）。
2. 面内中频带 DCR −9.9%（rms）/ −12.8%（med）—— 变干净的一半是**靠变糊**换来的：
   `keep_temporal` 从 0.984 掉到 0.718 = 时域那一环从此自己就在抹中频细节（历史已滤过 ⟹
   EMA 输出继承滤波），而不是"同样的模糊、更少的噪声"。

也就是说：递归没有**消掉**跷跷板，它把跷跷板从"每帧空间核 vs 噪声"挪到了"跨帧支撑 vs 滞后 + 中频
细节"。规格 §2 预期的"同样降噪量可以用更小的每帧空间足迹"**当时没测**（本刀按规格保持核不变），
所以还判不了"递归 + 缩核"那一组合能不能同时吃掉这两列——那是第二刀的东西，而它现在排在
"守卫口径要不要为递归改"这条决定后面。

##### 复现 / 捡回来的路径

- patch：`/tmp/opencode/rec_hist/recursive_history.patch`（14 文件 / +356 −36；含 `just reflect`
  重出的 `rgl/generated/compute_push_types_generated.cppm` 与 `reflection_manifest.txt`，
  已在本轮回退态上 `git apply --check` 验过可干净应用）。
  应用 = `git apply /tmp/opencode/rec_hist/recursive_history.patch && just reflect && just build`。
- 工装（全部 stdlib，口径 import 现成的、不抄第二份）：`/tmp/opencode/rec_hist/run_arm.py`
  （`/readback` 统计腿，带 `--frames` / `--dolly` / `--yaw`）、`/tmp/opencode/rec_hist/burst_cap.py`
  （`/shotburst` 绝对帧锚逐位腿）、`/tmp/opencode/rec_hist/read_metric.py`（块 std + p99.9）、
  `/tmp/opencode/rec_hist/dcr_metric.py`（DCR + 逐级 keep）、`/tmp/opencode/rec_hist/mut_run.sh`
  （变异 → 重编 → 记红点 → 读数 → 还原；改 `.slang` 的变异要 `MUT_REFLECT=1`，否则反射 SHA1 护栏
  直接把构建立掉 —— 这就是"变异工装必须重编产物"那代坑的新形态）。
- 产物与日志：`/tmp/opencode/rec_hist/` 下 `before_wet/` `after_wet/` `revert_wet/`
  `mut_M1_wet/`…`mut_M4_wet/`、`before_dolly_wet/`…`after_dolly_door/`（各含 `result.txt`）、
  `before_motion_door/` `after_motion_door/`、`before_jump_anchor/` `after_jump_anchor/`、
  `before_nohist/` `after_nohist/`（作废的那版探针）、`mut_M1_reds.txt`…、`logs_*.txt`、
  `gates_patch.log` `gates_revert.log` `gates_final.log`、`shot_*.log` `shotrev_*.log`。

##### 本刀新记的三条口径（写给下一位，别让判据白立）

1. 🔴 **跨环复用一条通道 = 契约跟着跨环**。本刀没有改 temporal 的读法，但 `g_history.a` 的
   "上一帧 viewZ"这条约定现在由 **à-trous** 负责兑现。凡是"把 B 的输出当 A 的历史"这类改动，
   先问：**A 从这份历史里读的每一格，B 还写不写？** M4 的 60.7 vs 6.36 就是漏掉这一问的代价，
   而它在画面上的表现与"机制不成立"完全同形（没有 M4 这条变异，本刀的读数会被误判成"递归没用"）。
2. 🔴 **"0 差异"的两种解释在没有内容自证时无法区分**：第一版无历史探针两臂逐位相同，但那是两张
   全零图。逐位类判据必须**同批带一条画面非退化读数**（本刀补的是 block std / mean luma）。
3. 🔴 **"不变差"要成对跑同一台量具的同一列**：dolly 的相邻帧差、spN、削顶比 `lag/signal` 更好看，
   如果只挑变绿的列报，本刀会被读成完胜；而 `lag/signal` 与 DCR 恰好是预登记里最贵的两列。

#### 6.1.0.15 机制批次 §4.1 的落地：M1+M2 → M3+M2b → M4（2026-11-15…16；**交付态 = M1+M2+M3+M2b**，M4 试两批后**整件摘掉**）

规格 = `docs/denoiser_mechanism_spec.md` §4（2026-11-15 授权"一次补齐，不再一刀一测"）。三批做完五件里的四件：

| 位 | 内容 | 本批结论 |
|---|---|---|
| M1 | 递归历史（颜色历史 = à-trous 第 0 轮输出，那一轮 `.a` 透传 viewZ） | **成立**（与 M2 复合后；单跑时 lag/DCR 变差 → §6.1.0.14 回退） |
| M2 | 双速历史 + clamp-to-fast（删掉 YCoCg 5×5 邻域盒） | **成立** |
| M2b | 慢历史帽子 32 → 12 | **成立**（实测收回，不是调参） |
| M3 | à-trous 5×5×3 → 5×5×2（第 3 轮退化为逐字节拷贝，图拓扑不动） | **成立** |
| M4 | 一致性加权 2×2 双线性重投影 + 3×3 回退 | **不成立**：它唯一要改的那一列（`lag/signal`）**反升** 14–16%；三处实现修正后仍无收益 ⟹ **整件摘掉**，交付态不含 M4 |
| M5 | pre-blur | 不做（规格 §4.1 已裁决） |

三批各有一张 before/after 表，**每批的 after 就是下一批的 before**（同机、同量具、同配置副本、
绝对帧锚、单实例串行）。跨批可比性是**核出来**的、不是假设的：第三批的 before（= 第二批的 after 态）
四条腿里三条与第二批的 after 附件 **sha256 逐位相同**（`da88588c98c807f6` / `e93d89e839545d87` /
`d0ee1defb38f6db2`），lag 两列逐值相同（0.2874 / 0.0359）。⚠ 门洞静态腿在两批之间曾出现过
"统计同值、sha 不同"（第二批：`522ac32ae81b86ef` vs `ad2826320e26cbd5`）——这条腿自己带噪声地板，
只在同批内比较。

> **读这段前先知道**：下面「接线 / 判据 / op22 / 变异 / 读数」五段是 **M4 落地当时**（第一批）的现场
> 记录，M4 已在**本节的第三批整件摘除** ⟹ `denoiseReprojGather` / `denoiseTapWeight` / `denoiseHalfTap*` /
> `kReproj*` 这些符号现在**不在树里**（残留检查逐条断言过）。留着是为了让下一位不必重推一遍。

##### 接线（M4 这一件改在哪、为什么改在那）

| 改在哪 | 改动 |
|---|---|
| `rgl/shaders/rtgi_denoise_shape.slang` | 新增四条**零绑定纯函数**：`denoiseHalfTapGrid` / `denoiseHalfTapBase` / `denoiseHalfTapFrac`（样本点格网上的 2×2 左下角与亚格位置）与 `denoiseTapWeight(spatialW, inside, depthOk, normalOk)`（缺一枚有效位 ⟹ 权重恰为 0）。**为什么住 shape**：① 那个"先减样本偏移 `0.5 / kDenoiseHalfDownscale`"是 §「半分辨率对齐口径」那一刀修出来的口径，抄进消费者 = 第二份真相，而且错位**只在运动时**看得见 ⟹ 静态锚一条都不会红；② 有效位判断住在这里才有数值判据（探针 import shape，import 不到入口单元）——与 `denoiseChanStatsAdd` 的"闸门不许挪到调用点 `continue`"是同一条纪律。 |
| `rgl/shaders/rtgi_denoise_temporal.comp.slang` | ① 三枚阈值 `kReprojDepthRelTol = 0.01` / `kReprojNormalCos = 0.95` / `kReprojWeightFloor = 0.01`，**旧的单格两枚（`kDepthRelTol = 0.1` / `kNormalThreshold = 0.9`）整条删掉**（留着 = 两份真相，读代码的人不知道谁生效）；② 新增 `struct DenoiseReprojTaps` + `denoiseReprojGather(...)`：两档（2×2 双线性 → 3×3 等权）、逐格三判据、一次读满五张图；③ main 里三条历史（慢颜色 / 二阶矩 / 快颜色）改为吃**同一次**加权结果、只归一化一次（`1.0 / rp.sum`）。纹理作函数参数的先例 = legacy 尾 `bilerpHist`、`探针GIBilinearLoad`。 |

**一条刻意没跟着改的东西**（承重，不是遗漏）：**只有帧数**仍读最近格 `prevPx` —— `g_historyLen.r`
与快历史的 `.a` 都不吃加权，界那 3×3 的中心也仍是 `prevPx`。理由是**计数不是信号**：加权会造出
非整数帧数，而 `.a` 那条"1..12 的整数、fp16 逐个精确"的契约（§第四刀）就没了；先例 =
legacy 尾 `rtgi_temporal::histLen`（"颜色用双线性（连续性需要），长度用**最近**（保守性需要——
取邻域最大长度会把一个刚露出的像素当成 30 帧历史用）"）。判据 = 源树锚 ⑥。

##### 判据（一条新锚 + 五条被 M4 改写的旧锚）

新增用例「**denoise 尾 M4 一致性加权取格源树契约**」（`tests/test_restir_gi.cppm`），6 组：
① 格网换算住在 shape、且样本偏移由 `kDenoiseHalfDownscale` 导出（反向：temporal 里不许手抄 `- 0.25`）；
② 一次取格、三条历史共用（调用点恰 1 处、`1.0 / rp.sum` 恰 1 处、三条各吃一次）+ 反向半边
`g_history.Load` / `g_history2.Load` 在整个 pass 里**一次都不许出现**；③ 两档形状（`span = 2 : 3`、
地板判据在、两档各自定 `lo/span/spatialW` ⟹ 不许共用一组权重）；④ 三枚阈值就是规格的
0.01 / 0.95 / 0.01（`slangNum` 现读）+ 反向：旧两枚常量名不许回来；⑤ 有效位唯一入口
`denoiseTapWeight(...)` 恰一处、`res.sum += w;` 恰一处、加权累加恰三处；⑥ 两条帧数计数仍读单格整数
+ 反向：不许出现 `rp.fast.a` / `res.fast.a`。

M4 合法改写了**既有锚的五处 token**（逐条写清了"为什么这是 M4 的后果而不是判据失效"）：
`denoiseChanStatsClip(fastStats, h.rgb, …)` → `hSlow`；guard `if (mvOk && depthOk && normalOk)` →
`if (mvOk && tapsOk)`（判据下沉到逐格，"界只在历史被接受之后才算"这条次序判据不变）；
`accum2 = lerp(m2Cur, g_history2.Load(int3(prevPx, 0)), 1.0 - alpha)` →
`lerp(m2Cur, float4(h2, 0.0), 1.0 - alpha)`（"未钳 + 同一个 alpha"不变，变的只是来源；`.a` 从此
**显式**写 0，不再靠"两侧都是 0"被动得到）；快历史 `lerp(cur, fastPrev.rgb, …)` → `hFast`
（`fastPrev` 今天只贡献 `.a`）；以及 M1 锚里那条 accum2 同款钉法。

##### 设备探针 op22（**首次真跑**就红，红的是自守卫的口径）

`just test-gpu` 在 M1/M2、M3/M2b 两批都只编过、没执行过（任务书点名的洞）。第三批首次执行：

- 首跑：**FATAL @ `tests/test_restir_gi_algebra.cppm:3015`** `REQUIRE( cases[4].expected[slot] != cases[0].expected[slot] )`，值 `0.25 != 0.25`；FATAL 掐掉了整个 op22 用例（该次 gpu 汇总只走到 35688 断言，其后 662 条没跑）。
- 归因（不是设备输出、不是算式）：`clipExpected` / `kOpDenoiseChanStats` 在 HEAD 里**出现 0 次**（`git show HEAD:tests/test_restir_gi_algebra.cppm`）⟹ 这条 op22 与那条自守卫都是未提交的 M2 那批新写的，此前从未执行。
- 手推闭式（μ=(1/2,1/4,0)、σ=(1/4,1/4,1/4)，即该用例自己钉住的 ①）：γ=1 → Co 钳 1/2、Cg 钳 −1/4；γ=2 → Co 钳 3/4、Cg 钳 −1/2。绿通道 `B = Y − Co − Cg` 两档分别是 `1/2−1/2+1/4` 与 `1/2−3/4+1/2` = **同一个 1/4**——两档的位移在 B 上**正好对消**，所以"三条通道逐条不等"这个断言口径本身不成立。
- 处置（以算式为准）：删掉那条 `for (slot)` 循环，改成 ①显式钉 `cases[4].expected[2] == 0.25`（把对消推导写进注释）②"两档分得开"改判 R、G 两条（`1.25→1.75`、`0.25→0`，"γ 写死 1"仍然抓得住）。
- 修后：`just test-gpu` **78 例 / 78 通过 / 0 失败，36350 断言全过**（op22 十个子模式 ①–⑩ 第一次全部跑到设备）。

##### 变异（四条，全部真跑；源树锚只读文本 ⟹ 不重编，先例 = §「historyValid 判据」那三条）

工装 = `/tmp/opencode/m12_batch/mut4.py`（每条：不带元数据的 `cp` 备份 → 改 → 跑 → 记红 → 还原 +
`touch` → **重跑同一条过滤的基线并断言全绿**；并断言"命中用例数 ≥ 1"，否则 `-tc` 打错会读成假绿）。
落盘 `/tmp/opencode/m12_batch/mut4/<变异名>.log` / `.reds.txt` / `.baseline.log` / `summary.txt`。

| # | 变异（弱化，不删除） | 红点（文件:行） | 基线 |
|---|---|---|---|
| M1 | `kRtgiDenoiseCommits` 第一条的源接回 `kRtgiDenoiseAccumName`（= 关掉递归） | **2 条**：`test_restir_gi.cppm:4874`（正向）与 `:4881`（反向"源里不许出现 accum"） | 0 红 ✅ |
| M2 | `accum.rgb = lerp(cur, hClamped, …)` → 吃未钳的 `hSlow`（= 快历史裁剪失去消费点，退回单历史） | **1 条**：`test_restir_gi.cppm:4566`（FATAL，"界失去唯一消费点"） | 0 红 ✅ |
| M3 | `kRtgiDenoiseAtrousRounds = 2u` → `3u`（第 3 轮跑满 = M3 不存在） | **1 条**：`test_restir_gi.cppm:4982`（档位就是规格那一档） | 0 红 ✅ |
| M4 | `hSlow = rp.color * invW` → `g_history.Load(int3(prevPx,0)).rgb`（回最近邻） | **2 条**：`test_restir_gi.cppm:5082`（三条历史之一不再吃加权）与 `:5087`（`g_history.Load` 不许出现） | 0 红 ✅ |

四条**各跑了两遍**（第二遍在本批最后一次改注释之后）：红点数不变，只有 M4 第二条的行号随源文件
位移（5085 → 5087）⟹ 上表按第二次跑的输出写。⚠ M1 那条变异不需要再跑设备读数就能定案：
`just build` 的反射 SHA1 护栏在四条变异全部还原后仍然放行 ⟹ 还原是无损的（护栏按**内容哈希**判，
不看 mtime）。还原后全量基线：`just test` **1259 例 / 520550 断言**全绿。

##### 读数（before = M1+M2+M3+M2b 现测；after = +M4；同批串行、单实例、绝对帧锚）

全部落盘 `/tmp/opencode/m12_batch/{before4,after4}/summary.txt`（块 std / 火点 / over_top /
三档去脉冲 DCR / 各附件 sha）+ `dcr.json` + `{before4,after4}/dolly_*/result.txt` + 对照表
`compare4.txt`（`python3 compare3.py before4 after4`，解析不到打 `<MISSING>`）。
**四态链**（HEAD → +M1M2 → +M3M2b → +M4；前三列取自前两张表，跨批可比性见本节开头）：

| 列（越小越好，除注明） | HEAD | +M1+M2 | +M3+M2b | +M4 |
|---|---|---|---|---|
| 湿面 f64 块 std **p99** | 0.74180 | 0.10364 | 0.13642 | **0.13620** |
| 湿面 f256 块 std **p99** | 0.76876 | 0.09486 | 0.13882 | **0.13980** |
| 湿面 f64 / f256 块 std mean | 0.05660 / 0.05699 | 0.02002 / 0.01982 | 0.02457 / 0.02467 | 0.02464 / 0.02502 |
| 火点 p99.9 f64 / f256 | 1.7387 / 1.8039 | 0.4285 / 0.5030 | 0.5623 / 0.5757 | 0.5631 / 0.5791 |
| 削顶 over_top f64 / f256 | 70 / 70 | 0 / 0 | 0 / 0 | **0 / 0** ✅ |
| 门洞静态 块 std p99 | 0.32493 | 0.30976 | 0.31787 | 0.31802 |
| `lag/signal` 湿面 p50 | 0.2768 | 0.3630 | 0.2874 | **0.3287 ⚠ +14.4%** |
| `lag/signal` 门洞 p50 | 0.0287 | 0.0496 | 0.0359 | **0.0416 ⚠ +15.9%** |
| DCR〔median3〕f64 rms / med | 0.049150 / 0.015307 | 0.039560 / 0.010536 | 0.041546 / 0.013588 | 0.041545 / 0.013533 |
| DCR〔median3〕f256 rms / med | 0.046878 / 0.015382 | 0.040012 / 0.010166 | 0.041594 / 0.013724 | 0.041591 / 0.013702 |
| DCR〔median3+2x2〕f64 / f256 rms | 0.051667 / 0.050092 | 0.042099 / 0.042777 | 0.044407 / 0.044436 | 0.044412 / 0.044447 |

（DCR = **细节保持度**，越大越好；`none` / `median3` / `median3+2x2` 三档去脉冲全部并排落在
`dcr.json`，量具 = `/tmp/opencode/p2_detail/detail.py`，前处理档位由
`/tmp/opencode/m12_batch/dcr_metric.py --despike` 透传，**没有第二份算子**。）

**M4 的判决：不成立（判据 = 规格 §4.3 那条"任一列变差即该机制没配平"）。** 它唯一的目标是
把 lag 再降一档，实测**反向**：湿面 p50 +14.4%、mean +13.0%，门洞 p50 +15.9%、mean +15.0%；
其余各列几乎不动（块 std p99 f64 −0.2% / f256 +0.7%、火点 +0.1%/+0.6%、over_top 仍 0、
DCR〔median3〕rms −0.0%、med −0.2…−0.4%）。按 §4.4 的处置规则，这一列的消融档
（`M4 off` = 回最近邻）**就是本表的 before 列**：去掉 M4，lag 两列立刻回到
0.2874 / 0.0359 ⟹ 变差可归因到 M4 一件，不涉及"两件叠加才坏"。

机制解释（第一批写的版本已被第二批的读数推翻，这里只留站得住的那条）：矛头**不在回退档**。
证据是第二批把回退档从"9 格等权"换成"最近的一枚有效格"之后，**三条静态腿与第一批逐位相同**
（`3e74c3b0…` / `468edcf6…` / `f32f41fa…`，见下面第二批那节）——两种写法能给出同一张图，只可能是
那条路径在这些帧里**一次都没走**。于是变差只能落在主档那一步：**`1.0 / rp.sum` 这次归一化**。
中心格被逐格判据拒掉时，幸存的邻格被除以一个小于 1 的权重和 ⟹ **放大成满权重**，"另一个表面的
一格"就当成了"自己的历史"整格混进来。方向与 lag 上升同向，也与"其余列几乎不动"相容（2×2 的
亚像素混合本身只值 DCR 那 0.2–0.4%），湿面那颗钳白火点（(722,230)）是它的一个实例。
⚠ 两件事**没有测**，别当结论用：① 逐格判据里究竟是深度还是法向把中心格拒掉（没接计数器）；
② "从邻格借历史"的像素占比。要坐实得在主档加一档诊断；第一批那句"接受率只升不降"是推测、
且指错了档，已删。另外第一批还写过"静止机位下中心格必然过判据"（用 fp16 量子 2⁻¹¹ ≪ τ = 0.01
推的）——**这条也别再引用**：判据有三条，深度那条量级上确实宽，但整体过不过没有实测支持。
**没有**去调 τ 掩盖（任务书明确禁止用调档掩盖；规格 §4.5 当时标的正是 τ 这条风险，实测命中的是它的**反向**）。

**门禁与逐位锚**（M4 态；日志 `/tmp/opencode/m12_batch/logs_gate4/`，逐条取退出码）：

| 项 | 命令 | 读数 |
|---|---|---|
| 门禁四步 | `just build` → `just test` → `just test-gpu` → `just gates` | rc 全 0。`test` **1259 例 / 520550 断言**、`test-gpu` **78 例 / 36350 断言**、`gates` 五步全绿（第五步含门开逐位锚 `a7f66306a94ffb6e` 一并复现）。`just reflect` 在 M4 落地后跑过一次（M4 往 `rtgi_denoise_shape.slang` 加了纯函数，那份是反射输入，`reflection_manifest.txt` 因此更新）；M4 **没有**动 push/绑定面，此后每次构建都由 SHA1 护栏放行 ⟹ 生成物未漂 |
| 三枚门关逐位锚 ×2 | `just shot --start-frame 64`（default / `rtgi.restir=true` / 再加 `restir_spatial=true`） | **6/6 逐位复现**：`a7f66306a94ffb6e` ×2 / `eb35e367f7de1fc7` ×2 / `54ce5bd9e64d16ef` ×2 |
| 出厂档与 legacy 尾 | `configs/runtime.lua:485` `denoise_shape = false` | 三枚锚的 `denoise_shape` 都是**关**的 ⟹ 锚不动只证明"门关路径没被改坏"。门**开**（`denoise_shape=true`）那条交付路径**没有逐位锚**——这是既有缺口，本批没有补，M4 的读数因此全部来自量具而不是锚 |

##### 本刀新记的三条口径（写给下一位）

1. 🔴 **静态腿不是 mv=0。** `velocity.frag.slang:25` 写明 `prevViewProj` 是**抖动后**的矩阵，
   而出厂 `fsr.jitter = true` ⟹ 静止机位每帧都有亚像素 mv。任何"静止时逐位不变"的预期在
   **重投影取格**这类改动上都不成立（实测四态静态腿 sha 全不同，只是量级到 1e-3…1e-2）。
   要真拿"逐位不变"当判据，得先把抖动关掉（`fsr.jitter=false`）另开一臂。
2. 🔴 **备份/还原不许保留 mtime，且还原后要重编再量。** 本批栽过一次新形态：为跑 before 腿把
   改动反打回、再 `cp -p` 从备份还原 ⟹ 源文件 mtime 比 00:41 那次 `rtgi_atrous.comp.spv` 还早
   ⟹ ninja 判定"无需重编"，**构建 rc=0 而改动根本不在产物里**（SPV sha 一字未变才发现）。
   `just build` 的反射护栏按**内容**判，抓不到这一类；能抓的只有"重编后比对 SPV 哈希"。
   skill `rgl-test-discipline` ①记过 `cp -p` / `mv` 两种，这是第三种触发场景（跨"反打回"往返）。
3. 🔴 **自守语句（"两档必须分得开"）不许要求逐通道都不同。** op22 那条就是被这种写法挡在
   首次执行之外；闭式解对消在 YCoCg 这类线性变换里是常态。判"分得开"要指名**哪几条**分得开。

##### 第二批：把 M4 按"是实现问题"改三处（2026-11-16；改完仍然无收益）

主 agent 读代码后判定第一批的坏档是实现问题，逐条对应：

| # | 改了什么（一行） |
|---|---|
| 1 | 回退档的窗口中心 `floor(采样点)` → **`round(采样点)`**（`base + int2(frac.x >= 0.5 ? 1 : 0, …)`）；原来那套"以 `base` 为中心、两档共用 `lo`/`span`"的写法整条删掉，锚里钉"它回来即红"。中心取 floor 时窗口向来的方向多探一格、向去的方向少探一格（frac→1 时采样点几乎贴着窗口边界，偏差近一个半纹素 = 2 个全分辨率像素）。 |
| 2 | 回退档从"最多 9 格**等权**"改成"通过判据的、**离采样点最近的单格**"：按 d² 选优（`if (w > 0.0 && d2 < bestD2)`），选中后 `res.sum = 1.0` ⟹ 调用方那次 `1/Σw` 是恒等。**没有**用 tent 加权（任务书允许，但"回退 = 找一格可信的历史，不是加大混合"这条更硬）。锚里反向钉"回退档里出现任何累加即红"（`res.moments +=`、`res.sum += w;` 各必须恰 1 处，都在主档）。 |
| 3 | 深度判据换量纲：`τ = 0.01` 与旧的 `kDepthEps = 1e-3` **整条删掉**，改成 SVGF 那一族的自适应容差 `|prevZ − curZ| ≤ kDepthSigma·(|∇_mv Z| + kDepthEpsAbs + kDepthEpsRel·curZ)`，`kDepthSigma = 2`；梯度 = 当前帧 `guides0` 在 `q` 与 `q + gradStep` 的一阶差分（每格多 **1** 次 Load，`q` 那枚本来就要读；`gradStep` 取 mv 主轴那一格、每像素算一次、两档共用）。两档合并成**同一处**探针 `denoiseTapProbe`（判据抄两遍 = 将来只改一档、两档接受率悄悄不同）。 |

**一处报备的偏离**（随第三批一起撤销，记在这里是因为理由本身仍然成立）：`eps` 写成
`kDepthEpsAbs(1 mm) + kDepthEpsRel(2⁻¹¹ ≈ 4.88e-4)·curZ`，而不是论文里那个绝对常数。原因是本链
`prevZ`（历史 `.a`）与 `curZ`（`guides0.x`）**两边都住在 `rgba16_sfloat`**
（`git:render_graph_decorate_rtgi_denoise.cppm:88/101`：`guides0` 与 `hist` 同为 `kRtgiSignalFormat`）：
20 m 处 fp16 自己的量子就 ~10 mm，只给绝对 eps 会让**平坦而远**的表面每格都被判死——症状与容差
过紧一模一样，根因却是通道精度。0.049% 仍比原来的 1% 紧 20 倍，注释里写明"这是存储量子、不是
τ 换名回来"。

| 列 | before6（= M1+M2+M3+M2b） | after6（修好的 M4） | 变化 |
|---|---|---|---|
| 湿面 f64 块 std max / p99 / mean | 0.53411 / 0.13642 / 0.02457 | 0.53795 / 0.13620 / 0.02464 | +0.7% / −0.2% / +0.3% |
| 湿面 f256 块 std max / p99 / mean | 0.34192 / 0.13882 / 0.02467 | **0.49037** / 0.13980 / 0.02502 | **+43.4%** / +0.7% / +1.4% |
| 湿面 火点 p99.9 f64 / f256 | 0.5623 / 0.5757 | 0.5631 / 0.5791 | +0.1% / +0.6% |
| 削顶 over_top f64 / f256 | 0 / 0 | 0 / 0 | — ✅ |
| 门洞静态 块 std max / p99 | 0.36372 / 0.31787 | 0.36367 / 0.31802 | −0.0% / +0.0% |
| `lag/signal` 湿面 p50 / mean | 0.2874 / 0.2918 | **0.3275** / 0.3207 | **+14.0%** / +9.9% |
| `lag/signal` 门洞 p50 / mean | 0.0359 / 0.0366 | **0.0378** / 0.0385 | **+5.3%** / +5.2% |
| DCR〔median3〕f64 rms / med | 0.041546 / 0.013588 | 0.041545 / 0.013533 | −0.0% / −0.4% |
| DCR〔median3〕f256 rms / med | 0.041594 / 0.013724 | 0.041591 / 0.013702 | −0.0% / −0.2% |

三处修法**确实动了门洞那一列**（坏档 +15.9% → +5.3%，收回大半），但两条腿都仍差于 M4-off，
**lag 没有降**；`+43%` 那一列原样还在。读数落盘 `compare6.txt`（`python3 compare3.py before6 after6`）
+ `{before6,after6}/summary.txt`、`{before6,after6}/dolly_*/result.txt`。

**那 +43% 被定位成一个块、一颗像素，并被证明不是回退档造成的**（脚本 `/tmp/opencode/m12_batch/locate_max_block.py`，
它先把 max/p99/mean 与 `p0_raw/analyze.py::block_std` **对拍逐值等**才敢报坐标）：

- 880 个 32×32 块里只有 **(704,224)** 变差：`0.19022 → 0.49037`（2.58×）；其余 879 块最大
  Δ 只有 +0.00373（多在 0.1% 内）⟹ "max +43%" 是单块事件，不是整片退化。
- 块内元凶是 **(722,230)** 一格：luma `0.821 → 10.500`（线性 RGB `(0.966,0.808,0.528) →
  (12.547,10.312,6.332)`，8bit sRGB 钳成纯白），旁边 2–3 格 3–6，形状对应"从相邻半纹素
  （1 半 texel = 2×2 全像素）把历史拽过来"。证据图 `speck_{before6,after6}_64x.png`（64×64、4× 放大）、
  `maxblk_{before6,after6}_576_96.png`（256×256）。
- **修 1/修 2 没碰它**：after6 的三条静态腿与 after4（坏 M4）**逐位相同**
  （`3e74c3b0db9749e5` / `468edcf682998f32` / `f32f41fa1ffc910b`）。这条等式同时给出两件事：
  静止腿里**回退档一次都没触发**；坏点出在**主档 2×2 + `1/Σw` 归一化**（见上节改写后的机制解释）。

门禁（M4 修正态）：`just reflect` + `just build` rc=0（`rtgi_denoise_temporal.comp.spv` 13456 → **17968** B）；
`just test` **1259 例 / 520563 断言**；`just test-gpu` **78 / 36350**；`just gates` rc=0；三枚门关锚 ×2
= **6/6 逐位复现**。变异 **7 条全部真跑并红**（4 条规定的 M1/M2/M3/M4 + 3 条专门咬这次修法的：
中心退回 `base`、回退档改回等权混合、深度判据退回固定百分比），还原后基线 7/7 全绿 → `mut5/`。

##### 第三批：**M4 整件摘掉**（2026-11-16；**交付态 = M1+M2+M3+M2b**）

预登记判据（规格 §4.4：任一机制的目标列变差 → 摘这一件、保留其余）+ 用户复核
`compare4.txt` / `compare6.txt` 后的裁决：**M4 的实现诊断是错的，这件对本链的推拉无收益、只有小害**
（三处修完 lag 仍不降、`+43%` 原样、DCR 全在 ±0.4%）⟹ 整件回退，只退 M4。

**回退是机械的，不是手写第二遍**：替换对由 ast 从三个正向补丁脚本里**抽出来**反向用
（`/tmp/opencode/m12_batch/m4_pairs.py` 12 对 + `/tmp/opencode/m12_batch/m4fix_engine_pairs.py` 6 对 + `/tmp/opencode/m12_batch/m4fix_tests_pairs.py` 6 对 +
`/tmp/opencode/m12_batch/m4_tests_pairs.py` 5 对），另有 **4 处"补丁落地之后又直接改过"的文本**先折回补丁当时写下的形状
（`accum2` 那行与它上面的注释、锚点里对应的两处），再删掉 M4 那条锚点用例（111 行 / 1 个 TEST_CASE）。
驱动 = `/tmp/opencode/m12_batch/revert_m4_all.py`（先 `--dry` 断言 7 步全部恰命中 + 残留/回归检查通过，再写盘）。

**无损证明走的是两条独立路径撞同一个终点**：`A` = 从"修好的 M4"全退（本批），`B` = 从"坏 M4"备份
只退引擎层（= 上一批产生 `before6` 那次构建用的文本）。两份产物**逐字节相同**
（`rtgi_denoise_temporal.comp.slang` 44270 B、`rtgi_denoise_shape.slang` 19255 B）⟹ 摘到的终点位置与
`before6` 那份构建同文本（脚本 `/tmp/opencode/m12_batch/ab_proof.py`）。残留检查同时断言：M4 的 **16 枚**符号/字样（`denoiseReproj` / `denoiseTap` / `kReproj` / `denoiseHalfTap` /
`hSlow` / `hFast` / `invW` / `gradStep` / `kDepthSigma` / `kDepthEpsAbs` / `kDepthEpsRel` … 另有
`h2, 0.0`、` h2`、`一致性加权取格` 三条专防"退一半"）一个都不在，而 M2 那两枚单格常量（`kDepthRelTol = 0.1` / `kNormalThreshold = 0.9`）、
M1 的 `rtgiDenoiseRecursionOutName()`、M2b 的 `kMaxHistoryLength = 12.0` 与 `kMaxFastHistoryLength = 6.0`、
γ=`kFastClipGamma`、M3 的 `kRtgiDenoiseAtrousRounds = 2u` 与 `copyOnly` **全部在场**。

| 项 | 读数（`m4off` = 摘掉 M4 之后现测） |
|---|---|
| 湿面 f64 静态腿 | 块 std max 0.53411 / p99 0.13642 / mean 0.02457，火点 p99.9 0.5623，over_top 0，**sha `da88588c98c807f6`** |
| 湿面 f256 静态腿 | max 0.34192 / p99 0.13882 / mean 0.02467，火点 0.5757，over_top 0，**sha `e93d89e839545d87`** |
| 门洞静态腿 | max 0.36372 / p99 0.31787 / mean 0.08177，**sha `d0ee1defb38f6db2`** |
| `lag/signal` 湿面 | p50 **0.2874**（A/B 两臂同值），mean 0.2919 / 0.2918，p99 0.3535 |
| `lag/signal` 门洞 | p50 **0.0359**（两臂同值），mean 0.0366，p99 0.0423 |
| DCR（三档去脉冲，全 7 行） | 与 before6 **去 tag 前缀后逐行逐值相同**（`median3`：f64 rms 0.041546 / med 0.013588；f256 0.041594 / 0.013724） |
| `rtgi_denoise_temporal.comp.spv` | **17968 → 10096 B**（M4 的代码不在产物里，这是"改动真的进了构建"的旁证） |

**验收 = 与 `before6` / `before4` 逐位相同**：三条静态腿 sha 与 `before6`、`before4`、上一批的
`after3` **四个态全部相同**（`da88588c…` / `e93d89e8…` / `d0ee1def…`）——同一台机器、同一套量具、
跨 4 次测量、约 3 小时。推拉腿不是逐位确定量具（见下面口径 ③），所以对法是这样做的：把
**同文本的 6 次跑**（`before4`/`before6`/`m4off` × A/B 两臂）池化成噪声带，再看跨态差——
湿面 15 组两两最大偏差 min 0.0000 / 中位 0.0028 / **max 0.0076**，而 `m4off↔before6` 是
A↔A 0.0021、B↔B 0.0076 ⟹ **落在带内**；门洞池化 max 0.0121 / 中位 0.0104，跨态 0.0049 / 0.0104 ⟹ 同样在带内。
聚合分位数（p50/mean，即项目主口径）本身逐值相同。脚本与表 → `m4off_vs_before6_lag.txt`、
`m4off_vs_before6_dcr.txt`。

**本批门禁与锚**（`just build` → `just test` → `just test-gpu` → `just gates` → 三枚门关锚 ×2；
逐条取退出码，日志 `/tmp/opencode/m12_batch/logs_gate5/`）：

| 步 | 结果 |
|---|---|
| `just reflect` + `just build` | rc=0；`rtgi_denoise_temporal.comp.spv` **17968 → 10096 B**（M4 的代码确实不在产物里） |
| `just test` | **1258 例 / 520513 断言** 全绿（比 M4 态少 1 例 / 50 断言 = 删掉的 M4 锚点用例） |
| `just test-gpu` | **78 例 / 36350 断言** 全绿（M4 没动设备探针，op22 仍在跑） |
| `just gates` | rc=0，五道全 ok。⚠ **第一次跑是红的**（`just checks --strict` ERROR 9 条 + 1 黑话词）：新写的文档把临时脚本写成**裸文件名**（检查器把它当项目内指针、要求磁盘上存在）+ 用了一个对照表里处置为「换掉」的黑话词。处置是**改文档**（补全成 `/tmp/opencode/m12_batch/…` 全路径、把那个词换成白话），**没有**去登记棘轮额度、没有改阈值 → `06_gates_final.log` rc=0 |
| 三枚门关逐位锚 ×2 | **6/6 逐位复现**：`a7f66306a94ffb6e` ×2 / `eb35e367f7de1fc7` ×2 / `54ce5bd9e64d16ef` ×2（出厂 `denoise_shape = false`，锚对 denoise 尾结构性失明这条**照旧成立**，见本节开头那张表） |
| 串行核对 | 变异链 09:46:39 收工（`mut6/` 的 7 份日志同一秒），门禁链 09:48:48 起跑、三枚锚 09:50:04–09:50:39 ⟹ 两条链没撞。文档改完之后又跑了两遍 `just gates`（09:52:16 / 09:55:06）都 rc=0，而引擎二进制 sha 始终是 `e58ac9656ec43a01` ⟹ 那 6 次锚读数对应的就是现在这个二进制 |

**变异（M4 那条随整件删掉，保留三条）**：`/tmp/opencode/m12_batch/mut6.py` 全部真跑 →

| 变异（弱化，不删除） | 红点 | 还原后基线 |
|---|---|---|
| M1 `kRtgiDenoiseCommits` 第一条的源接回 `kRtgiDenoiseAccumName` | **2 条**：`test_restir_gi.cppm:4868`（正向）/ `:4875`（反向"源里不许出现 accum"） | 0 红 ✅ |
| M2 `accum.rgb = lerp(cur, hClamped, …)` → 吃未钳的 `hSlow` | **1 条**：`test_restir_gi.cppm:4565`（FATAL，界失去唯一消费点） | 0 红 ✅ |
| M3 `kRtgiDenoiseAtrousRounds = 2u` → `3u` | **1 条**：`test_restir_gi.cppm:4972` | 0 红 ✅ |

`just test` 从 M4 态的 1259 例回到 **1258 例 / 520513 断言**（−1 例 / −50 断言 = 删掉的 M4 锚点用例），
`just test-gpu` **78 例 / 36350 断言**不变（M4 没动设备探针；op22 那条仍在跑）。

##### 本批（第二、三批）新记的四条口径

1. 🔴 **反向脚本 `--dry` 跑过 ≠ 写盘过。** 实测翻车一次：第一批收口后我把"反打回"只跑了 `--dry`
   就去量 `before5`，那份数其实是**坏 M4 态**——当场被哈希抓出（`before5` 三条静态腿与 `after4`
   逐位相同，而 M4-off 是另一组）。判据：反打回之后必须看到**产物变化**（SPV 字节数或构建日志），
   且静态腿 sha **必须换一组**；换了才叫回退。（那份数没有作废用途：它正好是同机同量具隔 1 小时的
   逐位复现证明，本批拿它当自检。）
2. 🔴 **量具会自己出声，别绕过它。** imgqa 有一条按 mtime 判的"SPV 疑似过期"闸门：变异还原用的是
   不带元数据的 `cp` + `touch`，源文件因此比 SPV 新 ⟹ 推拉两条腿 `rc=1 [采集失败]` 而**静态腿照跑**
   （半绿最危险）。处置是 `just build` 再跑腿，不是关掉闸门。
3. 🔴 **推拉腿（`lag/signal`）不是逐位确定量具**，同文本跨进程 6 次跑的逐行最大偏差到 **0.0076**
   （湿面）/ **0.0121**（门洞）⟹ 这一列只能报聚合分位数到 4 位，逐行差必须先对着"同文本池化带宽"
   说事，不许把跑间噪声读成机制变化。静态腿（绝对帧锚 + raw 附件 sha）没有这个问题，继续当判据。
4. ⚠ **源树锚里"不许出现某串"的名单要钉整条声明，不能钉子串。** 第一版把 `"kDepthEps"` 列进
   禁止名单，而当时的新常量叫 `kDepthEpsAbs` / `kDepthEpsRel`——包含该子串 ⟹ 自己被自己的代码判红。
   改钉 `static const float kDepthEps = 1e-3;` 才既禁得住旧判据回来、又不误伤新写法。

#### 6.1.0.16 机制批次第四刀：方差的**逐轮**传播（SVGF §4.3/§4.4；2026-11-16；只开在 `rtgi.denoise_shape` 尾；**验收不合格 → 已裁决=回退，本节保留读数台账**）

**只回答一个问题**：三轮 à-trous 里，粗尺度那一轮的亮度权重 σ_l 如果吃的不是"现算的未滤波矩"，
而是**上一轮跟颜色一起滤过的那份方差**，S1（残余噪声）/ S2（边宽）/ 块 std（低频）会不会同向变好。
SVGF §4.3/§4.4 的标准写法就是"每轮同时滤颜色与方差"；本仓到本刀为止每轮回头读 `max(0, m2 − m1²)`
—— 滤过一遍之后噪声已经小了、σ_l 却还按未滤波的量开范围，粗尺度那轮因此过度模糊（细节损失 87.5%
落在这一级，§6.1.0.12）。核形（5×5 孔洞）/ 轮数（真滤波 2 轮）/ step / 深度与法向权重 / `.a` 的跨环
契约 / alpha / 递归历史 / 双速历史 **一个都没动**，动的只有"喂给 σ_l 的那个 var 是哪一轮的"。

🔴 **不许把它读成 §6.1.0.10 的重做**（那刀"σ 换成空间滤过的方差"已按预登记判据回退，块 std
max +48.6% / p99 +93.6%）。四处实质差别：

| | §6.1.0.10（已回退） | 本刀 |
|---|---|---|
| var 从哪来 | `g_m2.a`，而 `rtgi_denoise_accum2.a` 是 temporal 整条 `float4` lerp 写出来的 ⟹ 它是方差的**时域 EMA**，"换口径"与"做平均"两件事混在一条通道里（当时自己写了这条归因警告） | 新增一枚**帧内**附件 `rtgi_denoise_var0`，只有 à-trous 自己读写；`.a` 一个字节没动（`accum2` 仍是纯二阶矩、仍是帧末 `commit2` 的源 = 下一帧的矩历史） |
| 第 0 轮 | 换（第 0 轮就吃新口径） | **不换**：仍吃 `max(0, m2 − m1²)`，与本刀之前逐字同；差异从第 1 轮开始 ⟹ M1 那条递归历史的源边没被动 |
| 变化方向 | `.a` 比反解值**系统偏大**（当时列的"任何换 σ² 口径的刀必须先单独量口径"就是这条） | 只可能**收紧**：`Var_{k+1} = Σw²Var_k/(Σw)² ≤ max Var_k`（`Σw² ≤ (Σw)²`），不引入新量纲、不需要重标 `kSigmaLumaEps` |
| 结果 | 块 std ×1.5 | 块 std **+1.3%**（下面读数）——同一族方向、**小两个数量级**，但方向仍然没翻过来 |

⚠ 与 `docs/denoiser_mechanism_spec.md` §1.2 的关系（那条写着"矩方差在 ReSTIR 输入上不可靠 ⟹ A/A′/F
三刀修方差来源全部失败是**设计性**的，停止在方差来源上打补丁"）：本刀同属"改 σ 的输入"这一族，
所以它是那条结论的一次**受控反例尝试**，判据按 §1.2 的教训预先钉在验收列里（块 std 不许升）。
读数是"块 std 微升、lag 与墙面细节微升" ⟹ 它既不是推翻 §1.2，也不是第 5 次无账补丁：方向与 §1.2
同侧（噪声搬进块频段），幅度比 §6.1.0.10 小两个数量级。

##### 接线（谁读写哪张、两枚 push 位从哪来）

| à-trous 轮 | step | `g_varIn`(binding 6) | `g_varOut`(7) | push `varFromChain`/`varWrite` | 本轮 σ_l 吃的数 |
|---|---|---|---|---|---|
| 0（播种） | 1 | —— | `rtgi_denoise_var0` | `0` / `1` | `max(0, m2 − m1²)`（与本刀之前逐字同） |
| 1（携带） | 2 | `rtgi_denoise_var0` | ——（后面没有真滤波轮） | `1` / `0` | 第 0 轮滤过的 `var0.r` |
| 2（M3 的拷贝轮） | 4 | —— | —— | `0` / `0` | 早退，不读不写 |
| legacy 尾 / 出厂档（`denoise_shape=false`）**每一轮** | 1/2/4 | —— | —— | `0` / `0` | `max(0, m2 − m1²)`（本刀之前那条） |

· 唯一决定点 = `rgl/scene/render_graph.cppm::rtgiAtrousVarStage(round, denoiseShape)`（纯 constexpr）。
  三个消费者吃同一行：图装饰器按它挂边、节点体按它领堆槽并填两枚 push 位、测试按它取期望。
  同文件 `static_assert(rtgiAtrousVarChainClosed())` 钉六条不变式（写了必须被下一轮读 / 读了必须被
  上一轮写过 / 同一轮不许读写同一枚 / 播种档位只可能是第 0 轮 / **门关三档结构性无链** / 名字池装得下
  要申报的条数）——"回头读未滤波矩"这件事在结构上表达不出来，就是这条 assert 的意义。
  六条各拆成一个具名 constexpr 谓词（第一版写成合取式里的六个 `if`，`style-check` 报**认知复杂度 24
  > 15**；拆开不是压数：合取式在编译期只说"整条不成立"，拆开之后每个方向各有一个函数名可归因）。
· **存这份方差的图** = 新增的半分辨率附件 `rtgi_denoise_var0`，格式 `kRtgiMomentFormat`（rgba32f），
  `.r` 存**亮度域标量**。
  为什么必须是**新附件**而不是"塞一个空闲通道"：第 0 轮输出的 `.a` 是跨环契约（viewZ，temporal 的
  disocclusion 深度判据 + M1 的源边）；`accum2.a` 看着恒 0 但它是本 pass 的输入 `g_m2` ⟹ 吃它就得给
  它一枚 UAV = 25 抽头核"读邻居 / 写本格"的自别名，而且它还是帧末 `commit2` 的源（写脏 = 第三刀那族
  "两条矩不同口径"的病复发）。var 是 **L² 量纲**（天空 L~400 ⟹ L²≈1.6e5 超 fp16 上限 65504）⟹ 与
  `accum2` 同档，不省这一半带宽。名字池 `kRtgiDenoiseVarNames` 留两格，而**申报只按
  `rtgiAtrousVarCarrierCount()` = 真滤波轮数 − 1**（= 1 张）：申报没人读的那张 = 白涨一张半分辨率
  RGBA32F + 每帧一次全屏写 + 一条"附件从未被引用"。
· 门关 / 本轮用不上时那两枚 binding **不新开 1×1 占位图**，而复用本轮已在场的同型描述符
  （`g_varIn` ← `g_m2` 的采样槽、`g_varOut` ← 本轮 `g_out` 的 storage 槽），由两枚 push 位保证一条都不
  碰。三条理由：不新增 RT 分配与描述符槽；`ComputeAccessLog` 的 hazard 判据第①条排除**同实例内**配对
  （先例 = round 0 的 `g_m1`/`g_prev` 同槽）⟹ 不派生新 hazard 类，不必往 `offgraph_sync` 塞假边；
  新开占位图还要额外背一条"UNDEFINED 布局的 storage image 被绑进 dispatch"的账（先例 `evssmFallback`）。
· 门控用 **push 位**而不是 `#ifdef` 出第二份 SPV（`light.frag` 的 IZB_CONSUME 先例）：本仓
  compute-binding 接口表按 **`.slang` 源文件名**建（`cmake/RglReflection.cmake` 的
  `rgl_reflect_compute_access` 只列源文件），变体 SPV 的表键查不到 ⟹ 要用变体得先扩反射管线。
  🔴 **代价 = 门关逐位不变不是构造性的**：SPV 恒声明那两枚 binding、恒带那两枚 push 位（36→40B），
  不变性靠"两枚位恒 0 + 那两枚槽是别名"共同成立 ⟹ 判据只能是像素锚 + 源树计数（mut3 就是这条的正面对证）。

##### 判据（数值与接线各一半；缺一半就有"探针绿、产品错"的洞 → M24/M33/M34）

· **设备探针 op24**（`tests/shaders/restir_gi_algebra.comp.slang` + `tests/test_restir_gi_algebra.cppm`，
  13 个 case 一次 dispatch）：直测 `rtgi_denoise_shape.slang` 那三条**产品真函数**；四个子模式（0 播种 /
  1 两抽头端到端 / 2 只收尾 / 3 只累加）+ 未知子模式恒 0 的协议哨兵。每条 case 并排交回**对照形状**
  （= 某种写错的形状），C++ 侧 `REQUIRE` 对照与真值**互不相等**：相等的用例对那种错失明，而那种绿
  比没有更坏（两档"退化同形"点名写出：S3 健康格、A2 零权重抽头）。四条对照分别钉：去掉逐通道
  `max(0,·)`（S2 真值 0.2166 / 对照 **−0.2473**，产品侧下一次 `sqrt` 直接 NaN）、先投影到亮度域再相减
  再钳（S2 对照 0）、`w²` 漏成 `w`（C1 真值 0.8125 / 对照 0.875）、分母不平方与分母误用 `Σw²`
  （0.8125 vs 1.625 vs 1.3；C1 **刻意不等权**，等权两抽头时 `Σw²` 与 `(Σw)²/2` 巧合相近 ⟹ 失明）。
  末尾两条**与被测算子写法无关**的性质判据：`分母不平方对照 / 真值` 必须恰等于 Σw（C1=2、C2=4，
  dyadic 取值 ⟹ 逐位判）；去钳对照只在越界格更小、健康格同值（那道钳是选择性的，不是整条式子被换）。
· **图侧**（`tests/test_render_graph.cppm`「rtgi.denoise_shape 的门控」）：denoise 附件表 13 → **14 行**逐行连
  格式（`var0` = moment 档）；两档差值 pass 7 / 附件 **14**（门开绝对数 25 pass / **45** 附件）；按轮
  **写死字面量**的方差边（第 0 轮只写、第 1 轮只读、第 2 轮两枚都不挂）+ 每轮输入/输出**条数**随边数
  走；反向半边三条 = 非期望的那一轮读写 `var0` 一律不许在、`var1`（名字池第二格）**不得出现在附件表**、
  门关与 `restir=false + denoiseShape=true` 两档十四张 denoise 附件一张都不在。
· **接口面**：`test_compute_bindings.cppm` 把 à-trous 的写侧枚数从"只有 `g_out`"改成**恰两枚**
  （`g_out` + `g_varOut`）并按名+号钉死（表 14 → 16 条），反向半边 = 单数 `g_var` / `g_var0` 不许出现
  （回来了 = 同一轮读写同一枚的自别名）；`test_compute_push_layout.cppm` 按名 offsetof：
  `varFromChain`@28 / `varWrite`@32 / `pad2`@36、`sizeof` 32 → **40**。
· **源树锚**（`tests/test_restir_gi.cppm`「denoise 尾方差逐轮传播源树契约」，5 组 47 断言）：算式只准出现在
  纯函数层一处（入口单元里 `sumW2Var / (` 与 `w * w * var` 命中必须为 0）；两枚 push 位的**出现次数**
  （`varWrite` 守三处：天空格 / 抽头累加 / 收尾写；`varFromChain` 两处）；决定点 `if (!denoiseShape)` 排在
  `round` 之前 + 播种分支恰一处 + 没有 `round <= 1` 形态；装饰器与节点体**都不许写死方差图名**（只能吃
  决定点）、节点体"两枚位 = 两枚名字非空"与两枚别名各恰一处；亮度系数与探针测试侧那组 Rec.709 配对
  （入口单元不可 import ⟹ 这半只能在这里对账）。另钉一条容易忽略的：`g_m1.Load` 在 à-trous 里**恰
  一次**（抽头播种复用已在手的 `cQ`），它合法的前提"round 0 的 `g_prev` 与 `g_m1` 同图"由同一用例 ④
  的 `atrousInputNames` 锚钉住。
· **运行期自证**（只在改动在场的构建上可用）：节点体那行日志把"这一轮读写哪两张 / 两枚位是什么"打成
  运行期事实。实测三行（`/tmp/opencode/varm/after/wet/run.log:193,199,204`）：
  `atrous0 … 方差链 varIn=别名(g_m2 槽) varOut=rtgi_denoise_var0 ⟹ 位 fromChain=0 write=1` /
  `atrous1 … varIn=rtgi_denoise_var0 varOut=别名(g_out 槽) ⟹ fromChain=1 write=0` /
  `atrous2 … varIn=别名(g_m2 槽) varOut=别名(g_out 槽) ⟹ fromChain=0 write=0`。

##### 变异实测（三条都真跑；`/tmp/opencode/varm/mut.py`，原件逐字节还原）

| # | 变异 | 红了什么（实测） | 没红什么（同样是结论） |
|---|---|---|---|
| mut1 | 节点体 `varFromChain` 写死 `0u`（图边照挂、var0 照写，σ_l 永远回头吃未滤波矩 = 机制整条关掉） | `just test` **恰红一条** = 源树锚 ④（`test_restir_gi.cppm:6036`，1260 例里 1 例 / 1 断言红）；**读数回到 before**：湿面 f64 raw sha `1bfb7bf08e099763` 与 before **逐位相同**，两帧块 std 四个数逐字相同（`mut1/wet_readout.txt`） | `test_render_graph` 全绿（图声明没被改）、op24 全绿（探针按显式入参跑）⟹ M33/M34 那句话的实测形状：**数值判据与接线判据缺一半就有洞** |
| mut2 | `denoiseVarAccumAdd` 的 `w * w` → `w`（平方漏在权重上） | `just test-gpu` **恰红 op24 一例**（10 断言）：C1 `[0]` 实机 **0.875** ≠ 期望 0.8125，`[2]` 1.75 ≠ 1.625，`[4]` 1.4 ≠ 1.3，`[5]` 累加态同步变（`testgpu_mut2b.log:2609-2626`） | 同例的 `[1]`/`[3]` 两条对照槽**不动**（它们不走被测函数 ⟹ 证明对照是独立第二实现）；其余 78 例全绿（门关档 `varWrite=0`，这条算式根本不执行） |
| mut3 | 删掉收尾那层 `if (push.varWrite != 0u)`（无条件把方差写进 `g_varOut`） | 门关出厂锚**当场改掉**：`a7f66306a94ffb6e` → `dec2d625056ae4a9`（`mut3_shot.log`）；源树锚 ② 同步红（`push.varWrite != 0u` 计数 2 ≠ 3，同例其余 46 断言绿） | 这就是"门关逐位不变**不是**构造性的"的正面对证：门关档 `g_varOut` 别名到本轮 `g_out`，守卫一掉 = 每轮把 `denoiseVarFinish(0,0)=0` 盖回刚滤好的颜色 ⟹ 那三枚锚真的在守这件事 |

⚠ **改 `.slang` 的变异必须连 `just reflect` 一起走**（本刀实测：只改 shader 就 `just build` ⟹
`reflection_check` 的 SHA1 护栏 **FATAL 挡住构建**，`build_mut2.log:12`），还原则必须连
`rgl/generated/` 一起按快照还原（本刀用 `rsync -a --delete /tmp/opencode/varm/gen_baseline/ rgl/generated/`）。
§6.1.0.10 的 mut 工装已经写过这条，本刀是第二次踩在同一处 —— 说明它该进 skill 而不只是任务文档。

##### 读数（before/after 同会话串行同批，四列；机器读的表 = `python3 /tmp/opencode/varm/compare.py before after`）

配置：湿面 = 用户新湿面机位（`mode="fps"` pos `{0.053048,0.047132,0.163680}` tgt `{-0.098678,0.001578,0.071929}`
fov 45）+ `restir=true + restir_spatial=true + denoise_shape=true + aa=off`；门洞 = 同档换 doorframe 机位；
推拉两腿 = `imgqa rtgi-dolly --camera wetground/doorframe`（该量具只认 `kBistroCams` 预设 ⟹ **机位与
静态两腿不是同一个**，这一列只能当"同臂内前后比"，不能与静态列交叉比）。四腿 rc 全 0、`errors=0`。

| 列 | 档 | before → after | Δ |
|---|---|---|---|
| 1 块 std 32×32 | 湿面 f64 max | 0.27121 → 0.27482 | **+1.33%**（升 = 变差） |
| | 湿面 f64 p99 / mean | 0.24181 → 0.24324 / 0.05287 → 0.05325 | +0.59% / +0.72% |
| | 湿面 f256 max / p99 / mean | 0.27689 → 0.27997 / 0.23686 → 0.23971 / 0.05340 → 0.05387 | +1.11% / +1.20% / +0.88% |
| | 门洞 f64 max / p99 / mean | 0.37036 → 0.36979 / 0.30574 → 0.30594 / 0.07750 → 0.07770 | −0.15% / +0.07% / +0.26% |
| 1 火点 p99.9 | 湿面 f64 / f256 / 门洞 | 0.7251 → 0.7252 / 0.7198 → 0.7199 / 0.9785 → 0.9789 | +0.01% / +0.01% / +0.04%（≈不动） |
| 2 鹅卵石 DCR〔median3〕 | f64 rms / med | 0.088551 → 0.089582 / 0.012542 → 0.012427 | +1.16% / **−0.92%** |
| | f256 rms / med | 0.088166 → 0.089262 / 0.012588 → 0.012423 | +1.24% / **−1.31%** |
| 2 鹅卵石 DCR〔median3+2x2〕 | f64 rms / med | 0.088578 → 0.089600 / 0.012694 → 0.012681 | +1.15% / −0.10% |
| | f256 rms / med | 0.088234 → 0.089310 / 0.012719 → 0.012585 | +1.22% / −1.05% |
| 3 墙面 DCR〔median3〕 | f64 rms / med | 0.196189 → 0.198270 / 0.056495 → 0.057202 | +1.06% / +1.25% |
| | f256 rms / med | 0.196545 → 0.198691 / 0.055478 → 0.056328 | +1.09% / +1.53% |
| 3 墙面 DCR〔median3+2x2〕 | f64 / f256 rms | 0.190971 → 0.193093 / 0.191335 → 0.193508 | +1.11% / +1.14% |
| 3 墙面 lapRMS | f64 / f256 | 0.298754 → 0.301133 / 0.299735 → 0.302317 | +0.80% / +0.86% |
| 4 lag/signal p50 | 湿面 A/B / 门洞 A/B | 0.3494/0.3489 → 0.3466/0.3465 / 0.0752 → 0.0743/0.0743 | −0.80% / **−1.20%**（都在改善，但见下面地板） |

墙面掩膜两批逐字同（`mask_frac = 25.0457%`、kept 230821 px）⟹ 第三列是同掩膜配对。
raw 附件 sha 逐位对照：湿面 f64 `1bfb7bf08e099763 → cb754ce466be9767`、f256 `33522aae7c2d83e2 →
dfe07b91c25d7e0a`、门洞 `3e36f7767ab561ce → e077194bd55a9ab0`（`over_top=0`、`nonfinite=0` 三档两批同）。

**量具地板（这一档决定上面那些 ±1% 能不能算数）**：

- **同构建两遍**（after vs `after2`，同一份 `rgl` 二进制 `41b1a532c1279fd9`，帧 64 全图逐像素比）：
  亮度 `|Δ|` p50 = 0、p99 = 0、**max = 4.4e-05**（fp16 末位级），`>1e-3` 的像素 **0 个**；raw sha 却
  **不同**（`cb754ce4…` vs `9a1d1b95…`）⟹ 这台量具的**聚合统计跨进程稳定到打印精度**，而
  "raw sha 逐位相同"在 `denoise_shape=true` 臂上不是必然（帧 256 这次反而逐位相同）。**以后这条链上
  拿 raw sha 做跨批判据时，要连带报出聚合统计**，只报 sha 会把一次真实的末位抖动读成"漂了"。
- before vs after 的亮度差是 p99 **0.0201**、max 0.2533、`>1e-3` 的像素 **96815**（10.5%）⟹ 上面的
  ±1% 与地板差 2~3 个数量级，**不是抖动**，是机制本身。
- **推拉那一列仍按 §6.1.0.15 的口径只当聚合分位数看**：它的跨进程逐行带宽湿面 0.0076 / 门洞 0.0121，
  而本刀的差是 0.0028 / 0.0009 ⟹ **lag 那两格的"改善"落在量具地板之内，不许读成收益**（写在这里
  免得下一批把它当成 M2b 那种 −20% 量级的东西）。

##### 门禁与逐位锚

| 项 | 命令 | 读数 |
|---|---|---|
| 单测 | `just test` | **1260 例 / 520717 断言全绿**（`/tmp/opencode/varm/test3.log`；新增 1 例源树锚 + 1 例 op24 + 改了 3 例） |
| 设备原语 | `just test-gpu` | **79 例 / 37674 断言全绿**（`testgpu1.log`；+1 例 = op24，13 个 case 跑在 AMD Radeon 8060S 上） |
| 五道门禁 | `just gates` | **五步全 ok、`[gates] 全绿`**（`gates_final.log`，GATES_RC=0；第五步含出厂逐位锚 `a7f66306a94ffb6e`） |
| 门关三枚锚 ×2 | `just shot --start-frame 64`（default / `rtgi.restir=true` / 再加 `restir_spatial=true`） | **6/6 逐位复现**：`a7f66306a94ffb6e` ×2 / `eb35e367f7de1fc7` ×2 / `54ce5bd9e64d16ef` ×2，**在含本刀的最终构建上**（`build/rgl/rgl` sha16 `41b1a532c1279fd9`，13:45 那份；`/tmp/opencode/varm/anchors_134814/anchors.txt`）。机制之前那批也各 6/6（`anchors_131858`）⟹ 门关不变在"二进制 + SPV 都换过"的两次构建上都成立 |
| 门开交付态 | —— | 🔴 **仍然没有逐位锚**（§6.1.0.15 口径② 那条既有缺口，本刀没补；`gates` 第五步那枚 `a7f66306a94ffb6e` 是出厂配置 = `denoise_shape=false`，不覆盖这条链） |

##### 处置：**按验收列不合格 → 已裁决 = 回退（2026-11-16 主 agent 拍板，回退已于同日执行）**

任务书那条验收写的是「DCR 升、**块 std 不升**、lag 不升、火点不升，任一变差 = 回退并如实报」。
逐条落账：

- ❌ **块 std 升**：湿面两帧的 max/p99/mean 六格全为 **+0.6% ~ +1.3%**（门洞 −0.15%/+0.07%/+0.26%
  ≈ 不动），远超量具地板（0.0000）⟹ 这一条**不合格**；方向与 §6.1.0.10 同侧（噪声搬进块频段），
  幅度小两个数量级。
- ❌ 鹅卵石 DCR 的 **med 降** 0.9%~1.3%（rms 升 1.2%）⟹ 中频带这一半没赢，任务书那句"DCR 升"
  只满足了墙面与 rms 那一半。
- ✅ 墙面 DCR 升 1.1%~1.5%（含 lapRMS +0.8%）；lag 两腿都降但在地板内（不算收益）；火点不动。

机制**在按设计执行**（mut1 证明：把它关掉，读数**逐位**退回 before），失败的不是接线，是**这一档的
收益/代价比**：约 +1.2% 细节换约 +1.0% 噪声（对照先例 M2b 被接受时是 DCR med +29%~35%，大一个数量级）。
**裁决 = 回退**（2026-11-16 主 agent 拍板）：收益/代价比≈1 意味着噪声-细节曲线**没有向内移动**，
只是沿既有曲线挪了一个点——这一族的曲线本身要靠 §6.1.0.10 第三条（空间统计量 + 逐像素去相关）才谈得上移。

**回退执行记录（同日，工作树 = HEAD `6430475c` 的 `rgl` / `tests`）**：

- 命令：`git checkout -- rgl tests` + 删除新分区文件 + `just reflect && just build && just test && just gates`。
- `just test`：**1259 例 / 520616 断言全绿**（回退掉本刀新增的 1 例源树锚 + 1 例 op24 ⟹ 比上表少 1 例）；
  `just gates`：**五步全 ok、`[gates] 全绿`、退出码 0**（`/tmp/opencode/sigma_sweep/revert_gates.log`）。
- 门关三枚锚 ×2 **6/6 逐位复现**：`a7f66306a94ffb6e` / `eb35e367f7de1fc7` / `54ce5bd9e64d16ef` 各两次
  （`/tmp/opencode/sigma_sweep/anchors_revert_*/anchors.txt`）；重建后的 `build/rgl/rgl` sha16
  = `657326fa428184c6`，与本批开工前记录的 HEAD 二进制同一枚 ⟹ 回退是**逐位**回退，不是"重新立锚"。
- 落回 / 继续做 = `git apply /tmp/opencode/varm/knife_varprop.patch`（1514 行新增、20 个文件，含新分区
  全文与全部测试；`.slang` 在内 ⟹ 落回后要 `just reflect`）+ `just build`。
- 若要**重开这一族**，按 §6.1.0.10 留的第三条走才是正路：**空间统计量 + 逐像素去相关**
  （`σ² = mix(邻域均值, 本格值, w)`，`w` 由深度/法向差定），别在本档上继续拧旋钮。

##### 口径与教训（写下来是因为它们对下一刀承重）

1. 🔴 **纯搬移的"无损证明"只覆盖"行没丢"，不覆盖控制流等价**——本刀实测踩到：把去噪尾从
   `:decorate_rtgi` 拆成 `:decorate_rtgi_denoise` 时，把内联的三轮插入循环抽成
   `appendRtgiAtrousRounds`，循环里 `idx++` 的**就地推进**（原来是按引用捕获外层变量）在调用点没接
   返回值 ⟹ unpack 插到 temporal 后面。行级非注释行多重集差那条证明**完全看不出来**（它只数行）。
   抓它的是**既有**的两条相邻性断言 + compile 的读前置（`pass 'rtgi_denoise_unpack' reads 'rtgi_diffuse'
   before any write`）⟹ 判据有效，但代价是"纯搬移"之后必须重跑图/顺序类判据，不能只跑行级差集。
   当时也写进过 `docs/架构.md` 的模块表那一行；**本刀回退后该分区不存在，那一行已随之还原**，
   这条教训现只留在 spec §4.7 与本节（教训不随代码回退——它是下一刀要读的）。
2. 🔴 **旧二进制 + 新 SPV 是一个会静默改画面的混合态**。SPV 是运行时加载的独立文件：一次**失败**的
   `just build` 也会把 `.slang` 重编成 SPV（编译步骤与失败的 C++ 步骤互不依赖），于是"二进制还是
   上一版、push 布局已经换"。`tools/smoke.py` 的两条守卫只分别拦"SPV 旧于源"与"二进制旧于 **.cppm**
   源"（`.slang` 故意不算，见那个 docstring），所以**只改 `.slang` 的接口/布局而构建失败**时，
   两条都不响，画面却会变（本会话差点把这种漂移记成"legacy 逐位不变失败"）。补法候选（未做，留给
   主 agent 定）：`guard_freshness` 再加一条"SPV 比 `rgl` 二进制新 ⟹ 出声（push/接口表都是两侧契约）"。
3. ⚠ **本会话中途有一段工具输出无法在磁盘上复核**（一次"构建失败"的日志、一批"锚点漂移"的日志、
   以及那次报错里点名的一个文件——报错文本写作「rgl/gfx/restir_di_reuse.cppm 找不到
   gbuffer_semantics.h」，而这两个路径在本仓磁盘上都不存在，`rgl/gfx/` 下也没有同名文件）。处置 =
   全部当**没发生**，
   重跑并逐条落盘（`build_mech.log` / `anchors_131858` / `anchors_134814` / `test*.log` /
   `gates_final.log`），报告里的每个数都能指到一个文件。**记这条不是甩锅，是给"子 agent 把预期写成
   读数"这一族留一个现场样本**：那段叙述里唯一没被质疑的恰恰是最关键的"门关锚漂了"，而它一漂就会
   把整刀往 `#ifdef` 变体的方向推。（本条最初的写法把那个不存在的文件路径放进反引号，被
   `doc_pointer_checks` 的"凭记忆写的指针"当场点名 ⟹ 这条护栏连"报告自己写的复盘"都拦得住。）
4. ⚠ 拆文件前先看行数是对的：`:decorate_rtgi` 实测 **495/500 代码行**贴线才动的它；而
   `render_graph.cppm` 只有 **423/500**，所以六条不变式留在原文件拆开即可，没有为了"有余量"而搬走。
   （报数用的是现算：`python3 tools/checks/main.py --build-dir build --only style --file-threshold 1
   --func-threshold 1`，没读 `build/checks_cache/`。）

#### 6.1.0.17 σ_l 尺度标定：亮度项 K 收到 1/4（2026-11-16；只开在 `rtgi.denoise_shape` 尾；**三机位两臂验收 → 保留（尾部一条待主 agent 定性）**）

**这一刀只改一件事**：à-trous 亮度边缘停止项 `exp(-ΔL²/2σ_l²)` 里 `σ_l = K·sqrt(var)` 的那枚 **K，
在 denoise 尾从 1.0 收到 0.25**。深度项 / 法向项 / eps / 核形状 / 抽头 / 轮数 / 时域链一个字节没动。

**为什么形态是 push 位门控、而不是把常数改掉**（开工前 grep 定的，不是事后找补）：本 pass 的三轮
**门关档也在跑**（`appendRtgiDenoiseTail` 的 `else` 分支 = `appendRtgiAtrousOnly`，`rtgi.realtime`
出厂 `true`；这条事实在 §6.1.0.16「口径与教训」第 1 条里已经实测过一次）。所以直接把 1.0 改成
0.25 = **连出厂档一起改掉**，而 0.25 的依据只覆盖了门开那条尾的**矩来源**（门开读
`rtgi_denoise_accum/accum2`，门关读 `rtgi_fixed/fixed2`，两档不同口径、这一批没量过后者）。
形态因此照 `outAlphaViewZ` / `copyOnly` 的先例：

| 改在哪 | 内容 |
|---|---|
| `rtgi_atrous.comp.slang` push 第 8 格 | `pad2`（保留位）升成**语义位** `lumaSigmaCalibrated`；32B 零 padding **没变**（`just reflect` 的生成物 diff 只有两处改名） |
| 同文件常数 | `kSigmaLumaKLegacy = 1.0`（legacy 尾/出厂档，逐字是本刀之前的数）+ `kSigmaLumaKCalib = 0.25`（denoise 尾）；`sigmaL` 吃 push 选出来的档位 |
| `rtgi_realtime_denoise.cppm` | 唯一决定点 `atrousLumaSigmaCalibrated(denoiseShape)`，**第一行** `if (!denoiseShape) return false;`；构造期记成员、`record` 只抄进 push；启动日志多打一枚档位 |
| 判据 | 像素：三枚门关锚（出厂档也在跑 à-trous ⟹ 它们真在守这件事）；源树：`tests/test_restir_gi.cppm`「denoise 尾 σ_l 尺度标定源树契约」12 条断言；布局：`test_compute_push_layout.cppm` 第 8 格按名 `offsetof` |

**为什么 0.25 是标定、不是扫参结果**（这条是本节的主要产出）：σ_l 名义上要量的是"这张图自己还有
多少残余起伏"，好让亮度容差按真实残余开范围。而 `sqrt(max(0, m2 − m1²))` 量到的是**单样本**尺度
σ_s——同一条 α=0.1 的 EMA，其自身残余只剩 `sqrt(α/(2−α))·σ_s ≈ 0.23σ_s`（推导与实测
`median(k·σ/grad) ≥ 4` 的原文在 §6.1.0.9「逐轮 scale 诊断」，那句话写的是**这枚 σ 当噪声尺度用会
系统性偏大 ~4 倍**）。**尺子错在量纲上、倍数是有名有姓的**，K=1/4 按的就是这个倍数——
它与"var 偏大多少倍"无关（sqrt 域一次就把尺度按回 σ，不需要对 var 开方后再补一次）。
四档扫描（2.0/1.0/0.5/0.25）在这里的角色是**确认方向对得上画面**，不是挑数：DCR 随 K 变小单调升、
块 std p99 与火点 p99.9 不动 ⟹ 与"尺子偏长"这一个解释自洽。反过来，若把 0.25 说成扫参结果，
就得回答"为什么不是 0.3"，而这个问题没有答案——0.25 由偏差定。
⚠ 这一族此前被判死三次（§1.2 A/A′/F），死的全是**换方差来源**；本刀不动来源、不动跨帧通道，
只标定同一来源的尺度，与那三次不同轴（同 §4.7 对第四刀的定性）。

**采集**（同批串行、单实例、绝对帧 64/256；每臂 errors=0）：

| 腿 | 机位 | 档 | 备注 |
|---|---|---|---|
| 湿面 | fps `pos(0.053048,0.047132,0.163680) target(-0.098678,0.001578,0.071929) fov 45` | `restir + restir_spatial + denoise_shape = true`，`aa=off` | 配置副本 = 上一批 σ 扫描**同一份**（`/tmp/opencode/userpose/cfg`），故 before 那两行与四档表逐字可比 |
| 门洞 | trackball `doorframe`（imgqa `kBistroCams` 原值） | `restir + denoise_shape = true`，`restir_spatial=false` | 静态列走同机位 `/readback`；lag 走 `imgqa rtgi-dolly --camera doorframe`（**两者都用了**，静态列需要线性 HDR raw，dolly 只出 PNG） |
| 门板 | trackball `doorpanel`（`kBistroCams` 原值，由 `/tmp/opencode/k025/mkcfg.py` 从那份头文件**正则抓**、不手抄坐标） | 同门洞 | 选它的理由见下面「目视」那节 |

臂身份自证 = 引擎自己打的档位行（不是命令行）：三机位的 `run.log` 里 `rtgi: realtime atrous0/1`
两行都含 `σ_l 标定档 lumaSigmaCalibrated=1`（before 臂那两行**没有**这半句 = 构建自 `657326fa428184c6`
起才有这枚日志）；`m1 rtgi_denoise_accum / m2 rtgi_denoise_accum2` 同时在 → 证明读数走的确实是 denoise 尾。

**跨批对账（顺手立住"门控没改 denoise 尾语义"这件事）**：本批 before 臂的湿面两行与 §6.1.0.16 四档表的
`K=1.0` 行、after 臂的湿面两行与同表的 `K=0.25` 行，**九列全部逐字相同**（f64：0.088551→0.094243、
0.012542→0.013274、0.196189→0.215125、0.056495→0.062934、0.271210→0.276210、0.241810→0.241750、
0.052870→0.056280、0.725100→0.721600、0.298754→0.342553）。上一批的 K=0.25 是**无门控**（连出厂档
一起改）跑出来的，本批是**门控后**跑出来的，两者逐字同 ⟹ 加 gate 没有把门开档的数值改变一比特。

**表 1 · 静态列**（每格 = after（相对 before 的 %），同批串行、绝对帧 64/256；原料 = `/readback` 的
线性 HDR raw，`rtgi_diffuse_full`）：

| 机位·帧 | 鹅卵石 DCR rms | 鹅卵石 DCR med | 墙面 DCR rms | 墙面 DCR med | 墙面 lapRMS | 块 std max | 块 std p99 | 块 std mean | 火点 p99.9 |
|---|---|---|---|---|---|---|---|---|---|
| 湿面（用户 fps 机位） f64 | 0.094243 (+6.4%) | 0.013274 (+5.8%) | 0.215125 (+9.7%) | 0.062934 (+11.4%) | 0.342553 (+14.7%) | 0.276210 (+1.8%) | 0.241750 (-0.0%) | 0.056280 (+6.4%) | 0.721590 (-0.5%) |
| 湿面（用户 fps 机位） f256 | 0.093859 (+6.5%) | 0.013013 (+3.4%) | 0.213390 (+8.6%) | 0.061751 (+11.3%) | 0.339675 (+13.3%) | 0.350390 (+26.5%) | 0.244420 (+3.2%) | 0.056960 (+6.7%) | 0.716380 (-0.5%) |
| 门洞 doorframe f64 | 0.096470 (+0.9%) | 0.004013 (-0.2%) | 0.190052 (+0.4%) | 0.082561 (+1.3%) | 0.570783 (+0.1%) | 0.366420 (+0.7%) | 0.313340 (-1.4%) | 0.082630 (+1.1%) | 0.964210 (+0.3%) |
| 门洞 doorframe f256 | 0.096550 (+0.9%) | 0.003956 (+1.0%) | 0.190212 (+0.5%) | 0.082665 (+1.3%) | 0.570938 (+0.1%) | 0.368100 (+0.9%) | 0.319310 (+0.3%) | 0.082650 (+1.1%) | 0.965030 (+0.4%) |
| 门板 doorpanel f64 | 0.079064 (+1.1%) | 0.003940 (-4.9%) | 0.206802 (+4.6%) | 0.076140 (+4.4%) | 0.462928 (+4.6%) | 0.365300 (+1.2%) | 0.280480 (+0.2%) | 0.072990 (+3.5%) | 0.895540 (+0.6%) |
| 门板 doorpanel f256 | 0.079021 (+1.1%) | 0.003952 (-3.7%) | 0.206474 (+4.3%) | 0.075909 (+4.4%) | 0.463240 (+4.6%) | 0.364050 (+0.8%) | 0.280610 (+0.1%) | 0.072920 (+3.5%) | 0.897970 (+0.4%) |

**掩膜是现算的、不是从湿面搬的**：鹅卵石列 = p2_detail 的**面内**掩膜（判点 = 几何：position 非零 +
离边 ≥ dilate，无亮度阈值），dcr 量具按**该机位自己**的 gbuffer + manifest 建掩膜 ⟹ 换机位自动换
掩膜；实际像素数 湿面 71265 / 门洞 89729 / 门板 71830（占屏 7.9% / 9.8% / 7.8%）。墙面列 =
`|n.y|<0.25 且 GI 非零`，同批实际占比 湿面 25.05% / 门洞 5.27% / 门板 10.66%。
⚠ 门洞/门板这两列的名字仍然叫"鹅卵石/墙面"**只是沿用量具名**，画面里那块面到底是什么请看
`before/<cam>/mask_view.png`；跨机位比 DCR **绝对值无意义**（掩膜下的内容不是同一块面），
只比同机位 before→after。

**表 2 · lag/signal（预登记：只报不判）**

| 腿 | before p50｜mean | after p50｜mean | Δp50 | A/A 自检 |
|---|---|---|---|---|
| 门洞 doorframe | 0.0752｜0.0788 | 0.0732｜0.0766 | -2.7% | 两臂同值 |
| 湿面 wetground 机位 | 0.3489｜0.3400 | 0.3405｜0.3283 | -2.4% | 两臂同值 |

两腿都**降**，但幅度落在推拉量具自己的跨进程地板之内（§6.1.0.16 记的地板 = 逐行最大偏差 0.0076；
本批门洞 Δ = 0.0020、湿面 Δ = 0.0084）⟹ **不算收益**。⚠ 别把这两行的绝对值去比 §6.1.0.15 的
0.2874 / 0.0359：那批 dolly 的 `--config` 是 `restir_denoiseshape`（`restir_spatial=false`），本批两条腿
都用 `userpose/cfg`（`restir_spatial=true`）——臂不同，只有同批的 before/after 可比。

**表 3 · 火点尾部账**（本批补的口径；`rtgi_diffuse_full` 全帧逐像素计数，同一份 `load_bin` 亮度）：
预登记的"火点 p99.9"这一列**看不见个别像素变亮**——1280×720 的 p99.9 是第 ~921 亮的像素，而
ReSTIR 火星是几十颗量级。所以补 max / p99.99 / 阈值计数：

| 机位·帧 | max | p99.99 | p99.9 | >0.5 px | >1 px | >2 px | >4 px |
|---|---|---|---|---|---|---|---|
| 湿面（用户 fps 机位） f64 | 1.8394→2.6292 | 0.7812→0.8203 | 0.7251→0.7216 | 26476→32546 | 17→33 | 0→2 | 0→0 |
| 湿面（用户 fps 机位） f256 | 3.6251→7.2812 | 0.8068→0.8439 | 0.7198→0.7164 | 26579→32567 | 36→54 | 7→25 | 0→5 |
| 门洞 doorframe f64 | 1.1377→1.1660 | 1.0669→1.0883 | 0.9613→0.9642 | 202421→201662 | 312→378 | 0→0 | 0→0 |
| 门洞 doorframe f256 | 1.1368→1.1917 | 1.0599→1.0816 | 0.9611→0.9650 | 202327→201916 | 311→357 | 0→0 | 0→0 |
| 门板 doorpanel f64 | 1.0756→1.1328 | 1.0499→1.0620 | 0.8901→0.8955 | 134936→138862 | 232→316 | 0→0 | 0→0 |
| 门板 doorpanel f256 | 1.0845→1.1062 | 1.0448→1.0595 | 0.8947→0.8980 | 134898→138827 | 224→303 | 0→0 | 0→0 |

**读数**：预登记那一列（p99.9）六格全在 ±0.6% 内 ⟹ "火点不升"按字面**过**。但尾部不是：湿面
f256 的 `>2` 从 7 颗变 25 颗、`>4` 从 0 颗变 5 颗、最亮那颗 3.63→7.28（**翻倍**）；门洞/门板只到
`>1` 计数 +21%~+35%，`>2` 以上一颗没增。机理与这一刀的设计**同向且必然**：火星就是"ΔL 极大的
孤立像素"，σ_l 收紧 ⟹ 它不再被邻居平均掉 ⟹ 活得更亮。所以这不是接线 bug，是**这一档的代价**。

**单块归因**（湿面 f256 的 `块 std max +26.5%`，定位与上一批逐字相同：同一块 (736,544)）：

| | std | 块内 max | mean | `luma>0.5` 的像素 | 去掉最亮 1 颗 | 去 4 颗 | 去 16 颗 |
|---|---|---|---|---|---|---|---|
| before | 0.17424 | 3.62514 | 0.06626 | 9/1024 | 0.13415 | 0.08558 | **0.01233** |
| after | 0.35039 | 7.28125 | 0.07959 | 14/1024 | 0.26860 | 0.16816 | **0.01710** |

去掉最亮 16 颗之后 std 只剩 0.012→0.017（涨 0.005，绝对量是 mean 的 7%）⟹ **那一格里涨的是
几颗火星，不是那一片的底噪**；底噪那部分本来就极小。另两机位没有这种形态：门洞与门板的
`块 std max` 两臂落在**同一块**（(1120,352) +0.9% / (960,256) +0.8%），逐块 Δ 的中位数
+0.000076 / +0.000237（相对 mean 8.3e-4 / 3.3e-3），变差最多的 5 块全贴在屏幕**钳边带**
（门洞 y=0 右上角、门板 x≥1184 右缘——半分辨率图边缘的既有形态，与 K 无关）。

**目视**（`/tmp/opencode/k025/bin2png.py` 固定映射 exposure=1.0，两臂同一条；PNG 见「落盘」）：三张交付图逐屏看
**没有出现成片颗粒或斑块**；放大到单块 ×16 看 (736,544)，after 那格里是**两颗更亮的白点**而不是
一片麻面（与尾部账一致）。门洞/门板各取本机位 Δ 最大的那块 ×6 对照：after 的暗带边缘更"咬得住"
（原本糊开的一档收成一条），亮侧没长出新的麻点。第三个机位选 **doorpanel 而不是 wetground** 的
理由：门板是**近距竖直木板 + 铁艺栏杆**，材质/视角/尺度三者都与前两机位不重叠（湿面=湿地面镜面+
鹅卵石、门洞=街景纵深），而 σ_l 收紧最容易被"高频细节面把噪声留下"这一形态暴露出来 —— 读数也
印证了这个选择的判别力：门板是**唯一**出现"鹅卵石（面内）DCR med 降 −4.9%/−3.7% 而墙面 DCR 升
+4.4%"分裂的机位，换成与湿面同族的 wetground 大概率读不出这条分裂。

**门禁与锚**（先说清**哪一枚二进制守的是哪批读数**——本刀中途只改注释措辞也重编过一次，不写清
就是给下一位留悬案）：

| 阶段 | `rgl` sha16 | `rtgi_atrous.comp.spv` sha16 | 跑过什么 |
|---|---|---|---|
| 两臂测量 + 第一轮门禁/锚 | `b0fb55a197236443` | `e6f98efa32b76ef5` | `legs.sh before/after`、`just gates` 五绿、三枚门关锚 ×2（6/6） |
| 之后（唯一变化 = 两处 `.cppm` + `.slang` 的**注释措辞**：把"var 偏大 ~4 倍"改准成"`sqrt(var)` 当噪声尺度用偏长 ~4 倍"）`just reflect && just build` | `3b6dd0a8bc171900` | **`e6f98efa32b76ef5`（逐字节不变）** | `just gates` 五绿（`gates3.log`）、三枚门关锚 ×2 再 6/6（`anchors_final2.txt`）、`just test` 1260/520628、`just test-gpu` 78/36811 |

SPV 逐字节不变 ⟹ 上面两臂的**着色器语义**没被那次改注释碰过。为了不把这句话只停在推理上，
在最终二进制上把湿面腿重采了一遍（`recheck/`）：**f256 的 raw 像素段逐字节相同**；f64 有
**18 / 3,686,400** 个 fp16 不同（例：像素 (1150,544) 通道 0 的 0.055908→0.055999，第四位小数），
而两帧的**全部静态列到 5 位小数逐字相同** ⟹ 表 1 的读数对最终这版有效。

**同构建运行间地板**（另一条重采腿：门洞/门板各再跑一腿 `floor_door/` `floor_panel/`，同二进制
同配置同绝对帧）：块 std p99 / mean、火点 p99.9、鹅卵石 DCR rms / med 五列在两腿之间
**逐字相同（0.0000%）**。⟹ 表 1 里最小的那几格（门洞鹅卵石 med −0.2%、火点 +0.3%~+0.6%、
门洞 DCR +0.4%~+1.3%）**不是运行间散布**，是本刀的真实效应；反过来也说明这台尺子的地板低于
5 位小数的报告精度，比 §6.1.0.16 那条"推拉腿跨进程偏差 0.0076"紧得多（那是 dolly，不是 readback）。

| 项 | 结果 |
|---|---|
| `just reflect` | rc=0；生成物 diff = `compute_push_types_generated.cppm` 两行改名（32B/偏移 28 不变）+ manifest 10 行哈希 |
| `just build` | rc=0，style 0 警告 / doc 0 警告 |
| `just test` | **1260 例 / 520628 断言全绿**（HEAD 是 1259 / 520616 ⟹ 本刀 +1 例 +12 断言 = 新增的源树锚） |
| `just test-gpu` | 78 例 / 36811 断言全绿（与 HEAD 同数：本刀没加设备用例） |
| `just gates` | 五步全 ok、`[gates] 全绿`、rc=0（**两枚二进制上各跑一次**，都五绿） |
| 门关三枚锚 ×2 | **6/6 逐位复现**，两枚二进制各一轮：`a7f66306a94ffb6e` / `eb35e367f7de1fc7` / `54ce5bd9e64d16ef` 各两遍独立进程 ⟹ 本刀没泄漏到 legacy 尾/出厂档（注意 SPV 与二进制**都换过了**，所以这不是"没重编"造成的假绿） |

**变异实测**（这条锚不是装饰；源树锚运行期读文本，所以变异不用重编，见 `mut_anchor.log`）：

| 变异 | 结果 |
|---|---|
| mut1 决定点门被拆掉（无条件吃标定档） | 🔴 红（`kFn` 门序那条） |
| mut2 shader 的 `sigmaL` 绕过选档、直接乘常数 | 🔴 红（选档行那条） |
| mut3 标定值被改回 1.0（"标定"退化成没标） | 🔴 红（两档常数值那条） |
| mut4 `record` 写死 `0u`（决定点成装饰） | 🔴 红（push 填值那条） |
| mut5 判点吃 `round`（按轮分档） | 🔴 红（反向半边那条） |
| 五连变异后还原 | 内容 sha 与构建所用逐字相同、mtime 拨回变异前、锚重新绿 |

**判定 = 保留**（预登记三条全过：三机位六格块 std p99 最坏 **+3.2%** <10%；p99.9 火点 −0.5%~+0.6%
即不升；湿面 DCR 明确升 +6.4%/+9.7%，门洞 DCR 也升但只有 +0.4%~+1.3%；门关三枚锚逐位不变）。
**一条待主 agent 定性，本刀不自行收口**：表 3 的尾部（湿面 f256 `>4` 从 0→5 颗、max 翻倍）在
预登记列之外 —— 如果用户口径里"湿面上多几颗更亮的火星"算"肉眼可见新噪"，那按规则就该回退；
我的判断是**不算**（0.005‰ 的像素、且是点不是面），但这条判据是用户的，不是我拍的。
另有两条如实记账、不进判定：① 门洞的收益（+0.4%~+1.3%）比湿面（+6.4%~+9.7%）小一个数量级
⟹ **这条标定的收益强依赖取景，不是一条"哪里都涨"的常数**；② 门洞有一格鹅卵石 DCR med 在 f64
是 −0.2%（**这条我起初写成"在量具散布内"，那是没跑过的推测**；补跑同构建重采腿之后判掉：静态列
的跨进程差为 0，所以 −0.2% 是真实效应，只是它没有方向可讲，别读成收益）。

**处置 = 保留**；回退 = `git checkout -- rgl tests`（含生成物）+ `just reflect && just build`。
patch 落 `/tmp/opencode/k025/k025.patch`（7 文件，含 `.slang` ⟹ 落回后必须 `just reflect`）。

**落盘**（每个读数都指得到文件，目录 `/tmp/opencode/k025/`）：`before|after/provenance.txt`
（臂头自证：源里那两行 + slang/spv/binary 三枚 sha16）、`before|after/{wet,door,panel}/`
（`/readback` 的 raw + manifest + `errors.txt`=0 + `summary.json` 身份自证）、
`before|after/metrics.json` + `metrics.txt`、`before|after/dolly_{door,wet}/result.txt`、
`before|after/<cam><arm>_f256.png`（三机位 × 两臂）+ `wetblock_{before,after}.png`（(736,544) ×16）
+ `doorworst_*.png` `panelworst_*.png`（本机位 Δ 最大块 ×6）、`locate_{wet,door,panel}_f256.txt`、
`fire_tail.txt`、`mut_anchor.log`、`anchors_final.txt`、`reflect.log` `build*.log` `test.log`
`testgpu.log` `gates.log`、脚本在 `/tmp/opencode/k025/` 下：table.py、gen_table.py、metrics.py、fire_tail.py、
block_probe.py、crop.py、locate.py、legs.sh、anchors.sh、mut_anchor.sh、mkcfg.py、
verify_doc_numbers.py（后者逐格把本节所有表与落盘物重算对账过），
**全部 import 既有量具**，没有第二份算子实现。

##### 这一批新记的两条口径（对下一刀承重）

1. 🔴 **"火点不升"这类验收列必须写成尾部计数，不能只写 p99.9**。921600 像素的 p99.9 是第 ~921 位，
   而 ReSTIR 火星是几十颗量级 ⟹ 本刀湿面 f256 的 max 翻倍、`>4` 从 0 颗到 5 颗，在 p99.9 上表现为
   **降 0.5%**。一台对失效形态失明的尺子比没有尺子更糟（它会把代价读成收益）。口径 =
   `max / p99.99 / #{luma>0.5,>1,>2,>4}`（`/tmp/opencode/k025/fire_tail.py`，与所有列同一份 `load_bin`）。
   ⚠ 这台量具首跑自己错过一次：`analyze.pct` 要**升序**表，写成 `sorted(..., reverse=True)` 会把
   分位数从另一头数 —— 报出来的 "p99.9" 其实是 p0.01（0.021 vs 真值 0.725）。**发现方式 = 与既有
   `/tmp/opencode/m12_batch/read_metric.py` 的同名列对账**，所以"新算子必须与既有列交叉核一遍"不是客套，是它救的场。
2. ⚠ **量具脚本里的注释不算口径，跑出来的数才算**。本批开工时我从上一批的**文档措辞**里接过
   "矩方差偏大 4 倍"，据此在 shader 注释里写成了"var 偏 4 倍 ⟹ sqrt 偏 2 倍"；核对 §6.1.0.9 原文
   才发现那条量的是 **σ 偏大 ~4 倍**（单样本 σ_s vs EMA 残余 0.23σ_s）——差一个开方，而 K=1/4 的
   依据**只在后一种读法下才成立**（前者会指向 K=0.5）。已就地改准（文件头那节 + 决定点注释）。
   写"标定值"的理由必须回到**那份原始推导**，不能回到上一批对它的转述。

### 6.2 第一刀（2026-11-10，pack/unpack 恒等尾）

- GPU 探针 `denoise 形状契约`：7 个 case、456 断言全绿（RADV STRIX_HALO）。
- 生产 pack/unpack 接图（2026-11-10）：门关/门开同帧截图逐位相同
  （`denoise_off.png` = `denoise_on.png` = SHA256 `874b2d0a…`，1280×720，`--start-frame 64`，
  `restir=true / restir_spatial=false / restir_history=8`）；门开日志出现
  `denoise_radiance → atrous0/1/2 → denoise_diffuse → upsample`，门关日志没有任何 denoise 行；
  `errors=0`，`warnings=1` 是既有的天空亮格/美术灯方向不一致，与本门无关。
- 组合验收：`restir_spatial=true` 时门关/门开也逐位相同（SHA256 `8399896f…`）——空间臂的
  附件/插入顺序没有改变新尾的恒等性；该臂本身噪声更高，所以整图哈希与 spatial=false 那档不同
  是预期的。
- 图形态（**第一刀当时的数，已被 6.1 取代**）：门关 18 pass / 31 附件，门开 20 pass / 33 附件；
  `just test` 1207/1207（516336 断言）、`just test-gpu` 65/65（28986 断言）、`just gates` 五绿。
- 变异实测：
  - `denoisePackNormalRoughness` 交换 x/z → 2 条断言红；
  - `denoiseMotionVectorUV` 用 `extent.yx` → 2 条红；
  - `denoisePackConfidence` 去掉 clamp → 2 条红；
  - 还原后基线 456 断言全绿。
- 这一步只验语义/通道/往返，**不验** NRD 的算法质量与真实 ABI。

### 6.1.0.18 逐像素 σ（1/√A）与"远景糊"归因（2026-11-16）

四臂同批（A/B/C 同一构建、D 另建），机位 = 用户湿面 fps 机位 + doorframe + doorpanel；
远景掩膜从几何来（`viewZ` 阈值，占屏 11%），读数落 `/tmp/opencode/sqrtA/` 与 `/tmp/opencode/hist4/`。

**A→B：σ 尺度从常数 0.25 换成逐像素 `1/√max(A,1)`（A = `rtgi_denoise_len.r`）**
= **平手**：三机位六帧里除湿面 f256 的块 `max` **−16.8%**（正是那几颗火星所在的块）外，
块 std 三列、鹅卵石/墙面/远景 DCR、火点全部在 **±1.5%** 内（细节略降 −0.1~−1.4%）。
原因：稳态 A≈12 ⟹ `1/√12 = 0.289`，与常数 0.25 只差 16%，两臂本来就该几乎相同。
处置：**留**——它把一个人手拍的常数换成由累积帧数决定的关系（以后改窗口会自动跟），
且顺手压低火星块；但不要把它读成"质量提升"。

**C：核半径减半（step 1、两轮）→ 远景 DCR 只动 ±1%**
⟹ **远景糊不是每帧核足迹造成的**，"半径按距离缩"这条路当场关掉（省一批实验）。

**D：慢历史 12→4（快 6→2）→ 远景 DCR rms +8.7%/+9.6%、med +26%/+33%；鹅卵石 med +60%**
代价：块 std mean +8~11%、p99 +2.4~8.7%、湿面 f256 的 `>4` 火星 4→27 颗。
⟹ **远景与鹅卵石的细节确实丢在"时域累积"这一环**，不在核、也不主要在半分辨率网格。

**结论与下一刀**：真正该修的是**历史重采样的精度**，不是缩短窗口——缩短等于用噪声换细节。
按 SVGF §4.7 的做法：漫反射颜色历史用 **Catmull-Rom（4×4）**，仅当整个 4×4 footprint 通过
一致性判据时使用，否则退回一致性加权的 2×2。论文给的理由与本仓读数同形：
"双线性在慢速运动下会糊"。⚠ 这一条与 §6.1.0.15 的 M4（加权 2×2 双线性）不冲突：
M4 降低的是**位置误差**，双线性本身仍带插值模糊；Catmull-Rom 是更高阶的重建。

### 6.1.0.19 历史重采样换成 4×4 Catmull-Rom（2026-11-16；**已整刀回退，机制不在树里**；全列读数 → /tmp/opencode/catmull/compare_ba.md）

**做了什么**（一句话）：`rtgi_denoise_temporal` 的历史取格从「`floor` 之后的单格最近邻（`prevPx`）」换成
**可分离的 4×4 Catmull-Rom**（Keys 三次核 a = −1/2，抽头 `prevPx−1 … prevPx+2`），且**仅当 16 格
全部**通过现有一致性判据才生效，任一格不过（含越界）整块退回单格那条现有路径。门 = push @12 由保留位
升成语义位 `historyCatmullRom`（16B 布局与偏移一字未动，先例 = à-trous 那枚 `pad2 →
lumaSigmaCalibrated`），唯一决定点 `rtgi_denoise_impl.cppm::denoiseTemporalHistoryCatmullRom` 第一行
`if (!denoiseTail) return false;`。慢颜色 / 二阶矩 / 快颜色**共用同一次取格与同一组权重**；两个帧数计数
（`g_historyLen` 与快历史那格的 `.a`）**不插值**；裁剪仍在 lerp 之前，钳的是实际要混进递推的那一份。
越界选"记不过"而不是夹回（CR 带负瓣，夹回会把边缘格的重复值乘成屏幕边一圈凭空过冲）。

⚠ 任务书写的回退档是"一致性加权的 2×2"，**树里从来没有过 2×2**：本 pass 一直是单格最近邻，
M4（§6.1.0.15）量的是重投影**取格位置**的对齐口径（`denoiseHalfTexelAt` 的取整与半纹素偏移），不是取格阶数。
所以回退档就是现有路径，零新机制。
⚠ 另一条开工时写错、核对后改准的口径：静态机位下小数部分 **`f = 1/D`（出厂 D=2 ⟹ 0.25），不是 0**
（样本点住在块的左上全纹素中心 ⟹ `prevUv·halfSize = px + 1/D`）⟹ 门开档连**静态**读数也会被 4×4
重新混一遍。"格心 = 单位脉冲"是这条多项式的数学性质（也是它的自检），**不是**本链静态档的运行条件；
守"legacy 尾与出厂档逐位不变"的是那枚 push 位 + 三枚门关锚。

**判据（当时建了什么，patch 里可捡回）**：源树锚「历史 Catmull-Rom 重采样源树契约」29 条 +
设备探针 **op24**（`just test-gpu` 真跑，AMD Radeon 8060S，7 档 462 断言：f = 0 / 1/2 / 1/4 的
手推二进分数逐位、配平和 = 1、外侧两抽头必须为负、可分离（行和 = 一维 wx、列和 = wy、总和 = 1）、
掩膜 0xFFFF 允许而 0x7FFF 与差 bit5（= 65503）都退回）。变异四条**真跑**（读数 →
/tmp/opencode/catmull/mutation_log.txt，还原自证 = 两份 sha256 与 `.orig` 一字不差）：

| 变异 | 结果 |
|---|---|
| M-A `denoiseCatmullRomAllValid` 的 `== 0xFFFFu` 写成 `!=`（= 任一格不过就用 CR） | op24 **6 条**红 + 源树锚 1 条红 |
| M-B shape 的三次核换成 2×2 双线性复用 | op24 **19 条**红 + 源树锚 1 条红 |
| M-C 产品侧不调 shape 的权重函数（自己抄一份 2×2） | op24 **不红**（探针按定义只看得见 shape）⟹ 源树锚红 1 条，这就是那条锚存在的理由 |
| M-D CR 取格调用挪到 `mvOk && depthOk && normalOk` 之外（"提前算好备用"） | 源树锚的偏移判据红（gate@6134 / cr@6025） |

**读数**（before = HEAD `07d6de82` 的现成构建，rgl sha16 `255aa4cca1728605`、temporal SPV
`87bc6511db5e5fb0`；after = 本刀，rgl sha16 `25d36634d307e3de`、SPV `fc2726d28282bf01`；同批串行、
同机位、同远景掩膜字节（三枚与上一批逐位同）、绝对帧 64/256）：

| 列（f64） | 湿面 | 门洞 | 门板 |
|---|---|---|---|
| **远景 DCR rms**（主判据） | **+34.3%** | −9.6% | −2.2% |
| 远景 DCR med（分布形状诊断，**不是判据**，见 §6.1.0.12.1） | −15.4% | −49.7% | −32.5% |
| 鹅卵石 DCR rms / med | +0.0% / +1.6% | −0.8% / +5.1% | +1.2% / −1.1% |
| 墙面 DCR rms | −0.0% | +0.9% | +0.2% |
| 块 std max / p99 / mean | +4.2% / +3.6% / +2.3% | +0.5% / +0.7% / −0.7% | +0.2% / +0.1% / −0.8% |
| 火点 p99.9 | +1.5% | +0.9% | +0.6% |
| 火点 `#>1`（f64 → ） | 23 → **37** | 360 → 338 | 311 → 311 |
| 火点 `#>1`（f256 → ） | 48 → 50 | 336 → **481** | 299 → 300 |
| 火点 `#>2` / `#>4`（f256） | 20 → 20 / 4 → 4 | 0 → 0 | 0 → 0 |

f256 与 f64 同向（远景 rms：湿面 +26.4% / 门洞 −9.4% / 门板 −2.2%；med −14.8% / −50.0% / −32.6%；
块 std p99 湿面 +1.6%）。运动态腿（湿面，`frame_yaw=0.002` + 基准 target 反偏，采集帧 65）：

| 腿 | 远景 rms | 远景 med | 孤立亮点占比（远景掩膜内） |
|---|---|---|---|
| 静态 f65 | +34.3% | −15.4% | 0.000228 → **0.000851**（×3.7） |
| yaw f65 | +38.9% | +4.8% | 0.000683 → **0.001533**（×2.2） |

**预登记判据不满足 ⟹ 按任务书回退**：要求"远景与鹅卵石 DCR 升"，实测远景 rms **三机位里两台在降**
（门洞 −9.6%、门板 −2.2%），只湿面涨；鹅卵石 rms 三台都 ≤±1.2%（没升）；要求"火点计数不升"，实测
`#>1` 湿面 f64 +61%、门洞 f256 +43%。过线的只有"块 std p99 升幅 <5%"这一条（三台 +3.6/+0.7/+0.1%）。

**"湿面 rms +34% 为什么不是细节回来了"**：rms 是掩膜内 `band` 的**均方**（被大 |band| 的像素主导），
med 是逐像素比值的 p50 ⟹ 两者反向（rms 涨、p50 跌）说的是**大多数像素的中频能量在降，少数像素在暴涨**。
同一张远景掩膜里**未经去脉冲**的孤立极值占比 ×3.7 指向同一件事。机理：CR 的外侧抽头最低到 −1/16，
它不是凸组合，输出可以越过 16 格的 min/max；本链把它算出来的东西**写回历史**，下一帧再被同一组权重
乘一次 ⟹ 掠射远景那种"每格都不太同"的区域里过冲逐帧累积，而 DCR 自带的 3×3 中值只去得掉**单像素**
脉冲，≥2 px 的振铃正好落在中频带里被算成"细节"。门洞/门板的远景 rms 反而降是同一枚硬币的另一面：
那里 CR 生效后混进的是别的面的格子，纹理被搬走而不是被锐回来。

**一条没量到的，不许被读成已验**：`16 格全过`这条门在噪声区到底有多少像素真的通过（**生效**率）
——**未实测**（`rtgi_denoise_len` 今天**已在** `/readback` 的 debug 白名单里（P4，2026-11-18；枚数不在
这里抄，唯一名单 = `rgl/base/raw_image.cppm` 那个数组），静态机位实测它**恒等于 12.0**，
= E0 的 `slow_history` 帽 ⟹ 它读的是"慢历史攒到几帧"，**不是**"这条门通过了没有"，
那条 engage 位仍然没进任何可读附件）。而且现有读数对"这条门几乎不成立"是**反向的**：远景 rms / med / 孤立极值三列都动了，
说明 CR 至少在远景相当一部分格子上生效了；若那条门真的几乎从不通过，这几列应当逐位不变。要钉死它得先把
engage 位编进一个可读附件再采一次；回退后更不该做，故只登记为**缺口**。
⚠ 顺带一条新口径（P4 实测）：**静态帧读不出 len 的动态范围**（全部顶到帽），要读这一列必须配 motion 档。

**lag 这一列本批缺一半，原因是我的程序错误**：before 臂跑到 dolly 那一步时我已经开始改源，imgqa 的
「SPV 疑似过期」守卫把两条腿都拦下（/tmp/opencode/catmull/before/logs_dolly_wet.txt 与
/logs_dolly_door.txt 末尾的 `[采集失败]`），本批没有为它重建 HEAD（主 agent 决定：这一列只报不判，
补 20 分钟没有信息量）。after 侧有数：湿面 lag/signal = 0.4153、门洞 = 0.0934（A/A 两遍一致，
/tmp/opencode/catmull/after/dolly_wet/result.txt 与 after/dolly_door/result.txt）。**跨批**对照
（上一批 hist4 的 A 臂 = 与本批 before 同一份代码、不同批的运行）湿面 0.3259 / 门洞 0.0771
⟹ 按这个比 CR 让滞后 +27% / +21%；两数不同批，只作方向提示，**不入判定**。

**门禁与门关锚（回退之后跑的，用来确认树真回到了 `07d6de82` 的逐位状态）**：`just reflect` 后
`rgl/generated/` 零漂移（`git status` 干净）、重跑的构建复现 before 臂三枚产物一字不差
（rgl `255aa4cca1728605` / temporal SPV `87bc6511db5e5fb0` / à-trous SPV `473b349e61f53bf1`）、
`just test` 1260 例 520658 断言全绿、`just gates` 五步全绿。门关三枚锚各两遍：`restir`
`eb35e367f7de1fc7` 2/2、`spatial` `54ce5bd9e64d16ef` 2/2、`default` 第一遍 `a7f66306a94ffb6e`
而第二遍漂成 `ae65d6bb3e7b82c3`；追加三遍（同构建）全部 = 期望值 ⟹ 5 遍里 1 遍漂。
漂的那次与期望值差**恰好 1 个像素、1 个 sRGB LSB**（bbox [881,584]，`imgqa diffblock` 的
U(r=2) = 0、两次都 `frame=66 errors=0 warnings=0`）。那时源码已逐字回到 HEAD，所以它不是"改动泄漏到
出厂档"，而是**门关锚自身的确定性有一个每若干次一遇的 1-LSB 抖动**（本机器 / 本驱动，方向未查）。
读数 → /tmp/opencode/catmull/anchor_rv_report.txt。**这条该不该开债、要不要先复现到能归因，交主 agent 定**；
本批不动手。

**教训（本批最贵的一条）**：**锚应该钉语义（纯函数 / 设备探针），不该钉源码文本**。本刀撞了五条既有
源树锚，其中四条钉的是**当时的写法**而不是当时的性质，于是每换一种等价写法就得逐条重述它们——
`accum2 = lerp(m2Cur, g_history2.Load(int3(prevPx, 0))…)` 整行字面、`denoiseChanStatsClip(fastStats,
h.rgb, …)` 的入参、"全文件一个 `continue` 都不许"、`g_historyFast.Load` 恰两次。重述时有两条只能靠
**改写产品代码**去迁就锚点（把 CR 取格循环里的 `continue` 换成"判据收成一个 bool + 条件累加"，
形状与 μ±γσ 那条循环对齐；给 `g_historyFast.Load` 从 2 涨到 3 补一段"三处读点必须是同一张图"的自证）。
这就是"文本锚跟着实现走"的真实成本：**改动越大，维护费越高，而它多给的保护不比一条语义锚多**。
剩下那条可推广的形状就在本刀自己新建的锚里：`push.historyCatmullRom` 在 shader 里**恰被读一次**——
钉的是"只有这一个开关"这个性质，不关心那行怎么写。

**处置与下一刀的方向**：整刀 `git checkout -- rgl tests` 回退，不留"默认关的门 + 无人调的函数"这种
半成品；实现与全部判据（op24 + 源树锚 + push 位 + 决定点）在 **/tmp/opencode/catmull/catmull_code.patch**
（988 行，sha256 前缀 `bebf0ed4b28b2b26`；回退后 `git apply --check` 通过，可整块捡回）。
§6.1.0.18 的归因（细节丢在**时域累积**这一环）**没有被这一刀推翻**——它推翻的是"提高重采样阶数"这条
修法在本链成立。重开这一族的前置条件写在 `docs/denoiser_mechanism_spec.md` §4.10，其中第 1 条是
**历史法向图**：现在 16 格每一格判"同一个面"只能用本帧法向做近似（`rtgi_denoise_temporal` 文件头那条 🔴），
判据的松紧配不上 16 格这个 footprint，先把判据配得上再谈阶数。

### 6.1.0.20 湿面"方斑"归因：à-trous 的静态脚印（2026-11-17，代码已回退，读数保留）

用户报"快速推拉下湿面有神秘方斑"。四级阶梯（同帧、湿面盒）的**规则度**（线性亮度 → 减 16px
箱式模糊 → 沿 x 自相关，lag 8/16/24/32）：

| 链上位置 | 附件 | 规则度 |
|---|---|---|
| 进尾前（ReSTIR resolve） | `rtgi_fixed` | **−0.009** |
| 尾时域后 | `rtgi_denoise_accum` | **−0.008** |
| **三轮 à-trous 后** | `rtgi_diffuse` | **0.360** |
| upsample 后（交付） | `rtgi_diffuse_full` | **0.441** |

⟹ 方斑是 **à-trous 的空间脚印**造的，不是时域、不是 clamp、不是双速（γ=50 与 fast=12 两臂的
规则度/Δ/lag/DCR/火点全部与 N0 重合在 1–2% 内）。且湿面 0.44 vs 干面 0.15 ⟹ 湿面法线碎、
引导项判不出邻居、权重退化成均匀，5×5 方核在 2×2 全分辨率块上印出方角。

**试做与负结果**：把抽头乘径向高斯（σ=1.5，角 ≈ 0.169、Σw 25→11.72、ESS 20.01）——
**静态档治好**（交付面 0.441→0.114，−74%，低于真 NRD 的 0.319），**运动档完全无效**
（行 0/13/15 与 N0 差 ≤2%），代价：湿面 lag +3.4~11.4%（快档）/ +20~42%（A 慢档）、
火点 1→6 / 3→12、附件涨落 +10~32%。⟹ **不留**（patch `/tmp/opencode/disc/`，可捡回）。

**两条更正/边界**：
1. 用户看到的"方格"里有一部分是**材质石块本身**（真 NRD 同盒同尺也不为 0）；可归因到 à-trous
   的只有静态档那一段跳变（①②→③）。
2. 运动档的规则结构**不在 à-trous 脚印尺度上**（圆盘改不到），下一个嫌疑 = **半分辨率 2×2 块**
   （时域最近邻重投影 / upsample 的 2×2 引导）。要量它需要先补工具洞：dolly 每行只采交付面 ④，
   `--attachments` 只喂静态采集那条路。

**与 NRD 对照**（同一机位/同一阶梯）：真 NRD 的帧间涨落 0.29–0.82×、湿面火点 59→0；代价是
lag÷自身地板 1.2–3.6×（我们 1.0–1.6×）与快档行间 Δ 2.4×。⟹ 它是**取舍**，不是全面胜出。

### 6.1.0.21 P1 真 hitDist 接进自研尾（2026-11-17；**已实现、门禁全绿、交付面逐位不变**；读数落 `/home/robin/program/hitdist/`）

（上一节 §6.1.0.20 是 à-trous 静态脚印那刀，与本节无关；两节同日、编号相邻纯属撞车——
主 agent 在我这批干活期间把 §6.1.0.20 用掉了，本节因此从 20 改到 21，代码里的三处指针同步改。）

**做了什么（一句话）**：`rtgi_denoise_pack` 的 `radiance.w` 从假常数 `0.5` 换成真命中距离 —— 新增半分辨率
附件 `rtgi_hitdist`（`kRtgiSignalFormat` + `kRtgiSignalScale`，`.x` = **原始世界米制**、`.gba` = 0），
由 `restir_resolve` 写、pack 读并归一化。`.z`（confidence）与 `motion.z`（mvZ）两枚假数据**没动**。

**🔴 任务单说"写者是 `rtgi_trace`"这句在本仓不成立，写者换成了 `restir_resolve`**（这不是美化，是
下一刀必须知道的事实）：`rtgi.denoise_shape` 蕴含 `rtgi.restir`，而 ReSTIR 臂**替换掉整条生产段**
（trace / skynee / temporal / history_fix 四条 pass 不在图里，见 `:decorate_rtgi` 头注两条臂）
⟹ **尾存在时 trace 根本不在场**。换成 resolve 之后零额外追射线：final 那一步为了 final visibility
已经拿着被选中样本的世界位置，`length(reservoir.hit.point − P)` 就是同一个距离（此前只在
`splitSpecular` 那一支里算过一次，本刀把它提到门外、两支共用 —— 算式一字未动，只是求值点移动）。
口径差异也说清：trace 的 t 是"这条射线打到哪"（逐候选，要用还得平均），resolve 交的是"**RIS 选中的
那条候选**打到哪"—— 下游把 `.w` 读成"这一格 L 来自多远"，后者才是对的口径。
哨兵 = `push.tMax`（出厂 1000 m，与 trace 同一枚）：天空 / 空 reservoir 两处早退与"选中天空样本"
（假点在 tMax）同值；pack 侧对天空另有自己的 depth 判据 ⟹ 天空格 `.w` 写 **0**（与 guides 的
`.w = 0` 同一个"这一格没有信息"的表示），**不**拿哨兵冒充"打到了远界"。

**归一化没有新造**（本刀唯一一条与任务单建议不同的决定）：任务单建议 `h = t/(t+viewZ)` 或
`min(t/maxDist,1)`。走的是 `rtgi_denoise_shape.slang::denoiseNormHitDist`（NRD REBLUR 默认参数档
`f = (3+|viewZ|·0.1)·lerp(20,1,smc)`、`h = saturate(t/f)`），理由：① 那条文件的注释本来就写着
「`IN_DIFF/SPEC_RADIANCE_HITDIST.w` **必须**是这个归一化值」；② `restir_resolve` 的 external 臂
今天就在用它 —— 同一条链上出现第二把尺，P2 与 `nrd_external` 对撞时差里就掺进归一化之差；
③ `min(t/tMax,1)` 在出厂 tMax=1000 m 下几乎恒 0（信号被压扁，比原来的假 0.5 更坏）。
线性视深吃 `sceneViewDepth(P)`（= `dot(P−eye, 视线前向)`），🔴 **不是** pack 给 guides0.x 的那个
欧氏 `length(P−eye)`：两者在斜面上差一个 cosθ，而 f 里那枚 0.1 是按视深标定的。这是本文件里两个
"viewZ"并存的全部理由，别合并。

**判点只有一个**：`render_graph_model.cppm::rtgiHitDistName(denoiseTail)`（与 σ_l 那刀的 `rtgiAtrousLenName`
同形，空串 = 不申报 / 不发读边）。装饰器（附件 + resolve 第三条输出边 + pack 第九条输入边）与
装配层给节点体的 push 位 `outHitDist` 吃的是同一个函数。`restir && !denoiseShape` 那一档（**合法**形态）
SPV 仍声明 binding 15 ⟹ 节点体把描述符**别名**到 `rtgi_fixed` 的 storage 槽、push 位 0 保证一次都不写
（手法逐字同 à-trous 的 `g_len` 门关档）。写死在输出边字面量里的形态**实测过**：门关档图编译当场报
`pass 'restir_resolve' references unknown attachment ''`（响亮，但它响在每一档 `restir && !denoiseShape`）。
两张附件表（自研尾 14 行 / 外部尾 12 行）**都要**有它：写者与读者两尾共用；只进一张的现场 = 外部尾档
`unknown attachment 'rtgi_hitdist'`（也是实测撞出来的）。

**读回（三机位 frame256，配置 = `denoise_run/cfg/N0ref`，尾开；脚本 `/home/robin/program/hitdist/wstats.py`，
逐位口径 = 半 texel `(i,j)` 的样本 = 全像素 `(2i,2j)` 的中心，`log/wstats_frame256.txt`）**：

| 机位 | `.w` min / p50 / p90 / p99 / max | 唯一值个数 | 恰=1 占比 | `rgb != rtgi_fixed.rgb` | r(`.w`, viewZ) 全样本 / 排除恰=1 |
|---|---|---|---|---|---|
| W（用户湿面） | 1.76e-5 / 1.63e-4 / 2.42e-2 / 1 / 1 | 10901 | 6.46% | **0 / 230400** | −0.0850 / −0.1937 |
| A（doorframe） | 1.78e-5 / 2.32e-3 / 2.22e-2 / 1 / 1 | 10608 | 4.54% | **0 / 230400** | +0.0188 / +0.1202 |
| B（doorpanel） | 2.00e-5 / 8.38e-4 / 2.99e-2 / 1 / 1 | 10296 | 6.43% | **0 / 230400** | −0.1850 / −0.2747 |

（viewZ 由 `raw_gbuffer_position.bin` + 帧 manifest 的 renderOrigin/相机现算，与 shader 同式。）

**天空分支的阳性锚点**（同一批数据，`log/sky_w_zero.txt`）：把 viewZ 过滤器拒掉的那批纹素（= position 是
远平面反投影的天空/远平面格）单独捞出来数 `.w` —— W/A 这一帧**一个都没有**（两机位都在室内取景，
所以这一档在 W/A 上是空集，不许被读成"已验"），B 有 100 格，其 `.w` 取值集合 = **`{0.0}` 恰一个值**
⟹ pack 那句「天空格写 0、不拿 `tMax` 哨兵冒充」是活的（反过来：那 100 格若写哨兵，取值会是 1.0）。

`.w` 确实不再是常数（每帧一万多个不同取值、std 0.21–0.25），但**两条与任务书预期相反的读数**要记下来：

1. **与 viewZ 的相关性弱、且符号按机位翻**（W/B 负、A 微正）。按 viewZ 五分位看 W：mean(`.w`)
   从最近带的 0.0997 单调降到最远带的 0.0405（B 更陡：0.122 → 0.0138）。机制：`h = t/f`，
   而在这个尺度下 f 几乎是常数（见第 2 条），所以 `h` 跟着**样本自己的命中距离 t** 走；
   近处地面接的是打到远处墙面的长命中、远处那格的半球多半被近处几何挡住 ⟹ 近处反而大。
   **任务书"近处地面应小、远景墙应大"那句隐含的是 `hitDist ≈ 视深`，而 NRD 的 hitDist 不是视深**
   （合同里它就是"命中距离"，pack 文件头那条 🔴 早就写过"不许拿 viewZ 冒充"）。
2. 🔴 **量级失配 = P2 开工前必须先拍的一件事**。bistro 在 `unitScale = 0.01` 下整景不到 1 m：
   三机位 viewZ 的 p100 = 0.33 / 1.06 / 0.22 m，推算命中距离 t（`.w·f`，取 rough=0 上界）
   p50 = 0.0098 / 0.140 / 0.050 m、p90 = 1.5 / 1.3 / 1.8 m；而 REBLUR 默认档 f = (3+0.1·|z|)·20
   ≈ **60–63 m** ⟹ `h` 被压到 1e-4 ~ 3e-2 这一带，**动态范围整整缩掉 2–4 个数量级**。
   副产物两条：W 有 **11.88%** 的纹素落进 fp16 的**次正规区**（< 6.1e-5；A 0.32%、B 0.12%），
   那一段的相对精度只有 0.5%~50%；而饱和到恰=1 的那 4.5–6.5% **不是**天空格（其 `rgb` 全零者 = 0），
   是"**选中了天空候选**"（假点在 tMax=1000 m ≫ f）—— 也就是说：这一格 `h` 目前实际只携带
   "是不是天空样本"这一个 bit，其余信息几乎全被 f 压平。
   处置（**本刀不做，留给 P2 前置**）：要么给这三枚参数开配置键并按本景尺度标定（f 需要缩到
   ~0.1–1 m 量级才用得上那 10 比特），要么把场景米制与 `push.tMax` 对齐；在那之前不许拿
   "hitDist 已接上"当"NRD 合同已补齐"用。

**有没有消费者：没有，且这是逐位证出来的**（不是推断）：

- 同会话双构建 `just regress ab --start-frame 64 --runs 2 --set 'rtgi.restir=true' --set 'rtgi.denoise_shape=true'`
  ⟹ A（HEAD）与 B（本刀）**4 跑同一枚哈希 `f8f12747`**、跨构建 0 像素差异、SSIM 1.0000000000
  （`log/regress_ab_tail.txt`）。同一条命令在出厂档（门关）走的是「SSIM ≥ 标定档」：跨构建
  0.9999999598 ≥ 0.99999，最差 1 像素 / 6 LSB —— 与 A 侧自己的同构建地板同一形状（债-196）。
- 结构半边（读的是代码，不是画面）：`rtgi_denoise_temporal` 只吃 `radiance.rgb`；rtgi_nrd_adapter 的
  hitDist 来自 `rtgi_fixed2.a`（外部臂那一路），与本格无关。
- 中间量侧的旁证：同一帧同一纹素上 `radiance.rgb` 与 `rtgi_fixed.rgb` **逐位相同**（0/230400×3 机位）
  ⟹ 本刀确实只动了 `.w`。
- 自研尾的静态阶梯表**没重跑**，改用更强的两条（表就是这几张面的分位数，面既然没动，表就不可能动）：
  · 同一台机器、同一配置（`cfg/N0ref`）、同一机位 W，本刀构建连采两趟 —— 一趟落帧 **256**、
    一趟落帧 **257**（`/readback` 没有 `start_frame` 闸门，落帧随墙钟变，见 skill `rgl-verify`）。
  · **落帧 257 那一趟**的 `raw_rtgi_fixed.bin` = `8d7fadc5d816c4a4…`、`raw_rtgi_diffuse_full.bin`
    = `d4e884ae1a301c5d…`，与**上一批（pre-P1 构建，今天 20:19）落帧同为 257** 的归档
    （`denoise_run/st0b/W/frame256/`）**逐位相同**；而落帧 256 那趟与它们**不同**（`b1ddb3fb…` /
    `f2050dab…`）⟹ 跨构建同落帧逐位不变，而"不同"的那一对只是差一帧。
  · 顺手把"差一帧到底是多大"量出来了（同构建、同机位、256 vs 257，`imgqa ssim`）：
    `rtgi_fixed` = **0.8633020035**、`rtgi_diffuse_full` = **0.9990245503**（标定档 0.99999）。
    这条是给下一位的提醒：**在这条臂上拿不同落帧的哈希当回归判据，一定红**（`log/compare_with_preP1.txt`
    + `log/ssim_same_build_floor.txt`）。`raw_gbuffer_position.bin` 两趟与归档**都相同**（几何面稳定，
    漂的只有带时域历史的采样面）——这与债-196 记的"根因疑在 RTGI 时域信息"同形，本刀不另开结论。

**判据与门禁**（全部跑过，日志在 `/home/robin/program/hitdist/log/`）：`just reflect`（`RestirResolvePush`
56→60 B / 15 格，`outHitDist` 在 56）→ `just build` → `just test` **1264 例全绿** → `just test-gpu`
**79 例全绿** → `just gates` **五道全绿** → `just rtgi-gate-on` 连跑两次均**命中门开锚
`a7f66306a94ffb6e`**。两条运行期形态：尾开档启动日志 `hitdist out=true slot 8322` + pack 那行同名
`sampled slot 8321`；别名档（`restir=true`、`denoise_shape=false`）`hitdist out=false slot 8317` 与
`rtgi_fixed storage 8317` **同号**（别名成立、`rtgi_hitdist` 整张图不在）。三档 `just smoke` 均
`errors=0`（唯一 warning 是既有的天空亮格方向那条）：**尾开自研** / **尾开外部 NRD**
（`nrd_external=true`，本机 RGL_NRD=ON；adapter + REBLUR_DIFFUSE_SPECULAR + unpack 三条都在，附件 44 枚，
`hitdist out=true slot 8322` ≠ `rtgi_fixed storage 8318` ⟹ 外部表那张 hitdist 也真在图里）/
**`restir && !denoiseShape`**（别名档，`out=false`）。P2 要撞的那条臂本刀已经跑通过一次启动。新判据：设备探针 **op26**（`denoiseNormHitDist` 在
此之前**一个判据都没有**：两个调用点都在门后进图，而 pack 连调用都没有）、`test_compute_bindings`
（pack 18 条含 `g_hitdist@9`、resolve 24 条含 `g_outHitDist@15`）、`test_compute_push_layout`
（60 B + 两枚门位相邻各占一格）、`test_render_graph` 门控用例（14 行连格式 + resolve 第三条输出 +
pack 第 9 条读边 + 两档附件差值 13→14 + 反向半边）、`test_restir_gi` 源树契约（写者不是 trace /
三处写点各有自己的门 / pack 走 `denoiseNormHitDist`+`sceneViewDepth` / 占位常数不回来 / 两侧同一个决定点）。
op26 的判据档 = 相对 **1e-6** 而不是逐位，实测地板 = **1 ULP（相对 5.96e-8）**：期望 0.25/0.5/1.0 的
五条各差这同一个 1 ULP，而 0 与夹到 1 的、40/80 那几条逐位相同（`log/p1_testgpu2.txt`）；
`abs(viewZ)` 掉掉的变异**实测红 4 条**（⑦(a) ⑦(c) ⑧ + ±对称；`log/p1_mutation_abs4.txt`，
还原后基线全绿 `log/p1_mutation_abs_restore.txt`）。

沉淀地址：`TEST: tests/test_restir_gi_algebra.cppm`（op26，真函数 + 16 条手推闭式 + 三条性质）
/ `TEST: tests/test_restir_gi.cppm`（源树契约）/ `TEST: tests/test_render_graph.cppm`（14 附件与两条边）
/ `GUARD: just reflect` 的输入哈希（改 shader 不 reflect 就建不过去）/ `DOC:` 上面第 2 条的**量级失配**
（写不出断言：它取决于场景尺度与出厂参数，不是代码性质）与"任务单指 trace 当写者不成立"这条事实错位。

### 6.1.0.22 P1.5 命中距离归一化的米刻度 s（2026-11-17；**已实现、门禁全绿、门关与尾开两档锚逐位不变**；**实验结论：真 NRD 的湿面方斑 ≠ hitDist 退化**；读数落 `/home/robin/program/hitdist/`）

**做了什么（一句话）**：`rtgi_denoise_shape.slang::denoiseNormHitDist` 多收一枚**米刻度 s**（第 4 形参，
不改结构体），新增配置键 `rtgi.denoise.hitdist_meter_scale`（出厂 **0.01**，合法域 `> 0`），
两条命中距离消费路（`rtgi_denoise_pack` 的 `radiance.w` = 自研尾 / `restir_resolve` 的
`rtgi_fixed2.a` = 外部 NRD 臂）**吃同一个活值**，走已有的那条 `RtgiDenoiseLive` 热载通路。

**公式**（`A=3` 带长度量纲，所以只有它乘 s；`B=0.1` 无量纲、`C=20` 在 lerp 里）：

```
f_e = (A·s + B·|viewZ_e|) · lerp(C, 1, specMagic(rough))        // 引擎单位
h   = saturate(t_e / max(f_e, 1e-6))
```

推导 = 把标准档写在米上的 `h = t_m / ((A + B·z_m)·L)` 用 `t_m = t_e/s`、`z_m = z_e/s` 换元、
把分母的 `1/s` 吸进分子。**`s = 1` 逐字回到 P1 那个式子**，且 `3.0 * 1.0` 在 IEEE 下逐位是 3.0
⟹ "s=1 档与加这枚参数之前的构建逐位相同"是构造性的（判据 = op26 里 s=1 那批期望值一条没改）。

**🔴 s 的语义本刀写错过一次，就地更正（数值对、推导反）**：初稿在三处注释里写"出厂 0.01
**不是**从 `asset.unitScale = 0.01` 推来的，那枚做的是 cm→m、换算完 1 引擎单位 ≈ 1 真实米、
照那条读法 s 该是 1" —— 那是跟着 `assets/bistro_exterior.rgl.lua` 里"厘米单位修正被写成了实例变换"
那条注释的旧解释走的。主 agent 的世界单位立项批（`docs/world_units_plan.md`，HEAD `6a50c1ef`）实测：
glb 节点缩放后自身 extent **174×184（按米读）**，`unitScale = 0.01` 把它缩成 1.74×1.84 个单位
⟹ **1 引擎单位 ≈ 100 真实米** ⟹ **`s = 0.01` 恰恰就是"引擎单位 / 真实米"的字面值**（不是
"经验标定值撞上了同一个数"）。三处注释（`rgl/shaders/rtgi_denoise_shape.slang` /
`rgl/base/runtime_config.cppm` / `configs/runtime.lua`）已按正确读法改写，并写死一条硬约束：
**world_units 那一批把 `unitScale` 改 1.0 时必须同时把本键改回 1.0** —— 否则同一件事抵消两次，
分母反而小 100 倍、`h` 大面积顶到 1（饱和占比在 s=0.01 下已经是 16~24%，见下面读数 2）。
"注释里的推导"没有机器判据（债-118 同族），本刀能做的只有把**两种读法各自的实测来源**都留在注释里。

**实现面**：`rgl/shaders/rtgi_denoise_shape.slang`（形参 + 推导全文）；`rtgi_denoise_pack.comp.slang`
push 16→**20 B**（末格 `hitDistMeterScale`）、`restir_resolve.comp.slang` push 60→**64 B**（末格同名）
⟹ `just reflect` 生成物：`RtgiDenoisePackPush` 20 B / 5 字段、`RestirResolvePush` 64 B / 16 字段。
两枚新格都**追加在末尾**（前段一格不许动 = 门关逐位不变的构造性依据）。`RtgiDenoisePack` 与
`RtgiRestirResolve` 各持 `std::shared_ptr<RtgiDenoiseLive>`、`record()` 里**逐帧现取活值**（不构造期
拷档），nullptr 在门关早退**之前** refuse（照搬 `RtgiDenoiseTemporal` 那条：那里记着一次同名形参遮蔽
导致的实测 SIGSEGV，所以形参叫 `denoiseLive`）；`main_gi` 两处传的是**同一个** shared_ptr
（`rgl/app/main_gi.cppm:215` 与 pack 那处）⟹ 两条路同档是机器保证，不是约定。
值域判点在解析期（`> 0`；**0 与负同效**：`3·s` 塌成 ≤0 后被 `max(f,1e-6)` 兜住 ⟹ 整屏判成
"命中无穷远"，与"忘了接 s"在画面上长得一样，所以两种都得拒，不是凑数的两条）。
启动回声两处（pack 那行 `米刻度 hitdist_meter_scale=` / resolve 那行 `米刻度=`），热载回声点名**五枚**生效值。

**判据面**：
- 设备探针 **op26**：**s=1 那批期望值一条没改、原样保留**（比"另写一条 s=1 对照"强：量的就是
  原来那批期望本身，公式若被改动——例如把 s 错乘到 0.1 或 20 上——原批当场红）。新增 **⑩** s=0.01
  七条（`0.15 = f/4 ⟹ 0.25` 这类手推值随 s 一起缩 100 倍；⑩(g) 专门钉"viewZ 那一项不乘 s"；
  ⑩(h) 记 s=0 的后果 = 每格判成远界，作为"为什么必须在解析期拒"的实测话）与 **⑪** 关系判据
  （同一个 (t=0.3, viewZ=0, rough=0)：s=0.01 / s=1 的 h 之比 = **100 ± 0.1%**；另加一条
  "t=10.3、viewZ=−10 时两档之比 = 3.88 而不是 100"——把 s 连 B 一起乘就会得到 100，当场红）。
  case 数 20→**25**（`log/p15_testgpu2.txt`）。
- `test_compute_push_layout.cppm`：20 B / 64 B + 两枚新格各按**自己的名字** offsetof（@16 / @60）+
  pack 与 unpack 从"等长"改成"多一格"——这条从等长改不等长不是放松，它现在同时挡"照抄构造体"
  （少填一格 = 编不过）与"顺手也给 unpack 加一格"（等长回来 = 这里红，而后者画面上看不出来）。
- `test_restir_gi.cppm` 源树锚：两处 `push.hitDistMeterScale` **各恰一次**（少一处 = 那一臂悄悄用
  旧档，而 P2 对撞正废在这点）、shape 里公式形状 `(3.0 * meterScale + abs(viewZ) * 0.1) *
  lerp(20.0, 1.0, smc)`、`0.1 * meterScale` 与 `20.0 * meterScale` 不许出现、两处
  `.hitDistMeterScale = denoise->value.hitdistMeterScale` 各恰一次。⚠ **行级锚改成片段级**：pack 那条
  归一化调用 P1.5 起是**三行**（三元 + 多一个实参 ⟹ 超 100 列必折行），"取整行再找名字"会随折行漂。
- 热载契约用例的持有者计数从"构造参数 + 成员 = 各 2 处"改成**只数成员声明** `... denoise;`：
  旧写法前缀匹配到形参 `denoiseLive`，**加一家消费者就把数顶歪**（本次实测 2→4）。现在
  holders == 4（temporal / pack / à-trous / resolve），且 rtgi_restir 两家文件进了扫描面。
- `test_scene_config.cppm`：成员默认 0.01、缺块/空块 = 0.01、逐枚命中 0.25、**拒 0 与 −0.01**、
  合法档 1.0 读得进、出厂 lua == 空配置、键表 children == 5。

**读数 1 — s=1 逐位不变**（终构建；`log/s1_vs_p1_build.txt`）：W 机位落帧 **257** 的
`raw_rtgi_denoise_radiance.bin` = `4bf130dd504c1000`，与 **P1 构建**（这枚参数还不存在）同落帧归档
**逐位相同**；同帧 `raw_rtgi_fixed.bin` = `8d7fadc5d816c4a4` 亦逐位相同；s=0.01 档同位置 =
`96bdcb7720cbdc28`（不同，符合预期）。

**读数 2 — s=0.01 的 `.w` 三机位分布**（`log/wdist_p15.txt`；量具 /home/robin/program/hitdist/wstats.py，
采集日志 `log/capS001_{W,A,B}.log` / `log/capS1_{W,A,B}.log` / `log/capS1_final_W.log`）：

| 机位 | p50（s=0.01） | min | 恰=1 | 唯一值 | **次正规（s=0.01）** | p50（s=1） | 次正规（s=1） |
|---|---|---|---|---|---|---|---|
| W | 9.81e-3 | 9.02e-4 | 15.7%（rgb 全零 0） | 10205 | **0 / 230400** | 1.62e-4 | 27302（11.8498%） |
| A | **1.57e-1** | 6.90e-4 | 16.4%（rgb 全零 0） | 9086 | **0 / 230400** | 2.32e-3 | 735（0.3190%） |
| B | 6.43e-2 | 1.46e-3 | 24.1%（rgb 全零 0） | 7896 | **0 / 230400** | 8.38e-4 | 266（0.1155%） |

- 次正规是**按 fp16 位模式**数的（指数位全 0、尾数非 0 ⟹ |x| ∈ (0, 2⁻¹⁴)），不是十进制阈值近似
  （`/home/robin/program/hitdist/wstats.py` 里的 `w_bits`）。验收要的"≈0"达成：三机位**恰 0 个**；s=1 那档 W 有 11.85%。
  ⚠ 与 §6.1.0.21 报的 **11.88% 差 61 个纹素**（同一处 `w==1` 也对不上：W 14889 vs 14898，而 A/B
  两机位两边**完全一致** 10460 / 14822）—— 底层文件已证逐位相同（读数 1），所以差的不是数据，
  是**上一批 W 那一行的统计对象**不是这份文件（另一次落帧或机位微差）。本批这把尺可对拍，以本批为准。
- **越界披露**：A 机位 p50 = 0.157 略高于任务书给的 1e-3~1e-1 上界。原因 = A 机位视野更远
  （viewZ 上界 1.055 vs W 的 0.329），不是 s 标错方向（同机位两档之比 67 倍）。这条顺带说明
  **"一枚出厂 s 让三机位都落进同一个带"本来就不成立**——出厂 0.01 是按 W（用户报方斑那台机位）标的。
- `rgb != rtgi_fixed.rgb` 的纹素数 = **0**（三机位两档都是），即本刀只动了 `.w`、没动能量。
- **饱和那一堆的归属（对任务书那条验收的修正）**：恰=1 从 6.5/4.5/6.4% 升到 15.7/16.4/24.1%。
  两条硬事实先钉住：**六趟的 `.w` 恰=0 的纹素数全为 0**（pack 的天空档 = 写 0，一次都没触发）
  ⟹ 顶到 1 的**不是天空格**（与任务书预期一致）；`rgb` 全零者也仍是 0。但**不能**顺势说它们
  "主要是天空候选（哨兵 tMax）"：s=1 那档要 `h=1` 得 `t ≥ f ≈ 60` 引擎单位，确实基本只剩哨兵；
  **s=0.01 档的门限降到 `f ≈ 0.6~1.26` 引擎单位**（= 60~126 真实米），真远命中同样会顶到 1。
  两堆无法用**当时**的附件拆开——`rtgi_hitdist`（原始米制那枚）当时不在 `kRawReadbackOptionalAttachments`
  白名单里（加一枚要连带可视化映射，本刀没做；**P4 起已在名单里**，静态帧实测内部格里 21.5%（W）
  /20.2%（SP）落在 1000 m 哨兵 ⟹ 这两堆现在能按米切开，本项归因待重采）。所以这一项的诚实读法 = "s=0.01 的饱和占比涨了
  一个量级（6.5%→15.7%），构成待按米切分之后再归因"，**不是**"仍是天空候选"。
  这也是把 f 拉到场景量级的必然代价之一，归一米那批要重看这个数。

**读数 3 — 门禁与锚**（终构建）：`just reflect` → `just build` 0 error → `just test` **1264 例 0 失败**
（`log/p15_test6.txt`）→ `just test-gpu` **79 例 0 失败**（`log/p15_testgpu2.txt`）→ `just gates`
**五道全绿 rc=0**（`log/gates_p15_final.txt`）。同会话双构建（B 侧解析到 `1f6726cbbd31` = P1 构建，
HEAD 是纯文档提交）：出厂档 `just regress ab --start-frame 64 --runs 2` → A/B 4 跑**同一枚哈希
`a7f66306`**、跨构建 0 像素差异（`log/regress_ab_factory_p15.txt`）；尾开档
`--set 'rtgi.restir=true' --set 'rtgi.denoise_shape=true'` → A/B 4 跑**同一枚 `f8f12747`**，与 §6.1.0.21
那批同值（`log/regress_ab_tail_p15.txt`）；`just rtgi-gate-on` **三次**均命中门开锚
`a7f66306a94ffb6e`（改注释前两次 `log/gateon_p15_1.txt` / `log/gateon_p15_2.txt`、终构建一次
`log/gateon_p15_final.txt`；台账 `build/rgl/.regress/rtgi_gate_on_anchor.tsv` 没被创建 = 没有一次 WARN）。

**实验 — 真 NRD 的湿面方斑是不是"吃了一把被压扁的尺"**

设计：机位 W、快档 dolly（`--hops 16 --step 0.00132262582162 --warm 256`），两臂只差一个数
（`cfg_NRD_s1` = `hitdist_meter_scale 1.0` / `cfg_NRD_s001` = `0.01`，均 `nrd_external = true`）。
**逐行位姿 + 锚帧 + 读回帧两臂全同**（33 行逐行比过），并与上一批归档臂 `denoise_run/m1/W` 的锚帧序列
与位姿全同 ⟹ 上一批那句"方斑在"可以直接当对照。每臂启动回声实测：`log/imgqa_NRDs1_dolly.log` =
`米刻度 hitdist_meter_scale=1`、`log/imgqa_NRDs001_dolly.log` = `=0.01`。
⚠ 口径披露：沿用上一批的采集形态、**没给 `--clip 13`** ⟹ imgqa 自己出声"读数不是交付态"（归档臂
同样没给，跨批可比）；dolly 行只落 `raw_rtgi_diffuse_full.bin`，判据都在这枚附件与 `dy_000.png` 上。

判据读数（湿面盒 (540,545)-(800,725)，行 00/13/15；全文 `log/radial_p15.txt`，量具 /home/robin/program/hitdist/radial_p15.py）：

| 尺子 | NRD-s1 | NRD-s001 | 上一批 m1（同语义对照） |
|---|---|---|---|
| 规则度 lag8/16/24/32（GI 附件） | 0.320/0.412/0.272/0.319 ｜ 0.337/0.424/0.278/0.305 ｜ 0.326/0.403/0.277/0.292 | 0.323/0.409/0.273/0.318 ｜ 0.335/… ｜ 0.324/… | 0.319/0.412/0.272/0.319 ｜ 0.337/0.425/0.278/0.305 ｜ 0.326/0.403/0.277/0.292 |
| 块 std/mean（8 全分辨率 px 方块） | 0.1538 ｜ 0.1727 ｜ 0.1612 | 0.1530 ｜ 0.1733 ｜ 0.1619 | 0.1538 ｜ 0.1727 ｜ 0.1612 |
| 方斑基频（近带 y=650..718 / 远带 y=500..560，行 00） | 16 px r=0.467 ｜ 13 px r=0.472 | 16 px r=0.461 ｜ 13 px r=0.472 | 16 px r=0.468 ｜ 13 px r=0.472 |

**尺子的连续性是对账出来的，不是声明的**：同一份代码量归档臂 m1，复现 `denoise_run/log/radial.txt`
B2 段的 0.319/0.337/0.326 与 §D 的 `16 px (r=0.468) / 13 px (r=0.472)` **逐位对上** ⟹ 抄的这份定义
没抄歪（对不上就该查抄的尺，不许说"新口径不同"）。

逐区域表（imgqa 官方口径，七行 0,12..17；`log/mtabW_S1.log` / `log/mtabW_S001.log` +
`mtabW_{S1,S001}/W/frame256_motion.json`；两臂逐指标差的全表 = `log/region_table_diff_p15.txt`，
356 行；裁剪图含 `lagDiff` 那一组，清单在 `mtabW_*/W/frame256_motion_crops.json`）。
**逐条读数**（`pavement_wet`，near/mid/far）：
`dcr_rms_p50` = 0.11487→0.11413 / 0.14376→0.14362 / 0.07121→0.07317（−0.6% / −0.1% / **+2.7%**）；
`lag_linear_p50` = 0.00243→0.00229 / 0.00118→0.00104 / 0.00481→0.00582（−5.8% / −12.2% / **+21.2%**）；
`lag_return_linear` = −3.6% / −7.7% / **−24.4%**；火点 `over1/2/4` 两臂**同值**（湿面 0/0/0、
dry near 5/0/0）；`firefly_luma_max` far +13.5%。
⚠ 这里要撤回我草稿里写过的一句"DCR 两臂差 ≤0.5%"——那是只看了 near/mid 两行，far 是 **+2.7%**。
🔴 而这些百分比**一条都不能读成"变好/变坏"**：本批没给 `--floor-json`（表里 floor 全 null）⟹ 工具在
表头自己点名"ratio 不能声称高于噪声"；加上 `lag` 在 mid 与 far 符号相反、`lag_return` 三带全负，
形态就是"两臂不是同一批像素"，不是方向性变化。

**"两臂确实不同"是带地板的**（`log/noisefloor_p15.txt`，量具 /home/robin/program/hitdist/noisefloor_p15.py；这是本实验的
承重墙——没有它，"99.9% 的纹素不同"这种话在 fp16 线性附件上毫无意义）：

| 对比 | 湿面盒 mean\|Δ\|/meanL | p99 | 不同纹素占比 |
|---|---|---|---|
| **信号** s1 ↔ s001（同构建，唯一变量 = s） | 7.1e-3 ~ 1.3e-2 | 3.5e-2 ~ 7.5e-2 | 99.95~99.99% |
| **地板** s1 ↔ 上一批 m1（同语义，跨构建跨进程） | 2.9e-4 ~ 6.9e-4 | 2.1e-3 ~ 7.6e-3 | 25~64% |

⟹ 信号比地板高 **15~25 倍**。这一条同时是**"s 真的接进了外部臂"的运行期证据**：外部臂里自研
temporal / à-trous 都不在图里，pack 的 `.w` 唯一读者就是 NRD ⟹ 画面会随 s 动 = NRD 吃进去的那一格动了。

contact sheet（同盒同倍率 = 与 `denoise_run/log/vis_W4_zoom.png` 的 BOX 与 2× 一致）：
`log/vis_P15_zoom3.png`（行 00/13/15，3 列 = s1 / s001 / 上一批 m1）与 `log/vis_P15_zoom7.png`
（行 0,12..17）；`log/vis_P15_diff3.png` = 同盒的两臂差放大图（差集中在石块边缘与高光点，
另有若干水平长条，**没有** 16 px 方格脚印）——量具 /home/robin/program/hitdist/sheet_p15.py。

**判据结论：那批方斑不是 hitDist 退化造成的。** 按公式，喂给 NRD 的那一格在两档下该差 100 倍
（自研臂实测：p50 1.62e-4 → 9.81e-3、次正规 11.85% → 0）；画面也确实随 s 变了（比地板高一个量级）；
而方斑的三条尺子（规则度、块 std、基频的**间距与相关高度**）全在第三位小数以下不动，逐区域 DCR 也在 3% 以内（far 档 +2.7%）。
⟹ 从嫌疑名单划掉。下一刀按主 agent 预登记的走：**查 NRD 的空间滤波对湿面法线的响应**——方斑间距
16 px（r≈0.47）是 tile 级指纹，且它不随 s 动，这两点合起来指向滤波器本身而不是输入合同。

**P2 能不能开工：能。** hitDist 这一维现在是"已归一化到本景尺度 + 有判据 + **暂无画质战果**"：
自研尾那条臂仍然没有消费者（§6.1.0.21 证过），外部臂那条臂证明"改了也不动方斑"。所以 P2 的
split/demod 不必等 hitDist；但 P2 对撞时两臂必须吃同一个 `hitdist_meter_scale`（同一个 shared_ptr
已是机器保证，见上）。

**s=0.01 该不该当默认**：在"世界仍是 1:100 微缩"这一档 = **该**（次正规 11.85%→0、`.w` 从只剩一个
bit 变成跨 3~4 个数量级的动态范围）；但它是**抵消**，不是修复——真修是 `docs/world_units_plan.md`
那一批。三条结论：① 出厂 0.01 只在当前 `unitScale = 0.01` 下成立；② 那批落地时**必须把本键改回
1.0**（三处注释 + `docs/world_units_plan.md` 的受害者表都写了这条）；③ 若 P2/P3 期间给 hitDist
找到消费者，把 s 的扫描档（1.0 / 0.03 / 0.01）排进调参表——s=0.01 的饱和占比已到 16~24%，中间档
很可能更平衡，但**今天没有消费者就没有判据**，所以现在不动出厂值（不动 = 出厂锚不动）。

**🔴 口径洞（本批实测撞上，写清楚别当成"我没量"）——外部臂那份归一化 hitdist 任何配置都读不出来**，
三条事实叠成，前两条例在 `docs/denoiser_completion_plan.md` §14.5：
1. dolly 每行只落 `kMotionAttachment` 一枚（`--attachments` 不喂运动档：`tools/imgqa/regions_motion.cpp`
   的 `eng.readback(dir, "raw_", { kMotionAttachment })`）；
2. 静态采集的阶梯三枚不可覆盖，而外部臂图里没有 `rtgi_diffuse` ⟹ 整次 `/readback` 404（本批两臂的
   静态采集实测失败，日志留着当证据：`log/st_NRDs1_W.log` / `log/st_NRDs001_W.log`）；
3. resolve 写 `rtgi_fixed2.a` 的门 `splitSpecular` **就是** `denoiseExternal`（`rgl/app/main_gi.cppm:215`
   传的是同一枚）⟹ 与 à-trous 互斥，**不存在**"既写 `.a`、又让 `rtgi_diffuse` 在场"的组合。
补法（本批没做，属工具改动）：要么让 `--attachments` 也喂 dolly 行（同一根 `/readback` 线、不多一次
往返 ⟹ 不动落帧），要么让采集侧能把阶梯减到外部臂实际有的那两枚。**洞补上之前，"s 接进了外部臂"
只有两条腿**：源树锚（两处调用点各恰一次吃 push）+ 本批这条带地板的画面差。

另记一笔量具自检：`denoise_run/blobs2.py` 那把"网格对齐率"尺子的**阳性锚点在归档那一批就没读出**
（注入 32×32@+8% 方块 → 读到 0 个包得住它的团块，`denoise_run/log/blobs2.txt` 末段）⟹ 本批**没拿它**
当判据，只用了自相关那把（它对账通过）。

**重放（单引擎串行；`R=/home/robin/program/nrd_run`，`H=/home/robin/program/hitdist`，
`Q=/home/robin/program/RGL/build/tools/imgqa/imgqa`；目录名就是本批实际落盘的名字，别改）**：

```bash
# 两臂只差 hitdist_meter_scale（1.0 / 0.01），均 nrd_external = true
$Q regions --capture --motion dolly --hops 16 --step 0.00132262582162 --warm 256 \
   --pose-from $R/poseW/manifest.json --config $H/cfg_NRD_s1   --out $H/dS1   --tag W
$Q regions --capture --motion dolly --hops 16 --step 0.00132262582162 --warm 256 \
   --pose-from $R/poseW/manifest.json --config $H/cfg_NRD_s001 --out $H/ds001 --tag W
for a in "S1:dS1" "S001:ds001"; do        # 出表（不起引擎）；frame256 先 cp -r $R/st0/W/frame256
  n=${a%%:*}; d=${a##*:}
  $Q regions --labels $R/lab --arm $H/$d/W --motion dolly --static-frame 256 \
     --crop-rows 0,12,13,14,15,16,17 --crop-dir $H/$d/W/dollycrops --out $H/mtabW_$n
done
python3 $H/radial_p15.py       # 规则度 / 块 std / 基频 + 尺子对账（会先把归档臂 m1 复现一遍）
python3 $H/noisefloor_p15.py   # 信号对 vs 同语义地板对
python3 $H/sheet_p15.py        # 两张 contact sheet + 两臂差放大图
python3 $H/wstats.py stS001 W 256 0.01   # 自研臂（cfg_N0ref 系）的 .w 分布，四参数 = 臂 机位 帧 s
```

⚠ 重放前必读的两条口径：① `--static-frame 256` 指向的是**跨臂复制**的静态参考帧目录
（`$R/st0/W/frame256` = N0 臂自己采的那一份）—— 距离带与区域 id 只吃几何，而"回到原位姿 vs
静态收敛"那一列因此变成跨臂比，本批**一律没读它**；② `rows.json` 里存的是**绝对路径**，臂目录
改名 = 出表立刻读不到行（本批踩过一次：`ds001` 改名 `dS001` 之后表红，改回去才通）。

沉淀地址：`TEST: tests/test_restir_gi_algebra.cppm`（op26 ⑩⑪：s=1 原批不动 + 比值 100 + viewZ 项比值 3.88）
/ `TEST: tests/test_restir_gi.cppm`（两处 push 实参各恰一次、公式形状、两处活值现取、holders==4）
/ `TEST: tests/test_compute_push_layout.cppm`（20 B / 64 B / 末格）/ `TEST: tests/test_scene_config.cppm`
（五枚：默认 0.01、拒 0 与负、出厂==默认、键表 5 条）/ `GUARD: just reflect` 的输入哈希
/ `DOC:` 上面"口径洞"三条与"出厂 0.01 只在该 unitScale 下成立、归一米那批必须回 1.0"
（两条都写不出断言：前者是工具形态，后者取决于资产元数据）与"s 的语义两种读法"这次的**推导反了**。

### 6.1.0.23 P2b：逐路方差 + spec 跨帧历史（2026-11-18；门默认关；读数落 `/home/robin/program/p2b/`）

- **逐路方差**：`var_路 = varO · (本路交付信号 / max(O,1e-6))²`；`g_out3` = diffuse 路、
  `g_out4` = spec 路（`rtgi_fixed_variance_spec`，binding 17）；两路 temporal 的 `g_moments`
  各读自己那张。没有新 push 位（两张图同生同死，复用 `splitTail`）。
- **spec 跨帧历史**：四张 `rtgi_denoise_hist{,2,_len,_fast}_spec` + 四条帧末 commit
  （`kRtgiDenoiseCommitsSpec`）；`withHistory` 形参删除，由 `histNames` 承重（同序同数/同格式/不同名
  三条 static_assert）；同一份 temporal SPV。
- **实机**（frame256，三臂同尺）：W 锚格（半分辨率 (201,190) 的 2×2）N0 `[5.712 2.891 2.891 1.480]`
  / **P2b `[5.727 2.906 2.902 1.494]`** / P2a `[1242 621 621 310]` / NRD `0.087`；SP N0 0.221 /
  **P2b 0.235** / P2a 292 / NRD 0.053。W near dcr 0.0699(N0) / **0.1069** / 0.2724(P2a) / 0.1327(NRD)；
  火点 12/2(N0) / **12/2** / 220/15(P2a) / 0/0(NRD)；8px 印子 ρ8 **−0.008**（N0 +0.217）。
- **锚口径更正**：P2a 任务书的「W ≲1」按 NRD 标定；P2b 到 **N0 同值**即白方块已除，NRD 的 0.087
  差距 = spec 的 confidence/alpha（P3）。SP 0.235 已进 NRD 档。
- **预飞行 vs 实机**：离线镜像预测 W 0.900、实机 5.727（**偏乐观 6.4×**，缺 depth/normal 拒邻）；
  SP 预测 0.221、实机 0.235（+6%）。同类预测要么算拒邻率，要么把“邻居全可用”当**上界**报。
- 逐位：门关 `93be0118`、出厂 `20438743`；外部臂跨构建 SSIM 0.9999967（该臂自身 5 跑多哈希）。
  全文/接线/测试 → `docs/denoiser_replay_plan.md` §4 P2b。

### 6.1.0.24 P3：真 mvZ + 历史置信度 + 置信度驱动的慢历史帽（2026-11-18；门默认关；**矩阵裁决 extra=0**；读数落 `/home/robin/program/p3/`）

机制四条（真 mvZ / 历史置信度的闭式 / per-path 深度判据 / 帽只改帽不改 alpha）→
**`docs/denoiser_replay_plan.md` §4 P3**，本节不复述；本节只留读数与裁决。
- **逐位**：门关 `93be0118c4c7dadf`（A/B 各 3 跑、跨构建 0 像素差）、出厂 `20438743003f38ac`；
  分通道档 `extra=0` 静态 W/SP 与 P2b 归档 **18/18 件逐位相同**；六道门禁全绿
  （`test` 1274 例 / `test-gpu` 80 例含 op27 / `checks --strict` 0 警告 / `smoke` errors=0）。
- **矩阵（七臂 × W/SP，`/home/robin/program/p3/读数摘要.md`）**：W 湿面 near 的块 std / 高通残差
  只降 **1.1–2.2%**，`dcr_rms` 掉 **3.5%(E4) / 5.2%(E8) / 7.3%(E16)**；mid 噪声升 ~3%、
  far 火点 204→294（+44%）；**E8 ≡ G8（全局 `slow_history=20`）** 静态与三腿运动逐项相等
  ⟹ 当前机位（视深 30.5 m、fast 总位移 0.35 m ≈ 10 px）置信度几乎恒 1，门控没有区分度。
  W 上唯一有可见效果的是只给 spec（E8S；≥8/255 差 3196 px），而它恰是拖影风险那一路。
- **diffuse 新判据**：E0（新代码 extra=0）vs P2b 旧代码改变 0.06–2.9% 纹素的累积结果（可归因给
  代码，同代码两跑逐位相同），但 lag/dcr/火点区域表四位小数全等 ⟹ 本批激励下测不出收益/代价。
- **裁决**：两枚 `confidence_extra*` 出厂保持 **0**；时域累积不是噪点主杠杆（NRD 的优势在空间：
  W near dcr +24%、高通残差 −12%）⟹ 下一刀 = **P4 驱动量选择器**（`docs/denoiser_replay_plan.md`
  §5.5/§9.4）：`denoise_shape` 产生五个正交驱动量，选择器映射成每像素策略参数；不做「材质 × 子图」
  的笛卡尔积。先做驱动量预飞行（读回 `gbuffer_metalrough` / `rtgi_diffuse_spec` /
  `rtgi_denoise_guides0.z` / `rtgi_denoise_len`）。
- 判据：`tests/test_restir_gi.cppm`「P3 真 mvZ 与历史置信度源树契约」①–⑦；op27 数值锚
  （完美=1 / 阈值=0 / 反向=0 / 单调）；push 36B / pack 22 绑定 / temporal 14 绑定；图侧
  `rtgi_denoise_viewz` 的附件与边只在 `!external && splitTail`（含门关反向半边）。

### 6.1.0.25 P4a：湿面 spec 后置滤波（2026-11-19；**同日转出厂默认 true**；读数 → `/home/robin/program/p4/p4a/`）

- **交付默认**：2026-11-19 用户拍板，`restir / denoise_shape / denoise_split_tail / wet_spec_filter`
  四枚一起转 true（W4 臂）；legacy 尾回退 = 三枚 `--set` false。
- 形态 = 独立 pass `rtgi_wet_spec_filter`（不是 à-trous 第 4 轮）：读三轮 spec 输出 +
  `rtgi_wet_weight`，5×5、`lerp(center, filtered, wet)`；`wet=0` 原样透传。权重 =
  `denoiseWetSpecWeight(roughness, viewZ)` = roughness smoothstep(0.20,0.45) ×
  viewZ smoothstep(5,12)（欧氏距离；Bistro 标定，换资产重测）。
- 第 1 档（step 8、无距离门）否决：W wet mid/far 的 `dcr_rms` 掉 **43–48%**，远处发软。
- 第 2 档（step 4 + 距离门）：W wet near 块 std **−6.9%** / dcr **−5.4%**；mid −6.2% / −5.7%；
  far **0.0%**；非湿面 metal/wall/foliage/glass/wood/other **逐像素 0**，dry 仅 266 px
  （max 0.0035）；SP 全 0。**轻度降噪换轻度软化**，未到"一眼干净"；出厂 false，用户目检后决定。
- 远处 103 高光在第 2 档未被处理 ⟹ 下一步 = 全距离的火点抑制（中值/截尾），不是把空间滤波
  铺回远处。
- 逐位/锚：门关 `93be0118`、出厂 `20438743`；分通道档 wet=false 静态 W/SP 与 P2b 全件逐位；
  六道门禁绿。全文/接线/测试 → `docs/denoiser_replay_plan.md` §8.9。

### 6.1.0.26 P4b：全距离湿面火点抑制（2026-11-19；门默认关；读数 → `/home/robin/program/p4/p4b/`）

- 新门 `rtgi.denoise.wet_spec_firefly`（默认 false，蕴含 `wet_spec_filter`）。pack 的
  `rtgi_wet_weight.y` = roughness-only；pass 门开 = 5×5 step1 luma 中值 clamp（比值 4–8，全距离）
  + near/mid 截尾均值（25 丢 3+3）；门关 = 逐字 P4a。
- 读数：W (566,168) **103.312 → 0.0336**；三带 `#>4` 全零；near `dcr −6.4%` / 块 std −10.9%；
  mid/far 的大百分比大部分是 34 个尖峰被移除（F0 峰值 12/103 拉高全掩膜 rms）；非湿面
  metal/wall/foliage/wood/other/glass/emissive 逐格 0，dry 189 px（0.046%，max 136 字节）来自
  半分辨率块/边界传导。
- **默认 false**；下一步 = 单变量消融（只留中值 clamp）再决定默认。锚：默认 `d540764a`、门关
  `93be0118`；F0 与 P4a W4 归档逐位同。量具缺口 → 债-199。

### 6.1.0.27 P4c：远景湿面 partial 空间强度（2026-11-19；`wet_far_weight` 默认 0；读数 → `/home/robin/program/p4/p4c/`）

- 热载键 `wet_far_weight` [0,1]；`distW = max(nearW, farWeight·(1−sm(12,30,d)))`。实测 far floor
  在 d≤12 也等于 farWeight ⟹ 0.25 从 **9.72 m** 起、0.5 从 **8.50 m** 起；8.33 m 内逐格 0。
- W：far `dcr −12.1%/−23.2%`、`#>1` **94→74→18**、块 std −5.9%/−11.2%；mid `dcr −9.9%/−25.4%`、
  `#>1` 70→54→17；near **逐格 0**；`#>4` 三带全 0；103 仍 0.03。
- 非湿面 glass 69% / wood / dry 变化，权重式子解释；幅度小（dry max 0.0458）。SP 无事发生。
- **建议 0.25**；0.5 发软；下一刀动核（step/抽头数）。量具抖动 → 债-199。

### 6.1.0.28 P4d：湿面滤波的距离端点（2026-11-19；`wet_far_end` 默认 30；读数 → `/home/robin/program/p4/p4d/`）

- 热载键 `wet_far_end`（严格 >12，默认 30）；`distW = max(nearW, farWeight·(1−sm(12, farEnd, d)))`；
  shader 里写死的 30 收成形参。端点 = 覆盖距离，不动 d≤12；`wet_far_weight` = 高度；两枚正交。
- 用户机位 U：湿面 p10/p50/p67/p90 = 9.4/11.7/13.6/19.9 m，79.5% ≤16 m；E100 vs E30 只
  −0.4% 静态 mid / −2.0% yaw mid；40–60 m 权重 0→0.12。**不是 U 中景颗粒的出口**。
- W50（0.5+100）：yaw mid **−8.7%**（`>8` −16.2%）、mid dcr −2.2%、干面 128→226；近 8–12 m
  时域 +0.2%。0.5 只当试验档；下一刀核/时域。默认/门关锚不变；E30 与 P4c A25 逐位。

### 6.1.0.29 P5a pre-pass（2026-11-19，负；读数 → `/home/robin/program/p4/p4d/prepass/`）

- 公开 NRD 的 pre-pass（temporal 前空间复用）在自研尾的 pack 内试过；默认 0，净室。
- 输入 `rtgi_denoise_radiance` −7.5…−14.8%，时域后 −3.6…−11.4%，**交付 `rtgi_diffuse_full` 0**
  （+0.14…+0.34%）；判据① 0/4；反向未破线（湿带偏航 +2.69% 接近 3%）。
- 与 full-res 信号同形 ⟹ 交付颗粒在全分辨率几步；代码未保留（diff `p4/p4d/prepass/`）；
  下一刀 = full-res 核宽/remod/湿核。

### 6.1.0.30 P5b：全分辨率核/remod（2026-11-19，负；读数 → `/home/robin/program/p4/p4d/fullres_kernel/`）

- US05/US2（upsample σ ±一档）±2…−3%；**UNN（插值→最近）五区全涨 +3.2…+13.0%**；remod 关
  反向区动得更多（墙 −61.6/木 −79.4 vs 干石 −59.7/植被 −64.3，整图 ×12.6）⟹ 全分辨率几步
  不产生交付颗粒，插值是唯一轻微压制；σ 不是旋钮。
- 修正 6.1.0.29 / 债-200：颗粒在**半分辨率图**里；下一刀只剩输入侧钳制（能量 20–30×、
  min prob、RESTIR hitT）或全像素 anti-firefly，或结束。

### 6.1.0.31 P5c：输入钳制 + 全像素 anti-firefly（2026-11-19，负；读数 → `p4/p4d/input_clamp/`、`p4/p4d/firefly_all/`）

- 输入钳制 `weightSum`：I30 从未开火（本场景放大≈1，max |inc·ws|=9.32）；I20 交付 −0.3…−2.0%。
- 全像素 anti-firefly：AF0/AF1 干石 +1.4/植被 +0.1/墙木 0；湿带 +9.2 因旁路 P4a 作废；闭式
  ratio≥3 在 diffuse=0、spec 过背景可信 ≤0.09% ⟹ 交付颗粒是满场噪声地板，firefly 族无效。
- 五条独立干预交付面全平；灰蒙=C0 四档同电平，窗口 HDR surface 与 /shot SDR 分叉 → 债-201；
  下一刀只剩半分辨率尾自身或外部 NRD/停。
