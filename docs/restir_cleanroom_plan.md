> 状态：**现行**（2026-11-13 起）。本文件记录 ReSTIR DI/GI 两条链的净室重写：为什么做、
> 怎么做隔离、用什么判、读数多少、以及这套判据**证明不了**什么。规格本体 →
> `docs/restir_spec.md`；两条链的接入与偏差台账 → `docs/restir_di_plan.md`、
> `docs/restir_standard_adoption.md`；git 历史清理**不在本轮**，单独一节 → §7。

# ReSTIR DI/GI 净室重写

## 0. 要解决的问题

ReSTIR DI / GI 两条链的实现，历史上是按一份**外部参考实现**推导出来的。代码本身是重新写的
（§3 给了量化读数），但注释、任务文档、配置注释里到处写着那份实现的文件名、函数名，以及
「逐字同」「照抄」「与参考一致」这类措辞。这带来两个问题：

1. **它把一份仓库没有权利的外部文档变成了事实上的规格**——读代码的人必须去翻一个不在仓库里
   的目录才能知道某个常量为什么是那个值。
2. 那些措辞读起来像"我们只是转述"，把本来属于本仓的设计判断（哪些照做、哪些刻意不同、
   为什么）埋掉了。

所以这次做的不是"把算法再写一遍"，而是：**把规格立成仓库自己的文档，再按它重写叙述层，
并用机器判据证明行为一格没动。**

## 1. 隔离形态

| 角色 | 能读什么 | 产出 |
|---|---|---|
| 规格作者 | 外部参考实现 + 本仓代码 | `docs/restir_spec.md`（不含任何外部专名） |
| 实现者 | **只读** `docs/restir_spec.md` + 本仓代码 | 重写后的注释与文档 |
| 主 agent | 全部 | 验收读数 + 本文件 |

- 工作在**独立 git worktree**（`cleanroom-restir` 分支）里进行，原树保持可构建、可对照。
- 规格作者另产一份「规格 § ↔ 外部实现 file:line ↔ 本仓 file:line」的对账表，放在仓库外，
  供主 agent 抽查规格有没有漏项；它**不进仓库**，因为它的存在形态就是被禁的专名。
  代价要写明白：**这张表是唯一能回答"规格有没有把某一步写错或写反"的东西**，而它既不进
  版本控制也不可复核，一年后没人能判断规格的保真度。判据 5（§2）用机器补上了其中可机械化的
  那一半（常量与默认值的双向覆盖），但"某个步骤的因果顺序写反了"它查不出——这类只能靠
  抽查时记下抽查了哪几节（没有样本量的"抽查"等于 0）。
- 实现者被明确禁止打开外部参考目录——读过之后再写，措辞会被带回来。这条规则的代价同样要
  记着：他因此**无法判断**一处差异是"刻意为之"还是"规格写错"，只能写成后者（实例见 §3 的
  「刻意不同 → 刻意偏离」那条）。所以凡是规格与实现不一致的地方，定性由主 agent 补回，
  不能交给改写者。

## 2. 判据（五条，缺一条不算收口）

1. **词表闸门零命中**：`tools/checks/cleanroom_gate.py`，挂在 `just checks` 第三行，
   因此 `just gates` 第四步覆盖它。扫全仓被跟踪文本（含 `docs/`、`.opencode/skills/`），
   大小写不敏感，命中即失败。为什么是零而不是棘轮：这里的存量是一次性清零的历史包袱，
   棘轮化等于允许它慢慢长回来。
2. **SPIR-V 语义一致**：把每个 `.spv` 反汇编后剥掉全部调试指令（`OpName` / `OpSource` /
   `OpLine` 等），再按 `%id` 首次出现顺序重编号，逐模块比对。纯注释改写必须 85/85 相同；
   任何一条指令变了都会被抓到。
3. **图像逐位相同**：默认交付档与两条 ReSTIR 实验臂（`rtgi.restir` / `rtgi.restir_spatial`），
   帧号钉死 `--start-frame 64`，改动前后同机器同驱动比哈希。
4. **`just test` 与 `just gates` 全绿**：单元测试里那批把 shader 代数与 CPU 独立实现对拍的
   用例，是"语义没漂"的第二条独立通道。
5. **规格 ↔ 实现对账**：`tools/checks/restir_spec_checks.py`，挂在 `just checks` 第二行
   （**排在词表闸门之前**：`just` 逐行执行、前一行非零就整条停，词表闸门收口前是红的，
   放在它后面这条就永远不会跑——与 AGENTS 里"imgqa selftest 一异常退出连带其后测试不跑"
   同一类坑），因此同样被 `just gates` 第四步覆盖。这条管的是**三个角色之间的三条边**——
   前四条判据全部只问"有没有变"，它们回答不了"转述有没有漏"，而漏项恰恰是隔离形态唯一
   没有下游复核的那一站（规格作者）能造成的伤害：

   · **规格不透迹**（读实现 → 规格）：`docs/restir_spec.md` 里不许出现外部实现的着色器扩展名
      （`.hlsl` / `.hlsli`）、默认参数函数族名、或指向仓库外文件的 `file:line` 指针。规格头部
      自称"不含任何外部专名"，这条让那句话不只是个声明。
   · **`§` 引用落地**（规格 → 注释）：把规格当真相源的代码里，`规格 §N` 必须能在规格里找到
      该节。挡的是"引用了不存在的节"——悬空指针的 `§` 版本；改章节号时没人会替你回头看
      66 个单元。（别名 `规格` 只在文件名带 `restir` / `rtgi_di` 的单元里生效：同一个仓库里
      这个词还被别的文档用着，全局匹配会把十几条别人的 `§` 误抓成悬空。）
   · **常量双向覆盖**（规格 ↔ 代码，两个方向各挡一种事故、都**按值**对而不是按名字对）：
      着色器里每个具名 `static const` 的值必须在规格里出现过 ⟹ 挡"转述漏了一个常量"；
      规格 §5 表里的每个数值必须能在实现里找到同值 ⟹ 挡"规格里造了一个值"。

   判据 3 的灵敏度实测（本仓现状，54 个 §5 数值 + 49 个具名常量）：把 §5 任一个值改成**随机**
   另一个数，54/54 会被抓到；但改成实现里**恰好存在**的另一个数（实测例子：把 `0.2` 改成
   `0.35`，而 0.35 是某个真实系数）会漏。这是"按值对"换来的假阴性，比"按名字对"换来的
   50 条噪声划算，写进 §6。运算顺序 / 控制流 / 浮点结合不在它的覆盖范围内——那归第 2 条。

