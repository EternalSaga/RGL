# 数学视图与反向生成计划（先遣方案 · 开工中）

> **状态**：2027-01-01 更新——`docs/上采样可微训练_plan.md` 阶段 4 已收口（TBPTT 离线验证/
> 序列训练器/首次自动调参/候选回灌），本计划为**下一优先项**，可从阶段 0 基线冻结直接开工。
> **只落文档，不改代码**；主线是 C++ 声明层数据类型单一来源（`MathValueSpec`/`BoundaryOpSpec`/
> `MathOpSpec`/固定梯度 manifest）→ 生成/对账规范与反向后端，减少手抄表/字符串的维护漂移。
>
> 相关：`docs/上采样可微训练_plan.md`（训练图/反向/固定梯度代理/夹具）、
> `docs/FSR纳入自身_规范.md §3.4`（固定梯度表）、`docs/可微渲染器用途_先遣调研.md`
> （为什么做：全链路可微作为归因/性价比/死路审计工具）、`docs/架构.md`（渲染图=计算图）。

## 0. 可行性结论（评估后）

**方向可行、收益真实，建议按本计划开刀**；它顺着本仓已有的四条承重线走：参数注册表单一来源
（`kdx/base/upscale_param_registry*.cppm`）、Slang 结构/绑定/推送反射生成物（`just reflect` +
`reflection_tool`）、Lua 图计划（`kdx/data/plans/upscale_own_plan.lua` /
`upscale_train_plan.lua`）、固定梯度表 + 真 GPU 有限差分夹具。但要先钉死 6 处原方案的缺口：

1. **Math View 不是第二个图 owner**：它是数学/边界声明的单一来源与生成源；前向/反向节点仍经
   `render_graph` 编译和执行，barrier/layout/usage 所有权不动；前向/训练图 plan 的 owner
   仍归现有 Lua plan 路线。**阶段 3 开工前必须拍板**「生成的反向节点经哪条现有 plan 通路落图」
   ——这正是台账 **债-240**（内置图 C++ vs Lua 所有权）的范围，不能绕过它新造第三套图装配。
   per-pass 一个 dispatch 的红线不变（op 只是 pass 内 IR，不拆 N 个 dispatch）。
2. **Slang 自由函数反射是待证 spike，不是既有能力**：现成 `tools/reflection_tool.cpp` /
   `tools/slang_reflect.cppm` 只证过 struct 布局、push constant 与全局资源 binding；自由函数
   签名/参数名能否从 Slang C API 取到要阶段 1 实测。退路（C++ 声明表 + sourceAnchor 对账 +
   梯度编译门）已够用，但必须把「为什么退」写进规范，且 `tools/upscale_grad_check.py` /
   `tools/fsr_own_grad/upscale_grad_entry.comp.slang` 的可编译 + 对拍要继续当第二道门。
3. **结构性零梯度不能只靠图 reachability**：reachability 只能证明「图里不可达」；当前已知的
   `reactivenessScale`（默认 1×1 清零反应性遮罩）与 K=1 的 `accumulationAddedPerFrame`
   （只写下一帧 accumulation 状态）是「可达但当前帧 ∂=0」，需要 recipe / 参数注册表显式给出
   语义声明（常量零输入、next-frame-only 等），报告给出原因分类，并用真 GPU 夹具交叉验证。
   不要用纯静态 reachability 猜零梯度，也不要把「结构性零」当「公式错」。
4. **双轨对拍口径要分层**：结构、附件/边、sizeFrom、两跑逐位确定性必须硬一致；浮点逐附件/
   梯度**允许预算内差异**（先定 abs/rel 容差，且对 raw GPU FD 的误差不超过既有夹具预算），
   不强求新生成 adjoint 与手写 adjoint 逐位相同——`bwd_diff` 表达式/相加顺序与手写不同会
   产生末位差，强求逐位会把阶段 3 卡死。若某段本就能逐位（同归约树/同操作数序）再单独钉。
5. **pass 6 adjoint 会在阶段 0 前就先落地**：按当前路线图 3B-2b-2d 会手写 pass 6 反向并做门开
   夹具；阶段 4 是**把包括 pass 6 在内的既有手写反向迁进 recipe**，不是首次补 pass 6。
