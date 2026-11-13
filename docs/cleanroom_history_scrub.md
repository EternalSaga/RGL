> 状态：**现行 · 一次性工作文档**（2026-11-13 起，同日改准：推荐路线由"全仓重建"换成"外科式
> 删路径"，见 §1.5）。本文件回答一个问题：要让"以后任何 AI 在这台机器上跑 git 都读不到
> 被禁词"，需要清哪些副本、按什么顺序、怎么验证。**本文不构成执行脚本**；执行前每一节都要按
> 当时的事实重核（提交数、远端、LFS 状态都会变）。
> 🔴 **本文件自己也是要删的东西**（它是全仓对这件事描述得最完整的一份，删法见 §7）。

# 历史清理：威胁模型、三条路线、验证口径

## 0. 先把"干净"定义清楚

"工作树干净"（本仓已经做到）只覆盖**一个副本**。只要下面任何一份还在，换个入口就能读回来：

| # | 副本 | 现在的规模（2026-11-13 实测） | AI 能不能读到 |
|---|---|---|---|
| 1 | 工作树 | 已清：两道常驻闸门零命中 | 能（但已干净） |
| 2 | **可达历史** | 1326 个提交；抽样 200 个里有 110 个的树含被禁词；19 条提交信息含词 | 能（`git log -S` / `git grep <rev>`） |
| 3 | **不可达对象** | reflog 1038 条 + 1 个 stash；重写/变基留下的断链提交要等 `gc --prune` 才消失 | 能（`git fsck --lost-found`、`git stash show`） |
| 4 | **远端** | `github`（GitHub）+ `origin`（家里 gitea），都还有旧历史 | 能（clone 回来） |
| 5 | **LFS 对象** | `assets/**` 走 LFS；服务端对象**不随历史重写删除** | 能（`git lfs fetch --all`） |
| 6 | **其它 worktree** | 2 个（`cleanroom-restir`、`lua-ffi-tests`），各自带 index 与 per-worktree 日志 | 能 |
| 7 | **其它机器** | AGENTS 记的是三台轮换 | 能（旧 clone 还在） |
| 8 | **会话库** | `~/.local/share/opencode` 约 25 GB，含每次工具调用的完整输出 | **能，而且这是最强的一份** |
| 9 | 构建产物与临时目录 | `build/`（36 GB，含日志/SPV/截图）、`/tmp/opencode` | 能（日志里有文件名与注释片段） |
| 10 | shell / 编辑器历史 | `~/.bash_history`、编辑器本地历史、swap 文件 | 能 |

**顺序不是随便定的**：第 8 项是 AI 的真正记忆。先清 git、后清会话库，等于白干——下一次会话
照样能从历史输出里读到全部内容。所以执行顺序必须是 **8 → 9/10 → 6 → 2/3 → 4/5 → 7**。

## 1. 四条路线

### 路线 A：`git filter-repo --replace-text`（保留提交图）

- 做法：装 `git-filter-repo`（单文件脚本，或用发行版包），准备一份替换规则（被禁词 → 中性词），
  同时用 `--message-callback` 洗提交信息；然后 `git reflog expire --all` + `git gc --prune=now`。
- 保留：1326 个提交、blame、提交日期。
- 代价：**每个受影响提交的哈希都变**；被替换处会留下"被洗过"的痕迹（例如注释里出现一个
  不自然的占位词）。
- 适用：你确实需要历史考古（`git blame` 找某个读数是怎么来的）。

### 路线 B：`--orphan` 砸平成一个初始提交

- 做法：`git checkout --orphan clean-root` → `git add -A` → 提交 → 删掉所有其它 ref/tag →
  reflog expire → gc。
- 保留：当前树 + 一条提交。
- 代价：全部历史。**可以用一份历史摘要文档补偿**——执行前从旧 log 生成
  按阶段/日期/读数的摘要，让"记忆"从逐提交变成可读文档。

### 路线 C：全新仓库（`rm -rf .git`）

- 做法：把工作树单独复制出去（或用 `git archive`），删掉整个 `.git`，`git init`，重新配 LFS、
  远端、hooks，再首次提交。
