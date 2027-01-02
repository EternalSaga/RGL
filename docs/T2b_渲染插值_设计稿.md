# T2b：渲染插值（设计稿）

> **这份文档是什么**：确定性议题 T2b 的设计稿。它只讨论**渲染端**怎样在固定模拟步之间
> 插值，让高刷新率下的运动不出现「一 tick 一跳」；不讨论暂停/单步/倍速（T2a 已落地），
> 也不讨论回放/录制（编辑器线）。
>
> **不是什么**：不是施工令。下面有明确的推荐和代价，但**默认关闭**；拍板前不要照着改代码。
>
> **一句话结论**：插值只改**表现层位姿**，不改模拟状态、`stepIndex`、`simHash` 或调度环；
> 它必须**成片地**改——对象矩阵、阴影、TLAS、速度场、动画/灯要一起插，只改光栅会出现
> 「画面平滑了，但阴影/反射还停在上一 tick」。因此先做 alpha 与位姿历史，再按消费者清单
> 分批放开，默认 `off`。

---

## 0. 先把 alpha 的定义钉死

固定步模拟里，`stepIndex` 只在跨步时前进；渲染帧可能落在两步之间。设：

- `fixedStep` = `sim.lua` 的 `1 / fixed_hz`；
- `accumulator` = `SimClockState` 里剩余不足一步的时间（`[0, fixedStep)`）；
- 上一 tick 位姿 `prev` = 第 `stepIndex-1` 步之后的位姿；
- 当前 tick 位姿 `curr` = 第 `stepIndex` 步之后的位姿。

插值：

```
alpha = accumulator / fixedStep          // [0, 1)
renderPose = lerp(prev, curr, alpha)
```

**有一个 tick 的固有延迟**：`alpha=0` 时渲染的是 `prev`，不是刚算完的 `curr`。这是标准
fixed-timestep interpolation 的代价；换来的是跨步边界连续（步进后 `prev/curr` 一起前移，
`alpha` 从约 1 回落到约 0，画面不跳）。不要改成 `1-alpha` 或外推 `curr→next`——前者在步边界
反跳，后者需要未来状态。

| 模式 | alpha / 是否插值 | 理由 |
|---|---|---|
| realtime 运行 + `sim.interpolation=on` | `acc/fixedStep`，插值 | 高刷平滑的唯一目标档 |
| realtime 运行 + `off`（默认） | 不插值，渲染 `curr` | 零行为变化；先保住锚点 |
| paused | 不插值，渲染 `curr` | 编辑器暂停要看到「当前状态」，不是两步之间的猜测 |
| deterministic / QA | 不插值，渲染 `curr` | 1 步/帧的承诺是「第 N 帧就是第 N 步」，插值会引入一 tick 延迟并改锚 |

**`simHash` 永远取当前模拟状态，不取插值后的位姿**；调度环也只记 `stepIndex/steps/dropped`，
两者都不受 T2b 影响。

---

## 1. 为什么不是「只改 render_list」

`Transform::absolute` 是模拟真相；渲染侧有一串消费者。只把 `render_list` 的对象矩阵插值，
会让其它消费者继续读当前 tick：

| 消费者 | 现在读什么 | 插值后必须怎样 |
|---|---|---|
| `kdx/scene/scene_runtime/render_list_impl.cppm` 对象矩阵 | `toRelativeModel(spin, tf.absolute, origin)` | 用 `lerp(prev, curr, alpha)` |
| `kdx/scene/scene_runtime/rtgi_tlas_instances.cppm` TLAS 实例世界矩阵 | `spin * tf.absolute`（或裸 `tf.absolute`） | 必须吃同一份插值位姿，否则光栅与 RT 错位 |
| `kdx/frame/ecs/velocity_motion.cppm` moved / prev 矩阵 | 两帧 `absolute` 比较 | 用同一套插值后的 prev/curr，否则速度场与画面不一致 |
| 阴影 caster / meshlet shadow args（`kdx/frame`、`kdx/scene` 里的影子路径） | 实体世界矩阵 / AABB | 同一份插值位姿；否则影子拖在物体后面 |
| 蒙皮动画调色板 | `SceneAnimation.stepIndex/time` 采样的 palette | 要么一起插（贵），要么该特性在插值档关闭并出声 |
| 灯光位置 | `SceneLightClock.stepIndex` 的纯函数 | 要么一起插，要么声明「灯不插值」并接受观感差 |
| 编辑器拾取 | doc 的 `Transform` / CPU AABB | **不插值**：拾取要对当前编辑状态，不对画面延迟 |
| `sim_hash` | `Transform::absolute` 等当前状态 | **不插值**：摘要必须是模拟状态 |

