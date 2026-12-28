# 去噪尾改名计划：`nrd` → 自研 `denoise` 命名

> 状态：**已执行（2026-12-09）**，纯改名提交（R1–R5 全绿：build/test/gates/冒烟/逐位锚）。
> 执行时点 = ReSTIR/DI ops 化 T3 收口之后、Lua 计划之前；与行为改动分开。
> 触发：用户指出这条链不是 NVIDIA NRD，而是净室重写的自研尾；实现里到处叫 `nrd`
> 既误导，也会让人以为我们在蹭/冒充厂商产品。
> 相关指针：`docs/denoiser_completion_plan.md` 顶部术语、`git:docs/restir_cleanroom_plan.md`、
> skill `kdx-copy-homework`。

## 0. 先对齐事实

- 本仓的去噪尾是**自己写的**：`kdx/frame/rtgi_nrd*.cppm` + `kdx/shaders/rtgi_nrd_*.slang`，
  没有一行 NVIDIA 代码。
- NVIDIA vendor 路径（原 `rtgi.nrd_external` + `KDX_NRD`）已于 **2026-11-20 用户拍板全删**；
  `third_party/` 下没有 nrd 目录，`git submodule status` 里也没有 nrd。
- `docs/denoiser_completion_plan.md` 已经写明“不是 NVIDIA NRD”；这次改名是把**代码/配置/
  用户可见名字**也统一到同一口径，不是改变算法或历史。
- 改名是纯改名：**不动算法、不动数值、不动 pass 的读写关系**；像素锚必须不变。

## 1. 命名映射（建议）

| 类别 | 旧 | 新 |
|---|---|---|
| 前缀（类/常量/函数） | `RtgiNrd*` / `kRtgiNrd*` / `rtgiNrd*` | `RtgiDenoise*` / `kRtgiDenoise*` / `rtgiDenoise*` |
| pass / attachment / state 名 | `rtgi_nrd_pack` / `rtgi_nrd_temporal` / `rtgi_nrd_unpack` / `rtgi_nrd_radiance` … | `rtgi_denoise_pack` / `rtgi_denoise_temporal` / `rtgi_denoise_unpack` / `rtgi_denoise_radiance` … |
| 特性 id | `rtgi.nrd_shape` / `rtgi.nrd_split_tail` | `rtgi.denoise_shape` / `rtgi.denoise_split_tail` |
| 配置键 | `rtgi.nrd_shape` / `rtgi.nrd_split_tail` | `rtgi.denoise_shape` / `rtgi.denoise_split_tail` |
| 源文件 | `kdx/frame/rtgi_nrd*.cppm` | `kdx/frame/rtgi_denoise*.cppm` |
| shader 文件 | `kdx/shaders/rtgi_nrd_*.slang` | `kdx/shaders/rtgi_denoise_*.slang` |
| 项目侧文档 | 原名 nrd_shape_plan.md | `docs/denoise_shape_plan.md`（R4 已落地） |
| 生成物 | `kdx/generated/*` 里的 `rtgi_nrd_*` 名字 | 由 `just reflect` 重生成，不手改 |

保留 `nrd` 的地方（明确写“参考/历史”，不冒充实现）：

- `docs/nrd_public_algorithm_survey.md`、`docs/nrd_shape_math_review.md`：对公开 NRD 算法的
  调研与数学复核，文件名保留 `nrd` 是**引用**，不是我们的实现名。
- `git:docs/restir_cleanroom_plan.md`、`docs/restir_standard_adoption.md` 里的历史读数与提交记录：
  保留原词 + 一句“历史记录，vendor 路径已删”。
- `qa/log/**` 历史日志：不改；新日志用新名字。

## 2. 兼容与破坏面

- **配置键**：建议硬改名 + 一次性迁移提示。`runtime_config_impl` 读到旧键
  `rtgi.nrd_shape` / `rtgi.nrd_split_tail` 时给一条明确错误/警告（“已改名为
  `rtgi.denoise_*`，请更新配置”），不做静默别名；下一版删掉提示。仓内 `configs/` 与
  `qa/configs/` 全部同批更新。
- **图哈希/摘要**：pass/attachment 名变了，`computeActiveGraphHash` / 附件表指纹与
  golden 哈希会变；这是名字变化，不是画面变化。像素锚（`rtgi-gate-on` 的
  `649ede97…`、截图统计）必须不变。
- **源树锚点测试**：`tests/test_restir_gi.cppm` 等约 20 处按文件名/文本找函数与边；
  改名同批更新，不能等下一刀。