**一过性 vs 常驻**：第 1、5 条是常驻闸门（每次 `just checks` 跑）；第 2、3 条是**一过性
验收**——它们比对的是"改动前 vs 改动后"，收口后没有基线可比。第 4 条两者都是。

**改代码的人自带一条纪律**：§3 盘点说代码面只动一处（一个用户可见的日志字符串），而文案
有读者，读者可能是测试——这个仓库已经因为文案改动漏过一次断言（`6e22255`，smoke selftest
的 velocity 期望子串）。改任何日志/文案字符串之前先 `grep -rn` 谁在断言那个子串。

## 3. 存量盘点（动手前实测）

| 读数 | 值 | 说明 |
|---|---|---|
| 被禁词命中 | **441 处 / 50 个文件** | 含大小写变体，以及两个只属于外部实现的标识符前缀 |
| 其中是代码而非注释的 | **1 处** | `rgl/frame/rtgi_di_impl.cppm` 的一条日志字符串 |
| 代码 token 级重合（≥30 token） | **1 处 / 93 token** | 一段公开的整数哈希 |
| 代码 token 级重合（≥20 token） | **5 处 / 176 token** | 八面体法向编码 2 行、reservoir 字段声明顺序、相对差比较式、上面那个哈希 |

结论**决定了改写范围**：代码本身是独立表达（50k token 级代码里 176 token 的短公共片段，
且都是公开技术或数据契约），真正携带来源痕迹的是叙述层。因此本次改写：

- **改**：`rgl/shaders/` 与 `rgl/` 下的注释、`configs/` 的注释、测试用例名与注释、
  `docs/` 三篇任务文档与模块职责表、`.opencode/skills/rgl-copy-homework` 的方法论示例、
  以及那一条用户可见的日志字符串。
- **不改**：任何代码 token、任何浮点运算顺序、任何常量、任何数据布局。

为什么不推倒重写 shader 代数：逐位判据要求浮点求值图不变，而代数已经是独立表达
（上表）；为了"看起来更像重写"去重排表达式，只会把一条能跑的系统改成"看起来一样、
其实错一格"的系统。这是**测量驱动的范围裁剪**，不是偷懒。

## 4. 豁免项

`third_party/` **整目录豁免**（`cleanroom_gate.py` 里按前缀）。里面是厂商许可证正文与上游
源码注释，改它等于篡改许可证，比留着更危险。豁免写成整目录而不是逐个点名——点名一张名单，
名单外的下一个 vendor 就会被漏掉。

具体到 NRD：`third_party/nrd` 是 **git 子模块**（父仓库里只有一个 gitlink），所以它的内容
本来就进不了 `git ls-files` 的扫描面——豁免在这里是双保险，不是主要理由。NRD 自身的去
license 重写是**另一条独立工作线**（`rgl/nrd_backend*` 那一层已经按"可换后端"的形状搭好），
到时候连同子模块一起换掉，不在本次范围内。同理，`third_party/lua_cpp` 也是子模块。

## 5. 读数（本轮验收）

| 判据 | 读数 | 口径 |
|---|---|---|
| 1 词表闸门 | 441 → **0 处**（扫描 1249 个被跟踪文本文件） | `python3 tools/checks/cleanroom_gate.py -v` |
| 2 语义没漂（替换面） | 15 个着色器 + 17 个 C++ 单元 + 6 个测试文件：剥注释后 **token 流逐位相同** | 唯一例外 = 1 条授权改写的日志字符串 + 7 个测试用例名（见 §3） |
| 2 语义没漂（SPIR-V） | **85/85 模块相同** | 反汇编剥调试指令 + `%id` 按首次出现重编号后比对 |
| 3 图像逐位 | 三条全同：默认 `a7f66306a94ffb6e`、`rtgi.restir` `fdcc11dc781c1ef0`、加 spatial `b4d13d734dc5cb1d` | 同机同驱动、`--start-frame 64`；改动前每档跑两次确认可复现。⚠ 这是**第一阶段**（只改叙述）的读数；§7 换掉邻居表之后，spatial 臂按设计改变，见 §7 |
| 4 `just test` | **1242 用例 / 519418 断言**，与改动前逐数相同 | `just test` |
| 4' `just gates` | **全绿**（build / test / tools-check / checks --strict / rtgi-gate-on） | 第五步含门开逐位锚，所以默认交付档的像素也被独立复核了一次 |
| 5 规格对账 | **0 处** | `python3 tools/checks/restir_spec_checks.py -v` |

§5 的 13 处首跑命中，两类都是真缺陷，已就地修掉：

