# /// script
# requires-python = ">=3.11"
# ///
"""UE のマテリアルを Zen のマテリアルグラフで再現して、取り込み済みの M_<名前> を上書きする(Docs/Design/UeSceneComparison.md P3)。

    Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/UeSceneExport/apply_zen_materials.py \\
        --package <ue_export の出力> --project <.znproj> --folder /Game/VeniceAll [--only m_BaseMaterial_01_01] [--limit N] [--dry-run]

- UE の親マテリアルごとに「同じ計算をする Zen のグラフ」をレシピとして持つ(RECIPES)。グラフは ue_material_graph.py で書き出した
  UE のノードを読んで手で写したもの。対応していない親のマテリアルはそのまま残し、report に出す。
- MI ごとの実効パラメータ(materials.json)を、そのグラフのパラメータノードの既定値に入れて `zen material create --replace` する。
  取り込みが作った M_<名前> を ID を保ったまま上書きするので、メッシュのスロットはそのまま。
- グラフが使うのに Zen にまだ無いテクスチャ(色マスクなど)は、<folder>/ue_textures へ取り込み、役割に合わせて圧縮を設定する。
出力: <package>/zen_materials_report.json
"""

import argparse
import json
import os
import re
import subprocess
import sys

LUMINANCE = [0.3, 0.59, 0.11]  # UE の Desaturation ノードの既定の輝度係数


def leaf(path):
    return path.split(".")[-1] if path else None


def color(v, default=(1.0, 1.0, 1.0, 1.0)):
    v = list(v) if isinstance(v, (list, tuple)) else list(default)
    while len(v) < 4:
        v.append(1.0)
    return [float(x) for x in v[:4]]  # material create は LinearColor を [r, g, b, a] で受ける


def flag(v):
    return 1.0 if v in (True, "True", "true", 1) else 0.0


class GraphBuilder:
    def __init__(self):
        self.nodes, self.links, self.n = {}, {}, 0

    def node(self, type_, **props):
        self.n += 1
        nid = f"{type_[:3].lower()}{self.n}"
        self.nodes[nid] = dict({"type": type_}, **props)
        return nid

    def link(self, dst, src):
        self.links[dst] = src

    def scalar(self, name, value):
        return self.node("ScalarParameter", ParameterName=name, Value=float(value)) + ".Out"

    def vector(self, name, value, output="RGB"):
        # UE のグラフは色の掛け算に .RGB を使う(RGBA のまま 3 成分の色に掛けると Zen では型エラー)
        return self.node("VectorParameter", ParameterName=name, Value=color(value)) + "." + output

    def binary(self, type_, a, b):
        nid = self.node(type_)
        self.link(f"{nid}.A", a)
        self.link(f"{nid}.B", b)
        return nid + ".Out"

    def lerp(self, a, b, t):
        nid = self.node("Lerp")
        self.link(f"{nid}.A", a)
        self.link(f"{nid}.B", b)
        self.link(f"{nid}.Alpha", t)
        return nid + ".Out"

    def const(self, x):
        return self.node("Constant", Value=float(x)) + ".Out"

    def vec3(self, x, y, z):
        return self.node("Vector3", X=x, Y=y, Z=z) + ".Out"

    def one_minus(self, x):
        nid = self.node("OneMinus")
        self.link(f"{nid}.X", x)
        return nid + ".Out"

    def spec(self, output=None):
        return {"output": output or {}, "nodes": self.nodes, "links": self.links}


def recipe_base_01_01(info, tex):
    """m_BaseMaterial_01_01: 明るさ・コントラスト・色(マスク)・彩度 / 粗さ(拡散色のチャネル or 粗さテクスチャ・反転・範囲)。"""
    s, v, t, sw = info.get("scalars", {}), info.get("vectors", {}), info.get("textures", {}), info.get("switches", {})
    g = GraphBuilder()
    albedo = g.node("TextureSample", ParameterName="Albedo", SamplerKind="Color", Texture=tex(t.get("Albedo"), "Albedo"))
    normal = g.node("TextureSample", ParameterName="NormalMap", SamplerKind="Normal", Texture=tex(t.get("NormalMap"), "NormalMap"))
    mask = g.node("TextureSample", ParameterName="AlbedoColorMaskTexture", SamplerKind="Linear",
                  Texture=tex(t.get("AlbedoColorMaskTexture"), "AlbedoColorMaskTexture"))
    rough_tex = g.node("TextureSample", ParameterName="Roughness", SamplerKind="Linear", Texture=tex(t.get("Roughness"), "Roughness"))

    # ベースカラー: c5 = pow(albedo, contrast) * brightness / c4 = c5 * AlbedoColor / マスクで c5 と c4 を混ぜる / 彩度を落とす
    c5 = g.binary("Multiply", g.binary("Power", albedo + ".RGB", g.scalar("AlbedoContrast", s.get("AlbedoContrast", 1.0))),
                  g.scalar("AlbedoBrightness", s.get("AlbedoBrightness", 1.0)))
    c4 = g.binary("Multiply", c5, g.vector("AlbedoColor", v.get("AlbedoColor", [1, 1, 1, 1])))
    # 静的スイッチ AlbedoColorMask は 0/1 のスカラで写す: off = c4(全面に色)、on = lerp(c5, c4, mask)
    mask_alpha = g.lerp(g.const(1.0), mask + ".RGB", g.scalar("AlbedoColorMask", flag(sw.get("AlbedoColorMask"))))
    c = g.lerp(c5, c4, mask_alpha)
    lum = g.binary("Dot", c, g.vec3(*LUMINANCE))
    base = g.lerp(c, lum, g.scalar("Desaturation", s.get("Desaturation", 0.0)))

    # 粗さ
    from_diffuse = g.binary("Dot", albedo + ".RGBA", g.vector("RoughnessFromDiffuseChannel", v.get("RoughnessFromDiffuseChannel", [1, 0, 0, 0]), "RGBA"))
    src = g.lerp(rough_tex + ".R", from_diffuse, g.scalar("RoughnessFromDiffuse", flag(sw.get("RoughnessFromDiffuse", True))))
    inv = g.lerp(src, g.one_minus(src), g.scalar("RoughnessInvert", flag(sw.get("RoughnessInvert"))))
    r = g.binary("Multiply", g.binary("Power", inv, g.scalar("RoughnessContrast", s.get("RoughnessContrast", 1.0))),
                 g.scalar("RoughnessBrightness", s.get("RoughnessBrightness", 1.0)))
    rough = g.lerp(g.scalar("RoughnessMin", s.get("RoughnessMin", 0.0)), g.scalar("RoughnessMax", s.get("RoughnessMax", 1.0)), r)

    g.link("Output.Base Color", base)
    g.link("Output.Roughness", rough)
    g.link("Output.Normal", normal + ".RGB")
    g.link("Output.Metallic", g.const(0.0))
    return g.spec()


