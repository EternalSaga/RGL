# 参考资料 — HFTS / FTIZB / IZB（批 11.3）

## ReSTIR / Tambora 对比（2026-12-30 下载）

Tambora（GPLv3，commit `833a8b4`）ReSTIR 与降噪相关论文，仅作阅读参考：

| 文件 | 内容 |
|---|---|
| `restir_pt_enhanced_lin2026.pdf` | Lin, Kettunen, Wyman 2026, *ReSTIR PT Enhanced*（duplication map、footprint reconnection、reciprocal neighbors） |
| `stochastic_pairwise_mis_hedstrom2026.pdf` | Hedstrom et al. 2026, *Stochastic Pairwise MIS for Unbiased Large-Kernel Reuse in Real-Time*（Tambora `rt_shade` eq.11） |
| `compatibility_neighbor_junkins2026.pdf` | Junkins et al. 2026, *Compatibility-Guided Neighbor Selection for ReSTIR*（Tambora `rt_quads` eq.14-15） |
| `gris_restir_pt_lin2022.pdf` | Lin et al. 2022, *Generalized Resampled Importance Sampling: Foundations of ReSTIR* |
| `restir_di_bitterli2020.pdf` | Bitterli et al. 2020, 原始 ReSTIR DI |
| `restir_gi_ouyang2021.pdf` | Ouyang et al. 2021, ReSTIR GI |
| `svgf_schied2017.pdf` | Schied et al. 2017, SVGF |
| `reblur_gtc2020_slides.pdf` | NVIDIA ReBLUR / NRD GTC 2020 讲义（正式章节在 *Ray Tracing Gems II* ch.49，收费） |
| `oidn_readme.pdf` | Intel Open Image Denoise 2.5.1 官方文档（OIDN 无单独论文） |

md5（2026-12-30 抓取件）：

```
b1c1e3a5cccb48f3cbd90fd43fcc5157  compatibility_neighbor_junkins2026.pdf
9d228c79f14de2a3fc3a3fb9a7546d8c  gris_restir_pt_lin2022.pdf
6853baa75dc0a6bdcbebe88dcea0f4e6  oidn_readme.pdf
0581876a2001ce24fc9a0befc91fb448  reblur_gtc2020_slides.pdf
0dc8cb88d642766fd7e265bdb83c823e  restir_di_bitterli2020.pdf
e142d06200b167d2eacbdeb3d8b38d54  restir_gi_ouyang2021.pdf
401c7147aa45badb1eaa9b6807c8190f  restir_pt_enhanced_lin2026.pdf
ed8c08dc0d86dc79f0e3650664f181d2  stochastic_pairwise_mis_hedstrom2026.pdf
5f94e92b7a326552a0d5e70cbd884dc1  svgf_schied2017.pdf
```

## 上采样 / 时域重建（2026-12-30 下载）

XeSS / DLSS 公开讲座与两篇 2026 年时域重建论文（DLSS 5 不在此列）。仅作阅读参考：

| 文件 | 内容 |
|---|---|
| `dlss2_gtc2020_liu.pdf` | Edward (Shiqiu) Liu, NVIDIA GTC Digital 2020（S22698）, *DLSS 2.0 – Image Reconstruction for Real-time Rendering with Deep Learning*（81 页：为何游戏超分难、TAAU/邻域钳制/单帧超分的问题、DL 多帧重建、集成输入输出与开销） |
| `xess_gamedev2023_slides.pdf` | Intel GameDev 2023 讲座, *XeSS – High Quality Super Sampling from iGPU to dGPU*（38 页：XeSS 1.1 更新、管线位置、XMX vs DP4a 兼容 kernel、数据集/训练流程、API 集成） |
| `temporal_losses_stop_accumulation_2026.pdf` | Yu & Zhao (ELLIS / Univ. Oulu), 2026, *Frozen History: When Temporal Losses Stop Accumulation in Learned Real-Time Supersampling*（arXiv:2610.15752，27 页；时域 loss 与历史累积/重投影的关系，对债-103 含时域项 loss 直接相关） |
| `causal_diffusion_extreme_sr_games_2026.pdf` | Zhang, Kang, Groth, Jindal, Diolatzis, Sun (NYU + Intel), 2026, *Causal Diffusion for Extreme Super-Resolution in Interactive Games*（arXiv:2611.26963，11 页；G-buffer 条件 + 历史缓存的因果扩散 transformer，120p→960p 8×） |

md5（2026-12-30 抓取件）：

```
d5562a52bca6bac82b0922ce421f765e  dlss2_gtc2020_liu.pdf
4083745d2d791183b4f0d42024bfc6d3  xess_gamedev2023_slides.pdf
e8316e4179dff6e371a70c40fe970dde  temporal_losses_stop_accumulation_2026.pdf
4d95db15abfb650c20c57c9457f787cf  causal_diffusion_extreme_sr_games_2026.pdf
```

重新下载命令（2026-12-30 实测有效）：

```bash
UA="Mozilla/5.0 (X11; Linux x86_64; rv:140.0) Gecko/20100101 Firefox/140.0"
curl -sL -A "$UA" -o dlss2_gtc2020_liu.pdf \
  "https://developer.download.nvidia.com/video/gputechconf/gtc/2020/presentations/s22698-dlss-image-reconstruction-for-real-time-rendering-with-deep-learning.pdf"
curl -sL -A "$UA" -o xess_gamedev2023_slides.pdf \
  "https://game.intel.com/wp-content/uploads/2024/02/GameDev2023_XeSS_v1.pdf"
curl -sL -A "$UA" -o temporal_losses_stop_accumulation_2026.pdf \
  "https://arxiv.org/pdf/2610.15752"
curl -sL -A "$UA" -o causal_diffusion_extreme_sr_games_2026.pdf \
  "https://arxiv.org/pdf/2611.26963"
```

