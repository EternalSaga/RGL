# RTGI legacy 分支（`restir=false`）退役分析

> 状态：**只读分析，未改运行路径**（2026-12-08）。上游 = `docs/渲染图重构_长程计划.md` §P7。
> 结论只回答“今天谁在用这条分支、删之前要量什么”；是否退役由决策门决定，不在本文改代码。

## 1. 结论

1. **今天没有任何配置真的跑 legacy 生产分支。** 全仓只有 `configs/runtime.lua:460` 把
   `rtgi.realtime = true`，同一块里 `restir = true`（`configs/runtime.lua:499`）；C++ 默认
   `rtgiRealtime = false`（`rgl/base/runtime_config.cppm:1181`）而 `rtgiRestir = true`
   （`rgl/base/runtime_config.cppm:1281`）。16 个写 `restir = false` 的 QA 配置**没有一个**
   同时写 `realtime = true`。唯一能走到 legacy 生产分支的路径 = 在交付档上手工
   `--set rtgi.restir=false`。
2. **“legacy 锚 `68a09034`”不是 legacy 生产分支的锚。** 按配方原文
   （`configs/runtime.lua:384`）它只关 `nrd_shape` / `nrd_split_tail`，`restir` 保持出厂
   true ⟹ 它跑的是 **ReSTIR 生产段 + 自研 à-trous 尾**。四枚历史锚都不经过 legacy 生产段。
3. **只有 `649ede97e5f6d2f7` 是机器钉住的**：定义在 `tools/rtgi_gate_on.py:32`，采图口径
   `tools/rtgi_gate_on.py:167`。`a8b65653` / `68a09034` / `9a775576` 在 `tools/**` 与
   `tests/**` 内零命中，只活在文档与配置注释里。
4. **legacy 独占代码约 2.0k 行（含注释）+ 4 个 shader（910 行）+ 4 个 state 名 + 4 条构建
   条目**；与 ReSTIR 共享的是附件申报公共段、à-trous / upsample、NRD 尾、消费者边与历史
   提交语义。生产段两条分支“没有一行共享”（`rgl/scene/render_graph_decorate_rtgi.cppm:387`）。
5. **`tools/rtgi_gate_on.py` 的 GT 路径不是 legacy 消费者**：`:173` 的注释写明
   `proc_scene` 配置 `rtgi.realtime=false`，关 `restir` 只是为了避开
   `restir ⟹ realtime` 的蕴含拒绝；退役后 `:176-177` 的三枚 `--set` 可以直接删。

## 2. 可达性分类（全仓 `restir = false`）

| 类别 | 成员 | `rtgi.realtime` | 用途 |
|---|---|---|---|
| **① 真正的 legacy 消费者** | **无**（配置层零命中） | — | 唯一路径 = 手工 `--set rtgi.restir=false` 打在交付档上 |
| **② 只为避开蕴含** | `qa/configs/` 的 16 份：`village`、`village_play`、`mesh_cell`、`proc_scene`、`proc_physics`、`analytic`、`ao_gt`、`gi_gt`、`gi_gt_bistro`、`gi_ab`、`readback`、`ssr_rig`、`nm_rig`、`blend_lit`、`blend_sort`、`shadow_cutout`、`transparent_gi`、`rtgi_night`、`di_point` | 缺键 = false；`proc_physics:40` / `rtgi_night:375` / `di_point:414` 显式 false | 配置自带最小快照，缺键回落 C++ 默认 |
| **② 的工具版** | `tools/rtgi_gate_on.py:176-177`（GT 路径，注释 `:173`） | `proc_scene` 无 realtime | 同上 |
| **测试夹具** | `runtime.rtgiRestir = false` 12 个文件（`test_render_graph*` / `test_render_graph_feature_rtgi_plan.cppm:385` / `test_render_graph_features.cppm:42,660` 等） | 默认 false | 关掉默认 true 的门，避免非法组合 |
| **测试夹具（realtime=true）** | `test_render_graph_features.cppm:209,255,300,541,591,638,954,1146` 等；`test_render_graph_feature_rtgi_plan.cppm:396` | true | **都不是** legacy 消费者（`restir` 未被关） |

