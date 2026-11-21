#!/usr/bin/env python3
"""Falcor `.pyscene` 的材质语义 → glTF 2.0 材质字段/扩展（stdlib-only）。

**为什么这是一条缝**（拆分的判据是职责边界，不是"哪个文件有空位"）：
`tools/bistro_pack.py` 的其余部分处理的是**像素与几何**（DDS→PNG 转码、ORM 重绑、切线烘焙），
输入是二进制 buffer；本模块处理的是**材质参数的事实来源**——输入是一段 Python 文本
（Epic 随 FBX 一起发的 Falcor 场景脚本），输出是 JSON dict。两者生命周期不同（一个跟 ffmpeg
走，一个跟 assimp 中间产物走），合在一起只会让"这值到底从哪来"更难查。

**为什么需要它**：assimp 的 FBX→glTF 路把 `.pyscene` 里的信息**全部丢掉**（实测 Wine 场景
7 个 BLEND 材质无透射/IOR/体积吸收/嵌套优先级，玻璃 doubleSided=false，自发光强度差 1000 倍）。
这些参数只存在于 `.pyscene`，而 `.pyscene` 是**作者写的可执行 Python**——所以这里
用 `ast.parse` + 受限求值读取，**绝不 exec/eval**：解析器只认数字/字符串/tuple/list/dict/
`float3(...)`/名字查表/下标，其余一律跳过（前向兼容），因此一个 `__import__("os")` 之类的
语句在这里既不会被执行、也不会让解析崩。

取值纪律：所有数值都直接来自源文件，本模块不内置任何场景参数（`float3` 是**构造器名**，
不是参数值）。

自检：`python3 tools/pyscene_materials_selftest.py`（真实 .pyscene 的逐材质断言 +
attenuation 换算闭环 + "危险语句不被执行"的反向用例）。
命令行直读（给人工核对用）：`python3 tools/pyscene_materials.py X.pyscene`
"""
import ast
import math

# ─── 支持的 .pyscene 材质属性（名单来自 Falcor Material 的 Python 绑定，不是我们的猜测）───
SUPPORTED_ATTRS = frozenset({
    "roughness", "metallic", "indexOfRefraction", "specularTransmission",
    "doubleSided", "nestedPriority", "volumeAbsorption",
})
# 向量构造器名 → 分量个数（Falcor 脚本里的 float3/half3 写法）。只用于求值形态，不含任何数值。
_VEC_CTORS = {"float2": 2, "float3": 3, "float4": 4, "half2": 2, "half3": 3, "half4": 4}

# glTF 侧扩展名。KHR_materials_nested_priority 不存在于 glTF 标准，故用供应商前缀（RGL_）。
EXT_IOR = "KHR_materials_ior"
EXT_TRANSMISSION = "KHR_materials_transmission"
EXT_VOLUME = "KHR_materials_volume"
EXT_NESTED = "RGL_materials_nested_priority"
EXT_EMISSIVE = "KHR_materials_emissive_strength"

# 体积吸收换算里固定取的 attenuationDistance（米）。为什么是 0.01 见 volume_extension()。
ABSORPTION_DISTANCE = 0.01


class _Unsupported(Exception):
    """求值遇到不认识的形态——调用方跳过该语句，不抛出到外层。"""


def _eval(node, env):
    """受限求值：数字/字符串/bool/tuple/list/dict/`floatN(...)`/名字查表/下标/一元正负。

    其余形态（调用其他函数、属性访问、任何二元运算……）一律 `_Unsupported`。
    这条黑名单式的"只认这几样"就是"不执行任意代码"的机器保证——正向证明见 selftest：
    fixture 里放一条 `1 / 0`（真求值必炸 ZeroDivisionError），解析后必须安静地进 skipped。
    """
    if isinstance(node, ast.Constant):
        v = node.value
        if isinstance(v, (bool, int, float, str)):
            return v
        raise _Unsupported(f"constant {type(v).__name__}")
    if isinstance(node, ast.Tuple):
        return tuple(_eval(e, env) for e in node.elts)
    if isinstance(node, ast.List):
        return [_eval(e, env) for e in node.elts]
    if isinstance(node, ast.Dict):
        out = {}
        for k, v in zip(node.keys, node.values):
            out[_eval(k, env)] = _eval(v, env)      # 键只可能是数字/字符串（见 Constant 分支）
        return out
    if isinstance(node, ast.Name):
        if node.id in env:
            return env[node.id]
        raise _Unsupported(f"name {node.id}")
    if isinstance(node, ast.Call):
        f = node.func
        if not isinstance(f, ast.Name) or f.id not in _VEC_CTORS:
            raise _Unsupported("call")
        if node.keywords or len(node.args) != _VEC_CTORS[f.id]:
            raise _Unsupported(f"{f.id} 的写法不是 <数字 ×{_VEC_CTORS[f.id]}>")
        return tuple(float(_eval(a, env)) for a in node.args)
    if isinstance(node, ast.UnaryOp) and isinstance(node.op, (ast.USub, ast.UAdd)):
        v = _eval(node.operand, env)
        if not isinstance(v, (int, float)) or isinstance(v, bool):
            raise _Unsupported("unary on non-number")
        return -v if isinstance(node.op, ast.USub) else v
    if isinstance(node, ast.Subscript):
        base = _eval(node.value, env)
        key = _eval(node.slice, env)
        try:
            return base[key]
        except (TypeError, KeyError, IndexError):
            raise _Unsupported("subscript") from None
    raise _Unsupported(type(node).__name__)


