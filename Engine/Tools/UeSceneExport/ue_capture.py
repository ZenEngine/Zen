# UE で比較用の画像を撮る(Docs/Design/UeSceneComparison.md §4.3)。
#
# 描画が要るのでコマンドレットではなくエディタで動かす(UE の公開 Python API だけを使う):
#   UnrealEditor.exe <uproject> -ExecCmds="py <this.py> --map /Game/... --cameras <cameras.json> --out <dir> [--res 1920x1080] [--warmup 600]"
# 終わるとエディタを閉じる。人が開いているエディタとは別のプロセスで動かす。
#
# cameras.json: [{"name": "c01", "location_cm": [x, y, z], "rotation_deg": [pitch, yaw, roll], "fov_h_deg": 90}](UE のワールド座標)
# 出力(<out>/<camera>/): base_color / world_normal / scene_color_hdr(SceneCapture2D・float の RT を書き出す)と lit.png(最終画像)
# --neutral-ev X: 中立モード(露出を EV100 = X に固定・ブルーム等を切る。neutral_settings)。省略すると作者の設定のまま。
# --mpc <MPC のパス> <名前>=<値>: 撮る前にエディタのワールドの MaterialParameterCollection のスカラを設定する(繰り返し可)。
#   エディタのワールドでは BeginPlay が走らないので、ブループリントが PIE で設定する値(例 MPC_Lights_01_01 の
#   Intensity_Default_1 = 室内の灯り)はここで与える。
# --mi <MI のパス> <名前>=<値>: 撮る前に MaterialInstanceConstant のスカラを変える(繰り返し可)。このプロセスの中だけで、
#   ディスクには保存しない(人が開いているエディタのアセットは変わらない)。比較のための条件をそろえる用。
# --replace-texture <テクスチャのパス> <画像ファイル>: そのテクスチャを画像ファイルで取り込み直してから撮る(このプロセスの中だけ。
#   保存しない)。マテリアルのグラフに埋め込まれたテクスチャを、向きの確認用の画像(CubemapAxes.hdr など)に替える用。
# --new-level: --map の代わりに空のレベル(保存しない)で撮る。
# --spawn-mesh <メッシュのファイル> <マテリアルのパス>: メッシュ(glTF 等)を取り込み(保存しない)、原点に回転なしで置いて
#   マテリアルを当てる(繰り返し可)。同じ平面を UE と Zen に置いてマテリアルを比べる用。
# --spawn-decal <マテリアル> <x:y:z(cm)> <pitch:yaw:roll(度)> <decal_size x:y:z>: DecalActor を置く(繰り返し可。保存しない)。
#   デカールの向き・大きさ・UV の写し方を Zen と同じ平面で比べる用。
# --mi-file <json>: --mi と同じものを [{"mi": パス, "name": 名前, "value": 値}, ...] で渡す(名前に空白があるとき)。
# 失敗は capture_report.json に残す。

import json
import os
import sys
import traceback

import unreal

STATE = {}
ERRORS = []

SOURCES = [
    ("base_color", "SCS_BASE_COLOR"),
    ("world_normal", "SCS_NORMAL"),
    ("scene_color_hdr", "SCS_SCENE_COLOR_HDR"),
]


