# tests/ — Knodax 单元测试层（批 12.1 基建 / 12.2c 边界随四库分层 / 12.2d 链接面 = 全部四层）
#
# ## 定位与边界
#
# 本目录放**两层用例，按 doctest 测试套件分流（不是 tag、不是链接面）**：
# - 无设备子集（默认 `just test`）：纯函数数学、字节布局契约、配置解析、资产解析、
#   渲染图编译校验——无 GPU、无窗口、毫秒级。历史上代价最高的一批 bug（阴影级联
#   5a-3→5a-9 整条链、反射 stride 静默错位、矩阵/平面约定混用、glTF 越界读）——
#   **全部可在毫秒级离线复现**。
# - 设备原语层（`TEST_SUITE("gpu")`，`just test-all` / `just test-gpu` 显式跑）：
#   后端回读原语 golden——要真设备 + VVL，无设备机器上**必须 FAIL 不 SKIP**
#   （静默跳过 = 假绿）。
#
# 本构建 doctest 2.5.3 的 `TEST_CASE` 宏只接受一个参数（tag 形态不存在），套件过滤是
# 一等公民：`just test` = `--test-suite-exclude=gpu`。
#
# 需要 GPU 的图像/场景级回归不在这里：那条线走 qa/（外部 harness 起 kdx 进程 +
# RPC 驱动 + OpenCV 量化），现状机制描述见 AGENTS.md §测试体系。
#
# ## 复用方式：链全部四层，不重编（批 12.2d 起）
#
# 被测模块来自**引擎四库**（kdxbase / kdxgfx / kdxscene / kdxframe，kdx/CMakeLists.txt
# 定义），即**与引擎同一次编译产物**——不是"把源码再编一份"。这一点是硬要求：
# 重编会引入两份可能漂移的构建配置（GLM 深度宏、编译选项），而本项目已经吃过
# "同源漂移"的亏（git:调试历史 2026-09-08 跨日 ±1LSB 条目）。链接面 = 全部
# 四层，理由（"import kdxvk" 是编译期依赖 ≠ "需要 VkDevice" 是运行期依赖）见下方
# 链接注释。
#
# ## 边界由库边界直接保证（批 12.2c 起不再靠"闭包判据 + 排除清单"）
#
# 引擎分四库（kdxbase / kdxgfx / kdxscene / kdxframe），依赖只向下。**kdxbase 的 import
# 闭包不含 kdxvk / VmaRaii / QueueFamilyManager**——这条性质由库边界保证，是逐条
# import 边在真实依赖图上验证过的（74 模块 / 442 边，零逆向边、库级无环）。
# 测试层的划分判据只有一个：**这段逻辑需不需要一个 VkDevice 才能跑**。需要 →
# `TEST_SUITE("gpu")` 或 qa/；不需要 → 进本目录无设备子集（不必属于 kdxbase：
# render_graph / state_kit 都 import kdxvk 却一个设备都不碰，见下方链接注释）。
#
# 头文件约定：doctest 是第三方头，走 GMF include（见各测试文件顶部）。

