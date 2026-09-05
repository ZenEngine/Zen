#include <ZnEntry/EngineLoop.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Math/MathUtility.h> // Math::DegreesToRadians / RadiansToDegrees(正典)
#include <ZnRhi/Rhi.h>
#include <ZnUi/UiApplication.h>
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h> // WindowCreateInfo(offscreen 指定)
#include <ZnUi/UiRenderer.h>
#include <ZnUi/UiSystem.h>
#include <ZnInput/InputSystem.h>
#include <ZnInput/Gamepad.h>
#include <ZnUiCore/Widgets/UiOverlay.h>      // 既定 UI コンテンツ(viewport スロットの器)
#include <ZnUiCore/Widgets/UiViewportSlot.h> // シーン viewport の合成先スロット(矩形の真実=UI layout)
#include <ZnAppCore/Window.h> // PlatformBaseWindow::GetClientSize(UIビューポートサイズ)
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/SkyAtmosphereFeature.h> // プレビュー窓の空
#include "StandaloneLevel.h"                  // --level=<identity>(スタンドアロンのレベル起動)
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <algorithm>
#include <cstdlib>
#include <string>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Debug/ComponentVisualizer.h>
#include <ZnEngine/Debug/EditorIconRegistry.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnScripting/ScriptHost.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderIntegration/DevContent.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h> // RegisterEngineComponentRenderBinders
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/GameCamera.h> // ResolveActiveCamera(アクティブ CameraComponent → CameraState)
#include <ZnEngine/Entity/WorldClone.h> // CloneWorld(EditorWorld → GameWorld の深いコピー)
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/StringParse.h> // ParseFloatOr(camera.set 等のコンソール引数パースの正典)
#include <cstddef>
#include <cstring>
#include <cmath>
#include <memory>
#include <optional>
#include <vector>


