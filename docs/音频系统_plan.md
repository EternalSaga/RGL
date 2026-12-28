# 音频系统（动态库插件 + 事件驱动）

> 本文只回答：已拍板什么、边界怎么守、分几步做、每步怎么验收、哪些事明确不做。
> 执行时在 §9 逐段写实测读数与偏离，**不要另开进度文档**。
> 相关：`docs/架构.md` 的模块表 / main 启动流、`script_spike/README.md`（模块与 dlopen 验证）、
> `docs/脚本长期规划.md`（模块 ABI 路线与过界红线）、`docs/物理模块化_plan.md`（可选的边界先例）。

## 0. 拍板记录（2026-12-17）

| 项 | 最终决定 | 理由 / 备注 |
|---|---|---|
| 挂载点 | 生命周期挂载在 app 层组合根（当前仓库没有单独叫 Runtime Host 的类，承担它的是 `kdx/app` 的 main 及其分区）；base 只放纯契约、配置解析和事件队列 | base 被渲染内核、游戏层和测试共同链接，不能把动态库加载、线程、插件生命周期放进去 |
| 后端形态 | 独立动态库插件，**接口和插件都用 C++20 module 包装**；热挂载由 app 完成 | 用户选择动态库；沿用 script_spike 已验证的“BMI 契约 + dlopen + `extern "C"` 入口”路线 |
| 后端实现 | **miniaudio**（vcpkg 已有 0.11.25） | 单头文件、跨平台、内置 WAV/FLAC/MP3、许可证宽松；SDL3 在本项目是静态库，插件再链一份有同进程两份 SDL3 状态的风险 |
| 配置位置 | 单独一份配置文件 **audio.lua**，放在配置目录（村庄试玩 = qa/configs/village_play/audio.lua），由 **subsystems.lua** 显式声明 `{ name = "audio", config = "audio.lua" }` 才读取 | 不往 scene.lua 里塞；未在 subsystems.lua 声明 audio 或关闭 = 不挂载音频（文件存在也不读） |
| 游戏逻辑对接 | 游戏逻辑只发**语义事件**（中性事件队列），不 import 音频；事件的音效映射写在 audio.lua | 游戏逻辑完全不认识音频实现 |
| 移动音效时机 | 每走一格触发一次（`beginStep`，含连续走动的下一格） | 用户拍板；与现有格子状态机天然对齐 |
| BGM | 用 `/home/robin/program/mdi_music/out/voyage.mp3`（《星海漫游》，4:00，48 kHz 立体声，约 9.6 MB） | 整轨循环、流式播放，不整段预解码进内存 |
| 音频资产位置 | assets/audio/（走项目现有 Git LFS），构建期拷贝到 `build/audio/` | 用户拍板；来源与许可证写进该目录的 CREDITS 文件 |
| 无头模式 | 插件使用 miniaudio 的 Null 后端（仍走解码/混音/事件，不出真声） | 避免 CI / 截图验收被声卡问题干扰 |
| 明确不做 | 遮挡/混响/多普勒、通用插件系统、多音频后端抽象、音频热重载、编辑器音频编辑/时间线 | 第一版只服务村庄试玩的三路声音 |

## 1. 现状（2026-12-17 调研）

- 仓库目前**没有任何音频代码、音频依赖或音频资产**；`assets/` 下没有 wav/ogg/mp3/flac。
- `vcpkg.json` 里已有 `boost-dll`，但没有使用；SDL3 是静态构建（`libSDL3.a`）。
- 本机 vcpkg 有 `miniaudio 0.11.25`（Unlicense OR MIT-0），也是单头文件库。
- 现有动态库边界先例：`script_spike/README.md`。已验：
  - 模块 GMF 产 BMI 供跨单元 import；
  - 宿主 exe 用 `-Wl,--export-dynamic` 导出模块符号；
  - 脚本 so 经 BMI import 契约模块，dlopen 后符号解析到宿主；
  - POD struct + 函数指针回调过界正常。
  - **script_spike 当时未验**“插件自身也是 `.cppm` 编译成 `.so`”；开工第一步先做一个极小目标钉死这一点。
