# Knodax Engine

**Knodax Engine**（Cnodax，κνώδαξ）——轴销，一个点辐射出来多个子系统。现代 Vulkan 渲染与游戏引擎探索项目。目标是**最小核心运行时 + 插拔子系统**（渲染内核、
物理插拔、脚本插拔、音频可选插件；专属编辑器经进程内协议驱动无状态内核；RPC 只作 QA/调试面）。
核心代码在 `kdx/`（代码前缀 kdx）。

**愿景（2026-12-18 复原）**：所做的一切，都是为了让在**核心运行时**上，能根据游戏特性，
方便地产出第一个、第二个、第三个**专属游戏类型编辑器**。核心运行时随游戏交付，掌控控制权、
帧与时间、场景生命周期并加载/跳过各子系统（渲染只是其中一个）；编辑器只服务特定游戏类别甚至
特定游戏；编辑器产出的 doc、配置、玩法/物理 Lua 脚本、渲染图扩展、资产 sidecar 也随包交付。
架构图与目录职责 → `docs/架构.md`；编辑器/运行时边界 → `docs/编辑器运行时边界与API.md`；编辑器通用设计（项目/文档/操作原语/分层） → `docs/编辑器通用设计.md`。

## 项目哲学（切分形态的裁决依据）

四条，冲突时按序号让位。能写成机器判据的必须写成判据；写不出的当场开债，不许只留注释。
真正的对手不是「缺规则」，是**看起来已完工的半吊子**。

1. **单一来源不承重，「访问路径消费它」才承重。** 反射算得出偏移、`static_assert` 也在，
   只要访问路径吃的是抄下来的 `108u`，那份反射产物就只是**一份写得很好的副本**。
2. **人不算偏移。** C++ ↔ shader 的布局只由反射生成物承载：契约 struct 住可 import 的
   `.slang` → schema 登记 → 两侧吃生成物。闸门 = `check_shader_deps.py` 的 R5/R6/R7。
   ⚠ 调用点用位置聚合初始化时生成物失去保护（债-118）⟹ 跨侧 struct 一律指定初始化。
3. **谁申请不等于谁执行。** 渲染图只收模块的声明并做校验；barrier 与真实布局仍由模块自己
   产生——否则 `layoutDrift` 那类检查会永远通过。
4. **让错的编不过 > 让错的被看见。** 穷尽 switch 不写 `default`；布局断言由生成物自带
   （期望值不抄生成物）；注释与 code review 是最后手段，不是防线。

## 给大模型

- 主 agent 审代码 / 数学推导 / 归因 / 测试边界；子 agent 执行。同机同命令的落盘读数直接采信，
  不重跑 → `kdx-subagent-review`。只读调研交 `researcher`，实现交 `worker`。
- **验收门控判据 = 更正确，不是不变**：旧锚只用于防退化；产生更正确画面/结果时单独 A/B 记录并更新锚点，
  不为保旧图拒绝正确性改动（见 `docs/渲染共享底座_plan.md` 顶部验收口径）。
- **「按下葫芦浮起瓢」是换路径的信号**：同一类症状换位置出现时停手，回标准答案/根因测量，
  别继续扫参数（先把读数落盘，再归因；近期读数 → `docs/近期实测数据.md`，历史读数 → `git:docs/还债实测数据.md`）。
- 命中触发词先读对应 skill；高频入口：设计取舍/拍板前 → `kdx-decide` · 改渲染 → `kdx-verify` · 加渲染特性 → `kdx-render-feature` ·
  写测试 → `kdx-test-discipline` · 建模块 → `kdx-new-module` · 抄参考实现 → `kdx-copy-homework` ·
  构建/门禁 → `kdx-build`。

## 开工必知

- **开工先看 `docs/架构.md` 的架构图**：先认准任务在核心运行时 / 哪个子系统 / 编辑器 / 数据与打包哪一圈，
  再进对应目录（目录职责表同文 §2）。模块清单唯一真相源 = `kdx/CMakeLists.txt` 各层清单。
- **CWD = `build/kdx/`**；从仓库根构建：`just config` → `just build`；交付前 `just gates`
  （六步逐条取退出码；别用 `| grep` 判绿，管道会把失败吞成 0）。
- 改 shader 契约 / schema / 模板 → `just reflect` 并提交生成物；改渲染 → `just regress`。
  命令全表、测试分层、门禁细节 → skill `kdx-build`。
- 性能数字**绑机器**（三台轮换）：开工先 `hostname`，读 `docs/机器档案/` 对应档案，跨机先复测再比较。
- RPC 调试门默认关，`rpc_port = 8788`（只绑 127.0.0.1）；起跑前 `pgrep -cx kdx`。

## 代码约束

- 所有 C++ 符号在 `namespace Knodax`；新代码一律 C++20 modules（`.cppm`）；`.cppm` 用
  `import kdxstd;` / `import kdxvk;` 取 STL 与 Vulkan，缺名补 `kdxstd.cppm` / `kdxvk.cppm` 的
  `export using`，**不在文件里加头**。优先 C++23 `std::ranges`。
- 扩展名 / Doxygen / 函数长度 / 分层方向 → `source_checks` 点名到文件:行号，AGENTS 不抄。
  可测逻辑必须住进库（`kdxbase` 无设备依赖）。ECS 五条 → `docs/架构.md §ECS 五条规范`；
  `rules_ecs.py` 只判其中可静态化的部分。
- 工具：要依赖的一律 C++ + vcpkg；留在 Python 的只准 stdlib-only（用户拍板）。**例外 =
  `tools/checks` 用 clang 自带的 libclang（ctypes，不走 vcpkg）**；别再在 Python 里长第二套
  稳定 FFI，真需要就另立 C++ 工具。
- **CreateInfo 的 `pApplicationInfo` / `pNext` 引用必须是类成员**；长生命周期 GPU 资源不得是
  `main()` 局部量——悬空与 UAF 编译器都不报。
- **自己写的代码永远一起编译，不设计 C API / ABI**（内部子系统只走 C++ 模块与接口，不加
  `extern "C"` 稳定壳）；唯一要单独过问的是跨 shared library 的多线程、生命周期与内存归属。
  来由与已有插件边界的范围 → `docs/编辑器运行时边界与API.md` §1.2。
- 目录职责与架构图 = `docs/架构.md`；模块清单 = `kdx/CMakeLists.txt`；装配/启动顺序 =
  同文件 `docs/架构.md §main 启动流`；实现细节以各 `.cppm` 头注释为准。

## 其他文档

- 台账 / 读数：`docs/还债总账.md`（唯一台账）· `docs/近期实测数据.md` · `docs/cpu_perf_plan.md`
- 机制索引：`docs/技术概念.md`（按职责分到 vulkan概念 / 架构 / 检查机制 / 构建 / 调试通道）；
  动 indirect 前读 `docs/mdi_plan.md`；动 compute 或扩渲染图前读 `docs/compute_调研.md`。
- 本地 `Vulkan-Docs` 克隆：spec 只作语义依据，结构体字段以系统头为准。
- 新知识写哪 → `kdx-doc-placement`；读到过期内容 → `kdx-doc-stale`（就地改，代码为准）。
