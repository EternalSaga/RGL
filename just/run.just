# 检查运行产物：二进制 + configs/log_level.json + generated_shaders 缺一即报错
check-run-ready:
    @python "{{ WORKSPACE }}/tools/run_engine.py" --check

# 运行引擎（CWD = build/rgl，绝对路径启动，退出码透传；驱动/配置注入 → tools/run_engine.py）
run:
    @python "{{ WORKSPACE }}/tools/run_engine.py"

# 程序化场景窗口（qa/configs/proc_scene；不碰仓库 configs/，默认场景与截图锚不变）
run-procedural:
    @python "{{ WORKSPACE }}/tools/run_engine.py" --config-dir qa/configs/proc_scene

# wx CellMap 编辑器：默认 qa/configs/mesh_cell；可传配置目录，例如
#   just wx-editor /home/robin/program/goldensun_assets/village_fantasy/preview_config
wx-editor config="qa/configs/mesh_cell":
    @python "{{ WORKSPACE }}/tools/run_engine.py" --config-dir {{ config }} --wx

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