- **反射/生成物**：shader 文件名、入口名、结构体字段名变化后必须 `just reflect`；
  `reflection_manifest.txt` 与 `compute_bindings_generated.cppm` /
  `compute_push_types_generated.cppm` / `compute_access.json` 一起提交。
- **Lua/FFI**：当前没有 `nrd` 的 Lua 绑定；只有 `runtime.lua` 的配置键。改配置键即可，
  不要顺手造第二套 Lua 名字。

## 3. 分步（每步独立可回滚）

### R0 盘点与冻结

- `git grep -il nrd` 落盘；按“实现 / 测试 / 配置 / 参考文档 / 历史日志”分类。
- 复核：`third_party/` 下没有 nrd 目录、无 nrd submodule、无 `KDX_NRD` /
  `rtgi.nrd_external` 残留；cleanroom 记录仍指向“vendor 路径已删”。
- 产出：一份 old→new 清单（本文 §1 的落地版）+ 基线图哈希/像素锚。

### R1 C++ + shader 合约改名（同一刀）

- 改 `RtgiNrd*` / `kRtgiNrd*` / `rtgiNrd*`、pass/attachment/state 名、shader 文件名与
  入口名、`ComputeRegistry` / `ShaderRegistry` / 描述符映射。
- `just reflect` 重生成；`just build`；`just test` 的图形态用例应只差名字。
- 这一刀不碰 `runtime_config` 的键（R2 单独做），避免把“名字”和“用户配置”混在一起。

### R2 特性 id / 配置键 / QA 配置

- catalog id、`runtime_config` 字段名（`rtgiNrdShape` → `rtgiDenoiseShape` 等）、
  `configs/runtime.lua`、全部 `qa/configs/*/runtime.lua`。
- 旧键迁移提示（见 §2）；`just test` + 启动期配置解析用例。
- 更新 `docs/rtgi_*` 与 `kdx/base/runtime_config*.cppm` 的注释。

### R3 测试 / 源树锚点 / 哈希

- 更新 `tests/**` 的路径与文本锚点；重录 graph hash / 附件表哈希；**不要**改像素判据。
- `just test`；跑 `just rtgi-gate-on` 确认逐位锚不变。

### R4 文档与术语

- 项目侧文档改名/改词；`docs/denoiser_completion_plan.md` 顶部加一句
  “实现名 = `denoise`；文中 NRD 是历史/参考词”。
- `docs/技术概念.md`、skill `kdx-render-feature`、`docs/Lua渲染图_提议.md` 里的
  “NRD 形状尾”改成“自研去噪尾（旧称 NRD 形状尾）”。
- 参考文档与历史日志保留 `nrd`，加“参考/历史”标签。

### R5 收口

- `git grep -il nrd` 的剩余命中只能落在 `docs/参考资料/`、历史日志、明确的 provenance 段。
- `just gates` 六步绿；默认 / Bistro 室内 / DI / dynamic_tlas / 去噪尾各档冒烟 errors=0；
  `rtgi-gate-on` 像素锚命中；图哈希变化只由名字解释。
- 在 `docs/denoiser_completion_plan.md` 记一条改名日期与新旧对照。

## 4. 风险

| 风险 | 处理 |
|---|---|
| pass/attachment 改名导致图哈希/golden 变 | 明确“只变名字不变像素”；像素锚单独判 |
| 反射生成物漏提交 | `just reflect` + `just gates`；生成物逐字节对拍 |
| 源树锚点测试大面积红 | R3 同批改；不删断言，只改路径/文案 |
| 旧配置静默失效 | 旧键报错/警告，不静默回退 |
| 把参考文档也洗掉，丢失 cleanroom 证据 | 参考文档与历史日志保留，加 provenance 标签 |
| 名字选得不好，二次改名 | 先拍板 `denoise`；执行前只改这一处映射表 |

## 5. 开放问题（执行前拍板）

1. 名字：`denoise`（推荐，直白）/ `tdf`（temporal denoise filter，短）/ `svgf`（算法名，
   但会暗示只做 SVGF）。建议 `denoise`。
2. 旧配置键：一次性报错（推荐）还是静默别名？
3. 原名 nrd_shape_plan.md 是否改名：已改为 `docs/denoise_shape_plan.md`，并在
   `docs/denoiser_completion_plan.md` 加旧名指针；参考调研文档保留原名。
4. 执行时机：建议 T3 之后、Lua 之前；如果 T1 要新建 trace 的 NRD 尾分区，可以先把
   **新文件**命名为 denoise 后缀（不叫 nrd），但内部标识符仍等 R1 统一改，避免半套名字。