def parse_args(argv):
    args = {"map": None, "cameras": None, "out": None, "res": (1920, 1080), "warmup": 600, "settle": 120, "neutral_ev": None,
            "mpc": [], "mi": [], "replace_texture": [], "new_level": False, "spawn_mesh": [],
            "spawn_decal": []}
    i = 0
    while i < len(argv):
        a = argv[i]
        if a in ("--map", "--cameras", "--out"):
            args[a[2:]] = argv[i + 1]
            i += 2
        elif a == "--res":
            w, h = argv[i + 1].lower().split("x")
            args["res"] = (int(w), int(h))
            i += 2
        elif a == "--neutral-ev":
            args["neutral_ev"] = float(argv[i + 1])
            i += 2
        elif a in ("--mpc", "--mi"):
            name, value = argv[i + 2].split("=")
            args[a[2:]].append((argv[i + 1], name, float(value)))
            i += 3
        elif a == "--new-level":
            args["new_level"] = True
            i += 1
        elif a == "--spawn-decal":
            # 区切りは ":"(-ExecCmds はカンマでコマンドを分けるので "," は使えない)
            args["spawn_decal"].append((argv[i + 1], [float(v) for v in argv[i + 2].split(":")],
                                        [float(v) for v in argv[i + 3].split(":")], [float(v) for v in argv[i + 4].split(":")]))
            i += 5
        elif a == "--spawn-mesh":
            args["spawn_mesh"].append((argv[i + 1], argv[i + 2]))
            i += 3
        elif a == "--replace-texture":
            args["replace_texture"].append((argv[i + 1], argv[i + 2]))
            i += 3
        elif a == "--mi-file":
            with open(argv[i + 1], encoding="utf-8") as f:
                args["mi"].extend((e["mi"], e["name"], float(e["value"])) for e in json.load(f))
            i += 2
        elif a in ("--warmup", "--settle"):
            args[a[2:]] = int(argv[i + 1])
            i += 2
        else:
            raise SystemExit(f"不明な引数: {a}")
    for k in ("cameras", "out") if args["new_level"] else ("map", "cameras", "out"):
        if not args[k]:
            raise SystemExit("usage: ue_capture.py --map /Game/... --cameras <cameras.json> --out <dir>")
    return args


def world():
    return unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()


def console(cmd):
    unreal.SystemLibrary.execute_console_command(world(), cmd)


def spawn(cls, cam):
    loc = unreal.Vector(*cam["location_cm"])
    p, y, r = cam["rotation_deg"]
    rot = unreal.Rotator(roll=r, pitch=p, yaw=y)
    return unreal.get_editor_subsystem(unreal.EditorActorSubsystem).spawn_actor_from_class(cls, loc, rot, True)


def neutral_settings(ev):
    """中立モードの後処理: 露出を EV100 に固定(ヒストグラムの最小 = 最大。ExtendDefaultLuminanceRange が有効なので EV100 単位)、
    ブルーム・ビネット・モーションブラー・グレイン・色収差・レンズフレアを切り、ローカル露出を中立にする。"""
    st = unreal.PostProcessSettings()
    values = {"auto_exposure_method": unreal.AutoExposureMethod.AEM_HISTOGRAM,
              "auto_exposure_min_brightness": ev, "auto_exposure_max_brightness": ev, "auto_exposure_bias": 0.0,
              "bloom_intensity": 0.0, "vignette_intensity": 0.0, "motion_blur_amount": 0.0, "film_grain_intensity": 0.0,
              "scene_fringe_intensity": 0.0, "lens_flare_intensity": 0.0,
              "local_exposure_highlight_contrast_scale": 1.0, "local_exposure_shadow_contrast_scale": 1.0}
    for k, v in values.items():
        try:
            st.set_editor_property(k, v)
            st.set_editor_property("override_" + k, True)
        except Exception as e:
            ERRORS.append({"what": "neutral " + k, "error": f"{type(e).__name__}: {e}"})
    return st


def spawn_neutral_volume(ev):
    vol = unreal.get_editor_subsystem(unreal.EditorActorSubsystem).spawn_actor_from_class(
        unreal.PostProcessVolume, unreal.Vector(0, 0, 0), unreal.Rotator(0, 0, 0), True)
    vol.set_editor_property("unbound", True)
    vol.set_editor_property("priority", 100000.0)
    vol.set_editor_property("blend_weight", 1.0)
    vol.set_editor_property("settings", neutral_settings(ev))
    return vol