- **4 处专名残留**：`docs/restir_spec.md` 的 §5 头部与两段来源说明里写着默认参数函数族的名字
  （规格自己的文件头明令禁止的东西）。改成"默认参数组实测"，来源口径不变。
- **9 处规格漏项**：`kFarDepth = 0.9999`（8 个 pass 各持一份的天空判据）与
  `kDiReservoirLightValidBit = 0x80000000` 在规格里根本没有。前者补进 §7 退化表（顺带写清
  "所有 pass 必须同一个数，它不是可调参数"），后者补进 §2.4 的位打包表。这两条正是
  "转述漏了一个常量、下游谁也看不见"的实例——判据 3 存在之前，它们会一直留在那里。

判据 5 的覆盖面：358 处 `§` 引用 / 49 个具名常量 / 54 个 §5 数值。

判据 2、3 用到的两把量具（SPIR-V 语义快照、代码 token 重合度）是**一次性流程工具**，留在仓库
外的证据目录里，不进仓库：它们的输入基线（改动前的 `.spv` 与 token 流）只在这一次有意义，
进仓库就成了下一轮会过期的"基线"。常驻的只有判据 1 与判据 5 那两个脚本——它们查的是
"今天这一棵树是否自洽"，不需要历史基线。

## 6. 这套判据证明不了什么

- **证明不了"独立创作"**。机器能查的是三件事：文本里有没有那些词、像素有没有变、规格与常量
  对不对得上。它查不了"作者写代码时脑子里想的是什么"。真正的隔离靠流程（§1），而流程只有
  人证，没有机器证。

  推论：本仓**永远无法自证"没看过"**——没人能证明一件没发生的事。能做的只有反方向：把痕迹
  清零（判据 1、5）、留下可复核的规格（§1），让"你知道"这件事本身需要举证，而不是默认成立。
  这条也决定了下面几件事的优先级：痕迹清零值得做，但它的意义是"不给人现成的证据"，不是"拿到了
  一张清白证明"。
- **不清理 git 历史**：本轮不做，**理由不是"重写历史有风险"**——单人仓库、目的就是删，那条
  通用建议在这里不成立。真正的理由与清单 → §7。
- **`third_party/` 里仍然有那些词**（§4）。
- **判据 5 抓不到"改成一个恰好存在的数"**。它按值对，所以把规格里的 `0.2` 改成 `0.35`
  （实现里真有 0.35）不会被发现；反过来，漏掉一个值等于 8 或 0.5 的常量也抓不到。
  实测：随机改值 54/54 被抓，改成一个真实存在的数则漏。按名字对能堵这个洞，但代价是
  50 条噪声（规格用参数名、代码用 `k*` 标识符），不值。
- **判据 5 的 `§` 引用只覆盖文件名带 `restir` / `rtgi_di` 的单元**。别名 `规格` 在仓库里
  是通用词，全局匹配会把别的文档的 `§` 误判成悬空；`scene.slang` 这类混用文件因此只被
  部分覆盖（它那两条 `规格 §2.3` 被跳过，那两条原本是对的）。
- **判据 2、3 是一过性的**：收口之后没有基线可比，它们不会再拦下任何人。所以"这轮没动语义"
  这件事，唯一的长期证据是 git 里那次提交，不是闸门。

## 7. 第二阶段：去工程痕迹（2026-11-13 复查）

### 7.1 复查结论：第一阶段的"独立表达"下早了

第一阶段用 **token 重合度**证明"代码是独立表达"，读数是真的（≥30 token 只有 1 处 / 93 token），
但那个量具只量**文本**，量不到**结构**。复查把结构摆出来之后，结论要改：

| # | 工程痕迹 | 位置 | 性质 |
|---|---|---|---|
| 1 | DI reservoir 位打包（6/6/6+14 位可见性与 M、8/8/8 距离与 age、符号扩展） | `rtgi_di_reservoir.slang` §2.4 段 | 与外部实现**逐位相同**（只换了宿主：结构化缓冲 → 两张 UINT 图）。**已消除（2026-11-13，见 §7.3 第 1 条）** |
| 2 | 邻居偏移表：低差异序列 + 整数量化，连 `250` 与 `/127` 不配对的那个 bug 一起复现 | `rtgi_restir_offsets.cppm` | 逐行同构 + **bug 复现** |
| 3 | 函数分解 1:1（Make / Combine / Finalize / StoreVisibility / 置换采样 / 逐候选流式复用 / Jacobian / 邻居判据） | 全链 | 结构对映 |
| 4 | 默认值整组照抄（2/32/0.1/0.5、boost 8、discount 1、窗长 20、GI 8/30/0.2/0.6/0.1） | `configs/runtime.lua` | 调参成果。`boost 8` / `discount 1` 两项**已删除（2026-11-13，见 §7.3 第 4 条）**：它们是参考实现在画质问题之后补的启发式，不是"标准默认"。GI 那串里的 `0.2` 是沸腾强度，也随机制删除（同上条目） |
| 5 | 参考特有的工程机制（9 邻域首匹配停、`spatialDistance` 累计、`age` = 可见性年龄、`min(M, 20·cur.M)`、沸腾阈值 `10/clamp(s)−9`、置换只在 `i==0`） | 各 pass | 不在公开论文里。**9 邻域 + 置换、沸腾过滤、`spatialDistance` 累计、`age` = 可见性年龄均已消除（2026-11-13，见 §7.3 第 4 条）**；只剩 `min(M, 20·cur.M)` 这一条（M 钳制，规格 §4.2 的 historyLimit） |
| 6 | 图拓扑（`TemporalAndSpatial`：下一帧 temporal 读上一帧最终 + 帧末提交） | `render_graph.cppm` | 结构对映 |

