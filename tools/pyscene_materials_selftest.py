#!/usr/bin/env python3
"""`tools/pyscene_materials.py` 的自检（stdlib-only，无 GPU、无第三方库、毫秒级）。

跑法：`python3 tools/pyscene_materials_selftest.py [-v]`
⚠ 目前**没有任何门禁自动跑它**（`just gates` 第四步只跑 imgqa selftest；Justfile 不在本次
   改动范围）。它属于"只在某个工具里自检的护栏，必须有人自动跑它"这一类——接线待主 agent 裁决。

覆盖五件事：
1. 逐材质字段：`BistroInterior_Wine.pyscene` 里 9 个具名材质的每个属性、以及"没点名的属性
   不许出现"（反向用例：解析器不许自己发明值）。
2. σ → `attenuationColor/Distance` 换算闭环：回算 -ln(c_i)/d 与源 σ 相符（口径见
   `pyscene_materials.volume_extension` 的注释）。
3. 🔴 **不执行任意代码**（阳性锚点 = 真会炸/真会写文件的语句）：fixture 里放
   `1 / 0`、`with open(<临时路径>,'w')`、`__import__("os").system(...)`。若解析器改用
   eval/exec，前者抛 ZeroDivisionError（测试红）、后者落下文件（断言红）。现在两者都只进 skipped。
4. `apply_to_gltf_materials` 写出的 glTF 字段：factor **覆盖** 1.0、四个扩展、emissive
   strength = 基准 × 倍率、`.pyscene` 点名了 glTF 里没有的材质只 warn 不崩。
5. ⚠ **刻意保留 `alphaMode=BLEND`** 的正向断言（引擎靠它路由透明段；改成 OPAQUE 会让玻璃消失）。

关于源文件：`Bistro_v5_2/` 在 `.gitignore` 里（原始资产不入库）⟹ 干净 checkout 上没有
`.pyscene`。故真值断言跑在**下方那份逐字副本**上（副本由真文件原样生成，非手抄），
真文件在时另加一条"副本 == 真文件"的比对防漂；真文件不在时打印显式提示，不静默跳过。
"""
import math
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pyscene_materials import (                                   # noqa: E402
    ABSORPTION_DISTANCE, EXT_EMISSIVE, EXT_IOR, EXT_NESTED, EXT_TRANSMISSION, EXT_VOLUME,
    apply_to_gltf_materials, parse_pyscene_text, volume_extension,
)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PYSCENE_NAME = "BistroInterior_Wine.pyscene"
REAL_PATH = os.path.join(ROOT, "Bistro_v5_2", PYSCENE_NAME)

# 逐字副本（由 Bistro_v5_2/BistroInterior_Wine.pyscene 原样嵌入；防漂 = 下面的真文件比对）
PYSCENE_VERBATIM = '''\
# Load scene
sceneBuilder.importScene("BistroInterior_Wine.fbx")

# Manually adjust emissives to get well exposed image
for m in sceneBuilder.materials:
    m.emissiveFactor *= 1000

## Absorption coefficients (or extinction coefficient in absence of scattering)
# Taken from https://cseweb.ucsd.edu/~ravir/dilution.pdf and rescaled for Falcor scene units (meters)
volume_absorption = {
    'white_wine': float3(12.28758, 16.51818, 20.30273),
    'red_wine': float3(117.13133, 251.91133, 294.33867),
    'beer': float3(11.78552, 25.45862, 58.37241),
    'bottle_wine': float3(102.68063, 168.015, 246.80438)
}

glass = sceneBuilder.getMaterial("TransparentGlass")
glass.roughness = 0
glass.metallic = 0
glass.indexOfRefraction = 1.55
glass.specularTransmission = 1
glass.doubleSided = True
glass.nestedPriority = 5

bottle_wine = sceneBuilder.getMaterial("TransparentGlassWine")
bottle_wine.roughness = 0
bottle_wine.metallic = 0
bottle_wine.indexOfRefraction = 1.55
bottle_wine.specularTransmission = 1
bottle_wine.doubleSided = True
bottle_wine.nestedPriority = 5
bottle_wine.volumeAbsorption = volume_absorption['bottle_wine']

water = sceneBuilder.getMaterial("Water")
water.roughness = 0
water.metallic = 0
water.indexOfRefraction = 1.33
water.specularTransmission = 1
water.doubleSided = True
water.nestedPriority = 1

ice = sceneBuilder.getMaterial("Ice")
ice.roughness = 0.1
ice.metallic = 0
ice.indexOfRefraction = 1.31
ice.specularTransmission = 1
ice.doubleSided = True
ice.nestedPriority = 4

white_wine = sceneBuilder.getMaterial("White_Wine")
white_wine.roughness = 0
white_wine.metallic = 0
white_wine.indexOfRefraction = 1.33
white_wine.specularTransmission = 1
white_wine.doubleSided = True
white_wine.nestedPriority = 1
white_wine.volumeAbsorption = volume_absorption['white_wine']

red_wine = sceneBuilder.getMaterial("Red_Wine")
red_wine.roughness = 0
red_wine.metallic = 0
red_wine.indexOfRefraction = 1.33
red_wine.specularTransmission = 1
red_wine.doubleSided = True
red_wine.nestedPriority = 1
red_wine.volumeAbsorption = volume_absorption['red_wine']

beer = sceneBuilder.getMaterial("Beer")
beer.roughness = 0
beer.metallic = 0
beer.indexOfRefraction = 1.33
beer.specularTransmission = 1
beer.doubleSided = True
beer.nestedPriority = 1
beer.volumeAbsorption = volume_absorption['beer']

cookies = sceneBuilder.getMaterial("CookieJar_Cookies")
cookies.nestedPriority = 10

toffees = sceneBuilder.getMaterial("ToffeeJar_Toffee")
toffees.nestedPriority = 10
'''

