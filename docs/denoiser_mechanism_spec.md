# 去噪尾机制规格（clean-room：只来自公开论文，不含 NRD 代码）

> 状态：**现行**（2026-11-15）。本文是给**实现 worker** 的唯一算法输入。
> 🔴 **来源纪律**：本文全部算法来自公开论文/讲义（SVGF、A-SVGF、ReLAX、ReBLUR、Salvi 方差裁剪、
> TRMV），用我们自己的记号重述。**实现 worker 不许打开 `third_party/nrd`、NRD-Sample、任何
> fork/port/mirror、deepwiki 的 NRD 页、或 paraphrase NRD 代码的博客**。本文不贴任何 NRD 代码。
> 论文出处见文末。读数台账在 `docs/nrd_shape_plan.md`，路线在 `docs/denoiser_completion_plan.md`。

## 0. 选定的指标与"不许跷跷板"的验收

**主指标 = 湿面（wetground 机位）GI 链尾的 32×32 块 std（max 与 p99）**——它量"低频色块/斑块"，
正是用户说的水膜地面色块，也是 legacy 尾与自研尾都有的病。用 P0 的 `.bin` 统计脚本算
（`/tmp/opencode/p0_raw/analyze.py` 的块 std 口径），机位 wetground、绝对帧锚、静态参考腿。

**成对守卫列（任何一列变差 = 跷跷板 = 回退）**：
- 火点：p99.9（不许升）；
- 细节：DCR（`§6.1.0.12` 的面内中频带保留度，不许降 = 不许靠变糊换干净）；
- 滞后：`rtgi-dolly` 的 `lag/signal`（不许升）；
- 门洞机位的块 std / 逐帧残差（不许升）。

**为什么选块 std 而不是 Δ(a)/Δ(b)**：D0 已证 Δ(a)/Δ(b) 是"全帧均值亮度差"，对色块不敏感
（`§6.1.0.13`）。块 std 直接量"成片偏移"，与色块同轴。

## 1. 诊断：我们的尾和公开设计的三个结构差

对照 SVGF（S1）/ ReLAX（S8/S9/S10）/ ReBLUR（S8），我们的自研尾缺的不是参数，是**结构**：

1. **没有递归（recurrence）**。SVGF 明确：**à-trous 第 0 轮的输出 = 下一帧的颜色历史**
   （S1 §4.3）。我们的 temporal 读的历史是 *temporal 自己的输出*（`rtgi_nrd_accum`），
   à-trous 的空间滤波结果**每帧被丢掉**。后果：要压噪就必须每帧把空间核开大 → 糊 + 低频斑块。
   这正是"核形/半径/轮数怎么调都跷跷板"的根因（`§6.1.0.9/9b/10`）。
2. **矩方差在 ReSTIR 输入上不可靠**。S11/S9：ReSTIR 的时空复用使样本**相关**，
   `σ² = m2 − m1²` 这类矩估计**系统性失真**。⟹ 我们 A/A′/F 三刀修方差来源全部失败是**设计性**的，
   不是调参没调对。**停止在方差来源上打补丁。**
3. **clamp 放错了环**。ReBLUR 明确**不在 temporal accumulation 里做方差裁剪**（S8 §49.5.2：
   pre-blur 不够干净、高局部方差使宽 clamp 失效）；裁剪放在 history-fix 与独立的 stabilization。
   ReLAX 的招牌是 **clamp-to-fast-history**（S8 §49.1）：慢历史向快历史的统计量裁剪。
   我们把 5×5 YCoCg 邻域盒放在累积环里，每帧把历史钳进"当前邻域"的盒 → 邻居色度互相耦合 → 色块。

## 2. 第一刀（本规格只授权这一刀）：递归历史

**改一件事**：temporal 的**颜色历史**改读"上一帧 à-trous 第 0 轮输出"，而不是"上一帧 temporal 输出"。
**其余全部不动**：矩历史仍读未滤波的 `accum2`（SVGF 的矩历史就是未滤波积分矩，S1 §4.3）；
à-trous 核形/半径/轮数/权重不动；AABB 盒不动（它现在钳的是"已经空间滤过"的干净历史，更合理）；
alpha / n / disocclusion 不动。

**为什么这能破跷跷板**：空间滤波的结果进入历史后，等效空间支撑随帧数累积，
**同样的降噪量可以用更小的每帧空间足迹**达到 → 糊与低频斑块下降，而滞后由 alpha/disocclusion 决定、不变。
第一刀**保持核不变**，预期"块 std 降、DCR 不降、lag 不升"。若成立，第二刀才允许缩核。

