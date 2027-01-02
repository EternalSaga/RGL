/**
 * procedural_preset_data —— 程序化预设**数据档**（`kdx/data/presets/procedural_presets.lua`）的
 * **装载生命周期**（**纯 CPU、零设备**，kdxbase）：按哪条路径装载、什么时候装载（惰性）、
 * 装载几次（进程内一份）、失败怎么出声（抛）。类型与判据本体在 `procedural_preset_types`
 * （本模块 `export import` 它，消费者只需 import 本模块），**解析与校验在 `procedural_preset_parse`**。
 *
 * ## 这两条缝为什么各在一处（拆的判据 = 输入形态，不是"哪个文件有空位"）
 *
 * - `procedural_preset_types`：吃**内存里的表**，失效形态 = "判据是空壳"。
 * - `procedural_preset_parse`：吃**磁盘上的一个路径**，失效形态 = "该炸的时候没炸"。
 * - 本模块：吃**一次查表请求**，失效形态 = "该装载的时候没装载 / 该出声的时候没出声"
 *   （惰性早退过头 ⟹ 出厂场景被拖去要文件；寻址漂 ⟹ 烘了源码树绝对路径；首装旗说谎
 *    ⟹ "永远不装载"的假实现全绿）。
 * 三种失效各要一套判据，混在一处会互相掩护。
 *
 * ## 🔴 失败口径：炸，不回落（AGENTS 项目哲学第 1 条在这里的具体化）
 *
 * 任何失败 ⟹ `unexpected`；进程内唯一入口 `procPresets()` 把它变成 `throw`。先例 = 资产 sidecar
 * 对账失败是 `throw`（`main_assets.cppm` 的 `loadAndMergeProfile` 注释："登记错了炸在登记处，
 * 比带着错值渲染完再查便宜"）。**本模块没有任何一处缺省值**：接口上没有 fallback 形参、
 * 解析里没有 `or 0.5f`。回落默认值会造出"档坏了但画面照样满"的静默形态，那正是本刀要消灭的东西。
 *
 * 与 `loadAssetProfile` 的**相反**口径也是有意的：sidecar 可以不存在（门关态 = 无 sidecar，
 * 返回 nullopt），内置预设档**不可以**不存在——引擎的 proc_* 实体没有它根本装配不出来。
 *
 * ## 未知键 = 错误（不是 warn）
 *
 * `configs/` 下那族 loader 对未知键只 warn（要留"将来键"的前向兼容活口），本模块直接拒。
 * 这份内置档没有第三方作者、没有旧版本要兼容，"静默忽略"在这里只会把笔误藏起来：
 * `halfExtents = 0.5`（复数 s）被忽略 ⟹ 半轴读不到 ⟹ 空网格 ⟹ 画面少一个物体而无人报错。
 */
export module procedural_preset_data;

import kdxstd;
import vkerror;  // Error / ErrorCode（装载失败走全项目错误契约，与 asset_profile / scene_config 同一条路）
export import procedural_preset_types;  // 类型 + 判据 + 阈值（一句 import 拿全，先例 = features.cppm）

