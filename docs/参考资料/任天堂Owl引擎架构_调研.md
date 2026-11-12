# 任天堂 Owl 引擎架构（Hookshot 静态重编译产物反推）

> **状态**：调研（2026-11-10 立）。**证据全部来自字符串反推，不是源码**：
> `/home/robin/program/Hookshot/work/sa/gen/`（1.4GB 的 AArch64→C 静态重编译产物）+
> `work/sa/image/image.bin`（100MB 镜像，10 万条字符串）。结论用于架构参考，**不用于搬代码**；
> 这些字符串属于商业游戏/中间件，不能进 RGL 仓库。引用时保留“推断”而不是“事实”的语气。
>
> 配套文档：[`../脚本长期规划.md`](../脚本长期规划.md)。那篇讲 RGL 自己的三层分工，这篇是外部参照：
> 任天堂第一方引擎把“原生组件 / 事件图 / 脚本 VM / 数据表 / 场景资源银行”拆成了什么形状。

## 0. 一句话结论

这不是“一个 Lua VM 接进引擎”，而是 **NintendoWare（sead / agl / ui2d / g3d / vfx3 / EventFlow）+ Havok +
项目层 “Owl”** 的组合：

- 项目内部代号 **Owl**（源码断言路径 `D:/home/Project/Owl/App/...`）；
- 平台代号 **Ounce**（资源后缀 `Nin_Ounce_NVN2`；框架类 `sead::GameFrameworkOunce`，即 sead 的 Switch 2 变体）；
- 脚本 = **原生 C++ 组件 + EventFlow 事件图 + Lua/C# 脚本 VM** 三条通道，
  外面套一层 **`SeqExecute*/SeqOneShot*/SeqQuery*` 序列命令系统**（577 条命令）做流程编排；
- 所有通道共用两样东西：**RSDB 数据表**（按名字索引的生成式 typed param）和 **Blackboard**（类型化共享状态）。

对 RGL 的意义：我们无意间已经把“原生组件 + 数据表 + 脚本 + 图/事件”里的前几样走出来了；
这份调研的价值是看清**还缺哪一层**，以及任天堂如何给脚本“上锁”。

## 1. 分层架构（证据可直读）

| 层 | 代表字符串 | 推断作用 |
|---|---|---|
| `sead` 框架 | `sead::GameFrameworkOunce`、`TaskMgr`、`MethodTreeMgr`、`SystemManagers`、`ThreadMgr`、`ControllerMgr`、`RootCalc/RootDraw`、`SysCalc/SysDraw`、`AppCalc/AppDraw/AppDrawFinal`、`MainThread` | 经典任天堂任务树：Root→Sys→App 三段 calc/draw；TaskMgr 跑任务，MethodTreeMgr 管方法树，ResourceMgr/FileDeviceMgr 是全局服务 |
| `agl` 图形库 | `aglssao`、`aglsky`、`aglenv`、`aglofx`、`aglndsr`、`aglstar`、`aglvolm`、`aglcube`、`aglblm`、`agldof`、`agllmap`、`aglatex`、`aglclwd`、`aglccr`、`aglshpp`、`aglsdw`、`aglprojsdw`、`aglTextureDataMgr`；`agl_technique_shdw/proc/pfx/lght/lght_lpp` | 不是单体 renderer，而是**按 pass/模块注册的 feature 单元**；每个模块带 `agl__*Param` 参数块与 shader 技术分类 |
| SDK | `nn::gfx`、`nn::g3d`、`nn::ui2d`、`nn::vfx3`、`gsys::ModelResourceMgr`、`eui::ArcResourceMgr` | 底层图形/模型/UI/VFX3 粒子 |
| 项目引擎层 | `engine__rsdb__*Table`、`engine__component__*Param`、`engine__event__*`、`engine__lua__*`、`engine__ecsharp__*`、`engine__system__*` | 数据表、组件、事件、脚本、系统配置 |
| 游戏层 | `game__banc__*`、`game__event__*`、`game__ui__*`、`game__sound__*`、`game__foliage__*`、`game__life__*`、`game__location__*` | 场景银行、事件、UI、声音、植被、生命、地点 |