## 3. legacy 独占的代码

| 物件 | 位置 | 规模 |
|---|---|---|
| 图装饰：生产段四条 pass | `rgl/scene/render_graph_decorate_rtgi.cppm:382-520`（`insertRtgiLegacyPasses`；trace / skynee / temporal / history_fix） | 139 行 |
| 装饰主函数的 legacy 分支 | `render_graph_decorate_rtgi.cppm:939-948`（`nrdShape` / `splitTail` 写死 false） | 10 行 |
| 帧末两条 commit blit | `render_graph_decorate_rtgi.cppm:375-379`（`rtgi_commit` / `rtgi_commit2`） | 5 行 |
| 五张附件 + `rtgi_signal_nee` | `render_graph_decorate_rtgi_attach.cppm:46-100`、`:262-279` | 73 行 |
| 节点体接口 | `rgl/frame/rtgi_realtime.cppm:78-427`（RtgiRealtime / SkyNee / Temporal / HistoryFix） | 350 行 |
| 节点体实现 | `rgl/frame/rtgi_realtime_impl.cppm:37-505`（全文件即四条 legacy 节点） | 469 行 |
| 装配层注册 | `rgl/app/main_gi.cppm:58-96`（`registerRtgiLegacyProduction`）+ 选臂 `:466-474` | 56 行 |
| shader | `rtgi_trace.comp.slang`(224) / `rtgi_skynee.comp.slang`(185) / `rtgi_temporal.comp.slang`(315) / `rtgi_history_fix.comp.slang`(186) | 910 行 |
| 构建条目 | `rgl/CMakeLists.txt:217,264,270,348` | 4 行 |
| state 词表 | `rgl/base/pass_vocabulary.cppm:326-332`（表本身共享，4 项 legacy） | 4 项 |
| 契约常量 | `rgl/scene/render_graph_contracts.cppm:207,238,265,266,269,275,293,294,324,331,655,658` | 12 枚 |
| 反射生成物 | `rgl/generated/compute_bindings_generated.cppm:350-351,456-457,499-500` + 表项 `:568,574,577` | 52 条 binding |
| 配置键 | `rtgi.sky_nee`（`runtime_config.cppm:1239`；`configs/runtime.lua:466-482`）、`rtgi.history_fix`（`runtime_config.cppm:1193`；`configs:461-465`） | 2 枚，只服务 legacy |
| 日志行 | `rtgi_realtime_impl.cppm:102-106,215-216,350-351,356-357,477-478` | 5 条；`tools/*.py` 无一消费 |
| 测试 | `tests/test_render_graph.cppm` 13 处调用 + 5 组形状用例；`test_render_graph_feature_rtgi_plan.cppm:336-344,372-375`；`test_compute_bindings.cppm:289-313,349-375,402-430,629-655`；`test_compute_push_layout.cppm:175,276-281`；`test_rtgi_sky_nee_estimator.cppm:361-393`；`test_world_unit_scale.cppm:241,245`；`test_restir_gi.cppm:3763-3767,6053-6054,7260-7302`；`test_compute_pass.cppm:824` | ≥15 调用点 / ≥12 用例 |

## 4. 共享，退役时必须保留

- à-trous ×3 + upsample（`rgl/frame/rtgi_realtime.cppm:428-649`、
  `render_graph_decorate_rtgi.cppm` 的共享段、`rtgi_atrous*.slang` / `rtgi_upsample.comp.slang`）。
- `rtgi_fixed` / `rtgi_fixed2`、`rtgi_diffuse_full` 与消费者边
  （`render_graph_decorate_rtgi_attach.cppm:232-261`、`render_graph_decorate_rtgi.cppm:331-339`）。