- 村庄试玩现状（接线依据）：
  - 配置：`qa/configs/village_play/scene.lua` 的顶层 `play` 块（只声明脚本与主角/宝箱 asset id）。
  - 玩法：`kdx/data/scripts/play_demo.lua`，FFI 宿主是 `kdx/game/mesh_editor/play_script.cppm` / `play_script_impl.cppm`，调研时 17 条 extern（实现后 19 条，见 §9）。
  - 帧槽：`kdx/base/frame_hooks.cppm` 只有 `preCamera` / `postCamera` 两个具名槽。
  - 装配顺序：`main:assets` 的 `applySidecarDerivedFacts` 先把 `PlayRequest` 放进 registry ctx；
    `main:wiring` 的 `wireHotReload` 末尾调用 `wireCellMapDrain`，再到 `wirePlay`，此时 `wirePlay`
    把玩法帧函数装进 `postCamera`（已有物理钩子则串接）。音频挂载必须排在这条链之后。
  - `main_startup.cppm` 的 `loadAllConfigs` 负责启动配置；当前读 camera/input/scene/runtime/diagnostics/shadow/sim，
    其中 `scene_config` 在 `kdx/base/scene_config.cppm`。
- `mdi_music` 素材实测：
  - `out/voyage.{wav,flac,mp3}`：48 kHz / 16-bit 立体声，正文 240.0 秒 + 0.8 秒尾音；
    wav 约 110 MB、flac 约 20.3 MB、mp3 约 9.2 MB（README 标 9.2 MB，`ls` 为 9,634,605 字节）。
  - `out/august_rain.*`（10 分钟）、`out/pale_throne.*`（约 4:35，boss 战）。
  - 曲目由 mdi_music 工程自己的 MDI 工具链渲染；音源 GeneralUser GS 的许可证允许个人/商业音乐创作，
    MuseScore General 是 MIT。拷入仓库时把来源与许可证说明记到 CREDITS 文件。
- `assets/**` 当前在 `.gitattributes` 里统一走 Git LFS；`cmake/KdxRuntimeAssets.cmake` 负责把运行期资产拷到 build 目录。

## 2. 边界与不变量（都要有机器检查或明确测试）

目标层级：

```
游戏逻辑 Lua（play_demo.lua）
   │ emit_event / emit_event_at（语义事件，不认识音频）
   ▼
中性事件队列（kdxbase：game_events，帧内有效；仅音频挂载时创建）
   │
   ├── audio.lua（subsystems.lua 声明 audio 时按其 config 路径读取，解析为 AudioConfig）
   ▼
kdx/app 的 main:audio（唯一挂载点 / Runtime Host 接线）
   │ dlopen + BMI 契约 + extern "C" 入口
   ▼
独立音频插件动态库（plugins/audio，内部 miniaudio C 库）
   │
   ▼
声卡（或 headless 的 Null 后端）

Camera ctx ──每帧取位置/前向/上方向──▶ main:audio ──▶ 插件 set_listener
```

必须守住的五条：

1. **渲染内核与游戏层不知道音频实现**：`kdxgfx`、`kdxframe`、`kdxgame` 的传递 import 闭包里
   不出现任何 `audio*` 模块（`audio_api` 契约只被 app/插件用；游戏逻辑只 import 中性的 `game_events`）。
   用 `tools/checks/rules_layers.py` 的闭包检查扩一条规则并做阳性锚点。
2. **主程序不链接音频后端**：miniaudio 和插件只存在于独立共享库目标；`kdx` 可执行文件的
   链接命令行/依赖里不得出现 miniaudio 或插件目标。插件路径与元数据记在编译期配置或启动查找。
3. **没声明就不挂载**：subsystems.lua 未声明 audio 或 `enabled = false` 时，不 `dlopen`、不建线程、
   不注册帧钩子、不创建事件队列（未声明时连 audio.lua 都不读）；旧场景和旧截图逐位不变。
4. **跨界规则不变**：契约模块只含 POD/枚举/函数指针；过界函数 `noexcept`；异常不过界；
   std 容器/字符串不过界；入口用 `extern "C"` 避免名字修饰；宿主/插件同编译器与同标准。
5. **失败口径**：
   - audio.lua 解析错误（类型错、事件引用不存在的 clip、文件字段为空）= 启动期报错并点名；
   - 插件缺失、ABI 版本不符、声卡初始化失败、音频文件读不到 = 明确 warn/error 并销毁/卸载，
     音频不启用，但游戏与渲染继续跑（音频是可选表现子系统）；
   - 事件映射里没有的事件 = 忽略（不报错）；有映射但 clip 缺失在配置期就拒绝。

## 3. 目标结构与模块划分

### 3.1 kdxbase：纯契约、配置、事件（零设备、可单测）

计划新增模块（文件名落地时可微调，但归属不变）：