# ─── 期望值：从 .pyscene 源码逐条读出来的（测试独立于实现，不吃解析器的输出）────────────
EMISSIVE_MULTIPLIER = 1000.0
ABSORPTION = {
    "TransparentGlassWine": (102.68063, 168.015, 246.80438),   # volume_absorption['bottle_wine']
    "White_Wine": (12.28758, 16.51818, 20.30273),
    "Red_Wine": (117.13133, 251.91133, 294.33867),
    "Beer": (11.78552, 25.45862, 58.37241),
}
EXPECTED = {
    "TransparentGlass": dict(roughness=0.0, metallic=0.0, indexOfRefraction=1.55,
                             specularTransmission=1.0, doubleSided=True, nestedPriority=5),
    "TransparentGlassWine": dict(roughness=0.0, metallic=0.0, indexOfRefraction=1.55,
                                 specularTransmission=1.0, doubleSided=True, nestedPriority=5,
                                 volumeAbsorption=ABSORPTION["TransparentGlassWine"]),
    "Water": dict(roughness=0.0, metallic=0.0, indexOfRefraction=1.33,
                  specularTransmission=1.0, doubleSided=True, nestedPriority=1),
    "Ice": dict(roughness=0.1, metallic=0.0, indexOfRefraction=1.31,
                specularTransmission=1.0, doubleSided=True, nestedPriority=4),
    "White_Wine": dict(roughness=0.0, metallic=0.0, indexOfRefraction=1.33,
                       specularTransmission=1.0, doubleSided=True, nestedPriority=1,
                       volumeAbsorption=ABSORPTION["White_Wine"]),
    "Red_Wine": dict(roughness=0.0, metallic=0.0, indexOfRefraction=1.33,
                     specularTransmission=1.0, doubleSided=True, nestedPriority=1,
                     volumeAbsorption=ABSORPTION["Red_Wine"]),
    "Beer": dict(roughness=0.0, metallic=0.0, indexOfRefraction=1.33,
                 specularTransmission=1.0, doubleSided=True, nestedPriority=1,
                 volumeAbsorption=ABSORPTION["Beer"]),
    # 这两个不是玻璃：.pyscene 只给了嵌套优先级（折射排序），别的属性一个都没写
    "CookieJar_Cookies": dict(nestedPriority=10),
    "ToffeeJar_Toffee": dict(nestedPriority=10),
}


def _close(a, b):
    return math.isclose(float(a), float(b), rel_tol=1e-12, abs_tol=1e-12)