def _stmt_desc(node):
    """给 skipped 语句留一句可定位的描述（只读 AST 结构，不求值）。"""
    if isinstance(node, ast.Expr) and isinstance(node.value, ast.Call):
        f = node.value.func
        name = f.attr if isinstance(f, ast.Attribute) else getattr(f, "id", "?")
        return f"call {name}"
    return type(node).__name__


def _walk(stmts):
    """按源码顺序展开语句，进得去 For/If/While/With/Try 的 body（.pyscene 的自发光倍率
    就写在 `for m in sceneBuilder.materials:` 里），但不进函数/类定义。"""
    for st in stmts:
        yield st
        for field in ("body", "orelse", "finalbody"):
            for b in getattr(st, field, None) or []:
                yield from _walk([b])
        for h in getattr(st, "handlers", None) or []:
            yield from _walk(h.body)


def _getmaterial_target(node):
    """`sceneBuilder.getMaterial("X")` → "X"；不是这个形态则 None。"""
    if not (isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute)
            and node.func.attr == "getMaterial" and len(node.args) == 1):
        return None
    try:
        v = _eval(node.args[0], {})
    except _Unsupported:
        return None
    return v if isinstance(v, str) else None


def _attr_target(node):
    """赋值目标 `<something>.attr` → (对象表达式, attr 名)；不是属性赋值则 None。"""
    if isinstance(node, ast.Attribute):
        return node.value, node.attr
    return None, None


def parse_pyscene_text(text, origin="<string>"):
    """解析 .pyscene 源码文本，返回 dict：
    {"emissive_multiplier": float, "materials": {名: {属性: 值}}, "skipped": [描述, ...]}

    解析不了的语句只进 skipped（不抛异常）；`materials` 保持源码出现顺序，同名材质的
    后写属性覆盖先写。语法本身解析不了（SyntaxError）才向外抛——那是文件坏了。
    """
    tree = ast.parse(text, filename=origin)
    env = {}              # 顶层常量表：volume_absorption 这类 dict/字面量
    aliases = {}          # 变量名 -> getMaterial("X") 的 "X"
    materials = {}
    skipped = []
    multipliers = []

    for st in _walk(tree.body):
        if isinstance(st, ast.Assign):
            value, value_ok = None, False
            try:
                value, value_ok = _eval(st.value, env), True
            except _Unsupported:
                pass
            # ① 建别名：glass = sceneBuilder.getMaterial("TransparentGlass")
            gm = _getmaterial_target(st.value)
            if gm:
                for t in st.targets:
                    if isinstance(t, ast.Name):
                        aliases[t.id] = gm
                continue
            # ② 记常量：volume_absorption = {'white_wine': float3(...), ...}
            if value_ok:
                for t in st.targets:
                    if isinstance(t, ast.Name):
                        env[t.id] = value
            # ③ 材质属性：glass.roughness = 0 / sceneBuilder.getMaterial("X").y = v
            touched = False
            for t in st.targets:
                obj, attr = _attr_target(t)
                if attr is None:
                    continue
                touched = True
                if attr not in SUPPORTED_ATTRS:
                    skipped.append(f"line {st.lineno}: 不支持的属性 {attr}")
                    continue
                name = aliases.get(obj.id) if isinstance(obj, ast.Name) else _getmaterial_target(obj)
                if name is None:
                    continue
                if not value_ok:
                    skipped.append(f"line {st.lineno}: {name}.{attr} 的值解析不了，跳过")
                    continue
                materials.setdefault(name, {})[attr] = value
            if not value_ok and not gm and not touched:
                skipped.append(f"line {st.lineno}: {_stmt_desc(st)}")
        elif isinstance(st, ast.AugAssign):
            # 全局自发光倍率：`m.emissiveFactor *= 1000`（Falcor 脚本里对 sceneBuilder.materials
            # 全体循环）。这里刻意**不要求**知道循环变量是谁：属性名 emissiveFactor 本身在
            # .pyscene 里只可能是逐材质自发光，而没有具体材质名 ⟹ 语义只能是"全局倍率"。
            obj, attr = _attr_target(st.target)
            if attr != "emissiveFactor":
                skipped.append(f"line {st.lineno}: {_stmt_desc(st)}")
                continue
            if not isinstance(st.op, ast.Mult):
                skipped.append(f"line {st.lineno}: emissiveFactor 的 {type(st.op).__name__} "
                               "不是 *=，跳过")
                continue
            try:
                v = _eval(st.value, env)
            except _Unsupported:
                skipped.append(f"line {st.lineno}: emissiveFactor 的倍率解析不了，跳过")
                continue
            if isinstance(v, (bool, int, float)):
                multipliers.append(float(v))
            else:
                skipped.append(f"line {st.lineno}: emissiveFactor 的倍率不是数字，跳过")
        else:
            # importScene / camera / envMap / 循环头本身（已展开过 body）……全部忽略
            if not isinstance(st, (ast.For, ast.AsyncFor, ast.If, ast.While, ast.With,
                                   ast.AsyncWith, ast.Try)):
                skipped.append(f"line {st.lineno}: {_stmt_desc(st)}")
    return {
        # 多条 *= 时按 Falcor 的执行语义连乘（源码里只有一条，这里是前向兼容）
        "emissive_multiplier": math.prod(multipliers) if multipliers else 1.0,
        "n_emissive_stmts": len(multipliers),
        "materials": materials,
        "skipped": skipped,
    }