def tiled_uv(g, tile_param, tile_value):
    uv = g.node("TextureCoordinate")
    return g.binary("Multiply", uv + ".UV", g.scalar(tile_param, tile_value))


def base_color_block(g, s, v, sw, albedo, mask):
    """01_01 / 01_06 / 01_05 で共通のベースカラー(明るさ・コントラスト・色マスク・彩度)。"""
    c5 = g.binary("Multiply", g.binary("Power", albedo + ".RGB", g.scalar("AlbedoContrast", s.get("AlbedoContrast", 1.0))),
                  g.scalar("AlbedoBrightness", s.get("AlbedoBrightness", 1.0)))
    c4 = g.binary("Multiply", c5, g.vector("AlbedoColor", v.get("AlbedoColor", [1, 1, 1, 1])))
    mask_alpha = g.lerp(g.const(1.0), mask + ".RGB", g.scalar("AlbedoColorMask", flag(sw.get("AlbedoColorMask"))))
    c = g.lerp(c5, c4, mask_alpha)
    lum = g.binary("Dot", c, g.vec3(*LUMINANCE))
    return g.lerp(c, lum, g.scalar("Desaturation", s.get("Desaturation", 0.0)))


def detail_normal_block(g, s, sw, t, tex, base_normal):
    """UseDetailNormal: 詳細法線を平らへ寄せ(lerp(n, (0,0,1), 1-強さ))、Reoriented Normal Mapping で重ねる
    (Barré-Brisebois & Hill 2012: t = b + (0,0,1), u = d * (-1,-1,1), r = t * dot(t,u) / t.z - u)。"""
    detail = g.node("TextureSample", ParameterName="DetailNormal", SamplerKind="Normal", Texture=tex(t.get("DetailNormal"), "DetailNormal"))
    g.link(detail + ".UV", tiled_uv(g, "DetailNormalTile", s.get("DetailNormalTile", 5.0)))
    flat = g.lerp(detail + ".RGB", g.vec3(0.0, 0.0, 1.0), g.one_minus(g.scalar("DetailNormalStrength", s.get("DetailNormalStrength", 1.0))))
    tt = g.binary("Add", base_normal, g.vec3(0.0, 0.0, 1.0))
    uu = g.binary("Multiply", flat, g.vec3(-1.0, -1.0, 1.0))
    tz = g.binary("Dot", tt, g.vec3(0.0, 0.0, 1.0))
    rnm = g.binary("Subtract", g.binary("Divide", g.binary("Multiply", tt, g.binary("Dot", tt, uu)), tz), uu)
    return g.lerp(base_normal, rnm, g.scalar("UseDetailNormal", flag(sw.get("UseDetailNormal"))))


def detail_roughness_block(g, s, v, sw, t, tex, rough):
    detail = g.node("TextureSample", ParameterName="DetailRoughness", SamplerKind="Linear", Texture=tex(t.get("DetailRoughness"), "DetailRoughness"))
    g.link(detail + ".UV", tiled_uv(g, "DetailRoughnessTile", s.get("DetailRoughnessTile", 5.0)))
    ch = g.binary("Dot", detail + ".RGBA", g.vector("DetailRoughnessChannel", v.get("DetailRoughnessChannel", [1, 0, 0, 0]), "RGBA"))
    d = g.binary("Multiply", g.binary("Power", ch, g.scalar("DetailRoughnessContrast", s.get("DetailRoughnessContrast", 1.0))),
                 g.scalar("DetailRoughnessBrightness", s.get("DetailRoughnessBrightness", 1.0)))
    offset = g.lerp(g.scalar("DetailRoughnessMin", s.get("DetailRoughnessMin", -0.1)), g.scalar("DetailRoughnessMax", s.get("DetailRoughnessMax", 0.1)), d)
    return g.binary("Add", rough, g.binary("Multiply", offset, g.scalar("UseDetailRoughness", flag(sw.get("UseDetailRoughness")))))