旁证：`App/Lib/NintendoWare/EventFlow/evfl/library/src/evfl/evfl_FlowchartContext.cpp`、
`App/Lib/sead/Phive/src/BackEnd/Havok/...`、`App/Program/Effect/...` 这些断言路径把
“NintendoWare / sead / 项目层”三层落到了具体源码目录上。

## 2. 资产管理：表 + 银行 + 堆

### 2.1 RSDB：按名字索引的生成式数据表

字符串里最密集的一族：

```
engine__rsdb__ActorTable
engine__rsdb__ActorInfoTable
engine__rsdb__EventSettingTable
engine__rsdb__EventPlayEnvSettingTable
engine__rsdb__EventMetadataTable
engine__rsdb__UIScreenTable
engine__rsdb__XLinkPropertyTableListTable
...
```

推断：`RSDB` 是**设计数据（design data）的数据库**。作者在 `Work/...` 下编辑 `.bgyml` / `.gyml` / `.json`，
构建期生成按名字索引的表；运行时按名字查表，拿到 typed param（`engine__actor__ActorParam`、
`engine__event__EventSettingParam`、`engine__component__BlackboardParamTable` 等）。

`Work/` 树本身就是数据模型：

```
Work/Actor/<Name>.engine__actor__ActorParam.gyml
Work/Event/EventSetting/<Name>.engine__event__EventSettingParam.gyml
Work/Event/GameEventMetadata/<Name>.game__event__GameEventMetadata.gyml
Work/Component/Blackboard/BlackboardParamTable/...
Work/AS/...                       # 动画
Work/BSA/...                      # 行为/战斗反应
Work/AI/Root/Dummy.*.root.ain     # AI
Work/Foliage/...                  # 植被
Work/Banc/Scene/<Scene>.bcett.json
Work/GameData/Entity/*.gmdentity.json
```

这和 RGL 的 `configs/*.lua` + sidecar 是同一思路，但规模大得多：**每个 actor/event/component/UI/sound
都有独立表**，带类型后缀与生成式校验。

### 2.2 场景 = 资源银行（Banc）

`game::banc::BancBasedResourceMgr` 是场景资产中枢：

- `Banc/%s.byml`、`Banc/BancBasedResource/%s%s%s.byml`
- `Scene/%s.engine__scene__SceneParam.bgyml`、`Scene/%s.bkres`
- `Work/Banc/Scene/<Scene>/<Scene>.bcett.json`
- 序列命令直接暴露生命周期：
  - `SeqExecuteBancBasedResourceMgrRequestLoadCurrentScene`
  - `SeqOneShotBancBasedResourceMgrRequestUnloadCurrentScene`
  - `SeqOneShotAdjustSceneHeap`
  - `SeqOneShotAfterBancLoadOptimizeChangeBanc`
  - `SeqOneShotClearTextureCacheAll`

推断：**一个场景 = 一个资源银行 + 一批常驻 actor + 事件设置 + 专用堆**。切场景不是逐个 free，而是
load current bank → 调整 scene heap → 优化/切换 bank → unload 旧 bank。RGL 目前的 `AssetTable` /
`AssetCache` / `TexturePool` 更接近全局池，这一层的“场景资源银行 + 生命周期”是更明确的边界。

### 2.3 资源格式、大小表、堆

格式（字符串里出现的扩展名）：

```
.bfres .bntx .byml .sarc .pack .bfarc .bkres .bfsha .bars .bwav .bfevfl .bphnm .bphcl .asb
```

资源大小表：

```
System/Resource/ResourceSizeTable.%s.%s.Nin_Ounce_NVN2.rsizetable
```