def capture_buffers(cam, out_dir, res):
    actor = spawn(unreal.SceneCapture2D, cam)
    comp = actor.get_editor_property("capture_component2d")
    comp.set_editor_property("fov_angle", cam["fov_h_deg"])
    comp.set_editor_property("capture_every_frame", False)
    comp.set_editor_property("capture_on_movement", False)
    if STATE["args"]["neutral_ev"] is not None:
        comp.set_editor_property("post_process_settings", neutral_settings(STATE["args"]["neutral_ev"]))
        comp.set_editor_property("post_process_blend_weight", 1.0)
    for name, source in SOURCES:
        try:
            rt = unreal.RenderingLibrary.create_render_target2d(world(), res[0], res[1],
                                                                unreal.TextureRenderTargetFormat.RTF_RGBA32F,
                                                                unreal.LinearColor(0, 0, 0, 0), False)
            comp.set_editor_property("texture_target", rt)
            comp.set_editor_property("capture_source", getattr(unreal.SceneCaptureSource, source))
            comp.capture_scene()
            unreal.RenderingLibrary.export_render_target(world(), rt, out_dir, name)
        except Exception as e:
            ERRORS.append({"camera": cam["name"], "what": name, "error": f"{type(e).__name__}: {e}"})
    unreal.get_editor_subsystem(unreal.EditorActorSubsystem).destroy_actor(actor)


def capture_lit(cam, out_dir, res):
    actor = spawn(unreal.CameraActor, cam)
    cc = actor.get_editor_property("camera_component")
    cc.set_editor_property("field_of_view", cam["fov_h_deg"])
    cc.set_editor_property("aspect_ratio", res[0] / res[1])
    cc.set_editor_property("constrain_aspect_ratio", True)
    STATE["lit_actor"] = actor
    unreal.AutomationLibrary.take_high_res_screenshot(res[0], res[1], os.path.join(out_dir, "lit.png"), actor,
                                                      False, False, unreal.ComparisonTolerance.LOW, "", 0.0, True)


def finish():
    with open(os.path.join(STATE["args"]["out"], "capture_report.json"), "w", encoding="utf-8") as f:
        json.dump({"errors": ERRORS, "cameras": [c["name"] for c in STATE["cameras"]]}, f, ensure_ascii=False, indent=1)
    unreal.unregister_slate_post_tick_callback(STATE["handle"])
    unreal.log("[ue_capture] done")
    unreal.SystemLibrary.quit_editor()


def tick(_dt):
    try:
        STATE["frame"] += 1
        f = STATE["frame"]
        args = STATE["args"]
        if f < args["warmup"]:
            return
        idx = STATE["index"]
        if idx >= len(STATE["cameras"]):
            if f >= STATE["next"]:
                finish()
            return
        cam = STATE["cameras"][idx]
        out_dir = os.path.join(args["out"], cam["name"])
        if STATE["phase"] == "move":
            os.makedirs(out_dir, exist_ok=True)
            p, y, r = cam["rotation_deg"]
            unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).set_level_viewport_camera_info(
                unreal.Vector(*cam["location_cm"]), unreal.Rotator(roll=r, pitch=p, yaw=y))
            STATE["phase"] = "settle"
            STATE["next"] = f + args["settle"]
        elif STATE["phase"] == "settle" and f >= STATE["next"]:
            capture_buffers(cam, out_dir, args["res"])
            capture_lit(cam, out_dir, args["res"])
            STATE["phase"] = "lit_wait"
            STATE["next"] = f + 60
        elif STATE["phase"] == "lit_wait" and f >= STATE["next"]:
            actor = STATE.pop("lit_actor", None)
            if actor is not None:
                unreal.get_editor_subsystem(unreal.EditorActorSubsystem).destroy_actor(actor)
            STATE["index"] += 1
            STATE["phase"] = "move"
            STATE["next"] = f + 30
    except Exception:
        ERRORS.append({"error": traceback.format_exc()})
        finish()


