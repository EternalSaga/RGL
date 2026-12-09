#!/usr/bin/env python3
"""RPC 端点实机回包对拍（docs/rpc_单源_plan.md 批 3；判据文档 → docs/风格检查规则.md §10.9）。

干什么：起引擎（headless + `diagnostics.rpc`，配置经临时目录注入，**不碰仓库 configs
与 build 副本**，同 tools/smoke.py 的 RGL_CONFIG_DIR 口径），把端点逐个真实请求，对账四件事：

1. `GET /` 的 routes 数组**逐条含序** == `rgl/rpc_schema.lua` 的记录顺序（批 1 的既有行为）；
2. 每端点成功回包的**顶层键集合** == schema `response.fields`（无条件字段必须都在；出现
   声明外的键 = FAIL；条件性字段缺席合法）；
3. `/state` 的 camera/render/graph/pages[0]/capabilities/fsr 与 `/camera` 的 camera **嵌套键
   集合** == 根级 `shapes` 声明；外加反向用例（不带 `yaw_at_frame` 无 `yawPinnedFrame`；
   出厂档 fsr 段 usable=false 时尺寸四键**不得出现**）钉"条件性"确实是条件性。
4. `/decorate` 动态能力探针（能力观测批 4）——跑在**第二个引擎实例**上（启动期
   `diagnostics.picking=true`：highlight 装饰在构造期被 adoptPass 登记成可撤，阳性对照才有得跑；
   出厂档实例里 highlight 根本不在图，两档不能共用一个进程——上面 1-3 各段钉的正是出厂档的
   反向半边，object_id 不得出现在能力段）。判据：键集 == schema；**`del highlight` → 200 且
   done=true、撤后 `add highlight` 也 done=true**（这两格红 = 探针或引擎的运行期图往返坏了，
   是真缺陷，不许把「其实全灭」当预期读数交上来）；diff 与 `/state.capabilities` 交叉对账
   （编译图真的变了、又真的回来了）；`del taa` → 200 + done=false + refusedAt ∈ schema note
   词表且 == not-adopted；出厂档 `add taa` → gate-off；幂等格（add picking 已在场）done=true
   且 diff 全空；反向三条 400（feature 拼错 / 未知键 / 缺 op）。完整矩阵读数不在这里抄——
   量具 = `just decorate-matrix`（输出落 qa/log/ 台账）。

它钉的是**键集与序**，不钉值——值的行为锚另有其人（`tests/test_burst_protocol.cppm` 的文案、
`just regress burst` 与两个截图锚）。为什么值得存在：`response` 段没有运行期消费者，
rules_rpc 面 5/6 只能对"声明自洽 + 文档产物一致"，"schema ↔ 处理函数实际回包"这条缝只有
真发一次请求量得到（面 1 的盲区口径 → §10.7）。改回包字段没同步 schema ⟹ 本脚本红。

能力段对拍（git:docs/archive/能力观测_plan.md 批 1，§6「实机对拍」条）——「能力段报的附件名集合 ==
同一帧编译图的附件名集合」在进程外没有整份第二读数（编译图只活在进程里；这正是批 1 要
补的洞），所以拆成三条**独立发射器**的交叉对账，逐条都是别的代码路径打的字：

* **数量**：启动日志 `RenderGraph: N attachments / M passes compiled` 由编译调用点打印
  （= 编译图自己的读数）⟹ 能力段条数必须恰等于它；
* **名单 + 尺寸**：启动日志逐 RT 行（`scene_hdr (…): WxH slot K` 等，render_graph_rtslot
  装配代码打印）⟹ 每个出现在日志里的 RT 名必须能在能力段找到，且 width/height 逐条相等、
  rtBuilt = true；出厂门关的（ssr/taa/velocity/ao_applied）两侧都必须**不**出现（反向半边）；
* **引用解析**：`/shot attachment=<名>` 走的是 frame_capture 对**编译图**的按名解析 + 对
  **RT 缓存**的 find()——能力段报的每个颜色图属 RT 必须拍得出图（200 = 图里有这个名字
  且缓存里真建了，这就是「rtBuilt 与缓存实际状态一致」的可外推半边），拼错的名字必须 400。

「名单逐条 == 编译图」的**完整**判据（含 swapchain/depth/buffer 档与顺序）在无设备层由
`tests/test_rpc_capabilities.cppm` 钉死（脏窗口用例 = 计划 §6 判据 ①）；本脚本是它的
实机扩面，两侧失效形态不同，不互相替代。

 5. `/graph/catalog|state|resolution` 三个只读面 + S5b-4 的四条 REST 写路由（第三实例，
     出厂档 + rpc）——只读面顶层键集与相关 shapes 嵌套键集对拍；state 段递归不许出现
     implementation 键；`/graph/catalog.residency` 的键集与出厂档两枚事实（taaChain 真 /
     fsrModule 假）。写面用 POST preview 先验算（恒 200、committed 不变），再 PUT state
     （200 + revision+1 + presentPasses 含 taa/taa_commit），同一 body 旧 base → 409（带
     currentRevision），aa=upscale → 422（refusal anchor 取该档真实锚点），PUT/DELETE
     overrides → 200，畸形/嵌套未知键/顶层未知字段 → 400，`POST /graph/edit` → 404 且
     `GET /` 不再列出；四条 write response 的顶层键集与 `rgDiff` / `rgRefusal` /
     `rgSnapshot` / `rgResolutionEntry` 嵌套键集逐一对拍；写操作增量日志无 [error]/VVL。
     写请求跨帧结算（收单 tick → 图 drain → 下个 tick settle）：rpc() 的 130s 足够。

跑法：先 `just build`，然后 `python3 tools/rpc_endpoints_live.py`（要真设备；无设备时引擎
起不来 = 本脚本报错退出，不静默跳过）。退出码 0 = 全部对拍一致；引擎按 `/quit` 干净收尾。
"""

import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "checks"))
from rules_rpc import parse_lua_table  # 同一份 Lua 表解析器，不另造第二套读法

PORT = 8788
BUILD_RGL = ROOT / "build" / "rgl"

# 启动日志逐 RT 行的抽取（render_graph_rtslot.cppm 的 logger->info 文案）。
# 「WxH slot」形态一族：scene_hdr / ao / velocity / ao_applied / ssr / ssr_trace；
# shadow_map 行同形态。ssr_trace 行多一段 "×0.5 渲染网格"，非贪婪到 `): ` 前。
RT_LINE_RE = re.compile(
    r"\[info\] \[render_graph_rtslot\.cppm:\d+\] "
    r"(?P<name>\w+) \([^)]*\): (?P<w>\d+)x(?P<h>\d+) (?:out slot|slot)")
# 编译计数行（main_impl 在 compileRenderGraph 成功后打印 = 编译图自己的读数）。
COMPILED_RE = re.compile(r"RenderGraph: (\d+) attachments / (\d+) passes compiled")
# RT 行名 ≠ 附件名的两条（taa 行一行报 out/hist 两个槽 → taa_out/taa_hist；ssr 行 = apply
# pass 的 RT，附件名是 ssr_applied）：出厂档这两行都不存在，遇到即跳过，别拿行名去能力段
# 查一个本来就不叫那名的附件。要按门开档扩对拍时，在这里补行名 → 附件名的映射再放开。
RT_LINE_SKIP_NAMES = {"taa", "ssr"}
# 出厂默认档（ssr/aa 关、picking 关）不该**生效**的附件名（反向半边；smoke.py 靠同类判据抓门）。
# S4.5a 起它们作为 reserved 常驻占位在 base 里（能出现，但没有任何 pass 引用）。
# ⚠ velocity 不在本表：出厂档的速度场本来就开着（rtgi.denoise_shape / fsr 的 motion），
# 它是活跃附件而不是门关占位（smoke 的「速度场: velocity … ✓」就是它的阳性读数）。
GATED_ABSENT = ("ssr_trace", "ssr_applied", "taa_out", "taa_hist",
                "ao_applied", "object_id")