推断：构建期就有一张“每个资源占多少内存”的表，用于 streaming / 内存预算 / 场景堆规划。
RGL 目前很多尺寸是装载时才知道；这套表值得对照。

堆的分层：

```
agl::WorkHeap
agl::FrameHeap
agl::TextureDataMgr::CompactibleHeap
gsys::ModelResourceMgr(Heap)
gsys::ModelResourceMgr(GpuHeap)
System/HeapSize/
memory_pool_heap_size / effectmodel_heap_size / vfx3_resource_heap_size / UserCreateHeapSize
```

`FrameHeap` / `WorkHeap` 是典型的**帧堆/工作堆**：帧尾整体重置，避免碎片和泄漏。RGL 用 VMA 但没有
“帧作用域堆”的抽象。

### 2.4 区域/平台变体

```
UI/LayoutArchive/Common.%s.Nin_Ounce_NVN2.blarc
UI/Layout2Archive/Common.%s.%s.Nin_Ounce_NVN2.bntx
System/Resource/ResourceSizeTable.%s.%s.Nin_Ounce_NVN2.rsizetable
System/RegionLangConfig.txt / System/RegionLangMask.txt
UI/LayoutArchiveCategory.%s.byml
```

推断：资源按 **平台（Ounce/NVN2）× 区域 × 语言** 分变体，构建期生成地址/大小表。RGL 的
`configs/` + `qa/configs/` 是“同一套配置的不同 QA 目录”，不是“同一逻辑资源的平台变体”，两件事不同。

## 3. 脚本接入（重点）

### 3.1 三条执行通道

**① 原生 C++ 组件**

```
engine__component__CppExecutorParam
```

actor 组件里直接挂 C++ executor。热路径/引擎内聚逻辑走这条。

**② EventFlow 事件图**

```
EventPlayEnvSetting
EventSubstituteStarterMgr
EventDirector
Flowchart / FlowchartContextNode
kFlowchart = 0, kClipEnter = 1, kClipLeave = 2, kOneshot = 3
kAction, kSwitch, kFork, kJoin, kSubFlow, kSubFlowSwitch, kReturn
```

EventFlow 是 NintendoWare 的**图 VM**：节点类型 = action / switch / fork / join / subflow / subflow-switch /
return，入口类型 = flowchart / clip enter / clip leave / oneshot。它负责过场/演出，不是通用脚本。
数据侧：

```
Work/Event/EventSetting/<Name>.engine__event__EventSettingParam.gyml
Work/Event/GameEventMetadata/<Name>.game__event__GameEventMetadata.gyml
Event/EventFlow/EventFlowFileEntry.%s.byml
Event/Animation/%s.baev
Event/AsNode/%s.baev
```

再配一大票 `engine__event__*Setting`：`TraverseSetting`、`TraverseCutArea`、`SleepActorSetting`、`SkipSetting`、
`ResidentEventList`、`ReflectGameDataSetting`、`PrioritySetting`、`ExtraResources`、`ActorPosSetting`、
`ActorStateSetting`、`EventXLinkSetting`、`EventSoundSetting`、`EventEffectSetting`、`GameEventMetadata`、
`AnalyzedEventInfo`、`RecordedCameraInfoInAdvance`、`MayaLocationParam`。

推断：Maya 位置、摄像机预记录、actor 位置/状态、音频/特效/XLink 属性都在表里；`EventDirector` 执行图。
EventFlow 是“演出数据”，Lua/C# 是“逻辑脚本”，两者分工明确。

**③ Lua / C# 脚本 VM**

```
engine__lua__LuaConfig
engine__lua__AllowStartScriptList
engine__lua__AllowStartScriptListElement
engine__ecsharp__AllowStartCSharpList
engine__ecsharp__AllowStartCSharpListElement
```

这是最值得借鉴的一点：**脚本有白名单**。`LuaConfig` 里的 `AllowStartScriptList` 决定哪些脚本允许启动；
C# 有一组平行的 allowlist。脚本不是“存在就能跑”。

