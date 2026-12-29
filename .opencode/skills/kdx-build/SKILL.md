---
name: kdx-build
description: 构建、测试与门禁的命令路由——just 任务全表、测试分层（要不要 GPU）、just gates 六步与退出码陷阱、反射/lua stub 的必跑时机、pre-push 钩子、configs 副本语义。触发词：构建、编译、just、justfile、gates、门禁、build、config、测试分层、gpu 测试、test-all、pre-push、install-hooks、exit code、退出码、构建失败。
---

# 构建 / 测试 / 门禁

## 命令

```bash
just config [gcc|clang] [Debug|Release]   # 无独立构建目录，必须从仓库根
just build                                 # 增量；build-release / build-debug 一键配置+编译
just run                                   # CWD 自动是 build/kdx/
just reflect                               # 生成物是已提交产物；契约/schema/模板改动后必跑
just checks | doc-check | style-check [--strict]   # 只警告；--strict 时警告也算失败
just test                                  # tests/，无 GPU 无窗口，整轮 ~4s；**连跑两轮**比对用例数/断言数（断言被吞/漂移即红）
just test-all | test-gpu                   # 含 TEST_SUITE("gpu")；无设备 FAIL 不 SKIP
just tools-check                           # imgqa + selftest + meshlet_pack + lua-stub-check + rtgi 门判据自检
just gates                                 # 六步逐条取退出码
just smoke | just shot | just regress ...  # 运行/截图/回归 → kdx-verify
just cpu | just analytic | just imgqa ...  # 测量 → kdx-verify / kdx-diag
just install-hooks                         # 每台机器、每个 worktree 各装一次
```

## `just gates` 六步

build → test → tools-check → checks --strict → rtgi-gate-on 门开冒烟 → velocity-check。

- 每步分别取退出码。**别写 `just checks 2>&1 | grep 汇总` 判绿**：管道返回最后一段（grep）的
  状态，退出码被吞成 0，而「0 警告」那行有没有 ERROR 都会被打。
- 第四步存在的原因：imgqa 是 `EXCLUDE_FROM_ALL`，它的 selftest 一异常退出会连带其后测试不跑。
- 第五、六步需要真设备：三枚锚只覆盖「门关逐位不变」，门开路径只能靠冒烟；velocity-check
  是物体速度闭式包络门。

## 测试分层（边界 = 要不要 GPU / 窗口）

| 层 | 位置 | 设备 | 入口 |
|---|---|---|---|
| 单元 | `tests/`，纯函数/契约 | 0 | `just test` |
| 设备原语 | `tests/` 的 `TEST_SUITE("gpu")` | 要 | `just test-all` |
| 闭式解探针 | `tools/imgqa/` probe + `qa/configs/analytic/` | 要 | `just analytic` |
| 区域归因 | `tools/imgqa/`（不进 ALL） | 要 | `just imgqa selftest` |
| 进程级集成 | `qa/`（冻结配置 + 调用台账） | 要 | `tools/qa_scenes.py` |

- 本构建 doctest 的 `TEST_CASE` **只接受一个参数**（没有 tag 形态）；分流靠测试套件。
- `kdx_tests` 链全部四层库：`import kdxvk` 是编译期依赖，「要一个 VkDevice」才是运行期依赖。

## 构建期检查与副作用

- `reflection_check`（与编译并行）比对输入 SHA1，**输入变了即 FATAL**。临时改 shader 做变异后，
  要么 `just reflect`，要么把 `kdx/generated/reflection_manifest.txt` 一起还原。
- `source_checks` 依赖 kdx 编译完成（libclang 读半写 BMI 会崩，勿删该 `add_dependencies`）；
  只警告，规则参数唯一真相源 = `tools/checks/config.py`。
- 工具语言：要依赖的用 C++ + vcpkg；留 Python 的只准 stdlib-only。例外 = `tools/checks`
  （ctypes 用 clang 自带的 libclang，不走 vcpkg；不要为它再长第二套稳定 FFI）。

## 其它必知

- `tests/` 是 `EXCLUDE_FROM_ALL`，`just build` 不编它；变异/单跑要显式
  `cmake --build build --target kdx_tests`。
- build 端 configs = `copy_if_different`：只源更新才覆盖。调试别改副本，用 `just smoke` /
  `just shot`（走 `KDX_CONFIG_DIR`）。
- 改 FFI 注册点或 `tools/physics_script_api.hpp` → `just lua-stub`；CI/本地用
  `lua-stub-check` 逐字节比对（已在 tools-check 里）。
- 钩子没装 = 回归网只在有人记得敲 `just test` 时才存在。