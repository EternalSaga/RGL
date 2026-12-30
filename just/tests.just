# 分流靠 doctest 测试套件（TEST_SUITE("gpu")）；无设备时 GPU 用例直接 FAIL 不是 SKIP。
# 单元测试：默认只跑无设备子集（透传参数给 doctest：just test -- --test-case="*级联*" / -s）。
# 🔴 **连跑两轮并要求用例数/断言数相同**（`tools/test_repeat.py`）：断言被吞或条数随调度漂移
# 时只跑一轮看不出来（实测 2026-12-29：同一二进制 426754…428129）。整轮 ~4 s，翻倍可忽略。
test *ARGS="":
    @cmake --build {{ BUILD }} --target kdx_tests && python3 {{ WORKSPACE }}/tools/test_repeat.py --binary {{ TESTS_BIN }} --runs 2 -- --test-suite-exclude=gpu {{ ARGS }}

# 全部单元测试（含 gpu 套件：真设备 + VK_LAYER_KHRONOS_validation）
test-all *ARGS="":
    @cmake --build {{ BUILD }} --target kdx_tests && {{ TESTS_BIN }} {{ ARGS }}

# 只跑设备级用例（TEST_SUITE("gpu")；改帧捕获/附件回读/格式编码后用）
test-gpu *ARGS="":
    @cmake --build {{ BUILD }} --target kdx_tests && {{ TESTS_BIN }} --test-suite=gpu {{ ARGS }}

# 用法：just mutation | -- --list | -- --only M6 --repeat 3 | -- --baseline；边界 → tools/mutation/README.md
# 变异工装：改一处 C++ → 只重编插件 TU → 秒级出红断言（不进 gates）
mutation *ARGS="":
    @cmake --build {{ BUILD }} --target kdx_mutation kdx_mutation_taa
    @python "{{ WORKSPACE }}/tools/mutation/mutate.py" --build-dir "{{ BUILD }}" {{ ARGS }}

# 分层测试覆盖量具（只出数不裁决；口径 → tools/checks/coverage_layers.py）
coverage *ARGS="":
    @python "{{ WORKSPACE }}/tools/checks/coverage_layers.py" {{ ARGS }}

# 重新生成 Lua FFI stub（改了 FFI 注册点或 tools/*_script_api.hpp 之后）
lua-stub:
    @python "{{ WORKSPACE }}/tools/lua_stub.py"

# 重新生成并逐字节比对 Lua stub（进 tools-check = 进 gates）
lua-stub-check:
    @python "{{ WORKSPACE }}/tools/lua_stub.py" --check

# 重新生成 Lua 图 plan 的绑定/词表/stub（改了 tools/lua_graph_plan_api.hpp 或图词表之后）
lua-graph-api:
    @python "{{ WORKSPACE }}/tools/lua_graph_api.py"

# 重新生成并逐字节比对 + 注解/数据档 lint（进 tools-check = 进 gates）
lua-graph-api-check:
    @python "{{ WORKSPACE }}/tools/lua_graph_api.py" --check

# 重新生成 Lua 角色表 C++ 生成物（改了 kdx/lua_roles.lua 之后）
lua-roles:
    @python "{{ WORKSPACE }}/tools/lua_roles.py"

# 角色表生成物逐字节对账（进 tools-check = 进 gates）
lua-roles-check:
    @python "{{ WORKSPACE }}/tools/lua_roles.py" --check