# /decorate 的 refusedAt 词表在 schema note 里的固定句式（与 rules_rpc 面 7 读同一句；
# 解析不出 = 本脚本的「观察值 ∈ 词表」判据失明，必须报错而不是静默放行）。
VOCAB_NOTE_RE = re.compile(r"固定词表：([a-z][a-z\-]*(?:\s*\|\s*[a-z][a-z\-]*)*)")


def has_key_recursive(node, key: str) -> bool:
    """递归找 JSON 里有没有某个键名（/graph/state 的 state 段不许出现 implementation）。"""
    if isinstance(node, dict):
        return any(k == key or has_key_recursive(v, key) for k, v in node.items())
    if isinstance(node, list):
        return any(has_key_recursive(v, key) for v in node)
    return False


def choice_of(state: dict, slot: str) -> str:
    """语义槽当前 choice（trial 不改 committed，用它核对 aa 仍是 off）。"""
    return next((e.get("choice") for e in state.get("intent", []) if e.get("slot") == slot), "")


def set_choice(state: dict, slot: str, choice: str):
    """改一份期望状态的语义档（不假设槽序；body 是本脚本自己深拷出来的）。"""
    for entry in state.get("intent", []):
        if entry.get("slot") == slot:
            entry["choice"] = choice
            return True
    return False


def set_param(state: dict, slot: str, name: str, number: float) -> bool:
    """给期望状态的语义槽写一个数值参数（整份 state 是深拷，不能改 GET 回来的读数）。"""
    for entry in state.get("intent", []):
        if entry.get("slot") == slot:
            params = entry.setdefault("params", [])
            value = next((p for p in params if p.get("name") == name), None)
            if value is None:
                params.append({"name": name, "number": number})
            else:
                value["number"] = number
            return True
    return False


def param_of(state: dict, slot: str, name: str):
    """读 committed 状态里某槽某参数（未写过 = None）。"""
    for entry in state.get("intent", []):
        if entry.get("slot") == slot:
            return next((p.get("number") for p in entry.get("params", [])
                         if p.get("name") == name), None)
    return None


def patch_lua(path: Path, key: str):
    """把一个布尔键翻成 true（只服务 rpc / headless / picking 这几个已知写法 `key = false,`）。"""
    text = path.read_text(encoding="utf-8")
    old, new = f"{key} = false,", f"{key} = true,"
    assert old in text, f"{path.name} 里没找到 {old!r}（配置形态变了？同步改本脚本）"
    path.write_text(text.replace(old, new, 1), encoding="utf-8")


def launch_engine(cfg: Path, log_path: Path):
    """按给定配置目录起引擎（CWD = build/rgl，同 just run 的口径）。两个实例共用一把尺。"""
    env = dict(os.environ, RGL_CONFIG_DIR=str(cfg))
    log_file = log_path.open("w", encoding="utf-8")
    proc = subprocess.Popen(["./rgl"], cwd=BUILD_RGL, env=env,
                            stdout=log_file, stderr=subprocess.STDOUT)
    return proc, log_file


def wait_port(proc, timeout: float = 60.0) -> bool:
    """等 8788 起来；引擎提前退出（设备缺失 / VVL 报错）= False 报错，不静默等满。"""
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", PORT), timeout=0.5):
                return True
        except OSError:
            if proc.poll() is not None:
                return False
            time.sleep(0.2)
    return False


def make_rpc(failures: list):
    """造 RPC 助手（含取错误回包体的 rpc_reply；check 记进共享 failures 清单）。"""

    def rpc(method, path, body=None):
        req = urllib.request.Request(
            f"http://127.0.0.1:{PORT}{path}", method=method,
            data=None if body is None else json.dumps(body).encode(),
            headers={"Content-Type": "application/json"})
        with urllib.request.urlopen(req, timeout=130) as resp:
            return json.loads(resp.read())

    def rpc_status(method, path, body=None):
        """发一次请求只取 HTTP 状态码（400/404 类失败回包的形状不在本脚本的核对范围）。"""
        req = urllib.request.Request(
            f"http://127.0.0.1:{PORT}{path}", method=method,
            data=None if body is None else json.dumps(body).encode(),
            headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=130) as resp:
                return resp.status
        except urllib.error.HTTPError as exc:
            return exc.code

    def rpc_reply(method, path, body=None):
        """发一次请求取 (状态码, JSON 体)；4xx 的 refusal/currentRevision 也要读。"""
        req = urllib.request.Request(
            f"http://127.0.0.1:{PORT}{path}", method=method,
            data=None if body is None else json.dumps(body).encode(),
            headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=130) as resp:
                return resp.status, json.loads(resp.read())
        except urllib.error.HTTPError as exc:
            return exc.code, json.loads(exc.read())

    def check(name, got, want):
        if got == want:
            brief = (sorted(want) if isinstance(want, (set, list)) and not isinstance(want, str)
                     else want)
            print(f"  OK   {name}: {brief}")
        else:
            failures.append(name)
            print(f"  FAIL {name}\n       实际 = {got}\n       期望 = {want}")

    return rpc, rpc_status, rpc_reply, check