namespace Knodax {

/**
 * 数据档的 **CWD 相对路径**（引擎侧唯一出处）。
 *
 * 🔴 本仓对**运行期资源**的惯例：程序按 CWD 相对路径读，构建期 `copy_if_different` 增量拷贝
 * （`cmake/KdxRuntimeAssets.cmake` 头部两行写明），configs / models / skybox / env 全走那条，
 * 本档也走。引擎 CWD = `build/kdx/` ⟹ 实际读的是 `build/kdx/data/presets/procedural_presets.lua`。
 * **不烘源码树绝对路径**：那会让"把 build 目录拷走 / 源码树挪位置"直接起不来，且出厂场景会
 * 因为一个它根本不用的调试资产参数多一条启动失败路径（本刀实测：mv 走数据档 → `just smoke` RC=1）。
 *
 * ⚠ 这条字符串与 `cmake/KdxRuntimeAssets.cmake` 里 `kdx_copy_files(... data ...)` 的 DEST_SUB
 * 是**同一条路径的两处拼写**（CMake 侧没法 import C++ 常量）。常驻判据 =
 * `tests/test_procedural_preset_data.cppm` 的「相对路径常量与构建期拷贝同一条路径」
 * （断言源树绝对路径以本常量结尾，漂了即红）。
 */
export constexpr std::string_view kProcPresetDataRelativePath = "data/presets/procedural_presets.lua";

/**
 * 程序化预设类型名的**公共前缀**（惰性装载的判据，见 `proceduralPresetOf`）。
 *
 * 🔴 惰性判断"类型名不以 `proc_` 开头 ⟹ 不装载"之所以**安全**，全靠一条不变式：
 * 数据档里每一枚预设的 `type` 都以本前缀开头。常驻判据 = `tests/test_procedural_presets.cppm`
 * 「清单自洽」里那条前缀断言（新增一枚不叫 `proc_*` 的预设 ⟹ 红，而不是静默不装载）。
 */
export constexpr std::string_view kProcTypePrefix = "proc_";

/**
 * 类型名**是否可能是**程序化预设（纯前缀判断，**不触发装载**）。
 *
 * 存在的唯一理由：让"出厂场景根本不碰这份档"这条惰性判据能被机器钉住——否则测试只能观察
 * "有没有抛"，而**"永远不装载"的假实现同样不抛**（本批两次栽在"只钉一半"上）。
 * 业务代码不要用它的结果去替代 `proceduralPresetOf`。
 */
export bool procPresetTypeMaybe(std::string_view type);

/**
 * 内置数据档路径（装载用的**唯一**出口）。
 *
 * 默认 = `kProcPresetDataRelativePath`（CWD 相对，引擎 CWD = `build/kdx/`）。
 * 🔴 **这里刻意不看任何编译期宏**：`#ifdef` 看的是"编译该定义所在 TU 时"的宏状态，而本模块的
 * 实现编在 kdxbase 里——把 `KDX_PROCEDURAL_PRESET_DATA` 写进本函数的实现，kdxbase 上没有那个宏
 * （只有 `kdx_tests` 有），测试目标**永远拿不到它**（本刀实测踩过：装载器报
 * "数据档打不开（data/presets/procedural_presets.lua）"）。
 * ⟹ 测试侧改用运行期覆盖 `setProceduralPresetDataPathForTest`（宏在**测试自己的 TU** 里展开，
 * 先例 = `KDX_GATE_LINT_GOLDEN_DIR` 在 `tests/test_gate_lint.cppm` 里直接判宏）。
 * @return 已设覆盖则给覆盖值，否则给 CWD 相对路径
 */
export std::string_view proceduralPresetDataPath();

/**
 * 数据档路径的**测试侧覆盖**（生产代码不要调）。
 *
 * 🔴 为什么需要它、又为什么**不能**用编译期宏：本模块的实现编在 kdxbase 里，
 * `#ifdef KDX_PROCEDURAL_PRESET_DATA` 看的是"编译那个 TU 时"的宏状态，而 kdxbase 上
 * **没有**这个宏（只有 `kdx_tests` 有）⟹ 把宏写进 `proceduralPresetDataPath()` 的实现，
 * 测试目标永远拿不到它（本刀实测踩过：装载器报"数据档打不开（data/presets/procedural_presets.lua）"）。
 * 而把宏挂到 kdxbase 上又等于"烘源码树绝对路径进二进制"——正是本刀要改掉的那个毛病。
 * ⟹ 引擎侧**恒为 CWD 相对路径**；`kdx_tests` 的 CWD 不是 `build/kdx/`，由测试自己把
 * 源树绝对路径（宏 `KDX_PROCEDURAL_PRESET_DATA`，定义在 `tests/CMakeLists.txt`）
 * 在**首次装载之前**送进来。
 *
 * ⚠ 覆盖必须在首次 `procPresets()` 之前完成（之后调用 = 抛，不静默改已装载的表）。
 * 测试侧的入口 = `builtinDataPath()`（每个用例第一行调它，先于任何装载）。
 * @param path 绝对路径（空串 = 撤销覆盖，回到 CWD 相对）
 */
export void setProceduralPresetDataPathForTest(std::string_view path);

/**
 * 进程内预设表**是否已经装载过**（惰性判据的观测口，见 `procPresetTypeMaybe` 的注释）。
 * @return 首次 `procPresets()` 之前 = false
 */
export bool proceduralPresetLoaded();

/**
 * 装载数据档（**纯函数**：不碰 `procPresets()` 的那份缓存，tests 因此能拿任意路径反复试）。
 * @param path 数据档路径；空 = 用内置路径
 * @return 装载 + 结构校验 + 值域校验后的表；任何失败 = ConfigLoadFailed（消息点名文件与键路径）
 */
export [[nodiscard]] std::expected<ProceduralPresetTable, Error> loadProceduralPresetData(
	std::string_view path = {});

/**
 * 进程内唯一的预设表：**首次**调用装载（含值域与可用性校验），之后返回同一份。
 *
 * 🔴 装载失败**抛** `std::runtime_error`（消息 = Error::describe()，点名文件与键路径）。
 * 不返回 nullopt、不回落默认值——"少一枚预设"在引擎里没有任何合法的继续路径。
 * 抛点沿 `uploadModelAssets` → `run()` 的 `catch (const std::exception&)` 落到日志
 * （`main_impl.cppm`），症状是"启动失败 + 一行可归因错误"，不是"画面少了个东西"。
 *
 * ⚠ **本函数是惰性的**：唯一的引擎侧调用者是 `proceduralPresetOf`，而它对不以 `proc_` 开头的
 * 类型名**先返回空、不走到这里** ⟹ 出厂 bistro（全是 `type = "model"`）**不装载、不校验、
 * 少这份文件也照跑**。"用到 proc 才校验"是有意的：不用内置程序化资产的人不该被它的参数
 * 合法性拦住。🔴 但**测试侧无条件装载并校验**（`just test` 必须继续拦住坏档，否则校验从
 * "迟早会响"退化成"没人跑就永远不响"）——两半判据的实测读数 → §1.9.6。
 * @return 已装载的表（静态存储期，只读）
 */
export const ProceduralPresetTable& procPresets();

}  // namespace Knodax