**"逐位相同"这条判据本身是复刻的证据**：独立实现在同一组默认值下会统计上相似，不会逐位相同。
第一阶段拿它当安全网，等于拿"复刻得一模一样"当验收——这一点必须写下来，否则下一个会话会用同
一个错误的量具得出同一个错误的结论。

### 7.2 已消除：邻居偏移表（第 2 条）

换成自研构造：**Halton(2,3) → 同心映射（Shirley–Chiu）→ 单位圆盘**，直接存 `float2`，
**不做整数量化**，半径上界 1.0；项数仍 8192（2 的幂，掩码 8191），元素契约不变。
原来"复现那个不配对"的做法连同 `quantizeNeighborOffset` 一起删除。

| 读数 | 换表前 | 换表后 |
|---|---|---|
| 表的最大半径 | 0.98277（= 125/127 口径） | **0.999898** |
| 落在 1/127 网格上的分量 | 16384 / 16384 | **0 / 16384** |
| 任意两项最小间距 | 未测 | 0.00408841，8192 项互不重复 |
| `rtgi.restir_spatial` 图像 | `b4d13d734dc5cb1d` | **`4f50c2348fdccecd`**（按设计改变） |
| `rtgi.restir`（不开 spatial） | `fdcc11dc781c1ef0` | `fdcc11dc781c1ef0`（不读表，按设计不变） |
| 交付档（两臂默认关） | `a7f66306a94ffb6e` | **`a7f66306a94ffb6e`**（未受影响） |
| 单元测试 | 519418 断言 | 519428 断言（邻居表用例按新期望重写） |

半径 32 的最远偏移仍是 31 像素，但原因变了：现在是 `int2` 向零截断（`floor(0.999898 × 32)`），
不再是量化口径的缩放。

### 7.3 尚未消除的（按优先级）

1. ~~**DI reservoir 位布局**（第 1 条）~~ **已消除（2026-11-13）**：换成本仓自己的通道布局——
   第一张「样本身份与权重」`(asuint(weightSum), asuint(targetPdf), lightIndex, uvPacked)`、
   第二张 `(uint32(M), uint32(age), 0, 0)`；**没有有效位**
   （有效性解码后现算 `M>0 && targetPdf>0 && weightSum>0 && lightIndex<maxLights`）。
   函数分解也一并换了（`diReservoirEncode`/`diReservoirDecode`，"包 0/包 1" 那套按外部布局切分的
   命名删除）。**可见性三通道/屏幕距离的打包位随可见性复用一起删除**（同日，见第 4 条）。
   见下面第二张表。
2. **函数分解**（第 3 条）：按规格的算术语汇重组，不再与外部实现的 API 一一对映。
3. **默认值**（第 4 条）：**本轮刻意不动**。它们是"按标准"的部分，换掉等于另开一次调参；
   要动必须先有一轮自己的测量，不能顺手改。
4. **参考特有的工程机制**（第 5 条）：**已大部分消除（2026-11-13）** —— DI temporal 的 9 邻域
   抖动搜索（首匹配停）与 `i==0` 的 permutation sampling 换回**论文口径的单像素重投影**
   （`jenkinsHash` / `diApplyPermutationSampling` 删除；判决 = scope cut，规格 §9 第 29 行，
   细节 → `docs/restir_di_plan.md` Stage 4c-3c）。DI spatial 的两条启发式
   （disocclusion boost `numDisocclusionBoostSamples`/`targetHistoryLength`、
   `discountNaiveSamples` + `NAIVE_SAMPLING_M_THRESHOLD`）**同日删除**：邻居数恒 = `numSamples`、
   邻居只按表面/材质/有效性筛选，push 三字段一并移除（判决 = 多余机制已删，规格 §9 第 26 行，
   细节 → `docs/restir_di_plan.md` Stage 4c-2）。**沸腾过滤**（GI 与 DI 两侧的
   `groupshared` 归约 + `10/clamp(s)−9` 倍阈值 + 清空处置 + push 两格 + 配置两键）也在同日
   整条删除：参考实现在画质问题之后补的 firefly 抑制，公开论文没有（判决 = scope cut，
   规格 §9 第 30 行）。**DI 的可见性复用 + `age` 的可见性年龄语义**也在同日整条删除：
   reservoir 回到六字段、`spatialDistance` 累计与 `StoreVisibility`/`ReuseVisibility` 下线、
   final 每帧无条件追一根、`age` 改为样本年龄（判决 = scope cut，规格 §9 第 31 行）。
   剩下 `min(M, 20·cur.M)` 一项**仍在**：它是规格 §4.2 的 `historyLimit`，不是参考特有机制。
5. **图拓扑**（第 6 条）：由"时域重采样必须读上一帧"这条算法事实逼出来，只保留语义、不保留
   具体的索引编号方案。

### 7.4 这一阶段的判据变了

第 1–5 条**不再能保证逐位相同**（换编码、换序列必然改像素）。所以本阶段的收口口径是：

- 交付档的逐位锚**必须**不变（`rtgi.restir` / `rtgi.di` 默认关，这是硬约束，变了就是动错路径）；
- 两条实验臂的像素**允许**变，但要留新哈希 + 画面读数（纯白/纯黑/p50/p95 不越界）；
- 单元测试按新事实重写期望值，但**阳性锚点性质不许丢**（例如"不再有整数量化"要有一条断言真能红）；
- 两道常驻闸门（词表、规格对账）保持绿。