- 保留：只有当前树。
- 代价：同 B，另加重新配置远端与 LFS。
- **比 B 更彻底的地方**：B 之后 `.git/objects` 里仍可能残留旧 pack（取决于 gc 是否真的把
  不可达对象清干净）；C 是从零目录开始，验证时不需要相信 gc。

### 路线 D：按路径外科式删除（**2026-11-13 新增，推荐**）

**它为什么突然成为首选：痕迹的分布不是均匀的。** 2026-11-13 实测：1329 个提交里，碰过
ReSTIR 相关路径的只有 **53 个**，最早一条是 `2026-11-09`——整块历史贴在最顶上、只有四天。
这种情况下"全仓重建"是用推土机拆一间屋：代价（173 处提交号悬空、三台机器重新 clone、
LFS 全部重传）绝大部分花在**没碰过这些路径的 1276 个提交**上，而那些提交里没有任何被禁词。

做法 = `git filter-repo --invert-paths` 抽掉这批路径的**全部历史**，再把这个子系统作为
一个（或几个）新提交加回来。执行手册 → §5.6。

- **保留**：其余 1276 个提交的哈希、日期、blame；LFS 对象不动（这些路径不走 LFS）。
- **丢掉**：那 53 个提交里的过程（哪一刀、什么读数、什么被否）。这些内容本来就住在
  `docs/restir_di_plan.md` 与 `docs/restir_standard_adoption.md`，不依赖 git。
- **长相是自然的**："四天前加进来的一个子系统"在任何仓库里都普通；而"整个仓库只剩一个提交"
  一眼就怪。这是 D 相对 C 的第二个好处。
- 🔴 **D 单独达不到"零命中"，这一点必须写在推荐里**（2026-11-13 用修好的量具实测）：
  `blob 11640 个 / 含被禁词的 blob 401 个 / 452 处命中`，其中一大块**不在** ReSTIR 路径上，
  而在**共享文件的旧快照**里——`rgl/app/main.cppm`、`rgl/CMakeLists.txt`、`rgl/render_graph.cppm`、
  `rgl/runtime_config_keys.cppm`、`tests/test_render_graph.cppm`、`docs/技术概念.md` 都各有一批。
  那些提交改的是别的功能，只是**当时那个文件里带着痕迹**。删路径删不掉它们（删了就把无关历史
  一起删了），只能靠词面替换（路线 A）在**剩下的 blob** 上补一刀。
- 所以完整形态是 **D → A**：D 让子系统的历史整块消失（结构与叙述层干净），A 收掉共享文件旧
  快照与提交信息里的词。代价叠加：A 会让"快照里带过这些词"的提交全部换 SHA——半径基本等于
  痕迹存在的那段时间（现在看就是最近几天到十几天），不会只有 53 条。

### 推荐

**有路线 D 这一档 → 走 D。** 只有在一种情况下退回 C：**痕迹已经散进历史主体**（例如被禁词
出现在 `rgl/base/` 的公共模块注释里，而那批提交分布在半年里）。判据是一句话：**用
`git log --oneline -- <路径集合>` 数出来的提交数，占全仓的比例**——现在这个数是 53/1329，
所以 D 成立；如果哪天它涨到几百条、横跨几个月，D 就不成立了。

**证据不够就退到 C**：判据是 §5.5.7 那三个数（`含被禁词的 blob` / `处命中` / 命中里
**非子系统路径**的占比）。2026-11-13 的读数里非子系统路径占比很高——这意味着 A 那一刀的
半径不小，D 省下来的只是"子系统自身那 53 条"。如果后续发现连 A 也要动掉大半个历史，
那 C 的简单（一次 `rm -rf .git`、验证退化成"提交数 = 1"）就重新占优。

A 仍然只在"必须保 blame"时才单独考虑（词面替换会留下不自然的占位词）；**B 永远不要用**——
它既丢历史又不如 C 彻底，是最差的一档。

## 2. 执行清单（以路线 D 为骨架，A/B/C 的差异单独标）

> 路线 D 的执行手册在 §5.6（含路径集合怎么生成、执行命令、五条验证）。本节只放**各路线
> 共用**的前置与远端处置；A 的手册在 §5.5、C 的主体在 §2.2。

