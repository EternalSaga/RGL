# CellMap doc 序列化/解析/校验/apply 的离线测量（P3 读数）：可传真实 data 目录，
# 另固定跑 1500² 平滑/最坏交替合成图。口径 → tools/cell_map_bench/main.cpp 头注。
cell-map-bench *ARGS="":
    @cmake --build {{ BUILD }} --target cell_map_bench
    @{{ BUILD }}/tools/cell_map_bench {{ ARGS }}

# 区域来自几何：objectID 反解可见 piece / 闭式解逐面预测 vs 观测亮度簇 / 开关影响域
# imgqa：区域归因的图像判据工具箱（子命令真相源 = imgqa -h）
imgqa *ARGS="":
    @cmake --build {{ BUILD }} --target imgqa && {{ IMGQA_BIN }} {{ ARGS }}

# rtgi-hits：逐像素闭式对拍（要真设备，默认 proc_scene）
rtgi-hits *ARGS="":
    @cmake --build {{ BUILD }} --target imgqa && {{ IMGQA_BIN }} rtgi-hits {{ ARGS }}

# rtgi-grid：世界空间 SH9 探针网格闭式对拍（要真设备，起三次引擎）
rtgi-grid *ARGS="":
    @cmake --build {{ BUILD }} --target imgqa && {{ IMGQA_BIN }} rtgi-grid {{ ARGS }}

# 闭式解探针：预测像素值并与实机渲染逐字节对拍（不需要基线图像）
analytic:
    @cmake --build {{ BUILD }} --target imgqa kdx && {{ IMGQA_BIN }} probe

# ssr_rig 闭式反射靶：生成场景 + 出图（判据本体 = just ssr-check）
ssr-target:
    @python tools/qa_scenes.py --out {{ BUILD }}/kdx/models --only ssr_rig
    @python tools/qa_scenes.py --out {{ BUILD }}/kdx/models --only ssr_rig_empty
    @python tools/smoke.py shot --config-base qa/configs/ssr_rig --name ssr_rig

# SSR 闭式靶判据：凸包内必须变亮（阳性锚点），凸包外逐位不变（因果泄漏恒等式）
ssr-check:
    @python tools/ssr_hull_check.py

# RPC 回包与 schema 实机对拍（要真设备 + 起引擎，不进 gates；逐端点交互式检查）
rpc-live:
    @cmake --build {{ BUILD }} --target kdx
    @python tools/rpc_endpoints_live.py

# 动态能力探针矩阵读数（要真设备 + 多轮扫描，不进 gates；读 add 列前先读输出的 caveat）
decorate-matrix:
    @cmake --build {{ BUILD }} --target kdx
    @python tools/decorate_matrix.py

# 细节（--aa / --from-build / --allow-stale / --sync / --set）→ tools/smoke.py --help 与 docs/检查机制.md
# agent 冒烟（headless 一帧 + errors 计数；配置铺到 build/kdx/.smoke/，不碰 configs 副本）
smoke *ARGS="":
    @python tools/smoke.py smoke {{ ARGS }}

# agent 截图（RPC /shot 出图；--name/--size/--gbuf 等透传）
shot *ARGS="":
    @python tools/smoke.py shot {{ ARGS }}

# 画面基线（外景 GI / 室内 DI / 外景纯光栅 / 室内纯光栅）：定义与锚 → docs/画面基线.md
baseline-ext:
    @python tools/smoke.py shot --name baseline1_ext_gi --start-frame 64 --set 'playground:profile="anchor_ext"'
baseline-int:
    @python tools/smoke.py shot --name baseline2_int_di --start-frame 64 --set 'playground:profile="anchor_int"'
baseline-raster-ext:
    @python tools/smoke.py shot --name baseline3_raster_ext --start-frame 64 --set 'playground:profile="raster_ext"'
baseline-raster-int:
    @python tools/smoke.py shot --name baseline4_raster_int --start-frame 64 --set 'playground:profile="raster_int"'
baseline: baseline-ext baseline-int baseline-raster-ext baseline-raster-int

# 口径 → tools/regress.py docstring；逐位哈希只作旁证；时域档必须 --start-frame
# 截图回归：判定 = SSIM ≥ 标定档（子命令 selftest/floor/ab/burst/raw）
regress *ARGS="":
    @python tools/regress.py {{ ARGS }}