def main() -> int:
    root = parse_lua_table((ROOT / "rgl" / "rpc_schema.lua").read_text(encoding="utf-8"))
    endpoints = root["endpoints"]
    shapes = {s["name"]: {f["name"] for f in s["fields"]} for s in root["shapes"]}
    # 条件性字段单独摘出（rtBuilt 的「该有必有、不该有必无」判据吃这两个集合）。
    cap_att_all = shapes["capabilityAttachment"]
    cap_att_optional = {f["name"] for f in
                        next(s for s in root["shapes"] if s["name"] == "capabilityAttachment")
                        ["fields"] if f.get("optional")}
    cap_att_required = cap_att_all - cap_att_optional
    # capabilityPass 的 entryState 自 S4.5 起也是条件性字段（基础条目缺省），旧版把
    # shapes 全集当必在集合用，于是每条基础 pass 都误报缺键。
    cap_pass_all = shapes["capabilityPass"]
    cap_pass_optional = {f["name"] for f in
                         next(s for s in root["shapes"] if s["name"] == "capabilityPass")
                         ["fields"] if f.get("optional")}
    cap_pass_required = cap_pass_all - cap_pass_optional
    # fsr 段（能力观测批 2）同样分「必在 / conditional」两半（尺寸四键 = usable 才在）。
    fsr_shape = next(s for s in root["shapes"] if s["name"] == "stateFsr")
    fsr_all = {f["name"] for f in fsr_shape["fields"]}
    fsr_optional = {f["name"] for f in fsr_shape["fields"] if f.get("optional")}
    fsr_required = fsr_all - fsr_optional

    def declared(eid: str, only_required: bool):
        e = next(x for x in endpoints if x["id"] == eid)
        return {f["name"] for f in e["response"]["fields"]
                if not (only_required and f.get("optional"))}

    if not (BUILD_RGL / "rgl").exists():
        print("FAIL: build/rgl/rgl 不存在（先 just build）")
        return 2

    failures: list[str] = []
    rpc, rpc_status, rpc_reply, check = make_rpc(failures)

    def check_keys(label, body, eid):
        got = set(body.keys())
        extra = got - declared(eid, False)
        missing = declared(eid, True) - got
        if extra or missing:
            failures.append(label)
            print(f"  FAIL {label}\n       实际 = {sorted(got)}"
                  f"\n       声明全量 = {sorted(declared(eid, False))}"
                  f"\n       多出 = {sorted(extra)} 缺(无条件) = {sorted(missing)}")
        else:
            print(f"  OK   {label}: {sorted(got)}（条件性字段缺席合法）")

    with tempfile.TemporaryDirectory(prefix="rgl_rpc_live_") as tmp:
        cfg = Path(tmp)
        shutil.copytree(ROOT / "configs", cfg, dirs_exist_ok=True)
        patch_lua(cfg / "diagnostics.lua", "rpc")
        patch_lua(cfg / "runtime.lua", "headless")
        log_path = Path(tmp) / "engine.log"
        proc, log_file = launch_engine(cfg, log_path)
        shots = [BUILD_RGL / "screenshots" / "rpcverify_shot.png",
                 BUILD_RGL / "screenshots" / "rpcverify"]
        try:
            if not wait_port(proc):
                print(f"FAIL: 8788 没起来（引擎提前退出 rc={proc.returncode}？设备缺失 / VVL 报错）")
                return 1
            time.sleep(1.5)  # 让帧边界跑几轮

            print("== 1. GET / 路由顺序（批 1 既有行为）==")
            r = rpc("GET", "/")
            check("routes 逐条含序", r["routes"],
                  [f"{e['method']} {e['path']}" for e in endpoints])
            check_keys("GET / 顶层键", r, "routes")
            # S5c 退役反向锚（逐条含序那条自动覆盖，但显式反向一条，免得"名单一起缩了"没人看见）：
            # /pass 不再注册 ⟹ GET / 不列它，POST /pass 走未登记路由 = 404。
            check("反向：routes 不含已退役的 POST /pass", "POST /pass" in r["routes"], False)
            check("反向：POST /pass → 404（特性写面走 PUT /graph/state）",
                  rpc_status("POST", "/pass", {"name": "highlight", "on": True}), 404)

            print("== 2. GET /state ==")
            st = rpc("GET", "/state")
            check_keys("/state 顶层键", st, "state")
            check("/state.camera 键", set(st["camera"].keys()), shapes["camera"])
            check("/state.render 键", set(st["render"].keys()), shapes["stateRender"])
            check("/state.graph 键", set(st["graph"].keys()), shapes["stateGraph"])
            check("/state.pages[0] 键", set(st["pages"][0].keys()), shapes["statePage"])

            print("== 2b. GET /state 能力段（能力观测批 1）==")
            caps = st["capabilities"]
            check("/state.capabilities 键", set(caps.keys()), shapes["stateCapabilities"])
            check("能力段 frame == 顶层 frame（同一次快照）", caps["frame"], st["frame"])
            atts, passes = caps["attachments"], caps["passes"]
            check("附件表非空（空表会让下面每条遍历恒真 = 假绿）", len(atts) > 0, True)
            check("pass 表非空", len(passes) > 0, True)
            # 逐条键集：无条件字段必在、声明外键不得出现；rtBuilt 的「该有必有、不该有必无」
            # 由 kind 档决定（图属 RT 两档才有；swapchain/depth/buffer 没有）。
            # 不符者必须**点名差在哪个键**：只列条目名字的话，读者看到九条全违例也只知道
            # "键集不对"，还得自己去数（同脚本的 /resize 那条早就在报 实际/声明 两个键集了）。
            def key_diff(entries, required, allowed):
                out = []
                for e in entries:
                    ks = set(e.keys())
                    if required <= ks <= allowed and (required is not allowed or ks == allowed):
                        continue
                    out.append(f"{e.get('name', '?')}"
                               f"(缺={sorted(required - ks)}, 多={sorted(ks - allowed)})")
                return out

            check("附件条目键集逐条 == capabilityAttachment",
                  key_diff(atts, cap_att_required, cap_att_all), [])
            want_rt = {"offscreen", "depthOffscreen"}
            rt_built_kinds = [(a["name"], a["kind"], "rtBuilt" in a)
                              for a in atts if ("rtBuilt" in a) != (a["kind"] in want_rt)]
            check("rtBuilt 出现与否逐条 == kind 档", rt_built_kinds, [])
            check("附件名互不重复", len({a["name"] for a in atts}), len(atts))
            check("pass 条目键集逐条 == capabilityPass（entryState 条件性）",
                  key_diff(passes, cap_pass_required, cap_pass_all), [])
            check("pass order 逐条 == 下标（执行序 = 编译产物序）",
                  [p["order"] for p in passes], list(range(len(passes))))
            cap_pass_names = [p["name"] for p in passes]
            check("pass 名互不重复", len(set(cap_pass_names)), len(passes))
            # 稳态：图属 RT 每帧 ensure ⟹ rtBuilt 全 true（false 半边 = 单测，进程外造不出）。
            # ⚠ 只问图属 RT 两档——swapchain/depth/buffer 本来就没有 rtBuilt 键（上面那条
            # 「出现与否 == kind 档」管它们），把它们算进来会把「没有该字段」读成「没建」。
            check("稳态 rtBuilt 全 true（与 RT 缓存实际状态一致）",
                  [a["name"] for a in atts
                   if a["kind"] in want_rt and a.get("rtBuilt") is not True], [])
            # 反向半边：出厂关的门不得**生效**（有 pass 在用这些附件）。S4.5a 起这些附件
            # 作为 reserved 常驻占位出现在 base 里（能力段 reserved=true、没有任何 pass 引用），
            # 所以「不出现」这条旧判据已过期；改成「只能以 reserved 占位出现」，防止
            # 「门关却真的落了 pass / 附件变成活跃」这类真回归被常驻占位掩盖。
            att_by_name = {a["name"]: a for a in atts}
            check("出厂档门关附件只能以 reserved 占位出现（ssr/taa/ao_applied/object_id）",
                  sorted(n for n in GATED_ABSENT
                         if n in cap_pass_names
                         or (n in att_by_name and att_by_name[n].get("reserved") is not True)), [])
            # 与 graph 段的一致性（**不是**来源核对：两者在稳态相等是事实，来源判据 = 单测
            # 脏窗口用例；这条抓的是「能力段整个读错了图 / 读了空图」这类粗失效）。
            check("能力段 pass 名集合 == graph.presentPasses（稳态一致性）",
                  set(cap_pass_names), set(st["graph"]["presentPasses"]))

            print("== 2c. GET /state FSR 段（能力观测批 2）==")
            # 本脚本跑**出厂档**（aa 关）⟹ 这里钉的是反向半边：usable/gateOpen/时域/抖动
            # 全 false、conditional 的尺寸四键**不得出现**（出现 = 门关不拢 / schema 与
            # 处理函数一起自洽地漂了）。正向半边（aa=fsr 档 usable=true 且尺寸四键必在）的
            # 实机消费者 = `just smoke --aa fsr`（判据本体在 tools/smoke.py 的 fsr 段）。
            fsrSec = st["fsr"]
            check("/state.fsr 键（出厂档 usable=false ⟹ 尺寸四键缺席合法）",
                  set(fsrSec.keys()), fsr_required)
            check("出厂档 fsr 门关（gateOpen/usable/temporalEffective/jitterWired 全 false）",
                  [fsrSec["gateOpen"], fsrSec["usable"],
                   fsrSec["temporalEffective"], fsrSec["jitterWired"]],
                  [False, False, False, False])
            check("出厂档 jitterPhase == 0", fsrSec["jitterPhase"], 0)
            check("temporalConfig 是布尔（申报侧回显配置键，值随 configs/runtime.lua 不钉死）",
                  isinstance(fsrSec["temporalConfig"], bool), True)
            # 跨字段不变量（与档位无关）：生效侧三枚都蕴含 usable——「FSR 没跑却在按时域/
            # 抖动」的回包是拼装错位，出厂档恰好全 false 时它们恒真，所以这两条要写成
            # **蕴含式**而不是常量比对（门开档由 smoke 判据吃，这里兜形状错）。
            check("蕴含式：temporalEffective ⟹ usable",
                  (not fsrSec["temporalEffective"]) or fsrSec["usable"], True)
            check("蕴含式：jitterWired ⟹ usable",
                  (not fsrSec["jitterWired"]) or fsrSec["usable"], True)

            print("== 3. POST /camera ==")
            cam = rpc("POST", "/camera", {"fovDegrees": 60.0})
            check_keys("/camera 顶层键", cam, "camera")
            check("/camera.camera 键", set(cam["camera"].keys()), shapes["camera"])
            check("反向：不带 yaw_at_frame 时无 yawPinnedFrame", "yawPinnedFrame" in cam, False)

            print("== 4. POST /param ==")
            label = value = None
            for page in st["pages"]:
                for ent in page["entries"]:
                    if ent.get("kind") == "slider":
                        label, value = ent["label"], ent["value"]
                        break
                if label:
                    break
            check_keys("/param 顶层键", rpc("POST", "/param", {"label": label, "value": value}),
                       "param")

            print("== 5. POST /shot ==")
            sh = rpc("POST", "/shot", {"file": "screenshots/rpcverify_shot.png"})
            check_keys("/shot 顶层键", sh, "shot")

            # ── 500 的口径（批 3，用户选 (a)：保留一个诚实的失败码，本通道不诊断）──
            # 三条一起才钉住：① 裸文件名必须能写（**回归锚**：给 create_directories 的 ec 加判据
            #    之后，裸文件名没有父目录段 → ec=Invalid argument → 全部截图变 500，实测被这条抓到）
            # ② 写不进去必须回 500（不是 200「成功但没文件」，也不是 400 怪客户端）
            # ③ 失败之后端点必须还能用（否则又回到「一次拼错打死 /shot」那个缺陷）
            check("裸文件名（无目录段）能写 —— 回归锚",
                  rpc_status("POST", "/shot", {"file": "rpcverify_bare.png"}), 200)
            check("写不进的路径 → 500（诚实失败码，不假装成功）",
                  rpc_status("POST", "/shot", {"file": "/etc/rgl_rpcverify_nope/x.png"}), 500)
            check("500 之后 /shot 仍可用（端点没被打死）",
                  rpc_status("POST", "/shot", {"file": "rpcverify_bare2.png"}), 200)
            for junk in ("rpcverify_bare.png", "rpcverify_bare2.png"):
                (BUILD_RGL / junk).unlink(missing_ok=True)

            print("== 5b. POST /shot 逐附件回读（能力段名单 × RT 缓存交叉对账）==")
            # /shot 的 attachment 解析吃的是 frame_capture 持有的**编译图** + RT 缓存 find()
            # ⟹ 200 = 「图里有这个名字」且「缓存里真建了这张」，与能力段的 rtBuilt=true 是
            # 两条独立代码路径读同一份事实。反向：图里没有的名字必须被拒 ⟹ **404**（批 3：点名的东西
            # 不存在 = 引用解析失败，与未知路由同族；以前是 400，把能力事实混进了请求错误）。
            (BUILD_RGL / "screenshots" / "rpcverify").mkdir(parents=True, exist_ok=True)
            for a in atts:
                if a["kind"] != "offscreen":
                    continue  # swapchain/depth/buffer 不占 RT 缓存；depthOffscreen 深度面回读不在本条判据覆盖范围
                got = rpc_status("POST", "/shot",
                                 {"attachment": a["name"],
                                  "file": f"screenshots/rpcverify/cap_{a['name']}.png"})
                check(f"/shot attachment={a['name']}（rtBuilt=true 的图属 RT 必须拍得出）",
                      got, 200)
            # 点名的附件不在编译图里 ⟹ **404**（批 3：原来是 400）。分类口径 = 请求写得完全合法、
            # 只是它点名的东西不存在，与未知路由同族；400 留给「参数不合协议」（如 gbuf 越界）。
            # 🔴 这条同时是「端点没被打死」的判据：404 必须**当帧**回来，若退化成 504 超时
            #    （= 回读请求悬挂），说明批 3 之前那个「一次拼错打死 /shot」的缺陷回来了。
            check("反向：/shot attachment=zzz_not_in_graph → 404（不是 400，也不是 504 悬挂）",
                  rpc_status("POST", "/shot",
                             {"attachment": "zzz_not_in_graph",
                              "file": "screenshots/rpcverify/cap_zzz.png"}), 404)

            print("== 5c. POST /readback（同帧原始回读）==")
            # 输出目录在 `screenshots/rpcverify` 下：脚本末尾会整棵删掉，18MB 的 raw 产物
            # **不留在仓库里**。三组路径都要求真实存在——「200 但没写盘」是端点最坏的
            # 静默失败形态（回包说成功，文件没有）。
            (BUILD_RGL / "screenshots" / "rpcverify" / "readback").mkdir(
                parents=True, exist_ok=True)
            rb = rpc("POST", "/readback", {"dir": "screenshots/rpcverify/readback"})
            check_keys("/readback 顶层键", rb, "readback")
            rb_files = [Path(p) for p in rb["files"]]
            rb_pngs = [Path(p) for p in rb["pngs"]]
            rb_manifest = Path(rb["manifest"])
            rb_man = json.loads(rb_manifest.read_text(encoding="utf-8")) \
                if rb_manifest.is_file() else {}
            rb_names = [a.get("name") for a in rb_man.get("attachments", [])]
            # 名单口径 = 固定三项（debug 附件只有在请求里点名时才追加在末尾）。
            # 判据钉三条：① 前三项的名字与下标恒定（消费方按它定位字节，漂一位就是静默读错
            # 附件）；② 追加项只准出现在末尾；③ files / pngs / manifest 三者长度一致。
            # 本脚本不发 attachments ⟹ 必须恰好 3 条，多一条就是名单漂了。
            check("/readback files/pngs/manifest 长度一致且工厂图恰好 3 项",
                  [len(rb_files), len(rb_pngs), len(rb_names)], [3, 3, 3])
            check("/readback 前三项名字与顺序恒定",
                  rb_names[:3], ["ao", "gbuffer_position", "gbuffer_normal"])
            check("/readback 固定三项之后没有未请求的追加项", rb_names[3:], [])
            check("/readback files 每条路径都存在",
                  [p.is_file() for p in rb_files], [True] * len(rb_files))
            check("/readback pngs 每条路径都存在",
                  [p.is_file() for p in rb_pngs], [True] * len(rb_pngs))
            # 反向：缺 dir / 空串都必须是 400（不是 500，也不是挂死）。
            check("反向：/readback 缺 dir → 400",
                  rpc_status("POST", "/readback", {}), 400)
            check("反向：/readback dir 空串 → 400",
                  rpc_status("POST", "/readback", {"dir": ""}), 400)
            # ── `attachments`（P0 debug 读回，docs/denoiser_completion_plan.md §2）：
            # 名单只能**追加在末尾**，所以工厂配置下这三条的期望是「前三项恒定 + 点名项在后」；
            # 白名单管的是「落盘侧认不认识这枚附件的数据语义」，工厂图里没有那六枚 RTGI 附件
            # ⟹ 白名单**内**的名字在这里给 404（点名的东西不存在，与 /shot 同口径），
            # 白名单**外**的给 400（请求本身不合协议）。404 与 400 的这条分界就是本段判据。
            check("反向：/readback attachments 不是数组 → 400（不是 500 抛出）",
                  rpc_status("POST", "/readback",
                             {"dir": "screenshots/rpcverify/readback",
                              "attachments": "rtgi_fixed"}), 400)
            check("反向：/readback attachments 元素不是字符串 → 400",
                  rpc_status("POST", "/readback",
                             {"dir": "screenshots/rpcverify/readback",
                              "attachments": [3]}), 400)
            check("反向：/readback attachments 白名单外 → 400（不是 404：落盘侧不认识这个名字）",
                  rpc_status("POST", "/readback",
                             {"dir": "screenshots/rpcverify/readback",
                              "attachments": ["swapchain"]}), 400)
            # 正向：工厂图（rtgi.realtime=true）里**真有** `rtgi_fixed` ⟹ 200，且它追加在
            # 末尾、带 pngViz 段、半分辨率。这条是整条 debug 通路的实机锚（.bin/PNG/manifest
            # 三件都在场才叫通）。
            rb_fx = rpc("POST", "/readback",
                        {"dir": "screenshots/rpcverify/readback",
                         "attachments": ["rtgi_fixed"]})
            fx_man = json.loads(Path(rb_fx["manifest"]).read_text(encoding="utf-8"))
            fx_atts = fx_man.get("attachments", [])
            check("正向：/readback attachments=[rtgi_fixed] 追加在末尾（前三项恒定）",
                  [a.get("name") for a in fx_atts],
                  ["ao", "gbuffer_position", "gbuffer_normal", "rtgi_fixed"])
            fx = fx_atts[-1] if fx_atts else {}
            check("正向：追加项自带 pngViz 映射段（尺度 + 裁顶底计数，不许静默裁）",
                  sorted(k for k in fx.get("pngViz", {})),
                  sorted(["alphaDrawn", "finitePixels", "maxValue", "minValue",
                          "nonFiniteColor", "pixelsNegative", "pixelsNonFinite",
                          "pixelsSaturated", "rule", "scale", "top"]))
            # ⚠ manifest 的 `file`/`png` 存的是**文件名**（相对 manifest 所在目录），不是绝对
            # 路径（绝对路径在回包的 files/pngs 里）——拿它直接 is_file() 会因 CWD 不同而假红。
            rb_dir = Path(rb_fx["manifest"]).parent
            pos = fx_atts[1] if len(fx_atts) > 1 else {}
            # 逐项拼成**字符串**清单：check() 的打印会把 want 排序，混合 int/str 会抛 TypeError
            # （本脚本第一版就在这条上崩过一次，崩在中途 = 后面的端点一条没测）。
            check("正向：追加项 = 半分辨率 rgba16_sfloat 且 .bin/PNG 都真在场",
                  [str(fx.get("format")), str(fx.get("width")), str(fx.get("height")),
                   str((rb_dir / fx.get("file", "")).is_file()),
                   str((rb_dir / fx.get("png", "")).is_file())],
                  ["rgba16_sfloat", str((pos.get("width") or 0) // 2),
                   str((pos.get("height") or 0) // 2), "True", "True"])
            # 反向：白名单**内**但工厂图里**没有**的那枚 = 404（点名的东西不存在，与 /shot
            # 同口径）；这条与上面那条 400 一起把「白名单管语义、图管能力」的分界钉住。
            # S4.5a 后 rtgi_denoise_radiance 等 RTGI 附件在出厂图里已常驻（reserved），
            # 于是只有 rtgi_signal 仍是真正缺席的那枚——拿旧名字会拿到 200（假红）。
            check("反向：/readback attachments 点名图里没有的白名单附件 → 404（能力事实）",
                  rpc_status("POST", "/readback",
                             {"dir": "screenshots/rpcverify/readback",
                              "attachments": ["rtgi_signal"]}), 404)
            rb_opt = rpc("POST", "/readback",
                         {"dir": "screenshots/rpcverify/readback", "attachments": []})
            rb_opt_names = [a.get("name") for a in
                            json.loads(Path(rb_opt["manifest"]).read_text(encoding="utf-8"))
                            .get("attachments", [])]
            check("attachments=[] 与不传该字段同解（产物一字不差）",
                  rb_opt_names, rb_names)
            check("反向后 /readback 仍可用（端点没被一次参数错误打死）",
                  rpc_status("POST", "/readback",
                             {"dir": "screenshots/rpcverify/readback"}), 200)

            print("== 6. POST /shotburst ==")
            (BUILD_RGL / "screenshots" / "rpcverify").mkdir(parents=True, exist_ok=True)
            bu = rpc("POST", "/shotburst", {"n": 3, "dir": "screenshots/rpcverify"})
            check_keys("/shotburst 顶层键", bu, "shotburst")
            # 批 3 删掉了 /shotburst 的静态白名单 oneOf = {swapchain, taa_out}（能力伪装成协议）。
            # 删了之后必须与 /shot **同一口径**：点名的东西不存在 → 404，而不是 400 也不是挂死。
            check("反向：/shotburst attachment=zzz_not_in_graph → 404（与 /shot 同口径）",
                  rpc_status("POST", "/shotburst",
                             {"n": 1, "dir": "screenshots/rpcverify",
                              "attachment": "zzz_not_in_graph"}), 404)
            check("反向后 /shotburst 仍可用（端点没被一次拼错打死）",
                  rpc_status("POST", "/shotburst", {"n": 1, "dir": "screenshots/rpcverify"}), 200)

            print("== 7. POST /resize ==")
            rz = rpc("POST", "/resize", {"width": 900, "height": 640})
            check_keys("/resize 顶层键", rz, "resize")

            # /pass 两分支段已随 S5c 退役删除；它的 404 反向检查在第 1 段（GET / 之后）。
            # 特性写面统一走 PUT /graph/state（第 11 段实机验证）。

            print("== 8. POST /quit ==")
            qt = rpc("POST", "/quit", {})
            check_keys("/quit 顶层键", qt, "quit")
        finally:
            try:
                proc.wait(timeout=20)
                print(f"引擎按 /quit 干净退出（rc={proc.returncode}）")
            except subprocess.TimeoutExpired:
                proc.kill()
                print("⚠ /quit 后 20s 没退，已 kill")
                failures.append("quit 未干净退出")
            log_file.close()
            for s in shots:  # 清掉本次实验的产物（不留在 screenshots/ 里冒充基线）
                if s.is_file():
                    s.unlink()
                elif s.is_dir():
                    shutil.rmtree(s, ignore_errors=True)

        print("== 9. 能力段 × 启动日志（编译图自己的读数）==")
        engine_log = log_path.read_text(encoding="utf-8", errors="replace")
        m = COMPILED_RE.search(engine_log)
        if not m:
            failures.append("编译计数日志")
            print("  FAIL: 启动日志里没有 'RenderGraph: N attachments / M passes compiled'"
                  "（文案变了？能力段数量对拍失去对账伙伴，本条必须红）")
        else:
            n_att, n_pass = int(m.group(1)), int(m.group(2))
            check("能力段附件数 == 编译图 attachments 数", len(caps["attachments"]), n_att)
            check("能力段 pass 数 == 编译图 passes 数", len(caps["passes"]), n_pass)
        # 逐 RT 行：日志里出现的每个 (名, W, H) 必须能在能力段找到同尺寸条目且 rtBuilt=true。
        rt_lines = [lm for lm in RT_LINE_RE.finditer(engine_log)
                    if lm.group("name") not in RT_LINE_SKIP_NAMES]
        check("启动日志有逐 RT 行（空会让下面每条恒真）", len(rt_lines) > 0, True)
        by_name = {a["name"]: a for a in caps["attachments"]}
        for lm in rt_lines:
            name, w, h = lm.group("name"), int(lm.group("w")), int(lm.group("h"))
            entry = by_name.get(name)
            if entry is None:
                failures.append(f"RT 行 {name}")
                print(f"  FAIL RT 行 {name} 在能力段找不到同名附件（日志建了、图里报没有？）")
                continue
            check(f"RT 行 {name} 尺寸 == 能力段 {w}x{h}",
                  (entry["width"], entry["height"]), (w, h))
            check(f"RT 行 {name} ⟹ 能力段 rtBuilt true", entry.get("rtBuilt"), True)
        # 反向半边：S4.5a 起门关的附件作为 reserved 常驻占位在启动期就建好，日志里出现
        # ssr_trace / velocity / ao_applied 那些 RT 行是**预期**的。真正要拦的是「这些图
        # 被当成活跃特性落进图」——能力段必须把它们标成 reserved（上面那条已核对门关
        # 附件不能进 pass 名单）。这里再钉日志里的门关 RT 名都能在能力段找到且标 reserved。
        logged_names = {lm.group("name") for lm in rt_lines}
        gated_rt = sorted(n for n in ("ssr", "ssr_trace", "taa", "ao_applied")
                          if n in logged_names)
        check("出厂档门关 RT 行的附件都在能力段标 reserved（S4.5a 常驻占位）",
              sorted(n for n in gated_rt
                     if n not in RT_LINE_SKIP_NAMES
                     and by_name.get(n, {}).get("reserved") is not True), [])

    # ── 11. /decorate 探针（能力观测批 4，第二实例 picking=true）───────────────────────
    # 阳性对照为什么必须真成：如果矩阵每一格都注定失败，这个探针就是恒等函数——永远正确、
    # 永远测不出东西，且无法把「引擎做不到」与「探针自己坏了」区分开。del/add highlight 这
    # 一对就是把它从恒等函数里拉出来的那格（依据：highlight 装饰在构造期走 adoptPass 登记成
    # 可撤，运行期插回的路径也存在——A→B→A′ 往返判据靠它）。这两格红 = 停下查，别收账。
    print("== 10. POST /decorate（第二实例：diagnostics.picking=true）==")
    deco_ep = next(x for x in endpoints if x["id"] == "decorate")
    refused_note = next(str(f.get("note") or "") for f in deco_ep["response"]["fields"]
                        if f.get("name") == "refusedAt")
    vm = VOCAB_NOTE_RE.search(refused_note)
    vocab = {x.strip() for x in vm.group(1).split("|")} if vm else set()
    # 只钉「解析非空」（词表内容 ↔ C++ 常量的三方对账 = rules_rpc 面 7，本脚本不抄第二份名单）
    check("schema note 的 refusedAt 词表解析非空（空 = 本段对拍失明）", len(vocab) > 0, True)
    with tempfile.TemporaryDirectory(prefix="rgl_rpc_live_decorate_") as tmp2:
        cfg2 = Path(tmp2)
        shutil.copytree(ROOT / "configs", cfg2, dirs_exist_ok=True)
        patch_lua(cfg2 / "diagnostics.lua", "rpc")
        patch_lua(cfg2 / "diagnostics.lua", "picking")
        patch_lua(cfg2 / "runtime.lua", "headless")
        log2_path = Path(tmp2) / "engine2.log"
        proc2, log2_file = launch_engine(cfg2, log2_path)
        try:
            if not wait_port(proc2):
                failures.append("decorate 实例启动")
                print(f"  FAIL: 第二实例没起来（rc={proc2.returncode}）")
            else:
                time.sleep(1.5)
                d_del = rpc("POST", "/decorate", {"feature": "highlight", "op": "del"})
                check_keys("/decorate del highlight 顶层键", d_del, "decorate")
                check("/decorate.diff 键集 == decorateDiff",
                      set(d_del["diff"].keys()), shapes["decorateDiff"])
                check("阳性对照：del highlight → done=true（探针的往返能力是读数的标尺）",
                      d_del.get("done"), True)
                check("del highlight 无 refusedAt（成功没有失败环节可报）",
                      "refusedAt" in d_del, False)
                check("del highlight diff.disappearedPasses == [highlight]",
                      d_del["diff"]["disappearedPasses"], ["highlight"])
                check("del highlight diff 无附件消失（附件不跟 pass 撤 = append-only 的观测面）",
                      d_del["diff"]["disappearedAttachments"], [])
                st_after_del = rpc("GET", "/state")
                check("del 后 /state.capabilities 里 highlight 消失（编译图真的变了）",
                      "highlight" in [p["name"] for p in st_after_del["capabilities"]["passes"]],
                      False)
                d_add = rpc("POST", "/decorate", {"feature": "highlight", "op": "add"})
                check("阳性对照：撤后 add highlight → done=true（运行期插回的路径活着）",
                      d_add.get("done"), True)
                check("add highlight diff.appearedPasses == [highlight]",
                      d_add["diff"]["appearedPasses"], ["highlight"])
                st_after_add = rpc("GET", "/state")
                check("add 后 /state.capabilities 里 highlight 回来了（往返复原）",
                      "highlight" in [p["name"] for p in st_after_add["capabilities"]["passes"]],
                      True)
                d_taa = rpc("POST", "/decorate", {"feature": "taa", "op": "del"})
                check("del taa → done=false（四个 *Decorated 全不在册）", d_taa.get("done"), False)
                check("del taa 的 refusedAt 在词表内", d_taa.get("refusedAt") in vocab, True)
                check("del taa 的 refusedAt == not-adopted（档位归因不许塌）",
                      d_taa.get("refusedAt"), "not-adopted")
                check_keys("/decorate del taa 顶层键（失败格 refusedAt 必在）", d_taa, "decorate")
                a_taa = rpc("POST", "/decorate", {"feature": "taa", "op": "add"})
                check("出厂档 add taa → gate-off（门是创建期量；读数点名门）",
                      a_taa.get("refusedAt"), "gate-off")
                check("gate-off 的 reason 带「没实现 ≠ 做不到」这句（读数不许被读成架构定论）",
                      "没实现" in str(a_taa.get("reason", "")), True)
                a_pick = rpc("POST", "/decorate", {"feature": "picking", "op": "add"})
                check("幂等格：add picking（已在场）→ done=true", a_pick.get("done"), True)
                check("幂等格 diff 全空（没改图就是没改图，不是缺数据）",
                      {k: v for k, v in a_pick["diff"].items() if v}, {})
                check("反向：feature 拼错 → 400（oneOf 是协议）",
                      rpc_status("POST", "/decorate", {"feature": "zzz", "op": "add"}), 400)
                check("反向：op 拼错 → 400",
                      rpc_status("POST", "/decorate", {"feature": "highlight", "op": "zap"}), 400)
                check("反向：缺 op → 400",
                      rpc_status("POST", "/decorate", {"feature": "highlight"}), 400)
                check("反向：未知键 → 400",
                      rpc_status("POST", "/decorate",
                                 {"feature": "highlight", "op": "del", "x": 1}), 400)
                rpc("POST", "/quit", {})
        finally:
            try:
                proc2.wait(timeout=20)
                print(f"第二实例按 /quit 干净退出（rc={proc2.returncode}）")
            except subprocess.TimeoutExpired:
                proc2.kill()
                print("⚠ 第二实例 /quit 后 20s 没退，已 kill")
                failures.append("decorate 实例 quit 未干净退出")
            log2_file.close()

    # ── 11. /graph/* 只读面 + REST 写路由（S5b-4，第三实例：出厂档 + rpc）─────────────
    # 为什么单独起实例：第二实例被 /decorate 的图改写动过运行期图（/pass 已退役，第一实例
    # 现在是干净的出厂档），而本段要钉的是**出厂档**的目录/意图/解析基线
    # （aa=off、provenance 全有主）。
    # REST 写请求是跨帧结算（收单 tick → 图 drain → 下个 tick settle），rpc() 的 130s
    # 超时足够；不要在这里另加短超时，那会把「结算延迟」误报成超时。
    print("== 11. /graph/* 只读面 + REST 写路由（S5b-4 出厂档）==")
    with tempfile.TemporaryDirectory(prefix="rgl_rpc_live_graph_") as tmp3:
        cfg3 = Path(tmp3)
        shutil.copytree(ROOT / "configs", cfg3, dirs_exist_ok=True)
        patch_lua(cfg3 / "diagnostics.lua", "rpc")
        patch_lua(cfg3 / "runtime.lua", "headless")
        log3_path = Path(tmp3) / "engine3.log"
        proc3, log3_file = launch_engine(cfg3, log3_path)
        try:
            if not wait_port(proc3):
                failures.append("graph 实例启动")
                print(f"  FAIL: 第三实例没起来（rc={proc3.returncode}）")
            else:
                time.sleep(1.5)
                cat = rpc("GET", "/graph/catalog")
                check_keys("GET /graph/catalog 顶层键", cat, "graphCatalog")
                check("/graph/catalog.basePasses 非空", len(cat["basePasses"]) > 0, True)
                check("/graph/catalog.intentSlots 条数", len(cat["intentSlots"]), 6)
                check("/graph/catalog.intentSlots[0] 键", set(cat["intentSlots"][0].keys()),
                      shapes["rgCatalogIntent"])
                check("/graph/catalog.capabilities[0] 键", set(cat["capabilities"][0].keys()),
                      shapes["rgCapability"])
                # S5b 第一刀：residency 是启动那一次装配带出的正式快照（不是现算的假快照）。
                # 出厂档 taaChain 由装配层给真、fsrModule 要等 Renderer 装配完才知道（aa=off
                # ⟹ 未构造 FSR），这两格红说明 seed 没带全或应用侧补点没接线。
                check("/graph/catalog.residency[0] 键", set(cat["residency"][0].keys()),
                      shapes["rgResidency"])
                residency_by_key = {e["key"]: e["available"] for e in cat["residency"]}
                check("出厂档 residency 非空（空表会让下面两条恒真）",
                      len(residency_by_key) > 0, True)
                check("出厂档 residency.taaChain == true（装配层给的常驻快照）",
                      residency_by_key.get("taaChain"), True)
                check("出厂档 residency.fsrModule == false（应用事实：aa=off 未构造 FSR）",
                      residency_by_key.get("fsrModule"), False)

                stg = rpc("GET", "/graph/state")
                check_keys("GET /graph/state 顶层键", stg, "graphState")
                check("/graph/state.state 键", set(stg["state"].keys()), shapes["rgState"])
                check("/graph/state.snapshot 键", set(stg["snapshot"].keys()),
                      shapes["rgSnapshot"])
                # S5b 第一刀：快照两枚图摘要必须是现算的 16 位十六进制，不能是空串/占位。
                for hash_key in ("activeGraphHash", "attachmentTableHash"):
                    got_hash = stg["snapshot"].get(hash_key, "")
                    check(f"/graph/state.snapshot.{hash_key} 非空且 16 位十六进制",
                          re.fullmatch(r"[0-9a-f]{16}", got_hash) is not None, True)
                check("/graph/state.state 段无 implementation 键（实现名只在 resolution）",
                      has_key_recursive(stg["state"], "implementation"), False)

                res = rpc("GET", "/graph/resolution")
                check_keys("GET /graph/resolution 顶层键", res, "graphResolution")
                check("/graph/resolution.resolutions[0] 键",
                      set(res["resolutions"][0].keys()), shapes["rgResolutionEntry"])
                check("/graph/resolution.provenance 键",
                      set(res["provenance"].keys()), shapes["rgProvenance"])
                aa_res = next((e for e in res["resolutions"] if e["intentSlot"] == "aa"), {})
                check("/graph/resolution aa 实现", aa_res.get("implementation"), "aa.off")
                check("/graph/resolution aa 状态", aa_res.get("status"), "resolved")
                check("/graph/resolution provenance.unknownCount == 0",
                      res["provenance"]["unknownCount"], 0)


                print("  -- REST 写路由（PUT state / preview / overrides）--")
                req_fields = {e["id"]: {f["name"] for f in e.get("request", {}).get("fields", [])}
                              for e in endpoints}
                check("PUT /graph/state 请求字段 = schema", req_fields.get("graphStatePut"),
                      {"state", "overrides", "baseRevision"})
                check("preview 请求字段 = schema", req_fields.get("graphStatePreview"),
                      {"state", "overrides", "baseRevision"})
                check("PUT overrides 请求字段 = schema", req_fields.get("graphOverridesPut"),
                      {"overrides", "baseRevision"})
                check("DELETE overrides 请求字段 = schema", req_fields.get("graphOverridesDelete"),
                      {"baseRevision"})

                base = stg["snapshot"]["revision"]
                desired = json.loads(json.dumps(stg["state"]))  # 深拷：不能改 GET 回来的读数
                check("构造期望状态：aa=off → aa", set_choice(desired, "aa", "aa"), True)
                preview_body = {"state": desired}
                p_status, preview = rpc_reply("POST", "/graph/state/preview", preview_body)
                check("POST /graph/state/preview → 200（恒 200）", p_status, 200)
                check_keys("POST preview 顶层键", preview, "graphStatePreview")
                check("preview ok=true", preview["ok"], True)
                check("preview executable=true", preview["executable"], True)
                check("preview committed=false（查询不改 committed）", preview["committed"], False)
                check("preview diff 键 = rgDiff", set(preview["diff"].keys()), shapes["rgDiff"])
                check("preview diff.appearedPasses 含 taa",
                      "taa" in preview["diff"]["appearedPasses"], True)
                check("preview 后 committed aa 仍 off",
                      choice_of(rpc("GET", "/graph/state")["state"], "aa"), "off")
                check("preview 后 revision 仍为 base",
                      rpc("GET", "/graph/state")["snapshot"]["revision"], base)

                # 从这里起记增量日志，下面核「PUT/preview/拒绝」不得新增错误。
                log_mark = len(log3_path.read_text(encoding="utf-8", errors="replace")) \
                    if log3_path.exists() else 0
                put_body = {"state": desired, "baseRevision": base}
                put_status, put = rpc_reply("PUT", "/graph/state", put_body)
                check("PUT /graph/state → 200", put_status, 200)
                check_keys("PUT /graph/state 顶层键", put, "graphStatePut")
                check("PUT state ok=true", put["ok"], True)
                check("PUT state committed=true", put["committed"], True)
                check("PUT state revision = base+1", put["snapshot"]["revision"], base + 1)
                check("PUT state diff.activeGraphHash 变了",
                      put["diff"]["activeGraphHashAfter"] != put["diff"]["activeGraphHashBefore"],
                      True)
                present = rpc("GET", "/state")["graph"]["presentPasses"]
                check("PUT 后 presentPasses 含 taa", "taa" in present, True)
                check("PUT 后 presentPasses 含 taa_commit", "taa_commit" in present, True)
                stg_aa = rpc("GET", "/graph/state")
                check("PUT 后 aa=aa", choice_of(stg_aa["state"], "aa"), "aa")
                aa_row = next((r for r in rpc("GET", "/graph/resolution")["resolutions"]
                               if r["intentSlot"] == "aa"), {})
                check("PUT 后 aa=aa.taa", aa_row.get("implementation"), "aa.taa")

                stale_status, stale = rpc_reply("PUT", "/graph/state", put_body)
                check("同一 body + 旧 base → 409", stale_status, 409)
                check("409 body 带 currentRevision", stale.get("currentRevision"), base + 1)
                check("409 body 带结构化 refusal", stale.get("refusal", {}).get("code"),
                      "revision-conflict")
                check("409 后 committed 仍 aa=aa",
                      choice_of(rpc("GET", "/graph/state")["state"], "aa"), "aa")
                check("409 后 revision 仍 base+1",
                      rpc("GET", "/graph/state")["snapshot"]["revision"], base + 1)

                # aa=upscale 的语义拒绝：anchor 取该档真实锚点（能力键缺失用它，否则 fsrModule）。
                caps_by_key = {c["key"]: c["available"] for c in cat["capabilities"]}
                cap_anchor = next((k for k, ok in caps_by_key.items()
                                   if not ok and "fsr" in k), None)
                expected_anchor = cap_anchor or "fsrModule"
                if aa_row.get("status") == "unavailable":
                    expected_anchor = aa_row["refusal"]["anchor"]
                upscale = json.loads(json.dumps(stg_aa["state"]))
                set_choice(upscale, "aa", "upscale")
                rej_status, rejected = rpc_reply("PUT", "/graph/state",
                                                 {"state": upscale,
                                                  "baseRevision": base + 1})
                check("PUT aa=upscale → 422", rej_status, 422)
                check("422 body 带 refusal", rejected.get("refusal", {}).get("code") != "none", True)
                check("422 refusal.anchor = 该档真实锚点",
                      rejected["refusal"]["anchor"], expected_anchor)
                check("422 后 committed 仍 aa=aa",
                      choice_of(rpc("GET", "/graph/state")["state"], "aa"), "aa")
                check("422 后 revision 仍 base+1",
                      rpc("GET", "/graph/state")["snapshot"]["revision"], base + 1)

                # ── S5 参数面：hot-only / reload 门 / 端到端镜像读数 ──────────────────
                # 10. 只改 hot 参数（aa 已 committed）：不换图、镜像写一次、revision+1。
                hot = json.loads(json.dumps(stg_aa["state"]))
                check("构造 hot-only 期望状态：aa=aa + feedback=0.02",
                      set_choice(hot, "aa", "aa") and set_param(hot, "aa", "temporal.feedback", 0.02),
                      True)
                hot_status, hot_reply = rpc_reply("PUT", "/graph/state",
                                                  {"state": hot, "baseRevision": base + 1})
                check("PUT hot-only → 200", hot_status, 200)
                check("hot-only revision = base+2", hot_reply["snapshot"]["revision"], base + 2)
                check("hot-only 不改 activityGraphHash",
                      hot_reply["diff"]["activeGraphHashAfter"]
                      == hot_reply["diff"]["activeGraphHashBefore"], True)
                check("hot-only 改了 stateHash",
                      hot_reply["diff"]["stateHashAfter"] != hot_reply["diff"]["stateHashBefore"],
                      True)
                check("PUT 后 committed feedback = 0.02",
                      param_of(rpc("GET", "/graph/state")["state"], "aa", "temporal.feedback"),
                      0.02)
                check("hot-only 不删 pass（taa 仍在）",
                      "taa" in rpc("GET", "/state")["graph"]["presentPasses"], True)

                # 11. reload 参数（shadow.quality 的 soft.*）运行期改 → 422，零改动。
                reload_state = json.loads(json.dumps(rpc("GET", "/graph/state")["state"]))
                check("构造 reload 拒绝：soft.sun_degrees=2.5",
                      set_param(reload_state, "shadow.quality", "soft.sun_degrees", 2.5), True)
                reload_status, reload_reply = rpc_reply("PUT", "/graph/state",
                    {"state": reload_state, "baseRevision": base + 2})
                check("PUT reload 参数 → 422", reload_status, 422)
                check("422 refusal = not-runtime-editable",
                      reload_reply.get("refusal", {}).get("code"), "not-runtime-editable")
                check("422 refusal anchor 点名参数",
                      reload_reply.get("refusal", {}).get("anchor"), "soft.sun_degrees")
                check("422 后 revision 仍 base+2",
                      rpc("GET", "/graph/state")["snapshot"]["revision"], base + 2)
                check("422 后 committed 没写 reload 新值",
                      param_of(rpc("GET", "/graph/state")["state"], "shadow.quality",
                               "soft.sun_degrees"), None)

                # 12. 端到端镜像：PUT 非默认 ao.strength → GET /state 参数页读回同一值。
                # 读不到页值就报失败（不伪造读数）；label 来自 param_semantics_generated。
                ao_state = json.loads(json.dumps(rpc("GET", "/graph/state")["state"]))
                check("构造镜像期望状态：ao.strength=0.37",
                      set_param(ao_state, "ao", "strength", 0.37), True)
                ao_status, ao_reply = rpc_reply("PUT", "/graph/state",
                    {"state": ao_state, "baseRevision": base + 2})
                check("PUT hot-only ao.strength → 200", ao_status, 200)
                check("ao.strength 提交 revision = base+3",
                      ao_reply["snapshot"]["revision"], base + 3)
                ao_entries = rpc("GET", "/state")["pages"][0]["entries"]
                ao_entry = next((e for e in ao_entries
                                 if "ao.strength" in e.get("label", "")), None)
                check("/state 参数页能发现 ao.strength label（读不到就不能证明镜像）",
                      ao_entry is not None, True)
                if ao_entry is not None:
                    check("PUT 非默认 ao.strength → /state 页值 = 0.37",
                          abs(float(ao_entry["value"]) - 0.37) < 1e-5, True)

                ov_status, ov = rpc_reply("PUT", "/graph/overrides",
                                          {"overrides": [], "baseRevision": base + 3})
                check("PUT /graph/overrides [] → 200", ov_status, 200)
                check_keys("PUT overrides 顶层键", ov, "graphOverridesPut")
                check("PUT overrides 后列表为空", rpc("GET", "/graph/state")["overrides"], [])
                del_status, deleted = rpc_reply("DELETE", "/graph/overrides",
                                                {"baseRevision": base + 3})
                check("DELETE /graph/overrides → 200", del_status, 200)
                check_keys("DELETE overrides 顶层键", deleted, "graphOverridesDelete")
                check("DELETE overrides 后列表为空", rpc("GET", "/graph/state")["overrides"], [])

                # 畸形 / 嵌套未知键 / 顶层未知字段 / 类型不符 / 空体 DELETE → 400。
                missing_state = {"baseRevision": base + 3}
                check("缺 state → 400",
                      rpc_status("PUT", "/graph/state", missing_state), 400)
                no_revision = {"state": hot}
                check("PUT 缺 baseRevision → 400",
                      rpc_status("PUT", "/graph/state", no_revision), 400)
                nested_unknown = json.loads(json.dumps(put_body))
                nested_unknown["state"]["intent"][0]["zzz"] = 1
                check("state.intent[] 未知键 → 400",
                      rpc_status("PUT", "/graph/state", nested_unknown), 400)
                top_unknown = json.loads(json.dumps(put_body))
                top_unknown["zzz"] = 1
                check("顶层未知字段 → 400",
                      rpc_status("PUT", "/graph/state", top_unknown), 400)
                bad_type = json.loads(json.dumps(put_body))
                bad_type["baseRevision"] = "2"
                check("baseRevision 类型不符 → 400",
                      rpc_status("PUT", "/graph/state", bad_type), 400)
                check("DELETE overrides 空 body（缺 baseRevision）→ 400",
                      rpc_status("DELETE", "/graph/overrides", None), 400)

                # 旧入口完全退役：请求它 = 404，发现面也不再列出。
                check("POST /graph/edit → 404（旧入口退役）",
                      rpc_status("POST", "/graph/edit", {"action": "trial"}), 404)
                check("GET / 不再列出 /graph/edit",
                      "POST /graph/edit" in rpc("GET", "/")["routes"], False)

                if log3_path.exists():
                    appended = log3_path.read_text(encoding="utf-8", errors="replace")[log_mark:]
                    bad = [ln for ln in appended.splitlines()
                           if "[error]" in ln.lower() or "vvl" in ln.lower()]
                    check("REST 写路由未新增 [error]/VVL 日志", bad, [])
                    if bad:
                        print("  INFO REST 新增错误首条 = " + bad[0][:200])
                rpc("POST", "/quit", {})
        finally:
            try:
                proc3.wait(timeout=20)
                print(f"第三实例按 /quit 干净退出（rc={proc3.returncode}）")
            except subprocess.TimeoutExpired:
                proc3.kill()
                print("⚠ 第三实例 /quit 后 20s 没退，已 kill")
                failures.append("graph 实例 quit 未干净退出")
            log3_file.close()

    print("\n== 总结 ==")
    if failures:
        print(f"🔴 {len(failures)} 条不符：{failures}")
        return 1
    print("全部对拍一致（顶层键集合 + 嵌套 shapes + 路由顺序 + 条件性字段反向 + 能力段三条"
          "交叉对账 + /decorate 阳性对照与词表归因 + /graph 只读面与四条 REST 写路由）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