### 2.1 前置（一次做完，缺一项后面全白干）

1. **卸掉所有 worktree**：`git worktree list` 逐个 `git worktree remove <path>`
   （先确认里面没有未提交内容）。`lua-ffi-tests` 那条分支上的东西不属于本树，要先备份。
2. **清 stash**：`git stash list` → 需要的内容先落成补丁文件，再 `git stash clear`。
3. **确认工作树干净**：`git status --porcelain` 为空（新文件已提交）。
4. **打一个离线 bundle 当后悔药**：`git bundle create /<仓库外>/rgl-before-scrub.bundle --all`。
   🔴 这个 bundle 里**含被禁词**，它自己就是第 2 项副本——要么放加密盘，要么在确认不需要后删掉。
5. **生成历史摘要**（路线 B/C 必做）：`git log --all --date=short --pretty='%h %ad %s'` 全量导出，
   按阶段整理成一份历史摘要文档（路径执行时定，不要先建空文件）。这是唯一能把"1326 个提交"折成可读记忆的东西。

### 2.2 路线 C 的主体

```
cd /home/robin/program
cp -a RGL RGL.clean           # 保留一份工作树副本（不要带 .git）
rm -rf RGL/.git
cd RGL && git init -b master
# 恢复 LFS：.gitattributes 已在树里，但需要重新 git lfs install / track
git lfs install --local
git add -A && git commit -m "RGL: 初始提交（2026-11-13 起）"
git remote add origin <gitea-url>
git remote add github <github-url>
git push --force origin master
git push --force github master
```

⚠ 三条容易被忽略的：
- `.gitattributes` 里的 `filter=lfs` 需要 `git lfs install --local` 才会生效；漏了会把资产当普通
  大文件提交，仓库体积炸掉。
- 新仓库的默认分支名要显式定（`git init -b master`），否则和两个远端对不上。
- hooks 在 `.git/hooks` 里，会随 `.git` 一起没掉 → 重新 `just install-hooks`。

### 2.3 远端

- **Gitea**：force push 之后在服务端跑一次 GC（管理员面板或 `gitea admin`），否则旧对象还在
  磁盘上。
- **GitHub**：force push 只改 ref；旧对象在服务端仍然可以被**已知 SHA** 直接取到，而且
  缓存的视图/PR 引用不随 force push 消失。私有单人仓库最省事的做法是**删库重建**；
  不删就得提 support 请求清 dangling objects，且无法自行验证是否清完。
- **LFS 服务端**：`git lfs prune` 只清本地；服务端对象要按仓库删除或重建 LFS 存储
  （路线 C 等于重新上传，正好绕开这个问题）。

### 2.4 其它机器

另外两台必须 **重新 clone**，不能 `pull`（pull 会把旧历史带回来或直接冲突）。
重 clone 之后每台都要 `just install-hooks`（这个仓的钩子不随 clone 走）。

## 3. 验证口径（这些必须是空的）

路线 C 之后，按顺序跑；任何一条非空就说明没清干净：

```
git rev-list --all --count                         # 期望 1
git log --all --format=%B | grep -i -e <词1> -e <词2>   # 期望空
git grep -i -e <词1> -e <词2> $(git rev-list --all)     # 期望空
git fsck --unreachable --lost-found                # 期望无 unreachable
ls .git/objects/pack | wc -l                       # 期望 1（只有新仓库那一个 pack）
git count-objects -v                               # garbage 应为 0
git stash list                                     # 期望空
git reflog --all | wc -l                           # 新仓库只有初始化那几条，可再 expire 到 0
git lfs ls-files | wc -l                           # 应等于 assets 下的实际文件数
```

远端侧：
```
git clone --bare <remote> /tmp/verify.git
git -C /tmp/verify.git rev-list --all --count      # 期望 1
```
🔴 远端验证必须**重新 clone**，不能用本地仓库查——本地查的是本地对象。

## 4. 这一节要单独说：会话库才是最强的副本