## 索引（按推荐阅读顺序）

| # | 文件 | 文献 | 定位与看点 |
|---|---|---|---|
| 1 | `IZB-2004-TR0409-Johnson-Mark-Burns-shadowmapping.pdf` | Johnson/Mark/Burns TR-04-09 (UT Austin, 2004) | IZB 算法本源（期刊版 TOG 24(4) 2005 的前身，内容同源）。链表 A-buffer 数据结构定义 |
| 2 | `FTIZB-2015-I3D-cameraReady.pdf` | Wyman/Hoetzlein/Lefohn, I3D 2015（Best Paper） | **最重要**——六 pass 流水线、伪代码、优化收益表（计划 §1.2/§4.2 的出处）。1c–1e 实现按它 |
| 3 | `FTIZB-2016-TVCG-extended.pdf` | 同系统期刊扩展版 (TVCG 2016) | 数据布局细节：节点预分配、地址即像素索引（izb 节点内存布局照这版） |
| 4 | `HFTS-2016-SIGGRAPH-talk.pdf` | Story & Wyman, SIGGRAPH 2016 Talks | The Division 实装：IZB 硬影↔PCSS 远场混合、per-pixel occluder distance 过渡（阶段 3 HFTS 混合的依据） |
| 5 | `Tokuyoshi-2018-Conservative-Z-Prepass.pdf` | Tokuyoshi & Mizokuchi, SIGGRAPH 2018 Posters (Square Enix) | 性能最大单项：保守 shadow map 预剔除全影节点（12.4→2.12 ms，约 6×）；「texel 全覆盖」判定 = 四角重心坐标（阶段 2 排期第一） |
| 6 | `Tokuyoshi-2018-poster.pdf` + `Tokuyoshi-2018-supplemental.pdf` | 同上（poster + 补充实验） | supplemental 有额外数据点，正文放不下才看 |
| 7 | `AliasFreeHardShadows-Hybrid-EG09.pdf` | Wyman & Steed, Eurographics 2009 | HFTS/FTIZB 的思想前身（混合光栅管线出无走样硬影）；软件保守光栅的早期路线——**fallback 参考** |

## 未下载项（原因备案）

- **IZB 2005 期刊版**（ACM TOG 24(4), doi:10.1145/1095878.1095889）：ACM DL 收费墙；
  内容与 #1 技术报告同源（报告版还更详细），不必追。
- **Hasselgren/Akenine-Möller 保守光栅原文**：原始形态是 GPU Gems 2 第 18 章
  （gpugems.com 免费在线全文）；软件保守光栅 fallback 真触发时再存文本。
- **NVIDIA ShadowWorks**：闭源无 PDF；结论已在计划 §2（不可抄）。
- **izb-on / Godot proposal**：弃坑/关闭的 GitHub 仓库，无正文价值，git 历史考古可查。

## 重新下载命令（2026-10-01 实测有效；cwyman.org 需浏览器 UA）

```bash
UA="Mozilla/5.0 (X11; Linux x86_64; rv:140.0) Gecko/20100101 Firefox/140.0"
curl -sL -A "$UA" -o FTIZB-2015-I3D-cameraReady.pdf \
  "https://research.nvidia.com/sites/default/files/pubs/2015-02_Frustum-Traced-Raster-Shadows/ftizb_cameraReady.pdf"
curl -sL -A "$UA" -o FTIZB-2016-TVCG-extended.pdf https://cwyman.org/papers/tvcg16_ftizbExtended.pdf
curl -sL -A "$UA" -o HFTS-2016-SIGGRAPH-talk.pdf  https://cwyman.org/abstracts/sig2016_hfts.pdf
curl -sL -A "$UA" -o IZB-2004-TR0409-Johnson-Mark-Burns-shadowmapping.pdf \
  "https://www.cs.utexas.edu/ftp/techreports/tr04-09.pdf"   # 注意小写 tr04-09
curl -sL -A "$UA" -o Tokuyoshi-2018-Conservative-Z-Prepass.pdf \
  "https://www.jp.square-enix.com/tech/library/pdf/Conservative%20Z-Prepass%20for%20Frustum-Traced%20Irregular%20Z-Buffers.pdf"
# 同目录还有 "…(poster).pdf" 与 "…(supplemental).pdf" 两变体
curl -sL -A "$UA" -o AliasFreeHardShadows-Hybrid-EG09.pdf \
  "https://www.cs.cit.tum.de/fileadmin/w00cfj/cg/Research/Publications/2009/A_Hybrid_GPU_Rendering_Pipeline/eg_area09_shadows.pdf"
```

md5（2026-10-01 抓取件）：

```
a0bd84d8074c896242480ef81daf0e62  IZB-2004-TR0409-Johnson-Mark-Burns-shadowmapping.pdf
fe72e3b65cb180c3e9e372dbcf2487d9  FTIZB-2015-I3D-cameraReady.pdf
5fc9a4e75a549f194a8e0b8b4b4ff74c  FTIZB-2016-TVCG-extended.pdf
db8e282af48fea7c1d1cc18f7be0d777  HFTS-2016-SIGGRAPH-talk.pdf
3d068c537e63576d5519c5d287674021  Tokuyoshi-2018-Conservative-Z-Prepass.pdf
2d6e611f7f7feac47e75a1fe92d24ed5  Tokuyoshi-2018-poster.pdf
27fbb4c368797c43d9f577d59b4cdbc9  Tokuyoshi-2018-supplemental.pdf
5dcc06f3b183909661e90b933bcc707d  AliasFreeHardShadows-Hybrid-EG09.pdf
```
