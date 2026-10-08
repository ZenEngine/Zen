# /// script
# requires-python = ">=3.11"
# ///
"""UE の太陽・大気の値を Zen のレベルへ写し、比較用の固定露出を置く(Docs/Design/UeSceneComparison.md P3)。

    Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/UeSceneExport/apply_zen_lighting.py \\
        --inventory <inventory.json> --basis <gltf/build_report.json> --project <.znproj> --level /Game/.../PL_X.znasset --ev 14 [--dry-run]

- 太陽: UE の DirectionalLight の回転(進む向き = 前方 +X)を build_report の P で Zen へ写し、Zen の「回転 × (0,0,-1) = 進む向き」になる
  四元数を作る。強さ(lux)はそのまま。色 = light_color(sRGB → 線形)× 色温度の色(Zen に色温度の項目が無いので換算して掛ける)。
  光源の角度は UE が直径(light_source_angle)、Zen が半径(_angularRadiusDegrees)。
- 大気: UE の SkyAtmosphere の高さ・Rayleigh / Mie の高さ・地面の反射率を Zen の SkyAtmosphereComponent へ。
- 露出: レベルには置かない(F-013)。撮影時に zen_capture.py --neutral-ev で固定する。--ev は記録用。
写せないもの(SkyLight の強さ・雲・高さフォグ)は report に残す。
"""

import argparse
import json
import math
import os
import subprocess
import sys


def kelvin_to_linear_srgb(kelvin):
    """黒体の色(CIE 1931 の Planck 軌跡の近似: Kim et al. 2002)→ 線形 sRGB。輝度 Y = 1 に正規化する(未確認の前提: UE も輝度を保つ)。"""
    t = float(kelvin)
    if t <= 4000:
        x = -0.2661239e9 / t**3 - 0.2343589e6 / t**2 + 0.8776956e3 / t + 0.179910
    else:
        x = -3.0258469e9 / t**3 + 2.1070379e6 / t**2 + 0.2226347e3 / t + 0.240390
    if t <= 2222:
        y = -1.1063814 * x**3 - 1.34811020 * x**2 + 2.18555832 * x - 0.20219683
    elif t <= 4000:
        y = -0.9549476 * x**3 - 1.37418593 * x**2 + 2.09137015 * x - 0.16748867
    else:
        y = 3.0817580 * x**3 - 5.87338670 * x**2 + 3.75112997 * x - 0.37001483
    X, Y, Z = x / y, 1.0, (1.0 - x - y) / y
    r = 3.2404542 * X - 1.5371385 * Y - 0.4985314 * Z
    g = -0.9692660 * X + 1.8760108 * Y + 0.0415560 * Z
    b = 0.0556434 * X - 0.2040259 * Y + 1.0572252 * Z
    rgb = [max(0.0, c) for c in (r, g, b)]
    lum = 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2]
    return [c / lum for c in rgb]