class TestWinePyscene(unittest.TestCase):
    """真值断言（跑在逐字副本上；真文件在时另见 TestRealFileMatchesCopy）。"""

    @classmethod
    def setUpClass(cls):
        cls.data = parse_pyscene_text(PYSCENE_VERBATIM, origin="BistroInterior_Wine.pyscene")

    def test_material_names_exactly(self):
        got = set(self.data["materials"])
        self.assertEqual(got, set(EXPECTED),
                         f"材质名单不符：多 {sorted(got - set(EXPECTED))} "
                         f"少 {sorted(set(EXPECTED) - got)}")

    def test_per_material_attrs(self):
        for name, exp in EXPECTED.items():
            got = self.data["materials"].get(name, {})
            self.assertEqual(set(got), set(exp), f"{name} 的属性集合不符：{sorted(got)}")
            for attr, want in exp.items():
                if attr == "volumeAbsorption":
                    self.assertEqual(len(got[attr]), 3, name)
                    for a, b in zip(got[attr], want):
                        self.assertTrue(_close(a, b), f"{name}.{attr} {got[attr]} != {want}")
                elif attr == "doubleSided":
                    self.assertIs(got[attr], want, f"{name}.{attr}")
                else:
                    self.assertTrue(_close(got[attr], want),
                                    f"{name}.{attr} {got[attr]!r} != {want!r}")

    def test_emissive_multiplier(self):
        self.assertTrue(_close(self.data["emissive_multiplier"], EMISSIVE_MULTIPLIER),
                        self.data["emissive_multiplier"])
        self.assertEqual(self.data["n_emissive_stmts"], 1)

    def test_only_import_scene_is_skipped(self):
        """正向锚点：这个文件里除 importScene 之外没有别的语句形态被漏掉。"""
        self.assertEqual([s.split(": ", 1)[1] for s in self.data["skipped"]], ["call importScene"])

    def test_absorption_written_to_gltf_volume(self):
        """σ → KHR_materials_volume 后，在**真材质列表**上再回算 σ，与源值逐位级相符。"""
        materials = [{"name": n} for n in ABSORPTION]
        apply_to_gltf_materials(materials, self.data)
        for m in materials:
            sig = self.data["materials"][m["name"]]["volumeAbsorption"]
            vol = m["extensions"][EXT_VOLUME]
            self.assertEqual(vol["attenuationDistance"], ABSORPTION_DISTANCE, m["name"])
            for c, s in zip(vol["attenuationColor"], sig):
                self.assertGreater(c, 1e-3, f"{m['name']} c={c} 太靠近下溢")
                self.assertLessEqual(c, 1.0, m["name"])
                self.assertTrue(math.isclose(-math.log(c) / ABSORPTION_DISTANCE, float(s),
                                             rel_tol=1e-9),
                                f"{m['name']} 回算 σ={-math.log(c)/ABSORPTION_DISTANCE} != {s}")


class TestVolumeConversion(unittest.TestCase):
    def test_roundtrip_all_real_sigma(self):
        worst = 0.0
        for name, sig in ABSORPTION.items():
            vol = volume_extension(sig)
            back = [-math.log(c) / vol["attenuationDistance"] for c in vol["attenuationColor"]]
            for got, want in zip(back, sig):
                worst = max(worst, abs(got - want) / want)
            self.assertEqual(vol["attenuationDistance"], ABSORPTION_DISTANCE, name)
        print(f"    [attenuation 闭环] 反算 σ 的最大相对误差 = {worst:.3e}")
        self.assertLess(worst, 1e-9)

    def test_zero_sigma_is_no_absorption(self):
        vol = volume_extension((0, 0, 0))
        self.assertEqual(vol["attenuationColor"], [1.0, 1.0, 1.0])

    def test_oversized_sigma_fails_loud(self):
        """下溢成 c=0 会让 -ln(0)/d = inf（静默错），必须报错而不是写进 glb。"""
        with self.assertRaises(ValueError):
            volume_extension((1e308, 0.0, 0.0))

    def test_wrong_component_count(self):
        with self.assertRaises(ValueError):
            volume_extension((1.0, 2.0))


UNSAFE_FIXTURE = '''\
sceneBuilder.importScene("BistroInterior_Wine.fbx")
landmine = 1 / 0
import os
os.system("touch {sentinel}_system")
with open("{sentinel}_open", "w") as f:
    f.write("executed")
__import__("os").system("touch {sentinel}_import")
glass = sceneBuilder.getMaterial("TransparentGlass")
glass.indexOfRefraction = 1.55
glass.coat = 0.3
glass.roughness = mystery_function(2)
sceneBuilder.getMaterial("Direct_Form").nestedPriority = 7
'''