def recipe_base_01_06_rma(info, tex):
    """m_BaseMaterial_01_06_RMA: RMA パック(R=粗さ・G=金属・B=AO)・詳細法線・詳細粗さ・発光(マスク × 色 × 強さ)。
    写さないもの: 雨の濡れ(昼は MPC の WetnessIntensity = 0 で素通し)・明滅(Flickering。比較は静止画なので 1 とする)・
    Lantern(MPC_Lights の Intensity_Default_1 を掛ける。昼は 0 なので Lantern の MI は発光 0)。"""
    s, v, t, sw = info.get("scalars", {}), info.get("vectors", {}), info.get("textures", {}), info.get("switches", {})
    g = GraphBuilder()
    albedo = g.node("TextureSample", ParameterName="Albedo", SamplerKind="Color", Texture=tex(t.get("Albedo"), "Albedo"))
    normal = g.node("TextureSample", ParameterName="NormalMap", SamplerKind="Normal", Texture=tex(t.get("NormalMap"), "NormalMap"))
    rma = g.node("TextureSample", ParameterName="MasksRMA", SamplerKind="Linear", Texture=tex(t.get("MasksRMA"), "MasksRMA"))
    mask = g.node("TextureSample", ParameterName="AlbedoColorMaskTexture", SamplerKind="Linear",
                  Texture=tex(t.get("AlbedoColorMaskTexture"), "AlbedoColorMaskTexture"))
    emask = g.node("TextureSample", ParameterName="EmissiveMask", SamplerKind="Linear", Texture=tex(t.get("EmissiveMask"), "EmissiveMask"))

    base = base_color_block(g, s, v, sw, albedo, mask)
    r = g.binary("Multiply", g.binary("Power", rma + ".R", g.scalar("RoughnessContrast", s.get("RoughnessContrast", 1.0))),
                 g.scalar("RoughnessBrightness", s.get("RoughnessBrightness", 1.0)))
    rough = g.lerp(g.scalar("RoughnessMin", s.get("RoughnessMin", 0.0)), g.scalar("RoughnessMax", s.get("RoughnessMax", 1.0)), r)
    rough = detail_roughness_block(g, s, v, sw, t, tex, rough)
    ao_on = g.binary("Multiply", g.binary("Multiply", rma + ".B", g.scalar("AOContrast", s.get("AOContrast", 1.0))),
                     g.scalar("AOBrightness", s.get("AOBrightness", 1.0)))
    ao = g.lerp(g.const(1.0), ao_on, g.scalar("AO on/off", flag(sw.get("AO on/off"))))
    ecolor = g.vector("Emissive Color", v.get("Emissive Color", [0, 0, 0, 1]))
    lantern_off = 0.0 if flag(sw.get("Lantern")) else 1.0  # 昼は MPC = 0
    emissive = g.binary("Multiply", g.binary("Multiply", emask + ".RGB", ecolor),
                        g.scalar("EmissiveEnabled", flag(sw.get("Emissive")) * lantern_off))
    emissive = g.binary("Multiply", emissive, ecolor.replace(".RGB", ".A"))

    g.link("Output.Base Color", base)
    g.link("Output.Roughness", rough)
    g.link("Output.Metallic", rma + ".G")
    g.link("Output.Ambient Occlusion", ao)
    g.link("Output.Emissive", emissive)
    g.link("Output.Normal", detail_normal_block(g, s, sw, t, tex, normal + ".RGB"))
    return g.spec()


WATER_WPO_NOISE = "/Engine/Functions/Engine_MaterialFunctions02/ExampleContent/Textures/LowResBlurredNoise.LowResBlurredNoise"
WATER_FOAM_NOISE = "/Engine/MapTemplates/TilingNoise05.TilingNoise05"
# mf_ChaosMotion_01_01: 同じテクスチャを 4 か所(ずらし)から 4 方向(±0.1, ±0.1)× Time × Speed に流して足し、Divisor(既定 0.25)を掛ける
CHAOS_TAPS = [((0.0, 0.0), (0.1, 0.1)), ((0.4181, 0.3548), (-0.1, -0.1)),
              ((0.864861, 0.148384), (-0.1, 0.1)), ((0.65134, 0.751638), (0.1, -0.1))]


def mask2(g, x, r, gch):
    nid = g.node("ComponentMask", R=r, G=gch, B=False, A=False)
    g.link(nid + ".In", x)
    return nid + ".Out"


def unary_node(g, type_, x):
    nid = g.node(type_)
    g.link(nid + ".X", x)
    return nid + ".Out"


def vec2_param(g, name, value, first):
    """UE の VectorParameter を 2 成分ずつ使う(R,G = 1 つ目 / B,A = 2 つ目)ものを Zen の Vector2 定数で写す。"""
    v = color(value)
    x, y = (v[0], v[1]) if first else (v[2], v[3])
    return g.node("Vector2", X=x, Y=y) + ".Out"


def chaos_motion(g, sample, uv, time, speed):
    """mf_ChaosMotion_01_01 の写し。sample(uv) は 1 回分のテクスチャ参照(出力の文字列)を返す。"""
    t = g.binary("Multiply", time, speed)
    acc = None
    for offset, direction in CHAOS_TAPS:
        tap_uv = g.binary("Add", g.binary("Add", uv, g.node("Vector2", X=offset[0], Y=offset[1]) + ".Out"),
                          g.binary("Multiply", g.node("Vector2", X=direction[0], Y=direction[1]) + ".Out", t))
        value = sample(tap_uv)
        acc = value if acc is None else g.binary("Add", acc, value)
    return g.binary("Multiply", acc, g.const(0.25))


def decode_normal(g, encoded):
    """Normal の Texture Sample の値(符号化 0〜1。BC5 は B を持たない)→ 接線空間の単位ベクトル(xy × 2 − 1、z = √(1 − |xy|²))。"""
    xy = g.binary("Subtract", g.binary("Multiply", mask2(g, encoded, True, True), g.const(2.0)), g.const(1.0))
    z = g.binary("Power", unary_node(g, "Saturate", g.one_minus(g.binary("Dot", xy, xy))), g.const(0.5))
    return g.binary("Append", xy, z)


def encode_normal(g, n):
    """接線空間の法線 → Output.Normal が受ける符号化の値(n × 0.5 + 0.5。Zen は xy から z を復元する = PerturbNormalFromMap)。"""
    return g.binary("Add", g.binary("Multiply", unary_node(g, "Normalize", n), g.const(0.5)), g.const(0.5))


def rnm(g, base, detail):
    """BlendAngleCorrectedNormals の写し = Reoriented Normal Mapping(Barré-Brisebois & Hill 2012)。"""
    tt = g.binary("Add", base, g.vec3(0.0, 0.0, 1.0))
    uu = g.binary("Multiply", detail, g.vec3(-1.0, -1.0, 1.0))
    tz = g.binary("Dot", tt, g.vec3(0.0, 0.0, 1.0))
    return g.binary("Subtract", g.binary("Divide", g.binary("Multiply", tt, g.binary("Dot", tt, uu)), tz), uu)


def flatten(g, n, strength):
    """FlattenNormal の写し: lerp(n, (0,0,1), 1 − 強さ)。"""
    return g.lerp(n, g.vec3(0.0, 0.0, 1.0), g.one_minus(strength))