find_package(doctest CONFIG REQUIRED)
# 设备级用例（[gpu] tag）要真设备：Vulkan / VMA / SDL3 / imgui 的 find_package
# 在这里补一遍（kdx/CMakeLists.txt 里的那些在它自己作用域，不传递到兄弟目录）。
find_package(Vulkan REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
find_package(SDL3 CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)  # test_burst_protocol 的入参类型（kdxbase 里 PRIVATE 链接，不传递到测试）

# ─── 编译器自身崩溃的重试包装（只包测试 target）───────────────────────────────
# 症状：**未打补丁的** clang 22.1.8 编译若干 `tests/test_*.cppm` 时**非确定性**崩在 LLVM
# 优化器构造调用图处（`llvm::LazyCallGraph::visitReferences`，exit 135/139）——同一份输入、
# 同一串 flag，重跑就过。观测过的 TU 不止一个（test_render_origin / test_taa_cross_frame
# / test_root_transform_absolute），而引擎 `kdx` 用 -j8 构建从不崩。
# 上游同签名 issue = **llvm/llvm-project#170099**（clang: crash in
# LazyCallGraph::visitReferences (using modules)），其修复 PR #186752 于 2026-03-16
# 合入主干。本机旧的 binpkg build 2 不含（实测：上游最小复现 20/20 必崩）；
# 2026-11-12 安装 binhost 的 build 3（user patch）后已 20/20 通过、全量测试 TU 两轮
# 0 重试（读数 → git:docs/还债实测数据.md §6）。本 launcher 因此保留给**未打补丁的机器**；
# build 3 上它空转。删不删是跨机策略，不是本机构建需要。
#
# 为什么这条缝在这里、为什么形态是"按崩溃签名重试"而不是别的：
#   · 降优化只改概率、压不到 0（实测真实 TU：-O2 崩 3/12、-O1 崩 4/12、-O2 -fno-inline 崩
#     4/12、-O2 -Xclang -disable-llvm-optzns 崩 1/12、-O0 崩 1/30；而上游最小复现连 -O0
#     也 6/6）⟹ 治不了本；代价却是**改测试 TU 自己的 codegen**——本仓大量断言是逐位/ULP
#     比较、期望值有一部分在测试 TU 里现算，换优化级别会换 `-ffp-contract` 的合并行为，
#     等于为了躲编译器去动判据的地基。不做。
#   · 限并发（-j1）与本问题无关：崩的那次机器上没有并发构建（引擎 .pcm 最后写入比
#     崩溃早 5 分钟，输入完全静止），而固定输入 8-way 并发跑 18 次一次不崩 ⟹ 并发既非
#     必要条件也非充分条件。（"主 agent 报 -j1 也崩"与此一致；-j1 我本次没单独测。）
#   · 重试**一个字节都不改 codegen**，语义与引擎完全一致；风险只在"什么算编译器崩了"
#     判不准 → 会掩盖真错误。故判据写死在包装脚本里：命中 clang 崩溃横幅才重试，
#     真编译错误/`-Werror` 一律**立刻**原样失败（一条都不多跑），重试用尽仍崩则以非零码
#     点名"这是确定性崩溃，需就地改写法或补 clang 补丁"。判据与代价的完整推导见脚本头注释，
#     读数表与复现/验收命令 → docs/技术概念.md §测试构建的编译器崩溃重试。
# 作用域：`CMAKE_CXX_COMPILER_LAUNCHER` 是本目录变量 ⟹ 只有下面两个 target
# （kdx_test_support / kdx_tests）经过包装，引擎四库与 kdx 可执行不受影响。
# Windows 不启用（Ninja + clang-cl 下 .sh 不可用；该崩溃目前只在 linux/llvm-22 实测到）。
set(KDX_CLANG_CRASH_RETRY "")
if(NOT CMAKE_HOST_WIN32)
    set(KDX_CLANG_CRASH_RETRY "${CMAKE_SOURCE_DIR}/tools/clang_crash_retry.sh")
    if(NOT EXISTS "${KDX_CLANG_CRASH_RETRY}")
        message(FATAL_ERROR
            "缺少编译器崩溃重试包装 ${KDX_CLANG_CRASH_RETRY}\n"
            "tests/ 的构建在未打补丁的 clang 上依赖它才能稳定通过（理由见本文件上方注释块）。"
            "不要靠删掉本段让 configure 变绿——那等于把'just test 能不能跑'交回运气。")
    endif()
    set(CMAKE_CXX_COMPILER_LAUNCHER "${KDX_CLANG_CRASH_RETRY}")
endif()

set(KDX_TEST_SOURCES
    test_main.cppm              # DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN + main()
    test_frame_time.cppm        # 确定性 T0/T1a：advanceFrame 单入口（正常 / 上限恰好 / 负增量夹 0 / 帧号 0 起单调连续）+ 显式 maxDeltaSeconds（0.1 与 0.05 两档）+ 阳性锚点先钉初值；四条变异红线（去掉上/下限 clamp、返回前自增帧号、硬编码 0.1）
    test_frame_perf.cppm        # frame_perf 高频性能测量源（纯 CPU）：空/reset 全 0 + 16ms→62.5 + 600 环形覆盖只留最近 + 1% low 阳性锚点（100 样本 99×10+1×100 / 600 混 6×94 / 150 样本 ceil=2）+ 99 样本反向 + 非法输入 + 时钟倒退基准不变；M1–M6 变异红线
    test_sim_config.cppm        # 确定性 T1a/T1b-1：configs/sim.lua 严格解析（四键必填 / 未知键 fail-fast / 类型错 / 三范围两端接受与越界拒绝 / mode 闭集合 / fixedStepSeconds 逐位 + 120Hz 派生）+ 阳性锚点先解析字段再派生；变异红线 M3（忽略未知键）/ 删范围检查 / 硬编码 1/60
    test_audio_config.cppm      # 独立音频配置 audio.lua 的严格解析（kdxbase，零设备）：合法档逐字段 + 缺省值（省略 enabled=true、spatial=false、volume=1）+ enabled=false 合法但仍校验 + 未知根/clip 键 + listener 只认 camera + 音量非负有限（负值/NaN）+ events/music 引用不存在 clip + 类型错与空串逐项点名；M1–M7 变异红线
    test_subsystem_manifest.cppm  # 受支持子系统完整清单 + subsystems.lua 子集校验（kdxbase，纯 CPU 零设备）：合法单条/多条保序/空表 + 未知名字/重复/非数组根/非表元素/未知键/缺 name/缺或空 config/非法相对路径/依赖缺失逐条拒绝 + requiresConfig 与依赖用自造 catalog + supportedSubsystems 不重不漏阳性锚点 + validateSubsystemHookIds 对账（合法全集/空集通过、重复/缺失/未知逐条点名拒绝）；M1–M13 变异红线见文件头
    test_subsystem_hooks.cppm      # 阶段 3a 子系统静态注册表源码树对账（纯 CPU 零设备）：manifest kSupported[] id 集合 == 子系统描述符 .id 集合（不重不漏、剥注释）+ main:subsystems kHooks[] 静态表恰好 4 个不重复 *SubsystemHooks() 调用且每个都有 export 定义 + 提取/对账纯函数合成源码正反阳性锚点
    test_subsystem_playground.cppm # 阶段 4a shader_playground 独立模块/共享库导出面（纯 CPU 零设备）：playgroundSubsystemHooks() id/回调集合 + startupProfile 缺 config 响亮失败/真 configs/playground.lua 投影 default profile（链接 kdxsub_playground，不重编源码）
    test_render_feature_hooks.cppm  # 阶段 3b 渲染特性/pass 节点体静态注册表覆盖对账（纯 CPU 零设备）：pass_vocabulary state ↔ builtinFeatureCatalog providesPasses/前缀 ↔ render_feature_body_map 的 hooked/legacy/exempt 覆盖（缺覆盖/未知 id/重复/交集/陈旧豁免逐条红）+ main:subsystems kRendererFeatureHooks[] 的 .featureId 集合 == hooked 清单（剥注释、对称差空）+ hi_z 前置顺序不变量 + 覆盖/提取/排序纯 helper 合成数据正反阳性锚点
    test_training_config.cppm    # 阶段 3B-2a dev-only training.lua 严格解析（kdxbase，纯 CPU）：合法基线 + 缺省值 + 未知键/类型错/负 frame_index/enabled=true 缺 dataset/非 l2 loss/角色错逐项点名；M1–M5 变异红线见文件头
    test_training_dataset.cppm   # 阶段 3B-2a/阶段 4 切片 1 gt-dynamic-seq-v1 GT 单帧/多帧窗口 + 四输入帧读取/校验（kdxbase，纯 CPU）：合法 manifest+KDXRAW01 往返 + schema 不符/帧越界/格式错/尺寸不符/容器损坏/非有限值/缺 manifest + 窗口往返/count=0/start 越界/窗口越界/uint32 溢出/窗内尺寸不一致 + 输入四键齐/格式/尺寸/相对路径/bytesPerPixel/manifest bytes/半精度解码/非有限逐项拒绝 + raw_image half↔float 全 65536 位模式对拍；M1–M14 变异红线见文件头
    test_training_split.cppm     # 阶段 4 切片 1 外置训练/留出列表 gt-split-v1（kdxbase，纯 CPU）：合法列表逐项归一化 + 查询正反锚 + 缺 schema/坏 schema/未知根键/缺列表/非数组/空数组/空串/非字符串/重复项（含归一化等价）/train-validation 重叠（含归一化等价）/绝对路径/越根 .. /缺文件/坏 JSON 逐项拒绝；M1–M11 变异红线见文件头
    test_training_graph.cppm     # 阶段 3B-2a 训练图特性 upscale.train（纯 CPU，真 LuaPlanProvider+assembleGraph）：catalog 双闸/provides/静态拒绝兜底 + 生产 plan 形状（只追加 loss 段、upload→loss→reduce 顺序/边/附件规格/hostWrite→computeRead 屏障）+ 交付图零训练节点 + 双闸拒绝 capabilityMissing/missingFeature + 删 loss pass 反锚 + 阶段 3B-2b-3 反向完备性图事实对账（trainingCompletenessMismatch：参数缓冲读者集合与注册表声明并集 / pass1–4 常数停边 / K=1 history detach 7 枚 / 可微输出消费路径 / dParams 字段可达）+ 反锚 11–17（纯值 desc + 真 Lua 变异）；M1–M7 变异红线见文件头
    test_training_math_view_catalog.cppm # Stage 4（债-242）训练自持视图目录扩展契约（纯 CPU，零设备）：训练扩展注册后 19 Image/6 Buffer + temporal 两态（14/19、3/6）+ 与 trainingImageAttachmentDescs 逐字段对账 + 名字全局唯一 56 + 门牌序保持（训练第一张 ViewSpecId 31 / Buffer 1026）+ training Buffer 字段/源码锚 + adjoint 全 nonDiff + 清理后恢复内建不可查；M1–M6 变异红线见文件头
    test_training_math_recipe.cppm # Stage 4（债-242）训练自持 recipe 目录扩展 + graph_compiler_recipe 契约（纯 CPU，零设备）：未注册空/注册后 5 recipe+24 边界+3 reduction/清理恢复空 + 门牌 1..5 顺序 + 逐项端口/归属/边界锚 + 编译器 5 条逆拓扑执行描述/反射 push 元数据正反锚；M1–M4 变异红线见文件头
    test_training_raw_readback.cppm # Stage 5（债-242）训练自持附件名与原始回读白名单末十四枚绑定（纯 CPU，零设备，ON 专属）：索引 20..33 与 training_graph_attachments 名字逐项对账 + 训练格式字节数 + pass 名常量与 training_pass_states 同值；M1–M3 变异红线见文件头
    test_training_compute_push_layout.cppm # Stage 6（债-242）训练 compute push 契约布局（纯 CPU，零设备，ON 专属）：14 枚 Training*Push 逐字段 sizeof/offsetof + 训练生成物 14 struct 数量锚（自基础 test_compute_push_layout 拆出）；M1–M3 变异红线见文件头
    test_training_compute_bindings.cppm # Stage 6（债-242）训练 compute binding 名→号表 + makeMappedCompute extraTables 查表正反锚（纯 CPU，零设备，ON 专属）：14 枚覆盖/升序 + 训练 shader 无 extra 报 unknown / 带 extra 解析成功 / 未知 binding 名与重复名点名；M1–M4 变异红线见文件头
    test_shader_manifest.cppm  # shader 编译配方清单 shader_manifest.tsv 纯解析（kdxbase，纯 CPU 零设备）：六阶段名称/解析 + 正例（各阶段/多 deps/flags 含空格/注释/空行/空 flags/空 deps）+ 列数错/stage 非法/空 output·source/duplicate output/空条目/deps 空段/行号累计逐条拒绝；M1–M11 变异红线见文件头
    test_playground_config.cppm  # shader_playground 配置 playground.lua 严格解析/装载（kdxbase，纯 CPU 零设备）：合法默认多 profile + anchor/rtgi_di 可选字段 + 缺省/必填（profile/profiles/scene_profile）+ 未知根键/profile 子键（含 capture_frame/hot_reload）+ 类型错/空串/引用不存在 profile + 仓库 configs/playground.lua 真实三 profile 解析 + 语法错/读文件失败带路径；M1–M11 变异红线见文件头
    test_config_copies.cppm     # QA 配置副本漂移守卫（kdxbase，纯 CPU 零设备）：qa/configs/bistro_inner/{runtime,shadow}.lua 与工厂 configs/ 同名文件逐字节一致；M1–M3 变异红线见文件头
    test_runtime_config_producers.cppm # 运行配置生产者解析与派生重算（kdxbase，纯 CPU 零设备）：parseAo/Gi/DiProducer 合法值原样与非法值点名 + refreshRuntimeDerivedFields 按 aa/rtgi.denoise_shape/gi_producer 重算 velocityField（哨兵先铺后翻）；M1–M4 变异红线见文件头
    test_vfx_descriptor.cppm    # VFX 运行时描述（kdxbase，纯 CPU 零设备）：完整导出产物逐字段 + 缺省落地（budget 2048 / end=duration / blend·soft 材质表）+ budget 边界与 burst 总和 + 各层未知键/非法枚举/交叉字段/曲线严格性/track 时间序逐条拒绝 + 错误消息点名路径 + 标量/vec4 曲线与四元数/yaw/轨迹采样闭式（端点夹取、clamp vs loop、最短弧）；M1–M7 变异红线（见文件头）
    test_vfx_plan.cppm          # VFX 图侧（P2 图形侧，纯 CPU 零设备）：生产 vfx_plan.lua 经真 LuaPlanProvider 落内建 deferred 图的形状 golden（五附件逐档 / 三 pass 逐字段 / 线性序 / consumer redirect / 可编译 / 幂等）+ 自定义 Lua 图兼容 + 拒绝面（缺消费者 missingAnchor / 缺 depth missingRole）+ 目录次序（vfx before bloom，错误序 orderConflict）+ 门映射 + buffer 字节契约；变异红线见文件头
    test_vfx_runtime.cppm       # VFX 时间轴运行时（kdxbase，纯 CPU 零设备）：真夹具装载 + 固定/变 dt 总发射对闭式 + burst 只发一次 + between/caster 变换列（减渲染原点）+ LUT 与采样器逐点一致 + 材质/形状/标志映射 + 槽位复用与世代递增 + 同输入同输出 + oneshot 回收 + loop 回卷 + 未知 id 点名 + 池耗尽显式拒绝 + P3-a 暂停/倍速/skip/事件发射/取消；M1–M11 变异红线（见文件头）
    test_vfx_preview.cppm       # 编辑器 VFX 预览纯值控制器（kdxgame，纯 CPU 零设备）：两格锚点换算闭式 + 越界格/空 id/坏 id 点名 + VfxPreviewSession 起/替换/停 与 fireball hit 闪光世界位置对账；M1–M4 变异红线
    test_game_events.cppm       # 中性语义事件队列（kdxbase，零设备）：带/不带位置事件逐字段与顺序 + drain 取走后清空不串帧 + 空名字/NaN/±inf 丢弃 + clear；G1–G5 变异红线
    test_audio_host.cppm        # 音频宿主（kdxaudio_host，不属于引擎七层）+ 假插件真 dlopen：相机→监听者闭式、mount 的 clips 编号/流式标志/音量、startMusic 循环 2D、update 事件→play 请求逐字段与队列清空/未映射忽略、缺插件/入口空/ABI 版本/结构大小/空函数表/创建失败/加载失败/播放失败；H1–H7 变异红线
    test_sim_clock.cppm         # 确定性 T1b-1：advanceSim 调度（deterministic 1 步/帧 + 步号 1..10 + 不碰累积器；realtime 逐字复刻累积器：60/120Hz、上限 1 vs 4 丢 5 vs 2、夹 0.01 vs 0.1、负/零 dt、u64 跨帧累加） + M1–M3 变异红线
    test_sim_control.cppm       # 确定性 T2a：会话控制纯逻辑 + advanceSim 消费（pause 0 步/dt=0/不动累积器；step(3) 排队逐帧 1 步；恢复清 pending；step+paused=false 互斥拒绝；step/speed 会话边界；deterministic 拒 speed!=1；空 edit 只读；realtime speed=2 步数与 dt 翻倍；speed<=0 不崩） + M1–M4 变异红线
    test_runtime_scene.cppm     # 运行期场景状态机（kdx/base/model/runtime_scene.cppm，纯 CPU）：初值阳性锚点 / spawn 字段往返 / pending·accepted 占用期第二条 submit 被拒 / generation 单次 +1 与重复 commit 无效 / 校验失败保留旧场景（active/generation 不动、只有 lastError 变）/ 无场景失败落 Failed / unload→load 次序与 generation 单调 / 越步调用一律无效 / GPU 失败 phase=Failed 不跳号；M1–M6 变异红线（见文件头）
    test_sim_schedule.cppm      # 确定性 T1b-2b：sim_schedule 环形缓冲（空快照/初始 total+mode 阳性锚点、连续 3 条逐字段、kCapacity+5 覆盖顺序首条第 6/末条第 517、dropped 交错累加、mode+total）+ M1–M5 变异红线
    test_sim_hash.cppm          # 确定性 T1b-2a：sim_hash 摘要（阳性锚点先回读 16 位小写 hex / 同状态同哈希；步号与三处 ctx 相位、Transform.absolute、灯 position/intensity 各自承重；不同插入序同哈希且先自证 view 序不同；空 registry 稳定；相机不进摘要）+ M1–M4 变异红线
    test_shadow_geometry.cppm   # 级联拟合球/切分/光空间盒/剔除（5a-3→5a-9 回归链）
    test_reflection_layout.cppm # 反射生成物字节布局契约
    test_cull_tables_layout.cppm # GPU cull 三张表元素契约（cull_tables 管线产物）：60/120/8 逐字段锚 + 旧三条 assert 的不变式接棒 + 总数与反向锚
    test_compute_push_layout.cppm # compute push 契约（compute-push 管线产物）：八枚逐字段布局 + 总数锚 + 反向锚
    test_compute_bindings.cppm    # B2-1″ compute binding 名→号 接口表：调用点七枚逐条阳性锚 + 反向 + 覆盖锚（9 枚）+ 三类报错可归因
    test_fragment_bindings.cppm   # 债-185 fragment binding 名→号 接口表：rtao 四条自有 + 三条 scene 段阳性锚（期望值 = shader 源码）+ 反向 + 覆盖锚 15 条 + compute/fragment 同 TU 不二义 + addRtaoEntry 源树对账（无手抄号）
    test_shader_variants.cppm     # shader 变体产物面：unlit 臂必须仍是 stub（体差，不是注释声称）+ 交付态特化不许留 `if(编译期布尔)` 的恒假分支（Slang 不折叠它）
    test_compute_hazard.cppm      # B2-2 compute hazard 机器派生 + 双源对账：判据四条各配反向 + 按类去重 + 🔴 人工半边↔反射互锁 + 数量锚 5 + 全产品面复算
    test_scene_config.cppm      # 四份配置解析契约
    test_scene_profile.cppm     # 场景档层（configs/scenes/<name>.lua）：合法档合并（太阳+点光/spin/entities/modelPath/camera）+ 无选择键逐位今天 + 未知键/灯类型/数量/机位反向 + 两来源冲突点名 + 缺文件点名路径 + 机位写 camera.lua 与写场景档的 Camera 全字段逐位等价
    test_light_orbit.cppm       # 点光按帧绕圈（在飞帧计划 §3.2 的激励源）：位置是帧号纯函数的三个锚 + 场景档 orbit 解析正反用例 + direction 仍被拒
    test_scene_sidecar_defaults.cppm  # 场景配置下沉批 1：sidecar `scene` 段 → SceneConfig 的**合并优先级**（全局显式标志 > sidecar 默认，四块各一条正反两例 + 🔴 只有 sh_band_gain 不算覆盖 + lights[0] 同步正反两例 + 多模型冲突点名两个文件 + enabled 三源派生 + 空 sources 门关）。规则本体 = kdx/base/config/scene_sidecar_defaults.cppm；判据分工：标志置位在 test_scene_config，sidecar 解析在 test_asset_profile
    test_physics.cppm           # 刚体物理世界（Jolt pimpl）：落体/堆叠/冲量扭矩/推塔/确定性/句柄生命周期；纯 CPU 无设备
    test_physics_input.cppm     # 物理输入翻译（physicsInputSystem，纯 CPU 零设备）：physics.* 的 pressed 边沿 → PhysicsActions 三标志 / held-only 不触发（反向半边，钉边沿不钉电平）/ 缺 InputActions 或 PhysicsActions 安全 no-op / 动作名不匹配不置位；P-M1–P-M4 变异红线
    test_physics_script.cppm    # 物理脚本 system 的入口契约：LuaFunction/State::call 装载与每帧调用 + 严格全局反向用例 + 入口表缺函数点名 + FFI 契约清单是注册表现量（context 不进脚本面）
    test_lua_graph_plan.cppm    # S1 spike：Lua 显式 typed builder 与手写 C++ plan 落图逐位等价（图/附件表摘要 + diff 三段 + compile）+ 两次求值确定性 + 未知 usage/锚点/语法错误/error() 行号 + 指令预算拦死循环
    test_render_graph_base_plan.cppm  # 阶段 3 P1：显式选路（preset/stylized 拒空表/缺档/旧数据表）+ builtin_deferred.lua 与 C++ oracle 逐字段（含 clear）等价 + base 失败结构化拒绝不回落 + 运行期特效组合/重编译/关回基线/坏选路保留旧图/preset 切换 + backprop 单开关（hash/输入接线/推断零训练）
    test_lua_config.cppm        # 2026-11-10 sol2→lua_cpp 迁移：`LuaValue` 的 nil / false / 类型不符 三态边界（false 是值不是缺键；非布尔一律 nullopt 不做 truthiness 转换）——全项目每枚可选键的「缺省回落」都踩在这个判据上，而它由 VM 语义决定，不由读取侧的 `if` 决定
    test_gpu_poison.cppm        # 债-140 H3 毒化实验的纯函数面：毒值恒非零 + 逐字节小端 + 尾部不留洞不越界 + scope fail-fast + 🔴 门关三目标全 false（"门关=逐位不变"的唯一机器判据）
    test_blackbox.cppm          # 债-140 A1/A2：FNV 摘要公开向量 + 首末行摘取 hasRows 反向 + ndjson 里 COUNT 与 rows 各自在场 + 自证 push 超限不截断 + 🔴 五条自证谓词的 CPU 镜像（每条含相邻合法界；shader 侧判据唯一可单测的那一份）
    test_editor_channel.cppm    # 编辑器→引擎通道的所有权与合并语义（kdxeditor）：1000 版覆盖写只留最新 + take 不重复给 + 后发布覆盖先发布（不比较 generation、不加守卫）+ view/doc 独立 + 编辑器侧撤销重放旧内容领新序号 101..180 且哈希 = 第 80 版 + view 适用性正反两半 + 本地拾取纯函数（签名不许带通道）+ 试玩生命周期 + 队满返回 false + 双线程 10000 版单调/无撕裂。契约九例原样保留，只改 CMake 归属
    test_editor_protocol.cppm   # wx ↔ 内核协议（kdxeditor，纯 CPU）：意图 LWW 不累积 / 命令 FIFO 且序号单调、满 32 当场拒绝、取空 nullopt / 观测整快照与 revision 单调（publish 不抹 engineState、拒绝账、资产表）/ 拒绝原因与累计计数 / 资产表按稳定 asset id 而非下标 / 面板请求形状契约（wx 来源、Editor owner、命令不可丢弃）且真 dispatcher 全准入 / 并发提交与取走不丢命令；外壳模式命令 FIFO/容量满拒绝/取空、模式观测字段（publish 不抹）、并发不丢；P-M1–P-M14 变异红线
    test_editor_ui_link.cppm    # wx 外壳 ↔ 引擎线程命令面（kdxeditor）：计数信号并发自增不丢步（4 线程 × 2000）+ 水平量 last-write-wins + 状态行覆盖/清空 + 双线程写读不撕裂
    test_mesh_cell_edit.cppm    # P1 撤销命令格式 apply/revert（kdxeditor，纯 CPU）：单/三通道 cell 改值整体比回原件 + Add/Remove/Modify 三种摆放编辑 + 过期/重叠/越界/重复 cell/改 id/二次 apply 失败且 map 逐字段不变 + 空命令 + 1500² 边界格与跨块足迹脏集合正反同集；M1–M9 变异红线
    test_mesh_cell_map_io.cppm  # P1 CellMap Lua wire format（kdxgame，纯 CPU）：小地图/1500² 九带往返逐字段恒等 + 两次序列化字节相同 + payload < 32KiB + 相邻同值 run 归一化 + level_height 缺省；反向覆盖未知键（含派生列 placement）/版本/run 形态/placement 与 link 坏值；M1–M9 变异红线
    test_mesh_cell_map_doc.cppm  # 网格编辑器 doc 磁盘出口（kdxgame，纯 CPU）：FNV-1a 64 公开向量 + 原子 tmp/rename 写出规范化字节 + 重读往返/覆盖写 + 非法地图/缺目录/rename 失败不改已有文件且不留 tmp；D-M1–D-M7 变异红线
    test_file_io.cppm           # 全仓唯一文件 IO 出口（kdxbase，纯 CPU 零设备）：打不开≠存在但为空（整读/文本/可读探测）+ writeIfChanged 一正一反成对（不存在必写 / 相同不换 mtime 不动 / 内容变必重刷 / 同长度不同内容 / 空文件当现场 / 空载荷）+ 原子写落目标与失败不留 tmp + Reader 分块拼回与 readExact 短读拒绝 + Writer 追加；M1–M5 变异红线见文件头
    test_project_create.cppm    # 从地形导出物创建最小项目（kdxgame 纯 CPU）：合法 sidecar+glb 生成骨架经 loadProjectCatalog/checkProjectHealth 0 Error + 生成 doc 四列/links/provenance 逐字段等于 sidecar；非空目录拒（不覆盖）；mesh 哈希不符/坏 terrain_version/缺 links 各自点名且不落盘；M1–M4 变异红线见文件头
    test_project_model.cppm     # 项目模型 + 项目 CPU 健康检查（kdxgame，纯 CPU）：显式 project.lua 逐字段/缺省/反向（未知键/坏 format/重复与空 id/坏 entry/坏类型）+ 隐式三支（scene_profile / scenes 扫描 / 单场景空入口）+ 入口优先级四条 + 健康检查阳性锚点与九类可归因失败（缺场景档/坏场景档/缺图/坏图/缺 play 脚本/缺 placement 脚本/portal 目标/池超容/池缺 asset/模型 assetRoot 正反）；M1–M11 变异红线见文件头
    test_mesh_terrain_io.cppm  # P3-minimal 地形 sidecar 导入（kdxgame，纯 CPU）：sidecar 四列逐格 + links 排序规范化 + mesh 身份逐值；links 键必填与空表可收成对；表头七字段逐个失配点名两边值；doc 带列/links = 两份真相拒；摆放叠加 + 派生列手铺锚 + 列只来自 sidecar；mesh_hash 正反（临时文件，期望值取自 python/sha1sum/openssl 三方一致）+ 缺失/脏形态各点名；parseCellMap 遇 terrain_source 拒（含"列齐全夹带该键会被静默收下"那条阳性锚点）；file_sha1 已知答案（空串 / "abc" / 56B 跨块填充 / 1e6 长输入 / 64KiB+7 流式）；文件头声明 M1–M9 变异红线，本刀实跑 M1–M6 各自红
    test_mesh_cell_map.cppm     # P1 CellMap SoA 数据层（kdxgame，纯 CPU）：非方形/1500² 行主序索引 + 四列 11.25MB 锚 + 四 yaw 足迹 + 派生列重建（填/清/越界/重叠点名）+ validate 全规则反向（尺寸/上限/单位/原点/列长/id/足迹/yaw/scale/door/重叠/漂移/links）+ 576 脏块边界与跨块裁剪；M1–M9 变异红线
    test_mesh_placement_tool.cppm  # P2a 摆放工具纯函数（kdxeditor，纯 CPU）：吸附 floor 边界/负坐标/右或下界外/非整数 origin/unit 0.33 + 足迹层号平与起伏 + id 分配与耗尽 + yaw 四档与负/400 步 + 2.2×3.2 适配 0.33/1.1 闭式与上下界 clamp + 缩放手柄往返/非法值 + checkPlacement 全字段与 ignoreId；M1–M8 变异红线
    test_mesh_gizmo_hit.cppm       # 三向箭头屏幕命中纯算术（kdxeditor，纯 CPU）：线段距离夹端点/退化线段 + 命中半径外不认 + 共用原点按方向破平局（次序反过来仍取对的那根）+ 步数半步进位与负向对称/非法步长 + 格线窗口小图整图/大图 ±16 夹图界；M1–M5 变异红线
    test_mesh_cell_overlay.cppm   # 债-226：叠加层中性原语构建（kdxeditor，纯 CPU、零 ImGui）：空状态 + 辅助线样式/文字 + 放置工具不画箭头 + 三轴次序与颜色 + 活动轴优先悬停 + 无效/退化轴过滤；M1–M5 变异红线
    test_mesh_cell_session.cppm  # P2a 会话层（kdxeditor，纯 CPU）：首版 gen1/payload 往返 + 自动与显式 id + add/remove/move/rotate/scale/level/fit 各自 doc 正确、undo/redo 逐字段还原 + 新编辑截断重做 + 拒绝/无变化/空命令不领序号 + 旋转后越界或重叠拒绝 + 混合命令一条撤销 + 内容哈希脏判断（编辑脏/保存干净/撤销回保存点干净/加载旧格式按规范化字节干净/保存失败不改保存点）；M1–M9 变异红线
    test_mesh_cell_apply.cppm   # P2b-1 CellMap → ECS 投影（kdxgame，零设备）：闭式矩阵逐列（yaw=90 足迹交换、中心 x/z + 视觉三轴×scale + 层高半高）+ 三份 Transform 派生 + CullSphere 不变 + 同资产 id 升序占槽/删后重排/旧槽 y=-50 保留 baseScale + 多资产不串池 + 容量/缺 info/缺池/缺 Transform/非法尺寸失败且哨兵逐位不变 + bindings 与纯查询一致/空摆放空绑定 + 按 objectSlot 升序与失败分布；M1–M10 变异红线
    test_mesh_cell_convert.cppm # 场景实体 → Placement 纯换算（kdxgame，零设备）：世界矩阵分解（平移/最近 90° yaw/scale）+ 占格/层/中心闭式 + yaw 90 占格交换 + 偏差 warnings/significantSnap + 越界/重叠/非法拒绝 + 同 asset 整组计划不互相重叠；M1–M6 变异红线
    test_camera_ray.cppm        # 相机/投影/射线共享判据（kdxbase camera）：composeProj 与 glm::perspective 逐位同 + 中心像素方向 + Y 翻转/非对称视口 + 投影→反投影往返 + 退化视口/奇异矩阵 nullopt
    test_highlight_filter.cppm  # 高亮选择两条纯判据（kdxscene）：highlightMatches 空集合/多槽命中/邻槽不亮 + collectHighlightSlots 选根亮子树（深度 2）/选枝只亮一枝/空选中；旧「按材质过滤」的失效形态（选中就全亮）在这里必红
    test_render_scale.cppm      # 批 14.3 渲染倍率纯算术：1.0 档逐像素红线 / 取整 / 钳制 / 非退化
    test_velocity_field.cppm    # 批 14.4 逐像素速度场：显式相机基参考 / 旋转光流闭式 / 天空与无效判据
    test_coordinate_rebase.cppm # 债-85 批 1 护栏：触发常数钉值 / 距离余量标定（625→≥3、1e6→<0）/ 粒度取最粗级（最大值居中反向）+ 相机 ULP 错法对照 / 非法输入不出 0 / snap 格点闭式 + 嵌套；批 3 toRelative：门关恒等 / 顺序承重阳性锚点（先减后收窄≠先收窄后减）/ 只动平移列四列断言 / 提升无损 / 组合恒等
    test_restir_window.cppm      # 债-215：ReSTIR 运动自适应窗纯函数判据（未抖矩阵 + taaMotion 后的代表点重投影位移）——中心投像素闭式 / y 向下 / 静止逐位 0 / 纯 dolly 对 0.25·W·Δ/(d+Δ) / 原点补偿不污染 / 阶跃边界 0.99→8 与 1.0→2 / 配置 0/1 不被抬高 / 退化不出 NaN / 单一真相源接线对账（渲染器不算位移）
    test_env_sh.cppm            # 债-141 工作包 1（被测 = kdx/env_sh.cppm）：LUT 逐项对闭式 EOTF / 常数 faces 闭式尺度 + 高阶纯噪声 / faces 与等距柱状同尺度（②）/ srgb 旗标语义（①）+ 反向半边 / 面序契约（Vulkan 层序）
    test_env_sh_band_gain.cppm  # 债-175 量具的引擎侧旋钮（被测 = kdx/env_sh.cppm 的三带增益）：恒等档逐位 + applied 早退自证（阳性锚点先铺哨兵再回读）/ 三条单带映射各配反向半边 / 九格全钉（三带三个倍率，认每一格属于哪一带）/ isIdentity 是 == 不是容差 / 🔴 接线唯一（源树对账：镜面文件与 .slang 零命中）
    test_sky_coarse_grid.cppm   # 债-173（被测 = kdx/env_sh.cppm 的 skyCoarseGrid / skyCoarseGridIndex）：🔴 逐格定位钉序钉轴（转置/对调/纬度翻转/经度反号四类漂移，聚合量一位不变也能红）/ 常数场闭式 / 能量守恒 / ΣΩ=4π / 全零与暗格反向 / 1×1 与细于 texel 的退化（空格不许 NaN）/ 钳制口径（上界**不许**钳、下界必须钳）/ 早退哨兵正反两半
    test_sky_table.cppm          # 债-172 修法（被测 = env_sh 的均匀多面体天空表）：1280 面铺装 ΣΩ=4π / 细面按基面分组 / 定位是划分（含非有限输入落哨兵）/ 常数场逐面均值 / 单 texel 太阳能量守恒 / 空图未填 / golden 方向集估计 vs projectRadianceSH9
    test_render_origin.cppm     # 相对坐标批 3 立、批 5 第 1 刀改写（originSystem 已删，原点生产者 = projectionSystem）：RenderOrigin 默认 = 门关画像 / 门关铺垃圾→恰为逐位零 + view 逐位不变 / 🔴 门开原点闭式 + 每分量落在 G 格上 / 🔴 精度收益（ULP 比值，非「非零」）/ 🔴 两条粒度路径一致 + G·2、G/2 区分力守卫 / 🔴 粒度 NaN 必须抛且消息点名 coordinate.rebase（反向半边：粒度正常不许抛）/ 幂等（= 第 2 刀跨进程复现的进程内对应物）
    test_taa_cross_frame.cppm   # 相对坐标批 4 第一刀 taaSystem **接线**判据：门关 motion 逐位 = 改前纯旋转比 / 🔴 ΔO 方向（两原点传反=变号）/ prevOrigin 帧尾推进 / 原点差不被 historyValid·motion_compensation 门掉（velocity 链不吃门）/ 自旋+移动原点对上按定义算的两帧世界坐标
    test_history_events.cppm    # 渲染共享底座 B2：历史 reset 事件单一来源——五位互不重叠/失效集合恰=首帧|resize|跳切/静态零事件阳性锚点/逐位真值表/跳切位与 cameraJumps 逐输入同源/rebase 只通知且 dvec3 精确/材质位无生产者/组合位互不吞；velocity 8 组组合（aa=off+SSGI 自动开）；世代快照精确比较+基准推进只红一帧；源树接线（taaSystem 算一次、五消费者+FSR 同源、旧 velocity 字面式不许回来）
    test_view_light_rebase.cppm # 相对坐标批 4 第二刀 view/eyePos/灯位置三出口接线判据：门关逐位 = 改前 lookAt/收窄式 / 🔴 精度收益锚（1e6 处平移列塌缩 + sub-ULP 区分力守卫钉「先减后收窄」）/ 三出口同空间（闭式 + view·eyePos 跨出口）/ 不漏改（origin≠0 三处都变）/ projectionSystem 接线正反两半（view 吃原点、near/far 不吃）
    test_shadow_texel_grid.cppm # 相对坐标批 5 第 0 刀（只测量）：出厂四级纹素与吸附格距 G 的整除性 / 光基是否退化 / 🔴 原点跨一格后图集相对世界的跳变量（三假设对照 H0 世界轴、H1 光基、H2 光基+每级纹素抬 2 的幂）/ 比较算子区分力三半边
    test_shadow_texel_absolute.cppm # 相对坐标批 5 第 0.5 刀（只测量，零生产改动）：🔴 把 texel 吸附的输入换成**绝对**球心（H3）后原点跨格的图集跳变量（吸附项残余 vs 顶点路径残余分开报）/ 姿态变化时盒心仍格点量化（不量化臂反向半边）/ |O|≈1e6 处 double 域吸附的可行性边界 / 门关态逐位是否被改（决定要不要门关早退）/ H3 vs H2 取舍表 / 批 5 阈值推导
    test_shadow_caster_aabb.cppm # 债-149 的守卫（台账行点名的缺口）：🔴 投影体 AABB 不许把坐标系零点算进去
                                 # + 闭式上下界（跨度 = 候选 AABB 光轴投影长度 + 2pad，与离零点距离无关）
                                 # + 整组候选沿光轴平移 Δ 跨度不变 + 只换渲染原点跨度不变（两条反向半边）
                                 # + 随机偏侧候选集双侧界 + 出厂形态（跨零点）空操作反向用例
                                 # + ② NDC 偏置世界当量 = 24 mm 量级（与债-150 台账交叉核对）/ 当量对摆位不变 / shadowFar 换性能静默改当量
    test_rebase_consumers.cppm  # 相对坐标批 4 第三刀「自动跟/不用改」表 → 判据：🔴 texelSizes 整链（computeCascadeSpheres→buildShadowVolume→fillShadowData→rebaseSnapGranularity）与相机姿态/位置逐位无关（批 5 粒度不循环定义的唯一凭据）+ 跨档必须变的反向半边 / CPU 剔除可见集逐球平移不变（闭式六面对账）/ meshlet 簇可见集逐元素平移不变 + 两侧不同空间的错位锚点 / 透明排序键顺序平移不变 + 混空间锚点
    test_root_transform_absolute.cppm  # 相对坐标批 3 第二刀：绝对层是不是**真** double 位姿——1e6 工作点上「配置小数 → 相对值」的闭式保真度（含 float 影子反向半边 + 在网格上的控制样本否掉断言恒真）/ rootTransformOf 的乘法顺序 T·Rx·Ry·Rz·S（线性部分逐位 + 与换序形态分家 + 出厂形态逐位相同 = 出厂锚不必改的机器理由）（生产点落库那条随内建 cube 一并删除）
    test_input_map.cppm         # 规范化输入值 + Lua 动作映射：解析正反（未知前缀/键名/手柄按钮/非法死区/actions 非表/重复动作/空动作）+ 求解（多绑定 OR、键盘/鼠标/手柄、冲量 vs level、± 轴、pressed/released 边沿、上一帧状态）+ 死区闭式 + 缺文件默认表复现 WASD/左键/滚轮；M1–M10 变异红线
    test_input_sdl.cppm         # SDL 设备层（不依赖窗口）：P0 跨帧 KeyDown 持有 / KeyUp 清除 / 失焦清键鼠保手柄；P1 摇杆成对径向死区闭式 + 扳机不套死区
    test_control_dispatch.cppm  # 控制裁决内核（kdxbase，纯 CPU 零设备）：模式门（试玩 Refuse 编辑器写控制且非 Drop / 生命周期命令放行 / 编辑器不激活试玩控制器）+ 来源权威（编辑器控制压 SDL3 相机连续量 Drop、无占用反向 Accept、ImGui > wx、试玩游戏设计 > ImGui）+ 域内重要度与跨域不比较 + coalesceKey 同帧最新 revision 与跨帧重置 + 命令/边沿只 Refuse 绝不 Drop + owner 冲突点名双方/不同模式不误报 + owner.mode 必须等于当前模式（modeLifecycle 也不绕过）+ Routed<T> 不可伪造且 payload 零拷贝 + 四态统计正反读数；M1–M14 变异红线
    test_control_registry.cppm  # 控制器清单与元数据（kdxbase，纯 CPU 零设备）：六条当前控制器全部在册（含 native.follow_camera）且 order 严格升序 / 域分类（physics 演示与遗留 F-G-R 在 Legacy、play_demo 在 Field、跟随相机与相机/编辑器工具在 Native，前两者的正式模式分别是 Playtest / Editor）/ Legacy 不进正式模式查询 / 默认表校验零问题（同一校验器对坏表必须出声）/ 合成坏表九种形态逐项点名（空 id、重复 id、Legacy 带模式、Legacy 缺 reason、非 Legacy 缺模式、非 Legacy 缺 consumer、Lua 缺 script、Native 带 script、modes 重复）；V1–V15 变异红线
    test_mode_stack.cppm        # 模式栈骨架（kdxbase，纯 CPU 零设备）：Editor 唯一底层且不能弹、回编辑器幂等 / Start-Stop-Return 与重复压栈、非法命令 / Continue 只是数据、激活被拒且不静默当 Paused / 外壳生命周期请求形状（Shell 来源、ModeLifecycle 目标、editor.shell owner、Single 不可丢弃、通道互异）/ 试玩下 Shell 生命周期 Accept 而普通来源（owner 不匹配或同模式）仍被拒、Shell 非生命周期被拒、未标 modeLifecycle 被拒 / 外壳命令可用性（Start 需要已装载 play 控制器、拒绝码、退出试玩标记）与模式谓词；S-M1–S-M14 变异红线
    test_camera_follow.cppm     # 相机动作消费纯函数 + 跟随姿态：目标 A→B 收敛 / 无输入与 invalid 逐位不动 / 60Hz vs 120Hz <1mm / 硬跟随与退化点不出 NaN / fps 平移与 zoom 半径闭式 / registry 夹具只装 Camera+Actions+Follow / 固定高度 rig（高度差与水平半径守恒、rotate 开关不抢键、坏目标与坏 rig 逐位不动、pitch 偏移） / 控制收敛（真实 dispatcher：模式门 Refuse + 重要度 Drop 带原因） / camera.lua follow 段解析正反；M1–M16 变异红线
    test_camera.cppm            # 相机数学
    test_camera_absolute_domain.cppm  # 债-151 的守卫：绝对层量不许先收窄成 float32 再相减（一族四处）
                                 # + 落库不许把 float 舍过的值写回 double 字段（累积量化）
                                 # + 逐位平移不变（机位取 2^-20 整数倍才成立）+ long double 闭式对账
                                 # + 🔴 阳性锚点「先收窄形态必须因平移改变差向量」+ 分辨力锚点
                                 # + M3/M4 分离（相减侧与落库侧各自独立承重，无一条冗余）
    test_procedural_geometry.cppm # RTGI 批 1：程序化几何三条光追依赖性质（绕序朝外/全局索引/UV 手性）闭式判据
                                     # —— 纯 CPU；阳性锚点 = 同一检查必须把**手写的内建朝内立方体坏样本**判为朝内（fixture 内联，不依赖已删的 cube 模块）
    test_procedural_model.cppm  # RTGI 批 1：ProceduralMesh → GltfModel 转换器。核心不是"数量对不对"，是
                                     # **把上游 test_procedural_geometry 的绕序/UV 手性两条判据在转换产物上重跑**
                                     # —— 转换器若排序/去重/合并顶点，不报错、不改像素，只把光追要的性质抹掉。
                                     # 另含手性 ±1 锚点（手写镜像 UV）、接线对拍（Lcg 写死种子，公式只留
                                     # test_uv_handedness 一份）、
                                     # 包围球两条半边（装得下 / 不比闭式 sqrt(hx²+hy²+hz²) 大）、畸形输入出口
    test_procedural_presets.cppm  # RTGI 批 2：程序化场景**预设清单**。判的是"创作"那一半：
                                     # 类型名→键→模型 成对 + 🔴 键互不相同（撞键 = 三枚球其实是三种东西，§8.2 差分判据
                                     # 的前提）/ 拓扑闭式 12 与 2976（期望值手算，不取加载值）/ 单位尺度逐位 ±0.5
                                     # （"靠实体 scale 变形状"的前提）/ 外观 metallic **恰为 0**（glTF 缺省 1.0 = 钝金属
                                     # = 一片黑）+ 产物逐位 == 加载值（"上外观那一步生效"）/
                                     # 🔴 刀 4b-0：颜色两两不同（色度距离）与"地面明显暗"与"墙是薄板"三条
                                     # **改吃实际加载值**（值搬进数据档后仍读 C++ 常量 = 把判据删了）/
                                     # 上传前对账两半边（预设非空 = 阳性；畸形几何的空模型必须出消息）
    test_procedural_preset_data.cppm  # RTGI 批 2 刀 4b-0：预设**数据档**装载器。核心不是"装得上"，是
                                     # **该炸的时候必须炸**：文件缺失 / 语法错 / 少一枚（按 role 计数）/
                                     # 键名拼错（未知键 = 错误不是 warn）/ 数值非法（半轴 ≤ 0、metallic 越界、
                                     # 分段数非整数…）逐条反向 + 合法临时档与内置档逐位同值的正半
                                     # （🔴 一正一反成对：只写正半则"逢档必抛"也全绿，只写反半则"永远返回硬编码表"也全绿）
                                     # + 三条可用性谓词（色度可辨 / 地面压暗 / 薄板）各自的正反两半与弱化形态
    test_state_kit.cppm         # 十段 RenderState 表 + stateFor 分派（纯逻辑）
    test_render_graph.cppm       # 图编译：校验 / barrier 推导 / 装饰 / RT slot
    test_render_graph_features.cppm  # S0 特性层：目录自洽 + 配置→意图 + resolve 确定性/不降级 + override 不越权 + provenance 每 pass 有主 + 申报 provides == 实际产出
    test_render_graph_runtime_plan.cppm  # S4.5 资源预规划：reserved 附件/变体 state 选择/provenance 补主/requiresResidency 缺项
    test_render_graph_assembly.cppm  # S5a 第一刀：纯图组装（默认/taa/ssr/fsr 图事实、meshlet_cull 早终图差异、同输入确定性）
    test_render_graph_editor_service.cppm  # S5a 第二刀：编辑服务只读面无实现 id、trial 不改 committed、拒绝面、FIFO/并发队列与确定性
    test_graph_extensions.cppm  # Stage 2/3（债-242）：中性图扩展注册面（显式注册/固定序/重复 id 响亮失败/清空隔离；目录/意图/能力/plan 脚本/资源回调/兜底/Lua prelude 扩展词表运行期追加与执行器 compute state 校验）
    test_graph_resource_model.cppm  # Stage 1a（债-242 前置）：image/buffer/AS 分域资源 + render/compute 分体 pass + 访问端口 variant 保序 + 旧 desc 适配器（图哈希逐位不变）与非法组合拒绝面
    test_render_graph_diff.cppm  # S5b 第一刀：diff 三段（redirect/storeOp/reserved）+ 图/附件表摘要；从 editor 用例拆出的判据 = 职责边界（观察面 vs 队列语义），原文件 475 行已贴 500 行护栏
    test_render_graph_commit.cppm  # S5b-2：commit 写者契约（fake sink 的成功/拒绝/无 sink/常驻门先于写者/混合队列/取消/幂等/A→B→A）；按职责从 editor 用例拆出（事务时序 vs 队列副作用），原文件已贴 500 行护栏
    test_render_graph_params.cppm  # S5 最后一刀：参数面（hot-only / 图提交 / 无操作三分类，效果门与实现门，节点新激活全量同步）；fake sink 纯 CPU
    test_scene_param_mirror.cppm   # S5 最后一刀：hot 参数镜像表（目录全覆盖 + 非默认逐字段读回 + 未知参数响亮拒绝）；拆自参数面用例的判据 = 输入输出对象不同（ctx 字段 vs service 事务）
    test_editor_ticket.cppm     # 跨所有权边界票据通道（kdxeditor: game/editor，纯 CPU）：TicketChannel 恰好一次 / 严格 FIFO / 容量 8 满即拒 / 退场取消 / 二次 poll 空 / 跨线程 submit+poll 同 API / 非 owner drain 守卫 / 性能汇总只读 FramePerfTracker 唯一口径（含 1% low 与拒绝面）/ F1 机位回执保留 fps 假想 target 口径；T-M1–T-M7 变异红线
    test_param_bridge.cppm      # 参数面板值通道（kdxeditor: game/editor，纯 CPU）：六类 ParamPage → 纯值快照 / 写回按 page+label+kind 精确匹配并夹范围 / 写请求同 key 合并与容量拒绝 / 快照 revision 单调 + 双线程读写不撕裂；B-M1–B-M5 变异红线
    test_param_pages.cppm       # 参数页可见性（kdxframe，纯 CPU）：水面仅在 WaterTuning.enabled=true 出现且控件写回真实参数 / 无灯光无材质无选中不留空页 / “选中”页只在有选中实体时出现，选中变化只触发一次 selectOnPick、取消选中后重置可再弹；P-M1–P-M3 变异红线
    test_render_graph_concurrency.cppm  # S5b-3：整份状态 + 单所有者跨线程读（T1 版本自洽 / T2 跨类型 FIFO / T3 owner 守卫 / T4 并发压力 / T5 停机终态 / submitState 校验 / overrides 随操作走）；失效形态 = 读回复混版与 ticket 悬挂，独立成文件
    test_render_graph_feature_compiler.cppm  # S1 特性契约：plan/ops 与旧装饰器逐字段等价（velocity / velocity_skinned / contact_shadow / point_shadows）+ adoptFeature/adoptIntentSlot 拒绝面 + 每种 edit op 的校验
    test_render_graph_order.cppm  # 长程计划 §4 P2-c / §7 T7b2a：目录次序（`RgImplementationDesc::after`）的**行为矩阵**——链上各对前驱/后继（含 P1-E1 的水面链尾）按两种顺序落图（装配序成且位置稳定 / 错序 `orderConflict` 且不动图）+ 组 1 的申报面独立见证 + 组 3 的自敏感变异（删一条 after/before 边 ⟹ 错序放行、坏图 compile 照样过）。旧护栏 `decoration_order_predicate_checks` 退役后，**次序**这一半由本文件承担（入口那一半 = checks 的 `production_decorator_checks`，docs/风格检查规则.md §15）
    test_render_graph_feature_rtgi_plan.cppm  # RTGI plan-only 形状 golden（op 计数/图事实，三门代表组合 + 重放）+ adoptFeature/compileFeatures skip/A→B→A + planRtgiDi 形状 golden（T2 起桥已删）
    test_meshlet_cull_graph.cppm       # S4b-3b：图首 bodyOwned cull plan 合成图编译/幂等 + 两段图图像 slot 兼容核对 + 正交特性/关档映射（纯 CPU）
    test_attachment_kind.cppm   # RgAttachmentKind 分派点穷尽性：kindName 拼写 + 四 validator 消息逐字节
    test_attachment_rt_spec.cppm # W-D1 多 mip/多描述符能力单元：图属 RT 规格字段透传 + 唯一转换器
                                 # rtSpecFor（默认档 = 老四参规格逐字段 / usage 原样 / 预发号只给采样项）
                                 # + needsPreCreatedRtEntry + validateAttachmentRtSpec 拒绝面逐条
                                 # （M1–M6 变异红线写在文件头）
    test_attachment_buffer.cppm  # 批次 B2-3 本体：buffer 档按名注册拒绝面 + storage×kind 双向规则
                                 # + plan-only 做成类型（buffer 不进 barrier 计划/渲染条目）+ Lua 词表
                                 # + 组 8（B2-4③′）：注册字节 >0 拒绝面 + 同名替换正常路径
    test_attachment_as.cppm      # §P3a1：AS 档按名注册拒绝面 + asRead/asBuildWrite 规则
                                 # + plan-only（AS 不进 barrier/渲染条目）+ resident 读前置豁免 + Lua 词表
    test_render_graph_shadow_evssm.cppm  # 下一批收口第 1 刀：shadow.evssm 落图（矩 pass 位置/边/
                                  # plan-only/幂等）+ csm/pcss/none 不落 + catalog + plan 拒绝面
    test_render_graph_shadow_izb.cppm  # 下一批收口第 2 刀：shadow.izb 落图（create compute + mask
                                  # graphics 位置/边/plan-only/幂等）+ 关档不落 + catalog + plan 拒绝面
    test_render_graph_point_evssm.cppm  # 下一批收口第 3 刀：点光 EVSSM 两段入图（face graphics +
                                  # moments compute 位置/边/plan-only/幂等）+ rt/rt_ssp/off 不落
                                  # + catalog + plan 拒绝面 + 帧末门位（图事实 ∧ 输入事实）
    test_graphics_pass.cppm     # 下一批收口第 2 刀：graphics pass 档（白名单拒绝面 + 编译产物形状）
                                 # + GraphicsRegistry（fake body / 重名与空 body 拒绝 / 上下文注入）
    test_render_graph_readwrite_usage.cppm  # 阶段 3 小步 B（parity 最小语义，纯 CPU）：storageImageReadWrite 正向（compute/graphics/history 合法、eGeneral+ShaderRead|Write barrier、不产渲染条目）+ 连续两个 readwrite 间 barrier 不被 sameLayoutRead 吞（反向对照纯读→读仍跳过）+ 非 history 首次读前置拒 + drawMesh/drawLight/blit/buffer/inputs 拒绝面 + Lua 词表/`rgUsageName`
    test_compute_pass.cppm    # 渲染图 compute pass 档第一刀（纯 CPU）：compute 图编译（eGeneral/Compute barrier、
                                 # 不产 colors/depth/blitTarget、workgroup/sizeSource 透传）+ computeDispatchGroups 闭式
                                 # + 预检/三方匹配拒绝面逐条点名 + history×compute commit 形态 + ComputeRegistry fake body
                                 # + kComputePassStates 分表判据 + Lua compute 词表（变异红线 M1–M13 写在文件头）
    test_dynamic_render_graph.cppm  # B2-4③′（D5 第一刀）：按名结转（结转≠重置）+ 逐出台账正反
                                 # + declareBufferProductions 幂等/末尾追加/试编译 fail-fast + 计数
    test_attachment_sync.cppm      # B2-4④′：declareBufferConsumptions 语义 + 图声明面↔附件↔边表
                                 # 双源对账（正向缺边/反向半申报/休眠）+ 名字钉死 + EVSSM 实测锚点
    test_izb_sizes.cppm          # B2-4③′ IZB 迁入：尺寸公式闭式期望 + 写上界配对对账（判据 5）
                                 # + extent 漂移同名替换的机器可观测面 + 附件名常量钉死
    test_offgraph_contract.cppm  # 批次 B1 图外工作申报面：建表三 guard 各配反向 + 位置契约三种偏离
    test_rt_tlas_ring.cppm       # 骨骼动画 C2a（纯 CPU）：previous TLAS copy ring 的帧槽→槽轮换 0/1/0/1
                                  # + 地址非 0 / size 非 0 的建成判定（全 0、半环、无 size 三反向）+ 枚数==帧槽数
    test_offgraph_sync.cppm      # 批次 B1b 图外同步：词表/边表逐位钉死（迁移没改语义）+ 次数账双向
                                  # + C2a previous TLAS copy 两枚 usage / 两条边 1/1 + 门关零命令
                                 # （含 §7 判据 2 的变异本体「调用点挪到 pass 循环之后」的单元等价形态）+ 覆盖对账两半边
    test_taa_jitter.cppm         # TAA 纯函数层：Halton / jitter→投影闭式解 / 跳切与历史判据（批 12.6）
    test_timing_util.cppm        # 时间戳/时间统计叶子：toMs 定义值 / percentile 口径逐点手算 / 时钟单调（三处副本收敛的护栏）
    test_scene_spin.cppm         # 帧驱动 spin 角闭式（门 spin_frame_angle 判据本体，跨进程 A/B 对齐的地基）
    test_camera_frame_yaw.cppm   # 帧驱动相机 yaw 闭式（门 frame_yaw 判据本体，temporal-motion 相机运动激励的地基）
    test_camera_frame_dolly.cppm # 帧驱动相机**推拉**闭式 + system 推进（门 frame_dolly 判据本体：position/target
                                 # 同步平移不改朝向、与 frame_yaw 共用一枚帧号、外部写机位 = 天然新基准；
                                 # imgqa rtgi-motion 推拉档的 G1/G3 反推进就建立在这四条性质上）
    test_camera_rpc.cppm        # 相机姿态编码唯一一份（kdx/base/debug/camera_rpc.cppm 的 rpcCameraPoseJson）：字段集恰等七枚 / 角度弧度→度换算+反例 / trackball·fps 两档 mode / 绝对层 position·target 保 double（16777217 不被 float 收窄）；M1–M4 变异红线见文件头
    test_burst_protocol.cppm     # /shotburst 协议判据：形状六反向 + 绝对帧号锚点三态（债-89，跨进程逐帧复现的地基）
    test_rpc_contract.cppm       # RPC 路由单源生成物内部契约：唯一性 + 查表可逆 + 回包逐条同序（批 1）
    test_rpc_host.cppm           # RPC 宿主支持库（kdxrpc_host，不属于引擎七层）+ 假插件真 dlopen：插件缺失/ABI 握手五种失败、请求入队→poll 兑现、超时 504、停机 503 结算、RpcRouter 的 /quit 无场景可用与 provider 注销后 503；R1–R6 变异红线
    test_rpc_capabilities.cppm   # 能力观测批 1：/state.capabilities 拼装——内容只吃编译图（脏窗口判据 ①）
                                 # + rtBuilt 两半边（恒 true 判据 ②）+ 门关无 ssr_*（判据 ③）+ kind 矩阵 + 空图退化
    test_debug_rpc_decorate.cppm # 能力观测批 4：/decorate 探针分类（决策顺序 + 词表覆盖双向 = 变异④的常驻判据）+ 快照差异四半边 + 回包条件性
    test_debug_rpc_graph.cppm  # /graph 三个只读面的 JSON 投影（catalog/state/resolution + state 递归无实现 id；写路由与状态码另见下一行；键集对拍在 live 工具）
    test_debug_rpc_graph_rest.cppm  # S5b-4：REST 请求 codec（六层未知键/类型/必填）+ 结果→HTTP 状态映射（200/409/422/429/503，preview 恒 200）+ 同线程 accept→drain→settle 端到端；按数据流方向从 graph 投影拆出
    test_render_graph_revision.cppm # S5b-4：baseRevision 在 drain 时裁决（过期码 / 同 tick 两条 same-base 一成一拒 / 无变化提交不推进版本 / trial 也查）；失效形态 = 事务时序，单列
    test_frame_capture_miss.cppm # 帧捕获未命中分类：永久/可重试两半边各钉 + 边界逐格 + 闭式对账 + 默认预算双向（修「拼错附件名打死 /shot」）
    test_raw_image.cppm          # 原始回读容器（raw_image）：三种 bpp round-trip + 坏头五条反向 + 未知 tag 抛 + staging 偏移对齐/不重叠/边界 + 名单与 kAoName/kGBufferAttachments 绑定
    test_asset_cache.cppm        # P2a 纹理解码 + P2b 环境重投影磁盘缓存（asset_cache）的**拒绝面**：纹理——键确定性 + size 参与 + 往返逐字节与头部逐字段（含 v2 的 payload 校验和）+ 截断/版本/头部自相矛盾/身份不符（= 碰撞面唯一机器判据）/magic/**payload 翻一字节与校验和被改坏（正反两半边）** 各配"被拒且**消失**" + 拒写自相矛盾解码 + 未命中不建文件（反向半边）+ 覆盖非追加且不留 .tmp；env——键含 faceSize + SH9+6 面往返逐字节（含校验和分块链式 = 整段扫的互验）+ 截断/版本/faceSize/重投影版本/身份/payload 翻转各配"被拒且消失" + 未命中不建文件
    test_aa_target.cppm          # 细线抗锯齿靶几何：数据自洽 / "确实细"载体判据（批 12.6 T4）
    test_gate_lint.cppm          # 门组合自检：申报表覆盖率对账 + variant 交叉校验 + committed 金标准校验
                                 # （🔴 门数不在这里抄——真相源 = `kGateRules` / `kGateBlocks`，抄一次漂一次）
    test_frisvad_tangent.cppm    # Frisvad 切线兜底：轴向/±Z 奇点/随机有限性（黑面 bug 回归）
    test_asset_profile.cppm      # 债-161 批 A asset_profile：三态出口（缺文件 nullopt/类型错 unexpected/门关出声）+ 沙箱真文件阳性锚点 + 重名拒收 + 键覆盖双向 + 🔴 useProfile 未知键 = A6 门 + styleForMaterial 精确匹配两半边 + 对账消息含两侧数字与键缺省跳过 + applyUnitScale 恒等早退逐位（−0.0f/0.0f）+ 出厂草稿文件解析干净与实测数值（1591/132/22 材质；unitScale 值随世界归一到米改钉 1.0 → `docs/world_units_plan.md`）
    test_material_class.cppm     # 唯一数值渲染模式通道 RenderMode：固定数值 anchor + 显示名往返 + RenderMode→MaterialClass/SurfaceModel 派生投影 + resolveRenderMode 物理事实回落（旧 classFromStyle 已删）
    test_render_mode.cppm        # 渲染模式匹配收敛防复发：只改材质名/style 显示标签时 RenderMode/MaterialClass/SurfaceModel/管线规格/ObjectMaterialExt/rtgiMaterialRecord 逐位不变 + 物理参数映射与显式覆盖/未知枚举反例 + 源码树字符串匹配护栏（显示名映射白名单）
    test_material_wiring.cppm    # 材质接线表装载器：合法档三段 + 数值 RenderMode 查表/缺格回落 + 🔴 schema 强校验（未知键 / 必填三态 / spec 重名 / 幽灵 spec / 非法族 / 非法 mode / 旧 style 键 / route 重名）+ 合成 profile 模式表从数据档派生 + dump 的 MISSING/OK 可分且逐字节确定
    test_world_unit_scale.cppm   # 世界单位=米 的尺度正锚（`docs/world_units_plan.md` §4 第 5 条）：出厂 sidecar `unitScale=1.0` + 世界半径闭式解落米制区间 [50,500] 并钉住 116.26 读数 + 🔴 `hitdist_meter_scale`↔`unitScale` 跨文件耦合对账（这对原本"写不出断言"）+ 不许把 0.01 提成全局常数（逃生口）。动因 = 三处口径互相矛盾全靠人肉发现，下次写回 0.01 必须**测试红**
    test_env_asset_contract.cppm # 配置引用 ↔ 构建供给对账（env/*.hdr）：13 处引用逐张两条通道复核（cmake ENV_HDR_FILES + 源树真有图 / qa_scenes 现生成）+ 🔴 覆盖面下限（扫描面塌了"0 缺失"就是假绿）+ 两条通道各至少命中一次 + 反向半边（喂不存在的名字必须判缺并给原因）+ LFS 指针未拉也判缺。动因：23MB 出厂天空图过去只活在 gitignore 的 Bistro_v5_2/，缺失要跑到 rtgi 门开冒烟（退出 255）才暴露
    test_render_list_shadow.cppm # fillShadowData 尾区契约：splits 哨兵/VP 拷贝/texel/params 两态（12.3d）
    test_shadow_lod_emit.cppm    # §18 批 B2 阴影段 draw 构造：级间同源（可切即切含 c0）/×2 唯一真相源/条数不变/索引公式（collect+emit 接缝）
    test_meshlet_overlay.cppm    # 债-105 α 叠加段自有档 meshlet.mode="overlay"（债-129 S2 合并）：门关零 draw/真值表四格/四条既有判据反向/×2 同一入口/配置键探针
    test_render_list_light.cppm  # fillLightData 运行期容量落槽契约：按 index 落槽/无固定上限截断/重复 index/DI 分家（12.3d，P2-I I1 重写）
    test_light_predicates.cppm   # 空跑阴影裁剪纯值判据（kdx/base/model/light_predicates.cppm）：有效定向光/有效前向点光/启动期点光存在性；变异红线见文件头
    test_features_gates.cppm     # 能力门真值表：depthClip 双条件/presentTiming 三合一/扩展清单（12.3d）
    test_asset_table.cppm        # AssetTable::expectedGeometrySlot 槽号算术契约（12.3d）
    test_blas_accounting.cppm    # 启动期 BLAS 工作集对账（kdx/base/debug/blas_accounting.cppm）：重复组/未知 hash/压缩前后字节/top-N 与 tie-break；变异红线见文件头
    test_slot_ledger.cppm        # sampler heap 申报制领槽：幂等 / 不同 owner 不同槽 / 超容量不越界（2026-10-04 槽相撞事故护栏）
    test_vma_readback_contract.cppm  # 债-225 VmaBuffer 回读契约：invalidate() 在 const 面/返回 bool/空分配安全（设备层真失效归 gpu 套件）
    test_gltf_texcoord.cppm      # glTF TEXCOORD_0 vec2 步长 + 去索引展开（手构 GLB，2026-08-30 越界读回归，12.3d-C）
    test_gltf_attributes.cppm    # P1 标准 glTF：TANGENT VEC4（xyz+w 逐位、同三角不同手性）/ VEC3 历史兼容（UV Jacobian 符号两向）/ w=0 回落 / VEC2 与坏 accessor 整体失败 + textures[]→images[] 间接层（source != index）/ sampler REPEAT↔CLAMP_TO_EDGE/缺省/未知值 + prefersClampToEdgeSampler 正反 + 越界 texture/source 不整体失败 + KHR transmission/ior/volume/clearcoat/sheen 全字段/零扩展/int 值
    test_gltf_visibility.cppm    # P1 节点 extras 可见性元数据：two_story 风格全量映射（hide_group/kind/hideable/cutaway_default_hidden/inward_normal/light_persists）+ 缺 extras/非对象 extras 全默认 + 字段坏类型逐个回落（合法邻居仍生效）+ 同 mesh 多 node 只取首个
    test_scene_visibility.cppm  # P3 主相机剖视/可见性纯函数：总开关/自动规则（default hidden + -0.2 近墙阈值）/不可隐藏组拒绝/手动追加/collectHideableGroups 去重保序 + MeshAsset.visibility 载体往返 + collectShadowCasters 通道分离
    test_animation_asset.cppm    # 骨骼动画 A 批：补法线面积加权阳性锚 + 反向（展开后累加必红）/ Fox 真实资产 24 joints·3 clips·1728 顶点权重和 65535 / LFS 指针检测 / 纯函数与 GLB 结构畸形反向用例
    test_animation_state.cppm   # P3-play 逐实例动画状态的**时间数学**（kdxbase，零设备）：sampleTime 两条臂（loop=false 夹到末帧 / loop=true 与 wrapTime 逐位同）+ duration<=0 兜底 + instanceFrameTime 步号差在整数域算（1e7 量级步号）+ 回退按 0 + animationFinished 只在一次性片段为真；M1–M6 变异红线（回卷/夹取互换、删零时长兜底、先转 float 再相减、去 !loop 守卫）
    test_mesh_play_rules.cppm  # P3-play 试玩**格子规则查询层**（kdxgame，零设备）：越界/层号/标志/派生列的安全默认值 + 通行三判据（Walkable 必要位 / Blocked 一票否决 / placement==kNoPlacement 挡 footprint）+ canStep 同层正交与跨层 link 正反 + 斜走/跳格/原地一律拒 + 格心与摆放中心闭式坐标 + yaw 90 足迹交换；M1–M6 变异红线。🔴 不测玩法状态机（那住 kdx/data/scripts/play_demo.lua，判据 = test_play_script.cppm）
    test_play_script.cppm  # P3-play 试玩控制器**宿主**（kdxgame，零设备）：真宿主跑真 play_demo.lua —— 装载/入口表/严格全局（缺 on_frame、未声明全局各点名）、on_start 把主角放到出生格并定 idle/base、按住前进 2 格后停在宝箱 footprint 前（脚本删 can_step 即红）、E 在射程内 toggle 与射程外不触发（脚本删射程判定即红）、缺组件/缺 SceneAnimation 的失败半边、FFI 契约清单 17 条名字+arity+has_context 与脚本调用点对账、reset 三例（真脚本回到 on_start 起点、换新 State 且帧号归零、on_start 失败保留旧 State）；M1–M8 变异红线
    test_entity_script.cppm  # P3 每实体脚本**宿主**（kdxgame，零设备）：真宿主读临时目录里的真 .lua 文件 —— 同一脚本两条绑定共享一台 State（on_start 每绑定一次、per-id 状态分开、跨 id 计数连续）、入口表只认 on_start/on_interact（至少一个；`return {}`/缺文件/语法错/严格全局逐条点名）、on_interact 运行期错误返回 false 而同一 State 其他绑定仍可用、on_start 失败把共享脚本标 inactive、self_* 读写绑定实体（AnimationState 的 clip/loop/startStep=ctx 步号）与无实体时回落摆放中心、cell 查询转发整图、request_portal 提交 SceneActivationMailbox（目标场景/spawn 三字段）与失败半边（无 mailbox / 无此 portal）、未知 id/重复 load 点名、契约清单 18 条名字+arity+has_context；M1–M8 变异红线
    test_animation_eval.cppm     # 骨骼动画 B 批前置：clip 采样 → 调色板纯函数闭式判据（绑定姿态严格单位/单关节 90°/父链/关键帧/slerp 短弧/循环/CUBICSPLINE/确定性/畸形点名）
    test_meshlet_asset.cppm      # ★0-b1 meshlet 产物读取侧：合成缓冲正向 + 21 条反向（错误串两两不同 = 可归因）
    test_meshlet_cull.cppm       # ★0.5-a CPU 参考簇剔除器：六面逐条归因 + 保守判据 + 半径缩放上界 + 三角合计
    test_meshlet_ranges.cppm     # ★1-a1i 逐 prim 簇区间扫描：四条产物不变量各配反向用例（错误串两两不同）+ 尾区写入逐字节
    test_scene_sentinel.cppm     # 迁移批 T0 表尾毒化哨兵护栏：毒值三型有毒 / 位置=容量×stride / 容量语义不变 / 写侧不覆盖
    test_object_material_ext.cppm # P2a per-object 材质扩展表 CPU 映射：零扩展 = 规范默认（ior 1.5 / attDist inf / 白 / 黑）、十字段逐槽探针、gl/dx 符号两向、整体覆写；M1–M5 变异红线
    test_meshlet_lod.cppm        # §18 批 A 逐 prim 选级扫描：五条不变量各配反向用例 + 手算 costTable + base-shift 序锚 + Lcg 契约全量钉
    test_shadow_proxy_types.cppm  # N10 P2 阴影代理钉段表：五条 invariant 各配反向用例（错误串两两不同）+ radius 闭式锚 + v1/零条空表 + R2 签名与阶跃闭式
    test_shadow_proxy_emit.cppm   # N10 P3 钉段 draw 的采集与发射：c0 恒一条 + c1..c3 两条 / push 独立块指针身份 / texel 门两态 / collect 宿主嵌套三态 / 门关与空表形状相等
    test_device_fault.cppm       # GPU fault 诊断通路的纯函数面：后端优先级真值表 / 枚举翻译两两不同 / 地址区间 spec 闭式 / 空报告与查询失败两条出口可分 / EXT 两段式容量决策
    test_shutdown_ledger.cppm      # 诊断账注册表：幂等（两条路只结算一次）/ 顺序=登记顺序 / 空表不印 / 置位先于调用
    test_frame_hooks.cppm       # 物理模块化第 2 段（被测 = kdx/base/input/frame_hooks.cppm，**纯 CPU** 零设备）：🔴 四种槽组合各钉**一条完整相位序列**（逐项比较，不是查"包含"——查包含挡不住把 postCamera 挪到 camera 之前，而那一改正是本文件存在的理由）/ 承重要求另写成不等式 preCamera < camera < postCamera（物理输入必须在相机前：cameraSystem 消费即清空 InputEvents；物理步进必须在相机后：投球方向吃本帧相机）/ 反向半边两条（只给 pre 时 postCamera 一次都不许出现，反之亦然）/ camera 与五枚必选相在四种组合里各恰好一次 / 槽可用性（未填 与 填了但 fn 为空 两种都判"没活"——ecs_impl 调的就是这份判据）/ ensureFrameHooks 幂等（同 registry 两次同地址 + 第二次不覆盖已填的槽 + 取前回读 ctx 里没有 FrameHooks 作阳性锚点自证）/ 两个 registry 各自一份容器
    test_config_reload_hook.cppm  # 帧边界挂点组合追加（被测 = kdx/frame/ecs/ecs.cppm appendConfigReloadHook）：装配序=执行序 ABC / 空动作不建钩子 / 已有空钩子时补进去不崩 / 不去重 / 两 registry 隔离；实测 bug = wireHotReload 末尾 ctx().emplace 走 try_emplace，后挂的文件热重载被静默丢弃（日志仍喊“已启动”）。M1 改回 emplace → ABC 变 A；M2 换 prev/next 序 → CBA；M3 删空动作早退 → 空 registry 建钩子；M4 对空 prev 调用 → bad_function_call；M5 去重 → 两次变一次
    test_heap_slot_audit.cppm   # 债-140 第三击①：描述符堆槽内容对账（恒等 / 清零 / 快照本身是零 / 陈旧地址 / 长度不符 五种现场两两可分）+ 第四击Ⓐ：烘入 mapping 对账（六种现场两两可分）
    test_mdi_rows.cppm           # ★M-0（§19.3）MDI 行表构建器：行序=候选序 + 前 12B 对账 Vk 结构 + stride 合法性 + 四条不变量反向用例（错误串两两不同）+ 配置键探针
                                 # + ★M-1a（§19.5）尺寸/偏移算术：🔴 argsOffset 与 rowBase 同源 + 07089/07090 合一闭式边界 + 容量少 1 字节必红
    test_mdi_shadow_emit.cppm    # ★M-1b（§19.2 D4 / §19.5）生效档采集判据：constexpr 桥（schema↔mdi_rows）+ 每级联一条 MDI + 同源 pair 闭式字面 + 混合形态/孔洞流/五档回落 + 行序=候选序
    test_mdi_direct_emu.cppm     # 债-140 §27 直派模拟（gfx1151 workaround，Mesa#16670）：三态裁决全表 + 保守上界网格 + 容量边界 + 组号→行号同源对账 + 空组早退 + 配置键
    test_tonemap_curve.cppm      # P1-F1 tonemap 曲线档：tonemap.curve 两态键（缺块保默认 / 两值命中 / 未知值 fail-fast 点名 / "agx" 也是未知值=不冒充 AgX）+ 出厂默认 = aces（红线锚的地基）+ 只有两档
    test_restir_di_stage2.cppm   # ReSTIR DI Stage 2：`rtgi.di` 默认/解析（显式 true / false / 缺块 / 空块，且不蕴含 restir/denoise）+ 运行期容量契约 diLightBufferBytesFor(capacity) / GpuLight stride=64 / 灯身份 hash（P2-I I1 去固定 16 槽）。**本刀无 shader 消费者** ⟹ 没有任何图像判据测得到它，这条是唯一机器判据
                                 # + ★M-1a（§19.5）尺寸/偏移算术：🔴 argsOffset 与 rowBase 同源 + 07089/07090 合一闭式边界 + 容量少 1 字节必红
    test_shader_mapping.cppm     # ★M-3T-a（§19.16）批 M mapping 过滤契约：🔴 无 task stage 不得判成解析失败（实踩：479 条误退全烘而终图逐位不变）+ task 声明进并集 + 三侧坏码流各触发 nullopt + 消费者侧条数与 running index 序
    test_shader_output_sig.cppm  # VUID-11148 判据面（2026-10-21 DGC execution set 修复）：fragment 输出签名只收 Output+Location + 声明序无关 + depth-only 空签名 + 坏码流哨兵 + 单/五输出必不同（合成 SPV，不读构建产物）
    test_meshlet_hand.cppm       # ★0.5-c UV 手性 CPU 参考 + 簇→三角寻址：闭式五形态锚点 + 跨簇偏移混淆四变异 + 8bit 断言 + 接线对拍
    test_uv_handedness.cppm      # 债-163：UV 手性公式的唯一实现（uv_handedness）的闭式判据——全仓唯一一份「对拍公式」（五形态锚点 + Lcg 随机三元组 vs 独立 double 手算）
    test_shadow_forward.cppm     # shadow.slang 选级 forward 提取式数学恒等（invVP 列叉积，5a-8c 回归，12.3d-C）
    test_ssr_viewproj.cppm       # 批 15.1 SSR 尾区 @723712：字节布局互逆 + 抖动口径闭式差量（fillSsrViewProj 接缝）
    test_ssr_params.cppm         # 批 15.1/15.3 SSR 尾区两 vec4 @723776/@723792：两源布局 + fillSsrParams 填值（radius 直传/四系数落槽/空场景透传）+ 出厂默认值 = 批 15.1 常量
    test_wet_params.cppm         # 批 15.2A 湿面尾区两 vec4 @723968/@723984：两源布局 + fillWetParams 填值（六系数落槽/两槽不互换/消融档透传）+ 出厂默认值六枚（strength=1.0 = 「默认开」拍板的钉）
    test_water_params.cppm       # 水面 v0：fillWaterParams 六个 vec4 逐字段 + 水位减渲染原点；planWater 落图（water_out + compute pass + tonemap redirect）+ compile；与 TAA/FSR/SSR/ao_apply 同链（读链头、插在其后/tonemap 前）+ 全链次序；缺 tonemap/depth/色输入的形状拒绝；默认关图里没有 water pass
    test_bloom_params.cppm       # HDR bloom（G1）：BloomTuning 默认值 + runtime.lua bloom 块解析（缺省/逐键/消融档/无扁平双读/键轨迹）；planBloom 落图（四附件 extentScale/四段 compute 链序/sizeFrom/storageImage/段间读写边/tonemap redirect）+ 幂等 + 静态表可解析 + 缺 tonemap/色输入拒绝；bloom+water 与 bloom+TAA/SSR 的链事实
    test_rtgi_params.cppm        # 2026-11-01 RTGI 网格参数尾区 @790016（4×vec4）：契约布局/区宽 + fillRtgiParams 填值（相对 origin = aabbMin − 渲染原点，double 域做差 / consume 与 aoInLighting 落槽 / 门关 +0）
    test_point_shadow_policy.cppm  # I2 Phase 1b：点光阴影策略区（PointShadowPolicyBlock，192B @1396992）布局/尾区派生 + pointShadowPolicyBlockOf 编码（off/rt 全零、三档码、覆盖容量夹取）
    test_point_shadow_evssm_data.cppm  # I2 Phase 3a：点光 EVSSM CPU 数据（图集布局数学/近平面/面矩阵约定/选灯排序/槽位映射/块填充/旧档零块/49 边界与逐 face draw 段）
    test_di_dynamic_shadow.cppm  # 光栅直接光阶段 3 批 3A：动态点光阴影槽（dynamicOnly 隔离/超预算溢出计数/逐面视锥+距离剔除/ownerSlot 排除）+ 判据 D7 shader 不回退 RT 射线与 diRaster 图事实接线
    test_point_evssm_math.cppm   # I2 Phase 3b：point_evssm_moments 源树契约（透视逆变换/push 指数/far 矩/无 5.5）+ 线性化镜像（端点/单调/往返/退化）+ 矩编码（far 身份/fp16 上界）+ mip 链段数与构造门
    test_evssm_math.cppm         # EVSSM 消费端公式数学契约（快路/零矩/far 矩恒等/单调/LBR，11.6d bug 回归）
    test_hi_z.cppm               # 共享 Hi-Z 深度金字塔纯数学层（mip 尺寸 / NPOT 保守降采样 / 非保守反向对照）+ RgBarrierPlan::levelCount 多-mip barrier 回归（docs/ssgi_gtao_plan.md 阶段 1 批 1A）
    test_upscale_params.cppm     # 阶段 3 自家上采样常量生产 + 静态表契约（kdxbase，零设备）：vendor 标量/SPD/RCAS/dispatch/相位槽黄金位模式（阶段 2 manifest spatial_static）、首帧/第二帧/重置状态机、tunables 单一来源、23 资源/8 pass/15 动作表与别名相位解析；变异红线见文件头
    test_upscale_optimizer.cppm  # 阶段 3B-2b-4 dev-only host 优化器纯逻辑契约（kdxbase，零设备）：SGD/Adam 一步与硬编码位对拍、注册表域 clamp、结构零梯度不动、非有限守卫、steps 上限、确定性、候选参数文本 6 键；变异红线见文件头
    test_upscale_own_graph.cppm  # 阶段 3 小步 C（纯 CPU）：自家 8 pass 图内骨架 planUpscaleOwn（23 附件规格表/8 pass 顺序与读写边/tonemap redirect/编译零警告）+ 关键 barrier（history 帧首提档/ping-pong readwrite/accumulate→rcas/SPD 写读）+ shader binding 槽位/号/方向与 push struct ≤128B + 幂等/互斥/缺锚拒绝面 + 反向锚（readwrite 进 inputs/漏写附件/删 history 写者）
    test_upscale_plan_lua.cppm   # 阶段 3A（纯 CPU，零设备）：aa.fsr 前向生产 owner 迁 Lua——生产 upscale_own_plan.lua 经真 LuaPlanProvider 与 C++ oracle planUpscaleOwn 落图逐项等价（32 ops/23 附件规格/8 pass 顺序与读写边/load-store 清值/tonemap redirect/编译零警告）+ 幂等/互斥/缺 tonemap/色输入/depth/velocity 同码拒绝 + 静态表移除（无 provider 解析为空、坏 provider 不回落）+ catalog provides/真装配不回归 + 交付图无训练/反向节点 + 反锚变异（错 usage/错锚/删节点必判不等）
    test_upscale_actions.cppm    # 阶段 3 小步 D（纯 CPU）：自家上采样清值决策（首帧/续帧/reset/相位/去重/整数格式 uint32 路径）+ discard 清单 + 相位单源/重建重置语义 + 8 pass state↔表↔shader↔binding 一致与无悬空绑定
    test_upscale_param_registry.cppm  # 阶段 2 参数注册表契约（纯 CPU，零设备）：条目唯一/默认对账（UpscaleTunables/FsrTuning）+ 合法域 + 可导分类/首期训练/存储归属 + shader 源码锚/公式数值对账 + 与现有 5 旋钮/常量集合完整性（不新增 fsr.tunables 键）+ 阶段 3B-2b-3 反向完备性声明表（首期 6 项）纯函数校验正反锚 + readout 槽位映射（含结构性零清单）
    test_math_view.cppm         # 阶段 1 数学视图声明层契约（纯 CPU，零设备）：ExtentSpec 16B 平凡可复制 static_assert + formatNameFor 全表正例/不支持组合反例 + 六个校验器正反锚（extent 三档 / 通道切片空槽与强制不可微 / 切片空洞重叠覆盖与两轴独立 / buffer 三形态与定点三档规则 / boundary op 五非空字段 / MathOp manualAdjoint 与边规则）；M1–M10 变异红线见文件头
    test_math_view_catalog.cppm # 阶段 1 第 2/3 小步 + Stage 4（债-242）数学视图图附件声明目录内建表 + 扩展注册面契约（纯 CPU，零设备）：G-buffer 5 + upscale Image 25（23 物理附件 + 2 双逻辑视图）= 30 Image / 1 Buffer 全表校验器通过 + viewName 唯一（31）+ 与 kGBufferAttachments / upscaleOwnAttachmentDescs 逐字段对账 + 多逻辑视图共享物理名断言 + find* 正反锚 + adjoint 逐表独立期望 + 扩展注册/注销/门牌追加/重复与空 id 拒绝；M1–M10 变异红线见文件头
    test_math_recipe.cppm       # pass 级 MathRecipe 声明层纯校验器契约（纯 CPU，零设备，OFF 可编译）：校验器正反锚（必填/唯一/枚举/相位成对/external 槽/adjoint manual⇔entry）+ decideRecipeMaterialize 幂等/拒绝决策表；M1–M3 变异红线见文件头（训练目录/编译器契约迁至 test_training_math_recipe.cppm）
    test_sensitivity_report.cppm # 数学视图阶段 2 第 1 步敏感度分类纯值模块（kdxbase，零设备）：阳性（真表 + readout + sharpness 链式因子闭式 4 active/2 structuralZero/ok=true）+ 反锚 1（错结构零声明 undeclaredZero / declaredZeroButNonzero）+ 反锚 2（坏 adjoint readout 置 0 与非 0 / readout[6..11] tailZero 失败）+ 反锚 3（图缺 pass → unreachable + missingPasses 点名）+ 反锚 4（非有限 / 无效 gradFieldIndex）；变异红线见文件头
    test_gtao.cppm               # GTAO 接入 ao 单生产者槽（docs/ssgi_gtao_plan.md 阶段 2 批 2A）：gtao_math 闭式真值/衰减/切片方向 + planGtao 形状/幂等/拒绝 + ao 槽互斥解析 + ao_producer 配置解析
    test_ssgi.cppm               # SSGI 接入 gi 单生产者槽（docs/ssgi_gtao_plan.md 阶段 3 批 3A）：ssgi_math 归一化/厚度命中/尺度不变 + planSsgi 形状/幂等/拒绝 + planSsgi+planSsr 次序自证 + gi 槽互斥解析 + gi_producer 配置解析
    test_ssgi_temporal.cppm      # SSGI 阶段 3 批 3B：VelocityConsumer::Ssgi 接线（aa=off + gi_producer=ssgi 拉起 velocity / baked 不拉起）+ ssgi_math 时域相位/重投影权重/variance clamp/累积 + 空间 à-trous 联合双边权重
    test_sphere_light.cppm       # 球形区域光纯数学层（docs/raster_di_plan.md 阶段 1 批 1A 判据 D5）：radius<=0 逐位退化 + 地平线 ±h C0/C1 连续 + 单调性与 specNorm∈(0,1] 半径递减 + MRP 代表点闭式 + 极端输入无 NaN/Inf/负值
    test_di_tile.cppm            # 光栅直接光 Tiled 光源剔除（docs/raster_di_plan.md 阶段 1 批 1B-1）：diTileGridExtent/diTileBufferWordCount 边界 + diBuildTileFrustum 自动定向与角序无关 + diSphereIntersectsTileFrustum 正反例/边界相切 + planDiRaster 形状/幂等/拒绝（含阶段 3 批 3B light 的 hi_z 读边）
    test_di_contact_shadow.cppm  # 光栅直接光阶段 3 批 3B：diPointContactRange/Thickness 闭式夹取单调零值 + diSelectTop2ContactLights 空/单/多/同分确定性/非正分过滤 + 源树接线（binding 85 / diTileListActive 早退 / D8 透明不消费）
    test_static_point_shadow.cppm # 静态点光八面体阴影图集（docs/raster_di_plan.md 阶段 2 批 2A）：八面体编解码轴向/网格/卦限往返 + selectStaticPointShadowLights 严格过滤/分层/meta/normalBias 夹取 + 缓存键逐字段敏感 + 48B 头磁盘缓存命中/缺失/篡改拒绝删除/换 key 清理 + StaticPointShadowEntry 16B 契约
    test_di_contract.cppm        # 《光栅直接光计划》阶段 0 批 0A：LightMobility Static/Dynamic（默认/显式/自动/非法/GpuLight.position.w 编码/VFX 闪光 Dynamic）+ di 单生产者语义槽（di.raster vs di.restir 互斥、与 gi/ao 三槽正交任意组合）+ di_producer 配置解析与 effectiveDiRestir 真值表
    test_layout_drift.cppm       # 图外布局对账护栏的判定 + 值可读化（批 14.4b 步 2：IZB/FSR 两处护栏收成单点）
    test_gpu_profiler_time.cppm  # 债-87 GPU 时间戳换算口径：tick 差求时长 / 纪元自检平移量与阈值边界（实机 golden）
    test_device_primitives.cppm      # gpu 套件回读原语：clear 逐像素 / 整数回环 / UNORM 量化 / 拷贝保真
    test_device_primitives_impl.cppm # 设备夹具实现（partition impl unit）
    test_conservative_mesh.cppm      # gpu 套件 11.3-1b 成败门：保守光栅 × mesh shader × RADV（含 EDS3 动态态）
    test_izb_create.cppm             # gpu 套件 11.3-1c：IZB grid-of-lists 原子创建 + early-Z priming
    test_izb_mask.cppm               # gpu 套件 11.3-1d：光空间保守光栅 × IZB 走链 mask 判定
    test_izb_engine_contract.cppm    # gpu 套件 11.3 补账：引擎真 SPV 的 ndc 口径/字节偏移/guard 契约
    test_mip_gen_chain.cppm          # gpu 套件 债-137：引擎真 mip_gen.comp.spv 的降采样采样点（0.5 而非 0.25）
                                     # —— 棋盘/水平梯度/垂直梯度三条（后两条是对称对，只改对一轴必红）
    test_env_prefilter_lod.cppm      # 债-145 ①：引擎真 env_prefilter.comp.spv 的**逐样本 LOD 标度**判据
                                     # —— 判据 ⓪（纯 CPU，不在 gpu 套件）+ J1/J2 角剖面对拍（gpu 套件）
    test_rt_assembly.cppm          # gpu 套件 RTGI 批 1 刀 1：BLAS/TLAS 装配 + ray query 命中事实 vs CPU 闭式
                                     # —— Q1…Q7 的读数（自建带 RT 能力的 device，引擎侧零改动）
                                     # —— 棋盘/水平梯度/垂直梯度三条（后两条是对称对，只改对一轴必红）
     test_rtgi_tlas.cppm            # RTGI 批 2 刀 3（**纯 CPU**，零设备）：TLAS 装配里"今天所有判据面都看不见"的那三条
                                      # —— 转置五形态逐格闭式（含"不转置必红"的非对称形态 + 对称形态枚数绊线）
                                      # —— 实例数组下标 = objectSlot（乱序输入；地址按 assetId 查、世界矩阵按槽放）
                                      # —— 五条拒绝（空/重复槽/空洞/越表/零地址）+ 错误消息两两不同 + 合法形态不误报
                                      # —— 四枚实例常量钉值 + 与 vk 位域读回对账（mask 清零 = 射线一条不中）
                                      # —— 首帧对账读数（相同=0 / 单槽定位 / 未写跳过 / 越表计数 / worstSlot 确定性）
    test_rtgi_probe.cppm             # RTGI 批 2 刀 4（**纯 CPU**，零设备）：ray query 命中探针的射线生成/闭式/编码/统计
    test_rtgi_bake.cppm              # RTGI 批 2 刀 5（**纯 CPU**，零设备）：SH9 探针网格的格点阵/golden 前缀性/坏形态扫描 + SH 约定源树对账
    test_rtgi_grid_bounds.cppm       # RTGI 探针网格 AABB 自动推导（**纯 CPU**，零设备）：AABB 变换/并集/padding + 显式>派生>默认优先级 + 成对 AABB 键解析
    test_rtgi_specular_bake.cppm     # C2c-2/3（**纯 CPU**，零设备）：rtgi.specular 配置/参数合法域/mip 尺寸/header flags + 镜面三 shader 源树契约
    test_rtgi_specular_probe.cppm    # C2c-0（**纯 CPU**，零设备）：镜面探针覆盖半径闭式（各向异性/退化/缩放）+ 探针表顺序/位置/首层号/flags/pad/坏长度拒绝
    test_rtgi_cache.cppm             # W-C4（**纯 CPU**，零设备）：RTGI 网格烘焙持久缓存——键 11 组逐组换键/设备地址不改键/独立 golden + payload 往返逐位/原子写无 tmp/覆盖写 + 坏文件全形态拒并删（magic/版本/头长/键/组/形状/长度/校验和）+ miss 变化组归因 + 旁路（动态几何/显式冷跑/env）+ 命中仍装配并跳过 bakeOnce/dump + gate 强制冷跑源树契约
    test_rtgi_emissive.cppm          # P2 自发光烘焙（**纯 CPU**，零设备）：面积分层样本/确定性/变换/退化拒绝 + scene data 消费门位
    test_rtgi_surface_probe.cppm     # RTGI 表面探针阶段 1（**纯 CPU**，零设备）：LCG 首步闭式 / 均匀球面单位长与 z 覆盖 / 种子射线数量+确定性+抖动落格 / 去重正反两半（同点合、远点留、对角邻格、越界、坏法向、消融档、输出序确定）/ 法向分档 / 绝对记录（normal 不加原点）/ 落盘头 encode↔decode 往返 + 六类坏头全拒
    test_rtgi_surface_bake.cppm      # RTGI 表面探针阶段 2（**纯 CPU**，零设备）：surfaceBakeRays 原点**位型**逐位 = pos（±0.0 钉住"零算术"）+ dir = golden(i) 同序 + 探针主序/数量 + 确定性（两次调用 & 分批切片拼接逐字节同）/ cells 落盘头 encode↔decode 往返（count/cellFloats/raysPerProbe 自描述 + payload 逐字节）+ 七类坏头全拒（magic/version/cellFloats/reserved/截断/多尾/头不足）
    test_rtgi_surface_consume.cppm     # RTGI 表面探针阶段 3（**纯 CPU**，零设备）：消费端契约布局闭式（144=16×9）/ 建表（记录逐位+pad 0、meta 闭式、同格下标序、每格容量 8 第 9 枚溢出、上角钳位、dims≥1、四类输入守卫反例）/ 查询镜像（单探针 sh9 闭式、出格/全背向回退 + 反向对照、距离帽两侧、权重 dot²/(d²+eps) 闭式、候选上界按扫描序截断）/ 覆盖自检（正常 0 洞、清空格=全员、溢出丢弃≠洞）/ 确定性逐字节 / sh9 转录 y,z,x 序与负值钳制
    test_rt_gt_sky.cppm              # GT 刀 6-B（**纯 CPU**，零设备）：采样表打包/探针收窄/cell 字段映射/自证与遮挡统计 + 求积误差读数（每条带阳性锚点）
    test_rtgi_sky_nee.cppm           # 门 rtgi.sky_nee 的**产品函数面**（**纯 CPU**，零设备）：合成表自检（20·4^level / ΣΩ=4π / 每格 Ω>0 抓退化格）/ top-1 挑格与通量占比闭式 + 方向走「平面→顶点」往返 / 均匀天空自动禁用（80 格 < 10%）/ 阈值 `>=` 边界（Ω=1 才逐位精确）/ 坏表三形态不抛 / B-only 表逐字节只差 A 格 meanRGB / 门关零副本 / 🔴 它同时是**日志的判据**（两条分支各跑一次 info——本仓 {fmt} v12 无 `%` 型，`{:.1%}` 运行期抛，已抓到过一次真 bug）
    test_rtgi_sky_nee_estimator.cppm # 门 rtgi.sky_nee 的**估计量代数面**（**纯 CPU**，零设备）：格重心闭式 (±1,±1,±1)/√3 + 退化格零向量 + **绕序翻方向** / 🔴 固定种子蒙特卡洛无偏性（八分格闭式真值 100.75，实测 σ 先对闭式 σ 自证量具）+ **故意选错格仍无偏**（无偏性不依赖选格的机器表述）+ **均匀天空方差恰为 0**（自动禁用是最优而非妥协）/ π 契约超出量对拍 100·(π−1) + shader 侧 π 字面量零枚源树对账（**剥注释后**计数）
    test_restir_gi.cppm # 门 rtgi.restir（ReSTIR GI 第 1 段）的 **reservoir 估计量代数面**（**纯 CPU**，零设备）：闭式 (★) L = L̂·mean(lum Lᵢ)/lum(L̂) 的三条推论（常数天空恰为 1 / 常数 baseColor 恰为该色 / 变亮度下 lum 输出 = 候选亮度均值，期望值**不经 reservoir 任何一步**独立算）+ π 在全链相消（pdfScale 1 vs 1/π 逐位同，**且**逐候选重标定必须改变结果 = 对称判据的另半边）+ 🔴 反向锚点「确定性大者胜破坏色度无偏」（配对样本差：随机版残差 <0.02、大者胜版 >0.05 且大 5 倍 = 旧 spike 全图压暗 9.5% 的机制）+ 源树对账（π 字面量零枚 / init 必须 import rtgi_hemi 且**不许**有 kR2Alpha 实现体 / resolve **不许** import scene / 两条 pass 不许自己摸 reservoir 的 .w 通道）
    test_restir_gi_algebra.cppm # gpu 套件：**真 `restir_gi.slang`** 的设备端代数（不是 CPU 副本）——测试 shader import 引擎模块，1 case/线程跑 Make 三态 / Combine 选中与不选中 / Finalize basic+bias+零分母 / Shade+Empty / Pack 与 Unpack 两个方向的通道映射；每条用例先回读哨兵自证，再逐 16 槽对拍
    test_temporal_reprojection.cppm # 重投影共享纯数学（阶段 A）：CPU 源树契约（helper 零 binding/不 import scene、mulM 与 y 翻转逐字同源、四消费者迁移无旧式、阈值量化仍在原位）+ gpu 套件 **真 `temporal_reprojection.slang`** 的逐位探针（同一组合成输入 vs 独立 C++ 契约实现；哨兵自证）
    test_material_lobes.cppm # W-A1 材质光瓣分账：CPU 镜像闭式（金属/电介质/玻璃/植被/unlit/水/边界 clamp/水膜 amount=0 零位恒等）+ 源树契约（零 binding/不 import scene/单一派生点/transmissionF0 单一来源/枚举逐值）+ gpu 套件 **真 `material_lobes.slang`** 的逐位探针（同一组合成输入 vs 独立 C++ 契约实现；哨兵自证）
    test_scene_radiance_field.cppm # W-C1 统一场景辐亮度场契约：CPU 源树契约（零 binding/零 import/不重定义既有场类型/头部 16 与探针 8 个标量字段逐名/常量锚点/uvw 与 rtgi_volume_field 同式）+ 生成物 sizeof/offsetof 手算闭式 + gpu 套件 **真 `scene_radiance_field.slang`** 的 uvw/tap 逐位探针（独立 C++ 契约实现；哨兵自证）
    test_rtgi_specular_prefilter.cppm  # C2c-3 gpu 套件：引擎真 box/prefilter SPV 在 cube-compatible atlas 上的盒式链/预滤波源视图隔离/层号回读
    test_specular_field.cppm  # C3d cpu 套件：镜面场查询入口/绑定 75..80/四消费者同入口/管线映射与回退汇总源树契约
    test_specular_cube_array.cppm  # C2c-0 gpu 套件：TextureCubeArray 可行性探针——cube-compatible RGBA16F 图（2 探针×6 面×3 mip）经 RWTexture2DArray 逐 mip 写入/布局转换/同图 eCubeArray sampled 视图经 descriptor heap + shader object 采样回读；CPU 期望由 env_sh::cubeFaceDir 独立闭式算；imageCubeArray 缺位时 REQUIRE 红并提示回退 2D atlas
    test_rt_gt_pixel.cppm            # GT 逐像素 direct（**纯 CPU**，零设备）：oct 法线解码对拍 / readback 字节 → RT 原点空间输入（double 域减法）/ 非有限与负值统计 / 32B 落盘头
                                      # —— probeRayBasis 两个闭式姿态（identity + 45° 俯角）+ aspect 钉带 + 退化早退
                                      # —— probeRayAt 四角逐分量闭式（y 翻转口径 + 非 1 宽高比各钉一处）+ 中心行 ndcY 恰 0
                                      # —— probePlaneDistance 一正一反成对（proc_scene 中心整链 6.5121660 手算）
                                      # —— 调色板前 9 色互异（免费强判据载体）+ miss 黑 + 取模确定性；距离灰度单调
                                      # —— analyzeProbeHits 合成场景（直方图/dominant 同计数取小/越界/planeMatch/中心越界防御）
    test_rtgi_l1_normals.cppm      # RTGI L1 共享 10 法向（**纯 CPU**，零设备）：形状/单位长度/前 6 条 ±轴逐位/后 4 条四面体 + 1/√3 字面量与运行时 1.0/std::sqrt(3.0) 的逐位对账（引擎 g_normals 与工具行序契约的数值唯一出处）
    test_rt_gt_probe.cppm          # GT 同探针 direct（**纯 CPU**，零设备）：KDXGTP1 32B 头逐字节对账（floatsPerPair=6/payloadBytes=对数×24）/ 长度不符=空表不截断 / 非有限·负值·全零计数 / 总 E = E_sky+E_bounce 口径
    test_mdi_drawindex.cppm          # gpu 套件 MDI 门：DrawIndex 语义 × stride16 × 零计数不跳号（docs/mdi_plan.md §6）
    test_mdi_task_probe.cppm         # gpu 套件 ★M-2 task 路机制探针：DrawIndex 只在 task 入口 + payload 通路自证 + 守卫 mesh 毒化检测器（docs/mdi_plan.md §19.12）
    test_meshlet_geometry.cppm       # gpu 套件 ★1-a0：簇产物 4 段 GPU 上传的设备级逐字节回读校验
    test_meshlet_shadow_args.cppm    # gpu 套件 ★M-1a（§19.5）：MDI 行表 GPU 载体的**设备侧往返** + 🔴 argsOffset↔rowBase 同源的自证回路（一次真 MDI 展开 + 孔洞行阳性对照）
    test_descriptor_heap_ubo.cppm    # gpu 套件能力 spike：resource heap 能否放 eUniformBuffer 并被 ConstantBuffer<T> 读（+ binding→槽机制证伪）；dheap 4/5 = StructuredBuffer 元素 stride 8/44 设备端往返（R3 撤销条件第 2 条）
    test_render_target_cache.cppm    # gpu 套件 RT 缓存多描述符：跨重建槽复用（EVSSM 矩图迁入的结构性收益）+ 逐项独立领号 + 预发号不重复领 + 规格漂移报错不动已有附件
    test_render_graph_lifetime.cppm  # 长程计划 §P4a（只分析）：生产装配（仓库 configs）下逐附件生命周期/首末 pass/读写者/字节估算 + 结构排除面 + 可别名分组（保守=同格式同尺寸 / 上限=同尺寸同 bpp）与理想/贪心上界；完整表经 KDX_RG_LIFETIME_OUT 落盘，日常只跑不变量
)

# 阶段 4b：`KDX_TRAINING=OFF` 不编训练测试（test_training_*.cppm 导入 kdxsub_training 模块，
# OFF 无该目标）；`KDX_TEST_SOURCES` 全表保留给下方归属完整性闸门（磁盘文件仍登记）。
set(KDX_TEST_BUILD_SOURCES ${KDX_TEST_SOURCES})
if(NOT KDX_TRAINING)
    list(FILTER KDX_TEST_BUILD_SOURCES EXCLUDE REGEX "^test_training_.*\\.cppm$")
endif()

# ── 测试归属完整性闸门（与 kdx/CMakeLists.txt 的引擎模块闸门同款理由）────────────
# 磁盘上每个 `test_*.cppm` 必须**恰好登记一次**。漏登记**不会有人红**：那个文件只是不再
# 编译，而 "663 passed" 与 "680 passed" 在门禁眼里一样绿 —— 少了东西同样让判据失效而
# 不出声。2026-10-20 实测踩到（债-140 第四击批）：一次批量编辑把已存在的条目整行吞掉
#（替换而非追加），configure 与 `just gates` 四道全绿，17 条用例静默消失，
# 直到对比测试总数才发现。反向（清单有、磁盘无）CMake 自己会报 "Cannot find source
# file"，不必重复。
file(GLOB KDX_TEST_FILES_ON_DISK CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/test_*.cppm")
# 非用例 TU：支撑模块挂 kdx_test_support（见下方 target_sources），不进 KDX_TEST_SOURCES
set(KDX_TEST_NON_CASE_FILES test_support.cppm)
set(KDX_TEST_REGISTERED_ABS "")
# 🔴 `IN LISTS` 后面接的是**变量名**而不是值：写成 ${KDX_TEST_NON_CASE_FILES} 会去找一个
# 名叫 `test_support.cppm` 的变量（恒空）⟹ 闸门反过来误报（本批实测踩过）。
foreach(_t IN LISTS KDX_TEST_SOURCES KDX_TEST_NON_CASE_FILES)
    list(APPEND KDX_TEST_REGISTERED_ABS "${CMAKE_CURRENT_SOURCE_DIR}/${_t}")
endforeach()
set(_test_unregistered "")
foreach(_f IN LISTS KDX_TEST_FILES_ON_DISK)
    if(NOT _f IN_LIST KDX_TEST_REGISTERED_ABS)
        list(APPEND _test_unregistered "${_f}")
    endif()
endforeach()
if(_test_unregistered)
    string(REPLACE ";" "\n    " _test_pretty "${_test_unregistered}")
    message(FATAL_ERROR
        "以下测试 TU 未登记进 tests/CMakeLists.txt 的 KDX_TEST_SOURCES：\n    ${_test_pretty}\n"
        "它现在**根本不编译**，而 `just test` 依旧全绿 —— 用例数会静默变少。"
        "加进去时顺手写一行「测什么」的说明（本清单每条都带）。")
endif()


# ─── 11.3-1b 探针 SPIR-V（izb_spike mesh/frag，测试专用不入引擎 SPV 面）──────
# 复用 cmake/KdxSlang.cmake（SLANG_FLAGS 唯一声明点，勿在此内联 flag）；本目录
# include 后 GEN_DIR = build/tests/generated_shaders，与引擎产物分目录。
# 产物经 target_sources 挂进 kdx_tests 依赖（与 kdx 可执行挂 SPV 同款做法）。
include(${CMAKE_CURRENT_SOURCE_DIR}/../cmake/KdxSlang.cmake)
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/izb_spike.mesh.slang" IZB_SPIKE_MESH_SPV)
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/izb_spike.frag.slang" IZB_SPIKE_FRAG_SPV)
# 11.3-1c：IZB 创建 + priming compute（grid-of-lists spike）
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/izb_create.comp.slang" IZB_CREATE_SPV)
# RTGI 批 1 刀 1：ray query 命中事实探针（tests/shaders/rt_hit.comp.slang，不入引擎 SPV 面）
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/rt_hit.comp.slang" RT_HIT_COMP_SPV)
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/izb_prime.comp.slang" IZB_PRIME_SPV)
# 11.3-1d：光空间遮挡三角（mesh）× IZB 走链 mask（frag）
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/izb_mask.mesh.slang" IZB_MASK_MESH_SPV)
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/izb_mask.frag.slang" IZB_MASK_FRAG_SPV)
# MDI DrawIndex 探针（docs/mdi_plan.md §6）：一列一 draw，列号来自 rowBase+DrawIndex、
# 像素值来自 args 行 word[3]——两条信息同源自证（tests/test_mdi_drawindex.cppm）
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/mdi_spike.mesh.slang" MDI_SPIKE_MESH_SPV)
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/mdi_spike.frag.slang" MDI_SPIKE_FRAG_SPV)
# per-draw groupCount 探针（列=row*3+gid.x、值=tag+gid.x）——Phase A 的 1591 draw 各有不同
# groupCount，这条才真正担保"GPU 逐 draw 读到自己那行的 x"
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/mdi_groups.mesh.slang" MDI_GROUPS_MESH_SPV)
# ★M-1a（docs/mdi_plan.md §19.5）行表载体的 DrawIndex↔行 探针：24B 行 × ring×2 一张 buffer ×
# 两个数据字段（word[3]/word[4]）——🔴 判据是「argsOffset 与 rowBase 同源」，截图看不见（tests/test_meshlet_shadow_args.cppm）
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/mdi_shadow_rows.mesh.slang" MDI_SHADOW_ROWS_MESH_SPV)
# ★M-2 task 路机制探针（docs/mdi_plan.md §19.12）：DrawIndex 只在 task 入口声明、行信息经
# payload 交给 mesh（mesh 侧完全不碰 DrawIndex）+ 守卫 mesh（不声明 DrawIndex 的后续直接
# draw = STRIX 毒化检测器）。🔴 task/mesh 刻意分模块编译——slang#10123：同模块 payload 变量
# 复制成两份，spirv-val 放行而 NVIDIA 实测越界读（合并 = 测成编译器缺陷，判据作废）。
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/mdi_task_probe.task.slang" MDI_TASK_PROBE_TASK_SPV)
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/mdi_task_probe.mesh.slang" MDI_TASK_PROBE_MESH_SPV)
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/mdi_task_probe_guard.mesh.slang" MDI_TASK_PROBE_GUARD_MESH_SPV)
# 批 M mapping 过滤用例（tests/test_shader_mapping.cppm）的 task 判据产物：唯一职责 = 声明一个
# tests 里所有 mesh/frag 都不声明的 binding 3，好让"task 的声明漏进/漏出并集"两种实现给出不同集合。
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/mapping_task.task.slang" MAPPING_TASK_TASK_SPV)
# descriptor heap × UBO 能力 spike（tests/test_descriptor_heap_ubo.cppm）：
# 主判据体 + 阳性对照体（同 binding/同 heap，只差读哪个成员/索引）
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/dheap_ubo.comp.slang" DHEAP_UBO_COMP_SPV)
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/dheap_ubo_wrong.comp.slang" DHEAP_UBO_WRONG_COMP_SPV)
# StructuredBuffer 元素 stride 设备端往返（R3 撤销条件第 2 条，git:docs/archive/constantbuffer_迁移计划.md
# §8.4）：stride 8 与 **44**（非 16 倍数的奇数 stride）；主判据读元素 1/2，阳性对照读元素 0
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/dheap_stride.comp.slang" DHEAP_STRIDE_COMP_SPV)
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/dheap_stride_wrong.comp.slang" DHEAP_STRIDE_WRONG_COMP_SPV)
# ReSTIR GI 代数探针（tests/test_restir_gi_algebra.cppm）：测试 shader `import restir_gi;`
# 用的是**引擎真模块**（kdx/shaders/restir_gi.slang），故走 compile_slang_imports 多给一条
# `-I`；dep 显式列 restir_gi.slang 与 rtgi_units.slang，改任一份必须重编测试 SPV（否则拿到
# 过期代数，红/绿都无意义 —— rtgi_units 是 op14 那条测度口径判据的依赖）。
compile_slang_imports("${CMAKE_CURRENT_SOURCE_DIR}/shaders/restir_gi_algebra.comp.slang"
    RESTIR_GI_ALGEBRA_SPV "${CMAKE_SOURCE_DIR}/kdx/shaders"
    "${CMAKE_SOURCE_DIR}/kdx/shaders/restir_gi.slang"
    "${CMAKE_SOURCE_DIR}/kdx/shaders/rtgi_units.slang"
    "${CMAKE_SOURCE_DIR}/kdx/shaders/rtgi_denoise_shape.slang"
    "${CMAKE_SOURCE_DIR}/kdx/shaders/rtgi_signal_grid.slang"
    "${CMAKE_SOURCE_DIR}/kdx/shaders/rtgi_di_light.slang"
    "${CMAKE_SOURCE_DIR}/kdx/shaders/rtgi_di_reservoir.slang"
    "${CMAKE_SOURCE_DIR}/kdx/shaders/point_light_model.slang")

# 重投影纯数学探针（tests/test_temporal_reprojection.cppm）：测试 shader import 引擎真模块
# `temporal_reprojection.slang`。它不 import scene（零 binding），所以这里只列它自己一条 dep：
# 改 helper 必须重编本探针 SPV，否则对拍的是过期数学，红/绿都无意义。
compile_slang_imports("${CMAKE_CURRENT_SOURCE_DIR}/shaders/temporal_reprojection.comp.slang"
    TEMPORAL_REPROJECTION_COMP_SPV "${CMAKE_SOURCE_DIR}/kdx/shaders"
    "${CMAKE_SOURCE_DIR}/kdx/shaders/temporal_reprojection.slang")

# 材质光瓣分账探针（tests/test_material_lobes.cppm）：测试 shader import 引擎真模块
# `material_lobes.slang`（零 binding、不 import scene）⟹ 只列它自己一条 dep：改契约必须重编
# 本探针 SPV，否则对拍的是过期公式，红/绿都无意义。
compile_slang_imports("${CMAKE_CURRENT_SOURCE_DIR}/shaders/material_lobes.comp.slang"
    MATERIAL_LOBES_COMP_SPV "${CMAKE_SOURCE_DIR}/kdx/shaders"
    "${CMAKE_SOURCE_DIR}/kdx/shaders/material_lobes.slang")

# 场景辐亮度场契约探针（tests/test_scene_radiance_field.cppm）：测试 shader import 引擎真模块
# `scene_radiance_field.slang`（零 binding、零 import）⟹ 只列它自己一条 dep：改契约必须重编
# 本探针 SPV，否则对拍的是过期数学，红/绿都无意义。
compile_slang_imports("${CMAKE_CURRENT_SOURCE_DIR}/shaders/scene_radiance_field.comp.slang"
    SCENE_RADIANCE_FIELD_COMP_SPV "${CMAKE_SOURCE_DIR}/kdx/shaders"
    "${CMAKE_SOURCE_DIR}/kdx/shaders/scene_radiance_field.slang")
compile_slang_imports("${CMAKE_CURRENT_SOURCE_DIR}/shaders/scene_radiance_field_math.comp.slang"
    SCENE_RADIANCE_FIELD_MATH_COMP_SPV "${CMAKE_SOURCE_DIR}/kdx/shaders"
    "${CMAKE_SOURCE_DIR}/kdx/shaders/scene_radiance_field.slang")
# C2c-0 TextureCubeArray 可行性探针（tests/test_specular_cube_array.cppm）：
# 写侧逐一 mip 的 RWTexture2DArray storage 视图（不 import）；读侧 import 引擎真模块
# scene_radiance_field.slang 用新纯函数生成方向并以 TextureCubeArray 采样（同图）。
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/specular_cube_write.comp.slang"
    SPECULAR_CUBE_WRITE_COMP_SPV)
compile_slang_imports("${CMAKE_CURRENT_SOURCE_DIR}/shaders/specular_cube_sample.comp.slang"
    SPECULAR_CUBE_SAMPLE_COMP_SPV "${CMAKE_SOURCE_DIR}/kdx/shaders"
    "${CMAKE_SOURCE_DIR}/kdx/shaders/scene_radiance_field.slang")
compile_slang("${CMAKE_CURRENT_SOURCE_DIR}/shaders/specular_atlas_fill.comp.slang"
    SPECULAR_ATLAS_FILL_COMP_SPV)

# ─── 测试支撑模块 ─────────────────────────────────────────────────────────
# doctest 头（GMF）+ 共享断言宏 + **确定性采样器**。确定性是硬要求：历史教训
# 元模式「验证工具自己错」——属性测试用真随机时，失败无法重跑，"上次跑过"也不等于
# "这次验的是同一组输入"。固定种子 LCG 让失败可重放。
# 单独成模块而非 .hpp：测试代码与项目同走 C++20 modules 工具链（AGENTS.md 模块优先）。
add_library(kdx_test_support STATIC)
target_sources(kdx_test_support PUBLIC
    FILE_SET CXX_MODULES
    FILES test_support.cppm
)
target_compile_features(kdx_test_support PUBLIC cxx_std_23)
# 不在 target 上 -D DOCTEST_CONFIG_IMPLEMENT*：doctest 默认就是"只有声明"，而各测试 TU
# 需要**注册** TEST_CASE（须 `#define DOCTEST_CONFIG_IMPLEMENT`）、test_main 需要出
# main（须 `_WITH_MAIN`）——都由各自文件在 GMF 里按需定义。若在 target 上 -D，会与文件
# 内的 #define 撞出 macro redefined 警告（-Werror 直接挂）。
target_include_directories(kdx_test_support SYSTEM PUBLIC ${DOCTEST_INCLUDE_DIRS})
target_link_libraries(kdx_test_support PUBLIC doctest::doctest kdxstd)
# 🔴 必须带 GLM 宏（清单在顶层 `KDX_GLM_DEFINES`，债-147）：本库 link 的是 **kdxstd**，
# 而宏挂在 **kdxbase** 上 ⟹ 不显式加就**不继承**。实测漏掉时本库是唯一一个「真 include glm
# 却不受管」的引擎侧 TU，而 `eyePlanes` / `frustumCorners` 这些共用几何 helper 的产出正是
# 各测试的**期望值来源**——helper 里若静默收窄，测试会跟着一起错而不报。
target_compile_definitions(kdx_test_support PUBLIC ${KDX_GLM_DEFINES})

add_executable(kdx_tests)
target_sources(kdx_tests PUBLIC
    FILE_SET CXX_MODULES
    FILES ${KDX_TEST_BUILD_SOURCES}
)
target_compile_features(kdx_tests PRIVATE cxx_std_23)
# 探针 SPV 挂进依赖（add_executable 之后；与 kdx 可执行挂 SPV 同款做法）
target_sources(kdx_tests PRIVATE ${IZB_SPIKE_MESH_SPV} ${IZB_SPIKE_FRAG_SPV}
    ${IZB_CREATE_SPV} ${IZB_PRIME_SPV} ${IZB_MASK_MESH_SPV} ${IZB_MASK_FRAG_SPV}
    ${MDI_SPIKE_MESH_SPV} ${MDI_SPIKE_FRAG_SPV} ${MDI_GROUPS_MESH_SPV}
    ${MDI_SHADOW_ROWS_MESH_SPV}
    ${MDI_TASK_PROBE_TASK_SPV} ${MDI_TASK_PROBE_MESH_SPV} ${MDI_TASK_PROBE_GUARD_MESH_SPV}
    ${MAPPING_TASK_TASK_SPV}
    ${DHEAP_UBO_COMP_SPV} ${DHEAP_UBO_WRONG_COMP_SPV}
    ${DHEAP_STRIDE_COMP_SPV} ${DHEAP_STRIDE_WRONG_COMP_SPV}
    ${RESTIR_GI_ALGEBRA_SPV}
    ${TEMPORAL_REPROJECTION_COMP_SPV}
    ${MATERIAL_LOBES_COMP_SPV}
    ${SCENE_RADIANCE_FIELD_COMP_SPV}
    ${SCENE_RADIANCE_FIELD_MATH_COMP_SPV}
    ${SPECULAR_CUBE_WRITE_COMP_SPV}
    ${SPECULAR_CUBE_SAMPLE_COMP_SPV}
    ${SPECULAR_ATLAS_FILL_COMP_SPV}
    ${RT_HIT_COMP_SPV})
# 链接面：kdxbase 之外**也**链 kdxgfx/kdxscene/kdxframe（批 12.2d）。
#
# 为什么不只链 kdxbase（那样测试二进制里 Vulkan 符号恒 0，看起来更干净）：
# **「import kdxvk」是编译期依赖，「需要一个 VkDevice」才是运行期依赖**，两者不是一回事。
# render_graph / state_kit / frame_draw_list 都 import kdxvk（要 `vk::Format` 等类型），
# 但它们的逻辑是纯计算 —— compileRenderGraph 推导 barrier、StateKit 搭九段状态表，
# 一个设备都不碰。把它们挡在门外等于"因为类型依赖里有 Vulkan，所以不许测"，
# 那正是 12.1→12.2c 一直在纠正的那个混淆。
#
# 代价（明确记录，不假装没有）：测试二进制现在**链接**了 Vulkan/SDL3/VMA/imgui，
# `nm` 不再是 0。保住的是**运行期**性质 —— 默认的 `just test` 只跑无设备子集
# （`--test-suite-exclude=gpu`），那批一条设备路径都不碰，仍是毫秒级；需要设备
# 的那批写在 `TEST_SUITE("gpu")` 里，由 `just test-all` 显式跑。
# 判别 = doctest 测试套件（本构建 TEST_CASE 宏只接受一个参数，tag 形态不存在），
# 不是 tag，也不是链接面。
target_link_libraries(kdx_tests
    PUBLIC kdx_test_support kdxbase kdxgfx kdxscene kdxframe kdxgame kdxeditor
           kdxsub_contracts kdxsub_playground kdxsub_graph_contracts kdxsub_graph_compiler kdxaudio_host kdxrpc_host
    PRIVATE Vulkan::Vulkan GPUOpen::VulkanMemoryAllocator SDL3::SDL3 imgui::imgui
            nlohmann_json::nlohmann_json)  # test_burst_protocol 的入参类型（kdxbase 里是 PRIVATE，不传递）
# 图像编解码/tinygltf 随 kdxbase 传递（静态库 PRIVATE 链接经 $<LINK_ONLY:…> 保序），
# 这里不重复列出。

# 设备级用例的开关：默认 `just test` 跑无 tag 子集（无 GPU、无窗口、毫秒级）；
# `just test-all` 加 --gpu 跑全部，含 [gpu] 用例。
# 刻意**不做**"无设备就 skip"——静默跳过是假绿，正是本项目反复吃亏的那类事
# （"上次跑过"≠"这次验的是同一组输入"）。[gpu] 用例在无设备机器上必须**响亮失败**。
target_compile_definitions(kdx_tests PRIVATE KDX_TESTS_HAVE_GPU_TESTS=1)
# 1b 探针 SPIR-V 绝对路径（构建产物目录；测试读文件建 shader module，spv 缺失 = 响亮失败）
target_compile_definitions(kdx_tests PRIVATE KDX_TEST_SHADER_DIR="${CMAKE_CURRENT_BINARY_DIR}/generated_shaders")
# 11.3 补账：引擎**真产物**目录（izb_engine_contract 测的就是这份 SPV 本体——测
# spike 副本会重演「两份实现漂移」的 1c 盲区，2026-10-02 ndc 镜像 bug 实证）。
target_compile_definitions(kdx_tests PRIVATE KDX_ENGINE_SHADER_DIR="${CMAKE_BINARY_DIR}/kdx/generated_shaders")
# compute-push 生成物的**源树路径**（tests/test_compute_push_layout.cppm 的总数锚与反向锚要数
# 产物文本里的 `export struct`）。「恰好 8 个 struct」「没有 MeshletCullPush」这两条在 C++ 类型
# 层面写不出来——探测一个未声明的名字是**硬错误**而不是 SFINAE（`requires { typename Knodax::X; }`
# 里 X 不依赖模板参数 ⟹ 名字查找失败落在概念定义点，clang 22 实测直接报 "no type named"），
# 所以只能读文本。生成物是已提交文件，源树路径稳定。
target_compile_definitions(kdx_tests PRIVATE
    KDX_COMPUTE_PUSH_CPPM="${CMAKE_SOURCE_DIR}/kdx/generated/compute_push_types_generated.cppm"
    # Stage 6（债-242）：训练自持 compute push 生成物（与基础并列；测试文件按 test_training_
    # 前缀在 OFF 排除，故这里无条件定义路径宏）。
    KDX_TRAINING_COMPUTE_PUSH_CPPM="${CMAKE_SOURCE_DIR}/kdx/generated/training_compute_push_types_generated.cppm")
# cull_tables 生成物的**源树路径**（tests/test_cull_tables_layout.cppm 的总数锚与反向锚同样要数
# 产物文本里的 `export struct`，理由与上面那条完全相同：探测未声明的名字是硬错误而非 SFINAE）。
target_compile_definitions(kdx_tests PRIVATE
    KDX_CULL_TABLES_CPPM="${CMAKE_SOURCE_DIR}/kdx/generated/cull_tables_types_generated.cppm")
# gate_lint 金标准目录的**源树绝对路径**（tests/test_gate_lint.cppm 的默认校验模式靠它定位
# committed golden，🔴 **无需任何 env 就跑**——旧形态「env 未设 = no-op」是实测咬过人的假绿：
# d5cb02b 改门名 izb→izb.on 没重生成，committed golden 静默陈旧无人验。env
# KDX_GATE_LINT_GOLDEN=<dir> 保留为重生成模式。定位机制先例 = 上面两条源树路径宏）。
target_compile_definitions(kdx_tests PRIVATE KDX_GATE_LINT_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tests/golden")
# RTGI 批 2 刀 4b-0：程序化预设**数据档**的**源树绝对路径**（tests/test_procedural_preset_data.cppm
# 用它装载内置档）。形态照上面 KDX_GATE_LINT_GOLDEN_DIR：**只定义在 kdx_tests 上，引擎侧没有**
# ——引擎按 CWD 相对路径读（`kdx/CMakeLists.txt` 里那条被删掉的绝对路径定义就是没走这条惯例，
# 后果与判据 → `cmake/KdxRuntimeAssets.cmake` 的 `copy_proc_preset_data` 段注）。
# ⚠ 这里给的是**源树**那份（工具侧 `tools/proc_preset_data.py` 读的也是它）；引擎读的是
# `build/kdx/data/` 那份拷贝。两份由 `copy_if_different` 保持一致，而"改源 → just build →
# 引擎加载行跟着变"是**实测**判据（→ git:docs/rtgi批2_场景TLAS.md §1.9.6），不靠单元测试假装钉住。
target_compile_definitions(kdx_tests PRIVATE
    KDX_PROCEDURAL_PRESET_DATA="${CMAKE_SOURCE_DIR}/kdx/data/presets/procedural_presets.lua")
# 物理脚本 system 的**示例脚本源树路径**（tests/test_physics_script.cppm 用它装载真实脚本）。
# 同一条惯例：只定义在 kdx_tests 上；引擎按 CWD 相对 `data/scripts/physics_demo.lua` 读的是
# `build/kdx/data/` 那份拷贝（cmake/KdxRuntimeAssets.cmake 的 copy_physics_script 段）。
target_compile_definitions(kdx_tests PRIVATE
    KDX_PHYSICS_DEMO_SCRIPT="${CMAKE_SOURCE_DIR}/kdx/data/scripts/physics_demo.lua")
# P3-play 试玩**控制器**的脚本源树路径（tests/test_play_script.cppm 用它装载真实脚本）。
# 同一条惯例：只定义在 kdx_tests 上；引擎按 CWD 相对 `data/scripts/play_demo.lua` 读的是
# `build/kdx/data/` 那份拷贝（cmake/KdxRuntimeAssets.cmake 的 copy_play_script 段）。
# 🔴 判据测的是**真脚本**：夹具里再写一份"长得一样的"Lua 就等于没测（脚本改了测试不红 = 假绿）。
target_compile_definitions(kdx_tests PRIVATE
    KDX_PLAY_DEMO_SCRIPT="${CMAKE_SOURCE_DIR}/kdx/data/scripts/play_demo.lua")
# P3-play 试玩宿主判据的**真地图夹具**：qa/configs/village_play/data 目录（cell_map.lua +
# terrain.kdx.lua）。测试用引擎自己的 `parseTerrainSidecar` + `mergeTerrainDoc` 读它，
# 而不是手铺一份"看起来一样"的 32×32 —— 后者会让"doc 里把宝箱挪走"这种改动在测试里绿、
# 在端到端里坏（两份真相）。
target_compile_definitions(kdx_tests PRIVATE
    KDX_VILLAGE_PLAY_DATA="${CMAKE_SOURCE_DIR}/qa/configs/village_play/data")
# 债-140 mesh 自证的 **latch-once 结构护栏**要读 .slang 源本体（shader 里的"验的就是用的那一份"
# 是源码级性质，编译产物判不了）。定位机制与上面源树路径宏同源。
# 🔴 测试**运行时**读源文件 ⟹ 变异 .slang 不需要重编就能生效（也正因为如此，变异 harness 对这条
#    必须跳过构建，否则改的是 SPV 生效前的源、量的却是重编后的产物，读数会自相矛盾）。
target_compile_definitions(kdx_tests PRIVATE KDX_SHADER_SRC_DIR="${CMAKE_SOURCE_DIR}/kdx/shaders")
# 债-175 量具旋钮的**射程**判据要扫引擎 .cppm 源树（"增益只作用在漫反射 SH 那一个写点，
# 镜面立方图那条设备路零命中"——镜面路是设备路径，`just test` 里跑不到，只能钉源码结构。
# 定位机制与上面几条源树路径宏同源：只定义在 kdx_tests 上，引擎侧没有）。
target_compile_definitions(kdx_tests PRIVATE KDX_MODULE_SRC_DIR="${CMAKE_SOURCE_DIR}/kdx")
# S5b-3 并发/整份状态用例的出厂图源路径：要钉 T1 的 33/35 pass 与三枚 hash，不能用
# deferredRenderGraphDesc() 那份 9 pass 的测试最小图；机制同上面的源树路径宏。
target_compile_definitions(kdx_tests PRIVATE
    KDX_TEST_CONFIG_DIR="${CMAKE_SOURCE_DIR}/configs")
# VFX 导出产物夹具（真产物：NAS `goldensun_assets/vfx/export/<id>.kdx.lua` 的逐字节副本）。
# 测试运行时读源树文件，不另写一份"长得一样"的手写假夹具（同 procedural_preset_data 惯例）。
target_compile_definitions(kdx_tests PRIVATE
    KDX_VFX_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/vfx")
# 引擎 SPV 由 kdx 目标的 slang 规则产出：kdx_tests 直接依赖它，否则 `just test-gpu`
# 单测目标时拿到陈旧 SPV（"改完 shader 没重建就报全通过"的 modules 环境坑同款）。
add_dependencies(kdx_tests kdx)
# 音频宿主测试用假插件（不碰声卡；动态库目标 EXCLUDE_FROM_ALL，靠依赖随 kdx_tests 构建）。
# 真插件也必须先建好：真 miniaudio 插件测试用 Null 后端加载 WAV/MP3，不依赖声卡。
add_dependencies(kdx_tests kdx_audio_fake_plugin kdxaudio kdx_rpc_fake_plugin)
# 阶段 4a：kdxsub_playground 是 SHARED 目标，测试 TU import subsystem_playground 模块
# （BMI 来自共享库目标）；显式保构建顺序（先于 kdx_tests 编译/链接，先例 = 上面假插件依赖）。
add_dependencies(kdx_tests kdxsub_playground kdxsub_contracts kdxsub_graph_contracts kdxsub_graph_compiler)
if(KDX_TRAINING)
    target_link_libraries(kdx_tests PUBLIC kdxsub_training)
    add_dependencies(kdx_tests kdxsub_training)
endif()
target_compile_definitions(kdx_tests PRIVATE KDX_TRAINING_ENABLED=$<BOOL:${KDX_TRAINING}>)
target_compile_definitions(kdx_tests PRIVATE
    KDX_FAKE_AUDIO_PLUGIN_PATH="$<TARGET_FILE:kdx_audio_fake_plugin>"
    KDX_REAL_AUDIO_PLUGIN_PATH="$<TARGET_FILE:kdxaudio>"
    KDX_AUDIO_ASSET_DIR="${CMAKE_SOURCE_DIR}/assets/audio/village_play"
    KDX_FAKE_RPC_PLUGIN_PATH="$<TARGET_FILE:kdx_rpc_fake_plugin>")

# 测试代码不纳入 source_checks（tools/checks 扫的是 kdx/）：doctest 宏会触发大量
# 误报（GMF 白名单、行数阈值、函数长度对 TEST_CASE 全是噪声）。测试代码的质量由
# review 保证，不由静态规则保证——这是有意识的取舍，写在这里以免日后有人"顺手加回"。

include(CTest)
add_test(NAME kdx_unit COMMAND kdx_tests)
set_tests_properties(kdx_unit PROPERTIES TIMEOUT 300)
