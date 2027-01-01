# imgqa —— 区域归因的图像判据工具箱（C++ + vcpkg，用户拍板：依赖全走 vcpkg，
# 三台机器一条命令对齐，不维护任何 Python 侧环境。本 target 随 tools/ 继承
# EXCLUDE_FROM_ALL：不进 just build 主构建，just imgqa 显式构建。）
# OpenCV 的 CMake 包名 = `OpenCV`（官方 OpenCVConfig.cmake），**不是 vcpkg port 名
# `opencv4`**——find_package(opencv4) 会报"没有 opencv4Config.cmake"（实测踩过）。
find_package(OpenCV CONFIG REQUIRED core imgproc imgcodecs)
find_package(httplib CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(Threads REQUIRED)

add_executable(imgqa
    main.cpp
    # CLI 注册表（批次 B）：cli.cpp = 解析/帮助机制，cli_table.cpp = 子命令/flag/默认值表。
    # 拆两个文件是护栏逼的（tools/ 侧样式规则：单文件 < 500 代码行），缝在"表 vs 机制"上。
    cli.cpp
    cli_table.cpp
    cli_table_tail.cpp         # temporal-tail / temporal-motion 段（主表 501 行后按仪器族拆出）
    # `diffstruct` 的 spec 段（护栏逼的另立 TU：主表 481 代码行、上限 500），缝按仪器切。
    cli_table_diffstruct.cpp
    # `diffblock` 的 spec 段（★0.5-b1，同上一条的拆法：主表撞护栏，缝按仪器切）。
    cli_table_diffblock.cpp
    # `blend-sort` 的 spec 段（债-132，同上一条的拆法：主表撞 500 行、specsSwimAndProbe 撞 120 行）。
    cli_table_blend.cpp
    # `blend-lit` 的 spec 段（债-134 先决，同 blend 段的拆法：主表撞 500 行，缝按仪器切）。
    cli_table_blend_lit.cpp
    # `shadow-grain` 的 spec 段（同 blend 段的拆法：主表撞 500 行、specsSwimAndProbe 撞 120 行，
    # 缝按仪器切）。
    cli_table_grain.cpp
    # `shadow-cutout` 的 spec 段（同 grain 段的拆法：主表撞 500 行，缝按仪器切）。
    cli_table_cutout.cpp
    # `transparent-gi` 的 spec 段（债-181，同 cutout 段的拆法：主表撞 500 行，缝按仪器切）。
    cli_table_transparent_gi.cpp
    # `readback` 的 spec 段（同 transparent-gi 段的拆法：主表撞 500 行，缝按仪器切）。
    cli_table_readback.cpp
    # `attachment-stats` 段 + 它的纯度量层 / CLI 实现 / selftest（D 批 / 债-35 ②，缝按仪器切）。
    cli_table_attachment_stats.cpp
    attachment_stats.cpp
    attachment_stats_cmd.cpp
    selftest_velocity.cpp
    # `material-check`：按材质 / 隐藏组的 G-buffer 掩膜读数（纯度量层 + 命令 + CLI 段 + 自检）。
    cli_table_material_check.cpp
    material_mask.cpp
    material_scene.cpp
    material_check_cmd.cpp
    selftest_material_mask.cpp
    # `rawdiff` 的 spec 段（同 readback 段的拆法：主表撞 500 行，缝按仪器切；债-199）。
    cli_table_rawdiff.cpp
    # `fsr-oracle`（阶段 2 逐 pass oracle 按档对拍）的 spec 段 + 纯判据层 + 仪器层 + 自检段。
    # 缝按仪器切（同 rawdiff）：metric 不碰磁盘/引擎，instrument 只做 manifest/raw 读盘与出表。
    cli_table_oracle.cpp
    oracle_diff_metric.cpp
    oracle_diff.cpp
    selftest_oracle.cpp
    # `ao-gt` 的 spec 段（同 readback 段的拆法：主表撞 500 行，缝按仪器切）。
    cli_table_ao_gt.cpp
    # `gi-gt` 的 spec 段（同 ao-gt 段的拆法：主表撞 500 行，缝按仪器切）。
    cli_table_gi_gt.cpp
    # 2AFC 盲选仪的 spec 段（`gi-ab` 出题 + `gi-ab-score` 算分，债-175 的验收步；同各段拆法：
    # 主表撞 500 行，缝按仪器切）。两条同段 = 一台仪器的两端，相邻能让 -h 的读者看见
    # 「出题的人不写答案、算分的人不出题」。
    cli_table_gi_ab.cpp
    # `shadow-cascade-seam` 的 spec 段（同 grain 段的拆法：主表撞 500 行、specsSwimAndProbe
    # 撞 120 行，缝按仪器切）。
    cli_table_seam.cpp
    # `shadow-caster-survival` 的 spec 段（同 seam 段的拆法，缝按仪器切）。
    cli_table_survival.cpp
    # `shadow-edge-ruler` 的 spec 段（同 survival 段的拆法，缝按仪器切）。
    cli_table_edge.cpp
    # `material-swim` 的 spec 段（债-152，同 edge 段的拆法：主表撞 500 行，缝按仪器切）。
    cli_table_material.cpp
    # `shadow-swim-flat` 的 spec 段（债-139 结案批，同 material 段的拆法：主表撞 500 行，
    # 缝按仪器切）。
    cli_table_swim_flat.cpp
    # `shadow-swim-wall` 的 spec 段（同 swim_flat 段的拆法，缝按仪器切）。
    cli_table_swim_wall.cpp
    # `rtgi-hits` 的 spec 段（RTGI 批 2 刀 4b-1，同各段的拆法：主表 491 代码行撞 500，
    # 缝按仪器切）。
    cli_table_rtgi.cpp
    # `regions` 的 spec 段（按材质分割的标签图 + 区域清单；同各段的拆法：主表贴着 500 行，
    # 缝按仪器切）。
    cli_table_regions.cpp
    # `seq-metrics`（阶段 1C 动态配对序列指标，dev-only report-only）：spec 段 + 纯度量层 +
    # 容器/清单 IO 层 + 仪器层 + 自检 TU。缝按职责切：metric 不碰磁盘/manifest/JSON，
    # io 只做 gt-dynamic-seq-v1 读盘与 fail-fast，cmd 做聚合/出表；selftest 先喂合成数组
    # 直打度量层，再用临时小样例测仪器层缺帧/错尺寸/非有限。
    cli_table_seq.cpp
    seq_metrics.cpp
    seq_metrics_io.cpp
    seq_metrics_cmd.cpp
    selftest_seq.cpp
    # `sensitivity-report`（数学视图阶段 2 第 1 步，dev-only report-only）：spec 段 + 纯解码/
    # 统计层 + 仪器/JSON 层 + 自检 TU。缝按职责切（照 seq-metrics 同一条）：metric 不碰磁盘/
    # manifest/JSON（half 解码复用 half_bits.h），cmd 做 manifest/state 读盘与出表。
    cli_table_sensitivity.cpp
    sensitivity_report_metric.cpp
    sensitivity_report_cmd.cpp
    selftest_sensitivity.cpp
    cli_table_ssim.cpp  # 2026-11-17 门关逐位锚 → 相似度：`ssim` 段的 spec 正文（主表贴着 500 代码
    cli_table_luma.cpp  # P1-F1：`luma-stats` 段的 spec 正文（同上，缝按仪器切）
    cli_table_firefly.cpp  # 火点指标 `firefly` 段的 spec 正文（同上，缝按仪器切）
    firefly_metric.cpp  # 火点指标口径层（G-buffer 材质分格 + 局部孤立对比，纯函数）
    firefly_views.cpp   # readback 帧目录 → FireflyViews 的唯一装载层（firefly 与 motion-noise 共用）
    firefly_cmd.cpp     # `firefly` 仪器层（readback 目录 / PNG → 读数 + JSON）
    cli_table_motion_noise.cpp  # 动态噪点 `motion-noise` 段的 spec 正文（同上，缝按仪器切）
    motion_noise_metric.cpp  # 动态噪点口径层（同相位回访摆幅 × G-buffer 材质分格，纯函数）
    motion_noise_cmd.cpp     # `motion-noise` 仪器层（起引擎 / 往返采集 / 汇总）
                        # 行护栏，缝按仪器切；同 `cli_table_regions.cpp` 等各段的拆法）
    # `rtgi-grid` 的 spec 段（RTGI 批 2 刀 5，同各段的拆法：主表贴着 500 行，缝按仪器切）。
    cli_table_rtgi_grid.cpp
    analytic.cpp
    ao_metrics.cpp
    # `field_diff_metric.{h,cpp}` = **连续量差的 mean/p99 口径层**（债-154）。它被两台仪器共用：
    # `shadow-swim-flat`（影场，像素域搬运后的 |Δcov|）与 `material-swim`（材质场，世界格中位数
    # 之差）。配对口径**不能**合并（一个 double 域像素搬运、一个刻意 float32 的世界格，各自头注
    # 写了改不动的理由），但「配对完之后怎么数」必须只有一份——尤其 p99 取哪个下标：两份定义会
    # 各自漂，而两个 p99 数字看着可比、其实不可比，且没有任何一条判据会红（AGENTS 哲学第 1 条）。
    # 泛化边界的全文 → `field_diff_metric.h` 头注「泛化的边界在哪」。
    field_diff_metric.cpp
    # `region_metric.{h,cpp}` = **按区域**算面内细节（DCR）/ 低频结构噪声（32×32 块 std）/ 火点的
    # 纯度量层（`temporal-tail` 这一族的判定层，下一轮要加的 `regions` 子命令是它的第一个消费者）。
    # 拆出来的判据 = **生命周期阶段与输入类型**，不是行数余量：本层只吃「已有网格上的
    # CV_32FC1/CV_64FC1 luma + CV_8UC1 掩膜」，不读盘、不解析容器、不启引擎、不认识任何一台仪器
    # 的采集时序 ⟹ 它能被闭式自检直测（`selftest_regions.cpp`）。留在任何一台仪器的 TU 里，
    # 「按区域」这套口径就只能靠那台仪器的实机跑才能验。
    # ⚠ 本文件是这套口径在**仓库里的唯一承载**：出处是一次性 Python 脚手架（`/tmp` 下，会被清），
    #   函数体旁标注了各自的出处；改公式必须重跑与 Python 的对拍，只跑自检不算。
    region_metric.cpp
    # `half_bits.{h,cpp}` = IEEE binary16 位模式 → float 的**全仓唯一实现**（只有 `<cstdint>` +
    # `<bit>`，不碰 OpenCV）。拆出来的判据 = 它的输入输出与改动原因都不属于任何一台仪器：位怎么解
    # 与「读哪个容器」「算哪种画质」无关。此前有两位实现（`raw_view.cpp` 位模式重建 /
    # `rawdiff_metric.cpp` 的 `ldexp` 算术，NaN payload 不同），穷举 65536 位模式实测非 NaN 分歧 0。
    # ⚠ 不许让纯判据层（`rawdiff_metric.cpp`）改吃 `raw_view.h`：那一头 include `readback.h`
    #   → OpenCV，会把 OpenCV 拖进「不碰 OpenCV」的那一层。
    half_bits.cpp
    # `raw_view.{h,cpp}` = 「`/readback` 的 raw 容器 → **数值视图**」的纯度量层（IEEE half 解码 /
    # 线性域 Rec.709 luma / 逐像素相机欧氏距离）。缝的判据 = 它既不是容器契约（那是 `readback.cpp`
    # 的 J1–J4），也不是画质算子（那是 `region_metric.cpp`），而是中间那一步「字节是什么数值语义」；
    # 此前这一步只活在 /tmp 的 Python 里（`p0_raw/analyze.py: load_bin`）。
    # 🔴 half 解码在上一行（`half_bits.cpp`），仍是**工具侧独立实现**（与引擎编码侧、与 Python `<e`
    # 同式不同源），次正规与 NaN 分支各有闭式锚（自检见 `selftest_region_table.cpp`）。
    raw_view.cpp
    # `region_bands.{h,cpp}` = 「区域 = 材质类 × **距离带**」里距离带那一半的纯度量层（三分位
    # 切点 = type-7 名次线性插值 / 等于阈值归更远那档 / 2×2 掩膜降采样的「≥50%」规则）。
    # 拆出来的判据 = 它谁都不属于：`region_metric` 吃掩膜不产掩膜，`region_table` 只管行，
    # 而这三条口径一旦错了，两张臂的「同一行」根本不是同一批像素，而数字照样好看。
    region_bands.cpp
    # `region_table.{h,cpp}` = 「材质类 × 距离带 × 三级阶梯」这张**表**的纯度量层（行装配 /
    # 占比地板与 below_floor / 档位半径调度 / JSON 形状 / stdout 三段）。🔴 本层一个画质算子都
    # 不重写：三个数全来自 `region_metric`，掩膜来自 `region_bands`，字节→数值来自 `raw_view`；
    # 它只回答「哪个掩膜配哪套半径、哪一行进表、JSON 有哪些键」。
    region_table.cpp
    # `region_labels.{h,cpp}` = 「objectID 图 + glb primitive 表 + 规则表 → CV_16UC1 标签图 +
    # 图例」的**纯度量层**（不读盘、不解析 glb、不起引擎；`imgqa regions` 是它的第一个消费者）。
    # 拆出来的判据 = 输入/输出类型与改动原因：这里改的是「分类语义 / 覆盖率口径 / 色板 / JSON
    # 形状」，与「跑哪台引擎、哪个位姿、产物落哪」是两条缝（后者住 `regions.cpp`）。
    # 材质名不在这里产生：objectID → 名字只准有 `material_attribution.cpp` 那一份（AGENTS 哲学
    # 第 1 条：两份 glb 解析 = 给同名不同物开两条访问路径）。
    region_labels.cpp
    # 内容指纹工具（不属于任何一台仪器）：`imgqa regions` 的图例 JSON 要写「这份标签是按**哪一份
    # glb** 算的」，把这步留给 shell 的 `sha256sum` = 工具交出的产物自己不完整。既有判据不需要它
    #（此前的逐位对账全在图字节层）。已知答案自检不通过时调用方直接拒产产物；常数表按定义生成
    # 而非手抄，理由与核对锚 → `sha256.h` 头注。
    sha256.cpp
    # `plane_reconstruct.{h,cpp}` = **「像素 ↔ 一个已知平面上的世界点」重建的唯一口径层**。
    # 拆出来的缝 = 接收面方向：`shadow-swim-flat` 吃水平面 y=0、`shadow-swim-wall` 吃竖直面，
    # 两者要的是同一个算子（重投影 / 局部坐标 / 沿平面挪再投回目标网格 / 像素中心约定）。
    # 复制一份改名字 = 两份会各自漂的「同一件事」，漂了之后两台仪器的「世界不变性残差」看着
    # 可比、其实不可比（AGENTS 哲学第 1 条）。`shadow_transport_metric` 的 y=0 三函数现在是
    # **纯转发**，无损性由 `just imgqa shadow-swim-flat` 搬移前后逐数相同来证。
    plane_reconstruct.cpp
    # `shadow_wall_metric.{h,cpp}` = **垂直接收面上的接缝定位口径层**（shadow-swim-wall）。
    # 它的新概念只有一条：同机位「自然臂 vs 钉级臂」的对拍**地板按构造为 0**（不搬运、不
    # 重采样），所以接缝定位不需要侵蚀带——而 shadow-swim-flat 那套「erode 2 后残差恰 0」
    # 会把接缝的信号（只住在影缘 ~1 纹素内）和地板一起剔掉。论证全文 → 该头注。
    shadow_wall_metric.cpp
    # `ao-noise`（护栏逼的三刀：ao_noise.cpp 903 代码行 > 500），缝按仪器切、缝说明全文见
    # `ao_noise_metric.h` 头注释。`ao_noise_metric.cpp` = **口径层**（帧差算子 / 逐位相同判定 /
    # 取值分布与扫描线 / 存图可视化，同 shadow_kernel_metric.* 与 diff_struct_metric.* 那条缝）；
    # `ao_noise_groups.cpp` = **组 2/3/4/5/6**（`组` = 本命令天然的仪器边界：一组一次采集、
    # 一组一张读数表）；`ao_noise.cpp` 留入口 + 采集 + 组 1/1b + 判定（「清空 outDir 陈旧产物」
    # 必须只执行一次 ⟹ 留在入口）。跨 TU 的类型与阈值常量唯一出处 = `ao_noise_metric.h`。
    ao_noise.cpp
    ao_noise_metric.cpp
    ao_noise_groups.cpp
    # 引擎驱动的三个面（护栏逼的一刀：engine.cpp 969 代码行 > 500），缝按**仪器层次**切：
    #   · engine_lua_edit.cpp  = **lua 文本编辑原语**——在一份 lua 文本里定位并替换一个键的值，
    #                            不认识 ProfileOpts、不认识任何文件名、不读写盘（跨 TU 面 =
    #                            `engine_lua_edit.h`，其余定位件留在本 TU 匿名 namespace）
    #   · engine_profile.cpp   = **配置语义**——把 ProfileOpts 翻译成 lua（交付侧逐键覆写 /
    #                            合成侧整份写出），`makeProfile` 按配置域切小函数
    #   · engine_profile_camera.cpp = **场景档机位写入**（camera.lua 无机位时按 scene_profile
    #                            写进 scenes/<name>.lua；2026-11-24 场景档迁移兼容，护栏逼的一刀）
    #   · engine_profile_copy.cpp = **交付配置基底的目录拷贝**（scenes/ 子目录 + 自递归守卫；
    #                            同上护栏逼的一刀）
    #   · engine_profile_gates.cpp = **例外门**（第 4..8 枚：写盘后的 read-modify-write +
    #                            写后读回自检；护栏逼的一刀——加第 8 枚门后 521 代码行 > 500。
    #                            共同契约「门闭 = 逐位不变」与调用顺序语义见其头注）
    #   · engine.cpp           = **引擎会话**——SPV 新鲜度守卫 + kdx 子进程生命周期 + RPC 客户端
    # 依赖只向下：会话层不认识任何一份 lua 文件的名字，配置层不 fork 进程。
    engine_lua_edit.cpp
    engine_profile.cpp
    engine_profile_camera.cpp
    engine_profile_copy.cpp
    engine_profile_gates.cpp
    # SPV 新鲜度守卫（从 engine.cpp 拆出的第四层缝：engine.cpp 加 /readback 回包后 514 代码行
    # 顶到 500 上限）。它只比 spv 与它自己的源闭包 mtime，不 fork、不碰 RPC、不认识 profile。
    engine_spv.cpp
    # 失败归因的纯文本层（**第五层缝**：`logTail` + 债-89 锚点两条校验文案）。判据 = 它们不碰
    # 子进程、不碰 HTTP 会话，且是 selftest 直喂合成值的对象；拆出时机 = `Engine::readback` 要
    # 加 `attachments` 参数（`regions --capture` 吃 debug 附件）而 engine.cpp 已 473 代码行、
    # 贴着 `TOOL_FILE_THRESHOLD = 500`。**逐字节搬移**（前后非注释行多重集差为空）。
    engine_forensics.cpp
    # 子进程生命周期（**第六层缝**：Windows 支持并进来后 engine.cpp 到 541 代码行顶到 500
    # 上限；判据 = 会话层管 HTTP/超时/重试，进程层只管起进程/收尸/读退出码，二者寿命不同）。
    # 附带收益：POSIX fork/exec 与 Windows CreateProcess 的 `_WIN32` 分支全收在这一个 TU，
    # 换跨平台进程库（C++26 std::process / Boost.Process）时只动这里，会话层不碰。
    engine_proc.cpp
    engine.cpp
    image.cpp
    # `fmt.{h,cpp}` = **double → 读数文案的格式化单点**（只有 `<string>` + `<cstdio>`）。拆出来的
    # 判据 = 改动原因：这四行里没有任何判据，改它的唯一动机是"换精度"，所以它谁都不属于——
    # 而正因为它不属于任何一台仪器，43 份逐字节同体的本地副本（`%.3f`×11 / `%.4f`×12 / `%.2f`×8 /
    # `%.6f`×4 / `%.17g`×4 / `%.*f`×3，外加 `aa_coverage.cpp` 一个同体 lambda）已经漂到**名字与
    # 精度分家**（`temporal_motion_metric.cpp` 的 `d4` 体是 `%.6f`）。各仪器原函数的名字与签名一律
    # 不动、只把体改成一行转发 ⟹ 60 个调用点与全部输出逐字节不变。
    # 🔴 NaN → "—"、乘 100 带百分号、`%+.4f` 这些**各是一条仪器口径**，不在这六组内，留在各自 TU。
    # 口径与"为什么不改名" → `fmt.h` 头注。
    fmt.cpp
    # `imgqa_io.{h,cpp}` = **文件读写的唯一口径层**（读文本 / 读字节 / 写文本，失败即抛且文案点名
    # 文件）。拆出来的判据 = 职责，不是行数余量：它谁都不属于——不认识 manifest、不认识 lua、
    # 不认识任何一台仪器的文件名与判据，只做「字节进 / 字节出 + 打不开就不说话」。此前这件事在
    # 26 份本地定义里各写一遍（14 × readFileText + 7 × readFileBytes + 5 × 写文件），**已经漂出
    # 两处**：`shadow_swim_wall_target.cpp` 那份少 `std::ios::binary`，5 份写文件里只有
    # `shadow_cutout.cpp` 那份检查 `if (!out)`（写失败静默继续 = 拿上一轮产物做这一轮判据）。
    # 两处都不会让任何判据红——副本的失效形态正是这样。报错前缀留在调用方（各仪器点自己的名）。
    imgqa_io.cpp
    judge.cpp
    # 判据契约表：**数据在 `data/judgments.lua`，本 TU 只是 lua_cpp 装载器**（2026-11-12 实验）。
    # 此前 26 个 `judgments_table*.cpp` 是纯文本数据，被「单文件 <500 / 单函数 <120」两条
    # 工具护栏拆成按仪器切的多个 TU：改一段容差理由要重编 ~2.5 秒，全量为这批纯文本付 ~61 秒
    # CPU（26 个 `.o` 的 end−start 之和，本机实测）。数据档化后改判据**零重编**；schema 与
    # 未知键在装载期点名（第 N 条 + 键），内容判据（why >20 字符 / guards 非空）仍在 selftest。
    judgments_table.cpp
    # `selftest`（护栏逼的五刀：selftest.cpp 1927 代码行 > 500），缝按**被测仪器**切、
    # 缝说明全文见 `selftest.h` 头注释。`selftest.cpp` 留**地基**（image.cpp 的图像算子 +
    # judge.cpp 的判据/反模式注册表 + cli.cpp 的 CLI 注册表）与 `cmdSelftest` 汇总路由
    # （39 个 `testXxx(c)` 的调用顺序 = 失败时的打印顺序，**一字不许换**）；其余按仪器族分八个
    # TU：judgments（判定口径与配置解析）/ shadow（阴影族两台量具）/ ao_residual（AO 度量 +
    # 时域绝对残差）/ bands（不读图不启引擎的纯度量层）/ motion（运动态时域族）/
    # ao_noise（ao-noise 口径层，债-90/91）/ swim（taa-swim 输出面，债-94）/ block（diffblock）。
    # 跨 TU 的 `Checker` 与共享断言辅助唯一出处 = `selftest.h`：每个 TU 各抄一份 Checker 不会
    # 编译失败，只会把 `bad` 变成每 TU 一份、cmdSelftest 只看得见自己那一份 = 其余 TU 的失败
    # 静默吞掉。
    selftest.cpp
    # 调用台账（JSONL 信封）的端到端自检：从 `selftest.cpp` 搬出 = 该文件加完 gi-gt 直接臂
    # 路由后 502 代码行 > 500；缝 = 被测对象（台账状态机 vs 图像/注册表地基），断言逐字未改。
    selftest_ledger.cpp
    selftest_judgments.cpp
    # 阴影族两台量具（shadow-softness / shadow-kernel-scale）的自检，2026-11-06（截图通路收敛
    # 刀 2）按**要不要磁盘**切成两份：`selftest_shadow.cpp` = 度量算子面（闭式期望，喂合成
    # cv::Mat，一个文件都不碰），`selftest_shadow_profile.cpp` = profile 生成面（每个用例都
    # `makeProfile` 写一份 /tmp profile 再读回验文本）。触发点 = 本轮把一次性截图门的自检从
    # 「配置里写了哪几枚键」换成「创建期量 headless_size + RPC 形态 + 不新增采集期键」之后
    # 前者涨到 539 代码行 > 500；这条缝本来就是该文件头注写明的两条面，不是给行数找空位。
    # 断言本体逐字搬移（判定方向与阈值一字未动），断言总数搬前搬后同为 1176。
    selftest_shadow.cpp
    selftest_shadow_profile.cpp
    selftest_ao_residual.cpp
    selftest_bands.cpp
    selftest_motion.cpp
    # `diffblock` 形态判据的锚点段（★0.5-b1）：五条阳性锚点 + τ 语义 + erode↔distanceTransform
    # 等价性（合成亮度图直测 `diff_block_metric.h` 口径层，不读 PNG 不启引擎）。
    selftest_block.cpp
    # `ao-noise` 口径层（债-90/91）与 `taa-swim` 仪器层输出面（债-94）的自检段（P1-G1）：
    # 合成小图/合成帧序列直测打印形态，不启引擎。
    selftest_ao_noise.cpp
    selftest_swim.cpp
    # `blend-sort` 口径层（债-132）的自检段：投影锚点 / 合成闭式 / 显示链金标准 / 判别力 /
    # 三条拒跑 / 挂号，全部**不启引擎**（合成 BlendPiece 直打 `blend_sort_metric.cpp`）。
    selftest_blend_sort.cpp
    # `blend-lit` 口径层（债-134 先决）的自检段：投影锚点（命中实机 pane 边界）/ 分桶正解 /
    # 分桶反例（confined 判据不是恒绿的摆设）/ pad 边界口径 / 四条拒跑 / 五条挂号，
    # 全部**不启引擎**（合成几何 + 合成两臂小图直打 `blend_lit_metric.cpp`）。
    selftest_blend_lit.cpp
    # `shadow-grain` 口径层（影场颗粒度）的自检段 = **判据 4**：任务钦定四条算子自检
    # （棋盘/竖条纹 = 恰 1.0、34 宽斜坡 = 恰 1/33、常数 = 恰 0）+ 逐带存活率（在场 = 恰 1 /
    # 半高 = 恰 0.5 / 被抹 = 恰 0 / 抖动 = 恰 2 + 三条守卫）+ 线性域锚点 / eps 守卫 /
    # clip / 窗口纪律 + 三条判决线挂号，全部闭式不启引擎（合成 cov 场直打
    # `shadow_grain_metric.cpp`）。
    selftest_grain.cpp
    # `shadow-cutout` 度量层的自检段（判据 4）：点-多边形 / 三角区域均值的分母 /
    # 域外统计跳过 keepMask / alpha 覆盖率读 A 通道（RGB 全白锚点）+ 三条判决线挂号。
    selftest_cutout.cpp
    # `transparent-gi` 度量层 + 前置守卫的自检段（债-181）：红度 50/50 闭式锚点 / BGR 通道序 /
    # 多边形包含与区域均值 / 三条判决线阈值两侧 / 缺靶·尺寸·摆反·相交·相机各一条抛。
    selftest_transparent_gi.cpp
    # `readback` 纯判据层（同帧原始回读）的自检段：三个投影算子闭式锚 / J2 合成 PNG 单字节
    # 变异 / J1 容器 width·名字·format 三变异 / J3 全 255 与四个锚点值的边界 / J4 逐字节相同 /
    # 四条判据与子命令挂号，全部闭式不启引擎（合成字节直打 `readback.cpp` 的非匿名纯函数）。
    selftest_readback.cpp
    # `rawdiff`（债-199）纯判据层的自检段：合成 half 位模式的确定性/1 ULP 两侧 / 抖动地板
    # 放行与越界 / 同落帧·格式·尺寸·缺附件前置抛 / half·float 解码器闭式锚，全部合成字节
    # （encodeRawImage + parseRawImageHeader 往返）直打 `rawdiff_metric.cpp`，不启引擎、不读盘。
    selftest_rawdiff.cpp
    # `ao-gt` 纯判据层的自检段：oct 编解码闭式互逆 / 三线性权重与钳制 / 逐探针 AO 比值与
    # 覆盖守卫 / 分布统计手算值 / cells↔unocc 对调的 J2 变异红线 / 两条判据与子命令挂号。
    # 全部闭式不启引擎。
    selftest_ao_gt.cpp
    # `gi-gt` 纯判据层的自检段：共享三线性锚 / L1 闭式（1.1× ⟹ 恰 10%）/ 阳性对照 / 覆盖守卫 /
    # 单通道 10% 变异的手算值 / 两条判据与子命令挂号。全部闭式不启引擎。
    selftest_gi_gt.cpp
    # `gi-gt` 直接辐照度 GT 臂的自检段：均匀天空闭式 / 全遮挡 / 球冠投影立体角 /
    # 缝隙带不进点值 / 通道缩放变异 / visibility 分流反证 / SH9 截断阳性锚 / bistro 范围门。
    # 全部闭式不启引擎（合成采样表 + rtgiExpectHit 的解析几何）。
    selftest_gi_gt_direct.cpp
    # `gi-gt` bistro 段的自检段：落盘文件头（正确/坏 magic/截断/pixelCount 不符/负值）/
    # 三路统计闭式（1.1× ⟹ 恰 10%）/ 冻结配置语义（缺门位/网格 → 抛；两份真配置通过）+ 挂号。
    # 全部闭式不启引擎（合成字节 + 已解析的配置事实）。
    selftest_gi_gt_bistro.cpp
    # `gi-gt` bistro **同探针臂**（2a）的自检段：文件头（正确/坏 magic/截断/normalCount 与
    # 共享法向集不符/floatsPerPair 不符/payloadBytes 不符 → 抛）/ 两路统计闭式（1.1× ⟹ 分母
    # 方向钉死；同位置 → 0）/ 常数天空 E_SH9 ≈ E_direct ≈ πL ⟹ ≈ 0 / 半球阶跃天空（强部分遮挡）
    # ⟹ 截断非零（阳性锚）/ 挂号。全部闭式不启引擎（合成 cells + 合成 payload）。
    selftest_gi_gt_probe.cpp
    # **表面探针臂**（阶段 3：表面位置上的纯 SH9 截断）的自检段：表面 cells / probes 两文件头
    # 守卫各配正反用例 / 闭式两方向（1/11 与 10%，分母 = direct）/ 🔴「同一把尺子」锚（同一份
    # 夹具分别喂体探针臂与表面臂，total 全部读数逐位相等 + step-sky 截断非零的阳性守卫）/
    # 三方 count 互推反例 / J2 塌地板反例 / 挂号。夹具与体探针档共用 `selftest_gi_gt_probe_fixture.h`
    # （只准一份：锚的成立前提就是两档吃同一份夹具）。拆 TU 的判据 = 哪一档臂（输入文件、J1
    # 条目、失效排查路径都不同；`selftest_gi_gt_probe.cpp` 合并两档时 505 代码行撞 500 红线）。
    selftest_gi_gt_surface.cpp
    # **2AFC 盲选仪**纯算子层的自检段（债-175 的验收步）：随机化可复现 / 计分闭式（Wilson 两条
    # 独立路径对拍 + 精确分数 1/4096·13/4096·2510/4096 + 对偶下界 0.05^(1/n)）/ 作答解析接受与
    # 拒绝两侧 / 交付物（差异度量·并排几何·答案键写读往返·三种坏键）/ 机位表两套编码互对账 +
    # long double 独立重算 / 冻结配置语义（真目录通过 + 改 reference/rpc/headless/fov/删行/注入
    # 成两枚各一条拒）/ 挂号。全部闭式或读盘，**不启引擎**；入口 `checkGiAbAll` 挂在
    # `testGiGtDirectRangeGate` 体内（`cmdSelftest` 已到 120 代码行上限，见 selftest.h 声明处）。
    selftest_gi_ab.cpp
    # 2AFC 自检里**要碰文件系统**的那两半（交付物写读往返 / 冻结配置读盘变异）。刀切在
    # 「算错数」vs「读错盘」：触发点是加完 82 条断言后 526 代码行撞 500 上限，但真正的边界
    # 本来就在那儿（本文件没有 GPU 也跑得完，与 `shadow_swim_wall_target.cpp` 那条缝同判据）。
    selftest_gi_ab_disk.cpp
    # `shadow-cascade-seam` 口径层（相邻级联阴影分歧）的自检段 = **判据 4**：任务钦定的闭式
    # （常数场台阶 = 恰 0、单条 0.25 台阶 = 恰 0.25、高度 1 = 恰 1.0、宽 33 斜坡 halfWidth=1 =
    # 恰 1/33、翻转率精确分数）+ 线性域锚点 / eps 守卫 / clip / 严格阈值 / band 是分母 +
    # 四条守卫各一条 throwsStd + 三条判决线挂号，全部闭式不启引擎（合成场直打
    # `shadow_seam_metric.cpp`）。
    selftest_seam.cpp
    # `shadow-caster-survival` 口径层（阴影遮挡体存活率）的自检段 = **判据 4**：同图→四项恰
    # 1.000 / 全 0→恰 0.000 / 🔴 立命断言「只丢小块、总面积不变」合成对（面积存活率恰 1.000 而
    # 小块档恰 0.000——证明本判据不是 seam 差分判据的换皮）/ 消失-变淡各一条闭式 + 边界每半边 +
    # 分档边界 + 8 邻接 + 空档 NaN + 守卫各一条 throwsStd + 闸门 C/D + 两条判决线挂号，全部闭式
    # 不启引擎（合成场直打 `shadow_survival_metric.cpp`）。
    selftest_survival.cpp
    # `shadow-edge-ruler` 口径层（影边世界位置绝对尺）的自检段：🔴 立命断言「合成斜坡 50%
    # 过零点误差 <1e-9」/ 变宽 50% 点不动 / 全 0·全 1·多过零三守卫（多过零必须抛）/
    # worldPerpMm 闭式 / 级联公式链闭式对账 / 闸门 C·D（含零臂·零板空集合守卫）/ 挂号，
    # 全部闭式不启引擎（合成 cov 场直打 `shadow_edge_metric.cpp`）。
    selftest_edge.cpp
    # `material-swim` 口径层自检（债-152）：横移不变性 / 转向不是平移 / 三条不可量支路 /
    # 注入平移闭式回收 / 覆盖率下限 / tie-break / 挂号，全部闭式不启引擎。
    selftest_material.cpp
    # `field_diff_metric` 连续量差口径层（债-154）的自检段：mean 的千分点口径 / 空集回 0 不回
    # NaN / 🔴 p99 下标口径 `floor(0.99·(n−1))` 的 n=1·2·101·1000 四边 / p99 既不是 max 也不是
    # median 的反向用例（堵「尾部顶穿界」与「尾部看不见」两种相反的失效）/ 幂等 / 八条挂号，
    # 全部闭式不启引擎。这层被影场与材质场**共用** ⟹ 它红了没有任何一条判据会响，只能靠本段。
    selftest_field_diff.cpp
    # `shadow-swim-flat` 口径层（`shadow_transport_metric.cpp`，债-139 结案批）自检：🔴 往返恒等
    # （像素中心约定，差 0.5 就红）/ 横移不变性 / 恒等场恰 0 与无关场显著失配 / 侵蚀带三条（刀锋场
    # 零侵蚀必翻、侵蚀 2 像素后**恰 0**、两臂并集）/ 注入平移同号回收 / 覆盖率下限 / 五条守卫各抛 /
    # 五条判决线挂号，全部闭式不启引擎（合成 cov 场直打）。
    selftest_swim_flat.cpp
    selftest_swim_wall.cpp
    # `rtgi-hits` 口径层（RTGI 批 2 刀 4b-1）自检：数据消费层（真实数据档装载 + 坏数据必炸）/
    # OBB 与球的闭式锚 / 决定 C 的推导本体（G 夹逼、界公式、注入越界定理）/ 反半端到端 /
    # 弱格式三臂 / bin 读盘往返，全部闭式不启引擎（合成场景直打 `rtgi_closed_form.cpp` 与
    # `rtgi_hits_inject.cpp`）。
    selftest_rtgi.cpp
    # `rtgi-grid` 口径层（RTGI 批 2 刀 5）自检，全部闭式不启引擎（合成场景直打三个纯函数层）。
    # 🔴 两刀，缝 = **被测层**（不是行数找空位）：`selftest_rtgi_grid.cpp` 打 `rtgi_grid_sh.cpp`
    # （SH 基正交归一与分量顺序 / 球面多边形矩的三个闭式锚 / 精确系数对独立闭式与参考求积）；
    # `selftest_rtgi_grid_replay.cpp` 打 `rtgi_grid_replay.cpp` + `rtgi_grid_inject.cpp`（重放两套
    # 累加对拍手工实现 / 方差累加器接错源 / 紧容差与逐格判定与单调性线 / 注入器端到端含恒等注入
    # 识破与无靶必抛）。切开的触发点：前者 511 代码行顶到工具侧 500 上限；两层的共同前提只有
    # 几何夹具（已收敛到 `selftest_rtgi_grid_common.h`，**只造输入不含判据**），判据彼此不共享。
    # 刀 5b 起 `selftest_rtgi_grid.cpp` 还打 `rtgi_grid_weak.cpp`（浅臂四条：合成字节直判互推/
    # 计数/比值，不启引擎）——同一条「按被测层」的缝，不是给文件找空位。
    selftest_rtgi_grid.cpp
    selftest_rtgi_grid_replay.cpp
    # `rtgi-motion` 纯度量层（运动态 RTGI 量具）的自检段：两帧相同 / 整体 +3 LSB / 平移 3px /
    # 常数图 / Rec.709 权重和 / 边缘带分位边界与空带出声 / 尺寸守卫 / 第 11/12 枚配置门 /
    # 挂号，全部闭式不启引擎（合成 luma 小图直打 `rtgi_motion_metric.cpp`）。入口
    # `checkRtgiMotionAll` 挂在 `testRtgiGridWeak` 体内（`cmdSelftest` 已 120 代码行上限，
    # 先例 = `checkGiAbAll`）。
    selftest_rtgi_motion.cpp
    # 本轮（采集面 / 去噪尾 / 逐级采集）新增两层的自检段，都由 `checkRtgiMotionAll` 调用
    # （`cmdSelftest` 已正好 120 代码行上限；先例 = `checkRtgiDollyAll`）：
    #   · `selftest_rtgi_gates.cpp` = 被测 = `rtgi_gates.cpp` + `rtgi_motion_ladder.cpp`：G2 的
    #     判据原料（清单按采集面/尾整套分岔）+ 🔴「门关 fallback 行喂不饱面指纹」这条收紧的
    #     反向半边 + 采集面→RPC 字段映射 + `--ladder` 清单解析 + 挂号（`--attachment` 默认值 =
    #     「缺省档逐位兼容」的机器形态）。
    #   · `selftest_rtgi_motion_levels.cpp` = 被测 = `rtgi_motion_metric.cpp` 新增的两个读数算子
    #     （亮度分布的四像素闭式图 / 尖峰突出度的分母纪律与计数两侧）。分文件的判据不是行数偏好：
    #     `selftest_rtgi_motion.cpp` 已 413 代码行，再塞就贴 500 红线，而两段的被测算子与变异红线
    #     不同轴。全部闭式不启引擎。
    selftest_rtgi_gates.cpp
    selftest_rtgi_motion_levels.cpp
    # 剖面上升沿这一层的自检段，**按被测层切两个 TU**（合起来 502 代码行 > 工具侧 500 红线，而
    # 切法本身就是这里一贯的判据）：
    #   · `selftest_edge_profile.cpp` = 被测 = `edge_profile_metric.cpp`：四件**共用**基元（过渡区
    #     定位 / 平台中位数 / 过零扫描 / 亚像素插值）+ `edgeRiseWidth` 的两条闭式锚（线性斜坡
    #     0.8·W、高斯 2.5631σ，Φ⁻¹ 由二分独立解出）+ 六类失败（文案两两不同、一律不给宽度、端点
    #     守卫先于过浅守卫、走廊外扩不可挪 0）。
    #     🔴 这一段同时是「把 `shadow_edge_metric.cpp` 的数值本体抽到共用层而没伤到它」的判据另一半：
    #     前一半是 `selftest_edge.cpp` 那些按归因子串钉着的既有断言（本次一字未改、一条不红）。
    #   · `selftest_edge_sharpness.cpp` = 被测 = `rtgi_motion_sharpness.cpp`：采样窗口（每帧条数 /
    #     尺寸与窗口四格守卫 / 不可测留 NaN 不补 0 / 逐帧再平均不是池化）与两臂配对（阳性锚 = 同一批
    #     图独立量两次 ⟹ 宽度逐位相同、Δ **恰 0**；阴性锚 = 已知核再糊一刀宽度单调变大；Δ = B − A 的
    #     符号约定两侧都钉；onlyA/onlyB 计数）+ 输出面对账（`-h` 里的窗口数值与 `RtgiMotionSharpWindow`
    #     的默认值逐枚核）。
    # 两个入口 `checkEdgeProfileAll` / `checkEdgeSharpnessAll` 都挂在 `checkRtgiMotionAll` 体内
    # （`cmdSelftest` 已正好 120 代码行上限；先例 = `checkRtgiDollyAll`）。全部闭式不启引擎：
    # 合成 1280×720 的 luma 图直打采样层。
    selftest_edge_profile.cpp
    selftest_edge_sharpness.cpp
    # `rtgi-dolly` 纯度量层（`rtgi_dolly_metric.cpp`）的自检段：阶梯位姿「只平移不转」/ 位移由
    # 下标乘出来（往返两腿逐位相同，用 == 钉）/ 锚点时序表单调与非法抛 / 描述统计的 NaN 剔除与
    # 常数·单帧跳变·线性趋势三组闭式 / 滞后比的分母不足出声 / 历史在场性三态两端 / 像移换算闭式
    # / 挂号，全部闭式不启引擎。入口 `checkRtgiDollyAll`
    # 挂在 `checkRtgiMotionAll` 体内（`cmdSelftest` 已正好 120 代码行上限，先例 = `checkGiAbAll`）。
    selftest_rtgi_dolly.cpp
    # `region_metric.{h,cpp}` 按区域量具的自检段（五条自证：已知模糊的阳性锚点 / 两档噪声下 DCR
    # 稳住而噪声列必须看见 / 同图重算逐字节相同 / 空掩膜与「区域太小」不可判（含五条前提守卫各
    # 一条抛）/ 跨网格与换档参数真的生效）。入口 `checkRegionsAll` 挂在 `testSmearPhiChain` 体内
    # （尾族的读数层跟着尾族排；`cmdSelftest` 已正好 120 代码行上限，先例 = `checkGiAbAll`）。
    # 全部闭式：合成图（三种频率的正弦 + 阶跃 + 已知幅度噪声）直打算子，不读盘、不启引擎。
    selftest_regions.cpp
    # 「按区域算画质」出表链的**量尺层**自检段（`raw_view` + `region_bands`）：half 位模式解码
    # （闭式锚 + 与 OpenCV `convertFp16` 全量对拍）· Rec.709 权重与 alpha 不参与 · 距离先加
    # renderOrigin 的闭式 `sqrt(18)` 与非有限格计数 · 6 像素三分位 0.2666667/0.4333333 逐像素
    # 归属 · 覆盖档压线归更远档 · 64×64 连续场三档 1344/1344/1408 · 2×2 降采样 ≥50% 三种图案
    # + 恰 2⁄4 + 5×5 末圈按截断面积。入口 `checkRegionGeomAll`。与下一行分文件的缝 = 被测层
    # （量尺坏了每个数都假 / 装配坏了行错位），共用夹具在 `selftest_region_geom_fixture.h`
    # ——**单一出处**，否则表装配层那些手算期望值（`mask_px = 704`、1344/1344/1408）会各漂各的。
    selftest_region_geom.cpp
    # 「按区域算画质」出表链的**表装配层**自检段（`region_table` + 三个动作共用的两枚解析件）：
    # 空区域不建行 · `below_floor` 只是标记不是删行 · `share` 的分母 = 全帧像素 · mask_px = 材质类
    # ∩ 距离带 · 三级阶梯的网格口径各自正确（`block` 跟档走、窄带行过不了 50% 覆盖门时是 NaN 不是
    # 0）· JSON 逐字节确定性与 `grid`/`bands` 段的口径原文 · 阶梯档位表与引擎落盘侧的 debug 白名单
    # 对账 · `--frames` 去重升序与五条非法。入口 `checkRegionTableAll`。
    selftest_region_table.cpp
    # `regions` 两条腿共用的**采集名单装配**的自检段（2026-11-18 读回通路批）：`/state` 的
    # capabilities 解析（缺段不许退化成空清单）、我要的档 ∩ 图里实际有的、缺档该跳（外部臂
    # 没有 à-trous 的 `rtgi_diffuse` = 正常形态）还是该抛（用户点过名的）、格式与登记表对账、
    # 去重与顺序、`--motion` 词汇表与产物子目录。全部闭式：字符串进、名单出，不启引擎
    # （判据 = `selftest_capture_attachments.cpp` 头注的六条变异红线）。
    selftest_capture_attachments.cpp
    # `regions --motion dolly`（往返推拉 × 区域）那条**动态腿**的自检段（`region_motion.*`）：
    # 阶梯配对（哪个出场行吃哪两个进场行 · 档 0 不参与比值 · 阶梯被截断时不配对而不是凑）·
    # 滞后比的分子分母**都**吃掩膜（两份 fixture 只差 +5 落在掩膜内外，区域内的 lag 必须 0→5）·
    # 火点逐行取最大而不是相加 · 「回到原位姿 vs 静态收敛」只当分子另一端 · 无可配对行时三列
    # 全 NaN 而 `lag_rows = 0`（不是「零滞后」那个 0）· JSON 的阶梯账与两个落帧。
    # 另立一枚 TU 的缝 = **口径**：静态腿的判据长在「档位归属与网格」上，动态腿的长在「同一档位
    # 出现两次」上；两族断言挤在一枚 TU 里时（实测 740 代码行 > 500），改一条腿要翻另一条腿的
    # fixture。生产代码侧同一条缝 = `region_table.*` ↔ `region_motion.*`。
    selftest_region_motion.cpp
    # `regions` 动态腿的**画法本体**（`region_crops.*`：窗口 / 压暗 / 差分与量程 / 色带与色标 /
    # 三联拼图 / 图名）。另立一枚 TU 的缝 = **被测对象**：读数改了只有 `selftest_region_motion.cpp`
    # 该红，换一档量程（分位 vs max）或换一条色带只有这里该红；两族挤在一枚 TU 里时实测 589 代码行
    # > 500，改一条腿要翻另一条腿的 fixture。生产代码侧同一条缝 = `region_crops.*` ↔
    # `region_motion.*`（图名单 `selectMotionCropRows` 与位姿对 `farthestRoundTripPair` 都住在后者，
    # 所以那两条判据留在原 TU，没跟过来）。
    selftest_region_crops.cpp
    # `ssim` 口径层的闭式自检（2026-11-17「门关逐位锚 → 相似度」那一批）：恒等必须**逐位** =1.0、
    # 盒式模糊 r=1>r=2 单调降、加噪单调降、非有限与薄窗的剔除各一条、参数守卫各一条抛。全部喂
    # 合成 cv::Mat，一个文件都不碰（`ssim_metric.cpp` 是纯算子，读图/判决在 `ssim.cpp`，本 TU 不测）。
    selftest_ssim.cpp
    # luma-stats 口径层（P1-F1）：最近秩分位 / 亮度系数 / 钳位边界，纯函数合成数据。
    selftest_luma.cpp
    # 火点指标口径层（G-buffer 材质启发式分格 + 局部孤立对比），纯函数合成数据。
    selftest_firefly.cpp
    # 动态噪点口径层（同相位跨 cycle 摆幅 × 同款 G-buffer 材质分格），纯函数合成数据。
    selftest_motion_noise.cpp
    # `temporal` / `taa-swim`（护栏逼的两刀：temporal.cpp 926 代码行 > 500，里面住着**两台
    # 仪器**），缝按仪器切、缝说明全文见 `temporal_swim.h` 头注释。`temporal.cpp` = **锚点线**
    # （静止机位 + jitter 的抑制比：yawCam / runSequence / temporalDiffStat / cmdTemporal）；
    # `temporal_swim_metric.cpp` = 游动线**口径层**（平移搜索 freeShift / lagTranslation /
    # 相位与 λ 标定 / absMeasure / runSwimSequence，同 shadow_kernel_metric.* 那条「口径 vs
    # 仪器」的缝）；`temporal_swim.cpp` = 游动线**仪器层**（cmdTaaSwim 与阶段函数 + 判决线）。
    # 跨 TU 类型（SwimRun / FreeShift / LagStat / …）与 d6/d2 唯一出处 = `temporal_swim.h`。
    temporal.cpp
    temporal_swim_metric.cpp
    temporal_swim.cpp
    # `temporal-residual`（护栏逼的七刀：temporal_residual.cpp 1908 代码行 > 500，且九个函数被
    # 120 行 / 认知 15 两条点名，其中 runBistroCamera 认知 57、runBistroClipAblation 认知 43 双双
    # 过 30 ERROR 线），缝按**仪器**切、缝表全文见 `temporal_residual_metric.h` 头注释：
    #   · temporal_residual_metric.cpp        = **纯度量算子层**——折叠 / 分带 / 拒收分桶 / EMA 闭式，
    #     不碰引擎，selftest 直接打这一层（同 shadow_kernel_metric.* 那条「口径 vs 仪器」的缝）。
    #   · temporal_residual_target.cpp        = 合成靶**采集层**（R0–R4 + 批 13.7 长短窗 B1–B4）。
    #   · temporal_residual_target_verdicts.cpp = 合成靶**判据层**（验参 → 出表 → 7 判据 → 台账）。
    #   · temporal_residual_bistro.cpp        = bistro **采集原语** + 批 13.10 历史拒收交叉表。
    #   · temporal_residual_bands.cpp         = 批 13.7c 静止态「亮度 × 梯度」二维分带出表。
    #   · temporal_residual_bistro_camera.cpp = 一机位**编排**（六组顺序 / 两条守卫 / 热图 = 契约）。
    #   · temporal_residual_bistro_abl.cpp    = 批 13.11 裁剪消融 A/B 臂集与两个 sweep。
    #   · temporal_residual_moving_bands.cpp  = 批 13.9 移动机位分带（两把尺子共用的出表与判决）。
    #   · temporal_residual.cpp               = 命令入口与变体分岔。
    # 跨 TU 类型（Run / BistroRun / BistroReject / RejectReport / BandReport / SwingCore）、阈值常量
    # 整块与 d6/d4/d2/dExp 唯一出处 = `temporal_residual_metric.h`（⚠ 该头只准 temporal_residual*.cpp
    # include：d6/d2 与 temporal_swim.h 同名同签名，同 TU 双 include 会重定义报错）。
    temporal_residual_metric.cpp
    temporal_residual_target.cpp
    temporal_residual_target_verdicts.cpp
    temporal_residual_bistro.cpp
    temporal_residual_bands.cpp
    temporal_residual_bistro_camera.cpp
    temporal_residual_bistro_abl.cpp
    temporal_residual_moving_bands.cpp
    temporal_residual.cpp
    # `temporal-motion` 家族（护栏逼的十三刀：temporal_motion.cpp 2748 代码行 > 500，且里面
    # 住着**六台各自独立的仪器**），缝按**仪器**切、缝说明见 `temporal_motion.h` 头注释：
    #   · temporal_motion_metric.cpp  = **口径层**——内容位移闭式解 / 平移 / 峰值池化 / 拒收分桶 /
    #     逐帧 argmin 对齐 / 偏差与抖动相位拟合 / 尾长阶梯 / 静止收敛差（同 `shadow_kernel_metric.*`
    #     那条「口径 vs 仪器」的缝，这一层不启引擎）。
    #   · temporal_motion_collect.cpp = **采集层**——`collectGroup`「一组 = 一个引擎进程」，六台
    #     仪器共用这一条链；只碰引擎与磁盘，不做判据算术。
    #   · temporal_motion_report.cpp  = 批 13.9 移动机位「亮度 × 梯度」分带出表与三分支判决。
    #   · temporal_motion.cpp         = `temporal-motion` 入口（头注释 = 整族的设计与红线全文）。
    #   · temporal_feedback.cpp       = `temporal-feedback` 运动态 feedback 扫描（采集 + 守卫 + 出表）。
    #   · temporal_feedback_still.cpp = 同台的**静止态对照**（窗棂残余 swing + 借掩码口径两列）。
    #   · temporal_feedback_judge.cpp = 同台的 **fb 曲线聚合与四条判决线**（缝 = 出表 vs 判决）。
    #   · temporal_tail.cpp           = `temporal-tail`（spin 版）鬼影尾长直测。
    #   · temporal_smear.cpp          = `temporal-tail --motion camera` 的**采集与打表**。
    #   · temporal_tail_camera.cpp    = 同台的**闸门与判决编排**（缝 = 采集 vs 判据，同
    #     `temporal_residual_target*.cpp` 那条缝）。
    #   · temporal_step.cpp           = `temporal-tail --motion step` 的 TAA 臂与判决线。
    #   · temporal_step_fsr.cpp       = 同台的 FSR 臂集（缝 = 同一台仪器的 TAA 臂 vs FSR 臂）。
    # 跨 TU 的类型（Spec / Group / TailRow / SmearAngle / StepArm / …）、阈值常量与 d4/d2/pct2
    # 唯一出处 = `temporal_motion.h`（⚠ 该头只准本族 .cpp include：`Group`/`kSize` 与
    # `temporal_flicker_metric.h`、`temporal.cpp` 的同名件在同一个二进制里，靠 `tmotion` 命名空间隔开）。
    temporal_motion_metric.cpp
    temporal_motion_collect.cpp
    temporal_motion_report.cpp
    temporal_motion.cpp
    temporal_feedback.cpp
    temporal_feedback_still.cpp
    temporal_feedback_judge.cpp
    temporal_tail.cpp
    temporal_smear.cpp
    temporal_tail_camera.cpp
    temporal_step.cpp
    temporal_step_fsr.cpp
    temporal_step_denoise.cpp      # `temporal-tail --motion step --denoise` 的去噪臂集（同台仪器、另一族臂）
    # `temporal-flicker`（护栏逼的一刀：temporal_flicker.cpp 571 代码行 > 500），缝按**仪器层次**切、
    # 缝说明全文见 `temporal_flicker_metric.h` 头注释。`temporal_flicker_metric.cpp` = **口径层**
    # （闭式解 / 反标定 / Hann 半谱 / 帧差分位 / 边缘定位 / measureGroup，不碰引擎、selftest 用
    # 闭式直接测，同 shadow_kernel_metric.* 与 diff_struct_metric.* 那条缝）；`temporal_flicker.cpp`
    # 留采集 + 命令 + 判决线。跨 TU 类型（Group）与常量（kPi）唯一出处 = `temporal_flicker_metric.h`。
    temporal_flicker_metric.cpp
    temporal_flicker.cpp
    # `temporal-homography`（护栏逼的两刀：temporal_homography.cpp 824 代码行 > 500，且
    # reportMovingBandsFromHomography / cmdTemporalHomography 双双认知 >30 ERROR），缝按**仪器
    # 层次**切、缝说明全文见 `temporal_homography_metric.h` 头注释。这台判据工具是三层，故三刀：
    #   · temporal_homography_metric.cpp = **重投影算子层**——闭式单应 + 与引擎 TAA 逐式同权重的
    #     重建核（Catmull-Rom / Lanczos3 / 双线性）+ 三条核自检（恒等性 / 整数平移 / 与
    #     cv::warpPerspective 比量级）+ 两条分位口径 + α 扫描。同 shadow_kernel_metric.* 那条
    #     「口径 vs 仪器」的缝；三条 check 是仪器自己的标定锚点，权重系数一个都不许化简。
    #   · temporal_homography_bands.cpp  = **运动带判据层**——分带尺子（含 τ 的实测覆盖）、可测性
    #     守卫的执行与回显、六格表 + 材质归因 + 三分支判决（判决线在 temporal_residual.h）。
    #   · temporal_homography.cpp        = **采集与命令**——runHomography + deliveryGlb +
    #     cmdTemporalHomography（CLI 生命周期、读数表、守卫闸门）。
    # 跨 TU 类型（WarpKernel / HomoStat / SrcMap / MovingBandRuler / MovingBandReport）与常量
    # （kFovDeg）唯一出处 = `temporal_homography_metric.h`。
    temporal_homography_metric.cpp
    temporal_homography_bands.cpp
    temporal_homography.cpp
    temporal_yaw_remap.cpp
    material_attribution.cpp
    # `imgqa regions` 的**仪器层**（交付配置副本 + 开 picking 例外门 + RPC 钉机位并读回 + 绝对锚
    # 采一张 object_id + 落三件产物 + 两遍确定性对账 + 退出码）。缝 = 生命周期阶段：分类口径在
    # `region_labels.cpp`、glb 解析在 `material_attribution.cpp`（一份，不在这里重写）、**表的列**
    # 在 `regions_report.cpp`；本文件只管「起不起得来、读没读到盘、产物落哪、红不红」。
    # 🔴 拆成两刀的触发点照实记：拆之前本文件 451 代码行（工具侧上限 500 = `tools/checks/config.py`
    #   的 `TOOL_FILE_THRESHOLD`）已贴墙，而下一轮要往报告面加「按区域出画质指标」的列——那是
    #   「口径」那一侧的改动，与采集无关。缝按职责（表的列 vs 引擎生命周期），不是给文件找空位。
    regions.cpp
    regions_report.cpp
    # `regions` 的三个新切面（本轮加 `--capture` / `--labels` 时切的三刀；触发点照实记：
    # 拆之前 `regions.cpp` 375 代码行，而两个新动作各要 ~200 行——全塞进去必然撞 500，
    # 而「塞得下」也不是理由，见下面每条的缝判据）。
    #   · regions_pose.cpp        = **位姿读法与回显对账**：三个动作（--build-labels / --capture /
    #     --labels）都要求同一取景，各抄一份「manifest 的 camera 块怎么读、容差多少」的漂移
    #     表现不是报错，而是三份产物来自三个取景 ⟹ 跨臂对账当场失效。
    #   · regions_instrument.cpp  = **两个动作必须共用的解析件**：路径展开（同一个 `--out` 必须
    #     指到同一个目录）、`--frames` 清单（采的与读的是同一批帧号）、帧目录 manifest 的读法
    #     （附件**按名字认**，不按位置猜）。
    #   · regions_capture.cpp     = `--capture` 的生命周期（交付副本 + rtgi 两枚门 → 一次引擎进程
    #     按帧号推进 → `/readback` 点名三枚 debug 附件 → 落帧与六件附件两条守卫 → 臂目录 + 台账）。
    #     采集路径照抄既有件（`makeProfile` / `Engine` / `Engine::readback`），**没有**另写 RPC。
    #   · regions_measure.cpp     = `--labels` 的生命周期（标签 `.bin` + 图例 JSON + 臂目录 →
    #     几何距离场 + 三档 luma → 表 / JSON / 每行一张 2× 裁剪 PNG）。不起引擎、不改任何判据。
    regions_pose.cpp
    regions_instrument.cpp
    regions_capture.cpp
    regions_measure.cpp
    # `--motion dolly` 这条腿（往返推拉 × 区域，本轮加的第二个动作对）：
    #   · region_motion.cpp        = **纯度量层**：阶梯配对（哪个出场行吃哪两个进场行）+ 把三列
    #     算到区域掩膜上 + 逐行到逐区域的聚合。🔴 本层零公式：滞后比 = `rtgiLagStat`（上一轮给它
    #     加了一枚默认空的 `mask` 参数，`rtgi-dolly` 的调用点一个都没改 ⟹ 它自己的读数逐位不变）、
    #     相邻差 = `rtgiTemporalResidual`、聚合 = `rtgiSummarize`、DCR/火点 = `region_metric`。
    #     2026-11-17 起三列**同一量纲**（线性辐亮度域的 `.bin`），字节域那条 PNG 路在本仪器上
    #     没有调用点了（口径 → `region_motion.h`）。
    #   · region_motion_report.cpp = 同一张表的**出表面**（JSON 形状 + stdout 表）。拆出去的缝 =
    #     「算子 vs 呈现」（改列名/量纲声明/读法提示不动判据，改配对与聚合才动判据），先例 =
    #     上面静态那一侧的 `regions_report.cpp` 与同族仪器的 `rtgi_dolly_report.cpp`。
    #   · regions_motion.cpp       = 采集生命周期（阶梯 + 逐行「RPC 写位姿 → 绝对锚采 PNG（只为
    #     兑现帧锚）→ 同位姿再发 /readback 取线性件」+ `rows.json` 账本；机制照抄 `rtgi_dolly.cpp`）。
    #   · regions_motion_measure.cpp = 出表生命周期（读账本 + 逐行线性件 + **静态那一跑**的几何当
    #     区域与距离带 ⟹ 动态表与静态表是同一批区域 id + `--floor-json` 读地板臂那张同口径表并
    #     裁决可比性；不起引擎）。
    #   · regions_motion_floor.cpp   = 上条里「**另一臂**的结果表能不能当本臂的分母」那一族判据
    #     拆出来（2026-11-18 读回通路批）。缝 = 改动原因不同轴：本层只判跨产物可比性（另一个目录
    #     里另一次运行的 JSON 与本臂尺子指纹逐格对账，零像素运算），measure 那台判「本臂产物 →
    #     三列」（列的口径变了才动它）。拆的触发点也是硬的：measure 拆前 499 代码行贴着工具侧
    #     500 上限，而它的编排函数 135 行 / 认知复杂度 17 已同时顶穿两条线。纯搬移核对 =
    #     非注释行多重集差只含改名规则与本批新加的「腿必须一致」那条守卫。
    region_motion.cpp
    region_motion_report.cpp
    regions_motion.cpp
    regions_motion_measure.cpp
    regions_motion_floor.cpp
    # `regions --fields`（读回通路批）：把已采到的浮点附件逐枚逐通道出描述统计。
    # 单独一个 TU 的理由：它**不属于采集也不属于出表**那条腿（不起引擎、不读 glb、不裁决画质），
    # 判的是「仪器有效」（附件有没有被写 / 是不是常数 / 量级对不对）；混进 `regions_capture.cpp`
    # 或 `regions_measure.cpp` 就是把两种改动原因捆在一个文件里。算子全在 `raw_view.h`，
    # 本 TU 只有「找产物目录 + 打印」—— 所以它也不进 selftest（阳性锚 = 实跑读数落盘）。
    regions_fields.cpp
    # 动态表的**裁剪图**（用户加的口径：指标要能被眼睛复核）：画法本体是纯函数，与 IO 分两刀——
    #   · region_crops.cpp          = 开窗（bbox+8 外扩并夹到画面内）/ 区域外压暗 25%（**不描边**）/
    #     2× 最近邻 / 图名 / slot 清单解析。`kCropScale` 的唯一出处也在这里（静态腿
    #     `regions_measure.cpp` 同吃这一枚，改它 = 两条腿一起改）。
    #   · regions_motion_crops.cpp  = 只读那几行的 PNG、落盘、出清单 JSON（窗口逐张回显 = 跨臂比图
    #     时「同窗」的唯一证据）。
    region_crops.cpp
    regions_motion_crops.cpp
    aa_coverage.cpp
    # 批 N6d 步 0：软影滤波轴量具（交付配置五臂 + 太阳角敏感度）。另立 TU 的理由同 aa_coverage：
    # 判据本体（度量口径 + 三条判决线的阈值理由）与 CLI/引擎生命周期不是同一条改动缝。
    shadow_softness.cpp
    # `shadow-kernel-scale`：CSM 核尺度漂移量具（程序化 penumbra_ladder 靶 + 三臂 + 世界米制
    # 半影宽度）。拆两 TU 的缝 = **口径 vs 仪器**：`shadow_kernel_metric.cpp` 是三个纯算子
    # （selftest 用闭式直接测，不启引擎），`shadow_kernel_scale.cpp` 是三臂采集 + 读数表 +
    # 三条判决线。常数唯一出处 = `shadow_kernel_metric.h`（两处各抄一份 = 第二份真相）。
    shadow_kernel_metric.cpp
    shadow_kernel_scale.cpp
    # `shadow-grain`：出厂档不许吃掉真实影带（程序化 shadow_grain 靶·多缝深组 + 六臂 +
    # 闭式存活率刻度）。拆 TU 的缝 = **口径 vs 仪器内部**：`shadow_grain_metric.cpp` 是
    # 四个纯算子（覆盖度场 / 跳变密度 / 逐带跳变计数 / 逐带存活率，selftest 用闭式直接测，
    # 不启引擎）；仪器内部再按职责切（护栏：单文件 < 500 代码行；先例 ao_noise /
    # temporal_residual）：`shadow_grain.cpp` = 臂表 + 采集 + 回显对账 + 在场闸门 + 入口，
    # `shadow_grain_target.cpp` = manifest 测量接口 + 投影窗/列区间，`shadow_grain_judge.cpp`
    # = 三条判决线。跨 TU 类型与量具常数唯一出处 = `shadow_grain.h`（口径常数在
    # `shadow_grain_metric.h`）。⚠ 其中的**覆盖度场**是薄封装：实现与 `seamCovField` 合并成
    # `shadowCoverageField`（唯一实现住 `shadow_seam_metric.cpp`，2026-12-07；两份旧代码逐字节相同）。
    shadow_grain_metric.cpp
    shadow_grain_target.cpp
    shadow_grain_judge.cpp
    shadow_grain.cpp
    # `shadow-cutout`：MASK 材质的阴影必须做 alpha 镂空（commit 62bb181 的像素级判据）。
    # 拆 TU 的缝 = **口径 vs 靶 vs 贴图 vs 判决**：`shadow_cutout_metric.cpp` = 纯度量
    # （多边形栅格化 / 区域均值 / 域外统计 / alpha 覆盖率，selftest 闭式直测）；
    # `shadow_cutout_target.cpp` = manifest measure 块 + 投影 + 四边形互斥守卫；
    # `shadow_cutout_texture.cpp` = GLB 内嵌 baseColor PNG 的覆盖率对账（生成器漂移守卫）；
    # `shadow_cutout_judge.cpp` = 三条判决线；`shadow_cutout.cpp` = 臂表 + 副本配置 + 采集 +
    # 回显对账 + 前置自检 + 入口。跨 TU 类型与常数唯一出处 = `shadow_cutout.h`。
    shadow_cutout_metric.cpp
    shadow_cutout_target.cpp
    shadow_cutout_texture.cpp
    shadow_cutout_judge.cpp
    shadow_cutout.cpp
    # `transparent-gi`：透明（BLEND）段必须消费 RTGI 探针网格（债-181）。拆 TU 的缝 =
    # **口径 vs 靶 vs 判决 vs 采集**（同 shadow_cutout 的四切法）：
    # `transparent_gi_metric.cpp` = 红度算子（selftest 闭式直测；多边形算子复用
    # shadow_cutout_metric 的那一份，不抄第二份）；`transparent_gi_target.cpp` = manifest
    # measure 块 + 投影 + 五区/红块互斥守卫 + 可单测前置；`transparent_gi_judge.cpp` = 三条
    # 判决线；`transparent_gi.cpp` = 副本配置 + 采集 + 入口。跨 TU 类型与常数唯一出处 =
    # `transparent_gi.h`。
    transparent_gi_metric.cpp
    transparent_gi_target.cpp
    transparent_gi_judge.cpp
    transparent_gi.cpp
    # `readback`：同帧原始回读（ao + gbuffer_position + gbuffer_normal）。拆 TU 的缝 =
    # **纯判据 vs 仪器**（同 transparent_gi 的拆法）：
    #   · `readback_metric.cpp` = 纯判据层（容器契约 / 三个投影算子 / AO 分布 / 逐字节相同），
    #     不碰引擎、不碰 OpenCV，`imgqa selftest` 用合成字节直接打；
    #   · `readback.cpp` = 仪器层（冻结配置自检 + Engine 会话 + RPC + 读盘 + 四条 Verdict + 台账）。
    # 🔴 只 import `raw_image`（容器格式契约），不 import `capture_sink`——投影转换正是 J2 要
    # 拍的独立第二实现。
    readback_metric.cpp
    readback.cpp
    # `rawdiff`（债-199）：两臂各两次同构建回读的 raw 附件逐位对拍，**不启引擎**。拆 TU 的缝 =
    # **纯判据 vs 仪器**（同 readback 的拆法，缝按职责不按行数余量）：
    #   · `rawdiff_metric.cpp` = 纯判据层（标量位模式 ULP / half·float 本地解码 / 逐 texel 差 /
    #     分类与自校准地板裁决），不碰引擎、不碰磁盘、不碰 OpenCV，`imgqa selftest` 用
    #     encodeRawImage 合成容器直接打；
    #   · `rawdiff.cpp` = 仪器层（读四份 manifest / 四组 .bin、前置装配、出表 + JSON + 退码）。
    # 两层都只走 `raw_image::parseRawImageHeader` 这一份容器解析，manifest 字段口径照 readback.cpp。
    rawdiff_metric.cpp
    rawdiff.cpp
    # `ao-gt`：逐像素 SSAO AO vs GT 天空可见度（report-only）。拆 TU 的缝 = **纯判据 vs 仪器**
    # （同 readback 的拆法）：
    #   · `grid_sample.cpp` = **中性采样层**（`ao-gt` 与 `gi-gt` 共用）：三线性寻址 / oct 编解码 /
    #     网格收窄，纯函数、不碰引擎。抬出来的判据 = 「两张仪器消费同一份网格寻址」——复制一份
    #     会让两台的<逐像素>读数看着可比、其实地址不同（AGENTS 哲学第 1 条）。
    #   · `ao_gt_metric.cpp` = 纯判据层（逐探针 AO / 分布统计 / 覆盖守卫 / J1·J2 本体），
    #     不碰引擎、不碰 OpenCV，`imgqa selftest` 用合成字段直接打；
    #   · `ao_gt.cpp` = 仪器层（冻结配置自检 + 删除陈旧产物 + Engine 会话 + `/readback` +
    #     读 GT bins + 调 metric + 打印 + 台账）。
    grid_sample.cpp
    ao_gt_metric.cpp
    ao_gt.cpp
    # `gi-gt`：逐像素辐照度域 L1——渲染器消费的高档 GI 网格 vs GT 总传输（债-175 的 L1 常驻化，
    # report-only）。拆 TU 的缝同 ao-gt：`gi_gt_metric.cpp` = 纯判据层（逐像素三线性取四场 27
    # 系数 / 两套归一化 / 分位数 / 阳性对照 / 天空份额 / per-band / J1·J2 本体，selftest 用合成
    # 样本直打）；`gi_gt.cpp` = 仪器层（配置自检 + 删 6 份陈旧产物 + Engine + `/readback` + 读
    # 四份 cells + 打印 + 台账）。网格寻址复用 `grid_sample.cpp`，不抄第二份。
    gi_gt_metric.cpp
    # 直接辐照度 GT 臂（债-175 第 ① 步 L1 的 NEW 半边）：按“失效形态”另立——SH 层坏在
    # “插值/卷积/覆盖守卫”，直接臂坏在“可见性判据/缝隙带/采样表与方向表布局/颜色表下标”。
    # 纯积分 + 三路统计 + 逐像素采集都在这里；`gi_gt.cpp` 只编排生命周期。
    gi_gt_direct.cpp
    # 直接臂的**输入布局层**（三张落盘表 → 类型化记录 + 尺寸/方向/格点守卫）。与积分层分 TU：
    # 本层坏在“读错文件/布局漂了”，积分层坏在“可见性/权重”——排查路径不重叠。
    gi_gt_direct_io.cpp
    # `gi-gt` 第四路 = **同位置探针 SH9 截断**（`gi_gt_truncation.{h,cpp}`）：取每枚探针
    # 自己的位置与自己的 `rt_gt_sky_cells`，在共享的 10 个 `rtgiL1Normals()` 上比
    # `E_gt_SKY_SH9` vs 直接天空积分，把"纯 SH9 截断"从上一刀 per-pixel representation 的
    # "网格空间放置"里分出来。缝 = 失效形态：per-pixel 臂坏在 G-buffer 解码/覆盖守卫/插值，
    # 本层坏在探针坐标与 cell 配对/直接臂复用像素结果；读盘仍走 `gi_gt_direct_io.cpp`。
    gi_gt_truncation.cpp
    # 两段（proc / bistro）共用的采集生命周期件：读盘 / manifest 解析 / 陈旧产物删除 /
    # 统一格式。复制第二份 = 同一次 /readback 的容器契约会在两条臂上各自漂。
    gi_gt_capture.cpp
    # 冻结配置的**语义自检**（`loadRtgiSceneFacts` 的类型化事实 → 门位 + 网格逐项比较）。
    # 替换按字符格式钉 lua 文本：后者对单行 grid / 多行 ao 这类同义排版会误红。
    gi_gt_config.cpp
    # bistro 段的落盘文件头解析 + payload 守卫（纯函数，selftest 直打）：坏 magic / 截断
    # payload / pixelCount 与 width×height 不符 / 负值——在本层大声抛，不进入逐像素统计。
    gi_gt_pixel_direct_io.cpp
    # bistro 段 = GPU 逐像素直接 GT（`/readback` + `/gt-direct`），三路统计 + J1/J2。
    # 与 proc 段分 TU 的缝 = 直接 GT 的来源（工具闭式积分 vs 引擎 GPU 落盘）。
    gi_gt_bistro.cpp
    # bistro **同探针臂**（2a：bistro 的纯 SH9 截断）= 引擎 `RtGtProbe` 落盘的
    # `rt_gt_probe_direct.bin`（KDXGTP1，6 float/对）× GT 两份 SH9 cells，在共享 10 法向上出
    # `per-probe-total` / `per-probe-sky`。缝 = 失效形态：逐像素臂坏在 G-buffer 解码/覆盖守卫，
    # 本层坏在文件头/对序/法向行序（两侧同吃 kdxbase `rtgi_l1_normals`）。纯函数，selftest 直打。
    gi_gt_probe_direct.cpp
    # **表面探针臂**（阶段 3：表面位置上的纯 SH9 截断）= 表面两文件的读入守卫（KDXSPC1 /
    # KDXSPV1）+ 三方 count 互推 + 逐对统计 + 打印 + J1/J2。声明面与体探针档共用
    # `gi_gt_probe_direct.h`（两档共用一把尺子的机器形态）；拆 TU 的缝 = 哪一档臂——体探针档坏在
    # GT cells 配对/格点/配置 res，表面档坏在互推/烘焙 cells 读法/天空子场缺失被读成 0，
    # 而统计核（`GiGtPair*`）与 `probeBothAlive` 是共享的（共享尺子，分开测量）。
    gi_gt_surface_probe.cpp
    gi_gt.cpp
    # ── 2AFC 盲选仪（债-175 的验收步：出厂 bake vs 真 GT 的同机位配对图 + 算分）──────────────
    # 缝按**失效形态**切六个 TU（混在一起红了分不清是谁坏；同 rtgi-grid / gi-gt 的切法）：
    #   · gi_ab_poses.cpp    = **机位表**（量具的固定输入）。存字面量 + 闭式描述两套编码，
    #     自检断言两者一致（±1e-9）——只存一套时「取景被改」与「公式被改」在数据上不可区分。
    #     四方（出题/判据/算分/自检）共用同一份机位号，复制第二份 = pair 7 是哪台相机各说各话。
    #   · gi_ab_math.cpp     = **纯算子层**（LCG / 平衡随机化 / Wilson / 精确二项 / 并排几何 /
    #     answers 解析）。不碰引擎、不读盘、不碰 OpenCV ⟹ selftest 直接打。出题端与算分端共用，
    #     它红了两个命令一起红——这是**想要**的耦合。
    #   · gi_ab_config.cpp   = **冻结配置语义自检**（照 gi_gt_config 的形态：吃类型化事实逐项
    #     比较，不按 lua 字符格式钉键）。与 gi-gt 那两份的差别 = 同一枚 `direct_gt` 在两臂上是
    #     两个相反的期望（bake 要缺省/false、GT 要恰一枚 true），外加「同名键计数」抓
    #     「插入变成两枚 direct_gt ⟹ 后写覆盖前写、哪一臂没有唯一答案」。
    #   · gi_ab_capture.cpp  = **采集层**（配置副本 staging + 一臂一遍的引擎会话）。坏在
    #     「跑不成 / 注入没生效 / 图没落盘」；不读图、不算差异、不出 Verdict。
    #   · gi_ab_artifact.cpp = **交付物层**（差异度量 / 并排图 / 答案键读写 / README）。坏在
    #     「图拼错 / 键写错 / 差异算错」，无引擎 ⟹ selftest 直接打。
    #   · gi_ab.cpp          = **出题端编排**（四趟采集 → 确定性断言 → 配对 → 落盘 → J1/J2 →
    #     台账）；gi_ab_score.cpp = **算分端**（answers.txt + key.json → 命中率 + Wilson CI +
    #     精确 p；不起引擎、不写 answers.txt）。
    # 🔴 两个命令都**没有画质阈值**：判据由人答，工具只出题和算数（阈值 = 把人的判断偷换成
    #    工具的判断，而那条线没人推过）。
    gi_ab_poses.cpp
    gi_ab_math.cpp
    gi_ab_config.cpp
    gi_ab_capture.cpp
    gi_ab_artifact.cpp
    gi_ab.cpp
    gi_ab_score.cpp
    # `shadow-cascade-seam`：相邻级联对阴影的分歧（远级簇 LOD 不许造出级联交界缝，债-110）。
    # 拆 TU 的缝 = **口径 vs 仪器内部**（四切法照 shadow_grain，但**没有 target TU**：本仪器
    # 的区域是与几何无关的固定带，理由住 `shadow_cascade_seam.cpp` 头注「区域为什么是固定带」）：
    # `shadow_seam_metric.cpp` = 口径层（覆盖度场 / 翻转率 / 最硬横向台阶，被 selftest 闭式直测）；
    # `shadow_cascade_seam.cpp` = 臂表 + 采集 + 引擎回显对账 + 🔴 簇路径生效闸门 + 入口编排；
    # `shadow_cascade_seam_judge.cpp` = 三条判决线。跨 TU 类型与量具常数唯一出处 =
    # `shadow_cascade_seam.h`（口径常数在 `shadow_seam_metric.h`）。这里的**覆盖度场**
    # `shadowCoverageField` 是全影族共用的一份（`grainCoverage` / `seamCovField` 各是带自己
    # eps 的薄封装，2026-12-07 合并）。
    shadow_seam_metric.cpp
    shadow_cascade_seam_judge.cpp
    shadow_cascade_seam.cpp
    # `shadow-caster-survival`：阴影遮挡体存活率（**绝对量**判据，参照 = D=-1 全量几何；补
    # shadow-cascade-seam 对「四级一起变差」的结构失明，债-139）。拆 TU 的缝 = **口径 vs 仪器内部**
    # （四切法照 shadow-cascade-seam，同样**没有 target TU**——区域 = 全幅 + 固定近场带）：
    # `shadow_survival_metric.cpp` = 口径层（面积存活率 / 连通块分档存活率 / 消失-变淡归因 /
    # 闸门 C·D，被 selftest 闭式直测）；`shadow_caster_survival.cpp` = 臂表 + 双机位采集 +
    # 引擎回显对账 + 四道闸门 + 扫描表；`shadow_caster_survival_judge.cpp` = J1（INFO 不判）+
    # J2（单调性）。跨 TU 类型与量具常数唯一出处 = `shadow_caster_survival.h`（口径常数在
    # `shadow_survival_metric.h`）。`cluster_path_gate.cpp` = 簇路径生效闸门（本仪器与
    # shadow-cascade-seam **共用一份实现**——needle 名单抄两份 = 第二份真相，见其头注释）。
    cluster_path_gate.cpp
    shadow_survival_metric.cpp
    shadow_caster_survival_judge.cpp
    shadow_caster_survival.cpp
    # `edge_profile_metric.cpp` = 两台仪器**共用**的「一条剖面上的上升沿」数值层（最大梯度 →
    # 走行定过渡区 → 平台中位数 → 阈值过零 → 亚像素插值）。挂号判据不是行数而是 AGENTS 哲学
    # 第 1 条：`shadow-edge-ruler`（过渡**位置**）与 `rtgi-motion` 的边宽列（过渡**宽度**）本来
    # 各写一遍这套数值本体 = 两条访问路径各吃一份副本，日后一边修了过零判据的边界归属，另一边
    # 静默留着旧行为，而两台读数都会被读成「同一个算子」。**文案不共用**（各台仪器的失败归因
    # 是它自己的判据面，`selftest_edge.cpp` 按子串逐条钉着），所以搬移后它那条自检一字未改
    # ——那条自检本身就是这次搬移的判据。口径与被测算子 → 该文件头注。
    edge_profile_metric.cpp
    # `shadow-edge-ruler`：影边世界位置**绝对尺**（真值 = 闭式算术，补两台「拿渲染比渲染」
    # 仪器对共模错误的结构失明）。拆 TU 的缝 = **口径 vs 仪器内部**（四切法照
    # shadow-caster-survival）：`shadow_edge_metric.cpp` = 口径层（50% 过零点 / 世界毫米换算 /
    # 级联公式链闭式 / 闸门 C·D，被 selftest 闭式直测）；`shadow_edge_target.cpp` = manifest
    # measure 块读取 + 扫描线构造 + 两个独立实现的公式链对账；`shadow_edge_ruler.cpp` = 臂表 +
    # 采集 + 引擎回显对账 + 四道闸门 + 误差曲线；`shadow_edge_ruler_judge.cpp` = J1/J2（INFO
    # 不判）+ J3（单调性）。跨 TU 类型与量具常数唯一出处 = `shadow_edge_ruler.h`（口径常数在
    # `shadow_edge_metric.h`）。第 8 例外门（换 entities 装靶）住 `engine_profile_gates.cpp`。
    shadow_edge_metric.cpp
    shadow_edge_target.cpp
    shadow_edge_ruler_judge.cpp
    shadow_edge_ruler.cpp
    # `shadow-edge-rebase`（相对坐标批 5 第 2 刀）：四格对拍（2 工作点 × 2 开关态）的臂表 +
    # 采集 + 回显四查 + G1–G6 + J-R1/R2/R3。复用 ruler 的口径层与靶读取（`loadEdgeTarget`
    # 收 stem 参数），🔴 不抄第二份真值——闭式可量性预判 `plateMeasurableInCascade` 已抬成
    # 跨 TU 面（`shadow_edge_ruler.h`），两台仪器共用。第 9 例外门住 `engine_profile_gates.cpp`。
    shadow_edge_rebase.cpp
    shadow_edge_rebase_judge.cpp
    # `material-swim`（债-152 的守卫：材质场世界不变性）。拆两 TU 的缝同 shadow_edge_*：
    # `ground_field_metric.cpp` = **口径层**（世界 y=0 平面二值场：重投影 / 共同格计数 /
    # 平移搜索，被 selftest_material.cpp 闭式直测），🔴 同时是 `swim`（影场）与 `material-swim`
    # （材质场）**共用**的那一份对拍口径——从 rig_shadow_field.cpp 的匿名 namespace 抬出来，
    # 不是抄第二份（AGENTS 哲学第 1 条：两份口径会漂，漂了之后两台仪器各说各话）；
    # `material_swim.cpp` = 仪器层（六臂表 + 采集 + 回显对账 + G1–G5 + J1–J4）。
    ground_field_metric.cpp
    material_swim.cpp
    # `shadow-swim-flat`（债-139 结案批：零起伏平地上影场的世界不变性）。拆 TU 的缝同上一条
    # （口径 vs 仪器），但**口径层必须是另一份**：`ground_field_metric` 刻意保持 float32（它的
    # 判据是计数阈值，换精度 = 改判据），而四格对拍要跨 |x| = 1e6 工作点——float32 在那里 ULP =
    # 0.0625 m，比本仪器要分辨的 5.7–24 mm 纹素还粗。故：
    #   · `shadow_transport_metric.{h,cpp}` = **口径层**（double 域地面搬运 / 影缘侵蚀带 / 光度
    #     可信集 / 翻转与 |Δcov| 读数 / 平移搜索），被 `selftest_swim_flat.cpp` 闭式直测；
    #     🔴 cov 场与二值阈值**复用** `seamCovField` / `kSeamBin`，不另立第二份覆盖度定义
    #   · `shadow_swim_flat.cpp`        = 仪器层（四格 × 两机位 × 两臂采集 + 回显对账 + 出表）
    #   · `shadow_swim_flat_judge.cpp`  = 闸门 G1–G5 + 五条判决线（缝 = 出表 vs 判决，同 rebase）
    # 靶读取 / 级联闭式 / 靶同源判据全部复用 `shadow_edge_*`，一份都不另写。
    shadow_transport_metric.cpp
    shadow_swim_flat_judge.cpp
    shadow_swim_flat.cpp
    # `shadow-swim-wall`（债-139 第二半，**竖直**接收面）：三刀切法照 shadow-swim-flat，缝同
    # 「仪器 vs 口径 vs 判定」——`shadow_swim_wall.cpp` = 臂表 + 采集 + 编排，
    # `shadow_swim_wall_judge.cpp` = 闸门 + 判决线，`shadow_wall_metric.*` = 口径层（上两行）。
    # 第四刀（`shadow_swim_wall.cpp` 到 504 代码行 > 500）按**要不要引擎**切，不是按行数找空位：
    #   · `shadow_swim_wall_target.cpp` = **零引擎那一半**——manifest 读取 + 机位构造 + 闭式门面
    #     掩码/视深场。判据可机器核对：**剥掉注释后**本文件里 `makeProfile` / `runEngineOnce` /
    #     `readEngineLog` / `readPngBgr` 各 0 次，因此没有 GPU 也跑得完（同 `shadow_edge_target.cpp`
    #     的职责，也同「这段逻辑需不需要一个 VkDevice 才能跑」那条分层判据）。
    #   · `shadow_swim_wall.cpp`        = **起引擎那一半**——一臂 = 一次 `makeProfile` +
    #     `runEngineOnce`，加回显对账、派生场装配与出表编排。
    # 两侧各自的改动原因不同：改测量接口形状（manifest 换键 / captureSize 换口径）只动前者，
    # 改臂表与配置门（钉哪级、门开门关、帧号）只动后者。
    shadow_swim_wall_target.cpp
    shadow_swim_wall.cpp
    shadow_swim_wall_judge.cpp
    # `blend-sort`（债-132 结案：把刀3 那份透明排序输入接成常驻检查）。拆两 TU 的缝同上一条
    # （口径 vs 仪器）：`blend_sort_metric.cpp` 是纯度量（投影 / 合成 / 判别力 / 三条拒跑条件，
    # selftest 用合成输入闭式直接测，不启引擎、不读文件、不碰 OpenCV），`blend_sort.cpp` 是仪器
    # （复制冻结配置目录 → 跑引擎 → 取四区像素 → 比字节 → 落台账）。常数唯一出处 =
    # `blend_sort_metric.h`；显示链不在任何一份里，吃 `analytic.cpp` 的 `toBytes`。
    blend_sort_metric.cpp
    blend_sort.cpp
    # `blend-lit`（债-134 先决：透明段 lit 变体的常驻像素贡献判据）。拆 TU 的缝同上一条
    # （口径 vs 仪器）：`blend_lit_metric.cpp` 是纯度量（解析投影 → footprint、背景板铺满对账、
    # 双臂逐像素按 footprint 内外分桶；selftest 用合成两臂小图闭式直测，不启引擎、不读文件），
    # `blend_lit.cpp` 是仪器（复制冻结配置目录 → 双臂各跑一次 → 轮询 /state 读条数 → 取图 →
    # 五条判据 → 落台账）。常数唯一出处 = `blend_lit_metric.h`。与 blend-sort 的分工：那边
    # 证「画对了」（有闭式），这边证「**有**贡献」（无闭式，台账裁「透明光照的闭式成本 > 收益」）。
    blend_lit_metric.cpp
    blend_lit.cpp
    # `diffstruct`（批 15.2 子步 D1：把一次性脚本 ssr_subtract_check.py 升成常驻算子）。
    # 拆两 TU 的缝 = **口径 vs 仪器**（同 shadow_kernel_*）：`diff_struct_metric.cpp` 是纯度量
    # （selftest 用合成数组闭式直接测，不读图、不启引擎），`diff_struct.cpp` 是读图 + 报数 + 判决。
    diff_struct_metric.cpp
    diff_struct.cpp
    # `diffblock`（★0.5-b1：差异的形态判据「有没有整块」，docs/mdi_plan.md §11.2）。缝同上一条
    # （口径 vs 仪器）：`diff_block_metric.h` 是口径与常量唯一出处（纯算子声明），`diff_block.cpp`
    # 是读图 + 距离变换 + 三样输出（厚度分位 / U(r) 曲线 / 连通域）+ 判决 + JSON。selftest 直接打
    # 口径层（合成亮度图 → 读数），等价性自检钉住 distanceTransform 与字面 erode 的同语义。
    diff_block.cpp
    # `meandiff`（2026-11-23，DI 灯位验收）：两图差的**能量**读数（全图 / 亮区平均线性亮度）。
    # 为什么单独一件：p95 同时吃均值与方差（"单帧 vs 收敛"的分位数差实测 4.8 LSB），
    # 而这里只回答"能量差多少"，对逐像素噪声不敏感。同 diffstruct/diffblock 一样场景无关。
    mean_diff.cpp
    # `ssim` 仪器（同 diff_struct / diff_block 那条「口径 vs 仪器」的缝，两半各一个文件）：
    # `ssim_metric.cpp` = 口径层（高斯窗 / 最近邻对齐 / 掩膜与薄窗剔除 / 逐格图与最差块定位），
    # 输入输出都是内存里的 CV_64FC1 ⟹ 能被合成靶闭式直测（`selftest_ssim.cpp`），不读盘不启引擎；
    # `ssim.cpp` = 仪器层（PNG / raw `.bin` 两种装载、两侧同域守卫、L 的 auto 定义、判决 + JSON +
    # 台账）。为什么这一台值得进工具而不是留在 /tmp 的 Python：判据要能常驻，而 SSIM 现在背着
    # 一条门禁（`just regress ab` 的比对算子），一次性脚本 = 门禁只在有人记得跑时才存在。
    ssim_metric.cpp
    ssim.cpp
    # 单图亮度分布读数（P1-F1）：读 PNG → 口径层 → 打印 / 可选 JSON。只出数不判决。
    luma_stats.cpp
    # main.cpp 拆 TU（护栏逼的：main.cpp 726 代码行 > 500，cmdSwim 认知 38 > 30 ERROR）。
    # 缝按**仪器**切、不按行数切：一个判据命令族一个 TU（既有先例 aa_coverage.cpp /
    # shadow_softness.cpp）；main.cpp 只留路由（main + 三条分派链 + fmt6）。
    #   · rig_attribution.cpp  = attribution / faces / switch —— 同一条
    #     `loadManifest → makeProfile → captureFrame → attribute()` 采集链的三种读法
    #   · rig_shadow_field.cpp = izb / swim —— izb_rig 影场族：同一套 deferred + shadowPass
    #     采集，两条都问"影子画在它该在的地方吗"（一个问寻址、一个问世界不变性）
    #   · probe.cpp            = probe —— 闭式解探针，消费冻结配置目录 qa/configs/analytic
    #     （与 analytic.cpp 同一条线，不吃 --glb/manifest），独立仪器
    #   · registry_read.cpp    = check / refuse —— 只读注册表、不碰引擎的命令
    # 命令函数的声明集中在 imgqa.h（本仓惯例：实现分散、声明集中，不为拆 TU 另设声明头）。
    rig_attribution.cpp
    rig_shadow_field.cpp
    probe.cpp
    registry_read.cpp
    wiring.cpp  # `wiring`：材质接线表的逐字节 dump（唯一数据档 configs/material_wiring.lua + 共享装载器 material_wiring）。不起引擎、纯数据；搬家金标准 = 前后 diff 逐字节相同
    # `rtgi-hits`（RTGI 批 2 刀 4b-1：逐像素闭式对拍，brief = git:docs/rtgi批2_场景TLAS.md §1.10）。
    # 缝按**职责**切四个 TU（每层失效形态不同，混在一起红了分不清是谁坏）：
    #   · imgqa_lua_data.cpp   = **数据档读取**（full Lua via `lua_config` → LuaValue 树）。拆出来
    #     是因为它被「场景事实装配」与「配置门位语义」两条访问路径共用，且失效形态不同：
    #     这里坏在读不懂却静默读成缺省值，装配层坏在把读对的表装错。
    #   · rtgi_scene_facts.cpp  = **数据消费层**——两份数据档
    #     （kdx/data/presets/procedural_presets.lua + <config>/scene.lua/camera.lua）→ 带类型场景事实。
    #     🔴 闭式侧不 import 引擎、不手抄数值（刀 4b-0 把参数搬进数据档就是为了这条路）。
    #   · rtgi_closed_form.cpp  = **闭式追交层**（纯函数，selftest 直接打）：射线→期望命中 +
    #     逐像素容差（盒 = float32 舍入；球 = 由生成器参数化枚举出的弦高界，决定 C）。
    #   · rtgi_hits_inject.cpp  = **反半注入器**（纯函数）：hits 字节上造错值 + 「改没改」自检。
    #   · rtgi_hits.cpp         = **仪器编排**：配置副本 + Engine 会话 + bin 读盘 + 前提守卫 +
    #     正半/反半编排 + Verdict + logCall（样板 = probe.cpp 的「一台仪器一个 TU」；本台在撞
    #     500 行护栏前按上面的缝先拆，不是先塞）。
    imgqa_lua_data.cpp
    rtgi_scene_facts.cpp
    rtgi_closed_form.cpp
    rtgi_hits_inject.cpp
    rtgi_hits.cpp
    # `rtgi-grid`（RTGI 批 2 刀 5：世界空间 SH9 探针网格的闭式对拍，brief = 同文档 §1.11）。
    # 缝按**失效形态**切六个 TU（混在一起红了分不清是谁坏）：
    #   · rtgi_grid_sh.cpp     = **SH 与闭式几何层**（纯函数）：基函数（double、从 π 推导）、
    #     球面凸包剪影、球面多边形 0/1 阶矩、遮挡容斥、探针间隙。失效形态 = 「算错」。
    #   · rtgi_grid_replay.cpp = **重放 / 参考求积 / 逐格判定层**（纯函数）：两套 MC 累加 +
    #     逐射线追交对拍 + 经纬 GL 参考实现 + 三层容差里紧的那一层。同上「算错」。
    #   · rtgi_grid_inject.cpp = **反半注入器**（纯函数）：cells 字节上造错值 + 「改没改」自检。
    #   · rtgi_grid_engine.cpp = **引擎会话与产物读盘层**：配置副本 / 跑一次 / 五件读盘 /
    #     汇总行解析。失效形态 = 「跑不成、读错盘、日志格式漂」，被三个臂共用。
    #   · rtgi_grid_judge.cpp  = **判据比较层**：把已算好的四套数（GPU cells / 同命中重放 /
    #     精确闭式 / 参考求积）比成 Verdict——CellRun 记账、逐格界与聚合 RMS 两条成对口径、
    #     缝隙带偏置、归因点名。失效形态 = 「判据口径错」（容差放错、归因写死、聚合稀释单格）。
    #     🔴 拆出的触发点：加进「逐格统计界」后 rtgi_grid.cpp 到 513 代码行顶护栏；切的是
    #     「怎么把数比成判决」vs「数怎么弄来 / 三臂什么顺序 / 台账怎么落」这两条职责边界，
    #     不是给编排层找空位（理由全文见 rtgi_grid_judge.h 头注释）。
    #   · rtgi_grid.cpp        = **基线臂编排**：前提守卫 + 装配 GridCtx + 调判据 + 反半 + 台账。
    #   · rtgi_grid_arms.cpp   = **两条额外臂**（再跑两次引擎）：输入敏感性、门关零命令。
    #     缝 = 生命周期阶段——基线判据一行不依赖它们，它们抛了正半读数也已经在 stdout 上。
    #   · rtgi_grid_weak.cpp   = **浅臂判据层**（刀 5b，债-167 的修法）：五件字节 → 四个结构
    #     事实（互推 / 非全零 / 命中 / 方向性），**零容差**（全是结构线，无统计模型）。
    #     🔴 拆出的触发点 = 样式护栏点名（浅臂五条判据加进 judge 层后 502 代码行 > 500）。
    #     ⚠ 判据 5 撤下后本层只剩四条、220 行，但**不回收进 judge 层**：实测 judge.cpp 现 384
    #     行，384 + 220 = 604 > 500 上限，合回去必红（阈值出处 = `tools/checks/config.py` 的
    #     `TOOL_FILE_THRESHOLD`）。留独立文件也让「计数口径错」这类失效有独立的排查落点。
    #     **判据的失效形态**：judge 层坏在「容差口径错」，本层坏在「计数口径错」，红了排查路径
    #     不同；且本层由 selftest 用纯合成字节打（不启引擎）。理由全文见该文件头注释。
    rtgi_grid_sh.cpp
    # 场景事实 → 解析几何视图的唯一装配点（`rtgi-grid` 闭式对拍与 `gi-gt` 直接积分臂共用）：
    # 复制一份 = 给“同一条射线两边判出不同可见性”开门。纯函数、不碰引擎。
    rtgi_geom.cpp
    rtgi_grid_gt_sky.cpp
    rtgi_grid_l1.cpp
    rtgi_grid_replay.cpp
    rtgi_grid_inject.cpp
    rtgi_grid_engine.cpp
    rtgi_grid_judge.cpp
    rtgi_grid_weak.cpp
    # 债-172：闭式侧天空场（工具第二实现；不 import env_sh）+ 天空项判据。
    rtgi_sky_field.cpp
    rtgi_sky_judge.cpp
    rtgi_grid.cpp
    rtgi_grid_arms.cpp
    # `rtgi-motion`（运动态 RTGI 量具：相机做帧号纯函数的匀速运动——`--yaw` 偏航 / `--dolly` 推拉——
    # 下连拍 GI 链尾附件，只出数 + 六道仪器守卫，无画质阈值）。缝按**口径 vs 仪器**切：
    #   · rtgi_motion_metric.cpp = **纯度量层**（字节域 luma 上的帧序列统计 / 边缘带 / A-B 对比 /
    #     亮度比 / **推拉速率闭式**），不读文件、不启引擎，被 `selftest_rtgi_motion.cpp` 闭式直测；
    #   · rtgi_motion.cpp        = **采集 + 出表**（交付副本强制 rtgi 双门 + 一枚激励键 → 绝对帧锚
    #     连拍 → 逐帧读图 → 逐帧表与 A/B 表 → result.txt 与 stdout 同一份文本）；
    #   · rtgi_motion_guards.cpp = **六道仪器守卫**（G1–G6；本命令唯一能决定退出码的地方）。
    # 拆「出表」与「守卫」这一刀的判据不是行数（加推拉档会让采集 TU 贴着 500 行代码上限，但那只是
    # 把已有的缝压扁）：表的列就是**口径**（改它要连 -h 与 selftest 一起改），守卫的红线随仪器反复
    # 改——这一批正是「激励多一档、只有 G1/G3 跟着分岔」，两种改动的 diff 挤在一个文件里会互相淹掉。
    # 同一条缝的先例 = `rtgi_dolly.cpp` / `rtgi_dolly_report.cpp` / `rtgi_dolly_guards.cpp`。
    # 跨 TU 类型与口径常量唯一出处 = `rtgi_motion.h`（词汇）/ `rtgi_motion_metric.h`（度量）。
    # `rtgi_gates.{h,cpp}` = **两台 RTGI 仪器共用**的「这一跑该出现哪几行引擎日志」的指纹表
    # （`rtgiRequiredLogNeedles`，G2 的判据原料，被 selftest 闭式直测）。
    # 拆出来的判据 = 输入/输出与生命周期阶段：它读的是构建产物与引擎日志，不认识任何一台仪器的
    # 采集时序；抄两份 = 一台改了文案另一台静默不跟。
    rtgi_gates.cpp
    rtgi_motion_metric.cpp
    # `rtgi_motion_sharpness.cpp` = `rtgi-motion` 的**边宽列**（10–90% 上升宽度：固定窗口取剖面
    # → 共用算子 → 逐帧/跨帧统计 → 两臂配对 → 出表）。拆 TU 的判据 = 问的东西不同轴：
    # `rtgi_motion_metric.cpp` 答「这一臂的帧序列稳不稳」（输入 = 整帧、失败形态 = 空带），本层答
    # 「这条边还有几个像素宽」（输入 = 一个固定窗口、失败形态 = 五类剖面级不可测）；两种改动的
    # 原因从来不同轴，挤在一起会互相淹掉。触发点也照实记（`--only style` 现算的代码行数）：
    # `rtgi_motion_metric.cpp` 现 320，本层 238 ⟹ 合起来 558 已越过工具侧 500 上限。
    # 缝的另一半：纯度量声明在 `rtgi_motion_sharpness.h`，出表声明在
    # `rtgi_motion.h`（出表要 `RtgiMotionReport`，那枚在跨 TU 词汇头里，反向依赖会成环）。
    rtgi_motion_sharpness.cpp
    rtgi_motion.cpp
    # `rtgi_motion_ladder.cpp` = `--ladder` 的采集面清单解析 + 逐级汇总表（本轮定位「两臂亮度差
    # 从哪一级开始出现」的产出面）。拆 TU 的判据 = 改动原因不同：这里改的是「允许写哪些面名、
    # 表要哪几列」，与「一面之内怎么起引擎、两臂怎么对齐」无关；三个函数都是纯函数（不碰引擎、
    # 不碰磁盘）⟹ selftest 直测。先例 = `rtgi_dolly_report.cpp` 与采集 TU 那一刀。
    rtgi_motion_ladder.cpp
    rtgi_motion_guards.cpp
    # `rtgi-dolly`（RPC 推拉机位的运动态 RTGI 量具：逐档 `POST /camera` 写位姿 + 绝对帧锚采一张，
    # 出逐行 meanLuma / 相邻帧差 / 静态参考差 Δ(a) / 往返差 Δ(b)，只出数 + 七道仪器守卫，无画质
    # 阈值）。缝按**职责**切四刀（每一刀的判据都不是行数）：
    #   · rtgi_dolly_metric.cpp  = **纯度量层**（阶梯位姿 / 锚点时序表 / 描述统计 / 滞后比 /
    #     历史在场性判据），不读文件、不启引擎，被 `selftest_rtgi_dolly.cpp` 闭式直测；
    #   · rtgi_dolly.cpp         = **采集编排**（交付副本 rtgi 双门 → 三条腿逐行
    #     「写位姿取回显 → 等绝对帧锚 → /shotburst{n:1}」→ 读图 → 扫日志）+ 命令入口；
    #   · rtgi_dolly_report.cpp  = **算数 + 出表 + summary**（不判任何东西）；
    #   · rtgi_dolly_guards.cpp  = **七道仪器守卫**（本命令唯一能决定退出码的地方）。
    # 切「出表」与「守卫」的判据 = 表的列是**口径**（改它要连文档一起改），守卫的红线随仪器
    # 反复改；混在一起时两种改动的 diff 互相淹掉（先例 = `temporal_tail_camera.cpp`、
    # `rtgi_grid_judge.cpp`）。跨 TU 类型与口径常量唯一出处 = `rtgi_dolly.h` / `rtgi_dolly_metric.h`。
    rtgi_dolly_metric.cpp
    rtgi_dolly.cpp
    rtgi_dolly_report.cpp
    rtgi_dolly_guards.cpp)

target_compile_features(imgqa PRIVATE cxx_std_23)
target_include_directories(imgqa PRIVATE ${OpenCV_INCLUDE_DIRS})
# 工程根 = 找 build/kdx / qa/configs / kdx 源码（键名校验扫解析器源码）的位置；
# 运行期可用 KDX_ROOT 环境变量覆盖（产物可搬运）。
target_compile_definitions(imgqa PRIVATE KDX_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

target_link_libraries(imgqa PRIVATE
    # kdxbase：只为一件事——时域判据要**预测**引擎的抖动再去抖，预测必须与引擎同式。
    # 此前 imgqa 手抄 Halton（`temporal.cpp` 一个 lambda、`temporal_motion.cpp` 一个函数），
    # 漂移不会报错，只会让仪器静默量到另一个东西。
    # 「imgqa 不链 kdx」从来不是决策（建项提交 ca18627 拍的是 C++/vcpkg 而非 Python），
    # 是从 `analytic.cpp`「闭式解必须是独立第二实现」那一条**泛化**出来的惯性。实测代价：
    # 二进制体积 0（21M→21M，静态库只拉被引用目标文件）、ldd 0（6 条不变）、
    # 改不相干 kdxbase 模块时 imgqa 重编 0 个 TU。唯一成本是一条构建图边。
    # ⚠ 闭式解 `analytic.cpp` 仍**不得** import 引擎——那条边界有真理由，别照本行推广。
    kdxbase
    ${OpenCV_LIBS}
    httplib::httplib
    nlohmann_json::nlohmann_json
    Threads::Threads)