## 8. git 历史清理（另一次独立手术，本轮不做）

**理由不是"重写历史有风险"**。那条是通用建议：它防的是多人协作仓库里别人已经 clone、
fork、依赖具体 SHA。本仓是单人仓库，目的就是删——这种情况下"风险大"是空的。真正让这件事
不能并进本轮的，是下面两条：

1. **验收标准不同**。本轮四条一过性判据问的是"画面有没有变"，历史清理问的是"`git log -p`
   和各类副本里还能不能搜到"。混在一起做，等于用一个没有判据的动作去收一个已经有判据的活。
2. **只清 git 会白干**。痕迹不止住在 git 里（§8.1），而且 agent 没有跨会话记忆 ⟹ 真正的
   "记忆"是会话记录，不是 git。先重写历史、再回头看会话库，会发现什么都没少。

### 8.1 痕迹的完整清单（动手前实测）

| 副本 | 数量 | 备注 |
|---|---|---|
| git 历史 | **1290** 个提交 | 两个远端：`github`（GitHub）+ `origin`（家里 gitea），**都要 force push** |
| worktree | **3** 个 | 其中一个停在别的分支的旧提交上（`lua-ffi-tests` @ `e06f5c9`），磁盘上带着旧文本 |
| stash | **1** 个 | `restir-gi-spike-2026-11-08` |
| opencode 会话库 | **25 GB**（含 `snapshot/`、`storage/`、`log/`） | **"AI 读过参考实现"这件事的真实记录**。agent 没有记忆，记录才是记忆 |
| `/tmp/opencode` | 一批 `.spv` / 日志 / `.hdr` | 冒烟与调试产物 |
| 人的记忆 | — | 不可清（§6 第一条） |

结论：**先清 git 之外的四份，最后才重写历史**。顺序反了，重写完 grep 一遍会话库还是全都在。

### 8.2 代价（可点数，已实测，不是"风险"）

1. **文档里 173 处提交号会永久悬空**：`docs/` 里反引号包着的十六进制串共 481 处 / 254 种，
   其中真的是提交对象的 **173 处 / 112 种**；另有 115 处 `git:` 前缀引用。本仓自己的规矩是
   "悬空文档指针算 error"（`doc_pointer_checks`）——重写历史等于一次性制造一批**不可修复**的
   同类违规。处置只有两选：动手前把要紧的条目改写成"日期 + 一句话"再删号，或者接受它们全烂。
2. **§3 的存量盘点会变成不可复现的声明**：441 处命中、176 token 重合都是从旧提交算出来的。
   动手术前先把它落到 `docs/还债实测数据.md`，并注明"读数来自已删除的历史"，否则这页纸
   只能靠读者相信。
3. **另外两台轮换机器必须重新 clone**，不能 `pull`（pull 会把旧历史带回来或直接冲突）。
4. **LFS**：`assets/**` 走 LFS（`.gitattributes` 的 `filter=lfs`），`git lfs migrate` 之后
   远端 LFS 对象还要单独 prune，否则旧对象挂在服务器上。
5. **三个 worktree + 一个 stash 要在重写前删掉**，且删之前要先确认里面没有未提交的东西
   （`lua-ffi-tests` 那条分支上的东西不属于本树）。

### 8.3 它证明不了什么

- **删痕迹 ≠ 删事实**。代码仍然是从那份实现推出来的（§6 第一条）。历史清理之后最容易长出来的
  误读是"我们现在是净室了"——不是。干净的只有"可见的文本"，不是"推导过程"。
- **它只对"有人故意去翻旧历史"这一种情况有效**。防止未来的工作重新带上痕迹，靠的是判据 1、5
  与规格（§1、§2），历史清理不参与这件事。所以它是一件"可选、可延后、做就要一次做完"的活，
  不是本轮的收尾条件。
- 反过来说：它买到的正是 §6 那条推论的执行面——把"你知道"的举证成本重新抬起来。这是它值得
  做的理由，但也只是**唯一**的理由。

## 9. 第三阶段：结构残留（2026-11-13 复查，改写进行中）

### 9.1 为什么前两阶段没碰到它

前两阶段改的都是**能一句话说清**的东西：存储布局（DI 位打包）、邻居表（整数量化 → Halton）、
工程机制（可见性复用 / 沸腾过滤 / 9 邻域抖动 / 置换采样）。剩下的雷同住在**代码形状**里——
函数怎么切、参数叫什么、比较符朝哪边、guard 写成三段 if 还是三元式、结构体字段谁在前。
这类东西现有的两道闸门都量不到：词表闸门只认字符串，规格对账只认 `§N` 与常量值；连第一阶段
用过的 token 重合度也只量文本，量不到"两个文件是同一个骨架换名"。

所以这一阶段的量具只能是**逐函数对读**，判据只能是一条：**把外部实现从读者眼前拿走，这个函数
还剩下什么理由长成现在这样？** 答案若是"没有，它就是那么写的"，就是本轮要改的。

### 9.2 盘点（逐条带本仓位置；只描述形态，不写外部专名）