- **audio_api**（kdx/base/audio_api.cppm）
  - 窄契约模块，host 和插件都 import；
  - 只放 POD/枚举/函数指针表与 ABI 版本常量；不放实现、不 include 设备库；
  - 建议内容：
    - `AudioVec3 { double x, y, z; }`（世界坐标，double 与既有绝对层/相机一致）；
    - `AudioListener { AudioVec3 position, forward, up; }`；
    - `AudioPlayDesc { uint32_t clipId; bool spatial; AudioVec3 position; float volume; bool loop; }`；
    - 后端函数表/句柄：创建、销毁、加载 clip、播放、停止（或返回 voice 句柄，一次性音效自动回收）、
      设置监听者、设置总音量、取最近错误文本；
    - 版本常量（如 `kAudioApiVersion = 1`）和结构体大小检查字段；
  - 插件侧入口约定：`extern "C" const AudioBackendApi* kdx_audio_plugin_create(uint32_t hostAbiVersion);`
    （宿主 `dlopen` 后 `dlsym` 这个名字；名字最终落地时写进契约注释）。
- **audio_config**（kdx/base/audio_config.cppm + 实现分区）
  - 解析 audio.lua 为 `AudioConfig` 纯值类型；
  - 字段：`enabled`（缺省 true）、`listener`（第一版只认 `"camera"`）、
    `master_volume`、`clips{ name -> { file, spatial, volume } }`、`events{ 事件名 -> clip 名 }`、`music`（clip 名，可选）；
  - 校验：clip 名引用存在、文件路径非空、音量有限且非负、事件名非空、`music` 指向存在 clip；
  - 不读文件、不碰声卡。判据 = tests/test_audio_config.cppm（正例 / 缺文件 / 各类错例）。
- **game_events**（kdx/base/game_events.cppm）
  - 中性语义事件：`GameEvent { std::string name; bool hasPosition; glm::dvec3 position; }`（实现可收窄成自有 Vec3 以避开 glm，落地时按 kdxbase 既有习惯定）；
  - `GameEventQueue` 放 registry ctx，每帧一条，仅音频挂载时创建/清空；
  - 提供追加和取走本帧事件的纯逻辑；判据 = 队列正反用例。
- 不改 `scene_config`（既然配置独立成 audio.lua，场景配置不需要认识音频）。
  `audio_config` 的装载由 `main_startup` 按 `subsystems.lua` 声明调，`main_startup` / `StartupConfigs` 保存可选 AudioConfig；
  `subsystem_manifest` 管受支持子系统清单与 `subsystems.lua` 子集校验。

### 3.2 kdxgame / Lua：只发事件

- `play_script`（`kdx/game/mesh_editor/play_script_impl.cppm`）新增两条 FFI：
  - `emit_event(name)`；
  - `emit_event_at(name, x, y, z)`；
  - 二者只在 registry ctx 有 `GameEventQueue` 时追加，否则 no-op；不 import 任何音频模块。
  - 更新 `tools/play_script_api.hpp`、`tools/lua/play_demo_api.lua`、契约 dump producer 与
    `tests/test_play_script.cppm` 的 extern 清单（17 → 19 条），跑 `just lua-stub-check`。
- `kdx/data/scripts/play_demo.lua`：
  - 每次 `beginStep`（包含连续走动时 `arrive()` 后立刻开始的下一格）发
    `emit_event_at("play.footstep", heroCenter 坐标)`；
  - 宝箱从关到开（`not chestOpen` 变 `true`）时发
    `emit_event_at("play.chest_opened", chest 坐标)`；
  - 不把音频名写进 C++ 或脚本逻辑判断；事件名是玩法事实，映射到哪个声音是 audio.lua 的事。

### 3.3 kdx/app：唯一挂载点 main:audio

计划新增 kdx/app/main_audio.cppm（及必要实现分区），职责：

1. 从 `StartupConfigs` 拿到可选 AudioConfig；没有或 disabled 直接返回（零副作用）。
2. 找插件路径（默认 `build/kdx/plugins/` 下按平台命名的 `kdxia_audio`，配置可留可选覆盖字段；
   最终文件名在开工落地时定并写日志）。
3. 动态加载：
   - Linux `dlopen` / Windows `LoadLibrary` 的薄封装（不引 Boost.DLL）；
   - 取 `extern "C"` 入口符号；校验 ABI 版本与结构体大小；
   - 创建后端；加载所有 clips（短音效可预解码，长 BGM 由插件按流式处理）；
   - 创建 audio host 对象并放进 registry ctx（析构顺序：先销毁后端，再卸载动态库）。
4. 把 `GameEventQueue` 放进 registry ctx；把“音频每帧更新”串到 `postCamera` 帧槽末尾，
   顺序保证为物理 → 玩法脚本 → 音频（`wireAudio` 必须在 `wireHotReload` / `wirePlay` 之后调用）。
5. 每帧更新：
   - 从 `Camera` ctx 取 `position` / `cameraForward` / `cameraUp`，转成契约里的监听者姿态传插件；
   - 取走并清空当前帧事件；按 audio.lua 的 events 表查 clip；构造播放描述（空间化标志、发射位置、音量）；
   - 音量/缺失映射等纯逻辑住可测函数，帧内不做音频解码/文件 IO/分配大对象。