**硬规则**：插值档下，任何**渲染**消费者读到的位姿必须来自同一个 `renderPose` 计算结果；
任何**模拟/编辑/判据**消费者仍读当前 `absolute`。两条不能混。做不到的消费者，就在插值档
里关闭对应特性（结构化拒绝或启动日志点名），不要让它静默读当前 tick。

---

## 2. 位姿历史放哪

三个候选：

| 方案 | 做法 | 强项 | 代价 |
|---|---|---|---|
| **A. `Transform::prevAbsolute` 字段** | 在核心组件上加一枚 `dmat4` | 读写最直接 | 所有 `Transform` 多 128B；位置聚合初始化全要改；每个消费者都要显式选 prev/curr |
| **B. `PreviousPose` 独立组件** | 只给「需要插值的可渲染实体」挂 | 不膨胀全体；谁需要谁挂 | 多一个组件与生命周期；生产者要记得更新 |
| **C. `RenderPoseHistory` ctx（按 objectSlot）** | 渲染侧单独存 prev/curr | 不碰 ECS 组件 | 与实体生命周期解耦后容易漏同步；shadow/TLAS 仍要按 slot 取 |

**推荐 B**：`PreviousPose { glm::dmat4 absolute; }` 住 `scene_context`（纯值、零设备），
由模拟生产者**在跨步时**更新：

- 物理：`physicsSystem` 在 `stepFixed(n)` 前保存所有动态刚体的 `prevAbsolute`；若 `n>1`，
  先跑 `n-1` 步、保存、再跑最后 1 步，保证 `prev` 是「上一 tick」而不是 n 步前；
- `RigidMotion` / 帧驱动动画：上一 tick 位姿可由 `stepIndex-1` 的纯函数直接算，或同样保存；
- 静态实体不挂 `PreviousPose`，渲染直接用当前。

不推荐 A：`Transform` 是跨侧契约，加字段会动大量聚合初始化与测试；B 的代价小得多。

---

## 3. alpha 从哪来

- `sim_clock::SimStepPlan` 增加 `float interpolationAlpha`：
  - realtime 运行：`state.accumulator / tuning.fixedStepSeconds()`（clamp 到 `[0,1)`）；
  - paused：0（且渲染按 `curr`，见 §0 表）；
  - deterministic：0（不插值）。
- `resolveFrameSim` 把它写进 `FrameTime.interpolationAlpha`；`FrameTime` 只加这一枚表现层字段，
  不改进 `stepIndex/stepsThisFrame/droppedThisFrame` 的口径。
- 数据键：`configs/sim.lua` 增加 `interpolation = "off"`（`off|on`，四键必填变五键）。
  - 默认 `off`：先把 alpha/历史/消费者审计做完，再单独一刀把交付档翻 `on`；
  - deterministic 档写 `on` = 启动拒绝（确定性档不插值，不要用一个配置项偷偷改掉 1 步/帧）；
  - 允许 QA 用 `--set sim:interpolation="on"` 做 A/B，但锚点要另立。
- **不建议**把它做成会话状态（T2a 的 `/sim/control`）：这是项目/画质档的选择，不是播放控制；
  A/B 用配置覆盖即可。

---

## 4. 分批放开