def recipe_river_water(info, tex):
    """m_RiverWater_01_01(UE では不透明の Default Lit。142 ノード)の写し(F-009)。
    - 共通: UV = UV0 × (Global Tiling X, Y)、T = Time × Global Speed。
    - 法線: Zen の Output.Normal は符号化した値(0〜1。xy から z を復元)を受けるので、サンプルを復号して計算し、最後に符号化する。
      小さな波の法線(Normal Texture)を 2 層。層 k の UV = UV × Tiling_k + T × Speed_k を mf_ChaosMotion(4 方向の平均。
      速さ = Normal Chaos Speed)に通し、FlattenNormal(強さ Normal k Strength)、2 層を角度補正の合成(RNM)で重ねる。
    - WPO: 頂点法線 × WPO Strength × pow(ChaosMotion(LowResBlurredNoise、層 1 の UV、速さ WPO Speed).R, 3)。
      Zen の Position Offset はオブジェクト空間・m(川の板はオブジェクトの +Y = 上なので (0, h, 0))。
    - ベースカラー: 泡 × 泡のマスク × Foam Color + Water Color + 空のキューブ(反射ベクトル)× CubeMap Color。
      泡 = pow(Desaturation((泡テクスチャ 2 層の平均), Foam Color Desaturation), Foam Color Contrast)。泡の UV は
      UV × Color Tiling_k + T × Color Global Speed × Color Speed_k + 歪み(Distortion 2 層の法線の xy × Color Distortion Strength)。
      泡のマスク = saturate(saturate(pow(ノイズ(泡 UV1 × Foam Mask Tiling).R × ノイズ(泡 UV2 × ...).R, 2) × 5) × Foam Mask Strength)。
    - 発光: 空のキューブ × CubeMap Color × CubeMap Emissive Strength × 露出の逆数。
    写さないもの: メッシュ距離場の項(岸辺の泡と UV のずらし。Zen に距離場が無い)、雨の波紋(雨のときだけ)、
    頂点カラーで泡を足す項(R − G。川の板の頂点カラーは全部白 = UE でも 0)、Refraction(不透明では効かない)。
    反射ベクトルは頂点法線で作る(UE はピクセル法線。波の強さ 0.15 なので差は小さい)。空のキューブは UE が書き出した .hdr を
    Zen の向き (-z, y, x) で引く(UE の向き u = (x, z, y)_Zen を、UE の .hdr を取り込んだキューブの (d.z, -d.x, d.y) = u から解く)。"""
    s, v, t = info.get("scalars", {}), info.get("vectors", {}), info.get("textures", {})
    g = GraphBuilder()
    uv0 = g.node("TextureCoordinate") + ".UV"
    gtile = g.binary("Append", g.scalar("Global Tiling X", s.get("Global Tiling X", 1.5)), g.scalar("Global Tiling Y", s.get("Global Tiling Y", 1.0)))
    uv = g.binary("Multiply", uv0, gtile)
    time = g.node("Time") + ".Time"
    tg = g.binary("Multiply", time, g.scalar("Global Speed", s.get("Global Speed", 0.5)))

    def sampler(param, kind, texture_path, role_param, out):
        def sample(sample_uv):
            nid = g.node("TextureSample", ParameterName=param, SamplerKind=kind, Texture=tex(texture_path, role_param))
            g.link(nid + ".UV", sample_uv)
            return nid + "." + out
        return sample

    # ---- 法線 ----
    normal_tex = t.get("Normal Texture")
    raw_normal_sample = sampler("Normal Texture", "Normal", normal_tex, "NormalMap", "RGB")

    def normal_sample(sample_uv):
        return decode_normal(g, raw_normal_sample(sample_uv))
    chaos_speed = g.scalar("Normal Chaos Speed", s.get("Normal Chaos Speed", 0.2))
    layers = []
    for k, (key, default) in enumerate((("Normal 1 Tiling and Speed", [1.0, 1.0, 0.01, -0.21]),
                                        ("Normal 2 Tiling and Speed", [-0.8, -1.05, 0.01, 0.25]))):
        value = v.get(key, default)
        layer_uv = g.binary("Add", g.binary("Multiply", uv, vec2_param(g, key, value, True)),
                            g.binary("Multiply", tg, vec2_param(g, key, value, False)))
        layers.append(layer_uv)
        n = chaos_motion(g, normal_sample, layer_uv, time, chaos_speed)
        strength = g.scalar(f"Normal {k + 1} Strength", s.get(f"Normal {k + 1} Strength", 0.5))
        layers[k] = (layer_uv, flatten(g, n, strength))
    g.link("Output.Normal", encode_normal(g, rnm(g, layers[0][1], layers[1][1])))

    # ---- WPO(頂点段: Texture Sample は mip 0 で引かれる) ----
    noise_sample = sampler("WPO Noise", "Linear", WATER_WPO_NOISE, "WPO Noise", "R")
    wave = chaos_motion(g, noise_sample, layers[0][0], time, g.scalar("WPO Speed", s.get("WPO Speed", 1.0)))
    height = g.binary("Multiply", g.binary("Power", wave, g.const(3.0)),
                      g.scalar("WPO Strength", s.get("WPO Strength", 50.0) * 0.01))  # cm → m
    g.link("Output.Position Offset", g.binary("Multiply", g.vec3(0.0, 1.0, 0.0), height))

    # ---- 泡の UV(歪みつき) ----
    distortion = []
    for k in range(2):
        dt = vec2_param(g, "Distortion Tiling", v.get("Distortion Tiling", [2, 2, 1, 1]), k == 0)
        ds = vec2_param(g, "Distortion Speed", v.get("Distortion Speed", [0.01, -0.3, -0.01, -0.4]), k == 0)
        sample = sampler(f"Distortion {k + 1} Texture", "Normal", t.get(f"Distortion {k + 1} Texture"), "DetailNormal", "RGB")
        d = decode_normal(g, sample(g.binary("Add", g.binary("Multiply", uv, dt), g.binary("Multiply", tg, ds))))
        default_strength = 0.5 if k == 0 else 0.2
        distortion.append(flatten(g, d, g.scalar(f"Distortion {k + 1} Strength", s.get(f"Distortion {k + 1} Strength", default_strength))))
    distort_xy = g.binary("Multiply", mask2(g, rnm(g, distortion[0], distortion[1]), True, True),
                          g.scalar("Color Distortion Strength", s.get("Color Distortion Strength", 0.1)))
    tc = g.binary("Multiply", tg, g.scalar("Color Global Speed", s.get("Color Global Speed", 2.0)))
    foam_uvs = []
    for k in range(2):
        ct = vec2_param(g, "Color Tiling", v.get("Color Tiling", [1, 1, -2, 2]), k == 0)
        cs = vec2_param(g, "Color Speed", v.get("Color Speed", [0.01, -0.1, -0.01, -0.16]), k == 0)
        foam_uvs.append(g.binary("Add", g.binary("Add", g.binary("Multiply", uv, ct), g.binary("Multiply", tc, cs)), distort_xy))

    # ---- 泡と泡のマスク ----
    c = [sampler(f"Color {k + 1} Texture", "Color", t.get(f"Color {k + 1} Texture"), "Albedo", "RGB")(foam_uvs[k]) for k in range(2)]
    avg = g.binary("Multiply", g.binary("Add", c[0], c[1]), g.const(0.5))
    lum = g.binary("Dot", avg, g.vec3(*LUMINANCE))
    foam = g.binary("Power", g.lerp(avg, lum, g.scalar("Foam Color Desaturation", s.get("Foam Color Desaturation", 1.0))),
                    g.scalar("Foam Color Contrast", s.get("Foam Color Contrast", 2.0)))
    mask_tiling = g.scalar("Foam Mask Tiling", s.get("Foam Mask Tiling", 0.1))
    noise = [sampler("Foam Mask Noise", "Color", WATER_FOAM_NOISE, "Albedo", "R")(g.binary("Multiply", foam_uvs[k], mask_tiling)) for k in range(2)]
    m = unary_node(g, "Saturate", g.binary("Multiply", g.binary("Power", g.binary("Multiply", noise[0], noise[1]), g.const(2.0)), g.const(5.0)))
    foam_mask = unary_node(g, "Saturate", g.binary("Multiply", m, g.scalar("Foam Mask Strength", s.get("Foam Mask Strength", 2.0))))

    # ---- 空のキューブ(反射ベクトル。頂点法線で作る) ----
    n_ws = g.node("VertexNormal") + ".XYZ"
    view = g.node("ViewDirection") + ".XYZ"
    refl = g.binary("Subtract", g.binary("Multiply", n_ws, g.binary("Multiply", g.binary("Dot", n_ws, view), g.const(2.0))), view)
    nid = g.node("ComponentMask", R=False, G=False, B=True, A=False)
    g.link(nid + ".In", refl)
    rz = nid + ".Out"
    ry = mask2(g, refl, False, True)
    rx = mask2(g, refl, True, False)
    cube_dir = g.binary("Append", g.binary("Append", g.binary("Multiply", rz, g.const(-1.0)), ry), rx)
    cube = g.node("TextureCubeSample", ParameterName="CubeMap Texture", SamplerKind="Color", Texture=tex(t.get("CubeMap Texture"), "CubeMap Texture"))
    g.link(cube + ".Direction", cube_dir)
    sky = g.binary("Multiply", cube + ".RGB", g.vector("CubeMap Color", v.get("CubeMap Color", [0.1, 0.1, 0.1, 1.0])))

    base = g.binary("Add", g.binary("Add", g.binary("Multiply", g.binary("Multiply", foam, foam_mask),
                                                      g.vector("Foam Color", v.get("Foam Color", [2.0, 2.0, 2.0, 0.0]))),
                                         g.vector("Water Color", v.get("Water Color", [0.0235, 0.0275, 0.0235, 1.0]))), sky)
    g.link("Output.Base Color", base)
    exposure = g.node("Exposure")
    g.link("Output.Emissive", g.binary("Multiply", g.binary("Multiply", sky, g.scalar("CubeMap Emissive Strength", s.get("CubeMap Emissive Strength", 0.2))),
                                       exposure + ".Inverse"))
    g.link("Output.Roughness", g.scalar("Roughness", s.get("Roughness", 0.05)))
    g.link("Output.Metallic", g.const(0.0))
    return g.spec()