6. **阶段 2 敏感度 MVP 先吃现有产物**：现有图内梯度附件（`training_dparams_readout`、
   `training_rcas_dinput`、`training_accum_dmask` 等）+ 结构零清单 + `/readback` KDXRAW01 +
   imgqa 新子命令已能出一版报告；「每个 op 的 dL/dValue」若没有 recipe 级中间探针只能先覆盖
   现有邻接点，等阶段 3/4 有 op 序列后补全。避免阶段 2 被「全套 op 级探针附件」撑爆。

工期（0.5–2 天/阶段）只是量级参考，不作为承诺；真正闸门是各阶段的退出条件与对拍读数。

---

## 阶段 0：基线冻结（等阶段 4 训练收口）

- 时点：`docs/上采样可微训练_plan.md` 阶段 4 已收口（2027-01-01）；开工即冻结基线。
- 锁定三份口径为重构前快照：`docs/FSR纳入自身_规范.md`、`docs/上采样可微训练_plan.md`、
  `docs/可微渲染器用途_先遣调研.md`。
- 记录**当时实测**的基线（不抄今天的数字）：upscale 前向/共享 shader 清单与数量、训练
  shader 数量、`just upscale-grad-check` 用例数、4 个 training 夹具（loss/rcas/accum/lowres）
  的真实读数与 raw FD 容差、oracle/smoke 锚、`just gates` 六步基线、现有测试例数。
- 产出：基线清单 + 锚表（落 `docs/数学视图_plan.md` 基线节，或届时新建同目录基线文档）；
  零代码改动。
- 退出：工作树干净；不再改 upscale_*/training_*；基线锚可在干净树逐条复现。

## 阶段 1：Math View 声明层（零行为变化）

- 在 `kdxbase`（纯值、零设备、无 Slang 依赖）新增声明模块（建议新模块 math_view，文件
  math_view.cppm，尚未创建；形制照 `kdx/base/upscale_param_registry*.cppm`）：
  - `MathValueSpec { semantic, scalarType, components, extentExpr, quantPolicy }`；
  - `BoundaryOpSpec`（load/store/sample/bilinear/quantize/round/isOnScreen/historyDetach/
    historySample-floor 等）——**所有非可导点、STE、stop-grad 只在这里声明**；
  - `MathOpSpec { name, sourceModule, entry, inputs, outputs, diff(auto/manual/none),
    adjointEntry, nonDiff[], sourceAnchor }`；
  - `UpscaleParamSpec` 增加/派生「消费 op」关联（不复制默认值/域，继续引用
    `UpscaleTunables{}` 与现有注册表单源）。
- **Spike（先做）**：`reflection_tool slang` 能否从 Slang C API 取自由函数签名/参数名？
  - 能：schema 增 mathOps 段，`just reflect` 生成校验产物（生成物入库，进 SHA1 护栏）。
  - 不能：退回「C++ 声明表 + sourceAnchor 对账 + `tools/upscale_grad_check.py` 编译/梯度门」，
    并把限制与原因写进规范，不硬造伪反射。
- 把 `docs/FSR纳入自身_规范.md §3.4` 的固定梯度表转成 machine-readable manifest（从
  BoundaryOp/noDiff 声明 + 每行 reason/前向保持/反向代理/参数必经抽取）；新增只读检查
  （stdlib-only Python 或并入 `tools/checks/rules_reflection.py` 风格）对账
  「manifest ↔ 规范文档 ↔ Slang 源码锚」，**必须带正反锚**（删一行/改锚点/改代理必红；
  规则失效/扫描面空必须出声，沿用 rules_layers/rules_reflection 的覆盖率读数纪律）。
  新增/变更项硬门；既有表按只减基线走。
- 规范文档的 §3.4 改为生成视图/理由文档：表内容由 manifest 渲染/对账，手工改表即红，
  不保留「手工表 + manifest」双份真相。
- 禁止：不改任何 `.comp.slang` 前向表达式、不改默认画面、不改输出、不新增交付图节点。
- 退出：`just reflect` + `just checks --strict` + `just gates` 六步绿；正反锚自检绿；
  固定梯度表由生成物/检查对账。