6. 挂载成功时启动配置里的音乐（循环）；所有音效一次性播放，按配置空间化。
7. 退出/异常路径：帧钩子不再调用，后端销毁，动态库卸载；如果插件/设备失败，日志说明原因并保持未挂载状态。

接线位置：`main_startup.cppm` 的 `loadAllConfigs` 先校验 subsystems.lua，仅在声明 audio 时按 `config` 路径读取 audio.lua 放进 `StartupConfigs`；
`runEngine` 在 `wireFrameBoundaryServices`（内部先 `wireHotReload`，玩法钩子已就绪）之后调用
`wireAudio(registry, configs.audio)`，再进入 `renderSystem`。具体加参数的位置按 main_impl
500 行/120 行代码上限选择最小侵入方案（必要时经 ctx 传可选配置），但**调用序必须是音频在玩法之后**。

### 3.4 音频插件：独立动态库 + module

- 位置建议放仓库根的 plugins/audio/（不放 `kdx/` 的七层模块目录，避免 configure 期
  “每个 `.cppm` 必须登记进某个引擎库”的闸门把它当引擎层模块；不改变现有层清单语义）。
- 插件实现为 C++20 module（例如 `kdx_audio_plugin`），编译成共享库目标
  （拟名 `kdxaudio`，产物放 `build/kdx/plugins/`），依赖 `audio_api` 的 BMI；
  内部实现分区可在 GMF 里 include miniaudio 头。
- 沿用 script_spike 链接规则：
  - 插件不链接引擎库；只靠 BMI 编译期对上契约，运行时经宿主导出符号解析（宿主 exe 加
    `--export-dynamic`，后续可收窄成精确导出清单/版本脚本）；
  - 插件入口 `extern "C"` + 返回契约函数表；
  - 同编译器、同 `-std=c++23`、关键 flags 与宿主一致（justfile 里登记构建约束）。
- miniaudio 使用范围：
  - 设备后端：Windows WASAPI/DirectSound/WinMM、macOS/iOS CoreAudio、Linux ALSA/PulseAudio/JACK、
    BSD、Android AAudio/OpenSL ES、Emscripten；本机 PipeWire 环境通过其 Linux 后端工作；
  - 内置解码：WAV / FLAC / MP3（**不含 OGG Vorbis/Opus**；需要时用 custom decoder 加起，
    第一版资产只用 WAV + MP3，不启用）；
  - 第一版用 miniaudio 的设备/引擎能力做播放与混音：短音效可加载进内存，BGM 走流式播放，
    循环由插件处理；headless 用 Null 后端，仍解码和走事件，不出真声；
  - 混音回调里不做文件 IO / 堆分配 / 阻塞锁；主线程到音频线程的命令走有界队列；
  - 空间投影第一版：监听者在相机处，音效按发射点世界坐标做距离衰减 + 左右声像；
    不做射线遮挡、混响、多普勒（后续可在同一契约下扩展）。
- 契约与模块边界测试：ABI 版本不匹配、结构体大小不符、入口缺失、插件不存在都要能明确拒绝。

## 4. 配置格式：audio.lua

文件位置 = 配置目录下（由 `subsystems.lua` 的 audio 条目 `config` 指定，通常为 `audio.lua`；未声明 = 不挂载，已声明却缺失或解析错 = 启动失败点名路径）。
路径字段按现有运行期资源惯例相对 CWD（引擎 CWD = `build/kdx/`），资产由 CMake 从
assets/audio/ 拷到 `build/audio/`。

村庄试玩草案（qa/configs/village_play/audio.lua，待实现）：

```lua
return {
    enabled = true,
    listener = "camera",
    master_volume = 0.8,

    clips = {
        footstep = {
            file = "audio/village_play/footstep.wav",
            spatial = true,
            volume = 0.65,
        },
        chest_ding = {
            file = "audio/village_play/chest_ding.wav",
            spatial = true,
            volume = 0.9,
        },
        bgm = {
            file = "audio/village_play/voyage.mp3",
            volume = 0.35,
        },
    },

    events = {
        ["play.footstep"] = "footstep",
        ["play.chest_opened"] = "chest_ding",
    },

    music = "bgm",
}
```

语义：

- 文件不存在或 `enabled = false`：不挂载、不创建事件队列、不占帧槽；
- 文件存在且省略 `enabled`：视为 true；
- `music` 指向的 clip 循环播放；`clips.*.spatial = true` 的事件使用世界坐标，
  BGM 永远按 2D 播放；