WINDOW_TEXTURE = "/Game/Venice/BaseMaterials/BaseTextures_01/t_baseColor_01_01.t_baseColor_01_01"  # グラフに固定で埋め込まれている


def recipe_window(info, tex):
    """m_Window_01_01(不透明): ベースカラー = 固定テクスチャ × Color × 明るさ / 金属 0.5 / 粗さ = (1 - テクスチャの A) × 明るさ。"""
    s, v = info.get("scalars", {}), info.get("vectors", {})
    g = GraphBuilder()
    t = g.node("TextureSample", ParameterName="BaseTexture", SamplerKind="Color", Texture=tex(WINDOW_TEXTURE, "Albedo"))
    base = g.binary("Multiply", g.binary("Multiply", t + ".RGB", g.vector("Color", v.get("Color", [1, 1, 1, 1]))),
                    g.scalar("Albedo Brightness", s.get("Albedo Brightness", 0.7)))
    rough = g.binary("Multiply", g.one_minus(t + ".A"), g.scalar("Roughness_Brightness", s.get("Roughness_Brightness", 0.4)))
    g.link("Output.Base Color", base)
    g.link("Output.Roughness", rough)
    g.link("Output.Metallic", g.const(0.5))
    return g.spec()


def recipe_glass(info, tex):
    """m_Glass_01_01_transparent(半透明): ベースカラー = 固定テクスチャ × 明るさ / 粗さ = 明るさ(UE はマクロ変化テクスチャで揺らす)。
    不透明度 = lerp(Opacity, 1, saturate(pow(1 - |dot(視線, 頂点法線)|, Fresnel Exp) × Fresnel Strength))(UE と同じ式)。
    写さないもの: 屈折、マクロ変化。"""
    s = info.get("scalars", {})
    g = GraphBuilder()
    t = g.node("TextureSample", ParameterName="BaseTexture", SamplerKind="Color", Texture=tex(WINDOW_TEXTURE, "Albedo"))
    g.link("Output.Base Color", g.binary("Multiply", t + ".RGB", g.scalar("Albedo Brightness", s.get("Albedo Brightness", 0.7))))
    g.link("Output.Roughness", g.scalar("Roughness_Brightness", s.get("Roughness_Brightness", 0.4)))
    g.link("Output.Metallic", g.const(0.0))
    vdotn = g.binary("Dot", g.node("ViewDirection") + ".XYZ", g.node("VertexNormal") + ".XYZ")
    absn = g.node("Abs")
    g.link(absn + ".X", vdotn)
    fresnel = g.binary("Power", g.one_minus(absn + ".Out"), g.scalar("Fresnel Exp", s.get("Fresnel Exp", 3.0)))
    sat = g.node("Saturate")
    g.link(sat + ".X", g.binary("Multiply", fresnel, g.scalar("Fresnel Strength", s.get("Fresnel Strength", 1.0))))
    g.link("Output.Alpha", g.lerp(g.scalar("Opacity", s.get("Opacity", 0.5)), g.const(1.0), sat + ".Out"))  # Zen の不透明度の出力ピンは Alpha
    return g.spec(output={"BlendMode": "Translucent"})