Lua 的调用链也不是“C++ 到处 `lua_pcall`”，而是由序列命令发起：

```
SeqExecuteLuaScript
SeqOneShotLuaScript
SeqOneShotSetIsForbidStartScript
SeqQueryIsExecutingScript
ScriptPath
IsForbidStartScript
LuaModule
default-script
fallback-script
which_script
interpreter-version
Work/Lua/
```

推断：

- 启动权 = **白名单 + 序列状态闸门**（`SetIsForbidStartScript`）；
- 脚本解析有 **default / fallback / by-name**；
- 有 **interpreter-version** 字段；
- 装载路径是 `Work/Lua/`。

这跟 RGL 的“申报 ≠ 发射权”哲学同向：**脚本存在 ≠ 脚本有权启动**。

### 3.2 序列命令系统：真正的流程层

`SeqExecute*` / `SeqOneShot*` / `SeqQuery*` 一共 **577 条**，覆盖：

- 资源/场景：`LoadCurrentScene`、`UnloadCurrentScene`、`LoadLayoutArchive`、`WaitLoadBancAsyncEnd`、
  `AdjustSceneHeap`、`ClearTextureCacheAll`
- Actor/事件：`CreateActor`、`DeleteAllActor`、`WaitCreateActor`、`WaitEventStart`、`WaitEventEnd`、
  `EventEnterSequence`、`EventExitSequence`
- 脚本：`LuaScript`、`SetIsForbidStartScript`、`QueryIsExecutingScript`
- UI/存档/生命：`OpenScreen`、`WaitScreenClosed`、`SaveGameData`、`LoadSaveData`、`TransitionPlusMenu`、
  `SwitchBool/Int/String`

这不是普通枚举，而是**异步命令列表**：`SeqExecuteWait...` 一族说明每条命令可以挂等待条件，
序列本身是一个状态机/协程。启动、切场景、开菜单、过场、存档都由这层编排。

### 3.3 黑板：脚本/AI/组件之间的类型化桥

```
engine__component__BlackboardParamBool
engine__component__BlackboardParamU8/U16/U32/U64/S8/S16/S32/S64
engine__component__BlackboardParamF32/F64
engine__component__BlackboardParamVec3f/Vec3i
engine__component__BlackboardParamQuatf
engine__component__BlackboardParamMtx33f/Mtx34f
engine__component__BlackboardParamString
engine__component__BlackboardParamPtr
engine__component__BlackboardParamCustomType
engine__component__BlackboardInfo
engine__component__BlackboardParamTable
```

推断：脚本、AI、组件不互传 `lua_State` 或裸指针，而是读写**带类型的黑板键**。值有类型、可序列化、
可被编辑器/调试器看见、可做默认值和变更通知。这是“脚本能安全接触引擎状态”的关键设计。

### 3.4 行为/动画层：phive / BSA / AI

这一层不是“脚本”，但和脚本共享数据表：

- **phive**（`sead/Phive`）：locomotion behavior pipeline（planner / processor / modifier / interruptor /
  determiner / condition / actuator / animation controller）、motion matching、IK（look / tail / multi-bone）、
  ragdoll、rope、pose feature recognizer/mapper、shape unit、volume stats、interactive water / wind。
  数据在 `phive__*Param`。
- **BSA**：`ActionVerbAttributesSetting`、`BrainVerbAttributesSetting`、`ConditionContainer`、
  `SchedulerParam`、`EventOverrideReactionSetting`、`ConditionIsEventActor`、`ConditionASHoldEvent`。
  推断是战斗/反应行为图。
- **AI**：`AIAction`、`AISchedule`、`Work/AI/Root/Dummy.brain.root.ain`、`Dummy.actionseq.root.ain`、
  `game__aischedule__EventEntryBase`。

完整图景：