- NRD 尾（`render_graph_decorate_rtgi_nrd.cppm`）与 `restirCommits` / `appendRtgiNrdCommits`。
- 天空亮格划分本体（B-only 表 + sun payload + 集中度判据；`main_rtgi_boot.cppm:430-442`、
  `rtgi_restir_impl.cppm:246,396`）。`skyNee = sky_nee || restir` 在 `:442` 折一次；删
  `sky_nee` 键后条件恒真，判据不变。
- `decorateRtgiTracePass` 作为 plan 形状源（`docs/渲染图重构_长程计划.md` P2-f；桥调用
  `render_graph_feature_compiler_plans_rtgi.cppm:296`）。
- 消费者位 `restirFinalBrdf`（可裁分支，不可整删）：`main_impl.cppm:368`、
  `render_list_scene_tail.cppm:247-255`、`rtgi.slang:138-152`、`transparent.frag.slang:174-182`。
- `rtgiDiffuse` / `rtgiIrradiance` 函数本体（烘焙/探针 GI 也走；`rtgi.slang:4,18,125`）。

## 5. 四枚历史锚

| 锚 | 钉什么 | 定义 | 机器钉住？ | 退役影响 |
|---|---|---|---|---|
| `649ede97e5f6d2f7` | 出厂交付：realtime + restir + nrd_shape + nrd_split_tail 全开，`--start-frame 64` | `configs/runtime.lua:386`、`docs/还债总账.md:101-109` | **是**：`tools/rtgi_gate_on.py:32`，采图 `:167` | 不经 legacy 生产段，原则上不变 |
| `a8b65653fb989b9c` | “门关” = restir + nrd_shape 开、split_tail 关 | `configs/runtime.lua:382-383`、`docs/还债总账.md:109-110` | 否（文档 only） | 同上 |
| `68a0903431f7dc55` | “legacy 尾” = nrd_shape / split_tail 关，**restir 仍 true** | `configs/runtime.lua:384` | 否（文档 only） | 按配方不依赖 legacy 生产段；需实跑确认 |
| `9a775576…`（RT 关态） | realtime=false + 三枚 restir/nrd=false | `docs/还债总账.md:199` | 否 | 不依赖；该锚自 2026-11-20 起已不可达 |

## 6. 已有读数（全部是旧读数，绑机器/日期）

| 读数 | 值 | 机器/日期 | 出处 |
|---|---|---|---|
| 画质 p99 / 块 std / 相邻帧差 | A `restir=false`(EMA) 2.7475 / 2.2102 / 0.1325；B 6.3933 / 1.4567 / 0.9620 | 未注明具体机器；2026-11-09 | `docs/rtgi_realtime_plan.md:613-619` |
| 全帧均值 vs EMA | EMA 121.22；restir 无 NEE −5.10%；补 NEE +0.64%/+0.42% | 同上 | `:627-632` |
| 静态块均值时序 std | EMA 0.00032；K4 temporal 0.00125；K8 0.00122 | 同上 | `:580` |
| 推拉瞬态 | EMA 4.163；K4 17.15（Stage2.5） | 同上 | `:581-586` |
| 运动残差（wallhalo，N=40，推进 6.67 m） | 默认(ReSTIR) 3.00 / 54,880 px / p99 24；旧 EMA 尾 1.01 / 16,701 / p99 12 | 2026-11-24，机器见债文 | `docs/在飞帧_plan.md:1394-1400`、`docs/还债总账.md:370` |
| 光晕 A/B | `restir=false`（带 nrd 两关）狐狸 −8.03% / 亮区 −7.54% | 同批 | `docs/在飞帧_plan.md:827` |
| 显示域均值 | 旧 EMA 臂 126.17 vs 门关 128.237 vs NRD 127.833 LSB | 2026-11-10 | `docs/nrd_shape_plan.md:1381-1387` |
| 图形态 | legacy 14 pass/20 附件；restir 无 nrd 18/31；restir+nrd 24/42 | 2026-11-10（配置已变） | `docs/nrd_shape_plan.md:1426-1432` |
| 性能 | legacy `rtgi_trace` p50 0.594 ms（720p 半分辨率 1spp）；整帧 5.578 ms | AMD 8060S/RADV STRIX_HALO，2026-11-05 | `docs/rtgi_realtime_plan.md:247,265-271` |