class TestNoArbitraryCode(unittest.TestCase):
    """受限求值器只认数字/字符串/tuple/list/dict/floatN/名字查表/下标，其余跳过不崩。"""

    def test_landmines_not_executed(self):
        tmpdir = tempfile.mkdtemp(prefix="pyscene_selftest_")
        fixture = UNSAFE_FIXTURE.format(sentinel=os.path.join(tmpdir, "landed"))
        data = parse_pyscene_text(fixture, origin="<fixture>")     # 不许抛异常
        landed = sorted(os.listdir(tmpdir))
        self.assertEqual(landed, [], f"解析器执行了源里的代码！留下 {landed}")
        self.assertTrue(any(s.startswith("line 2:") for s in data["skipped"]),
                        f"1 / 0 应作为读不懂的赋值被跳过并登记：{data['skipped']}")
        self.assertNotIn("landmine", data["materials"])

    def test_unreadable_value_is_skipped_not_guessed(self):
        data = parse_pyscene_text(UNSAFE_FIXTURE.format(sentinel="/nonexistent/nope"),
                                  origin="<fixture>")
        glass = data["materials"]["TransparentGlass"]
        self.assertEqual(glass, {"indexOfRefraction": 1.55})        # roughness 求不出来 → 不写
        self.assertTrue(any("coat" in s for s in data["skipped"]), data["skipped"])
        self.assertTrue(any("roughness" in s for s in data["skipped"]), data["skipped"])

    def test_direct_getmaterial_without_alias(self):
        data = parse_pyscene_text(UNSAFE_FIXTURE.format(sentinel="/nonexistent/nope"),
                                  origin="<fixture>")
        self.assertEqual(data["materials"]["Direct_Form"], {"nestedPriority": 7})

    def test_emissive_augassign_forms(self):
        head = 'for m in sceneBuilder.materials:\n    m.emissiveFactor *= {} \n'
        self.assertTrue(_close(parse_pyscene_text(head.format(1000))["emissive_multiplier"], 1000.0))
        two = head.format(2) + head.format(5)
        self.assertTrue(_close(parse_pyscene_text(two)["emissive_multiplier"], 10.0))   # 连乘
        div = parse_pyscene_text('for m in sceneBuilder.materials:\n'
                                 '    m.emissiveFactor /= 2\n')
        self.assertTrue(_close(div["emissive_multiplier"], 1.0))     # 只认 *=
        self.assertTrue(any("/=" in s or "Div" in s for s in div["skipped"]), div["skipped"])


def _glass_material(name="TransparentGlass"):
    """模拟 bistro_pack 3b 之后的状态：有 specularTexture ⟹ factor 被回填成 1.0、doubleSided 缺。"""
    return {"name": name, "alphaMode": "BLEND", "doubleSided": False,
            "pbrMetallicRoughness": {"roughnessFactor": 1.0, "metallicFactor": 1.0}}