**接线要求**（实现 worker 自行落地，但必须满足）：
- 新增/复用一枚半分辨率 `rgba16f` 持久附件，存 à-trous 第 0 轮输出，跨帧 ping-pong，换代判据与现有
  三张历史同生同死（任一代变都重置）。
- temporal 的 `g_history`（颜色）绑到它；`g_history2`（矩）仍绑 `accum2`；`g_historyLen` 不变。
- à-trous 第 0 轮把输出写进该附件（同时它仍是第 1 轮的输入）。
- 天空/无效格写 0，与现有历史同口径。
- **判据**：源树锚钉"颜色历史 = 第 0 轮输出、矩历史 = 未滤波 accum2"两条；设备探针验证
  "递归开/关"两档在静态首帧逐位相同（首帧无历史）、长跑后递归档块 std 更低。

**验收**：§0 的主指标 + 全部守卫列同批读；任何守卫变差 = 回退。出厂锚不动（`nrd_shape` 默认 false）。

> **实测结论（2026-11-15 第一刀；全列读数与四条变异 → `docs/nrd_shape_plan.md` §6.1.0.14。
> patch 已按本节的判据回退，落盘 `/tmp/opencode/rec_hist/recursive_history.patch`）**：
> 机制**在场且很有效**——湿面静态腿 `rtgi_diffuse_full` 的 32×32 块 std p99 在 64 帧 0.742→0.564、
> 256 帧 **0.769→0.193（0.25×）**，火点 p99.9 0.30×，推拉逐帧差 / 空间噪声 / 削顶 / 门洞块 std /
> 逐帧残差全列变好，三枚逐位锚与 legacy 尾不动；"递归开/关两档在无历史帧逐位相同"由设备探针
> （绝对帧锚 `/shotburst`）兑现。**但本文那句「滞后由 alpha/disocclusion 决定、不变」实测为假**：
> `lag/signal` 湿面 +9.0%、门洞 +26.9%；面内中频带 DCR −9.9%（`keep_temporal` 0.984→0.718
> ⟹ 时域环自己开始抹中频细节）。两条预登记守卫同时变差 ⟹ 回退。
> **推论**：递归没有消掉跷跷板，只是把它从「每帧空间核 vs 噪声」挪到「跨帧支撑 vs 滞后 + 中频细节」。
> 所以 §3 的第二刀（缩核）**不许**在没回答"要不要为递归改守卫口径"之前立项——本文预期的
> "同样降噪量可以用更小的每帧空间足迹"是**没测过**的（本刀按本文要求保持核不变）。
> 另记一条接线纪律：颜色历史换来源会把 `.a` = viewZ 那条通道契约**推到 à-trous 身上**；漏掉它时
> 递归退化得比不改还差一个量级（块 std max 6.36→60.7），且与"机制不成立"在画面上同形
> ⟹ 这类刀法的变异必须带上"通道没人兑现"这一条。

## 3. 后续机制（只排队，不授权实现）

- **第二刀**：递归成立后缩 à-trous 核（半径/轮数），用 DCR 守细节。
- **第三刀**：clamp-to-fast-history（ReLAX）：加一条短帽快历史，慢历史向快历史 mean±γσ 裁剪，
  把邻域盒从累积环里移出去。治滞后/鬼影。
- **第四刀**：重投影改"逐 tap 一致性加权的 2×2 双线性 + 3×3 回退"（SVGF S1 §4.1），替最近邻取格。
- **不做**：方差来源再调（§1.2 已证设计性失败）；specular 分离（用户暂不管 RTGI/高光）。

## 4. 论文出处（实现 worker 不需要读，主 agent 已读）

- S1 SVGF, Schied et al., HPG 2017, doi:10.1145/3105762.3105770（递归历史 §4.3；矩 §4.2；权重 §4.4）。
- S2 A-SVGF, Schied et al., PACMCGIT 2018, doi:10.1145/3233301（自适应 α）。
- S8 ReBLUR, Zhdan, Ray Tracing Gems II ch.49（不在 TA 里 clamp；pre-blur；线性权重）。
- S9 RTXDI rearchitecting, Wyman & Panteleev, HPG 2021（ReLAX 改进点；ReSTIR 噪声形态）。
- S10 SIGGRAPH 2023 ReSTIR course, Cyberpunk 集成（ReSTIR 可省 pre-blur、更保守历史/核）。
- S11 Decorrelating ReSTIR via MCMC, Sawhney et al. 2022（矩方差在相关输入上失真）。
- S7 Salvi, An Excursion in Temporal Supersampling, GDC 2016（mean±γσ 方差裁剪）。
-  clean-room 综述（pmndrs/denoiser `sources/reblur.md`、`sources/svgf-relax.md`，只读公开论文写成）。