- 加载解析时严格拒绝未知/缺失引用和非法数值，不静默忽略（scene.lua 的未知键 lint
  口径不适用于这份独立配置，本模块自己做严格校验）。

## 5. 音频资产计划（下载前先读本节）

### 5.1 BGM（已有）

- 源文件：`/home/robin/program/mdi_music/out/voyage.mp3`（《星海漫游》，4:00，48 kHz 立体声，约 9.6 MB）。
- 目标：assets/audio/village_play/voyage.mp3。
- 记录：来源为 mdi_music 工程渲染产物；GeneralUser GS 许可证允许个人/商业音乐创作；
  MuseScore General 为 MIT。拷贝许可证说明/链接到 assets/audio/CREDITS.md。
- 播放：整轨循环、流式解码，不把 4 分钟整段预解码进内存（避免约 90 MB PCM 常驻）。

### 5.2 音效（待下载/准备）

需求只有两枚：

1. 移动沙沙声：每走一格触发一次（村庄速度 2 m/s、unit_meters 0.5 ⟹ 约 0.25 s 一次）。
   选短音效（建议 ≤ 0.2–0.25 s，避免重叠糊成一片）；若用脚步素材可挑一两枚轮换/单枚播放。
2. 开宝箱叮声：一次性短音（建议 0.3–0.8 s，清亮金属/铃音）。

推荐来源：**Kenney CC0 音频包**

- `Kenney RPG Audio`（https://kenney.nl/assets/rpg-audio，CC0-1.0，50 个音效，含
  footstep00–09、cloth、metal、handleCoins 等；OGG/WAV）；
- 需要的“叮”可从 Kenney 的 UI/Interface Sounds（同为 CC0）挑，或用 `handleCoins` / 金属类
  修剪/叠音；如果下载结果不满意，可用本地 `sox`/Python 标准库合成一个简单衰减正弦叮声，
  同样在 CREDITS 记录为自制。
- 合法性与记录：CC0 不要求署名，但我们仍在 assets/audio/CREDITS.md 写清
  名称、作者、来源 URL、许可证、下载日期、做了哪些剪辑/转换（可追溯）。
- 处理：下载后只保留需要的 1–2 枚音频，不把整包放进仓库；统一转换为
  WAV 48 kHz / 16-bit（单声道/立体声按素材），用 `ffmpeg`/`sox` 做裁切、淡出、去静音、
  峰值归一（避免爆音）；拷贝为：
  - assets/audio/village_play/footstep.wav
  - assets/audio/village_play/chest_ding.wav
- 构建接入：在 `cmake/KdxRuntimeAssets.cmake` 增加 assets/audio 到 build/audio 的拷贝
  （照现有 `kdx_copy_files` 惯例；新增文件后需要重新 `just config`）；`assets/**` 走 LFS，
  提交前确认 LFS 跟踪生效。

## 6. 实施步骤（每步单独可回滚；上一步不绿不进下一步）

### 阶段 0：模块 × 共享库最小验证

- 在现有 CMake/clang 下做一个极小插件目标：`.cppm` 模块编译成 `.so`，宿主
  `--export-dynamic` + `dlopen/dlsym` 调 `extern "C"` 入口，并导入 `audio_api` 纯契约模块。
- 验收：可重复构建、dlopen 成功、模块契约符号解析正常；把结论/命令记进 §9。
- 回滚：只删这个小目标/契约文件，不动现有构建。

### 阶段 1：kdxbase 纯层

- 新增 audio_api 契约模块、audio_config 解析模块（含实现分区）、game_events 队列；
  登记进 `kdx/CMakeLists.txt` 的 base 清单并补文件头说明。
- 写 tests/test_audio_config.cppm / tests/test_game_events.cppm（正反例）并接入 `tests/CMakeLists.txt`。
- 验收：`just build`、`just test` 通过；无音频配置的老场景运行行为零变化。

### 阶段 2：玩法事件与 FFI

- `play_script` 加 emit_event / emit_event_at 两条 extern；更新 `tools/play_script_api.hpp`、
  `tools/lua/play_demo_api.lua`、契约 dump 与测试期望表；`play_demo.lua` 在起步/开箱处发事件。
- 验收：`just lua-stub-check` 通过；`test_play_script` 用真脚本 + 真地图验证
  “走 N 格发 N 次 footstep、开箱发 chest_opened、没有音频队列时 no-op”；既有试玩截图行为不变。
- 回滚：撤回两条 FFI 和脚本事件，旧配置零影响。

### 阶段 3：app 挂载点 + 假插件测试

- `main_startup` 读取可选 audio.lua（`StartupConfigs` 增加可选 AudioConfig）；
  新增 main:audio：插件加载器、AudioHost、帧钩子、事件 drain、监听者转换、错误处理；
  main_impl 在 wireHotReload 之后调用 wireAudio。