```
Sequence 命令层
  ├── 加载/卸载 Banc、Actor、Event、UI
  ├── 调 EventFlow（演出图）
  ├── 调 Lua/C#（脚本 VM，白名单）
  ├── 驱动 phive（动画/物理）
  ├── 驱动 BSA（战斗反应）
  └── 驱动 AI（action/brain/schedule）
        ↑
  全部围绕 RSDB 表 + Blackboard
```

## 4. 对 RGL 的映射与差距

| 任天堂 | RGL 现状 | 差距 / 可借鉴 |
|---|---|---|
| `sead` TaskMgr / MethodTreeMgr / Root→Sys→App 阶段 | ECS 显式 system 列表 + render graph | RGL 更扁平；任天堂的“方法树”适合大量插件式模块，可对照是否需要阶段/任务树 |
| `agl` 模块注册 + `agl__*Param` + `agl_technique_*` | render graph passes + shader 变体 + gate_lint | 方向一致；agl 的“每模块 typed param + 技术分类”值得对照 RGL 的配置块 |
| RSDB 生成式数据表 | `configs/*.lua` + sidecar + reflection 生成物 | RGL 是小型版；可往“每个 actor/event/场景一张 typed 表 + 生成式校验”走 |
| `Work/` 作者数据树 | `configs/` + `assets/*.rgl.lua` + `procedural_presets.lua` | RGL 已分离“源配置/构建副本”；任天堂把每个 actor/event 拆成独立文件 + 类型后缀，可读性/可校验性更强 |
| 场景 Banc + `ResourceSizeTable` | `AssetTable` / `AssetCache` / `TexturePool` | **缺场景资源银行 + 构建期大小表**；这是 streaming / 内存预算的关键 |
| `agl::FrameHeap` / `WorkHeap` / `CompactibleHeap` | VMA 分配 | **缺帧作用域堆**；帧尾整体重置能消掉碎片与泄漏 |
| EventFlow 图 VM | 无 | **明确缺口**：RGL 没有“过场/任务/演出”的中间层，C++ system 与 Lua 之间是空的 |
| Lua/C# allowlist + `SetIsForbidStartScript` + `default/fallback/version` | 配置 Lua（只读）；用户层 Lua 还在 P3/P4 | **缺启动权模型**：白名单、临时禁启、默认/回退脚本、解释器版本 |
| Blackboard typed key | ECS 组件 + Lua 配置表 | **缺脚本/组件共享的 typed 黑板**；直接传 table 容易变成第二真相源 |
| `Seq*` 异步命令流 | main 启动链里的显式代码 | 启动/切场景/热重载可改造成命令列表 + 等待条件，诊断更好 |
| phive / BSA / AI | 无（当前不做动画/行为层） | 超出现阶段范围；但 motion matching / IK / ragdoll 的数据表形态可作为远期参考 |

一句话：**RGL 已经在走“原生组件 + 数据表 + 脚本 + 图/事件”这条路线**；任天堂这份样本把“图/事件层、
脚本启动权、typed 黑板、场景资源银行”四件事做得很实，正好是 RGL 还缺的那几块。

## 5. 证据清单（可复核）

以下字符串都来自 `/tmp/opencode/oot_image_strings.txt`（`strings -n 5 image.bin` 的产物）：

- 框架：`sead::GameFrameworkOunce`、`sead::TaskMgr`、`sead::MethodTreeMgr`、`sead::ResourceMgr`、
  `sead::FileDeviceMgr`、`sead::RootCalc`、`sead::SysCalc`、`sead::AppCalc`、`sead::AppDrawFinal`
- 图形：`aglssao`、`aglsky`、`aglenv`、`aglofx`、`aglndsr`、`aglstar`、`aglvolm`、`aglblm`、`agldof`、
  `agl_technique_shdw`、`agl_technique_proc`、`agl_technique_pfx`、`agl_technique_lght`、`agl_technique_lght_lpp`
- 数据表：`engine__rsdb__ActorTable`、`engine__rsdb__EventSettingTable`、`engine__rsdb__EventPlayEnvSettingTable`、
  `engine__rsdb__UIScreenTable`、`engine__rsdb__XLinkPropertyTableListTable`
