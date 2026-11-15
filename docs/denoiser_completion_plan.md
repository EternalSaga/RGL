# 去噪尾补齐计划（只做 ReSTIR：让自研尾在推拉下可用）

> 状态：**现行**（2026-11-15 第三次收窄）。本文**不是**实验台账——读数、patch、变异都在
> `docs/nrd_shape_plan.md` §6.1.0.x 与仓库外 `/tmp/opencode/`。本文只回答三件事：
> 现在真正坏在哪、按什么顺序修、什么时候承认补不回来。
>
> 🔴 **术语，先对齐，别再混**：本文件说的「**自研尾**」= **我们自己实现的 NRD 形状尾**
> （配置门 `rtgi.nrd_shape`；代码 `rgl/frame/rtgi_nrd*.cppm` + `rgl/shaders/rtgi_nrd_*.slang`，
> 没有一行 NVIDIA 代码）。
> **不是** NVIDIA NRD：`rtgi.nrd_external` + `RGL_NRD` 那条 vendor 路径**受许可证约束，不可交付**，
> 它不进本路线，也**不许**拿它当对照臂、参照实现或"先接上看看"的捷径；`imgqa` 里那些 `--nrd`
> 旗标指的正是那条 vendor 真 NRD（`rtgi.nrd_external=true`），**本路线一律不用**。

## 0. 口径（用户裁决，2026-11-15）

| 档 | 用户实测 | 本仓读数 |
|---|---|---|
| 静态 RTGI（交付档、相机不动） | **真没问题** | 唯一干净的基准 |
| RTGI + legacy à-trous，相机移动 | 不可用：水波纹 + 闪烁（**暂时不管**） | 现有量具没有一列直接对应 |
| ReSTIR + legacy à-trous | **不可用：纯扭曲噪点** | P0：块 std max 4.31 / 自相关 0.757 / 贴边脉冲 43.8% |
| ReSTIR + 自研尾 | **基本可用**：不抖、不波纹、不闪 | 块 std max 0.19 / 自相关 0.217 |
| ReSTIR + 自研尾，水膜地面 | **有色块** | 未量 |

三条推论，它们决定之后怎么排：

1. **细节偏软不修**（用户明确：略微模糊不需要处理）⟹ 原有的细节账（`§6.1.0.12`，其中 à-trous
   占 87.5%）降级为"知道就行"，不排队。
2. **交付档不是基准**。它自己也坏，只是坏法不同（RTGI 臂：水波纹/闪烁；ReSTIR 臂：扭曲噪点）
   ⟹ 不能拿"和交付档像不像"当验收。
3. 目标不是"把 ReSTIR 臂修到和交付档一样好"，而是：**ReSTIR 臂 + 自研尾，在推拉相机下不出现
   扭曲 / 拖影 / 大片色块**。

## 1. 三条结构事实（决定路线，别重新推）

1. **两条尾共用同一份 à-trous SPV**，只换喂进去的图
   （`rgl/frame/rtgi_realtime_denoise.cppm::atrousInputNames`：门关 = `rtgi_fixed`/`rtgi_fixed2`，
   门开 = `rtgi_nrd_accum`/`rtgi_nrd_accum2`）。⟹「à-trous 不可用」与「à-trous 可用」是**同一份
   代码**上的两个读数 ⟹ 嫌疑首先在**喂给它的信号**，不在核本身。这也解释了为什么调核形 / 半径 /
   轮数 / 权重阈值一直按不动东西（§5）。
2. **自研尾的入口是臂无关的**：`rtgi_nrd_pack` 只读 `rtgi_fixed` + G-buffer（depth / normal /
   metalrough / velocity），而 `rtgi_fixed` / `rtgi_fixed2` **两条臂都有**——RTGI 臂由
   `rtgi_temporal` + `rtgi_history_fix` 写（二阶矩在那边是真值：`history_fix` 把 `L_prior²` 与
   `rtgi_accum2` 按同一个 confidence 做 lerp），ReSTIR 臂由 `restir_resolve` 写。
   ⟹ 这条尾与"GI 从哪来"解耦，可以整体搬去别的臂（**本阶段不搬**，见 §0）。
3. **插入条件是硬编码的 `restir && nrdShape`**（图侧装饰器 + 配置蕴含校验）
   ⟹ 换臂 = 解耦这一条判断，不是新功能。

## 2. D0：先用现有量具把"推拉下烂"变成可读的数（**先做，不改代码**）

**运动激励 = 前后推移（dolly），不是偏航**（用户 2026-11-15 指定）。RPC 侧就有这条：
`POST /camera` 逐档平移 position + target、朝向不变；量具直接吃它，不需要新写。