- 先用一个 fake 插件（测试目标，记录收到的 clip/位置/音量/监听者；可模拟版本不符/缺失/失败）
  验证宿主，不依赖声卡。
- 验收：无 audio.lua 时零挂载；有 audio.lua 时 fake 插件收到正确事件顺序与位置；
  ABI 不匹配/插件缺失时明确报错并保持未挂载；`just test` 全绿。

### 阶段 4：miniaudio 插件 + 真实资产 + 村庄配置

- `vcpkg.json` 增加 miniaudio；实现插件动态库（module + miniaudio 实现分区）；
  `cmake/KdxRuntimeAssets.cmake` 拷贝 assets/audio 到 build/audio；
  新增 qa/configs/village_play/audio.lua、assets/audio/CREDITS.md、下载/转换 BGM 与音效。
- 验收：
  - 交互窗口跑村庄试玩：移动听到沙沙声（每格一次）、开箱听到叮声、BGM 循环；
  - headless 跑村庄试玩：Null 后端不报错，能解码/走事件，日志能证明挂载与事件消费；
  - `just build` / `just test` / `just lua-stub-check` / `just gates` 全绿；
  - `ldd build/kdx/kdx` 或链接命令行无 miniaudio/插件；旧截图/默认场景行为不变。
- 回滚：临时把 audio.lua 改名或设 enabled=false，音频整体消失且游戏照跑。

### 阶段 5：边界检查与文档收口

- `tools/checks/rules_layers.py` 增加 `audio*` 闭包检查（kdxgfx/kdxframe/kdxgame 闭包零命中），
  做阳性锚点（临时给渲染/游戏加 audio_api import 必须报错）；保留覆盖读数。
- 加链接面检查或启动探针，确认主程序不链接音频后端；检查插件目标独立构建。
- 更新 `docs/架构.md`（模块表/启动流一句）、必要进度文档；不新增 AGENTS 条目。

## 7. 验收矩阵

| 检查 | 形态 | 预期 |
|---|---|---|
| audio.lua 解析 | 纯单测：正常 / 缺文件 / 类型错 / 引用不存在 clip / 非法数值 | 正常通过；错误点名；未声明 = 不挂载，声明后缺文件 = 启动失败 |
| 事件队列 | 纯单测：追加 / 取空 / 清空 / 无队列 no-op | 不串帧、不泄漏 |
| play_demo 事件 | 真宿主 + 真脚本 + 真地图 | 每格一次 footstep；开箱一次 chest_opened；无事件队列时不崩 |
| 宿主事件映射 | fake 插件记录调用 | clip、坐标、音量、空间化标志正确 |
| 监听者 | fake 插件 + 固定相机 | 位置/方向与 Camera ctx 一致 |
| 失败路径 | 缺插件 / 版本不符 / 结构大小不符 / 设备失败 | 明确日志、销毁清理、游戏继续 |
| 不挂载半边 | subsystems.lua 未声明 audio 的配置（即使目录里有 audio.lua） | 零 dlopen、零帧钩子、零事件队列；旧截图不变 |
| 后端链接边界 | 链接命令行/`ldd` | 主程序与四个内核库不含 miniaudio/插件符号 |
| import 闭包 | rules_layers 新规则 + 阳性锚点 | kdxgfx/kdxframe/kdxgame 闭包零 audio* |
| 实际听感 | 交互窗口村庄试玩人工检查 | 移动沙沙、开箱叮声、BGM 循环音量可接受 |
| 全量检查 | `just build` / `just test` / `just lua-stub-check` / `just gates` | 全通过 |

## 8. 明确不做 / 后续

- 不做通用插件系统、多后端抽象（miniaudio 只是第一实现；契约可扩展但不预先抽象）。
- 不做音频遮挡/混响/多普勒/总线混音台/音效池预算；v1 只做距离衰减 + 左右声像 + 循环 BGM。
- 不做音频资源热重载、audio.lua 热重载、插件热替换。
- 不做编辑器音频编辑/时间线；编辑模式下是否静音未定，第一版音频随场景挂载，
  若需要只在实际试玩模式播放再加模式门。
- 不做 OGG/Opus 解码，除非后续资产改用这些格式（届时在插件内加 custom decoder，不改契约）。

## 9. 执行记录（2026-12-17 实测）

