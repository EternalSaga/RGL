> 状态：**调研**（2026-11-13）。本文件回答一个问题：要让"以后任何 AI 在这台机器上跑 git
> 都读不到被禁词"，需要清哪些副本、按什么顺序、怎么验证。**本文不构成执行脚本**；执行前
> 每一节都要按当时的事实重核（提交数、远端、LFS 状态都会变）。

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

## 1. 三条路线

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

### 推荐

**如果历史考古不是刚需 → 路线 C**。理由不是"更安全"这种空话，而是**可验证性**：
C 之后"验证干净"退化成一条命令（`git rev-list --all --count` = 1，且 `.git` 里没有第二个
pack）。B/A 之后你必须相信 `gc`、`reflog expire`、`fsck` 三件事都做对了，而这三件事恰好
是最容易漏的（per-worktree reflog、stash、LFS）。

如果要保历史，退到 A，**不要用 B**——B 既丢历史又不如 C 彻底，是最差的一档。

## 2. 执行清单（以路线 C 为骨架，A/B 的差异单独标）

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
# 三条规则，词面 = tools/checks/cleanroom_gate.py 的 BANNED 列表（本文不重复写出它们，
# 否则这份文档自己会被那道闸门判红——实测过，红得对）。
regex:(?i)<主词>==>REFIMPL
regex:(?i)<桥接前缀>==>REF_
regex:(?i)<网格化采样缩写>==>REFRIS
```

生成规则文件时直接从闸门的 `BANNED` 元组取值拼行，别手打——手打一次大小写写错，重写就漏一类。

- 必须用 `regex:(?i)`：`literal:` 区分大小写，而历史里三种大小写都有。
- 替换词选短、无歧义的中性串（`REFIMPL` / `REF_` / `REFRIS`）。别替换成空串——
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

### 5.5.7 清理前基线（2026-11-13 实测）

```
[cleanroom --history] blob 11735 个（含不可达）/ 提交信息 / reflog / stash；含被禁词的 blob 434 个
[cleanroom --history] 🔴 528 处命中
```

清理后这一行必须变成 `含被禁词的 blob 0 个` + `0 处命中`。这两个数就是"到底删掉了多少"的
读数；只看 `git rev-list --count` 变化是不够的（提交数少了不代表 blob 里没剩）。

## 6. 这件事证明不了什么

- **删痕迹 ≠ 删事实**。代码仍然是从那份实现推出来的；清理之后最容易长出来的误读是
  "我们现在是净室了"。
- **它只对"有人去翻旧历史"有效**。防止未来的工作重新带上痕迹，靠的是两道常驻闸门与规格，
  历史清理不参与这件事。
- **它买到的唯一东西**，是把"你知道"这件事的举证成本重新抬起来。这是它值得做的理由，
  也只有这一个。