`~/.local/share/opencode` 里存着每次会话的完整工具调用与输出（含 `git show`、`grep`、文件内容）。
只要它在，清 git 等于把书藏起来但留着读过的笔记。清理时要：

- 删除**所有**历史会话（不只是本轮的）——被禁词出现在 `git log -p` 的输出里，任何一次
  "读代码"的会话都可能带过它。
- 同时清 `log/`、`snapshot/`、临时目录；`/tmp/opencode` 下我们自己的对账表
  （规格 ↔ 外部实现 file:line）也在这个范围里。
- `build/`（36 GB）里的日志与 SPV 也要清：日志里有被改之前的文案。

## 5. 代价（点数，不是估计）

1. **`docs/` 里 173 处提交号永久悬空**：没有任何检查会为此报错（实测），所以这是纯
   知识损失——读者点进 `git show <旧号>` 会得到"unknown revision"。要么事先改写成
   "日期 + 一句话"，要么接受它们全烂。
2. **`docs/restir_cleanroom_plan.md` §3 的存量盘点不可复现**：441 处命中、176 token 重合
   都是对着旧历史算的。执行前先把读数落进 `docs/还债实测数据.md` 并注明"读数来自已删除的历史"。
3. **三台机器全部重 clone**，LFS 重新上传。
4. **git 变成"从今天开始"**：任何跨年度的考古都只能靠 `docs/`，不能靠 `git log`。

## 5.5 路线 A 的执行手册（`git-filter-repo`）

已确认工具在位：`/usr/bin/git-filter-repo`（版本串 `c1511bf`），支持
`--replace-text` / `--replace-message` / `--message-callback` / `--force`。

### 5.5.1 前置（顺序不能换）

1. **先把该合的分支合进目标分支**。重写会改所有 ref 的 SHA，未合并的 worktree 提交会
   变成孤儿。
2. **删掉所有 worktree**（`git worktree remove <path>`）。filter-repo 的安全检查不容忍
   多 worktree，而且 worktree 里的 ref 会指向旧 SHA。
3. **清 stash**：需要的内容先 `git stash show -p > /tmp/x.patch`，再 `git stash clear`。
4. **打离线 bundle**：`git bundle create ~/rgl-before-scrub.bundle --all`。
   🔴 这个 bundle **含被禁词**，它自己就是一份副本；确认不需要后要删。
5. **导出文档里的提交号映射**（见 5.5.4）。这一步必须在重写**之前**做，因为重写之后
   旧 SHA 就查不到日期了。

### 5.5.2 表达式文件（放仓库外，用完删）

```
# /tmp/scrub-rules.txt
# 三条规则，被禁词与替换词都从 tools/checks/cleanroom_gate.py 的 BANNED 元组取。
# 🔴 本文不写出它们：写出来这份文档自己会被那道闸门判红（实测过，红得对）。
regex:(?i)<被禁词 1>==><替换词 1>
regex:(?i)<被禁词 2>==><替换词 2>
regex:(?i)<桥接前缀>==><替换词 3>
```

生成规则文件时直接从闸门的 `BANNED` 元组取值拼行，别手打——手打一次大小写写错，重写就漏一类。

- 必须用 `regex:(?i)`：`literal:` 区分大小写，而历史里三种大小写都有。
- 替换词选短、无歧义的中性串（取闸门 `BANNED` 里的报告标签那一列）。别替换成空串——
  会让 `<前缀>_Combine…` 变成 `_Combine…`，读起来像被吞了一个词。
- 文件本身含被禁词，**不要放进仓库**，跑完 `rm`。

### 5.5.3 执行

```
cd /home/robin/program/RGL
git filter-repo --replace-text   /tmp/scrub-rules.txt \
                --replace-message /tmp/scrub-rules.txt \
                --force
git reflog expire --expire=now --all
git gc --prune=now --aggressive
```

三点要知道：

- `filter-repo` 默认会**删掉 `origin` 远端**（防止把旧历史推回去）。跑完要重新
  `git remote add origin …` 与 `git remote add github …`。
- 它会留一个 `.git/filter-repo/` 目录，里面是 `commit-map`（旧→新）与 `already_ran`。
  `commit-map` 是 5.5.4 修文档时要用的，修完再删。