def main():
    args = parse_args(sys.argv[1:])
    os.makedirs(args["out"], exist_ok=True)
    with open(args["cameras"], encoding="utf-8") as f:
        cameras = json.load(f)
    if args["new_level"]:
        unreal.EditorLoadingAndSavingUtils.new_blank_map(False)  # 今のレベルは保存しない
    else:
        unreal.EditorLoadingAndSavingUtils.load_map(args["map"])
    # 比較の条件をそろえる: テクスチャは全ミップを読み込む
    console("r.Streaming.FullyLoadUsedTextures 1")
    if args["neutral_ev"] is not None:
        spawn_neutral_volume(args["neutral_ev"])
    for mpc_path, name, value in args["mpc"]:
        mpc = unreal.load_asset(mpc_path)
        if mpc is None:
            raise RuntimeError(f"MPC を開けない: {mpc_path}")
        unreal.MaterialLibrary.set_scalar_parameter_value(world(), mpc, name, value)  # UKismetMaterialLibrary
    for texture_path, source_file in args["replace_texture"]:
        package = texture_path.split(".")[0]
        task = unreal.AssetImportTask()
        task.set_editor_property("filename", source_file)
        task.set_editor_property("destination_path", package.rsplit("/", 1)[0])
        task.set_editor_property("destination_name", package.rsplit("/", 1)[1])
        task.set_editor_property("replace_existing", True)
        task.set_editor_property("automated", True)
        task.set_editor_property("save", False)  # このプロセスの中だけ
        unreal.AssetToolsHelpers.get_asset_tools().import_asset_tasks([task])
        if not task.get_editor_property("imported_object_paths"):
            raise RuntimeError(f"テクスチャを取り込み直せない: {texture_path} <- {source_file}")
    for index, (mesh_file, material_path) in enumerate(args["spawn_mesh"]):
        task = unreal.AssetImportTask()
        task.set_editor_property("filename", mesh_file)
        task.set_editor_property("destination_path", f"/Game/ZenCaptureTemp/Mesh{index}")
        task.set_editor_property("replace_existing", True)
        task.set_editor_property("automated", True)
        task.set_editor_property("save", False)  # このプロセスの中だけ
        unreal.AssetToolsHelpers.get_asset_tools().import_asset_tasks([task])
        meshes = [m for m in (unreal.load_asset(p) for p in task.get_editor_property("imported_object_paths"))
                  if isinstance(m, unreal.StaticMesh)]
        if len(meshes) != 1:
            raise RuntimeError(f"メッシュを 1 つに決められない: {mesh_file}({len(meshes)} 個)")
        material = unreal.load_asset(material_path)
        if material is None:
            raise RuntimeError(f"マテリアルを開けない: {material_path}")
        actor = unreal.get_editor_subsystem(unreal.EditorActorSubsystem).spawn_actor_from_object(
            meshes[0], unreal.Vector(0, 0, 0), unreal.Rotator(0, 0, 0))
        actor.static_mesh_component.set_material(0, material)
    for material_path, location, rotation, size in args["spawn_decal"]:
        material = unreal.load_asset(material_path)
        if material is None:
            raise RuntimeError(f"デカールのマテリアルを開けない: {material_path}")
        decal = unreal.get_editor_subsystem(unreal.EditorActorSubsystem).spawn_actor_from_class(
            unreal.DecalActor, unreal.Vector(*location), unreal.Rotator(pitch=rotation[0], yaw=rotation[1], roll=rotation[2]), True)
        decal.set_decal_material(material)
        decal.decal.set_editor_property("decal_size", unreal.Vector(*size))
    for mi_path, name, value in args["mi"]:
        mi = unreal.load_asset(mi_path)
        if mi is None:
            raise RuntimeError(f"MI を開けない: {mi_path}")
        # 戻り値は当てにならない(設定できても False が返る)ので、読み返して確かめる
        unreal.MaterialEditingLibrary.set_material_instance_scalar_parameter_value(mi, name, value)
        got = unreal.MaterialEditingLibrary.get_material_instance_scalar_parameter_value(mi, name)
        if abs(got - value) > 1e-6:
            raise RuntimeError(f"MI のスカラを設定できない: {mi_path} {name}(読み返し {got})")
        unreal.MaterialEditingLibrary.update_material_instance(mi)
    STATE.update({"args": args, "cameras": cameras, "frame": 0, "index": 0, "phase": "move", "next": 0})
    STATE["handle"] = unreal.register_slate_post_tick_callback(tick)


try:
    main()
except Exception:
    unreal.log_error("[ue_capture] failed:\n" + traceback.format_exc())
    unreal.SystemLibrary.quit_editor()  # -ExecCmds で起動したエディタを残さない
    raise