BLINDS_TEXTURE = "/Game/Venice/Environment/Glass_01/t_Blinds_01_01_bc.t_Blinds_01_01_bc"  # 室内の窓のグラフに固定で埋め込み
INTERIOR_CUBEMAP = "/Game/Venice/Environment/Glass_01/t_InteriorCubemap_01_01_bc.t_InteriorCubemap_01_01_bc"  # TextureCube


def comp(g, v, c):
    """Float3 の 1 成分(c = "R" / "G" / "B")。"""
    m = g.node("ComponentMask", R=c == "R", G=c == "G", B=c == "B", A=False)
    g.link(m + ".In", v)
    return m + ".Out"


def unary(g, type_, x):
    nid = g.node(type_)
    g.link(nid + ".X", x)
    return nid + ".Out"


def interior_cubemap_uvw(g, uv, tiling):
    """UE の mf_InteriorCubemap(室内のキューブマップ。部屋の箱 [-1,1]^3 と視線の交点)を写したもの。
    UE の書き出しでピン名が崩れていた所(BreakOutFloat3Components の R/G/B が全部 "B" になっている)は、標準の式
    (min(min(x, y), z)・MakeFloat3(x, y, z))として読む。Randomize Rotation は既定の false(呼び出し側も渡していない)。"""
    f = unary(g, "Frac", g.binary("Multiply", uv, tiling))                    # n13 = frac(UVs × Tiling)
    p2 = g.binary("Subtract", g.binary("Multiply", f, g.node("Vector2", X=2.0, Y=-2.0) + ".Out"),
                  g.node("Vector2", X=1.0, Y=-1.0) + ".Out")                   # n17 = f × (2, −2) − (1, −1)
    start = g.binary("Append", p2, g.const(-1.0))                             # n18 = (n17, −1)
    to_tangent = g.node("TransformVector", Direction="WorldToTangent")        # n10 = World → Tangent(カメラへの向き)
    g.link(to_tangent + ".In", g.node("ViewDirection") + ".XYZ")
    d = g.binary("Multiply", g.vec3(-1.0, 1.0, 1.0), to_tangent + ".Out")     # n4
    inv = g.binary("Divide", g.const(1.0), d)                                 # n6 = 1 / n4
    dist = g.binary("Subtract", unary(g, "Abs", inv), g.binary("Multiply", inv, start))  # n8 = |n6| − n6 × n18
    t = g.binary("Min", g.binary("Min", comp(g, dist, "R"), comp(g, dist, "G")), comp(g, dist, "B"))  # n25
    return g.binary("Add", g.binary("Multiply", t, d), start)                 # n19 = t × n4 + n18