def parse_pyscene(path):
    """读文件并解析。返回值见 parse_pyscene_text()。"""
    with open(path, "r", encoding="utf-8") as f:
        return parse_pyscene_text(f.read(), origin=path)


def volume_extension(sigma, distance=ABSORPTION_DISTANCE):
    """消光系数 σ（float3，单位 1/m，Falcor volumeAbsorption 的原生单位）→ KHR_materials_volume。

    glTF 表达不了 σ，只有 (attenuationColor c, attenuationDistance d)，且按 spec
    每通道消光 = -ln(c_i)/d。所以给定 σ 必须反解 c_i = exp(-σ_i · d)——本模块选**固定**
    d = 0.01 m（`ABSORPTION_DISTANCE`），理由：
      · c 必须落在 (0,1]。σ_max = 294.34（红葡萄酒）在 d=0.01 时 c_min = exp(-2.9434)
        ≈ 0.0529：离下溢有四个数量级余量（d 取 1.0 会把 c_min 压到 3.8e-128 附近）。
      · 反过来 d 也不能小：d=1e-4 时 c 全挤在 1 附近（0.99999），任何一次低精度存储
        （8bit、或直接"看着差不多"的手抄）都会把整条吸收曲线吃掉。
    ⟹ **只有 c 与 d 的组合有意义**：引擎侧要用 σ 时按 σ_i = -ln(c_i)/d 还原即可，
    逐位闭环由 selftest 守着（别把 d 当"介质厚度"去理解，它只是换算基准）。
    """
    if len(sigma) != 3:
        raise ValueError(f"volumeAbsorption 要 3 个分量，得到 {sigma!r}")
    c = [math.exp(-float(s) * distance) for s in sigma]
    if any(x <= 0.0 for x in c):
        raise ValueError(f"attenuationColor 下溢为 0（σ={sigma!r}, d={distance}）："
                         "调大 ABSORPTION_DISTANCE")
    return {"attenuationColor": c, "attenuationDistance": distance}


def _clamp(name, value, lo, hi, warn):
    """glTF 有取值区间的字段（validator 会报）越界时点名并夹取，而不是写出一份不合规的 glb。"""
    if value < lo or value > hi:
        warn(f"WARN {name} = {value} 越出 glTF 区间 [{lo}, {hi}]，夹取后写入")
        return min(max(value, lo), hi)
    return value


def _ext(m, name):
    return m.setdefault("extensions", {}).setdefault(name, {})


