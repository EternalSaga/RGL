# descriptor heap 的逐 draw 绑定成本：set 路径白送的缓存，heap 要自己造

外部实测（2026-12-04，本机 RADV Strix Halo / Mesa 26.3.1；另一个 Vulkan 重放项目的 NVN 路径，
~1180 draw/帧、内部分辨率 1707x960、3 对交错 A/B 各 60 s、预热到无帧等 pipeline）。
本文只谈 heap 相对 set 的成本结构与缓存预留，不涉及该项目的其它实现。

## §1 结论速览

🔴 **heap 不是免费 bindless。** 保守接线（每 draw 重绑两个 heap + 重建索引表 + push data）的
CPU 账可能比 set 路径更贵：set 路径有 bind 复用缓存（多数 draw 绑定与上一 draw 相同 → 整段跳过）
且 push-descriptor 只推变化的写；heap 路径若每 draw 全量重来，省下的描述符集分配抵不过绑定与建表。

| 每帧中位 | heap 侧 | set 侧 | 差 |
|---|---|---|---|
| bind descriptors 段 | 0.97–1.08 ms | 0.27–0.29 ms | **+0.7~0.9 ms**（cmds_ms 同向） |
| push 次数 / draw（计数，不是时间） | 1.17 | 0.25 | heap 每 draw 都推 |
| push 命令本身 | 0.04–0.05 ms/帧 | 0.02 ms/帧 | +0.02~0.03 ms |
| 描述符构建段 | 1.18/1.29/1.23 ms | 1.32/1.34/1.20 ms | 两对省 0.14/0.05，一对没省 |
| sets allocated / draw | 0.00 | 0.04 | heap 确实零 set |

三对同向、两侧 draw 数差 <1% ⟹ 是复现信号不是噪声。但 **fps 无超波动差异**（成对 +2.6% / −3.2% / +1.6%，
符号不一致）：该帧不被这段 CPU 卡住（渲染线程 5–6 ms < 11 ms 帧时间，尾段 GPU 等待主导），
+0.8 ms 被 slack 吸收。⟹ 别拿"描述符写入变少"推"heap 更快"；先知道帧被什么卡住（profiled 跑）。

## §2 成本的真凶：无条件逐 draw 重绑；classic 命令在作废列表里

规范依据：`Vulkan-Docs/chapters/descriptorheaps.adoc` §descriptorheaps-invalidate-sets（约 :750–784）：
heap state 命令与 classic 状态**互作废**，作废列表明确含 `vkCmdBindDescriptorSets`、
`vkCmdPushDescriptorSet*`、descriptor buffer 各命令，**以及 `vkCmdPushConstants`**。
`vkCmdPushDataEXT` 是 heap 章自己的命令，只作废 set 状态、**不**作废 heap bind。

实测项目的归因（别照抄"spec 强制"四个字）：该项目的游戏逐 draw 数据**早已走 push data**，
逼它每 draw 重绑的不是 spec，而是**保守接线**（每 draw 无条件两条 bind + 重建表）；
同一条 command buffer 里辅助/第三方 pass（FSR/DLSS、BC/ASTC unswizzle、write-back diff、
temporal/reactive、ImGui）的 classic push constants 与 set 命令在**它们各自的录制点**作废 bind。
⟹ +0.7~0.9 ms/帧 是"无条件逐 draw 重绑 + 建表"的价钱，set 路径靠 bind 复用缓存免掉了它。

🔴 **条件性负知识**：若一条路径真的逐 draw 发 classic `vkCmdPushConstants`，那它每 draw 重绑
是规范强制，bind-skip 不合法。但逐 draw 数据走 push data 时，**带作废记账的 bind-skip 是合法的**：
一个 dirty 标志，由 CB 里录到的每条 classic set/push-constants 命令置位，bind 后清位；
一串游戏 draw 之间无人作废就跳过重绑。代价是要维护这本账（实测项目删 set 路径时把同款账
`descriptors_disturbed()` 一起删了，将来要省这笔钱得加回来）。更彻底的是让辅助 pass 别再作废：
逐 draw 数据改 push data、或录进自己的 command buffer（本仓库现行 = 帧首 + 图外第三方 pass 后
各绑一次，`DESCRIPTOR_HEAP_SPEC.md` 坑 9）。

## §3 仍然值得造的跳过缓存（bind 记账之外：表与地址）

除 §2 的 bind 记账外，钱还在两处可省：

1. **表内容复用**：本 draw 的索引表 words 与上一 draw 全同（同贴图/采样器/buffer）→ 复用上一份
   表的 device address，跳过 stream 写入；~8 word = 32 B 的 memcmp/hash 比一次 stream 写便宜。
   逐 object 表（`shader_object_组合成本与优化预留.md` 定案）天然适配：同 object 连 draw 地址不变。
2. **push data 只在地址变时发**（与其它 push 内容合并考虑）：地址不变且无其它 push 变化 → 整条省。
3. 🔴 **combined index 拆两级缓存时，命中路径必须重贴本 draw 的 sampler 位**（image slot 低 20 /
   sampler slot 高 12 的打包）：外部项目实测过命中只回 image slot、丢 sampler 位 → 重复贴图一律
   采 sampler 槽 0，persistent 的闪光/aliasing，时有时无但一旦出现就持续。缓存键与缓存值分开想：
   键是 (view, layout)，值只是 image 半；sampler 半每 draw 现算。
4. 表住在 per-recording stream 区域时，地址复用受区域生命周期约束：区域复用前等它自己的 GPU
   提交完成（外部项目的护栏），否则复用的是在飞内存。

## §4 测量卫生（这批 A/B 付过学费的）

- 单对读数不可信：冷帧、场景负载漂移都能造出 ±6% 的假提升；交错 ≥3 对 + 预热到无帧等 pipeline。
- **测量窗口内不要手动玩**：相机/负载被人为改变，整批作废（外部项目第一批 6 run 里 4 run 窗内
  有手柄震动/焦点翻转，draw 数 1,134–1,828/帧 vs 干净批 1,183–1,194/帧）。目视验收另开 shared 跑。
- 波动范围内中位数与均值可以指向相反方向；如实写 "no difference shown"，不挑口径。
- 细粒度日志里**计数与计时可能重名**（外部项目的 "push constants" 既是每 draw 次数又是 ms 段名），
  按名字取值的解析脚本会串；命令路径成本以帧 trace 自己的 cmds_ms 列为准。
- stride 运行时逐类型查（`vkGetPhysicalDeviceDescriptorSizeEXT`）：本机 Mesa 26.3 的 image 描述符
  32 B，旧文档的 64 B 是别的驱动版本——任何硬编码都会在某台机器上静默错位。

## §5 本仓库现状与预留

- 现行：全链路 heap、无逐 draw classic set/push-constants ⟹ 没付 §2 的逐 draw 重绑钱；
  绑定发生在 `Renderer::bindDescriptorHeaps`（帧首 + `fsrTonemapPassPre` 末尾）。
- 预留：若将来图外第三方 pass 增多、或某路径必须逐 draw classic push constants，先按 §2 改数据
  通道（push data）或加作废记账的 bind-skip，再按 §3 造表/地址复用；**裸的** bind-skip 标志
  （不记账谁作废过）在混用 classic 命令的 CB 里不合法。
- 交叉引用：`DESCRIPTOR_HEAP_SPEC.md`（互作废与第三方重绑）、
  `shader_object_组合成本与优化预留.md`（§3.1 说的那张 per-object 表就写在那里）。