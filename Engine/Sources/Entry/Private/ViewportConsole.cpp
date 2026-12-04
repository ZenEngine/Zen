#include "EngineConsole.h"
#include "EngineLoopLog.h"
#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Strings/StringParse.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <cstdint>

namespace zen
{
	namespace
	{
		// viewport.* の対象 = メインビューポートの per-view 設定(RenderViewSettings)。未初期化なら nullptr。
		[[nodiscard]] ViewportContext* MainViewportContext()
		{
			const EngineConsoleTargets& targets{ ConsoleTargets() };
			return targets.viewports != nullptr ? targets.viewports->get(targets.mainViewport) : nullptr;
		}

		// viewport.grid — メインビューポートの床グリッド表示切替。真実は per-view 設定
		// (RenderViewSettings.showGrid)のみ。エディタの Viewport メニューがこのコマンドを送る
		// (コンソールからも直接叩ける)。
		zen::ConsoleCommand g_cmdViewportGrid{
			u8"viewport.grid",
			u8"床グリッド表示を切替。 viewport.grid [0|1](省略でトグル)",
			[](Span<const StringView> args)
			{
				ViewportContext* context{ MainViewportContext() };
				if (context == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.grid] ビューポート未初期化");
					return;
				}
				const bool show{ args.size() >= 1
					? (ParseFloatOr(args[0], 1.0f) != 0.0f) : !context->Settings().showGrid };
				context->Settings().showGrid = show;
				ZEN_LOG(LogEngineLoop, Info, u8"[viewport.grid] {State}", show ? u8"ON" : u8"OFF");
			}
		};