| # | 本仓位置 | 雷同形态（可核对的特征） | 判决 |
|---|---|---|---|
| 1 | `restirGiCompareRelativeDifference` | 表达式逐字同：`(threshold <= 0) \|\| abs(a-b) <= threshold * max(a,b)` | 表达，重写 |
| 2 | `restirGiIsValidNeighbor` | 组合式同（法向点积 ≥ 阈值 ∧ 视深相对差），连"零阈值恒真"的语义一起 | 表达，重写 |
| 3 | `restirGiAreMaterialsSimilar` | 三条判据同序、同阈值 0.5 / 0.25 / 0.25；连"比 `specularF0` 的**亮度**"这个不寻常选择也同 | 表达 + 事实，重写形状、保留数值 |
| 4 | `restirGiValidateJacobian` | 丢弃 ±10、钳 `[1/3, 3]`，连"先判丢弃再钳"的次序同 | 同 #3 |
| 5 | GI reservoir 四函数（`restirGiEmpty` / `restirGiMake` / `restirGiCombine` / `restirGiFinalize`） | 函数体逐行同：`pdf > 0 ? 1/pdf : 0`、`random * weightSum <= risWeight`、选中时拷哪四个字段、`denominator == 0 ? 0 : …` | 表达，重写 |
| 6 | `RestirGiReservoir` | 六字段同集**同序**（position / normal / radiance / weightSum / M / age） | 表达，重排 + 分栏 |
| 7 | DI reservoir 三函数（`diReservoirStream` / `diReservoirCombine` / `diReservoirFinalizeBiasCorrected`） | 函数体同；形参名 `targetPdf` / `sampleNormalization` / `sampleM` 同 | 表达，重写 **→ W2 已重写（§9.7）** |
| 8 | `diMFactor` / `diPairwiseMisWeight` | **逐字符同**（含三元式形状与 `balanceDenom` 这个局部名） | 表达，重写 **→ W2 已换名换组织（§9.7）** |
| 9 | `diReservoirStreamNeighborWithPairwiseMIS` / `diReservoirStreamCanonicalWithPairwiseStep` | 结构同：四个 target 的求值顺序、`w0` / `w1` / `M` 三个中间量、`canonicalWeight += 1 - w1`、最后补流 canonical | 表达，重写 **→ W2 已拆成"乘数结构 + 累加动作"（§9.7）** |
| 10 | `rtgi_di_spatial.comp.slang` 两轮 bias correction | `cachedResult \|= 1u << i` 位掩码、`validSpatialSamples` 计数、`pi` / `piSum` 两个局部名 | 表达，重写 |
| 11 | `restir_temporal.comp.slang` 的候选扫描 | 5 条抖动 + 1 条 fallback 的固定 6 次循环，`i == 5` 切换语义，`i == 0` 不偏移 | 结构，重写 |
| 12 | `restirGiNeighborOffset` | 3×3 环的 8 个偏移同集合（顺序已不同） | 机制，保留（见下） |
| 13 | `DiLightSample` | 四字段同集同序（position / normal / radiance / solidAnglePdf） | 表达，重写 |
| 14 | 参数名族（`maxHistoryLength` / `samplingRadius` / `normalThreshold` / `depthThreshold` / `biasCorrectionMode` / `maxReservoirAge`） | 与外部实现的参数结构同名同粒度 | 表达，重写 |

⚠ 这张表是**动手前的快照**：#7/#8/#9 里点名的那些函数名在 W2 之后已不在源树里（新形态 → §9.7）。
保留旧名是因为"雷同形态"那一列只有对着旧形状才可核对，不是说那些名字该留。

### 9.3 判决口径（这一阶段怎么定"是抄还是自己想的"）

- **数值是事实**：阈值 0.5 / 0.25、指数 8、丢弃 ±10、钳 ±3、窗长 8、半径 32——这些是可以
  读来用的，保留，不改。
- **形状是表达**：函数分解、命名、guard 的写法、字段顺序、中间变量的个数与名字、数据通路
  （谁算 target、谁写历史）——这些必须重写。
- **机制是中间地带**：3×3 环这个"邻居图案"是工程选择不是事实；但换成别的图案会改采样集，
  从而改实验臂像素。它已经在 #12 只保留集合，**本轮不再动**（要动必须先有一轮自己的测量）。

### 9.4 重写任务与验收

四条任务，边界按"一个文件的调用面"切，串行执行（同一条链上的重命名会互相撞）：

| 任务 | 文件 | 内容 | 验收 |
|---|---|---|---|
| W1 | `rgl/shaders/restir_gi.slang` + 5 个调用点 + `tests/test_restir_gi.cppm` | GI reservoir 六字段分栏重排、四函数重分解（流式累加器形态）、三条判据重新组合 | 逐位相同 + `just test` |
| W2 | `rgl/shaders/rtgi_di_reservoir.slang` + 3 个调用点 + 探针/CPU 镜像 | DI reservoir 代数重分解（一个累加器 + 五种流入 + 三种收尾）、pairwise 拆成"乘数结构 + 流入动作" | 逐位相同 + `just test` **→ 已完成，见 §9.7** |
| W3 | `rgl/shaders/rtgi_di_spatial.comp.slang`、`rtgi_di_temporal.comp.slang` | 邻居扫描的记账形态、两轮 bias correction 的函数边界 | 逐位相同 + `just test` |
| W4 | `rgl/shaders/restir_temporal.comp.slang`、`restir_spatial.comp.slang`、`rtgi_di_light.slang` | 候选扫描重分解、判决函数重生、灯样本结构重排 | 逐位相同 + `just test` |

**"逐位相同"是这一阶段的硬判据，不是"看起来差不多"**：这一阶段不删机制、不改数值，所以任何
像素变化都是写错了（浮点求值顺序被改动、比较符方向被改动、或某个 guard 少了一层）。收口命令
= `just gates` + `just regress ab --ref HEAD`。

### 9.5 隔离形态（与第二阶段同一条）