| 阶段 | 内容 | 判据 |
|---|---|---|
| **T2b-0** | alpha 计算 + `FrameTime` 字段 + `sim.lua` 键；不插任何位姿 | deterministic/QA 逐位不变；realtime 的 `alpha` 单调、步边界连续；`simHash`/调度环不变 |
| **T2b-1** | 物理动态刚体 + `PreviousPose` + `render_list` 对象矩阵；TLAS/shadow/velocity 同步改成同一份 `renderPose` | 144 Hz 渲染 + 60 Hz 模拟：物体屏幕位移逐帧连续；阴影/RTGI 区域对拍无「拖后一 tick」；deterministic 锚不变 |
| **T2b-2** | 帧驱动动画/灯轨插值（palette 插值或相位插值） | 动画/灯的高刷平滑；不引入 palette 与 Transform 的错位 |
| **T2b-3** | 与 TAA/RTGI 时域历史的交互（warm-up、速度场口径） | 时域残留不因插值变差；SSIM/区域判据不低于现有地板 |

**T2b-1 是主要成本**：TLAS/shadow/velocity 的消费者审计与改造比光栅矩阵大。T2b-2/3 可以
按真实需求延后。

---

## 5. 判据（阳性锚点 + 反向用例）

1. **关闭 = 逐位不变**：`interpolation=off` 时 deterministic/QA 锚、`simHash`、调度环与今天
   逐位相同；反向：把 `off` 误当 `on` 处理（例如强行 lerp）必须让一条锚变红。
2. **端点精确**：`alpha=0` 渲染 `prev`、`alpha→1` 渲染 `curr`（闭式测试）；
   `lerp(prev, curr, 0/1)` 与 `prev/curr` 逐位相等。
3. **无步进帧**：realtime 连续 0 步帧里 `prev/curr` 不变、`alpha` 随累积器增长，
   画面从 `prev` 平滑走向 `curr`；下一步后 `prev/curr` 前移、`alpha` 回落，跨步无跳变。
4. **消费者一致**：同一帧的 `render_list` 矩阵、TLAS 实例、shadow caster、velocity 场
   用的是同一份 `renderPose`；变异「只改 render_list」必须让区域对拍红（影子/反射拖后）。
5. **编辑/模拟不受影响**：拾取仍按 doc 当前状态；`simHash` 不含插值；`/sim/schedule`
   `stepIndex/steps` 不变。
6. **门禁**：`just gates` 六步全绿；`rtgi-gate-on` 与 `velocity-check` 期望值不改
   （除非单独一刀翻默认并重立锚）。

---

## 6. 代价 / 风险 / 未答

- 成本：每个动态对象多一枚 `dmat4`（128B）+ 每 tick O(N) 保存；高刷下 TLAS refit 已经逐帧，
  插值不会让 GPU 更贵，但 CPU 的矩阵合成多一次 lerp（可接受，需实测）。
- 一 tick 延迟：输入/相机是表现层逐帧，物体画面比模拟晚最多一个 tick；高刷下不可见，
  低帧率（≤30）会放大。是否接受要拍板。
- 时域：TAA 的 jitter/history 跟 `frameId`；插值改变了每帧几何，速度场必须同步，否则
  鬼影/TAA 拖影。T2b-3 单独处理。
- 灯/动画：palette 插值可能比 Transform 插值贵得多；可以先声明「灯/动画不插值」，但那会让
  高刷下的运动物体与灯影不一致——需要明确取舍。
- 编辑器：拾取/拖拽永远用当前模拟状态，不插值；拖拽放置的动态物体在暂停档是否显示
  `curr`（推荐）而不是插值位姿。
- 未答：默认档什么时候从 `off` 翻 `on`；是否只对物理刚体做、动画/灯留到以后；是否需要
  会话级 A/B 开关（当前建议只用配置覆盖）。

---

## 7. 结论

T2b 是**观感优化**，不是编辑器地基的阻塞项。若近期没有「高刷下物体一跳一跳」的实际抱怨，
建议只做 T2b-0 的 alpha/数据键，把 `off` 保持到有真实需求；真要开，先做消费者审计
（TLAS/shadow/velocity），再按 §4 分批，不要在只改 `render_list` 的版本上翻默认。