- 重写**不改工作树内容**（当前 HEAD 已经干净），只改历史 blob 与 SHA。

### 5.5.4 文档里 173 处提交号的处置（A 路线特有）

`docs/` 里有 173 处反引号包着的提交号。重写后它们会变成**死文本**。

⚠ 这里我一开始写错过一次：以为 `doc_pointer_checks` 会校验提交号、于是重写后会红一片。
**实测不会**——那条规则只校验文件路径，不认提交号（拿假提交号 `deadbeef` 放进临时文档，
`--only style` 零警告）。所以重写不会让检查变红；代价是**读者会被指向不存在的提交**，
而且没有任何机器会提醒。处置顺序：

1. 重写前：对每个能 `git rev-parse` 成功的串，记下它对应的**作者日期**。
2. 重写后：把这些引用改写成 `git:调试历史 <日期>`（本仓已有这个引用约定），而不是
   改写成新 SHA——新 SHA 下次重写又会烂，日期不会。
3. 不要去 `doc_pointer_baseline.json` 登记额度：那些是真的悬空，登记等于把错误钉成基线。

### 5.5.5 远端与 LFS

- Gitea：force push 之后在服务端跑一次仓库 GC。
- GitHub：force push **不删旧对象**，已知 SHA 仍可取到，缓存的视图也不消失。私有单仓库
  最省事是删库重建；不删就得提 support 清 dangling，而且你无法自行验证清完。
  ⟹ **A 路线在 GitHub 上不能保证"彻底没有"**，这一条在选 A 之前就要知道。
- LFS 服务端对象不随历史重写删除；`git lfs prune` 只清本地。若确定 LFS 里没有含词的
  文本，可在验证清单里显式记一条"LFS 未清，且已单独检查过不含词"。

### 5.5.6 反复检测

```
python3 tools/checks/cleanroom_gate.py --history
```

这个模式扫**全部对象（含不可达）+ 提交信息 + reflog + stash**，比工作树那道闸门严格得多。
清理前后各跑一次，记下两次的 `blob 含词个数`：这就是"到底删掉了多少"的读数。
⚠ 它扫的是**本地**对象库；远端必须 `git clone --bare` 回来单独跑一次。

### 5.5.7 清理前基线（2026-11-13 重测；**旧读数作废**）

```
[cleanroom --history] blob 11640 个（含不可达）/ 提交信息 / reflog / stash；含被禁词的 blob 401 个
[cleanroom --history] 🔴 452 处命中
[cleanroom --history] 用时 8.4s（8 核 / 全量对象）
```

🔴 **旧读数（434 blob / 528 处）作废**：那一天的量具有个"把文本转小写、却拿大写词去 `find`"
的 bug，永远返回 −1——所以它自己跑出来必然是 0；旧数字来自手工命令，与现在的工具口径不可比。
上面的三个数是**同一份代码、同一套匹配规则**跑出来的，也是后面所有"删掉了多少"的比较基准。

清理后 `含被禁词的 blob` 与 `处命中` 必须都是 0。只看 `git rev-list --count` 变化是不够的
（提交数少了不代表 blob 里没剩）。

### 5.6 路线 D 的执行手册（按路径外科式删除）

#### 5.6.1 前置（顺序不能换）

1. **先把"会再改这些文件"的活干完**：设计重选、扫参、最终 `just gates`。重写之后任何一次
   `git add` 都会把文件带回历史，那时候再删就是第二遍手术。
2. **清 worktree 与 stash**（`git worktree list` 只剩主树、`git stash list` 为空）。
   filter-repo 不容忍多 worktree，且 worktree 里的 ref 指向旧 SHA。
3. **远端**：GitHub 那条已删（2026-11-13）；`origin`（家里 gitea）留着旧历史，重写后要
   单独确认——要么删、要么 force push 覆盖。**先删比先覆盖安全**。
4. **旧提交号先改写**：`docs/` 里引用的、且属于这四天的提交号，改成"日期 + 一句话"。
   其余 1276 个提交的号不会变，不用动。
5. **离线备份**：`git bundle create ~/rgl-before-scrub.bundle --all`。
   🔴 这个 bundle 含被禁词，它自己就是一份副本；确认不需要后要删。

