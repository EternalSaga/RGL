# 检查运行产物：二进制 + configs/log_level.json + generated_shaders 缺一即报错
check-run-ready:
    @python "{{ WORKSPACE }}/tools/run_engine.py" --check

# 统一运行入口：shader_playground（默认/profile 在 configs/playground.lua）；预设子入口 just playground bistro-out|bistro-inner|bistro-night（独立 Lua 配置目录 qa/configs/bistro_*）
playground *ARGS="":
    @python "{{ WORKSPACE }}/tools/run_engine.py" {{ ARGS }}

# `just run` 是 `just playground` 的别名（不再有第二条启动语义）
alias run := playground

# 程序化场景窗口（qa/configs/proc_scene；不碰仓库 configs/，默认场景与截图锚不变）
run-procedural:
    @python "{{ WORKSPACE }}/tools/run_engine.py" --config-dir qa/configs/proc_scene

# wx 编辑器 / 项目大厅：无参数 = 项目大厅（不设 RGL_CONFIG_DIR）；可传项目目录直接打开，例如
#   just wx-editor qa/configs/village_exterior
wx-editor config="":
    @python "{{ WORKSPACE }}/tools/run_engine.py" {{ if config != "" { "--config-dir " + config } else { "" } }} --wx

# wx 编辑器 UI 自动截图（无头 KWin virtual 合成器，不碰真实桌面）：
#   just wx-ui-shot                          # 项目大厅
#   just wx-ui-shot qa/configs/mesh_cell      # 直接打开项目
# 产物 = build/rgl/screenshots/wx_ui/*.png + ui_frame.json（视口矩形/scale，供合成引擎 /shot）
wx-ui-shot config="":
    @python "{{ WORKSPACE }}/tools/wx_ui_shot.py" {{ if config != "" { config } else { "" } }}

# 物理演示窗口（qa/configs/proc_physics）；改 rgl/data/scripts/physics_demo.lua 下一帧生效
run-physics:
    @python "{{ WORKSPACE }}/tools/run_engine.py" --config-dir qa/configs/proc_physics

# 换机参数与 ICD 组合 → docs/机器档案/README.md；provider 编号用 RGL_DGPU_PROVIDER 覆盖
# Linux 核显运行（只暴露 radeon ICD；评分器默认会挑分高的 dGPU）
run-igpu:
    @python "{{ WORKSPACE }}/tools/run_engine.py" --driver radeon

# Linux 独显运行（NVIDIA prime offload；只暴露 nvidia ICD）
run-dgpu:
    @python "{{ WORKSPACE }}/tools/run_engine.py" --driver nvidia

# Linux Intel dGPU 运行（只暴露 intel ICD；要求 Mesa ≥26.2）
run-intel:
    @python "{{ WORKSPACE }}/tools/run_engine.py" --driver intel

# NVIDIA WSI Layer 冒烟（先 just wsi-layer；仅 Linux）
smoke-dgpu-wsi *ARGS="":
    @python "{{ WORKSPACE }}/tools/nvidia_wsi.py" smoke {{ ARGS }}

# NVIDIA WSI Layer 截图（先 just wsi-layer；仅 Linux）
shot-dgpu-wsi *ARGS="":
    @python "{{ WORKSPACE }}/tools/nvidia_wsi.py" shot {{ ARGS }}