- 阶段 0（模块 × 共享库）：
  - 极小验证用真插件直接完成：`plugins/audio/plugin/plugin_audio.cppm`（C++20 module）+ `miniaudio_impl.cpp`
    编译为 `build/kdx/plugins/libkdxaudio.so`，`nm -D --defined-only` 确认导出
    `kdx_audio_plugin_v1`；宿主经 `dlopen(RTLD_NOW|RTLD_LOCAL)` + `dlsym` 取符号并检查
    `abiVersion` / `structSize` / 函数表非空。
  - **偏离记录**：`audio_api` 是纯值/常量/函数表契约，没有 out-of-line 宿主函数符号，插件不需要
    运行时解析宿主导出符号，因此**没有加 `-Wl,--export-dynamic`**（script_spike 的宿主导出是
    为"脚本调用宿主函数"服务的；本插件方向是宿主调用插件入口）。插件经 CMake 的 `kdxbase` 目标
    取得 `audio_api`/`kdxstd` BMI；链接命令行携带 `kdxbase` 静态库但 `nm -D` 确认无任何引擎符号
    被拉进 `.so`，`ldd` 只有系统库。同编译器（clang 23.1.6）/同 `-std=c++23`。
  - 构建期踩坑：修改 CMake 模块图后 `just build` 遇到 Ninja `RefreshDyndepDependents`
    断言（已知脏构建目录 + C++ modules dyndep 问题）。处置 = `ninja -C build -t clean` +
    删除 `.ninja_deps/.ninja_log` + `just config` + `just build` 干净重建；之后增量 `just build`
    正常（构建脚本无需改动）。

- 阶段 1（kdxbase 纯层）：
  - 新增 `kdx/base/audio_api.cppm`（POD 契约 + `AudioBackendApi` 函数表 + 版本/入口名常量）、
    `kdx/base/audio_config.cppm` + `audio_config_impl.cppm`（严格解析未知键/类型/引用/音量）、
    `kdx/base/game_events.cppm`（中性事件队列，`drain()` 取走即清空）。
  - `tests/test_audio_config.cppm`：10 例 / 121 断言；`tests/test_game_events.cppm`：4 例 / 31 断言；
    均通过（共 14 例 / 152 断言，后扩为含宿主共 23 例 / 238 断言）。

- 阶段 2（玩法事件与 FFI）：
  - `play_script` FFI 17 → 19 条，新增 `emit_event(name)` / `emit_event_at(name,x,y,z)`；无
    `GameEventQueue` 时 no-op，不 import 任何音频模块；`tools/play_script_api.hpp` 与
    `tools/lua/play_demo_api.lua` 已由 `just lua-stub` 重新生成，`just lua-stub-check` 通过。
  - `kdx/data/scripts/play_demo.lua`：每次 `beginStep` 发 `play.footstep`（带主角中心坐标）；宝箱
    关→开发一次 `play.chest_opened`（关箱不发）。
  - `tests/test_play_script.cppm`：14 例 / 1090 断言通过（含走 2 格 = 2 条 footstep、开箱 1 条
    chest_opened、关箱 0 条、无队列 no-op、两个 emit 原语逐字段用例）。

- 阶段 3（app 挂载点 + 假插件测试）：
  - 新增 `kdx/app/main_audio.cppm`（`main:audio`，唯一生命周期挂载点）与
    `plugins/audio/host/audio_host.cppm` + `plugins/audio/host/audio_host_impl.cppm`
    （宿主支持库 `kdxaudio_host`；放 `plugins/audio/` 是为了让测试可 import，同时不污染 kdxbase/kdxgame 层）。
  - `main_startup.cppm` 读取可选 `audio.lua`；缺文件 = `nullopt`，坏档 = 启动失败点名；
    `main_impl.cppm` 在 `wireFrameBoundaryServices` 内 `wireHotReload` 之后调用 `wireAudio`
    （`wireHotReload → wireCellMapDrain → wirePlay` 已装 postCamera 钩子，音频钩子追加在尾部）。
  - `plugins/audio/tests/fake_audio_plugin.cppm`：真 `dlopen` 假插件；`tests/test_audio_host.cppm`
    9 例 / 86 断言：相机→监听者闭式、clips 名序编号与流式标志、BGM 循环 2D、事件→播放请求逐字段、
    监听者/音量、未映射忽略、队列清空、缺失插件/入口空/ABI 版本/结构大小/空函数表/创建失败/
    加载失败/播放失败回滚、真 miniaudio 插件 Null 后端加载 WAV+MP3 播放与缺文件回滚。
  - 全量 `just test`：1981 例通过 / 80 例 gpu 跳过，370331 断言通过。