⚠ 这些读数全部早于后续配置/债-204 删除，不能直接当退役前的对照；尤其
`nrd_shape_plan.md:1426-1432` 的 pass/附件数已过期。

## 7. 退役前必须补的读数（先量，不改代码）

1. **钉死 `68a09034` 到底跑哪条分支**：在交付档上
   `just shot --name p7_legacy64 --start-frame 64 --set rtgi.restir=false --set rtgi.nrd_shape=false --set rtgi.nrd_split_tail=false`，
   同一次日志里确认出现 `rtgi: realtime trace` 还是 `rtgi restir: init`。
   （`rtgi_realtime_impl.cppm:102-106` vs `rtgi_restir_impl.cppm:277`。）
2. **同帧画面对照**：legacy vs 交付两张 PNG 的 `imgqa diffblock` / SSIM + 逐 pass GPU 时间。
   `tools/cpu_baseline.py:86` 的 `ARMS` 目前没有 legacy 分支，需要临时加一臂。
3. **图形态与显存**：两臂各跑一次 `/state`（attachments 数）+ 启动日志的 RT 缓存分配行；
   仓库里目前**没有** legacy vs ReSTIR 的显存读数。
4. **非出厂场景覆盖**：`village` / `transparent_gi` / `blend_lit` / `gi_gt*` 这些配置今天
   `realtime=false`，从没在 `realtime=true` 下跑过 ReSTIR；退役前要确认 ReSTIR 在这些场景
   也能跑通。

## 8. 决策门与两件零风险收口

**只有下面全绿才建议退役**：`649ede97` 与另两枚（按实测语义）在退役前后逐位不变；
`68a09034` 被证明不依赖 legacy（否则先换配方再退役）；第 4 项各场景 ReSTIR 无退化；画质差
已有归因结论（legacy 更干净的那几项是 2026-11-09 老读数）。

**否则停在分析，只做两件不改运行路径的收口**：

1. **锚名/配方口径**：把 `configs/runtime.lua:377-386` 与 `docs/还债总账.md:101-111` 里
   “legacy 锚”的叫法改成实测口径（`68a09034` = ReSTIR + 自研 à-trous 尾，不是 legacy 生产
   分支）；`a8b65653` / `68a09034` 要么补机器钉，要么明确标“文档 only”。
2. **过期注释/判点名**：`decorateRtgiTraceOrThrow` 已不存在（实际判点 =
   `computeFeatureActivation`，`rgl/scene/render_graph_features.cppm:613`），残留在
   `tests/test_render_graph.cppm:2841,3472,3861` 与 `qa/configs/di_point/runtime.lua:443`；
   另有 “出厂默认 `restir=false`” 一类过期陈述（`render_list_scene_tail.cppm:253`、
   `test_rtgi_params.cppm:178`、`runtime_config_impl.cppm:412,448`、`rtgi.slang:147-148`、
   `rtgi_trace.comp.slang:11`、`temporal_motion.h:86`、`docs/denoiser_completion_plan.md:95,109`、
   `docs/nrd_shape_plan.md:2208,2482`、`docs/restir_cleanroom_plan.md:991,1199,1308`）。

## 9. 与渲染图重构的关系

- 本分析**不改变**长程计划 P2-f 的裁决：RTGI trace/DI 的旧装饰器仍作 plan 形状源，不手抄
  千行 ops。
- 如果未来退役 legacy 生产分支，`decorateRtgiTracePass` 的 legacy 分支会先变死；那时再删
  legacy 装饰段，桥本身保留。退役是独立线，不纳入当前渲染图重构的完成定义。