class TestApplyToGltf(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.data = parse_pyscene_text(PYSCENE_VERBATIM, origin="BistroInterior_Wine.pyscene")

    def run_apply(self, materials, emissive_default=1.0):
        warns = []
        stats = apply_to_gltf_materials(materials, self.data, emissive_default=emissive_default,
                                        warn=warns.append)
        return stats, warns

    def test_glass_fields_and_alpha_mode(self):
        mats = [_glass_material()]
        self.run_apply(mats)
        m = mats[0]
        self.assertIs(m["doubleSided"], True)
        self.assertEqual(m["pbrMetallicRoughness"]["roughnessFactor"], 0.0, "必须覆盖 3b 的 1.0")
        self.assertEqual(m["pbrMetallicRoughness"]["metallicFactor"], 0.0)
        self.assertEqual(m["extensions"][EXT_IOR], {"ior": 1.55})
        self.assertEqual(m["extensions"][EXT_TRANSMISSION], {"transmissionFactor": 1.0})
        self.assertEqual(m["extensions"][EXT_NESTED]["nestedPriority"], 5)
        self.assertIsInstance(m["extensions"][EXT_NESTED]["nestedPriority"], int)
        self.assertNotIn(EXT_VOLUME, m["extensions"], "玻璃没有 volumeAbsorption")
        # 🔴 正向断言：alphaMode 不许动（引擎靠 BLEND 路由到透明混合段）
        self.assertEqual(m["alphaMode"], "BLEND")

    def test_emissive_strength_is_base_times_multiplier(self):
        mats = [{"name": "Lightbulb", "emissiveFactor": [1.0, 0.775, 0.583],
                 "extensions": {EXT_EMISSIVE: {"emissiveStrength": 1.0}}},
                {"name": "Lamp", "emissiveTexture": {"index": 3}},
                {"name": "NoEmissive", "pbrMetallicRoughness": {}}]
        self.run_apply(mats, emissive_default=4.0)
        self.assertEqual(mats[0]["extensions"][EXT_EMISSIVE]["emissiveStrength"], 1000.0)
        self.assertEqual(mats[1]["extensions"][EXT_EMISSIVE]["emissiveStrength"], 4000.0,
                         "缺省基准应取调用方的 EMISSIVE_STRENGTH")
        self.assertNotIn("extensions", mats[2], "全黑自发光的材质不该凭空长出扩展")

    def test_missing_material_warns_not_raises(self):
        data = parse_pyscene_text('sceneBuilder.getMaterial("Deleted_By_FBX").roughness = 0\n')
        warns = []
        stats = apply_to_gltf_materials([_glass_material()], data, warn=warns.append)
        self.assertEqual(stats["missing"], ["Deleted_By_FBX"])
        self.assertEqual(len(warns), 1)
        self.assertIn("Deleted_By_FBX", warns[0])

    def test_out_of_range_clamped_with_warn(self):
        data = parse_pyscene_text('g = sceneBuilder.getMaterial("G")\n'
                                  'g.indexOfRefraction = 0.5\n'
                                  'g.roughness = 3.0\n')
        mats = [{"name": "G"}]
        warns = []
        apply_to_gltf_materials(mats, data, warn=warns.append)
        self.assertEqual(mats[0]["extensions"][EXT_IOR]["ior"], 1.0)
        self.assertEqual(mats[0]["pbrMetallicRoughness"]["roughnessFactor"], 1.0)
        self.assertEqual(len(warns), 2, warns)

    def test_transmission_but_mask_warns(self):
        m = _glass_material("Water")
        m["alphaMode"] = "MASK"
        _, warns = self.run_apply([m])
        self.assertEqual(m["alphaMode"], "MASK", "warn 归 warn，不许顺手改路由")
        self.assertTrue(any("alphaMode=MASK" in w for w in warns), warns)

    def test_extensions_used_set_matches_written(self):
        """调用方靠「材质实际 extensions」重建 extensionsUsed —— 这里确认四个扩展都在里面。"""
        mats = [_glass_material("TransparentGlassWine"), _glass_material("Water")]
        self.run_apply(mats)
        used = {k for m in mats for k in m.get("extensions", {})}
        self.assertEqual(used, {EXT_IOR, EXT_TRANSMISSION, EXT_VOLUME, EXT_NESTED})


class TestRealFileMatchesCopy(unittest.TestCase):
    """原始资产不入库（.gitignore 有 `Bistro_v5_2/`）⟹ 真文件在时防副本漂，不在时显式出声。"""

    def test_copy_equals_real_file(self):
        if not os.path.exists(REAL_PATH):
            print(f"    [真文件比对] 跳过（{REAL_PATH} 不在，原始资产不入库）——"
                  f"真值断言跑在逐字副本上")
            return
        with open(REAL_PATH, "r", encoding="utf-8") as f:
            real = f.read()
        self.assertEqual(parse_pyscene_text(real, origin=REAL_PATH),
                         parse_pyscene_text(PYSCENE_VERBATIM, origin="<copy>"),
                         f"嵌入副本与 {REAL_PATH} 解析结果不一致 —— 重新嵌入真文件")


if __name__ == "__main__":
    # 别把这条读成"断言跑在真文件上"：TestWinePyscene 吃的是**逐字副本**（与真文件同字节，
    # 由 TestRealFileMatchesCopy 现场比对），这样干净 checkout（原始资产不入库）也能跑同一批断言。
    print(f"逐字副本 = Bistro_v5_2/{PYSCENE_NAME}；真文件 "
          f"{'在' if os.path.exists(REAL_PATH) else '不在'}（{REAL_PATH}）")
    unittest.main(verbosity=2)
