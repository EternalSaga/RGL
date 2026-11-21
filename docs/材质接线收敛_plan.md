# 材质接线收敛（configs/material_wiring.lua 单一真相源）

> **状态**：`现行`（2026-11-21 立，活文档：每刀落地就地更新状态与读数）
> 问题：材质 → shader 变体 → 渲染路径的接线数据散在 C++ 默认集（`scene_config_impl`）、
> `configs/scene.lua`、imgqa 合成 profile 硬编码三处，加一类材质/换一个 shader 改哪几格
> 只靠人记。本计划把它收敛到一份 Lua 数据档 + 共享装载器，并保留编译期强检查的等价物。

## 裁决（用户 2026-11-21 拍板）

- **数据进 Lua，逻辑留 C++**：`blend 永不查 deferred 族`、缺格回落到哪，是**逻辑**，留在
  `scene_config::resolvePipelineSpecName` 的查序里（结构上不可能绕过）。搬进数据档就退化成注释。
- **强检查用运行时 schema，不靠"编不过"**：接线是高频行为（同一建模材质换 shader 看效果），
  编译期表长护栏税在每次改动上；运行时强校验 + 拒启动等价且免重编译。
- **shader 是纯计算通路**：`MATERIAL_CLASS` 这类语义不该编译期烘进 8 个 SPV（后续刀）。

## 刀 1（2026-11-21，本刀已落地）

**目标**：建唯一数据档 + 共享装载器 + dump 金标准，**不动渲染行为**。

| 产物 | 文件 |
|---|---|
| 唯一数据档 | `configs/material_wiring.lua`（fallback / specs×8 / routes×6 / patterns） |
| rlbase 装载器 | `rgl/base/material_wiring.cppm` 与 `rgl/base/material_wiring_impl.cppm` — schema 强校验 + `resolveSpecName` + `syntheticStyleLua` + `dumpWiring` |
| dump 面 | `imgqa wiring`（`tools/imgqa/wiring.cpp`）——逐字节、起引擎无关、SPV 存在性检查 |
| 单测 | `tests/test_material_wiring.cppm`（11 种坏形态各拒 + 合成段同源 + dump 确定性） |
| imgqa 去硬编码 | `engine_profile.cpp` 合成 profile 的 styles 段改从数据档派生（原表已退役） |

**强校验清单**（坏档 = `unexpected(ConfigLoadFailed)` 点名「第 N 条 + 键名」，拒启动）：
未知顶层/条目键 · 必填键缺/非串/空串 · spec 名重 · route 指向不存在的 spec · 非法族、
点名合法值 · route 的 style×family 重 · 两族不同数 · 两族不逐 style 成对。

**验收读数**（本机 RADV STRIX_HALO / d904d5c7）：
- `just build` / `just test`（1346 用例全绿）/ `just tools-check` / `just checks --strict`：全绿。
- `imgqa wiring` 两次运行逐字节相同（`diff -u` 空），16 条 SPV 路径全 OK，RESULT=OK。
- 基线 dump 存 `/tmp/opencode/wiring_run1.txt`；搬迁前后以它为金标准 diff。

**本刀不改**：引擎侧默认集与 `configs/scene.lua` 的四段仍在（刀 2 切）；`MATERIAL_CLASS`
wrapper 族不动。**不是半吊子的证据**：dump 面 + 装载器 + 数据档三者已同源，imgqa 合成
profile 已从数据档派生，渲染行为零变化由工厂档 headless 截图逐位锚证明（详见 §刀 2.1）。

## 刀 2（2026-11-21，部分落地：2.1 已做，2.2/2.3 待做）

**2.1 已落地：工厂档从数据档覆盖，逐位不变。**
- `loadSceneConfig` 在 parse* 之后从 scene.lua **同目录**的 `material_wiring.lua` 覆盖
  pipelines / 两族风格表 / pattern（`overlayMaterialWiring`）。**缺接线档 = no-op**，所以
  `defaultSceneConfig()`（纯函数，15+ 单测钉死）和 qa 合成档（自带 scene.lua、无接线档）
  逐位不变；只有工厂 `configs/` 那份旁边有接线档，故工厂真相收敛到数据档。
- `configs/scene.lua` 删掉 pipelines / deferred_styles / transparent_styles 三段（留指针注释）。
- 单测新增「有同目录接线档则覆盖四段 / 无则回落默认 / 坏档拒启动」三条（`test_scene_config.cppm`）。
- 验收：工厂档 headless 截图 sha256 `2391da2be1c796c54c…` 前后逐位同；`material wiring: … 生效
  （8 specs / 6 routes / 0 patterns）` 日志行证明确实走了覆盖（不是靠 C++ 回落蒙对）；
  qa 档（`qa/configs/di_point`）无覆盖日志、保留自己的表。`just test` 1347 用例全绿。

**2.2 已落地：删掉 `kMeshFragSpecs` 硬编码回落表。** 它是那 9 条规格的第三份副本（另两份 =
数据档 + `defaultSceneConfig()`）。删除前先让所有路径都能从 `cfg.pipelines` 拿到全 9 条：
工厂档已由 overlay 覆盖；4 份 qa 冻结档（`di_point` / `rtgi_night` / `gi_ab` / `gi_gt_bistro`）
删掉自己的 4 条 pipelines + 3+3 styles 段（值与 `defaultSceneConfig()` 逐字相同），回落默认
9 条；合成/测试路径本就用 `defaultSceneConfig()`。之后 `findSpecBase` 里的
`std::array<PipelineSpec,8> kMeshFragSpecs` 整段删除，留指针注释。
两族同数同形的校验现在在装载器（文本+schema 双闸），不再靠编译期表长。
验收：工厂出厂锚 `649ede97…` 与 qa 档 `23432704…` 均**改动前后逐位相同**（pinned start_frame=64，
且临时还原 kMeshFragSpecs+qa 四段后同命令重拍确认）。

**2.3 待做**：文本层重复键守卫（真 Lua 折叠同名键，当前盲区）+ shader 侧去 `MATERIAL_CLASS`
wrapper（8 frag → 2，类别走逐物体数据，量化分支代价）+ `just regress ab` 出厂三锚逐位不变。

## 失败模式与失效条件

- 数据档读不到 / 坏 schema → 装载器抛，`imgqa wiring` rc=3，合成 profile 生成期抛，工厂
  `loadSceneConfig` 抛（拒绝在默认值上下判据）。**不会**静默拿 C++ 默认集当表用。
- ⚠ 覆盖只对"同目录有 material_wiring.lua"的 scene.lua 生效：qa 合成档 / 测试临时档没有这份
  档，仍走 C++ 默认集（`defaultSceneConfig`）。这是**刻意的逐位不变边界**，不是漏洞；代价是
  这些路径改接线仍需改 C++，且没有机器判据把它和数据档绑在一起（属 2.2 待做）。
- `imgqa wiring` 只 dump 数据档内容，不验证"引擎真按它接线"——工厂路径的接线正确性由
  「覆盖日志 + 截图逐位锚」证明，不是 `imgqa wiring` 本身。当前它证明的是"数据档自洽 +
  SPV 都在"。