- 阶段 4（miniaudio 插件 + 真实资产 + 村庄配置）：
  - `vcpkg.json` 增加 `miniaudio`（vcpkg 0.11.25），`just config` 安装成功。
  - 资产：`assets/audio/village_play/voyage.mp3`（9.2 MB，48 kHz 立体声，拷自
    `/home/robin/program/mdi_music/out/voyage.mp3`）；`footstep.wav`（24 KB，0.25 s，48 kHz/16-bit
    单声道，Kenney RPG Audio `footstep00.ogg` 转码）；`chest_ding.wav`（51 KB，0.54 s，48 kHz/16-bit
    单声道，Kenney Interface Sounds `confirmation_002.ogg` 转码）；来源/许可证在
    `assets/audio/CREDITS.md`。三者均命中 `git check-attr filter=lfs`。
  - `qa/configs/village_play/audio.lua` 已加；`cmake/KdxRuntimeAssets.cmake` 复制到
    `build/kdx/audio/village_play/`（`just build` 已见三条 Copying 日志）。
  - 真插件：MP3 用流式（`ma_sound_init_from_file` + `MA_SOUND_FLAG_STREAM`），WAV 用预解码模板
    + `ma_sound_init_copy`；Null 后端走 `ma_context_init(&ma_backend_null, 1, ...)`；空间化用
    miniaudio 3D spatializer（inverse 衰减、1–50 m、左右声像），2D 音乐关闭 spatialization；
    `destroy` 先停/清理声音再 `ma_engine_uninit` 再 `ma_context_uninit`。
  - 无头端到端：
    - `smoke --config-base qa/configs/village_play`：PASS，errors=0，日志出现
      `audio: 已挂载 plugin='plugins/libkdxaudio.so'，clips=3，events=2，music=bgm，null_output=true`；
    - 假插件 + `KDX_EDITOR_PROBE=cell-play-open --start-frame 1400`：PASS，假插件日志按序记录
      BGM 播放、2 条 `play.footstep`（clip 2 spatial=1，坐标 0.25/1.02/4.25 与 0.25/1.02/3.749999）、
      1 条 `play.chest_opened`（clip 1 spatial=1，坐标 0.5/0.2785/2.5）与退出时 `destroy`；证明
      同帧事件消费与完整生命周期；
    - 默认配置 `smoke --frames 8`：PASS，errors=0，日志无任何 `audio:` 行（门关零挂载）；
    - `ldd build/kdx/kdx` 无 `libkdxaudio/miniaudio`；`nm -D` 确认插件无引擎符号引用。
  - 未验：真实声卡实听（本机自动化只跑 Null 后端；交互窗口需人耳确认音量/听感，设备路径与
    Null 相同，仅 miniaudio context 后端不同）。

- 阶段 5（边界检查与文档收口）：
  - `tools/checks/rules_layers.py` 新增 `audio_closure_checks`（kdxgfx/kdxframe/kdxgame 闭包零
    `audio*`）与 `audio_link_surface_checks`（kdx 目标不链后端/假插件/miniaudio；kdxaudio 必须
    是独立 SHARED）；`main.py` 接线并打印读数。当前读数：238 模块 / 1444 边 / 起点 80 /
    闭包内音频模块 0 / 越界边 0。
  - 阳性锚点实跑：临时给 `kdx/gfx/features.cppm` 加 `import audio_api;` → 1 条 ERROR（点名
    features → audio_api 与行号），还原回 0；临时给 `target_link_libraries(kdx ...)` 加
    `kdxaudio` → 1 条 ERROR（音频链接面越界），还原回 0。
  - `just checks --strict` 通过（style 0 警告 / doc 0 警告、5044 声明）；`just lua-stub-check` 通过。
  - **`just gates` 六步全绿**（build → test → tools-check → checks --strict → rtgi-gate-on →
    velocity-check，2026-12-17 实跑）。
  - 宿主动态库封装已含平台分支：Linux/macOS `dlopen/dlsym/dlclose`，Windows
    `LoadLibraryA/GetProcAddress/FreeLibrary`（Windows 分支未在本机实测）。
  - 实听反馈后调音：初版真实输出录得 BGM 约 -40 dBFS、脚步峰值约 -24 dBFS（近场 1 m
    反比衰减在 7 m 处吃掉约 17 dB，叠加短促音效 + 低音量 = 几乎不可闻）。已把空间近场改为
    8 m 不衰减 / rolloff 0.5 / 50 m 封顶，并把村庄配置改为 master 0.9、footstep 0.95、
    chest_ding 0.85、bgm 0.55。复测（dev 真插件 + PipeWire 默认 sink 录制）：BGM 开头约
    -37 dBFS、脚步峰值约 0.45（-6.9 dBFS）/步中 RMS 约 -22 dBFS、开箱峰值约 0.34
    （-9.4 dBFS），脚步已明显高于 BGM 底噪。
  - 文档更新：本文件、`docs/架构.md`（模块表 + main 启动流）、
    `docs/编辑器通用设计.md` §3.4 与 `docs/脚本长期规划.md`。（AGENTS 不新增条目。）