- 估计：0.5–1 天。

## 阶段 2：敏感度 / 归因报告（数学视图的第一个消费者，dev-only）

- 复用训练子系统与 `upscale.train` 双闸形态：默认零挂载、门关零构造、不进交付库；新增
  dev-only 敏感度模式（不改变 `fsr.tunables` 默认、不改交付 `aa=*` 图）。
- 报告内容：
  - 现有梯度产物：每参数梯度（`training_dparams_readout` 等）、每 pass 的 dL/d 附件范数
    （现有邻接图与后续 recipe 探针）、每像素贡献图导出（可选附件）；
  - **结构性零梯度清单**：由 recipe/参数注册表语义声明 + 图可达性联合给出，区分
    结构性零（常量零输入/next-frame-only/history detach 等）与公式错；对已知两条
    （`reactivenessScale`、K=1 `accumulationAddedPerFrame`）复现并断言；
  - op 级 `dL/dValue` 范数：MVP 先覆盖现有邻接/参数/显式探针，op 级全量留到 recipe 落地后
    补齐（见 §0.6）。
- 逐像素贡献图/可选附件走既有 `/readback` KDXRAW01 + `tools/imgqa`（**新增 imgqa 子命令**，
  按 kdx-diag skill，不在 /tmp 另写 Python）；白名单/格式对账照既有测试同步。
- 验收：
  - 复现现有夹具数值与结构性零清单（`reactivenessScale`=0、K=1 `accumulationAddedPerFrame`=0
    等）；
  - 正反锚：故意坏一个 adjoint / 错一个结构零声明，必须被报告或检查抓到；
  - 交付默认路径逐位不变（截图锚/smoke/oracle），`just gates` 绿。
- 收益决策门：若敏感度报告不能明确指出阶段 3 值得做的高杠杆点，就停在声明层 + 报告，
  不硬推全量反向生成。
- 估计：1 天（MVP 口径）。

## 阶段 3：反向图生成试点（单 pass，选 pass 7 或 rcas）

- 声明层加 **pass 级 MathRecipe**：每个 pass 的纯数学 op 序列 + 边界适配器（值绑定到
  附件/参数/常量），仍按现有 pass 为一个 dispatch 单元（op 是 pass 内 IR）。
- 反向由 recipe 反向拓扑生成图节点：
  - 自动 op 走 `bwd_diff` 薄包装（尊重系统/仓内 slang pin 约束；跨模块薄包装模式照
    `training_rcas_adjoint.comp.slang` / `training_accum_adjoint.comp.slang` 先例）；
  - 特殊 op 挂 `manual(adjointEntry)`（rcas 近似倒数导数、pass7 LR gather 转置、固定顺序
    归约、STE/stop-grad 边界）；
  - 生成的节点仍落 `render_graph`，barrier/布局/附件照旧由图发（不私发屏障）。
- **架构前置裁决**：生成节点经哪条现有 plan 通路落图（Lua plan owner 不变 / recipe 侧只提供
  数学与邻接声明，节点的 plan ops 由现有 Lua plan 或由 recipe 生成的显式 plan 数据供给）；
  先解债-240 再动工，不新造第三套图构造/执行路径。
- 双轨对拍：先保留旧手写 adjoint：
  - 结构/边/附件/两跑确定性硬一致；
  - 新旧逐附件/梯度按 §0.4 预算比对（能逐位处逐位，其余在 abs/rel 预算内）；
  - 对 raw GPU FD 误差在原夹具预算内；梯度报告一致；
  - 通过后再移除该 pass 的手写反向。
- 风险闸门：若 manual 挂钩或边界适配不顺/成本超预期，**停在这一步 re-align**，不回退声明层
  与报告成果。
- 估计：1–2 天（试点风险最大；实际可能更长）。

## 阶段 4：8 pass 全量 + 训练图收编

- 其余 pass 迁入 recipe（含阶段 0 前已手写的 pass 6 反向迁移，不是首次补 pass 6）。
- `kdx/frame/training_pass_runtime.cppm` / `training_pass_impl.cppm` 的 stage switch 收缩成
  「按图 plan + recipe 录 dispatch」的通用节点体；手动收集的 shader/输入槽由图 plan 与 recipe
  派生（相位槽/常量快照等运行期绑定仍走共享 `UpscaleFrameParityState` 单源）。