改写者**只读** `docs/restir_spec.md` 与本仓代码，不读任何外部实现；主 agent 负责对读与定性。
与第二阶段不同的是：这一阶段主 agent 也不把"第几条对应外部哪个函数"写进仓库——那张对照表
本身就是被禁的形态，只存在于本轮会话里。

### 9.6 W1 结果（2026-11-13）

- 改成的形状：`restir_gi.slang` 的六字段按「换接收面时动不动它」分栏（`hit` / `est`）；四个自由函数合成
  一个 `RestirGiStream`（`Push` / `PushNormalized` / `Close`）；四条判据重组成
  `restirGiWithinRelativeTolerance` + `restirGiSameReceiverSurface` + `RestirGiSurfaceKey` /
  `restirGiSurfaceKeyOf` / `restirGiSameSurfaceKey` + `restirGiKeepJacobian`。
- 读数：`just test` 1240/1240 · 519418 断言（与改前逐数相同）；`just test-gpu` 76/76 · 34020；
  `just gates` 五绿；三档像素逐位不变（默认 `a7f66306a94ffb6e…` / `rtgi.restir` `a8fbb55d…` /
  带 spatial `d4be58b8…`）。主 agent 复核：自跑 `just shot --start-frame 64` 复现
  `a7f66306a94ffb6e`（文件层）与 `d9b0fadb725f36f3`（像素层）。
- **教训（写死在这，别再踩）**：反射护栏的哈希是**按文件字节**算的，改注释也会让它 FATAL。
  所以"只改 shader 内部、不动契约"**不等于**不用 `just reflect` —— 每次动 `rgl/shaders/` 都要
  跑一遍并把 `rgl/generated/reflection_manifest.txt` 一起提交。本轮的任务书写过"不需要
  reflect"，是错的。
- 遗留：源树锚点换了名字，"锚点会不会静默失效"要在后续批次里做一次故意写错的变异自检
  （现在是四条任务里唯一没有阳性锚点复核的一条）。
- **同日附带发现（闸门自己曾恒真）**：`cleanroom_gate.py` 的匹配是「先把文本转小写，再拿
  **大写**的被禁词去 `find`」⟹ 永远 −1、永远 0 命中。拿一个装着被禁词的探针文件实测：rc=0
  通过。修法 = 匹配收成一个 `_matches()` 入口 + **每次扫描前先跑自检**（含"应当命中的写法"
  与"不许误伤的合法命名"两组样本）；同时把第三个形态从裸子串 `REF_` 收紧成
  `\bREF_[A-Z][a-z]`（裸子串会命中 `ref_blend` / `ref_j` / `DOC_POINTER_REF_ROOTS` 等 135 处
  正常命名；全大写的 `REF_SH` / `REF_CAM` 是本仓工具自己的变量，也必须放过）。教训：
  **一道从来没红过的闸门，要先证明它能红，再相信它是绿的。**

### 9.7 W2 结果（2026-11-13）

- **改成的形状**：`rtgi_di_reservoir.slang` 里合并代数收成一个 `DiReservoirStream`（两格状态：
  `held` = 目前胜出的样本 + 两条账；`canonicalCredit` = pairwise 的过权记账）。状态只能经
  **五个流入动作**变（`CountCandidate` / `MergeRaw` / `MergeUpstream` / `MergePairwiseNeighbor` /
  `ReweightCenter`），它们的差别只在"权重增量与候选数增量从哪来"，选中判据与拷贝语义是共用的一步
  `Absorb`（严格小于因此只有一个出处）；收尾**三档互斥**（`Close` / `CloseBiasCorrected` /
  `ClosePairwise`）。pairwise 由"一条 11 参函数"拆成**乘数结构 + 流入动作**：四格 target 摆进
  `DiPairwiseTargets` → `diPairwiseMergePlan` 只算乘数（不碰累加状态）→ `MergePairwiseNeighbor` /
  `ReweightCenter` 动状态。旧自由函数全部删除，**不留同名薄包装**。
- **新旧分解对照**（左边是 §9.2 #7/#8/#9 点名的形态）：

  | 旧 | 新 | 代数上动了什么 |
  |---|---|---|
  | `diReservoirStream(state, rnd, targetPdf, sampleNormalization, sampleM, …)`（`risWeight = targetPdf × sampleNormalization`）| `MergeRaw(src, random, target, sourcePdf, candidates)`（`weightDelta = target ÷ max(sourcePdf, 1e-8)`）| **这两条表达式本身不同形**，但生产通路没换：initial 原本不经过这条 leaf 函数，它自己写的就是 `target / max(selectionPdf, 1e-8)`，新形态把那句原样搬进 `MergeRaw`（乘除没互换 → 见下一条读数的 `FDiv`/`FMul` 计数持平）。探针 13 号子模式的输入因此从"归一化因子"换成"源密度" |
  | `diReservoirCombine(state, rnd, targetNew, hist)` | `MergeUpstream(incoming, random, targetNew)` | 无（`t·w·M` 左结合逐字保留）|
  | `diReservoirFinalize(state)` | `Close()` | 无 |
  | `diReservoirFinalizeBiasCorrected(state, pi, piSum)` | `CloseBiasCorrected(pi, piSum)` | 无 |
  | `diReservoirFinalizePairwise(state, n)` | `ClosePairwise(countedNeighbors)` | 无 |
  | `diMFactor(a, b)` | `diCandidateShrink(reference, other)` | 无（`pow(x, 8.0)` 原样，没换 `exp2/log2`、没换结合）|
  | `diPairwiseMisWeight(t0, t1, m0, m1)` | `diBalanceShare(ownTarget, otherTarget, ownCandidates, otherCandidates)` | 无；局部名 `balanceDenom` → `pool` |
  | `diReservoirStreamNeighborWithPairwiseMIS`（11 参）| `diPairwiseMergePlan(...) + MergePairwiseNeighbor(neighbor, plan, target, random)` | 无；中间量 `w0`/`w1` 不再是函数里的名字 |
  | `diReservoirStreamCanonicalWithPairwiseStep(state, canonical, rnd, cw, n)` | `ReweightCenter(canonicalSample, random, countedNeighbors)` | 无；"零合格邻居 ⟹ 补流权重 1"这条退化从调用点搬进来 |
  | `DiReservoir` 的第七格 `canonicalWeight` | `DiReservoirStream.canonicalCredit`（reservoir 回到**六**格 = 两张 UINT 图的通道数）| 无；"进不了那两张图的量不许进 reservoir"这条不变量因此有了机器判据（字段数 = 6）|
  | initial 里的 `rawWeightSum` / `uint M` / `selectedTarget` / `selectedLightIndex` / `hasSelection` | 同一条累加器（空槽只 `CountCandidate()`）| `M` 由 uint 计数改 float 池（收尾本来就要 `float(M)`；编码仍走 `uint(r.M)` 同一条截断路径）|