		// viewport.icons — メインビューポートのエディタ開発アイコン(ライト/プローブ等のビルボード)表示切替。
		// 真実は per-view 設定(RenderViewSettings.showEditorIcons)のみ。viewport.grid と同じ機構。
		zen::ConsoleCommand g_cmdViewportIcons{
			u8"viewport.icons",
			u8"エディタ開発アイコン表示を切替。 viewport.icons [0|1](省略でトグル)",
			[](Span<const StringView> args)
			{
				ViewportContext* context{ MainViewportContext() };
				if (context == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.icons] ビューポート未初期化");
					return;
				}
				const bool show{ args.size() >= 1
					? (ParseFloatOr(args[0], 1.0f) != 0.0f) : !context->Settings().showEditorIcons };
				context->Settings().showEditorIcons = show;
				ZEN_LOG(LogEngineLoop, Info, u8"[viewport.icons] {State}", show ? u8"ON" : u8"OFF");
			}
		};

		// viewport.viewaxes — メインビューポートの右上ワールド座標軸ナビ表示切替。
		// 真実は per-view 設定(RenderViewSettings.showViewAxes)のみ。viewport.grid と同じ機構。
		zen::ConsoleCommand g_cmdViewportViewAxes{
			u8"viewport.viewaxes",
			u8"ワールド座標軸ナビ表示を切替。 viewport.viewaxes [0|1](省略でトグル)",
			[](Span<const StringView> args)
			{
				ViewportContext* context{ MainViewportContext() };
				if (context == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.viewaxes] ビューポート未初期化");
					return;
				}
				const bool show{ args.size() >= 1
					? (ParseFloatOr(args[0], 1.0f) != 0.0f) : !context->Settings().showViewAxes };
				context->Settings().showViewAxes = show;
				ZEN_LOG(LogEngineLoop, Info, u8"[viewport.viewaxes] {State}", show ? u8"ON" : u8"OFF");
			}
		};

		// viewport.show — メインビューポートの**描画機能**ショーフラグ(ポストプロセス等)。真実は
		// per-view 設定(RenderViewSettings.showFlags)のみで、r.* の CVar とは AND で効く
		// (CVar = エンジン全体のキルスイッチ / ここ = この viewport だけ切る)。
		// エディタのツールバー「表示 ▾」がこのコマンドを送る(4 分割ペインは IPC の全量メッセージ)。
		struct ShowFlagName final
		{
			StringView name;
			ShowFlags flag;
		};
		constexpr ShowFlagName g_showFlagNames[]{
			{ u8"postprocess", ShowFlags::PostProcessing },
			{ u8"bloom", ShowFlags::Bloom },
			{ u8"dof", ShowFlags::DepthOfField },
			{ u8"motionblur", ShowFlags::MotionBlur },
			{ u8"aa", ShowFlags::AntiAliasing },
			{ u8"ssao", ShowFlags::Ssao },
			{ u8"ssr", ShowFlags::Ssr },
			{ u8"fog", ShowFlags::VolumetricFog },
			{ u8"clouds", ShowFlags::VolumetricClouds },
			{ u8"collision", ShowFlags::Collision },
			{ u8"lightgizmo", ShowFlags::LightGizmos },
			{ u8"probegizmo", ShowFlags::ReflectionProbeGizmos },
			{ u8"decalgizmo", ShowFlags::DecalGizmos },
			{ u8"playerstart", ShowFlags::PlayerStartGizmos },
			{ u8"spline", ShowFlags::SplineGizmos },
			{ u8"terrainvolume", ShowFlags::TerrainVolumeGizmos },
		};
		zen::ConsoleCommand g_cmdViewportShow{
			u8"viewport.show",
			u8"メインビューポートの描画機能を切替(per-view。r.* CVar とは AND)。"
			u8" viewport.show <name> [0|1](省略でトグル) / viewport.show all [0|1] / 引数なしで一覧。"
			u8" name = postprocess(bloom/dof/motionblur の親) bloom dof motionblur aa ssao ssr fog clouds"
			u8" collision lightgizmo probegizmo decalgizmo playerstart spline terrainvolume(コンポーネント可視化。viz.Mode とは AND)",
			[](Span<const StringView> args)
			{
				ViewportContext* context{ MainViewportContext() };
				if (context == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.show] ビューポート未初期化");
					return;
				}
				ShowFlags& flags{ context->Settings().showFlags };
				if (args.empty())
				{
					for (const ShowFlagName& entry : g_showFlagNames)
					{
						ZEN_LOG(LogEngineLoop, Info, u8"[viewport.show] {Name} = {State}",
							entry.name, HasFlag(flags, entry.flag) ? u8"ON" : u8"OFF");
					}
					return;
				}
				if (args[0] == StringView{ u8"all" })
				{
					const bool on{ args.size() >= 2 ? (ParseFloatOr(args[1], 1.0f) != 0.0f) : true };
					flags = on ? ShowFlags::All : ShowFlags::None;
					ZEN_LOG(LogEngineLoop, Info, u8"[viewport.show] all = {State}", on ? u8"ON" : u8"OFF");
					return;
				}
				for (const ShowFlagName& entry : g_showFlagNames)
				{
					if (args[0] == entry.name)
					{
						const bool on{ args.size() >= 2 ? (ParseFloatOr(args[1], 1.0f) != 0.0f)
							: !HasFlag(flags, entry.flag) };
						if (on) { flags |= entry.flag; } else { flags &= ~entry.flag; }
						ZEN_LOG(LogEngineLoop, Info, u8"[viewport.show] {Name} = {State}",
							entry.name, on ? u8"ON" : u8"OFF");
						return;
					}
				}
				ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.show] 未知のフラグ名 {Name}", args[0]);
			}
		};

		// viewport.viewmode — メインビューポートの表示モード。真実は per-view 設定
		// (RenderViewSettings.viewMode)ただ一つで、プレビュー窓(preview.viewmode)と同じ機構に乗る。
		// バッファ可視化(旧グローバル CVar r.DebugView)も ViewMode へ統合済み — ここを変えても
		// 他 viewport(プレビュー窓/サムネイル)には波及しない(エディタのツールバーはこのコマンドを送る)。
		zen::ConsoleCommand g_cmdViewportViewMode{
			u8"viewport.viewmode",
			u8"メインビューポートの表示モード(ViewMode 値: 0=Lit 1=Unlit 2=BaseColor "
			u8"3=WorldNormal 4=Roughness 5=Metallic 6=Wireframe 7=Depth 8=SSAO "
			u8"9=SceneColorHDR 10=RTAlbedo 11=RTNormal 12=RTInstance(レイトレ検証) "
			u8"13=AmbientSH(gi.bakevolume 前後比較) 14=Hi-Z 15=Meshlet(要 r.VisBuffer 1) "
			u8"16=PipelineAttribution(経路色分け: 緑=VisBuffer/メッシュレット 赤=レガシー) "
			u8"17=TriangleDensity 18=ClusterLod 19=RasterClass 20=Overdraw(MPH) "
			u8"21=ShadingModel 22=WorldPosition 23=Velocity 24=LightComplexity "
			u8"25=Luminance(EV false color) 26=NumericCheck(NaN/Inf/負) 27=SSR "
			u8"28=VolumetricFog 29=SssDiffuse "
			u8"30=LightingOnly 31=DetailLighting 32=DirectOnly 33=IndirectOnly(ライティング内訳) "
			u8"34=MaterialID 35=ObjectID 36=TexelDensity 37=ShaderComplexity(要 r.VisBuffer 1) 38=TerrainWorldData 39=TextureStreaming(要 r.VisBuffer 1) 40=Emissive 41=MaterialAO 42=SssProfile 43=SssThickness "
			u8"44=MeshUvDensity(cook の UV 密度と実際の密度の比較)"
			u8" 45=PrimitiveDistance(見積もりの距離と実際の距離の比較。44・45 は要 r.VisBuffer 1))。"
			u8" viewport.viewmode <mode>",
			[](Span<const StringView> args)
			{
				ViewportContext* context{ MainViewportContext() };
				if (context == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.viewmode] ビューポート未初期化");
					return;
				}
				const int32_t mode{ args.size() >= 1
					? static_cast<int32_t>(ParseFloatOr(args[0], 0.0f)) : 0 };
				if (mode < 0 || mode >= static_cast<int32_t>(ViewMode::Count))
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.viewmode] 引数不正。 viewport.viewmode <0-45>");
					return;
				}
				context->Settings().viewMode = static_cast<ViewMode>(mode);
				ZEN_LOG(LogEngineLoop, Info, u8"[viewport.viewmode] {Mode}", mode);
			}
		};

		// ---- 以前はグローバル CVar だった、メインビューポートの見え方(真実は per-view の RenderViewSettings)----
		// r.PathTracer / r.GI.ShowProbes / r.Terrain.WorldDataView / r.VisBuffer.OcclusionDebug を置き換える。
		// グローバルのままだと、メインの見え方を変えるつもりがプレビュー窓 / サムネイルへ波及する。

		// viewport.pathtracer — リファレンス・パストレーサで描く(DXR 必須)。調整は r.PathTracer.* の CVar のまま。
		zen::ConsoleCommand g_cmdViewportPathTracer{
			u8"viewport.pathtracer",
			u8"メインビューポートをリファレンス・パストレーサで描く(DXR 必須。NEE+MIS・プログレッシブ蓄積)。"
			u8" viewport.pathtracer [0|1](省略でトグル)",
			[](Span<const StringView> args)
			{
				ViewportContext* context{ MainViewportContext() };
				if (context == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.pathtracer] ビューポート未初期化");
					return;
				}
				const bool on{ args.size() >= 1
					? (ParseFloatOr(args[0], 1.0f) != 0.0f) : !context->Settings().pathTracing };
				context->Settings().pathTracing = on;
				ZEN_LOG(LogEngineLoop, Info, u8"[viewport.pathtracer] {State}", on ? u8"ON" : u8"OFF");
			}
		};

		// viewport.giprobes — GI のプローブボリュームのデバッグ球。
		zen::ConsoleCommand g_cmdViewportGiProbes{
			u8"viewport.giprobes",
			u8"メインビューポートに GI プローブのデバッグ球を重ねる(gi.bakevolume 後。ベイク中も進捗が見える)。"
			u8" viewport.giprobes [0|1](省略でトグル)",
			[](Span<const StringView> args)
			{
				ViewportContext* context{ MainViewportContext() };
				if (context == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.giprobes] ビューポート未初期化");
					return;
				}
				const bool on{ args.size() >= 1
					? (ParseFloatOr(args[0], 1.0f) != 0.0f) : !context->Settings().showGiProbes };
				context->Settings().showGiProbes = on;
				ZEN_LOG(LogEngineLoop, Info, u8"[viewport.giprobes] {State}", on ? u8"ON" : u8"OFF");
			}
		};

		// viewport.terrainworlddata — 表示モード TerrainWorldData(viewport.viewmode 38)で重ねる層のスロット。
		zen::ConsoleCommand g_cmdViewportTerrainWorldData{
			u8"viewport.terrainworlddata",
			u8"メインビューポートの表示モード Terrain WorldData(38)で重ねる WorldData 層のスロット: 0 Height 1 Slope 2 Curvature"
			u8" 3 MaterialId 4 Flow 5 Occlusion 6 DistWater 7 DistRoad 8 DistObject 9 Occupancy 10〜 Paint / 属性。"
			u8" viewport.terrainworlddata <slot>",
			[](Span<const StringView> args)
			{
				ViewportContext* context{ MainViewportContext() };
				if (context == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.terrainworlddata] ビューポート未初期化");
					return;
				}
				if (args.empty())
				{
					ZEN_LOG(LogEngineLoop, Info, u8"[viewport.terrainworlddata] {Slot}",
						static_cast<uint32_t>(context->Settings().terrainWorldDataSlot));
					return;
				}
				const int32_t slot{ static_cast<int32_t>(ParseFloatOr(args[0], 10.0f)) };
				if (slot < 0 || slot > 255)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.terrainworlddata] 引数不正。 viewport.terrainworlddata <slot>");
					return;
				}
				context->Settings().terrainWorldDataSlot = static_cast<uint8_t>(slot); // 層の数を超える値は描画側が丸める
				ZEN_LOG(LogEngineLoop, Info, u8"[viewport.terrainworlddata] {Slot}", slot);
			}
		};

		// viewport.occlusiondebug — メッシュレットの遮蔽カリングの可視化(表示モード Meshlet = viewport.viewmode 15 と併用)。
		zen::ConsoleCommand g_cmdViewportOcclusionDebug{
			u8"viewport.occlusiondebug",
			u8"メインビューポートの遮蔽カリングの可視化: 0=Off 1=カリングせず判定を記録し Meshlet 可視化(viewport.viewmode 15)で赤塗り"
			u8" 2=1 に加えて代わりの判定の結果も数える(分類の診断)。 viewport.occlusiondebug [0|1|2](省略でトグル)",
			[](Span<const StringView> args)
			{
				ViewportContext* context{ MainViewportContext() };
				if (context == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.occlusiondebug] ビューポート未初期化");
					return;
				}
				const int32_t mode{ args.size() >= 1
					? static_cast<int32_t>(ParseFloatOr(args[0], 1.0f)) : (context->Settings().occlusionDebug != 0 ? 0 : 1) };
				if (mode < 0 || mode > 2)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.occlusiondebug] 引数不正。 viewport.occlusiondebug [0|1|2]");
					return;
				}
				context->Settings().occlusionDebug = static_cast<uint8_t>(mode);
				ZEN_LOG(LogEngineLoop, Info, u8"[viewport.occlusiondebug] {Mode}", mode);
			}
		};

		// gizmo.space — トランスフォームギズモの軸空間(World/Local)。コンソール用の入り口
		// (エディタとの同期は GizmoStateMsg の双方向 LWW — ここで変えても watcher が検出して
		// エディタへ送られる。エディタ UI は ViewportService が同メッセージで送ってくる)。
		zen::ConsoleCommand g_cmdGizmoSpace{
			u8"gizmo.space",
			u8"ギズモ軸空間を切替。 gizmo.space [0|1](0=World 1=Local。省略でトグル)。Scale は常に Local",
			[](Span<const StringView> args)
			{
				TransformGizmo& gizmo{ TransformGizmo::Get() };
				const bool local{ args.size() >= 1
					? (ParseFloatOr(args[0], 1.0f) != 0.0f)
					: gizmo.Space() == GizmoSpace::World };
				gizmo.SetSpace(local ? GizmoSpace::Local : GizmoSpace::World);
				ZEN_LOG(LogEngineLoop, Info, u8"[gizmo.space] {State}", local ? u8"Local" : u8"World");
			}
		};

		// gizmo.show — 選択(エディタ接続)なしでギズモを出す単体確認用(スタンドアロンの描画/ホバー経路の検証)。
		// エディタ接続中は SceneSync が選択連動で上書きする。
		zen::ConsoleCommand g_cmdGizmoShow{
			u8"gizmo.show",
			u8"ギズモを表示/非表示(単体確認用)。 gizmo.show [0|1] [x y z](位置省略で現在位置)",
			[](Span<const StringView> args)
			{
				TransformGizmo& gizmo{ TransformGizmo::Get() };
				const bool visible{ args.size() >= 1 ? (ParseFloatOr(args[0], 1.0f) != 0.0f) : !gizmo.IsVisible() };
				if (args.size() >= 4)
				{
					gizmo.SetPosition(Vector3f{ ParseFloatOr(args[1], 0.0f), ParseFloatOr(args[2], 0.0f),
						ParseFloatOr(args[3], 0.0f) });
				}
				gizmo.SetVisible(visible);
				ZEN_LOG(LogEngineLoop, Info, u8"[gizmo.show] {State}", visible ? u8"On" : u8"Off");
			}
		};
	}
}
