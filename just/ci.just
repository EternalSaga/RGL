# 透传参数 → tools/checks/main.py --help（--only style|doc / --strict / --max-gap N 等）
# 源码检查统一入口（样式 + Doxygen；--strict 时警告也算失败）
checks *ARGS="":
    @python "{{ CHECKS_MAIN }}" --build-dir "{{ BUILD }}" {{ ARGS }}
    @python "{{ WORKSPACE }}/tools/checks/restir_spec_checks.py"
    @python "{{ WORKSPACE }}/tools/checks/cleanroom_gate.py"

# Doxygen 注释检查（= checks --only doc，兼容旧调用位）
doc-check *ARGS="":
    @python "{{ CHECKS_MAIN }}" --build-dir "{{ BUILD }}" --only doc {{ ARGS }}

# 文件/函数结构检查（= checks --only style，兼容旧调用位）
style-check *ARGS="":
    @python "{{ CHECKS_MAIN }}" --build-dir "{{ BUILD }}" --only style {{ ARGS }}

# 这些目标 EXCLUDE_FROM_ALL，编译失败会一直躺着；所以必须进 gates（债-133）
# 工具层自检（编 imgqa + selftest + meshlet_pack + lua stub 对账 + rtgi 门判据自检）
tools-check:
    @cmake --build {{ BUILD }} --target imgqa
    @{{ IMGQA_BIN }} selftest
    @python tools/gt_static_ref.py selftest
    @python tools/gt_dynamic_seq.py selftest
    @python tools/pyscene_materials_selftest.py
    @cmake --build {{ BUILD }} --target meshlet_pack
    @just lua-stub-check
    @just lua-graph-api-check
    @just lua-roles-check
    @python tools/rtgi_gate_on.py --selftest

# 工具层全套：tools-check + 非严格 checks（改完 tools/ 用这条；收尾验收用 just gates）
build-tools:
    just tools-check
    just checks

# 已存在的钩子绝不静默覆盖；FORCE=1 接管并另存 pre-push.local。钩子里只有 just test
# 安装 pre-push 钩子（每台机器 / 每个 worktree 一次）
install-hooks *ARGS="":
    @python "{{ WORKSPACE }}/tools/hooks/install_hooks.py" {{ ARGS }}

# 当命令跑一遍 pre-push（不 push）：验收与日常自检
pre-push:
    @python "{{ WORKSPACE }}/tools/hooks/pre-push" --no-stdin origin local-dryrun

# 物体速度闭式包络门（债-35②/债-212；前置 = just build 成功）
velocity-check:
    @python "{{ WORKSPACE }}/tools/run_engine.py" --check
    @python tools/velocity_check.py

# 逐位锚只 WARN + 落盘（2026-11-17 裁决；债-196），其余日志判据硬判；判据表 → tools/rtgi_gate_on.py
# 门开冒烟 + GT 全链路判据（gates 第五步；要真设备）
rtgi-gate-on:
    @python "{{ WORKSPACE }}/tools/rtgi_gate_on.py"

# Stage 6（债-242）OFF 训练残留机器判据：OFF 编译器/契约 .so 的 strings/nm 训练残留必须双 0
# （ON 侧 libkdxsub_training.so 作阳性锚，防工具失效/空扫描面假绿）。不进 gates 六步
# （Stage 7 验收单独跑并记账）；无 OFF 构建目录时按 just config 同款参数 configure 后构建两目标。
training-off-check:
    @off="{{ WORKSPACE }}/build-training-off"; \
    if [ ! -f "$off/build.ninja" ]; then \
      python "{{ WORKSPACE }}/tools/configure.py" --build-dir "$off" --define KDX_TRAINING=OFF \
        --define CMAKE_BUILD_RPATH_USE_ORIGIN=ON || exit 1; \
    fi; \
    cmake --build "$off" --target kdxsub_graph_compiler kdxsub_graph_contracts --parallel "{{ NPROC }}" || exit 1; \
    anchor=""; \
    if [ -d "{{ BUILD }}/kdx" ]; then anchor="--on-build-dir {{ BUILD }}"; fi; \
    python "{{ WORKSPACE }}/tools/training_off_residual_check.py" --off-build-dir "$off" $anchor