def srgb_to_linear(c):
    c = c / 255.0
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def quat_from_to(a, b):
    """a を b へ回す最短の四元数 (x, y, z, w)。"""
    ax, ay, az = a
    bx, by, bz = b
    d = ax * bx + ay * by + az * bz
    cx, cy, cz = ay * bz - az * by, az * bx - ax * bz, ax * by - ay * bx
    if d < -0.999999:
        return (1.0, 0.0, 0.0, 0.0) if abs(ax) < 0.9 else (0.0, 1.0, 0.0, 0.0)
    q = (cx, cy, cz, 1.0 + d)
    n = math.sqrt(sum(v * v for v in q))
    return tuple(v / n for v in q)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--inventory", required=True)
    ap.add_argument("--basis", required=True)
    ap.add_argument("--project", required=True)
    ap.add_argument("--level", required=True)
    ap.add_argument("--ev", type=float, required=True, help="固定露出の EV100(UE 側の撮影と同じ値)")
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    engine = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    zen = os.path.join(engine, "Sources", "Editor", "ZenEditor.CLI", "bin", "Debug", "net10.0", "zen.exe")
    if not os.path.exists(zen):
        sys.exit(f"見つからない: {zen}")

    def run(cmd_args):
        cmd = [zen, "--project", args.project, "--json"] + cmd_args
        if args.dry_run and cmd_args[:2] in (["level", "set"], ["level", "component"], ["level", "entity"]) and cmd_args[2] != "list":
            print("DRY", " ".join(cmd_args)[:300])
            return {"ok": True, "result": {}}
        p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
        env = json.loads(p.stdout) if p.stdout.strip().startswith("{") else {"ok": False, "error": {"message": p.stdout + p.stderr}}
        if not env.get("ok"):
            raise RuntimeError(f"zen {' '.join(cmd_args[:3])}: {json.dumps(env.get('error'), ensure_ascii=False)[:600]}")
        return env

    def find(type_name):
        env = run(["level", "entity", "list", args.level, "--type", type_name, "--components"])
        r = env.get("result") or {}
        return r.get("entities") or r.get("items") or []

    inv = json.load(open(args.inventory, encoding="utf-8"))
    p = json.load(open(args.basis, encoding="utf-8"))["basis"]["P"]
    report = {"unsupported": []}

    comps = {}
    for e in inv["environment"]:
        for c in e["components"]:
            comps.setdefault(c["class"], c["props"])
    sun = comps["DirectionalLightComponent"]
    sky = comps.get("SkyAtmosphereComponent")
    sun_light = next(l for l in inv["lights"] if l["class"] == "DirectionalLightComponent")

    # 太陽の向き
    rot = sun["relative_rotation"]
    pitch, yaw = math.radians(rot["pitch"]), math.radians(rot["yaw"])
    f_ue = [math.cos(pitch) * math.cos(yaw), math.cos(pitch) * math.sin(yaw), math.sin(pitch)]
    d = [sum(p[i][k] * f_ue[k] for k in range(3)) for i in range(3)]
    q = quat_from_to((0.0, 0.0, -1.0), d)
    # 色
    lc = sun_light["light_color"]
    color = [srgb_to_linear(lc["r"]), srgb_to_linear(lc["g"]), srgb_to_linear(lc["b"])]
    if sun_light.get("use_temperature"):
        k = kelvin_to_linear_srgb(sun_light["temperature"])
        color = [color[i] * k[i] for i in range(3)]
    sun_values = {"_intensity": sun_light["intensity"], "_color": {"_r": color[0], "_g": color[1], "_b": color[2], "_a": 1.0},
                  "_angularRadiusDegrees": sun_light["light_source_angle"] / 2.0}
    report["sun"] = {"direction_zen": d, "rotation": q, **sun_values}

    sun_entity = find("DirectionalLightComponent")
    if len(sun_entity) != 1:
        sys.exit(f"太陽がちょうど 1 つではない: {len(sun_entity)}")
    eid = str(sun_entity[0]["id"])
    run(["level", "set", args.level, eid, "TransformComponent", json.dumps({"_rotation": {"_x": q[0], "_y": q[1], "_z": q[2], "_w": q[3]}})])
    run(["level", "set", args.level, eid, "DirectionalLightComponent", json.dumps(sun_values)])

    # 大気
    if sky:
        g = sky["ground_albedo"]
        sky_values = {"_topRadiusKm": sky["bottom_radius"] + sky["atmosphere_height"],
                      "_bottomRadiusKm": sky["bottom_radius"],
                      "_rayleighScaleHeightKm": sky["rayleigh_exponential_distribution"],
                      "_mieScaleHeightKm": sky["mie_exponential_distribution"],
                      "_miePhaseG": sky["mie_anisotropy"],
                      "_multipleScatteringFactor": sky["multi_scattering_factor"],
                      "_groundAlbedo": {"_r": srgb_to_linear(g["r"]), "_g": srgb_to_linear(g["g"]), "_b": srgb_to_linear(g["b"]), "_a": 1.0}}
        sky_entity = find("SkyAtmosphereComponent")
        if len(sky_entity) == 1:
            run(["level", "set", args.level, str(sky_entity[0]["id"]), "SkyAtmosphereComponent", json.dumps(sky_values)])
            report["sky"] = sky_values
        else:
            report["unsupported"].append(f"SkyAtmosphere の entity が {len(sky_entity)} 個")
    report["unsupported"] += ["SkyLight(Zen に無い。空の光は大気から)", "VolumetricCloud(方式が違う)", "ExponentialHeightFog(未対応)"]

    # 固定露出はレベルに置かない: ExposureEffect(RenderIntegration の型)を含むレベルは CLI の cook が「未知の型」で失敗する
    # (Findings F-013)。撮影側(zen_capture.py --neutral-ev)が r.AutoExposure 0 + r.AutoExposure.Compensation で固定する。
    report["exposure"] = {"ev100": args.ev, "how": "zen_capture.py --neutral-ev で CVar から固定する"}
    print(json.dumps(report, ensure_ascii=False, indent=1))


if __name__ == "__main__":
    main()