- 场景银行：`game::banc::BancBasedResourceMgr`、`Banc/%s.byml`、`Scene/%s.bkres`、
  `SeqExecuteBancBasedResourceMgrRequestLoadCurrentScene`、`SeqOneShotAdjustSceneHeap`
- 资源/堆：`System/Resource/ResourceSizeTable.%s.%s.Nin_Ounce_NVN2.rsizetable`、`agl::WorkHeap`、
  `agl::FrameHeap`、`gsys::ModelResourceMgr(Heap)`、`gsys::ModelResourceMgr(GpuHeap)`
- 事件图：`EventPlayEnvSetting`、`EventSubstituteStarterMgr`、`EventDirector`、`FlowchartContextNode`、
  `kAction, kSwitch, kFork, kJoin, kSubFlow, kSubFlowSwitch, kReturn`、
  `kFlowchart = 0, kClipEnter = 1, kClipLeave = 2, kOneshot = 3`
- 脚本：`engine__lua__LuaConfig`、`engine__lua__AllowStartScriptList`、
  `engine__ecsharp__AllowStartCSharpList`、`SeqExecuteLuaScript`、`SeqOneShotLuaScript`、
  `SeqOneShotSetIsForbidStartScript`、`SeqQueryIsExecutingScript`、`ScriptPath`、`IsForbidStartScript`、
  `default-script`、`fallback-script`、`interpreter-version`、`Work/Lua/`
- 黑板：`engine__component__BlackboardParamBool`、`...U32`、`...F32`、`...Vec3f`、`...Quatf`、`...String`、
  `...Ptr`、`...CustomType`、`engine__component__BlackboardInfo`
- 行为：`phive__LocomotionBehaviorPlannerParam`、`phive__LocomotionBehaviorSequenceParam`、
  `phive__MotionMatchingParam`、`phive__LookIKResourceHeaderParam`、`game__bsa__ConditionIsEventActor`、
  `game__aischedule__EventEntryBase`
- 源路径：`App/Lib/NintendoWare/EventFlow/evfl/library/src/evfl/evfl_FlowchartContext.cpp`、
  `App/Lib/sead/Phive/src/BackEnd/Havok/...`、`App/Lib/NintendoWare/vfx3/...`

## 6. 边界与未验证

- **不是源码**：函数体是寄存器级 lift（`f_80000100` 这类地址名），没有类布局/调用图直接证据。
  本文的“推断”都来自字符串、表名、路径与 `Seq*` 命令语义。
- **中间件混入**：`hk*` 是 Havok（物理/AI/cloth），`harfbuzz` 是 UI 字体，`fsg_*` 是 FreeType 的
  字体扫描/网格拟合（**不是脚本**），`openssl`/`gRPC`/`XLink2`/`VFX3` 也各有来源。不要把 SDK 名字
  当成游戏引擎自研。
- **C# 角色未定**：`engine__ecsharp__AllowStartCSharpList` 只有两条字符串，无法判断是运行时脚本、
  编辑器工具还是 UGC；但“独立 allowlist”本身说明它被当成一类脚本通道。
- **法律**：这些字符串/数据来自商业游戏，只做架构参考，不能把字符串、表结构或代码搬进 RGL。
  Hookshot 自己的 GPL 代码另说；`gen/` 是游戏衍生物，不在 GPL 覆盖范围内。
- **未做 xref**：没有把字符串地址映射回 1.4GB lift 代码里的具体函数。若将来需要“调用图证据”，
  可以从 `image.bin` 取字符串 VA（`0x80000000 + offset`）再扫生成 C，但成本较高，当前不做。

> **RGL 自己的 task 线程剔除设计**（本文只做外部参考，不搬代码）→
> [`../meshlet_task_cull_plan.md`](../meshlet_task_cull_plan.md)。