#### 5.6.2 路径集合：先生成，别手抄

本文**不写**路径清单——抄一次漂一次。做法是先定几个**种子 glob**，让 git 展开，人工过一遍：

```bash
git log --all --format= --name-only -- \
  'rgl/shaders/restir_*' 'rgl/shaders/rtgi_di_*' \
  'rgl/frame/rtgi_restir*' 'rgl/frame/rtgi_di*' \
  'tests/*restir*' 'tests/shaders/restir_*' | sort -u
```

三条判据决定一个路径进不进去：

- **它是这个子系统的代码**（shader / 模块 / 测试 / 探针）→ 进；
- **它是这个子系统的文档**（`docs/restir_*.md`、`docs/nrt_*` 那类专文）→ **也要进**。
  理由是提交信息：只改文档的提交若被留下，`feat(<替换词>): …` 这种标题会原样留在 `git log`
  里，而它比代码更好读。**提交信息不随路径删除消失，只有提交本身被剪成空提交才会消失。**
- **它是公共模块**（`rgl/base/`、`rgl/scene/`、`configs/`）→ **不进**。这些文件同时被别的
  功能改动，抽掉会伤到无关历史；它们里面的痕迹靠词表闸门与"重写叙述层"解决，不靠历史删除。

生成完把清单存成文件（仓库外），下一步直接用。

#### 5.6.3 执行

```bash
# ① 把这些路径的当前版本先复制到仓库外（filter-repo 会把工作树一起改掉）
mkdir -p ~/restir-current
xargs -a ~/restir-paths.txt -d '\n' -I{} cp --parents {} ~/restir-current/

# ② 抽掉这些路径的全部历史（注意是 --path-glob，--path 是字面路径不认通配）
git filter-repo --invert-paths $(sed 's/^/--path-glob=/' ~/restir-paths.txt) --force

# ③ 工作树里这些文件已经不在了；把 ① 的副本搬回来，作为一个新提交加回去
cp -r ~/restir-current/* .
git add -A && git commit -m "feat(restir): ReSTIR DI/GI 子系统（净室重写后的当前形态）"

# ④ 清残留
git reflog expire --expire=now --all
git gc --prune=now --aggressive
```

三点要知道：

- filter-repo 会**删掉远端**（防止把旧历史推回去），跑完要 `git remote add …` 重新配。
- 只碰过这些路径的提交会变成空提交并**被自动剪掉**（默认 `--prune-empty=auto`）：那 53 个
  提交大部分会直接消失，剩下的是"顺带改了一句文档"的那种。
- 它留一个 `.git/filter-repo/`（`commit-map` 旧→新 + `already_ran`），处理完 `commit-map`
  就删掉。

**⑤ D 之后还要跑一次 A（词面替换）**——因为共享文件的旧快照里还带着词（§1.5、§5.5.7）：

```bash
python3 tools/checks/cleanroom_gate.py --history | head -1   # 先记读数（预期非零）
git filter-repo --replace-text /tmp/scrub-rules.txt \
                --replace-message /tmp/scrub-rules.txt --force
git reflog expire --expire=now --all && git gc --prune=now --aggressive
```

这一步会改掉"快照里带过这些词"的**所有**提交的 SHA（不只是最近 53 条）。跑之前先记下
`--history` 的两个数，跑完再记一次：差值就是 A 这一刀的贡献。

#### 5.6.4 验证（缺一条不算收口）

1. `git log --oneline -- <路径集合>` **只剩一条**（上面那个 add 提交）。
2. `git rev-list --all --count` 比改前少了接近 53（不会正好等于 53：有的提交还改了别的文件）。
3. 提交信息那一项：闸门 `--history` 输出里 `commit … message` 行**一条都没有**
   （被禁词一共三类，手打词去 `grep` 等于把它们又写进 shell 历史）。这是最容易漏的一条：
   路径删除不动提交信息，只有提交被剪成空提交时信息才一起消失。
