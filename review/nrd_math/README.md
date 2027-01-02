# NRD shape 去噪尾数学审查 —— 复现工装

本目录是 `docs/nrd_shape_math_review.md` 的数值验证工装（一次性审查产物，不是仓库工具链的一部分；
已在 `.git/info/exclude` 本地排除）。

## 环境

- venv 在本 worktree 根：`.venv/`（Python 3.14，numpy 2.5.5 / scipy 1.18.1）。
- 重建：`python3 -m venv .venv && .venv/bin/pip install numpy scipy`

## 脚本与输出

| 脚本 | 审查项 | 输出 |
|---|---|---|
| `e1_temporal_accumulator.py` | F1 帽限累积=EMA；F2 支撑折减方向/连续性 | `out/e1.txt` |
| `e2_variance_chain.py` | F3 方差双重计数；F4 递归破坏矩对；F5 σ_l 刻度；fp16 地板；阶跃瞬态 | `out/e2.txt` |
| `e3_brdf_physics.py` | F11 方差分摊；F6 spec 视角依赖；F9 法向门角宽度；注释算术；YCoCg | `out/e3.txt` |
| `e4_spatial_kernel.py` | F8 上采样奇偶；F10 两种深度口径；亮度门有效抽头 | `out/e4.txt` |
| `e8_clamp_demod.py` | F7 clamp-to-fast；F12 hitDist；F6 demod 残留 | `out/e5.txt` |

全部固定随机种子，逐位可复现。运行：

```bash
.venv/bin/python review/nrd_math/e1_temporal_accumulator.py
# 其余同形；输出同时写到 stdout 与 out/*.txt
```

## 口径

- 所有"产品式"均逐字摘自 `kdx/shaders/*.slang`（引用行号见主报告），脚本里重写为标量/2D 递推。
- 材质参数取 Bistro 标定（干石 r=0.737、湿面 r=0.322、F0=0.04），出处见主报告。
- 投影参数取 Bistro 实际（标准 Z、near≈5 m、far≈246 m，`kdx/frame/ecs/ecs_impl.cppm`）。
- 未跑 GPU；与实测读数的对照是"闭式预测 vs 文档已记录读数"的方向性核对，不是新测量。