def recipe_window_interiors(info, tex):
    """m_Window_01_01_Interiors(不透明): 窓のベースカラー + ブラインド、発光 = 室内のキューブマップ(インテリアマッピング)。
    写さないもの: 雨の濡れ(MF_RainWetness)。MPC_Lights_01_01 の Intensity_Default_1 は BP_Lights_01_01 が BeginPlay で 1 にする
    (PIE で撮った UE の比較画像と同じ)= スカラ 1 で写す。LevelInstancesRandom は false(両 MI とも)の枝だけ写す。
    軸: UE の (x, y, z) → Zen の (x, z, y)。UE の 120 cm → 1.2 m。
    キューブマップは mf_InteriorCubemap の出力(uvw)の水平 2 成分の符号を反転した (-x, y, -z) で引く(UE が書き出した .hdr を
    Zen で取り込んだキューブに対して)。確かめ方(2026-10-09): 1 m 四方の同じ平面(make_test_plane.py)を UE(ue_capture.py --new-level
    --spawn-mesh)と Zen に置き、乱数を 0 にそろえ、本物の室内キューブで 5 方向から撮って画素を比べた。
    (-x, y, -z) = 平均差 0.009、そのまま = 0.037、書き出しの写像の逆 (-y, z, x) = 0.053。
    注意: 向きの確認用の画像(CubemapAxes)を UE に取り込んで比べると、UE の取り込みの写像が書き出しの逆とは限らないので結論を誤る
    (実際に一度誤った)。比べるときは UE 側は本物のアセットのままにする。"""
    s, v = info.get("scalars", {}), info.get("vectors", {})
    g = GraphBuilder()
    t = g.node("TextureSample", ParameterName="BaseTexture", SamplerKind="Color", Texture=tex(WINDOW_TEXTURE, "Albedo"))
    base = g.binary("Multiply", g.binary("Multiply", t + ".RGB", g.vector("Color", v.get("Color", [1, 1, 1, 1]))),
                    g.scalar("Albedo Brightness", s.get("Albedo Brightness", 0.7)))
    rough = g.binary("Multiply", g.one_minus(t + ".A"), g.scalar("Roughness_Brightness", s.get("Roughness_Brightness", 0.4)))

    # オブジェクト空間の位置と範囲(UE: TransformPosition World → Instance、InstanceLocalBoundsCenter / Extent)
    local = g.node("TransformPosition", Direction="WorldToObject")
    g.link(local + ".In", g.node("WorldPosition") + ".XYZ")
    bounds = g.node("ObjectBounds")
    lo = g.binary("Subtract", bounds + ".Center", bounds + ".Extent")
    n24 = g.binary("Divide", g.binary("Subtract", local + ".Out", lo), g.binary("Multiply", bounds + ".Extent", g.const(2.0)))

    # 部屋ごとの乱数(UE: frac(sin(PerInstanceRandom + dot(ObjectPivotPoint, (13, 78, 6))) × 2)。位置の単位・軸が違うので
    # 値は UE と一致しない = 「部屋ごとに違う」性質だけ写す)
    rnd = g.node("PerInstanceRandom") + ".Random"
    pivot = g.binary("Dot", g.node("ObjectPosition") + ".XYZ", g.vec3(13.0, 78.0, 6.0))
    n69 = unary(g, "Frac", g.binary("Multiply", unary(g, "Sin", g.binary("Add", rnd, pivot)), g.const(2.0)))

    # ブラインド: UV = −(n24.x, n24.上)、上下の位置で切る(ceil(n24.上 − n69))
    blind_uv = g.binary("Append", g.binary("Multiply", comp(g, n24, "R"), g.const(-1.0)),
                        g.binary("Multiply", comp(g, n24, "G"), g.const(-1.0)))
    blinds = g.node("TextureSample", ParameterName="Blinds", SamplerKind="Color", Texture=tex(BLINDS_TEXTURE, "Blinds"))
    g.link(blinds + ".UV", blind_uv)
    n16 = g.binary("Multiply", blinds + ".A", unary(g, "Ceil", g.binary("Subtract", comp(g, n24, "G"), n69)))
    n12 = g.binary("Multiply", g.binary("Multiply", blinds + ".RGB", n16), g.scalar("Blinds Brightness", s.get("Blinds Brightness", 0.2)))
    g.link("Output.Base Color", g.binary("Add", base, n12))
    g.link("Output.Roughness", rough)
    g.link("Output.Metallic", g.const(0.5))

    # 室内: 部屋の中の位置(UE: (local − (center − 120)) / 240 の x と 1 − 上)+ 0.5 を mf_InteriorCubemap へ(Tiling 0.5)
    n58 = g.binary("Divide", g.binary("Subtract", local + ".Out", g.binary("Subtract", bounds + ".Center", g.const(1.2))), g.const(2.4))
    room_uv = g.binary("Add", g.binary("Append", comp(g, n58, "R"), g.one_minus(comp(g, n58, "G"))), g.const(0.5))
    uvw = interior_cubemap_uvw(g, room_uv, g.const(0.5))
    cube = g.node("TextureCubeSample", ParameterName="InteriorCubemap", SamplerKind="Color", Texture=tex(INTERIOR_CUBEMAP, "InteriorCubemap"))
    g.link(cube + ".Direction", g.binary("Multiply", uvw, g.vec3(-1.0, 1.0, -1.0)))
    # 彩度: Desaturation(色, −frac(sin(乱数) × 27.876))(負 = 彩度を上げる)
    lum = g.binary("Dot", cube + ".RGB", g.vec3(*LUMINANCE))
    desat_f = g.binary("Multiply", unary(g, "Frac", g.binary("Multiply", unary(g, "Sin", rnd), g.const(27.876018524169922))), g.const(-1.0))
    desat = g.lerp(cube + ".RGB", lum, desat_f)
    bright = g.scalar("CubeMap Brightness", s.get("CubeMap Brightness", 1.0))
    level = g.lerp(g.binary("Multiply", bright, g.const(0.2)), bright,
                   unary(g, "Frac", g.binary("Multiply", unary(g, "Sin", rnd), g.const(5.757005214691162))))
    on = g.binary("Step", rnd, g.scalar("CubeMap On/Off Random", s.get("CubeMap On/Off Random", 0.8)))  # UE Step(Y = 乱数, X = 確率)
    n35 = g.binary("Multiply", g.binary("Multiply", desat, g.binary("Multiply", level, on)), g.one_minus(n16))
    exposure = g.node("Exposure")
    emissive = g.binary("Multiply", g.binary("Multiply", n35, exposure + ".Inverse"), g.scalar("Intensity_Default_1", 1.0))
    g.link("Output.Emissive", emissive)
    return g.spec()


RECIPES = {"m_BaseMaterial_01_01": recipe_base_01_01, "m_BaseMaterial_01_06_RMA": recipe_base_01_06_rma,
           "m_RiverWater_01_01": recipe_river_water, "m_Window_01_01": recipe_window,
           "m_Glass_01_01_transparent": recipe_glass, "m_Window_01_01_Interiors": recipe_window_interiors}
# 追加で取り込むテクスチャの役割(Zen の Compression)。パラメータ名で決める
EXTRA_TEXTURE_ROLE = {"AlbedoColorMaskTexture": "PackedMask", "Roughness": "PackedMask", "MasksRMA": "PackedMask",
                      "EmissiveMask": "PackedMask", "DetailRoughness": "PackedMask", "DetailNormal": "NormalMap",
                      "WPO Noise": "PackedMask"}