# 静态参考 GT（dev-only，docs/上采样可微训练_规范.md 阶段 1A）：aa=off + 抖动开
# 连拍 N 帧 scene_hdr（线性 HDR，tonemap 前）→ 逐像素浮点均值 + N vs 2N 收敛读数。
# 产物 build/gt_dataset/（不入 git）；口径/正反锚/子命令 → tools/gt_static_ref.py docstring
gt-static-ref *ARGS="":
    @python tools/gt_static_ref.py generate {{ ARGS }}

# 动态配对序列（dev-only，阶段 1B）：双进程状态对齐 + 冻结状态 N 帧 jitter GT 均值；
# LR 输入 = ao_applied/depth/velocity + jitter/曝光/定值 frameTimeDelta；产物
# build/gt_dataset/<name>/（不入 git）；子命令 generate / validate / selftest →
# tools/gt_dynamic_seq.py docstring
gt-dynamic-seq *ARGS="":
    @python tools/gt_dynamic_seq.py {{ ARGS }}

# 债-199 第二半的显式入口（等价 just regress raw，只是不用记子命令名）
regress-raw *ARGS="":
    @python tools/regress.py raw {{ ARGS }}

# VFX P2 截图回归锚（docs/粒子特效_plan.md §5）：火球命中 f36 / 冰锥喷发 f21。
# 判定 = 同构建地板（SSIM ≥ 标定档）+ 钳位自检；不存 golden（工具口径），跨构建对比用
# `just regress ab --ref <sha> --config-base qa/configs/vfx_demo --start-frame N`。
# 触发 = KDX_VFX_PROBE 环境变量（P1 QA 探针，kdx/app/render_features/main_vfx.cppm；P3 由 play_script 取代）。
regress-vfx *ARGS="":
    @KDX_VFX_PROBE=fireball python tools/regress.py floor --config-base qa/configs/vfx_demo --start-frame 36 --runs 2 {{ ARGS }}
    @KDX_VFX_PROBE=ice_spike python tools/regress.py floor --config-base qa/configs/vfx_demo --start-frame 21 --runs 2 {{ ARGS }}

# 债-175 验收线量具（辐照度域）：三带增益对照表；口径 → tools/rtgi_band_threshold.py
band-threshold *ARGS="":
    @python tools/rtgi_band_threshold.py {{ ARGS }}

# 单实例串行、读数绑机器 + 绑 VVL 档；臂表 → tools/cpu_baseline.py --list-arms
# CPU 分布账重测（债-02/20/30）
cpu *ARGS="":
    @python tools/cpu_baseline.py {{ ARGS }}

# FSR 输入契约探针（自家 shader 实现；要真设备 + VVL；EXCLUDE_FROM_ALL，复用现成 build/ 配置）：
# 4 条契约（速度场 scale/分母/符号、jitter 符号/分母/previous、深度最近方向、真实 D32_SFLOAT
# 深度格式）+ VVL 0 unexpected + 两跑确定性 + 脚本反锚/shader 变异验红（tools/fsr_own_contract_check.py）。
# vendor 原探针对照 = `just fsr-smoke-vendor`。
fsr-smoke:
    @cmake --build {{ BUILD }} --target fsr_own_contract --parallel {{ NPROC }}
    @python3 tools/fsr_own_contract_check.py

# vendor 契约探针（最小设备 + 单 pass 冒烟；要真设备 + VVL）；对照口径，不取代自家 `just fsr-smoke`
fsr-smoke-vendor:
    @cmake --build {{ BUILD }} --target fsr_smoke --parallel {{ NPROC }}
    {{ BUILD }}/third_party/fsr/fsr_smoke

# FSR 合成靶实验台（参数要各自加引号：just fsr-lab "--size" "1280x720" "--target" "delta"）
fsr-lab *ARGS="":
    @cmake --build {{ BUILD }} --target fsr_lab --parallel {{ NPROC }}
    {{ BUILD }}/third_party/fsr/fsr_lab {{ ARGS }}

# FSR 逐 pass oracle 对拍（阶段 2）：所有 Vulkan 设备 × 四套场景 dump → imgqa 按档判 + 反向锚。
# 产物 build/fsr_oracle/<device>/<scenario>/run{1,2}/（不入库）；不进 gates（要真设备 + VVL）。
fsr-oracle:
    @cmake --build {{ BUILD }} --target fsr_oracle imgqa --parallel {{ NPROC }}
    @python tools/fsr_oracle_check.py

