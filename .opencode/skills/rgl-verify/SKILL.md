---
name: rgl-verify
description: 运行 Knodax 程序做 headless 冒烟、RPC /shot 截图多模态读图、截图回归比对、imgqa 区域归因判据。触发词：运行、冒烟、just smoke、just shot、截图、验证渲染、回归、headless、RPC、/shot、--gbuf、RGL_CONFIG_DIR、配置副本、认设备/哪台机器、G-buffer 直读、图像判据、归属/可见性/影响域、闭式解预测、黑面/没画还是没着色。也适用于排查 "Log config file not found" 等启动问题。
---

# 运行 / 截图 / 回归

## 运行环境

- **CWD = `build/rgl/`**：按相对路径读 `configs/` 与 `generated_shaders/*.spv`，别的目录报
  "Log config file not found"。
- 配置字段读 `configs/*.lua` 本体（唯一真相源）：`runtime.lua`（headless / 尺寸 / `render_scale` /
  `aa` 三态）· `diagnostics.lua`（诊断门默认关；`rpc` + `rpc_port` 在这）· `render_graph.lua`
  （空表 = 内建 deferred；出现 `attachments`/`passes` = 自定义；`variant` 键已删，写它 = 启动报错）·
  `camera.lua` · `scene.lua` · `sim.lua`（时间参数唯一来源：fixed_hz / max_sub_steps /
   frame_delta_clamp_seconds，三键必填）。仅驱动级 env 由 `just run-*` 注入。
- build 端 configs = `copy_if_different`（只源更新才覆盖）。调试**别改副本**，用 `just smoke` /
  `just shot`（走 `RGL_CONFIG_DIR`，跑完无残留）；要复原 → `cp configs/*.lua build/rgl/configs/`。

## 冒烟 / 截图

```bash
just smoke                                # headless 一帧 + errors/warnings + 设备现场
just smoke --aa taa                       # off|taa|fsr；--ssr / --sync 同族
just shot --name foo --size 1600x900      # → build/rgl/screenshots/foo.png
just shot --name gbuf3 --gbuf 3           # G-buffer 直读（0 = albedo）
just smoke --set 'diagnostics:picking=true'   # 任意键注入；字符串值必须带引号
```

- `--set` 用**裸文件名前缀**（`shadow` 不是 `shadow.lua`）；不带前缀 = `runtime.lua`。
- `--from-build` 以 `build/rgl/` 的配置副本为基准（默认基准 = 仓库 `configs/`）；它**不豁免**
  陈旧产物检查。`--allow-stale` 才允许旧 SPV/旧二进制出图，并在日志留痕。
- `--sync`（= `VK_LAYER_VALIDATE_SYNC=1`）开 VVL 同步验证；hazard 以 `[error]` 落日志 ⟹
  直接计入 errors。坑与阳性锚点 → `docs/检查机制.md` 的「运行期冒烟闸门」。
- **出图只有 RPC `POST /shot` 一条路**；`/shot` 的回读录在 imgui 之前 ⟹ **截 UI 必须外部截图**。
- wx 编辑器 UI 截图例外：用 `RGL_WX_UI_SHOT` / `just wx-ui-shot`（无头 KWin virtual，自截 wx 顶层控件）；
  引擎画面仍走 `/shot`，二者可按 `ui_frame.json` 的视口矩形合成。
- 工具表达不了的配置（机位、场景构成）：改**仓库** `configs/` 后 `just build` 再跑。

## 截图回归

`just regress ab|floor|burst|selftest`（`tools/regress.py`）。

- 判定算子 = **SSIM ≥ 标定档**，逐位哈希只作旁证；**档不许现调**；**不存 golden**，判定跑在
  同会话双构建（`ab`）上。
- **红了先量地板**：`floor` 量同构建两跑的差；`SSIM < 地板` = 本批引入。「差异 ⊆ 地板」是
  **带警告的放行**，不是豁免清单——工具要同时说「本臂分辨不出这个量级」并点名 `--start-frame`。
- **位比必须 `--start-frame` 钉帧号**：拿 `--frames` 轮询时落帧随墙钟变，量的其实不是同一帧。
- **锚复现要连跑两次**：一次孤立异常不足以判定「代码被污染」。
- **时域项**（TAA / 跨帧累积 / 噪声）单帧比不出来 → `burst` 测相邻帧差；静止 + 无随机 pass 时
  逐帧差**必须恰为 0**。
- SSIM/PSNR **不许当画质判据**（说不出哪块错、错在亮度还是几何）；只许当变化检测（`imgqa ssim`）。

## 并行红线

- **帧率 / present timing / stage → 单实例串行**；起跑前 `pgrep -x rgl` 确认无残留。
- **像素 / 统计类（headless + 帧驱动）可并行**：唯一墙钟输入是 legacy `spin.speed * dt`；帧驱动门
  （`spin_frame_angle` / `camera.frame_yaw`）把角度变成帧号纯函数。跨进程**逐位**比对不许并行。
- **热身按帧数**（`advanceFrames(n)`），不按墙钟。
- **`regress ab` 会 `git stash -u`**：直到 `finally` 前，同一检出的任何并发改动都会消失。
  判据 = `git stash list` 出现 `regress-baseline-*`；**别用 `pgrep -f regress.py`**（匹配到自身）。

## 材质定位

**加法闪色**：改 emissive（加法）再截图差分，**不要改 baseColor**（乘法：暗面变化小于阈值会整体
漏判）。比较用**同材质内的比值**，跨图全局百分位不可比。

## imgqa（区域归因，排查渲染问题的默认起手）

判据的区域**来自几何**：objectID 反解可见 piece，闭式解（GGX+ACES+sRGB 独立第二实现）逐面预测，
失败信息点名「哪个 piece 的哪簇像素不对」。

- 子命令与默认值单一真相源 = `imgqa -h` / `imgqa args <cmd>`；常用 `selftest` / `attribution` /
  `faces` / `switch` / `probe` / `check` / `refuse` / `note`。
- 三条约束：只在可见集上求值；统计在线性域、比较在观测域；每次真实调用 `note` 回填事后真相。
- 判据一律 advisory；凭据 = 容差理由 + guard 出处。**读反模式必须连 `stillOpen` 一起读**。
- `--out` 按 build 目录解析，不是 CWD；跨目录写表给绝对路径。

## 时域判据的前置

**因果泄漏恒等式**：开关关掉后，附件/掩码说「这里没影响」的像素上，两张交付图必须**逐位相同**
（前提 `--start-frame`）。它不需要区域定义，还顺带证明「该附件是交付差的唯一来源」。

先问「这个量在当前配置下到底会不会变」：AO 的 hash 只吃像素坐标、shader 无帧号输入 ⟹ 静态机位
连拍量不到时域信息，正确量具是**亚像素机位位移**。

## 阴影验收

开关对拍 + 基线稳定 + D1 小，三者合起来仍会骗人。额外两条：机位对必须含「同 position 纯转向」；
必须含「远离相机、跨多级」的取景。定位优先级 = **三色哨兵 > 数值日志 > 推导**；两个「本该不同」
的量恒等 = 其中一个分支从未生效。