| 命令 | 回答哪一列 | 说明 |
|---|---|---|
| `imgqa rtgi-dolly --camera doorframe --attachment rtgi_diffuse_full` | **推拉下逐档** meanLuma / 相邻档 \|Δluma\| / 静态参考差 **Δ(a)** / **往返差 Δ(b)** | 主量具。每档一次 `POST /camera` + 一次绝对帧锚采集；`--config` / `--config-b` 指两条臂，缺省 = A/A 自检 |
| 同上 `--attachment swapchain` | 同上，但采**交付面**（用户真正看到的 tonemap 后 8-bit 图） | 判"屏幕上是否看得出来"时用这一档 |
| `imgqa rtgi-motion --dolly 0.001 --attachment rtgi_diffuse_full` | 推拉下的**逐帧时域残差 + 尖峰突出度 + 边宽** | 补 rtgi-dolly 没有的逐帧列 |
| `imgqa diffblock --a <png> --b <png> --r 2 --tau 1` | 两图之差**有没有整块**（场景无关的 PNG 算子） | 水膜地面色块 |
| `imgqa diffstruct --a <png> --b <png> [--gbuf <roughness png>]` | 差分的**结构对比度**（p90/p10）+ 湿面门 | 色块是不是"结构" |

D0 交付物 = **ReSTIR 两条尾（legacy / 自研）× 上表**（`--config` / `--config-b` 两臂同批串行）。
RTGI 臂不跑（用户明确暂时不管）。

⚠ 每台量具必须先证明它对"用户说的坏"**敏感**：拿已知最坏的一档（ReSTIR + legacy 尾）当阳性对照，
它读不出坏 ⟹ 量具不合格、读数不算（先例 = 细节保真度量具第一版把盒模糊读成"更清晰"）。

## 3. D1：ReSTIR 收口

两件事，按读数排：

1. **默认尾**：`restir=true` 今天默认落到 legacy 尾 = 用户实测"完全不可用"；而自研尾
   （`nrd_shape`）默认 false、且配置校验把它钉成"必须 restir=true"。
   ⟹ 把尾的选择改成随 `restir` 走（`nrd_shape` 默认"跟随 restir"：`restir=true` 用自研尾，
   `restir=false` 时该门 inert，出厂档逐位不变）。**出厂锚不受影响**（出厂档 `restir=false`）。
   判据 = D0 的两列（Δ(a) / 往返 Δ(b)）+ 静态读数**成对**证明自研尾更好。
2. **水膜地面的色块**（自研尾）。先定位再修，候选三处：
   - 时域包围盒在 **YCoCg 逐通道**上取 min/max（`kAabbRadius = 2`、`kAabbGamma = 1`）：
     某通道的极值来自单个邻居时，会把整格历史搬到邻居的色相上；
   - 半分辨率网格 + 联合双边上采样：色度分辨率减半，大片低对比色块最容易被读成"脏"；
   - `kAabbGamma = 1` 是"最保守的在档值"，从没扫过。
   读数工具 = `diffblock` / `diffstruct`（湿面门用 `--gbuf` 的 roughness 图）。

## 4. 换代锚（**本阶段不触发**）

ReSTIR 臂的默认尾换掉**不动出厂锚**：出厂档是 `restir=false`，四枚截图锚都在那一档。
只有在"把 ReSTIR 档本身当交付档"那一天才需要换代锚，判据仍是 D0 两列 + 静态读数成对证明。

## 5. 已试并回退（不再重跑，读数 → `docs/nrd_shape_plan.md`）

- 空间核：3×3×3 变半径 / 3×3×5 / 5×5×3（§6.1.0.9、§6.1.0.9b）
- σ 来源：`m2−m1²` 反解 / 单一来源方差 / 空间滤过的方差（§6.1.0.5、§6.1.0.10）
- 时域盒：上一帧法向硬阈值 / 软权重（§6.1.0.8）
- 火点：à-trous 抽头级单边限幅 k=8 / k=4（§6.1.0.11）

结论一律相同：**单个旋钮只动一列，另一列反向**。而"推拉起来烂"这件事，以上没有一刀量过
——那正是 D0 存在的理由。

## 6. 止损线

- D0 若发现现有量具对"用户说的坏"不敏感 ⟹ 先补仪器，不许拿不敏感的量具下结论。
- D1 第 1 件之后，若 ReSTIR 臂在推拉下的 Δ(a) / 往返 Δ(b) 与 legacy 尾同量级 ⟹ 说明"扭曲"
  不是尾的选择问题、而在更上游（reservoir 复用 / O 本身在运动下的形状）⟹ 停止在尾上打补丁，
  转去量 `rtgi_fixed` 在运动下的形态。
- 判据是**动起来的画面可用性**，不是"某一列变绿"。

## 7. 不做什么

- **不用 NVIDIA NRD**（任何形式：vendor、对照臂、`--nrd` 旗标）；不做深度学习。
- 不再调核形 / 半径 / 轮数 / 权重阈值（§5 的读数在前）。
- 不修"略微模糊"（用户明确不需要）。
- RTGI 臂的水波纹 / 闪烁 / 色块**暂时不管**（用户明确）。
- 不在没有成对读数的情况下换代锚。