// @TODO Remove
#include <ZnUi/Widgets/UiWindow.h>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEngineLoop, Info, All);

		// ---- カメラ再現コンソールコマンド(比較/A-B 用。参照リファレンスと同じ視点を固定して撮る) ----
		// 現在の EngineLoop が注入した viewport client。camera.set/get はこれを介して姿勢を読み書きする。
		IViewportClient* g_consoleViewportClient{ nullptr };

		// ゲームカメラ(アクティブ CameraComponent)⇄ 自由カメラ の切替。console: camera.game。
		// Tick がこれを見て、メインビューポートの CameraState 供給元を切り替える。
		bool g_useGameCamera{ false };
		float g_cameraSpinYawRadPerSec{ 0.0f };   // camera.spin(検証用の連続回転)
		float g_cameraSpinPitchRadPerSec{ 0.0f };
		Vector3f g_cameraMoveWorldPerSec{ 0.0f, 0.0f, 0.0f }; // camera.spin の平行移動(ワールド軸, 単位/s)

		// camera.set x y z [yawDeg pitchDeg] [fovDeg] — 省略した成分は現在値を維持する。
		zen::ConsoleCommand g_cmdCameraSet{
			u8"camera.set",
			u8"視点を正確に設定(再現/比較用)。 camera.set x y z [yawDeg pitchDeg] [fovDeg]",
			[](Span<const StringView> args)
			{
				if (g_consoleViewportClient == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.set] ビューポート未初期化");
					return;
				}
				Vector3f position{};
				float yaw{ 0.0f };
				float pitch{ 0.0f };
				float fov{ 0.0f };
				(void)g_consoleViewportClient->GetCameraPose(position, yaw, pitch, fov); // 現在値をベースに部分更新
				if (args.size() < 3)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.set] 引数不足。 camera.set x y z [yawDeg pitchDeg] [fovDeg]");
					return;
				}
				position = Vector3f{ ParseFloatOr(args[0], position.GetX()),
					ParseFloatOr(args[1], position.GetY()), ParseFloatOr(args[2], position.GetZ()) };
				if (args.size() >= 5)
				{
					yaw = Math::DegreesToRadians(ParseFloatOr(args[3], Math::RadiansToDegrees(yaw)));
					pitch = Math::DegreesToRadians(ParseFloatOr(args[4], Math::RadiansToDegrees(pitch)));
				}
				if (args.size() >= 6)
				{
					fov = Math::DegreesToRadians(ParseFloatOr(args[5], Math::RadiansToDegrees(fov)));
				}
				g_consoleViewportClient->SetCameraPose(position, yaw, pitch, fov);
				ZEN_LOG(LogEngineLoop, Info, u8"[camera.set] pos=({X},{Y},{Z}) yaw={Yaw} pitch={Pitch} fov={Fov}",
					position.GetX(), position.GetY(), position.GetZ(), Math::RadiansToDegrees(yaw), Math::RadiansToDegrees(pitch), Math::RadiansToDegrees(fov));
			}
		};

		// camera.spin [yawDegPerSec pitchDegPerSec] — 自由カメラを毎フレーム回し続ける(テンポラル系の残像/再投影の
		// 検証用。連続移動は camera.set の瞬間移動=カメラカットでは再現できない)。引数なし/0 0 で停止。
		zen::ConsoleCommand g_cmdCameraSpin{
			u8"camera.spin",
			u8"自由カメラを回し/動かし続ける(検証用)。 camera.spin [yawDegPerSec pitchDegPerSec [vx vy vz]]",
			[](Span<const StringView> args)
			{
				g_cameraSpinYawRadPerSec = args.size() >= 1 ? Math::DegreesToRadians(ParseFloatOr(args[0], 0.0f)) : 0.0f;
				g_cameraSpinPitchRadPerSec = args.size() >= 2 ? Math::DegreesToRadians(ParseFloatOr(args[1], 0.0f)) : 0.0f;
				g_cameraMoveWorldPerSec = Vector3f{
					args.size() >= 3 ? ParseFloatOr(args[2], 0.0f) : 0.0f,
					args.size() >= 4 ? ParseFloatOr(args[3], 0.0f) : 0.0f,
					args.size() >= 5 ? ParseFloatOr(args[4], 0.0f) : 0.0f };
				ZEN_LOG(LogEngineLoop, Info, u8"[camera.spin] yaw={Yaw} deg/s pitch={Pitch} deg/s move=({X},{Y},{Z})/s",
					Math::RadiansToDegrees(g_cameraSpinYawRadPerSec), Math::RadiansToDegrees(g_cameraSpinPitchRadPerSec),
					g_cameraMoveWorldPerSec.GetX(), g_cameraMoveWorldPerSec.GetY(), g_cameraMoveWorldPerSec.GetZ());
			}
		};

		// camera.game [0|1] — ゲームカメラ(アクティブ CameraComponent)⇄ 自由カメラ を切替(省略でトグル)。
		zen::ConsoleCommand g_cmdCameraGame{
			u8"camera.game",
			u8"ゲームカメラ(アクティブ CameraComponent)⇄ 自由カメラ を切替。 camera.game [0|1](省略でトグル)",
			[](Span<const StringView> args)
			{
				g_useGameCamera = args.size() >= 1 ? (ParseFloatOr(args[0], 1.0f) != 0.0f) : !g_useGameCamera;
				ZEN_LOG(LogEngineLoop, Info, u8"[camera.game] {State}",
					g_useGameCamera ? u8"ON(ゲームカメラ)" : u8"OFF(自由カメラ)");
			}
		};

		// camera.get — 現在の視点を print(良い視点を飛んで探し、数値を控えて再現するため)。
		zen::ConsoleCommand g_cmdCameraGet{
			u8"camera.get",
			u8"現在の視点を出力(camera.set にそのまま渡せる形式)",
			[](Span<const StringView>)
			{
				Vector3f position{};
				float yaw{ 0.0f };
				float pitch{ 0.0f };
				float fov{ 0.0f };
				if (g_consoleViewportClient == nullptr || !g_consoleViewportClient->GetCameraPose(position, yaw, pitch, fov))
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.get] 視点を取得できません");
					return;
				}
				ZEN_LOG(LogEngineLoop, Info, u8"[camera.get] camera.set {X} {Y} {Z} {Yaw} {Pitch} {Fov}",
					position.GetX(), position.GetY(), position.GetZ(),
					Math::RadiansToDegrees(yaw), Math::RadiansToDegrees(pitch), Math::RadiansToDegrees(fov));
			}
		};

		// camera.frameselected — 選択エンティティをビューポートに収める(F キー)。エディタのパネル
		// (Outliner/Details)にフォーカスがあるとき、エディタがこのコマンドを送って要求を積む
		// (ビューポートにフォーカスがあるときは client が OnKey で直接拾う)。bounds 計算とカメラ移動は
		// 次フレームの EditorPickingSubsystem が行う(選択と World を持つのはそちら)。
		zen::ConsoleCommand g_cmdCameraFrameSelected{
			u8"camera.frameselected",
			u8"選択エンティティをビューポートに収める(F)",
			[](Span<const StringView>)
			{
				if (g_consoleViewportClient == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.frameselected] ビューポート未初期化");
					return;
				}
				g_consoleViewportClient->RequestFrameSelected();
			}
		};

		// viewport.grid — メインビューポートの床グリッド表示切替。真実は per-view 設定
		// (RenderViewSettings.showGrid)のみ。エディタの Viewport メニューがこのコマンドを送る
		// (コンソールからも直接叩ける)。
		ViewportContextRegistry* g_consoleViewports{ nullptr };
		ViewportId g_consoleMainViewportId{};
		zen::ConsoleCommand g_cmdViewportGrid{
			u8"viewport.grid",
			u8"床グリッド表示を切替。 viewport.grid [0|1](省略でトグル)",
			[](Span<const StringView> args)
			{
				ViewportContext* context{ g_consoleViewports != nullptr
					? g_consoleViewports->get(g_consoleMainViewportId) : nullptr };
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
				ViewportContext* context{ g_consoleViewports != nullptr
					? g_consoleViewports->get(g_consoleMainViewportId) : nullptr };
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
				ViewportContext* context{ g_consoleViewports != nullptr
					? g_consoleViewports->get(g_consoleMainViewportId) : nullptr };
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
			u8"16=PipelineAttribution(経路色分け: 緑=VisBuffer/メッシュレット 赤=レガシー))。"
			u8" viewport.viewmode <mode>",
			[](Span<const StringView> args)
			{
				ViewportContext* context{ g_consoleViewports != nullptr
					? g_consoleViewports->get(g_consoleMainViewportId) : nullptr };
				if (context == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.viewmode] ビューポート未初期化");
					return;
				}
				const int32_t mode{ args.size() >= 1
					? static_cast<int32_t>(ParseFloatOr(args[0], 0.0f)) : 0 };
				if (mode < 0 || mode >= static_cast<int32_t>(ViewMode::Count))
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[viewport.viewmode] 引数不正。 viewport.viewmode <0-16>");
					return;
				}
				context->Settings().viewMode = static_cast<ViewMode>(mode);
				ZEN_LOG(LogEngineLoop, Info, u8"[viewport.viewmode] {Mode}", mode);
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


		// フレームレート上限(0=無制限)。**ペーシングの単一の決定点**で、既定の vsync OFF(r.vsync)と対。
		// vsync は窓ごとの Present に紐づくため、ウィンドウが増えると vblank 待ちが直列化してフレーム
		// レートが落ちる。ループに 1 つのリミッタなら窓数に依存しない。
		CVarInt GCVarMaxFps{ u8"r.MaxFPS", 120,
			u8"フレームレート上限(0=無制限)。ペーシングはこれが担う(r.vsync は既定 OFF)" };

		// デバッグ用: TaskGroup/ParallelFor を fork せず呼び出しスレッドで inline 実行する
		// (データ競合の切り分け・決定的な再現用。tick 並列/collect 並列/並列記録が一括で単一スレッド化)。
		CVarBool GCVarTaskSingleThreaded{ u8"task.SingleThreaded", false,
			u8"並列ジョブ(TaskGroup/ParallelFor)を単一スレッドで inline 実行: 0=Off 1=On(デバッグ用)" };

		// GPUプロファイラのバックエンドを起動引数から決める(PIXとTracyは排他)。
		//   --attachPIX     → PIX(マーカー)
		//   --trace=...,gpu → Tracy(GPUタイムライン)
		// PIX固有の起動検出(PIXから起動された場合の自動検出)はRHI側(CreateDevice)が補う。
		[[nodiscard]] rhi::GpuProfilerBackend ResolveGpuProfilerBackend(const CommandLine& commandLine)
		{
			if (commandLine.HasOption(u8"attachPIX"))
			{
				return rhi::GpuProfilerBackend::Pix;
			}

			// --trace=<channels> に "gpu" チャンネルが含まれるか(値はカンマ分割されないため自前で分割)。
			if (const std::optional<StringView> trace{ commandLine.GetOptionValue(u8"trace") })
			{
				const StringView channels{ *trace };
				constexpr StringView target{ u8"gpu" };
				size_t start{ 0 };
				for (size_t i{ 0 }; i <= channels.size(); ++i)
				{
					if (i == channels.size() || channels.data()[i] == u8',')
					{
						if (i - start == target.size())
						{
							bool equal{ true };
							for (size_t k{ 0 }; k < target.size(); ++k)
							{
								if (channels.data()[start + k] != target.data()[k]) { equal = false; break; }
							}
							if (equal) { return rhi::GpuProfilerBackend::Tracy; }
						}
						start = i + 1;
					}
				}
			}

			return rhi::GpuProfilerBackend::None;
		}

	}


	EngineLoop::~EngineLoop() = default;

	void EngineLoop::SetViewportClient(std::unique_ptr<IViewportClient> client)
	{
		_viewportClient = std::move(client);
	}


	void EngineLoop::RegisterWorldSubsystems(World& world)
	{
		// 標準 per-world セット。**render を最初に Register**(破棄は登録の逆順=render が最後に死ぬ。
		// physics/anim/script の書き戻しが参照する binding が生存する)。
		world.Subsystems().Register<WorldRenderAttachment>(*_renderSystem, *_resourceManager);
		world.Subsystems().Register<WorldPhysicsAttachment>(&_tickScheduler);
		world.Subsystems().Register<WorldAnimationAttachment>(&_tickScheduler, *_resourceManager);
	}

	void EngineLoop::InitializeWorldSubsystems(World& world)
	{
		// 依存順に生成・初期化する(手書き detach は撤廃=Deinitialize が逆順)。
		const bool ok{ world.Subsystems().Initialize() };
		ZEN_ASSERT_MSG(ok, u8"per-world サブシステムの初期化に失敗(依存欠落/循環)");
		(void)ok;

		// 生成後の結線(グローバルサービス/コールバックの注入=インスタンスが存在してから)。
		// DrawPacket 収集の並列化(チャンク分割)に使う TaskSystem を注入する(null なら逐次のまま)。
		WorldRenderAttachment& render{ world.Subsystems().GetRequired<WorldRenderAttachment>() };
		render.Scene().GetMeshFeature().SetTaskSystem(_taskSystem.get());
		// Dynamic 剛体の transform 書き戻しは TransformComponent::SetLocalTransform(MarkChanged 内蔵)を
		// 通るため、描画への push 結線(旧 SetEntityMovedCallback → SyncEntity)は不要になった。
		// binder の PreRender flush(Tick 内)が変更リストを消費して同期する。
		World* worldPtr{ &world };
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };
		// 固定ステップの刻みを物理のアキュムレータ 1 本に統一する(スクリプト側の自前アキュムレータは止める)。
		// 各固定ステップは「スクリプトの FixedStep → 物理ステップ」の順で必ず 1:1 に対になる。
		// ScriptHost はプロセスに 1 つなので、アクティブでない世界(PIE 中の EditorWorld)からの
		// 呼び出しは ScriptHost::FixedStep が世界を照合して弾く。
		if (_scriptHost)
		{
			ScriptHost* scriptHost{ _scriptHost.get() };
			physics.SetPreStepCallback(
				[scriptHost, worldPtr](float fixedDeltaSeconds)
				{ scriptHost->FixedStep(*worldPtr, fixedDeltaSeconds); });
			_scriptHost->SetFixedStepExternallyDriven(true);
		}
	}

	void EngineLoop::EnterPlay()
	{
		if (_worldContext.IsPlaying())
		{
			return;
		}
		// EditorWorld を複製して GameWorld を作る(play が編集世界を汚さない)。以後 WorldContext.Active() は
		// GameWorld を返し、Tick の描画/カメラ/skinned は自動でそちらを見る。
		World& gameWorld{ _worldContext.CreateGameWorld() };
		const std::vector<EntityIdRemap> remap{ CloneWorld(_worldContext.Editor(), gameWorld) };
		// EditorWorld と同じ標準セット(sink は挟まない=scripts は下の interop 移送が担う)。
		// dev の既定マテリアルは EditorWorld PreInit が global ResourceManager(固定 Guid)へ作成済み
		// なので GameWorld で再作成しない(同一 Guid 二重 AddProcedural を避ける)。
		RegisterWorldSubsystems(gameWorld);
		InitializeWorldSubsystems(gameWorld);
		gameWorld.Subsystems().BeginPlay();
		// スクリプト(item 2): editor world のインスタンスを複製の game world へ移送する(remap で写像)。
		// subsystems 起動後に呼ぶ=移送インスタンスの OnAttach が transform 等を正しく読める。
		if (_scriptHost)
		{
			_scriptHost->EnterPlay(gameWorld, remap);
		}
		g_useGameCamera = true; // play はゲームカメラ(アクティブ CameraComponent。無ければ自由カメラへフォールバック)
		ZEN_LOG(LogEngineLoop, Info, u8"[play] GameWorld を生成して実行モードへ遷移");
	}

	void EngineLoop::ExitPlay()
	{
		if (!_worldContext.IsPlaying())
		{
			return;
		}
		// スクリプト(item 2): game world がまだ生きているうちに editor world へ巻き戻す
		// (game インスタンス破棄 → active world を editor へ戻し editor インスタンスを復元)。
		if (_scriptHost)
		{
			_scriptHost->ExitPlay();
		}
		if (World* gameWorld{ _worldContext.Game() })
		{
			gameWorld->Subsystems().EndPlay();
			gameWorld->Subsystems().Deinitialize(); // render/physics/anim を逆順破棄(device より先=ここで安全)
		}
		_worldContext.DestroyGameWorld(); // Active は EditorWorld へ戻る
		g_useGameCamera = false;
		ZEN_LOG(LogEngineLoop, Info, u8"[stop] GameWorld を破棄して編集モードへ遷移");
	}


	void EngineLoop::PreInit()
	{
		// ジョブ基盤は全サービスより先に立てる(並列 tick / 描画準備ジョブの供給元)。
		// メインスレッドを GameThread として登録する(所有ガードのみ。GameThread 宛タスクを使い始める
		// ときに Pump(GameThread) を FrameBegin アンカー直前へ置く。早期 return 経路が増えたら RAII 化を検討)。
		_taskSystem = std::make_unique<TaskSystem>(TaskSystemDesc{ .debugName = u8"Zen" });
		_taskSystem->RegisterNamedThread(TaskExecutionTarget::GameThread);
		_tickScheduler.SetTaskSystem(_taskSystem.get());

		// Rhiの初期化を行う。GPUプロファイラのバックエンドは起動引数から決めてDeviceDescで渡す。
		// 生成は合成ルート(ここ)、所有は RenderSystem(「device 寿命で1個」を所有で構造化)。
		_renderSystem = std::make_unique<RenderSystem>(rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = CommandLine::Get().HasOption(u8"gpuvalidation")
				? rhi::ValidationLevel::Full : rhi::ValidationLevel::Disabled,
			.gpuProfilerBackend = ResolveGpuProfilerBackend(CommandLine::Get()),
			.rootSignature = MakeGlobalRootSignatureDesc() }));
		rhi::Device& device{ _renderSystem->GetDevice() };

		UiApplication::Initialize(std::make_shared<UiRenderer>(&device));

		// アセットの所有/解決は ResourceManager(EngineLoop 所有・参照を渡す)。device 非依存
		// (Res* は純 CPU データ。GPU 実体はブリッジが持つ)。型 factory は合成ルートの明示登録。
		_resourceManager = std::make_unique<ResourceManager>();
		RegisterEngineResourceTypes(*_resourceManager);

		// コンポーネント可視化(配置ギズモ)の標準セットを登録(明示登録。factory と同じ流儀)。
		RegisterEngineVisualizers(*_resourceManager);

		// エディタ開発アイコン(型 → グリフ/色)の標準セットを登録(可視化層と同じ流儀の宣言的登録)。
		RegisterEngineEditorIcons();

		// 描画結線 binder(component 型 → render feature)の標準セットを登録(同じ流儀の明示登録)。
		// World ごとの RenderSceneBinder はこの登録簿から自分用の binder 群を生成する。
		RegisterEngineComponentRenderBinders();

		// World の per-world サブシステム(描画/物理/アニメ)の標準セットを登録する(GameWorld と共通の
		// ヘルパ=二重管理を避ける)。生成/初期化は下の InitializeWorldSubsystems(sink 登録の後)。
		RegisterWorldSubsystems(_worldContext.Editor());

		// エディタ/CLI から渡された --project=<dir> をプロジェクトルートに採用する。以後
		// Paths::ProjectSavedDirectory() が {Project}/Saved を指す(RenderGraph ダンプ等の出力先が
		// エディタと一致する)。無ければ既定(Engine の親)のまま。引用符なし・空白なしパス前提。
		if (const std::optional<StringView> project{ CommandLine::Get().GetOptionValue(u8"project") })
		{
			Paths::SetProjectDirectory(*project);
		}

		// C# スクリプティングホスト(CoreCLR)。ZenManaged 未ビルド/ランタイム無しなら警告してスクリプト
		// 無しで続行する(既存の起動を壊さない)。ゲームアセンブリは --scripts=<Game.dll の絶対パス>。
		_scriptHost = std::make_unique<ScriptHost>(_worldContext.Editor(), _tickScheduler);
		_scriptHost->SetResourceManager(*_resourceManager); // スクリプトのアセット API(AssetRef.Load/GetState)
		{
			ScriptHostDesc scriptDesc{};
			if (const std::optional<StringView> scripts{ CommandLine::Get().GetOptionValue(u8"scripts") })
			{
				scriptDesc.gameAssemblyPath.assign(scripts->GetData(), scripts->Len());
			}
			// --waitManagedDebugger[=秒]: 起動直後に managed デバッガの attach を待つ
			// (起動シーケンスへブレークを張る用。値省略は 60 秒)。
			if (const std::optional<StringView> waitDebugger{
					CommandLine::Get().GetOptionValue(u8"waitManagedDebugger") })
			{
				int32_t seconds{ 60 };
				(void)TryParse(*waitDebugger, seconds);
				scriptDesc.waitForDebuggerSeconds = seconds > 0 ? seconds : 60;
			}
			if (_scriptHost->Initialize(scriptDesc))
			{
				// スクリプト用入力スナップショット(状態記録のみ・イベント非消費・静的寿命)。
				// 既知の限界: ImGui(コンソール等)が入力をキャプチャ中の key-up は届かない(稀にスタック。
				// 対策する場合は OnFocusChanged/キャプチャ開始で状態クリアを足す)。
				UiApplication::GetInstance()->AddInputListener(&ScriptHost::InputListener());
				// SceneSync からの結線口(未知型名→スクリプト routing)を per-world サブシステムとして登録
				// (生成済みインスタンス=ScriptHost 提供。生成/初期化は下の Subsystems().Initialize() で一括)。
				_worldContext.Editor().Subsystems().RegisterInstance<ScriptComponentSink>(_scriptHost->CreateSink());
				// スクリプトのコンポーネント書き込みは全経路(SetLocalTransform=セッター /
				// ComponentSetField=ComponentFieldAccess / SetParent=World)が MarkChanged 済みなので、
				// 旧 SetEntityMutatedCallback → SyncEntity の結線は不要(binder の PreRender flush が消費する。
				// 旧結線は active world に関わらず EditorWorld を引く問題も抱えていた=マーク方式で解消)。
				// スクリプト型 schema(エディタ統合)は managed 側がゲームアセンブリの(再)ロードごとに
				// <Project>/Intermediate/Reflection/scripts.schema.json へ自動出力する(エディタが watch)。
			}
			else
			{
				_scriptHost.reset(); // スクリプト無し運転(sink 未登録=applier は未知型を従来どおり skip)
			}
		}

		// 全 per-world サブシステムを依存順に生成・初期化し、TaskSystem 注入と physics→描画 push を
		// 結線する(GameWorld と共通のヘルパ)。
		InitializeWorldSubsystems(_worldContext.Editor());

		WorldRenderAttachment& render{ _worldContext.Editor().Subsystems().GetRequired<WorldRenderAttachment>() };
		// dev の既定マテリアル(fallback)を用意(一時的 dev content。GPU 化はブリッジ経由。
		// EditorWorld のみ=global ResourceManager への固定 Guid 登録なので 1 回だけ)。
		CreateDevMaterialContent(*_resourceManager, *_renderSystem, render.Bridge());

		// World の中身(メッシュ/ライト/空/雲)はレベルから入る。エディタ接続時は SceneSync がエンティティ単位に
		// 流し、スタンドアロンは --level=<identity>(仮想パス "/Game/..." か Guid)で cooked レベルを実体化する。
		// どちらも同じ identity を指す(UE のパッケージパスと同じ発想: 環境で実体が差し替わる)。
		// 旧 --devsky(既定パラメータの空/雲を Feature へ直セット)は廃止: 真実がコンポーネントと二重になるため。
		(void)render;
		if (const std::optional<StringView> level{ CommandLine::Get().GetOptionValue(u8"level") })
		{
			// Guid → パスの供給はスタンドアロンでは自前(エディタの RegisterAssetPath push 相当):
			// <Project>/Assets の source と <Project>/Intermediate/Cooked の product を登録する(cooked 優先)。
			RegisterProjectAssets(*_resourceManager);
			SpawnStartupLevel(_worldContext.Editor(), *_resourceManager, *level);
		}

		// 自動化オプション(CI/自動チューニング):
		//   --screenshot-frame=N [--screenshot-name=X] : N フレーム目に TakeScreenShot を発行
		//   --exit-frame=M                             : M フレーム目で終了
		const auto parseFrameOption = [](const char8_t* name) -> uint64_t
		{
			if (const std::optional<StringView> value{ CommandLine::Get().GetOptionValue(name) })
			{
				const String text{ *value };
				return std::strtoull(reinterpret_cast<const char*>(text.GetData()), nullptr, 10);
			}
			return 0;
		};
		_screenshotFrame = parseFrameOption(u8"screenshot-frame");
		_exitFrame = parseFrameOption(u8"exit-frame");
		// ピック診断: --pick-frame=N でフレーム N に画面中央へピック要求を注入する(CI/切り分け用。
		// 入力経路を迂回して RenderPipeline へ直接要求する=GPU チェーン+readback+サブシステム消費の検証)。
		_pickFrame = parseFrameOption(u8"pick-frame");

		if (const std::optional<StringView> name{ CommandLine::Get().GetOptionValue(u8"screenshot-name") })
		{
			_screenshotName = String{ *name };
		}

		// ViewportContext をレジストリ(slot_map)へ登録し、id を採番。context は視点記述子(scene/camera/size)のみで、
		// 「どう描くか」(RenderSystem)は UiRenderer が RenderViewport へ渡す。
		_mainViewportId = _viewports.emplace();
		ViewportContext* context{ _viewports.get(_mainViewportId) };
		context->SetId(_mainViewportId);
		context->SetScene(&render.Scene());
		// パイプライン+view 状態を viewport 生成時に明示生成する(初回フレームから FindViewportPipeline が
		// 成立=--pick-frame 等の「初回描画前は未生成」問題を消す)。
		(void)_renderSystem->GetOrCreateViewportPipeline(static_cast<uint64_t>(_mainViewportId));
		(void)_renderSystem->GetOrCreateViewState(static_cast<uint64_t>(_mainViewportId));
		g_consoleViewports = &_viewports; // viewport.grid の対象(メインビューポートの per-view 設定)
		g_consoleMainViewportId = _mainViewportId;

		// 注入された client を id で context に疎結合し、ClientList に載せる。入力は ClientList を1つ登録。
		// context は client の CameraState を参照する(RenderView は描画時に context が生成)。
		// hit-test 矩形は毎フレーム draw item(UI layout 由来)で供給する(SetDrawItems)。
		if (_viewportClient)
		{
			_viewportClient->SetViewport(_mainViewportId);
			context->SetCamera(&_viewportClient->Camera());
			_clientList.Add(_viewportClient.get());
			_clientList.SetFocus(_mainViewportId);
			g_consoleViewportClient = _viewportClient.get(); // camera.set/get の対象
		}
		else
		{
			g_consoleViewportClient = nullptr;
		}
		// メインウィンドウ(最初のウィンドウで ImGui コンテキストも初期化される)。
		// @TODO Remove: ウィンドウ生成は本来 Launcher 側。
		_mainWindow = std::make_shared<UiWindow>();
		// エディタ埋め込み時(--embedded)は画面外に生成し、SetParent 前のトップレベル・フラッシュを防ぐ。
		WindowCreateInfo mainWindowInfo{};
		mainWindowInfo.offscreen = CommandLine::Get().HasOption(u8"embedded");
		UiApplication::GetInstance()->AddWindow(_mainWindow, mainWindowInfo);

		// ゲームUI(ZnUiCore)。ctor が入力リスナーを登録するため、viewport client(_clientList)より
		// 先に生成する(配信順: ImGui → ゲームUI → カメラ。UIがヒットした入力をカメラへ漏らさない)。
		_uiSystem = std::make_unique<UiSystem>();
		// cooked UI レイアウト(.znasset)のロード元。UI は Res* を所有しない(引くだけ)。
		_uiSystem->SetResourceManager(_resourceManager.get());

		// アクション入力ハブ。パッドのポーリングはここの 1 箇所(Tick 冒頭)だけで、消費側は
		// アクションを読むだけ。調停はマッピングコンテキストの priority+consume(UI フォーカス中は
		// UiNav が奪い、それ以外はエディタカメラへ流れる)= Unity のアクションマップ切替と同型。
		_inputSystem = std::make_unique<input::InputSystem>();
		_gamepadDevice = input::CreateDefaultGamepadDevice();
		_uiSystem->SetInputSystem(_inputSystem.get());
		if (_viewportClient)
		{
			_viewportClient->BindInput(*_inputSystem);
		}

		// C# スクリプトへのアクション入力(FrameContext 経由=毎フレーム 1 回のスナップショット)。
		// InputSystem::Tick は Update 位相より前に走るため、スクリプトは同フレームの値を見る。
		if (_scriptHost)
		{
			_scriptHost->SetActionSnapshotProvider(
				[](void* user, ScriptHost::ScriptActionState* out, const int32_t capacity) -> int32_t
				{
					const auto* actionInput = static_cast<const input::InputSystem*>(user);
					input::InputActionSnapshot buffer[128];
					const int32_t count = actionInput->SnapshotActions(
						buffer, std::min<int32_t>(capacity, static_cast<int32_t>(std::size(buffer))));
					for (int32_t index = 0; index < count; ++index)
					{
						out[index] = ScriptHost::ScriptActionState{
							.nameHash = buffer[index].nameHash,
							.x = buffer[index].value.x,
							.y = buffer[index].value.y,
							.z = buffer[index].value.z,
							.event = static_cast<uint8_t>(buffer[index].event),
							.active = buffer[index].active ? uint8_t{ 1 } : uint8_t{ 0 },
							.padding = 0,
						};
					}
					return count;
				},
				_inputSystem.get());
		}

		UiApplication::GetInstance()->AddInputListener(&_clientList);

		if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			renderer->SetRenderSystem(_renderSystem.get());
			renderer->SetTaskSystem(_taskSystem.get()); // RenderGraph の並列コマンド記録用
			renderer->SetViewportRegistry(&_viewports); // 矩形は毎フレーム draw item で供給(Tick)
			renderer->SetGameUiSource(&_uiSystem->GetDrawList());
			renderer->SetGameUiFontAtlas(_uiSystem->GetFontAtlasSource()); // FreeType アトラスの GPU 反映(null=ImGui 経路)
			renderer->SetGameUiCursorProvider([]() -> CursorShape
			{
				// UiSystem はプロセスに 1 つ(g_uiSystem)。ImGui が矢印のときだけ参照される。
				return UiSystem::GetCursorForRenderer();
			});
		}

		// 開発用(--devpreview): 2 個目の World+描画添付+viewport を作り、小窓合成を実証する
		// (マルチワールド/複数 viewport の土台確認。UiViewport ウィジェット化までの暫定経路)。
		// プレビュー側は別パラメータの空だけを描く=メインと目視で区別できる。
		if (CommandLine::Get().HasOption(u8"devpreview"))
		{
			_previewWorld = std::make_unique<World>();
			_previewWorld->Subsystems().Register<WorldRenderAttachment>(*_renderSystem, *_resourceManager);
			const bool previewWorldSubsystemsInitialized{ _previewWorld->Subsystems().Initialize() };
			ZEN_ASSERT_MSG(previewWorldSubsystemsInitialized, u8"プレビュー World サブシステムの初期化に失敗");
			(void)previewWorldSubsystemsInitialized;
			WorldRenderAttachment& preview{ _previewWorld->Subsystems().GetRequired<WorldRenderAttachment>() };
			SkyAtmosphereParams previewSky{};
			previewSky.sunDirection[0] = 0.696f; // 低い太陽(仰角 ~10°)=夕方寄りの空でメインと色が変わる
			previewSky.sunDirection[1] = 0.174f;
			previewSky.sunDirection[2] = 0.696f;
			previewSky.sunIlluminance[0] = 10.0f;
			previewSky.sunIlluminance[1] = 8.0f;
			previewSky.sunIlluminance[2] = 6.0f;
			preview.Scene().GetSkyAtmosphereFeature().SetParameters(previewSky);

			_previewViewportId = _viewports.emplace();
			ViewportContext* previewContext{ _viewports.get(_previewViewportId) };
			previewContext->SetId(_previewViewportId);
			previewContext->SetScene(&preview.Scene());
			if (_viewportClient)
			{
				// 視点は暫定でメインと共有(視点記述子の独立はプレビュー用 client を作る段で)。
				previewContext->SetCamera(&_viewportClient->Camera());
			}
		}

		// UI ツリーのシーンレイヤー = viewport スロット(**矩形の真実は UI layout**)。メイン=全面、
		// --devpreview=右下の点アンカー小窓。ゲームUI/デバッグは別レイヤーなので、HUD やデモが
		// 差し替えてもこのレイヤーは残る(レイヤーは所有者ごとに独立)。
		// ※4 分割はランタイム内スロットではなく「1 ペイン=1 埋め込み窓」(SceneViewportSubsystem)。
		{
			auto viewportLayer{ std::make_unique<ui::UiOverlay>() };
			auto mainSlot{ std::make_unique<ui::UiViewportSlot>() };
			mainSlot->SetViewportId(_mainViewportId.raw);
			mainSlot->SetAnchors(ui::UiAnchorPreset::Fill);
			viewportLayer->AddChild(std::move(mainSlot));
			if (!(_previewViewportId == ViewportId::invalid()))
			{
				auto previewSlot{ std::make_unique<ui::UiViewportSlot>() };
				previewSlot->SetViewportId(_previewViewportId.raw);
				previewSlot->SetAnchors(ui::UiAnchorPreset::BottomRight); // pivot=右下(右下合わせ)
				previewSlot->SetAnchorOffset(Vector2f{ -16.0f, -16.0f });
				previewSlot->SetPreferredSize(Vector2f{ 480.0f, 270.0f }); // 論理px
				viewportLayer->AddChild(std::move(previewSlot));
			}
			_uiSystem->GetRoot().SetLayer(ui::UiRoot::kSceneLayer, std::move(viewportLayer));
		}

		// 起動時 CVar 設定(自動チューニング用): --cvars="name=value,name2=value2,..."
		// 例: --cvars="r.cloud.resolutionDivisor=2,r.AutoExposure=0"
		if (const std::optional<StringView> cvars{ CommandLine::Get().GetOptionValue(u8"cvars") })
		{
			const String text{ *cvars };
			const char* data{ reinterpret_cast<const char*>(text.GetData()) };
			std::string buffer{ data, text.Len() };
			size_t start{ 0 };
			while (start <= buffer.size())
			{
				const size_t comma{ buffer.find(',', start) };
				const size_t end{ comma == std::string::npos ? buffer.size() : comma };
				std::string entry{ buffer.substr(start, end - start) };
				// "name=value" → "name value"(ConsoleRegistry::Execute の書式)へ変換。
				const size_t eq{ entry.find('=') };
				if (eq != std::string::npos)
				{
					entry[eq] = ' ';
					const String command{ reinterpret_cast<const char8_t*>(entry.c_str()), entry.size() };
					const String result{ ConsoleRegistry::Get().Execute(command, CVarSetBy::CommandLine) };
					ZEN_LOG(LogEngineLoop, Info, u8"[cvars] {Result}", result.GetData());
				}
				if (comma == std::string::npos) { break; }
				start = comma + 1;
			}
		}

		_lastTickTime = PlatformInstant::Now();

	}

	void EngineLoop::Tick()
	{
		// フレームペーシングの起点。フレーム末の Wait() がここから 1/MaxFPS 秒の地点まで待つ。
		const auto maxFps{ GCVarMaxFps.Get() };
		_frameLimiter.SetRate(maxFps > 0 ? static_cast<uint32_t>(maxFps) : 0u);
		_frameLimiter.Start();

		if (_renderSystem)
		{
			_renderSystem->GetDevice().BeginFrame();
		}

		if (_renderSystem)
		{
			_renderSystem->GetUploads().RetireCompleted(); // フェンス完了済みアップロードページの回収
		}

		// デバッグ切替(task.SingleThreaded)をフレーム境界で TaskSystem へ反映する。
		if (_taskSystem)
		{
			_taskSystem->SetSingleThreaded(GCVarTaskSingleThreaded.Get());
		}

		// フレーム時刻は先頭で 1 回だけ計測し、全位相が同一の dt/frameNumber を共有する。
		const float deltaSeconds{ static_cast<float>(_lastTickTime.ElapsedAsSeconds()) };
		_lastTickTime = PlatformInstant::Now();
		_timeSeconds += deltaSeconds;
		const TickInfo tickInfo{ .deltaSeconds = deltaSeconds, .frameNumber = _frameCount };

		// 非同期ロード完了の適用(ローダスレッドの decode 済み Resource を正本へ登録)。FrameBegin より前=
		// 同フレームの SceneSync/遅延解決が新しい正本を見られる。
		if (_resourceManager)
		{
			_resourceManager->PumpLoads();
		}

		// FrameBegin: 外部入力の取り込み(エディタ等)。アップロード Flush 前=ここで積んだ GPU 転送は
		// 同フレームで届く。
		_tickScheduler.Tick(TickGroup::FrameBegin, tickInfo);

		// アクション入力の評価(パッドポーリング→アクション状態更新)。フレームで 1 回だけ。
		// UI 配送(nav アクション消費)とカメラ更新(_clientList.Update)より前に置く。
		if (_inputSystem)
		{
			if (_gamepadDevice)
			{
				_inputSystem->PollGamepadDevice(*_gamepadDevice);
			}
			_inputSystem->Tick(deltaSeconds);
		}

		// ゲームUIの入力配送(キュー放流+ジェスチャ時間前進)。Update 位相より前=クリック等の
		// UI状態変化がゲームロジックから同フレームで見える。
		if (_uiSystem)
		{
			_uiSystem->DispatchInput(deltaSeconds);
		}

		// client(CameraState)を更新する。RenderView は描画時に ViewportContext がサイズ確定後に生成する。
		_clientList.Update(deltaSeconds);

		// Update: ゲーム/カメラ更新の位相。
		_tickScheduler.Tick(TickGroup::Update, tickInfo);

		// カメラ選択: game camera モードなら、Update 位相の後(=今フレームのゲーム/物理移動を反映してから)
		// アクティブ CameraComponent を CameraState へ解決し、メインビューポートをそこへ向ける。
		// OFF / カメラが無ければ自由カメラ(client の CameraState)へ戻す。エンジンは C# を知らない:
		// C#(Blueprint 相当)はカメラエンティティの transform を動かすだけ、ここはそれを読むだけ。
		if (ViewportContext* mainContext{ _viewports.get(_mainViewportId) })
		{
			// メインビューポートを Active World の描画シーンへ追従させる(play=GameWorld / 編集=EditorWorld)。
			// scene 差し替えは毎フレームのポインタ更新のみ(pipeline/viewstate は viewport ID キーで再利用)。
			if (WorldRenderAttachment* activeRender{ _worldContext.Active().Subsystems().Get<WorldRenderAttachment>() })
			{
				mainContext->SetScene(&activeRender->Scene());
			}
			if (g_useGameCamera && ResolveActiveCamera(_worldContext.Active(), _gameCamera))
			{
				mainContext->SetCamera(&_gameCamera);
			}
			else if (_viewportClient)
			{
				mainContext->SetCamera(&_viewportClient->Camera());
			}
		}

		// Engine のフレーム番号/経過時間を各 ViewportContext へ配る(描画=UiApplication::Tick より前)。
		// 履歴テクスチャのパリティや per-view 定数の frameIndex、マテリアルの Time ノードがこの値を参照する。
		for (ViewportContext& context : _viewports)
		{
			context.SetFrameCount(_frameCount);
			context.SetTimeSeconds(static_cast<float>(_timeSeconds));
		}


		// camera.spin: 自由カメラを連続回転(テンポラル検証用)。dt は壁時計の差分(初回はスキップ)。
		if ((g_cameraSpinYawRadPerSec != 0.0f || g_cameraSpinPitchRadPerSec != 0.0f || g_cameraMoveWorldPerSec.LengthSquared() > 0.0f)
			&& g_consoleViewportClient != nullptr)
		{
			static double lastSpinTime{ -1.0 };
			if (lastSpinTime >= 0.0)
			{
				const float dt{ static_cast<float>(std::clamp(_timeSeconds - lastSpinTime, 0.0, 0.1)) };
				Vector3f position{};
				float yaw{ 0.0f };
				float pitch{ 0.0f };
				float fov{ 0.0f };
				(void)g_consoleViewportClient->GetCameraPose(position, yaw, pitch, fov);
				position = position + g_cameraMoveWorldPerSec * dt;
				g_consoleViewportClient->SetCameraPose(position, yaw + g_cameraSpinYawRadPerSec * dt, pitch + g_cameraSpinPitchRadPerSec * dt, fov);
			}
			lastSpinTime = _timeSeconds;
		}

		// 自動化: --exec="cmd1;cmd2" を最初のフレームで実行する(CI/スモーク用の起動時コンソール)。
		// --exec2="..." は --exec2-frame=N(既定 100)のフレームで実行する(カメラ移動後のテンポラル検証など、
		// 「状態が出来上がった後に何かする」用)。
		const auto executeConsoleLines = [](const StringView exec)
		{
			const char8_t* execData{ exec.data() };
			const size_t execSize{ exec.size() };
			size_t begin{ 0 };
			while (begin < execSize)
			{
				size_t end{ begin };
				while (end < execSize && execData[end] != u8';')
				{
					++end;
				}
				if (end > begin)
				{
					ConsoleRegistry::Get().Execute(StringView{ execData + begin, end - begin });
				}
				begin = end + 1;
			}
		};
		if (_frameCount == 1)
		{
			if (const std::optional<StringView> exec{ CommandLine::Get().GetOptionValue(u8"exec") })
			{
				executeConsoleLines(*exec);
			}
		}
		if (const std::optional<StringView> exec2{ CommandLine::Get().GetOptionValue(u8"exec2") })
		{
			uint64_t exec2Frame{ 100 };
			if (const std::optional<StringView> frameText{ CommandLine::Get().GetOptionValue(u8"exec2-frame") })
			{
				const String text{ *frameText };
				exec2Frame = std::strtoull(reinterpret_cast<const char*>(text.GetData()), nullptr, 10);
			}
			if (_frameCount == exec2Frame)
			{
				executeConsoleLines(*exec2);
			}
		}

		// 自動化: 指定フレームでスクリーンショット発行 / 終了(CI・自動チューニング用)。
		if (_screenshotFrame != 0 && _frameCount == _screenshotFrame)
		{
			if (UiRenderer* renderer{ UiApplication::GetInstance() != nullptr
				? UiApplication::GetInstance()->GetRenderer() : nullptr })
			{
				renderer->RequestScreenshot(_screenshotName);
			}
		}
		if (_exitFrame != 0 && _frameCount >= _exitFrame)
		{
			_exitRequested = true;
		}

		// 描画データは保持型(WorldRenderBinding が World の変更時に push 済み)。ここでの毎フレーム抽出は無い。

		// ピック診断(--pick-frame): 指定フレームで画面中央へピック要求を注入する。
		if (_pickFrame != 0 && _frameCount == _pickFrame && _renderSystem)
		{
			uint32_t width{ 640 };
			uint32_t height{ 360 };
			if (const ViewportContext* context{ _viewports.get(_mainViewportId) })
			{
				width = context->GetViewport().Width() / 2;
				height = context->GetViewport().Height() / 2;
			}
			// ピックはメインビューポート専属パイプラインへ(初回描画前なら未生成 = スキップ)。
			if (RenderPipeline* pipeline{ _renderSystem->FindViewportPipeline(static_cast<uint64_t>(_mainViewportId)) })
			{
				pipeline->RequestPick(width, height);
				ZEN_LOG(LogEngineLoop, Info, u8"[PickDiag] フレーム {Frame} で中央へピック要求", _frameCount);
			}
		}

		// PreRender: 描画発行の直前=CPU 状態が今フレームの描画へ反映される最終点
		// (ギズモ追従・ピック橋渡し等のエディタ連携はサブシステムがここに登録する)。
		_tickScheduler.Tick(TickGroup::PreRender, tickInfo);

		// 変更検出の flush: セッターの MarkChanged / 構造変更が積んだ「変更 Entity リスト」を描画へ反映する
		// (binder が SyncEntity)。全位相のコンポーネント書き込みより後・描画発行(UiApplication::Tick)より
		// 前の単一点。editor/game 両 world を flush する(非アクティブ側の binding も新鮮に保つ=play 終了時の
		// 巻き戻りが即時。プレビュー World は PreviewSessionSubsystem 等の所有側が自前で flush する)。
		if (WorldRenderAttachment* editorRender{ _worldContext.Editor().Subsystems().Get<WorldRenderAttachment>() })
		{
			editorRender->Binding().FlushChangedEntities();
		}
		if (World* gameWorld{ _worldContext.Game() })
		{
			if (WorldRenderAttachment* gameRender{ gameWorld->Subsystems().Get<WorldRenderAttachment>() })
			{
				gameRender->Binding().FlushChangedEntities();
			}
		}

		// スキンメッシュの今フレーム状態を確定(ping-pong flip+palette+境界の push+離散 LOD 選択)。
		// アニメ評価(PreRender tick)より後・描画(UiApplication::Tick)より前に 1 回。
		// LOD 選択の視点はメインビューポートのカメラ(game camera モード込みで context が指す現物)。
		if (WorldRenderAttachment* render{ _worldContext.Active().Subsystems().Get<WorldRenderAttachment>() })
		{
			RenderSceneBinder::SkinnedLodView lodView{};
			if (const ViewportContext* mainContext{ _viewports.get(_mainViewportId) })
			{
				if (const CameraState* camera{ mainContext->Camera() })
				{
					lodView.position = camera->position;
					lodView.tanHalfFovY = std::tan(camera->fovYRadians * 0.5f);
					lodView.valid = true;
				}
			}
			render->Binding().UpdateSkinnedFrames(_frameCount,
				_worldContext.Active().Subsystems().Get<WorldAnimationAttachment>(), lodView);
		}

		// フレーム中に積まれたバッチ転送(メッシュ VB/IB・スキン済み VB ヘッダ等)を描画発行の直前に
		// 1 回だけ submit する(同一 Graphics キューの FIFO 順序が描画前の完了を保証する)。
		// 位置は **UpdateSkinnedFrames / FlushChangedEntities / PreRender より後**: それらが積む転送
		// (SetFrameBounds の dst 量子化ヘッダ、Acquire の VB ヘッダ)を今フレームの描画が読むため。
		// Update より前に置くと 1 フレーム遅れて着地し、CS の書き込み(新窓)とヘッダ(旧窓)が食い違う。
		if (_renderSystem)
		{
			_renderSystem->GetUploads().Flush();
		}

		// コンポーネント可視化(viz.Mode / viz.<型>): 登録済み visualizer が DebugDrawQueue へ発行する。
		// 描画フラッシュ(UiApplication::Tick)より前・one-shot なので毎フレームここで積み直す。
		// チャネル=この world のシーン(プレビュー等の他シーンのビューへ線が漏れない)。
		{
			WorldRenderAttachment* activeRender{
				_worldContext.Active().Subsystems().Get<WorldRenderAttachment>() };
			const DebugDrawChannelScope vizChannel{
				activeRender != nullptr ? reinterpret_cast<uint64_t>(&activeRender->Scene()) : 0ull };
			WorldDebugVisualizer::Get().VisualizeWorld(_worldContext.Active());
		}

		// ギズモの画面一定サイズ/ピック閾値をモニタDPIへ追従させる(ウィンドウを知るのはここ)。
		if (_mainWindow)
		{
			if (PlatformBaseWindow* platformWindow{ _mainWindow->GetPlatformWindow() })
			{
				TransformGizmo::Get().SetDpiScale(platformWindow->GetDpiScale());
			}
		}
		// ギズモの担当 view = キーボードフォーカスのペイン(グローバル単一状態のため、分割時は
		// フォーカスペインだけが Update/描画/ピックする。単面時はメイン=従来と同値)。
		{
			const ViewportId focusedViewport{ _clientList.Focus() };
			TransformGizmo::Get().SetActiveViewId(
				focusedViewport == ViewportId::invalid() ? 0 : focusedViewport.raw);
		}

		// ゲームUI: binding flush → layout → (dirty時のみ)paint。PreRender 後=ゲーム/エディタの
		// UiState::Set が全て済んだ後、描画発行(UiApplication::Tick)の直前に UI 状態を確定する。
		if (_uiSystem && _mainWindow)
		{
			uint32_t uiWidth{ 0 };
			uint32_t uiHeight{ 0 };
			float uiDpiScale{ 1.0f };
			if (PlatformBaseWindow* platformWindow{ _mainWindow->GetPlatformWindow() })
			{
				platformWindow->GetClientSize(uiWidth, uiHeight);
				uiDpiScale = platformWindow->GetDpiScale();
			}
			_uiSystem->Update(deltaSeconds, uiWidth, uiHeight, uiDpiScale);
			// GameUi パスはレイアウト・入力と同一のコンテンツスケールで論理px→物理pxへ射影する。
			if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
			{
				renderer->SetGameUiContentScale(_uiSystem->GetContentScale());
			}
		}

		// viewport 合成矩形(draw item)の発行。**矩形の真実は UI layout(UiViewportSlot の arrange 結果)**で、
		// ここは論理px→backbuffer 物理px 変換(contentScale)と ViewportId 復元だけを行う(発行側=DPI 変換の
		// 責務)。コンポジタと入力配送(hit-test)へ**同じリスト**を配る。
		{
			ViewportDrawItem items[8]{};
			size_t itemCount{ 0 };
			if (_uiSystem)
			{
				const float scale{ _uiSystem->GetContentScale() };
				for (const ui::UiViewportSlotItem& slot : _uiSystem->GetViewportSlots())
				{
					if (itemCount >= std::size(items))
					{
						break;
					}
					// 縁を丸めてから 幅=右-左 で確定する(隣接スロット間にギャップ/重なりを作らない)。
					const int32_t left{ static_cast<int32_t>(std::lround(slot.rect.Left() * scale)) };
					const int32_t top{ static_cast<int32_t>(std::lround(slot.rect.Top() * scale)) };
					const int32_t right{ static_cast<int32_t>(std::lround(slot.rect.Right() * scale)) };
					const int32_t bottom{ static_cast<int32_t>(std::lround(slot.rect.Bottom() * scale)) };
					if (right <= left || bottom <= top)
					{
						continue;
					}
					// リスト順=合成順(スロットは paint 走査順で届く)。
					items[itemCount++] = ViewportDrawItem{ ViewportId{ slot.viewportId }, left, top,
						static_cast<uint32_t>(right - left), static_cast<uint32_t>(bottom - top) };
				}
			}
			// スロットが 1 枚も無ければ何も合成しない(シーンレイヤーは UI ツリーの真実。ゲームUI/デバッグは
			// 別レイヤーなので、HUD の差し替えでスロットが消えることはない)。
			const Span<const ViewportDrawItem> itemSpan{ items, itemCount };
			if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
			{
				renderer->SetViewportDrawItems(*_mainWindow, itemSpan); // draw item はウィンドウ単位
			}
			_clientList.SetDrawItems(itemSpan);
		}

		// OSメッセージのポンプと描画処理を実行。
		UiApplication::GetInstance()->Tick();

		// PostRender: 描画発行の後(readback 消費・World への書き戻し)。
		_tickScheduler.Tick(TickGroup::PostRender, tickInfo);

		// デバッグ描画キューをフレーム末に前進(全ビューポートの flush が読んだ後)。one-shot を消し timed を減衰。
		DebugDrawQueue::Get().EndFrame(deltaSeconds);

		// TAA velocity 用: prevTransform を現 transform へ追従(フレーム末に 1 回・ビュー数非依存)。
		// ワールドの描画アスペクトのフレーム末処理(prevTransform 追従 + retire 済み旧 GPU 実体の破棄)。
		if (WorldRenderAttachment* render{ _worldContext.Active().Subsystems().Get<WorldRenderAttachment>() })
		{
			render->EndFrame();
		}
		// 参照ゼロになった非正本 Resource(CPU データ)の回収。
		if (_resourceManager)
		{
			_resourceManager->CollectGarbage();
		}

		if (_renderSystem)
		{
			_renderSystem->GetDevice().EndFrame();
		}

		// フレームペーシング(r.MaxFPS)。vsync ではなくここで 1 回だけ待つので、ウィンドウが
		// 何枚あってもペースは変わらない。フレームマークより前 = 待ち時間もフレーム時間に含める
		// (stats.FPS が実際の表示レートを示す)。
		{
			ZEN_PROFILE_ZONE_NAMED("FrameLimiter");
			_frameLimiter.Wait();
		}

		ZEN_PROFILE_FRAME_MARK(); // Engine/RHIのフレーム境界をTracyへ通知する。
		++_frameCount;
	}

	TaskSystem& EngineLoop::GetTaskSystem()
	{
		ZEN_ASSERT_MSG(_taskSystem != nullptr, u8"PreInit 前に GetTaskSystem が呼ばれた");
		return *_taskSystem;
	}

	ResourceManager& EngineLoop::GetResourceManager()
	{
		ZEN_ASSERT_MSG(_resourceManager != nullptr, u8"PreInit 前に GetResourceManager が呼ばれた");
		return *_resourceManager;
	}


	RenderSystem& EngineLoop::GetRenderSystem()
	{
		ZEN_ASSERT_MSG(_renderSystem != nullptr, u8"PreInit 前に GetRenderSystem が呼ばれた");
		return *_renderSystem;
	}

	IViewportClient& EngineLoop::GetViewportClient()
	{
		ZEN_ASSERT_MSG(_viewportClient != nullptr, u8"viewport client 未注入で GetViewportClient が呼ばれた");
		return *_viewportClient;
	}

	bool EngineLoop::IsExitRequested() const
	{
		return _exitRequested || (UiApplication::GetInstance() && UiApplication::GetInstance()->IsExitRequested());
	}

	void EngineLoop::Shutdown()
	{
		// play 中に stop せず終了した場合は先に GameWorld を畳む(サブシステムが Initialized のまま
		// World dtor に入ると残存 check に当たるため)。ExitPlay は冪等(非 playing は no-op)。
		ExitPlay();

		// 最初に worker を静止させる(tick/収集ジョブが renderer/world 参照を持つため、リソース破棄より
		// 先に全ジョブを join する)。Shutdown は冪等(ThreadPool 側 CAS ガード)なので dtor 経由の再実行も安全。
		if (_taskSystem)
		{
			_taskSystem->UnregisterNamedThread(TaskExecutionTarget::GameThread);
			_taskSystem->Shutdown();
		}

		// スクリプトの managed 側を先に unload する(managed が entity ハンドル/transform を参照するため。
		// OnDetach の SyncEntity は render がまだ生きているうちに走る)。sink/host の C++ 破棄は下で行う。
		if (_scriptHost)
		{
			_scriptHost->Shutdown();
		}

		// デバイスより先にUI側(スワップチェーン・リソースプール)を破棄する。
		// UiSystem(DrawList 所有)は GameUi パスの供給元なので UiApplication(レンダラ)より後に消す。
		UiApplication::Shutdown();
		_uiSystem.reset();
		_mainWindow.reset();

		// GPU 参照を device(RenderSystem)破棄前に断つ: viewports → プレビュー窓 → editor world の
		// per-world サブシステム。**Subsystems().Deinitialize() が初期化の逆順(sink→anim→physics→render)で
		// 破棄=手書き detach 順を撤廃**。sink は _scriptHost の Impl(C++)をまだ参照するので reset より先。
		g_consoleViewports = nullptr; // dangling 防止(コマンドは以後「未初期化」扱い)
		_viewports.reset();        // ViewportContext 群(scene/deferred 参照を断つ)
		_worldContext.Editor().Subsystems().Deinitialize();

		// スクリプトホスト本体(C++ Impl)を破棄する(sink は上の Deinitialize で破棄済み)。
		_scriptHost.reset();

		// devpreview world(2 個目)も per-world サブシステムを畳んでから破棄する。
		if (_previewWorld)
		{
			_previewWorld->Subsystems().Deinitialize();
			_previewWorld.reset();
		}
		_resourceManager.reset();  // 所有アセット(CPU データ)を解放(参照が残る分は zombie で遅延)
		g_consoleViewportClient = nullptr; // client 破棄前に無効化
		_viewportClient.reset();
		_renderSystem.reset();     // 最後: 共有資源(マテリアルバッファ/PSO/シェーダ)→ device の順で死ぬ
	}
}