- `training_*_adjoint.comp.slang` 中纯数学归到对应 op 的 adjoint_entry；
  `training_loss` / `training_loss_reduce` / `training_dparams_reduce` 保留为 loss/reduction op
  （固定顺序归约是它的语义，不重写）。
- TBPTT 的 historyDetach 做成显式边策略（为后续 K>1 训练切好口，不提前实现 K>1）。
- 验收：A0/A1/B oracle 与既有梯度对拍全绿；`just fsr-own-oracle-gpu`、`just fsr-own-fp16-check`、
  `just smoke --aa fsr`、`just upscale-grad-check`、四个 `training_*_grad_check.py`、`just gates`
  六步全绿；交付默认逐位不变；结构零清单/报告与阶段 2 一致。
- 估计：1–2 天（按量级看，真实工作量取决于阶段 3 recipe 边界适配是否顺）。

## 阶段 5：复用边界（后续，别现在做）

- 候选消费者按阶段 2 报告的高杠杆排序：TAA/RTGI 降噪、GTAO/SSGI（现有 *_math.cppm 镜像）、
  PCSS/EVSSM 阈值、水/VFX 参数；每次只迁一个 pass，看收益再继续。
- 小 tensor/CNN 扩展只通过 op 注册表 + 边界适配器接入，不另造存储/张量层。
- 收口时按 kdx-doc-placement 把规范落成独立的数学视图规范文档（或并入现有规范），保留
  可微用途/固定梯度/边界口径；计划文档退场/转规范照生命周期规则执行。

## 跨阶段红线与风险

**不碰**：RenderGraph 的 barrier/layout/usage 所有权、交付默认 `aa=*`、前向表达式与操作数序、
vcpkg/Slang 版本 pin、旁边 session 正在改的文件；dev-only 模式不进交付库（保持
EXCLUDE_FROM_ALL/门关零构造）。

**不做**：统一 tensor/存储、eager/动态图、任意 Python 控流、per-op dispatch、全仓纯数学镜像迁移。

| 风险 | 对策 / 闸门 |
|---|---|
| Slang 自由函数反射未知 | 阶段 1 先 spike；退路 = C++ 声明表 + sourceAnchor 对账 + `tools/upscale_grad_check.py` 编译/梯度门；限制写进规范 |
| 声明层与 Slang 源码双源漂移 | sourceAnchor + rules_reflection 风格正反锚 + 生成 manifest 强制对账（新增/变更硬门，存量只减基线）；规则失效必须出声 |
| 反向生成与手写不等价 | 阶段 3 双轨对拍：结构/确定性硬一致，浮点预算内 + raw FD 原预算内；旧实现留到证明后再删 |
| 生成节点绕开图所有权 / 债-240 | 阶段 3 前先拍板 plan 通路；Math View 只做数学声明与生成源，图仍由现有 plan/render_graph 装配 |
| 结构性零梯度误判 | recipe/注册表显式语义声明 + 图可达性 + 夹具实测三方交叉；报告分原因，不猜 |
| 维护税上升（多一套 schema/checks） | 声明层只声明不复制数值；检查只给新增/变更上硬门；既有表只减基线（rules_layers 风格） |
| 收益不足 | 阶段 2 报告是决策门：归因读数不能证明阶段 3 值得做就停在声明层 + 报告 |
| 工期低估 | 每阶段先定可复现读数与退出闸门；不为赶进度放宽 raw FD 容差或跳过正反锚 |

## 开工前置（阶段 0 之前）

1. 完成 `docs/上采样可微训练_plan.md` 阶段 3B 收尾（pass6 adjoint、反向完备性、K=1 优化器闭环）
   与阶段 4（TBPTT、正式时域 loss、首次自动调参），按阶段 0 冻结基线。
2. 阶段 1 先跑 Slang 自由函数反射 spike，结果决定 schema 形态与退路。
3. 阶段 3 前做架构裁决：生成的反向节点走哪条现有 plan 通路（债-240），拍板后再动 recipe
   生成，不先写两套。