def apply_to_gltf_materials(materials, data, emissive_default=1.0, warn=None):
    """把 parse_pyscene_text() 的结果写进 glTF `materials` 列表（原地改）。

    `materials` = glTF JSON 里的 material dict 列表；`emissive_default` = 调用方此前已回填的
    `KHR_materials_emissive_strength.emissiveStrength` 基准值（本仓 `bistro_pack.py` 传它的
    `EMISSIVE_STRENGTH`）。返回统计 dict 供调用方打印。

    ⚠ **刻意不动 `alphaMode`**：这 7 个玻璃/酒/水材质保持 assimp 给的 `BLEND`。标准做法是有了
    `KHR_materials_transmission` 就该回 `OPAQUE`（透射由引擎的折射通路处理，而不是混合），
    但本引擎目前**只靠 `alphaMode == BLEND` 把它们路由到透明混合段**——改成 OPAQUE 会让它们
    直接消失。等引擎接进真正的透射（SSR trace 的折射分支）再一起换，别提前改这里。
    """
    warn = warn or (lambda msg: None)
    st = {"doubleSided": 0, "factors": 0, "ior": 0, "transmission": 0,
          "volume": 0, "nested": 0, "emissive": 0, "missing": []}
    by_name = {}
    for m in materials:
        by_name.setdefault(m.get("name"), []).append(m)

    for name, attrs in data["materials"].items():
        targets = by_name.get(name)
        if not targets:
            # Falcor 脚本可能点名被 FBX 删掉的材质 —— 点名并跳过，不硬失败
            warn(f"WARN .pyscene 材质 {name!r} 在 glTF 里没有同名材质，跳过")
            st["missing"].append(name)
            continue
        for m in targets:
            p = m.setdefault("pbrMetallicRoughness", {})
            if "doubleSided" in attrs:
                m["doubleSided"] = bool(attrs["doubleSided"])
                st["doubleSided"] += 1
            # roughness/metallic 在这里**覆盖**（bistro_pack 前面那轮回填在没 specularTexture
            # 时写 assimp 原值、有时写 1.0，而 .pyscene 才是玻璃 0 粗糙度的事实来源）。
            # glTF 语义是 factor × texture，与 Falcor 的 roughness 贴图乘法同型，故有 ORM 图也照写。
            for key, factor in (("roughness", "roughnessFactor"), ("metallic", "metallicFactor")):
                if key in attrs:
                    v = float(attrs[key])
                    p[factor] = _clamp(f"{name}.{key}", v, 0.0, 1.0, warn)
                    st["factors"] += 1
            if "indexOfRefraction" in attrs:
                v = float(attrs["indexOfRefraction"])
                _ext(m, EXT_IOR)["ior"] = _clamp(f"{name}.indexOfRefraction", v, 1.0, 1e6, warn)
                st["ior"] += 1
            if "specularTransmission" in attrs:
                v = float(attrs["specularTransmission"])
                _ext(m, EXT_TRANSMISSION)["transmissionFactor"] = \
                    _clamp(f"{name}.specularTransmission", v, 0.0, 1.0, warn)
                st["transmission"] += 1
                mode = m.get("alphaMode")
                if mode not in (None, "BLEND"):
                    # 调用方 3b 的 MASK 判据（baseColor alpha 非平凡）可能把玻璃从 BLEND 改成
                    # MASK —— 那会让它离开透明混合段。实测 Wine 的 7 个透射材质没中招，但这里
                    # 出声比"下一个会话看图才发现"便宜。
                    warn(f"WARN {name} 有 specularTransmission 但 alphaMode={mode}"
                         "（本引擎靠 BLEND 路由到透明段，请核对打包侧的 MASK 判据）")
            if "volumeAbsorption" in attrs:
                _ext(m, EXT_VOLUME).update(volume_extension(attrs["volumeAbsorption"]))
                st["volume"] += 1
            if "nestedPriority" in attrs:
                v = attrs["nestedPriority"]
                v = int(v) if float(v).is_integer() else float(v)
                _ext(m, EXT_NESTED)["nestedPriority"] = v
                st["nested"] += 1

    # 全局自发光倍率：Falcor 那句 `m.emissiveFactor *= 1000` 遍历的是**全部**材质，但对全黑
    # 自发光没有效果 ⟹ 只需要作用在"确有自发光"的材质上（判据与调用方的回填写法一致）。
    # 用 strength 扩展而不是直接把 factor 乘大：glTF 的 emissiveFactor 每个分量限 [0,1]。
    mult = float(data["emissive_multiplier"])
    if mult != 1.0:
        for m in materials:
            if not (any(m.get("emissiveFactor", [0.0, 0.0, 0.0])) or "emissiveTexture" in m):
                continue
            ext = _ext(m, EXT_EMISSIVE)
            base = ext.get("emissiveStrength", emissive_default)
            ext["emissiveStrength"] = float(base) * mult
            st["emissive"] += 1
    return st


def main(argv):
    if len(argv) < 1:
        print("usage: pyscene_materials.py X.pyscene")
        return 2
    data = parse_pyscene(argv[0])
    import json
    print(json.dumps(data, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    import sys
    sys.exit(main(sys.argv[1:]))