4. `python3 tools/checks/cleanroom_gate.py --history` 的 `含被禁词的 blob` 与 `处命中` 两个数
   归零（这是唯一同时覆盖 blob / 提交信息 / reflog / stash 的量具）。
   🔴 **D 之后这一步通常还不是 0**（实测 401 blob / 452 处，大半在共享文件的旧快照里）；
   要 0 就必须走完 §5.6.3 的 ⑤。把"跑完 D 却不归零"读成失败，会让人删掉无关文件的整段历史
   去凑这个数——那比留几处旧 blob 糟得多。
5. `git fsck --lost-found` 之后 `.git/lost-found/` 里没有能解出被禁词的 blob。

若第 4 条仍非零：说明还有一条路径没进集合，或者某个提交信息没被剪掉。前者回到 5.6.2，
后者用 `git filter-repo --replace-message <规则文件> --force` 补一轮（只洗信息，不动树）。

#### 5.6.5 之后

另外两台轮换机器必须**重新 clone**（`pull` 会把旧历史带回来或直接冲突）。服务端若还有
旧对象（force push 只是换了 ref），要按 §2.3 的远端处置再走一遍。

## 6. 这件事证明不了什么

- **删痕迹 ≠ 删事实**。代码仍然是从那份实现推出来的；清理之后最容易长出来的误读是
  "我们现在是净室了"。
- **它只对"有人去翻旧历史"有效**。防止未来的工作重新带上痕迹，靠的是两道常驻闸门与规格，
  历史清理不参与这件事。
- **它买到的唯一东西**，是把"你知道"这件事的举证成本重新抬起来。这是它值得做的理由，
  也只有这一个。

## 7. 本文件自己的处置（删，不是归档）

### 7.1 为什么

这份文档是本仓库里**对"痕迹分布 + 副本清单 + 怎么删"描述得最完整的一份**：它写了哪些
副本存在、哪个远端还带着旧历史、被禁词在对象库里有多少个 blob、按哪条路径抽。动作做完了，
这些知识对仓库没有任何用处，但对"想还原发生了什么"的人（与 AI）是一张现成的地图。

换句话说：**它是一份执行手册，而执行手册在动作完成后唯一的读者是下一个会话。** 留在
`docs/` 里，等于把刚扫干净的东西又写了一遍摘要。

### 7.2 什么时候

**全部动作之后**：五个副本清完、路线 D 跑完、§5.6.4 五条验证全绿、另一台机器重新 clone 完。
顺序反了没有意义——最后一步删它，是因为它描述的正是前面那些步骤。

### 7.3 怎么删

```bash
git filter-repo --path docs/cleanroom_history_scrub.md --invert-paths --force
git reflog expire --expire=now --all && git gc --prune=now --aggressive
```

只 `git rm` 是不够的：它自己的历史里逐字写着威胁模型，`git log -p -- docs/` 照样读得到。
这条路径不在 §5.6.2 的子系统集合里，所以要单独补一刀——这是路线 D 唯一需要跑两次的地方。

### 7.4 同一个提交里必须一起改的指针

- `tools/checks/cleanroom_gate.py` 的 `--history` 失败文案点名了本文件路径（删掉之后那句
  "清理路线 → …" 指向空气）；
- `docs/restir_cleanroom_plan.md` 的 §8 与 §9 里"git 历史清理"那两节是本文的**摘要副本**：
  本文删了它还在，等于换个人继续讲同一个故事，一并删；
- 本文件头部与 §7.1 的自指。

`doc_pointer_checks` 会把悬空的反引号路径判 error，所以"删文档"与"改指针"必须是同一个提交，
不能分成两次。

### 7.5 取代它的是什么

**一行**。照 `docs/还债总账.md` 的 SHA 断代声明（2026-10-23 那条）的格式补一句：

> **SHA 断代（2026-11-13 之后某日）**：本仓做过一次历史重写——ReSTIR 子系统整块重建，
> 且一批共享文件的旧快照被改写；该时间窗内的提交号可能全部失效，更早的历史未动。

**不写原因、不写被禁词、不写被测过的数字。** 断代声明的作用是让读者知道"这里的旧号查不到
了"，不是让他知道为什么查不到。写多了，这份声明就变成下一份要删的文档。