# 阶段 3 切片 A：dev-only 能力覆盖采「vendor fp32 非 LUT」参考表（三设备各一份）。
# 产物 build/fsr_oracle_fp32/（不入库）；不进 gates（要真设备 + VVL）。
fsr-oracle-fp32:
    @cmake --build {{ BUILD }} --target fsr_oracle imgqa --parallel {{ NPROC }}
    @python tools/fsr_oracle_check.py --caps fp32-nonlut --out build/fsr_oracle_fp32 --no-aux

# 阶段 3 切片 1：自家上采样 A0 结构面对拍（dev-only 夹具 fsr_own_dump + imgqa --structure-only）。
# 产物 build/fsr_oracle_own/spatial_static/（占位 raw 标 UNVERIFIED）；不进 gates（dev-only 对拍）。
fsr-own-oracle:
    @cmake --build {{ BUILD }} --target fsr_own_dump imgqa --parallel {{ NPROC }}
    @python tools/fsr_own_oracle_check.py

# 阶段 3 小步 E：自家 GPU oracle 夹具（自家 8 pass SPV + 自家常量/清值/相位）采集 +
# 与 build/fsr_oracle_fp32 对应设备/场景 A0+A1 对拍 + 两跑确定性 + 反向锚。
# 产物 build/fsr_oracle_own_gpu/<device>/<scenario>/run{1,2}/（不入库）；不进 gates（要真设备）。
fsr-own-oracle-gpu:
    @cmake --build {{ BUILD }} --target fsr_own_oracle imgqa --parallel {{ NPROC }}
    @python tools/fsr_own_gpu_check.py

# 阶段 3 小步 L：自家 fp16 部署排列（dev-only：同一 8 源 `-DKDX_UPSCALE_FP16` 编 8 枚 SPV 到
# build/fsr_oracle_fp16_shaders/，不污染生产 generated_shaders/manifest；只 accumulate_sharpen
# 的 history 重投影采样走 half，对齐 vendor `_16bit` 实际 half 点）+ 自家 fp32 vs 自家 fp16
# 三设备/5 场景对拍（差异/ maxULP/SSIM/NaN/两跑确定性）+ 与 vendor fp16 非 LUT 对照读数。
# 产物 build/fsr_oracle_own_gpu_fp16/ + build/fsr_oracle_own_fp16_aux/（不入库）；不进 gates。
fsr-own-fp16-check:
    @cmake --build {{ BUILD }} --target fsr_own_oracle imgqa --parallel {{ NPROC }}
    @python3 tools/fsr_own_fp16_check.py

# 阶段 3 小步 I（可微层 dev-only 验收，离线可跑、不进 gates）：8 pass 连续数学 `bwd_diff`
# 反向入口编 SPIR-V（SLANG_FLAGS 从 shader_recipes.tsv #COMMON 单源读）+ CPU 解析梯度 vs
# f64 参考中心差分对拍（tools/fsr_own_grad/）+ 坏梯度/函数篡改反锚 + 常驻 Slang 跨模块
# bwd_diff bug 探针（按当前 slangc 版本断言；亦可单独跑 slang-bwd-diff-probe）。
# 产物 build/fsr_own_grad/。
upscale-grad-check:
    @python tools/upscale_grad_check.py

# 数学视图阶段 2（dev-only 敏感度/归因报告验收，不进 gates）：真 GPU 夹具 → /readback → imgqa sensitivity-report
# + 结构性零清单/正反锚/两跑确定性；产物 build/training_fixture_sensitivity/。
sensitivity-check:
    @python3 tools/training_sensitivity_check.py

# Slang 跨模块 `bwd_diff` bug 探针（dev-only，stdlib-only，不进 gates）：复用
# tools/upstream/slang_bwd_diff_repro/ 三模块最小复现 + 薄包装阳性对照；
# 2026.16 期望 BUG_PRESENT（裸 repro 不报 bug 即红）、2026.22.1+ 期望 FIXED 并提醒可移除薄包装。
# 产物 build/upstream_slang_bwd_diff/<version>_<case>/ + probe_summary.json。
slang-bwd-diff-probe *ARGS="":
    @python3 tools/slang_bwd_diff_probe.py {{ ARGS }}