- **读数**（逐条落盘在 `/tmp/opencode/w2/README.log`，量具在同目录三份：算术指令多重集脚本 /
  新旧 CPU 镜像逐位对比 / 截图脚本）：`just gates` 五绿；`just test` 1240/1240 · **519467** 断言（本轮起点 519418，
  多出的来自新锚点）；`just test-gpu` 76/76 · **34021**（起点 34020）；`just checks` rc=0（style /
  doc-check 各 0 警告）；`cleanroom_gate.py -v` rc=0；`restir_spec_checks.py -v` rc=0（319 处 `§`
  引用 / 37 具名常量 / 41 个 §5 数值）；截图 14 张（改前 / 改后 / 最终 × 默认档 / DI 臂 / pairwise
  臂，口径 `--start-frame 64`）文件层逐字节同为 `a7f66306a94ffb6e`、像素层同为 `333eab69a0e842a7`。
- 🔴 **本轮写错过一次，而且测试与像素当时全绿**：pairwise 两个流入动作的权重漏了 `target ·`
  一乘（正确形状 `target · (weightSum · 份额)`）。漏乘**同时**被抄进了 CPU 镜像，于是两条
  "两边对拍"的判据（GPU 探针 op21、新旧镜像逐位对比）一起报绿；像素也抓不到（下一条）。真正抓到
  它的是 **SPIR-V 算术指令多重集**：四条 DI compute 的浮点算术 / 比较指令计数改前 vs 改后，
  `OpFMul` 少了 2 条 —— 那是本轮唯一一条拿"改前的二进制"当参照的判据。修好后同一量具的残余差异
  只剩比较形态（`FOrdLessThan → FUnordGreaterThanEqual` + `LogicalNot`，即 `!(a < b)` 的等价降级，
  NaN 语义相同）。
- **同一把量具再加严一档**（只数算术、剥掉比较与布尔，`/tmp/opencode/w2/arith_seq_only.py`）：
  spatial 的算术**多重集逐 op 相同**（394 条 = 394 条）、initial 只差 `FAdd 15 → 17`
  （就是 `CountCandidate` 的两条 `M += 1.0`）；temporal 与本轮没动的 `rtgi_di_final`（控制组）连
  **保序序列**都逐条相同（134 / 61 条）。⚠ 这条加严判据对 spatial 只能到多重集那一层：成员函数
  内联后有一整块算术的相对位置被搬动（394 → 394 条、内容同、次序不同），所以"保序"在那里不可用，
  两条一起看才行。
- **DI 臂的像素判据结构性失明**（下一批也要知道）：`rtgi_di_out` 目前没有消费者，所以默认档 /
  DI 臂 / pairwise 臂三档出图同哈希 —— 逐位相同**证明不了** DI 代数没被改坏。本轮的证据链因此是
  三条：op21（GPU == 新镜像）+ 新旧 CPU 镜像逐位对比（新镜像 == 改前镜像，110 项 0 处不同）+
  上面那条 SPIR-V 多重集。像素只承担"没把别的链带坏"这一半。
- **补上 §9.6 留的那条变异自检**：把 `target * (neighbor.weightSum * plan.neighborWeight)` 的
  `target * ` 删掉 → `just test` 红在 `tests/test_restir_gi.cppm:3492`；还原后 1240/1240 复绿，
  多重集读数与红之前逐行相同。锚点是能红的。
- **语言侧一条实测**（别再试第二次）：`.slang` 的访问修饰符在本仓这种 leaf（无 `module` 声明）
  用不了 —— 给任一成员加 `private` / `internal` 会让该模块**全部**导出报 `declaration not
  accessible`（E30600，slangc 2025.15.3）；只给字段加 `private` 则 `= {}` 起步报"没有为它初始化"
  （E41021）。所以"`held` 只能被动作改、调用点不许直接写"这条不变量由源树锚点守（四条 pass 的文件里
  连 `stream.held =` 都不许出现），不是语言守。
- 遗留：pairwise 的 `counted=0`（零合格邻居）那档本轮只加了**改后**的锚点（op21 多一条子模式 +
  镜像同步），没有改前对照 —— 它是逐条搬过来的旧代码，形状没变，所以只能说"当前口径钉住了"，
  不能说"已证明与改前相同"。