def run_zen(zen, project, args, check=True):
    cmd = [zen, "--project", project, "--cook-tools-config", "debug", "--json"] + args
    p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    try:
        env = json.loads(p.stdout)
    except json.JSONDecodeError:
        env = {"ok": False, "error": {"message": (p.stdout + p.stderr)[-800:]}}
    if check and not env.get("ok"):
        raise RuntimeError(f"zen {' '.join(args[:3])} failed: {json.dumps(env.get('error'), ensure_ascii=False)[:800]}")
    return env


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--package", required=True)
    ap.add_argument("--project", required=True)
    ap.add_argument("--folder", required=True, help="取り込み先の仮想フォルダ(PL_ と scene/ がある所)")
    ap.add_argument("--only", nargs="*", help="この親マテリアルだけ")
    ap.add_argument("--limit", type=int, default=0, help="先頭 N 個だけ(試験用)")
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    engine = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    zen = os.path.join(engine, "Sources", "Editor", "ZenEditor.CLI", "bin", "Debug", "net10.0", "zen.exe")
    if not os.path.exists(zen):
        sys.exit(f"見つからない: {zen}")
    project_dir = os.path.dirname(os.path.abspath(args.project))
    scene_dir = os.path.join(project_dir, "Assets", *args.folder.strip("/").split("/")[1:], "scene")
    if not os.path.isdir(scene_dir):
        sys.exit(f"取り込み先が無い: {scene_dir}")

    pkg = args.package
    materials = json.load(open(os.path.join(pkg, "materials.json"), encoding="utf-8"))
    textures = json.load(open(os.path.join(pkg, "textures.json"), encoding="utf-8"))
    # グラフに固定で埋め込まれたテクスチャ(ue_export_textures.py の書き出し。TextureCube は緯度経度の .hdr)を足す
    extra_file = os.path.join(pkg, "extra_textures.json")
    if os.path.exists(extra_file):
        for k, val in json.load(open(extra_file, encoding="utf-8")).get("textures", {}).items():
            if "file" not in textures.get(k, {}):
                textures[k] = val
    report = {"applied": [], "skipped_root": {}, "missing_material_asset": [], "missing_texture": [], "imported_textures": [], "errors": []}

    existing = {os.path.splitext(f)[0] for f in os.listdir(scene_dir)}
    extra_dir_virtual = args.folder.rstrip("/") + "/ue_textures"
    extra_dir = os.path.join(project_dir, "Assets", *args.folder.strip("/").split("/")[1:], "ue_textures")
    imported = {os.path.splitext(f)[0] for f in os.listdir(extra_dir)} if os.path.isdir(extra_dir) else set()
    roles_set = {}

    def tex(ue_path, param):
        """UE のテクスチャ → Zen の仮想パス。glTF で入ったもの(scene/)を優先し、無ければ ue_textures/ へ取り込む。"""
        if not ue_path:
            return ""
        info = textures.get(ue_path, {})
        if "file" not in info:
            report["missing_texture"].append({"texture": ue_path, "param": param, "reason": "PNG に書き出せていない"})
            return ""
        stem = os.path.splitext(os.path.basename(info["file"]))[0]
        if param in ("NormalMap",) and (stem + "_gl") in existing:
            return f"{args.folder.rstrip('/')}/scene/{stem}_gl"
        if stem in existing and param not in EXTRA_TEXTURE_ROLE:
            return f"{args.folder.rstrip('/')}/scene/{stem}"
        if args.dry_run:
            return f"{extra_dir_virtual}/{stem}"
        if stem not in imported:
            os.makedirs(extra_dir, exist_ok=True)  # 無いフォルダへの assets import は理由なしで失敗する(Findings F-012)
            run_zen(zen, args.project, ["assets", "import", extra_dir_virtual, os.path.abspath(os.path.join(pkg, info["file"]))])
            imported.add(stem)
            report["imported_textures"].append({"texture": ue_path, "as": f"{extra_dir_virtual}/{stem}"})
        # 役割(圧縮 = sRGB かどうか)は既に取り込んであっても毎回当てる(PNG の既定は sRGB のベースカラー)
        role = EXTRA_TEXTURE_ROLE.get(param)
        if role and roles_set.get(stem) != role:
            if stem in roles_set:
                report["errors"].append({"texture": ue_path, "error": f"役割が衝突: {roles_set[stem]} と {role}"})
            run_zen(zen, args.project, ["texture", "set", f"{extra_dir_virtual}/{stem}", "--values", json.dumps({"Compression": role})])
            roles_set[stem] = role
        return f"{extra_dir_virtual}/{stem}"

    count = 0
    for ue_path, info in sorted(materials.items()):
        root = leaf(info.get("root"))
        if args.only and root not in args.only:
            continue
        recipe = RECIPES.get(root)
        if recipe is None:
            report["skipped_root"].setdefault(root, []).append(leaf(ue_path))
            continue
        name = "M_" + re.sub(r"[^A-Za-z0-9_]", "_", leaf(ue_path))
        if name not in existing:
            report["missing_material_asset"].append({"material": ue_path, "expected": name})
            continue
        if args.limit and count >= args.limit:
            break
        count += 1
        try:
            graph = recipe(info, tex)
            graph_file = os.path.join(pkg, "zen_material_graphs", name + ".json")
            os.makedirs(os.path.dirname(graph_file), exist_ok=True)
            with open(graph_file, "w", encoding="utf-8") as f:
                json.dump(graph, f, ensure_ascii=False, indent=1)
            if not args.dry_run:
                run_zen(zen, args.project, ["material", "create", f"{args.folder.rstrip('/')}/scene/{name}", "--replace",
                                            "--graph-file", os.path.abspath(graph_file)])
                # material create は型を検査しない(cook で初めて型エラーになる。Findings F-016)ので、ここで cook まで通す
                run_zen(zen, args.project, ["cook", f"{args.folder.rstrip('/')}/scene/{name}.znasset", "--runtime"])
            report["applied"].append({"material": ue_path, "zen": name, "root": root})
            print(f"{name}: ok", flush=True)
        except Exception as e:
            report["errors"].append({"material": ue_path, "error": str(e)})
            print(f"{name}: {e}", flush=True)

    with open(os.path.join(pkg, "zen_materials_report.json"), "w", encoding="utf-8") as f:
        json.dump(report, f, ensure_ascii=False, indent=1)
    print(json.dumps({k: (len(v) if isinstance(v, (list, dict)) else v) for k, v in report.items()}, ensure_ascii=False))
    if report["errors"]:
        sys.exit(1)


if __name__ == "__main__":
    main()
