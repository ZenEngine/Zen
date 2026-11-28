#include <ZnEntry/EngineLoop.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Path.h>  // PathOps::Combine(Game.dll 規約パス)
#include <ZnCore/Misc/Paths.h>
#include <ZnFileSystem/IFileProvider.h> // FileExists(Game.dll の既定解決)
#include <ZnCore/Math/MathUtility.h> // Math::DegreesToRadians / RadiansToDegrees(正典)
#include <ZnRhi/Rhi.h>
#include <ZnUi/UiApplication.h>
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h> // WindowCreateInfo(offscreen 指定)
#include <ZnUi/UiRenderer.h>
#include <ZnUi/UiSystem.h>
#include <ZnInput/InputSystem.h>
#include <ZnInput/Gamepad.h>
#include <ZnInput/KeyboardMouseBridge.h>  // キーボード/マウス → フレームごとの変化(各プレイヤーへ配る)
#include <ZnInput/PlayerInput.h>          // ローカルプレイヤー単位の評価器+マッピング+デバイス割り当て
#include <ZnInput/PlayerInputRegistry.h>  // プレイヤー台帳(調停者が積み降ろしする先)
#include <ZnInput/InputArbiter.h>         // 入力文脈の調停者(WorldInputAttachment が要求を宣言する先)
#include <ZnEngine/Input/WorldInputAttachment.h> // per-world: PlayerInputComponent → コンテキスト積み降ろし
#include <ZnEngine/Gameplay/WorldGameSettings.h>
#include <ZnEngine/Gameplay/WorldGameplayGate.h>
#include <ZnEngine/Gameplay/WorldGameClock.h> // ゲーム時計(デバッグ用 Pause/Step。Docs/Design/PlayPause.md)
#include <chrono> // DeriveSeedFromClock
#include <ZnUiCore/Widgets/UiOverlay.h>      // 既定 UI コンテンツ(viewport スロットの器)
#include <ZnUiCore/Widgets/UiViewportSlot.h> // シーン viewport の合成先スロット(矩形の真実=UI layout)
#include <ZnAppCore/Window.h> // PlatformBaseWindow::GetClientSize(UIビューポートサイズ)
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderTextureSystem.h>
#include <ZnRenderer/TextureStreamer.h>
#include <ZnRenderer/MeshStreamer.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/SkyAtmosphereFeature.h> // プレビュー窓の空
#include "StandaloneLevel.h"                  // --level=<identity>(スタンドアロンのレベル起動)
#include "StartupAsset.h"                     // --experience=<identity>(起動時の Experience の指定)
#include <ZnEngine/Assets/ResProjectSettings.h>
#include <ZnEngine/Assets/ResScriptData.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <algorithm>
#include <cstdlib>
#include <string>
#include <string_view>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include "EffectConsole.h" // effect.spawn / effect.clear(検証用)
#include <ZnEngine/Debug/ComponentVisualizer.h>
#include <ZnEngine/Debug/EditorIconRegistry.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnScripting/ScriptHost.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnRenderCore/RenderPhaseStats.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnEngine/RenderViewBuilder.h> // ギズモの Update 用に担当 view の行列を組む
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderIntegration/DevContent.h>
#include <ZnRenderIntegration/FramePacket.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnEngine/Components/StaticMeshComponent.h> // entity.hide(資産 guid で Entity を隠す。計測用)
#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h> // RegisterEngineComponentRenderBinders
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Terrain/WorldTerrainGenerationAdoption.h> // 地形の世代切り替えの採用判断(描画+物理 Ready)
#include <ZnEngine/Assets/WorldPlacedGenerationAdoption.h>   // 焼き込み配置の世代切り替えの採用判断(変わったセクタ一式の描画+物理 Ready)
#include <ZnNavigationIntegration/WorldNavigation.h>
#include <ZnRenderIntegration/WorldPartitionRenderSink.h>
#include <ZnWorldPartition/WorldPartitionSubsystem.h>
#include "WorldPartitionDebugMap.h"
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/GameViewportClient.h> // 実行側 client(CameraDirector の確定 Frame を読む+入力所有)
#include <ZnEngine/Camera/WorldCameraAttachment.h> // per-world: View ごとの CameraDirector(視点の唯一の書き手)
#include <ZnEngine/Entity/Entity.h> // camera.target(名前 → Entity)
#include <ZnEngine/Entity/PlayWorldSetup.h> // PopulatePlayWorld(サブシステム→複製の起動順の真実)
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/StringParse.h> // ParseFloatOr(camera.set 等のコンソール引数パースの正典)
#include <cstddef>
#include <cstring>
#include <ZnEngine/ViewPresentation.h>
#include <cmath>
#include <memory>
#include <optional>
#include <vector>


// @TODO Remove
#include <ZnUi/Widgets/UiWindow.h>

#include <condition_variable>
#include <mutex>
#include <thread>
namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEngineLoop, Info, All);

		// 未指定の seed を実時間から決める(0 にならないよう最下位ビットを立てる。Docs/Design/GameVerificationLoop.md §6.2)。
		[[nodiscard]] uint64_t DeriveSeedFromClock()
		{
			const auto now{ std::chrono::system_clock::now().time_since_epoch() };
			return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count()) | 1u;
		}

		// ---- カメラ再現コンソールコマンド(比較/A-B 用。参照リファレンスと同じ視点を固定して撮る) ----
		// 現在の EngineLoop が注入した viewport client。camera.set/get はこれを介して姿勢を読み書きする。
		IViewportClient* g_consoleViewportClient{ nullptr };
		// 実行中(play)の実行側 client と GameWorld。camera.target/camera.cut は GameWorld の CameraDirector を叩く。
		GameViewportClient* g_consoleGameViewportClient{ nullptr };
		World* g_consoleGameWorld{ nullptr };

		// 実行中のメインビューポート所有者の切替要求(console: play.eject)。Tick が消費して PossessGameView を呼ぶ
		// (描画中/コマンド実行中に client 差し替えをしない=pending パターン)。
		enum class PossessRequest : uint8_t { None, Possess, Eject, Toggle };
		PossessRequest g_possessRequest{ PossessRequest::None };
		float g_cameraSpinYawRadPerSec{ 0.0f };   // camera.spin(検証用の連続回転)
		float g_cameraSpinPitchRadPerSec{ 0.0f };
		Vector3f g_cameraMoveWorldPerSec{ 0.0f, 0.0f, 0.0f }; // camera.spin の平行移動(ワールド軸, 単位/s)

#if !ZEN_BUILD_RETAIL
		// debug.crash <av|abort|check> — わざと落とす(開発用。Retail には無い)。クラッシュ時の診断・ダンプ収集の仕組み
		// (無人実行のクラッシュハンドラ・ミニダンプ・RenderCheck の失敗報告)を、GoogleTest を通さない実際のプロセスで確かめるため。
		zen::ConsoleCommand g_cmdDebugCrash{
			u8"debug.crash",
			u8"わざと落とす(開発用)。 debug.crash av(アクセス違反)| abort | check(Check 失敗)",
			[](Span<const StringView> args)
			{
				const StringView kind{ args.empty() ? StringView{ u8"av" } : args[0] };
				ZEN_LOG(LogEngineLoop, Warning, u8"[debug.crash] {Kind} で落とします(開発用コマンド)", kind);
				Logger::Flush();
				if (kind == StringView{ u8"abort" })
				{
					std::abort();
				}
				if (kind == StringView{ u8"check" })
				{
					ZEN_CHECK_MSG(false, u8"debug.crash check");
				}
				volatile int32_t* const pointer{ nullptr };
				*pointer = 1;
			} };
#endif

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

		// app.quit — 次のフレーム先頭でループを終了する(自動化/エージェント用。--exit-frame の対話版)。
		// 受け付けだけ行い、EngineLoop::Tick が消費して _exitRequested を立てる(コマンド実行中に破棄を始めない)。
		bool g_quitRequested{ false };
		zen::ConsoleCommand g_cmdAppQuit{
			u8"app.quit",
			u8"ランタイムを終了する(次フレームで停止。console.exec / --exec-at から呼べる)",
			[](Span<const StringView>)
			{
				g_quitRequested = true;
				ZEN_LOG(LogEngineLoop, Info, u8"[app.quit] 終了を要求しました");
			}
		};

		// play.eject [0|1] — 実行中にメインビューポートの所有者を切り替える。1=eject(編集側の自由カメラ+
		// 編集操作へ返す。実行は続く)、0=possess(実行側=ゲームカメラ+ゲーム入力へ戻す)。省略でトグル。
		zen::ConsoleCommand g_cmdPlayEject{
			u8"play.eject",
			u8"実行中の視点/入力を編集側(1)⇄実行側(0)で切り替える。 play.eject [0|1](省略でトグル)",
			[](Span<const StringView> args)
			{
				g_possessRequest = args.size() >= 1
					? (ParseFloatOr(args[0], 1.0f) != 0.0f ? PossessRequest::Eject : PossessRequest::Possess)
					: PossessRequest::Toggle;
			}
		};

		// ---- デバッグ用 Pause/Step(Docs/Design/PlayPause.md §10)。受け付けだけ行い、反映は次のフレーム先頭
		//      (EngineLoop::Tick の ApplyPauseCommands = 時計の BeginFrame の直前)。Play 中の GameWorld にだけ効く。 ----
		enum class PauseCommand : uint8_t { None, Pause, Resume, Toggle };
		PauseCommand g_pauseCommand{ PauseCommand::None };
		uint32_t g_stepRequests{ 0 };
		// 編集中に受けた Pause 要求(game.reset = 「Pause 予約 → Play」)。次の Play の最初のフレーム先頭で時計へ写す
		// (Play 中の play.pause と違い、edit 中の要求を捨てない。GameVerificationLoop.md §2.2)。
		bool g_pauseOnNextPlay{ false };
		// Step 幅の設定は Play をまたいで保つ(Play ごとに作り直す時計へ毎フレーム写す)。
		WorldGameClock::StepMode g_stepMode{ WorldGameClock::StepMode::FixedStep };

		zen::ConsoleCommand g_cmdPlayPause{
			u8"play.pause",
			u8"実行中のゲームを一時停止する(デバッグ用。準備中なら準備完了で止まる予約になる)",
			[](Span<const StringView>) { g_pauseCommand = PauseCommand::Pause; }
		};
		zen::ConsoleCommand g_cmdPlayResume{
			u8"play.resume",
			u8"一時停止を解除する",
			[](Span<const StringView>) { g_pauseCommand = PauseCommand::Resume; }
		};
		zen::ConsoleCommand g_cmdPlayTogglePause{
			u8"play.togglepause",
			u8"一時停止/解除を切り替える(Pause キー)",
			[](Span<const StringView>) { g_pauseCommand = PauseCommand::Toggle; }
		};
		// play.step [n] — n フレーム進める(1 フレームに 1 つずつ消費)。Pause していなければ Pause してから進める。
		zen::ConsoleCommand g_cmdPlayStep{
			u8"play.step",
			u8"一時停止中のゲームを n フレーム進める(既定 1)。 play.step [n]",
			[](Span<const StringView> args)
			{
				const float count{ args.size() >= 1 ? ParseFloatOr(args[0], 1.0f) : 1.0f };
				g_stepRequests += count >= 1.0f ? static_cast<uint32_t>(count) : 1u;
			}
		};
		// play.stepmode fixed|last — Step 幅: 物理の固定刻み(既定)/ 最後の通常実行フレームの dt(PlayPause.md §8)。
		zen::ConsoleCommand g_cmdPlayStepMode{
			u8"play.stepmode",
			u8"Step 幅を切り替える。 play.stepmode fixed|last(fixed = 物理の固定刻み / last = 最後の通常実行フレームの dt)",
			[](Span<const StringView> args)
			{
				if (args.empty())
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[play.stepmode] 引数が必要です: fixed | last");
					return;
				}
				g_stepMode = args[0] == StringView{ u8"last" }
					? WorldGameClock::StepMode::LastNormalDelta : WorldGameClock::StepMode::FixedStep;
				ZEN_LOG(LogEngineLoop, Info, u8"[play.stepmode] {Mode}",
					g_stepMode == WorldGameClock::StepMode::LastNormalDelta ? u8"last" : u8"fixed");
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

		// camera.target <entityName|-> [blendSeconds] — 実行中に映すカメラ Entity を明示する(CameraDirector::SetTarget)。
		// "-" でターゲット解除(自動=最初の CameraComponent へ戻る)。秒省略=カット(履歴リセット)。
		zen::ConsoleCommand g_cmdCameraTarget{
			u8"camera.target",
			u8"実行中に映すカメラ Entity を指定。 camera.target <entityName|-> [blendSeconds](省略=カット)",
			[](Span<const StringView> args)
			{
				if (g_consoleGameViewportClient == nullptr || g_consoleGameWorld == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.target] 実行モードではありません");
					return;
				}
				CameraDirector* const director{ g_consoleGameViewportClient->Director() };
				if (director == nullptr || args.size() < 1)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.target] 引数不足。 camera.target <entityName|-> [blendSeconds]");
					return;
				}
				const float seconds{ args.size() >= 2 ? ParseFloatOr(args[1], 0.0f) : 0.0f };
				const CameraTransitionSpec spec{ CameraTransitionSpec::Blend(seconds) };
				if (args[0] == StringView{ u8"-" })
				{
					director->ClearTarget(spec);
					ZEN_LOG(LogEngineLoop, Info, u8"[camera.target] ターゲット解除(自動選択へ) blend={Sec}s", seconds);
					return;
				}
				const std::string name{ reinterpret_cast<const char*>(args[0].data()), args[0].size() };
				for (Entity& entity : g_consoleGameWorld->Entities())
				{
					if (entity.GetName() == name)
					{
						director->SetTarget(entity.GetId(), spec);
						ZEN_LOG(LogEngineLoop, Info, u8"[camera.target] {Name} blend={Sec}s", args[0], seconds);
						return;
					}
				}
				ZEN_LOG(LogEngineLoop, Warning, u8"[camera.target] Entity が見つかりません: {Name}", args[0]);
			}
		};

		// camera.cut — 実行中の視点に明示の不連続を入れる(テンポラル履歴のリセット検証用)。
		zen::ConsoleCommand g_cmdCameraCut{
			u8"camera.cut",
			u8"実行中の視点にカット(不連続)を入れる=テンポラル履歴をリセット",
			[](Span<const StringView>)
			{
				CameraDirector* const director{ g_consoleGameViewportClient != nullptr ? g_consoleGameViewportClient->Director() : nullptr };
				if (director == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.cut] 実行モードではありません");
					return;
				}
				director->Cut();
				ZEN_LOG(LogEngineLoop, Info, u8"[camera.cut] serial={Serial}", director->Frame().cameraCutSerial + 1u);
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

		// scene.snaptofloor — 選択エンティティを床へスナップ(End キー)。経路は camera.frameselected と同じ
		// (パネルにフォーカスがあるときエディタが送る。ビューポート内では client が OnKey で直接拾う)。
		zen::ConsoleCommand g_cmdSceneSnapToFloor{
			u8"scene.snaptofloor",
			u8"選択エンティティを直下の床(地形/メッシュ上面)へスナップする(End)",
			[](Span<const StringView>)
			{
				if (g_consoleViewportClient == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[scene.snaptofloor] ビューポート未初期化");
					return;
				}
				g_consoleViewportClient->RequestSnapSelectionToFloor();
			}
		};

		// viewport.grid — メインビューポートの床グリッド表示切替。真実は per-view 設定
		// (RenderViewSettings.showGrid)のみ。エディタの Viewport メニューがこのコマンドを送る
		// (コンソールからも直接叩ける)。
		ViewportContextRegistry* g_consoleViewports{ nullptr };
		ViewportId g_consoleMainViewportId{};

		// asset.reload — 資産の再ロード(エディタの保存 → 再 cook → パス再送と同じ経路 = RenderSceneBinder::OnAssetPathRegistered)。
		// 開発・検証用: 再ロード中に旧世代で描き続けること、新しい世代が読めないとき旧世代を維持することを実機で確かめる。
		ResourceManager* g_consoleResources{ nullptr };
		WorldContext* g_consoleWorldContext{ nullptr };
		zen::ConsoleCommand g_cmdAssetReload{
			u8"asset.reload",
			u8"資産を再ロードする(アクティブな World の描画結線で)。 asset.reload <guid> [新しい絶対パス](パスを渡すと先に登録を差し替える。"
			u8"存在しないパスで読み込み失敗を起こせる)",
			[](Span<const StringView> args)
			{
				if (g_consoleResources == nullptr || g_consoleWorldContext == nullptr || args.empty())
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[asset.reload] 未初期化か引数不足。 asset.reload <guid> [path]");
					return;
				}
				const std::optional<Guid> guid{ Guid::TryParse(std::u8string_view{ args[0].GetData(), args[0].Len() }) };
				if (!guid)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[asset.reload] Guid を読めません");
					return;
				}
				if (args.size() >= 2)
				{
					g_consoleResources->RegisterAssetPath(ResourceId{ *guid }, std::u8string{ args[1].GetData(), args[1].Len() });
				}
				WorldRenderAttachment* render{ g_consoleWorldContext->Active().Subsystems().Get<WorldRenderAttachment>() };
				if (render == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[asset.reload] アクティブな World に描画結線がありません");
					return;
				}
				render->Binding().OnAssetPathRegistered(*guid);
				ZEN_LOG(LogEngineLoop, Info, u8"[asset.reload] {Guid}", guid->ToString().GetData());
			}
		};

		// entity.hide — StaticMesh 資産の guid か Entity 名の部分一致で、アクティブな World の Entity の永続可視フラグを切り替える
		// (World::SetVisible = 描画結線の入口で落ちる。影・RT シーンからも消える)。計測用: 資産を隠した差分で資産別の GPU 時間を出す
		// (Docs/Design/MeshletCookQuality.md §46)。
		zen::ConsoleCommand g_cmdEntityHide{
			u8"entity.hide",
			u8"StaticMesh 資産の guid か Entity 名の部分一致で Entity を隠す / 戻す。 entity.hide <guid|名前>[,<guid|名前>...] [0|1](省略 = 0 = 隠す)",
			[](Span<const StringView> args)
			{
				if (g_consoleWorldContext == nullptr || args.empty())
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[entity.hide] 未初期化か引数不足。 entity.hide <guid|名前>[,...] [0|1]");
					return;
				}
				const bool visible{ args.size() >= 2 && ParseFloatOr(args[1], 0.0f) != 0.0f };
				struct Key final
				{
					std::string name{};
					std::optional<Guid> guid{};
				};
				std::vector<Key> keys{};
				{
					const std::string_view list{ reinterpret_cast<const char*>(args[0].GetData()), args[0].Len() };
					size_t begin{ 0 };
					while (begin <= list.size())
					{
						const size_t end{ list.find(',', begin) };
						const std::string_view item{ list.substr(begin, end == std::string_view::npos ? std::string_view::npos : end - begin) };
						if (!item.empty())
						{
							Key key{};
							key.name = std::string{ item };
							key.guid = Guid::TryParse(std::u8string_view{ reinterpret_cast<const char8_t*>(item.data()), item.size() });
							keys.push_back(std::move(key));
						}
						if (end == std::string_view::npos)
						{
							break;
						}
						begin = end + 1;
					}
				}
				World& world{ g_consoleWorldContext->Active() };
				uint32_t matched{ 0 };
				uint32_t changed{ 0 };
				uint32_t total{ 0 };
				for (StaticMeshComponent* mesh : world.ComponentsOf<StaticMeshComponent>())
				{
					Entity* owner{ world.GetEntity(mesh->GetOwner()) };
					if (owner == nullptr)
					{
						continue;
					}
					if (total < 3)
					{
						// 鍵の書き方(guid の形式・名前)を確かめる手がかり。
						ZEN_LOG(LogEngineLoop, Info, u8"[entity.hide] 例 {Name} {Guid}", reinterpret_cast<const char8_t*>(owner->GetName().c_str()),
							mesh->Mesh().GetResourceId().ToString().GetData());
					}
					++total;
					bool hit{ false };
					for (const Key& key : keys)
					{
						hit = key.guid ? (mesh->Mesh().GetResourceId() == *key.guid) : (owner->GetName().find(key.name) != std::string::npos);
						if (hit)
						{
							break;
						}
					}
					if (!hit)
					{
						continue;
					}
					++matched;
					if (owner->IsVisible() != visible)
					{
						world.SetVisible(owner->GetId(), visible);
						++changed;
					}
				}
				ZEN_LOG(LogEngineLoop, Info, u8"[entity.hide] keys {Keys} components {Total} matched {Matched} changed {Changed} visible {Visible}",
					static_cast<uint32_t>(keys.size()), total, matched, changed, visible ? 1u : 0u);
			}
		};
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
				ViewportContext* context{ g_consoleViewports != nullptr
					? g_consoleViewports->get(g_consoleMainViewportId) : nullptr };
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
				ViewportContext* context{ g_consoleViewports != nullptr
					? g_consoleViewports->get(g_consoleMainViewportId) : nullptr };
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
				ViewportContext* context{ g_consoleViewports != nullptr
					? g_consoleViewports->get(g_consoleMainViewportId) : nullptr };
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
				ViewportContext* context{ g_consoleViewports != nullptr
					? g_consoleViewports->get(g_consoleMainViewportId) : nullptr };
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
				ViewportContext* context{ g_consoleViewports != nullptr
					? g_consoleViewports->get(g_consoleMainViewportId) : nullptr };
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


		// フレームレート上限(0=無制限)。**ペーシングの単一の決定点**で、既定の vsync OFF(r.VSync)と対。
		// vsync は窓ごとの Present に紐づくため、ウィンドウが増えると vblank 待ちが直列化してフレーム
		// レートが落ちる。ループに 1 つのリミッタなら窓数に依存しない。
		CVarInt GCVarMaxFps{ u8"r.MaxFPS", 120,
			u8"フレームレート上限(0=無制限)。ペーシングはこれが担う(r.VSync は既定 OFF)" };

		// メインの窓のクライアント寸法(画素)。"WxH"(例 1280x720)= 枠付きの窓をその大きさにする。空 = ユーザー設定(Settings.toml の
		// [Display])と既定に任せる。コマンドライン(--cvars r.SetRes=1280x720)で立てると窓を作る前に効き、ユーザー設定より強い
		// (C# の DisplaySettings の Width / Height / Mode は Locked になる)。コンソールで打てば実行中の窓をその大きさにする。
		// 自動検証(RenderCheck)はシナリオの解像度をこれで渡す = 撮影寸法がユーザー設定に左右されない。
		CVarString GCVarSetRes{ u8"r.SetRes", u8"",
			u8"メインの窓の大きさ \"WxH\"(例 1280x720。枠付きの窓)。空 = ユーザー設定に任せる。コマンドラインで立てるとユーザー設定より強い" };

		/** "WxH" を解析する(幅 320..16384・高さ 240..16384 = DisplaySettings の範囲)。空・形式違い・範囲外は false。 */
		[[nodiscard]] bool TryParseResolution(const StringView text, int32_t& outWidth, int32_t& outHeight)
		{
			const std::string value{ reinterpret_cast<const char*>(text.GetData()), static_cast<size_t>(text.Len()) };
			const size_t separator{ value.find_first_of("xX") };
			if (separator == std::string::npos || separator == 0 || separator + 1 >= value.size())
			{
				return false;
			}
			const auto parse = [](const std::string& digits, int32_t& out) -> bool
			{
				if (digits.empty() || digits.size() > 5 || digits.find_first_not_of("0123456789") != std::string::npos)
				{
					return false;
				}
				out = static_cast<int32_t>(std::stoul(digits));
				return true;
			};
			int32_t width{ 0 };
			int32_t height{ 0 };
			if (!parse(value.substr(0, separator), width) || !parse(value.substr(separator + 1), height)
				|| width < 320 || width > 16384 || height < 240 || height > 16384)
			{
				return false;
			}
			outWidth = width;
			outHeight = height;
			return true;
		}

		/**
		* 起動時 CVar 設定(--cvars="name=value,name2=value2,...")を設定元 CommandLine で適用する。
		* only が空でなければその名前だけ、skip が空でなければその名前を飛ばす(r.SetRes だけ窓を作る前に先に適用するため)。
		*/
		void ApplyCommandLineCVars(const std::string_view only, const std::string_view skip)
		{
			const std::optional<StringView> cvars{ CommandLine::Get().GetOptionValue(u8"cvars") };
			if (!cvars)
			{
				return;
			}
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
				const bool wellFormed{ eq != std::string::npos && eq > 0 && eq + 1 < entry.size() };
				const std::string_view name{ wellFormed ? std::string_view{ entry }.substr(0, eq) : std::string_view{} };
				const bool selected{ (only.empty() || name == only) && (skip.empty() || name != skip) };
				if (!wellFormed && !entry.empty() && only.empty())
				{
					// "name=value" 以外(= が無い・名前や値が空)は黙って捨てず警告する(自動検証で条件の不成立を見逃さない)。
					ZEN_LOG(LogEngineLoop, Warning, u8"[cvars] 形式が違う(name=value): {Entry}",
						StringView{ reinterpret_cast<const char8_t*>(entry.c_str()), entry.size() });
				}
				if (wellFormed && selected)
				{
					entry[eq] = ' ';
					const String command{ reinterpret_cast<const char8_t*>(entry.c_str()), entry.size() };
					const ConsoleRegistry::ExecuteResult result{ ConsoleRegistry::Get().ExecuteWithStatus(command, CVarSetBy::CommandLine) };
					if (result.succeeded)
					{
						ZEN_LOG(LogEngineLoop, Info, u8"[cvars] {Result}", result.message.GetData());
					}
					else
					{
						// 自動検証で「意図した条件が成立しないまま進む」のを見逃さないよう警告にする(RenderCheck は警告で失敗する)。
						ZEN_LOG(LogEngineLoop, Warning, u8"[cvars] {Result}", result.message.GetData());
					}
				}
				if (comma == std::string::npos) { break; }
				start = comma + 1;
			}
		}

		// デバッグ用: TaskGroup/ParallelFor を fork せず呼び出しスレッドで inline 実行する
		// (データ競合の切り分け・決定的な再現用。tick 並列/collect 並列/並列記録が一括で単一スレッド化)。
		CVarBool GCVarTaskSingleThreaded{ u8"task.SingleThreaded", false,
			u8"並列ジョブ(TaskGroup/ParallelFor)を単一スレッドで inline 実行: 0=Off 1=On(デバッグ用)" };

		// 自動検証用: 壁時計の代わりに固定の時間刻みでフレームを進める(> 0 のとき)。同じフレーム番号で撮った画像が
		// 実行ごとの速さに左右されない(水面・風・雲などの時間で動く表現が同じ時刻になる)。0 = 壁時計(既定)。
		CVarFloat GCVarFixedDeltaSeconds{ u8"app.FixedDeltaSeconds", 0.0f,
			u8"固定の時間刻み(秒)。> 0 で壁時計の代わりに使う(自動検証・画像比較用)。0 = 壁時計" };

		// フレーム位相の CPU 時間内訳(ゲームスレッド上の壁時計)。sim/render パイプライン化の利得見積り用:
		// 重ねられる上限は min(Sim, Render)。N>0 で N フレームごとに平均/最大をログへ出す(全構成で有効)。
		// Tracy 有効時は同じ値をフレームごとに plot する("Phase * ms")。
		// 同じ間隔で GPU 壁時計(RenderGraphProfiler::GetLatestGpuFrameMs)も [GpuFrame] 行に出す。CPU 律速のシーンでは
		// GPU 側の利得がフレーム時間に出ないため、GPU は別に見る(Docs/Design/VeniceGpuGapPlan.md §0)。
		CVarInt GCVarStatsFramePhases{ u8"stats.FramePhases", 0,
			u8"フレーム位相の CPU 時間内訳を N フレームごとにログ出力(0=Off)" };

		// 位相の区切り(EngineLoop::Tick の実行順)。
		//   BeginFrame = Device::BeginFrame(N-MaxFramesInFlight のフェンス待ち=GPU 律速ならここが膨らむ)+回収
		//   Sim        = PumpLoads〜PreRender tick(入力・UI 配送・カメラ・Update・自動化フック)〜遅延破棄 flush
		//   PreDraw    = 可視化・ギズモ・ゲームUI の layout/paint・viewport draw item 発行(ゲーム側の準備)
		//   Extract    = ExtractFrame(FlushChangedEntities〜UpdateSkinnedFrames〜フレームパケットの組み立て〜Uploads.Flush〜公開。
		//                ゲーム側 → 描画側の受け渡しはここだけ)
		//   Render     = UiApplication::Tick(OS メッセージ+グラフ構築/記録/Submit)から待ちを除いた CPU 実作業
		//   RenderWait = Render 内の待ち(frame latency ゲート+Present)。GPU 律速ならここが膨らむ
		//   PostRender = PostRender tick+フレーム末処理+Device::EndFrame
		enum class FramePhase : uint8_t { BeginFrame, Sim, Extract, PreDraw, Render, RenderWait, PostRender, Count };

		// Tick 内のローカル変数が位相を跨ぐのでスコープ型にせず、Begin(次位相) が前位相を閉じるマーカー式。
		class FramePhaseTimer final
		{
		public:
			void Begin(const FramePhase phase)
			{
				Close();
				_current = phase;
				_start = PlatformInstant::Now();
			}

			// 閉じ済み位相の時間の一部を別位相へ付け替える(Render 内の待ちを RenderWait へ分離する用)。
			void Move(const FramePhase from, const FramePhase to, const double ms)
			{
				_frameMs[static_cast<size_t>(from)] -= ms;
				_frameMs[static_cast<size_t>(to)] += ms;
			}

			// 別のスレッドで測った時間を位相へ足す(sim と描画を重ねるモードの Render)。
			void Add(const FramePhase phase, const double ms)
			{
				_frameMs[static_cast<size_t>(phase)] += ms;
			}

			// このフレームで回収できた GPU 壁時計(ms)を足す。0 = 未回収(描画していない・MaxFramesInFlight 前の計測が無い)は
			// 平均の分母に入れない(位相のフレーム数とは別に数える)。
			void AddGpuFrameMs(const double ms)
			{
				if (ms <= 0.0)
				{
					return;
				}
				_gpuSumMs += ms;
				_gpuMaxMs = (std::max)(_gpuMaxMs, ms);
				++_gpuFrames;
			}

			// 最終位相を閉じて集計する。intervalFrames<=0 なら蓄積を捨てる(CVar を切った後に古い値を残さない)。
			void EndFrame(const int32_t intervalFrames)
			{
				Close();
				_current = FramePhase::Count;

				static constexpr const char* kPlotNames[]{ "Phase BeginFrame ms", "Phase Sim ms", "Phase Extract ms",
					"Phase PreDraw ms", "Phase Render ms", "Phase RenderWait ms", "Phase PostRender ms" };
				static_assert(std::size(kPlotNames) == static_cast<size_t>(FramePhase::Count));
				for (size_t i{ 0 }; i < std::size(_frameMs); ++i)
				{
					ZEN_PROFILE_PLOT(kPlotNames[i], _frameMs[i]);
					_sumMs[i] += _frameMs[i];
					_maxMs[i] = (std::max)(_maxMs[i], _frameMs[i]);
					_frameMs[i] = 0.0;
				}
				++_frames;

				if (intervalFrames <= 0)
				{
					Reset();
					return;
				}
				if (_frames < static_cast<uint32_t>(intervalFrames))
				{
					return;
				}
				const double inv{ 1.0 / static_cast<double>(_frames) };
				const auto avg = [&](const FramePhase phase) { return _sumMs[static_cast<size_t>(phase)] * inv; };
				const auto peak = [&](const FramePhase phase) { return _maxMs[static_cast<size_t>(phase)]; };
				ZEN_LOG(LogEngineLoop, Info,
					u8"[FramePhases] {Frames}f avg(max) ms: BeginFrame {A0:.3f}({M0:.3f}) Sim {A1:.3f}({M1:.3f}) "
					u8"Extract {A2:.3f}({M2:.3f}) PreDraw {A3:.3f}({M3:.3f}) Render {A4:.3f}({M4:.3f}) "
					u8"RenderWait {A6:.3f}({M6:.3f}) PostRender {A5:.3f}({M5:.3f})",
					_frames,
					avg(FramePhase::BeginFrame), peak(FramePhase::BeginFrame),
					avg(FramePhase::Sim), peak(FramePhase::Sim),
					avg(FramePhase::Extract), peak(FramePhase::Extract),
					avg(FramePhase::PreDraw), peak(FramePhase::PreDraw),
					avg(FramePhase::Render), peak(FramePhase::Render),
					avg(FramePhase::RenderWait), peak(FramePhase::RenderWait),
					avg(FramePhase::PostRender), peak(FramePhase::PostRender));
				// GPU 壁時計は回収できたフレームだけで平均する(N は位相の {Frames} と一致しないことがある)。
				// 1 つも回収できなかった区間(ヘッドレス・全窓非表示)は行を出さない。
				if (_gpuFrames > 0)
				{
					ZEN_LOG(LogEngineLoop, Info, u8"[GpuFrame] {N}f avg(max) ms: {Avg:.3f}({Max:.3f})",
						_gpuFrames, _gpuSumMs / static_cast<double>(_gpuFrames), _gpuMaxMs);
				}
				Reset();
			}

		private:
			void Close()
			{
				if (_current != FramePhase::Count)
				{
					_frameMs[static_cast<size_t>(_current)] += _start.ElapsedAsSeconds() * 1000.0;
				}
			}

			void Reset()
			{
				_frames = 0;
				for (size_t i{ 0 }; i < std::size(_sumMs); ++i)
				{
					_sumMs[i] = 0.0;
					_maxMs[i] = 0.0;
				}
				_gpuFrames = 0;
				_gpuSumMs = 0.0;
				_gpuMaxMs = 0.0;
			}

			static constexpr size_t kCount{ static_cast<size_t>(FramePhase::Count) };
			PlatformInstant _start{};
			FramePhase _current{ FramePhase::Count };
			uint32_t _frames{ 0 };
			double _frameMs[kCount]{};
			double _sumMs[kCount]{};
			double _maxMs[kCount]{};
			// GPU 壁時計(回収できたフレームだけ)。位相とは別の分母。
			uint32_t _gpuFrames{ 0 };
			double _gpuSumMs{ 0.0 };
			double _gpuMaxMs{ 0.0 };
		};

		FramePhaseTimer g_framePhaseTimer{};

		// 描画シーンへの**窓外書き込み**(同期点の外でのゲーム側書き込み)を site 別に N フレームごとにログへ出す。
		// RenderThread 化の前に同期点へ寄せる(または描画側の所有へ移す)対象の洗い出し用。
		// 描画中(freeze)の書き込みはこれとは別に常時 assert(RenderSceneWriteGate)。
		// 検証モード(RenderThread_WorldPartition_FastGeo_Review.md §7-5 の段 3): 公開したフレームパケットを、次の tick の sim の後に消費する。
		// スレッドは増やさない。「公開後にゲーム側が進んでも描画が壊れない」を確かめるためのスイッチで、表示は 1 フレーム遅れる。
		CVarInt GCVarFramePacketDeferConsume{ u8"r.FramePacket.DeferConsume", 0,
			u8"フレームパケットを次の tick の sim の後に消費する(検証用。0=Off / 1=On。表示が 1 フレーム遅れる)" };

		// sim と描画を重ねる(§7-5 の段 7。モデル A): フレーム N の描画を別のスレッド(描画の連鎖)で走らせ、その間にフレーム N+1 の
		// sim を進める。ゲーム側は同期点 N+1 の頭で描画 N の完了を待つ。順序は r.FramePacket.DeferConsume と同じで、描画が並行になる。
		// 既定は Off(今までどおり、同じスレッドで公開の直後に描く)。
		CVarInt GCVarFramePacketOverlap{ u8"r.FramePacket.Overlap", 0,
			u8"フレーム N の描画と、フレーム N+1 の sim を並行に走らせる(0=Off / 1=On。表示は 1 フレーム遅れる)" };

		CVarInt GCVarStatsSceneWrites{ u8"stats.SceneWrites", 0,
			u8"ゲーム側からの描画側の利用を site 別に N フレームごとにログ出力(0=Off)。窓外書き込みと、同期点の窓の中の読み書き(§7-7 の基準 1)" };

		void ReportOutOfWindowSceneWrites(const uint64_t frameCount)
		{
			const int32_t interval{ GCVarStatsSceneWrites.Get() };
			// 窓の中の利用は、この統計を出す間だけ数える(呼び出しの多い入口の負荷を既定で 0 にする)。
			RenderSceneWriteGate::SetInWindowCounting(interval > 0);
			if (interval <= 0 || frameCount % static_cast<uint64_t>(interval) != 0)
			{
				return;
			}
			RenderSceneWriteGate::SiteCount sites[96]{};
			const size_t count{ RenderSceneWriteGate::ConsumeOutOfWindowWrites(sites, std::size(sites)) };
			if (count == 0)
			{
				ZEN_LOG(LogEngineLoop, Info, u8"[SceneWrites] 直近 {Frames}f: 窓外書き込みなし", interval);
			}
			for (size_t i{ 0 }; i < count; ++i)
			{
				ZEN_LOG(LogEngineLoop, Info, u8"[SceneWrites] 直近 {Frames}f: {Site} x{Count}",
					interval, sites[i].site, sites[i].count);
			}
			// 同期点の窓の中で、ゲーム側が描画側の持ち物を読み書きした回数(待たない形 = モデル B では 0 にする物。§7-7 の段 B0)。
			const size_t windowCount{ RenderSceneWriteGate::ConsumeInWindowAccesses(sites, std::size(sites)) };
			if (windowCount == 0)
			{
				ZEN_LOG(LogEngineLoop, Info, u8"[SceneAccess] 直近 {Frames}f: 窓の中の描画側の利用なし", interval);
			}
			uint64_t total{ 0 };
			for (size_t i{ 0 }; i < windowCount; ++i)
			{
				total += sites[i].count;
				ZEN_LOG(LogEngineLoop, Info, u8"[SceneAccess] 直近 {Frames}f: {Site} x{Count}",
					interval, sites[i].site, sites[i].count);
			}
			if (windowCount != 0)
			{
				ZEN_LOG(LogEngineLoop, Info, u8"[SceneAccess] 直近 {Frames}f: 合計 {Sites} か所 / {Total} 回", interval, windowCount, total);
			}
		}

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


	/**
	* IViewPresentation の実装(メイン viewport の画面フェード + 見え方の先読み)。VideoMemoryBudget.md §8.2 段階 5。
	* 先読みは RenderSystem::PrefetchView(ゲートは上限フレームで必ず終端 = 待ち続けない)。暗転明けは ScreenFade が
	* テクスチャの待ちを求めたら今のカメラの見え方を先読みし、そのゲートの終端で戻し始める。
	*/
	class EngineViewPresentation final : public IViewPresentation
	{
	public:
		EngineViewPresentation(RenderSystem& renderSystem, ViewportContextRegistry& viewports, const ViewportId mainViewport)
			: _renderSystem{ renderSystem }, _viewports{ viewports }, _mainViewport{ mainViewport }
		{
		}

		ScreenFade* GetScreenFade(const int32_t view) override
		{
			return view == 0 ? &_fade : nullptr;
		}

		uint32_t PrefetchCamera(const int32_t view, const CameraState& camera, const float maxWaitSeconds) override
		{
			ViewportContext* const context{ view == 0 ? _viewports.get(_mainViewport) : nullptr };
			if (context == nullptr || context->Scene() == nullptr)
			{
				return 0;
			}
			const uint32_t width{ context->GetViewport().Width() };
			const uint32_t height{ context->GetViewport().Height() };
			if (width == 0 || height == 0)
			{
				return 0;
			}
			RenderView renderView{ BuildRenderView(camera, width, height) };
			renderView.SetOutputDimensions(width, height);
			// 上限は描画フレーム数で持つ(ゲートは描画フレームごとに進む)。60 Hz 換算・最低 1 フレーム。
			const uint32_t maxFrames{ (std::max)(1u, static_cast<uint32_t>(std::ceil((std::max)(maxWaitSeconds, 0.0f) * 60.0f))) };
			return _renderSystem.PrefetchView(renderView, context->Scene()->GetMeshFeature(), maxFrames);
		}

		ViewPrefetchStatus GetPrefetchStatus(const uint32_t ticket) const override
		{
			return static_cast<ViewPrefetchStatus>(_renderSystem.GetViewPrefetchState(ticket));
		}

		void CancelPrefetch(const uint32_t ticket) override
		{
			_renderSystem.CancelViewPrefetch(ticket);
		}

		/** 1 フレーム進める(ExtractFrame が view の入力を写す直前)。フェード量はメイン viewport の設定へ写す。 */
		void Update(const float deltaSeconds)
		{
			ViewportContext* const context{ _viewports.get(_mainViewport) };
			if (_fade.TakeTextureWaitRequest())
			{
				// 暗転明けの見え方(今のカメラ)を先読みする。出せなければ(カメラ・シーン無し)待たない。
				_fadeTicket = context != nullptr && context->Camera() != nullptr
					? PrefetchCamera(0, *context->Camera(), _fadeMaxWaitSeconds) : 0u;
				ZEN_LOG(LogEngineLoop, Info, u8"[screen] 暗転明けの見え方を先読み(チケット {Ticket})", _fadeTicket);
			}
			const ViewPrefetchStatus status{ _fadeTicket != 0 ? GetPrefetchStatus(_fadeTicket) : ViewPrefetchStatus::Unknown };
			const bool settled{ status != ViewPrefetchStatus::Waiting };
			const ScreenFade::Phase before{ _fade.GetPhase() };
			_fade.Advance(deltaSeconds, settled);
			if (before == ScreenFade::Phase::WaitingForTextures && _fade.GetPhase() != ScreenFade::Phase::WaitingForTextures)
			{
				ZEN_LOG(LogEngineLoop, Info, u8"[screen] 暗転明け: テクスチャ待ちを終えました(先読み {Status}。0=無/1=待/2=揃/3=失敗混在/4=時間切れ/5=打切)",
					static_cast<uint32_t>(status));
				_fadeTicket = 0;
			}
			if (context != nullptr)
			{
				context->Settings().screenFade = _fade.Alpha();
			}
		}

		void SetFadeMaxWaitSeconds(const float seconds) noexcept { _fadeMaxWaitSeconds = seconds; }

	private:
		RenderSystem& _renderSystem;
		ViewportContextRegistry& _viewports;
		ViewportId _mainViewport{};
		ScreenFade _fade{};
		uint32_t _fadeTicket{ 0 };
		float _fadeMaxWaitSeconds{ 3.0f };
	};

	namespace
	{
		EngineViewPresentation* g_consoleViewPresentation{ nullptr };

		// screen.fadeout / screen.fadein — 画面フェード(暗転 / 暗転明け)。開発・検証用(ゲームは C# Screen から)。
		zen::ConsoleCommand g_cmdScreenFadeOut{
			u8"screen.fadeout",
			u8"画面を黒へフェードする。 screen.fadeout [秒=0.5]",
			[](Span<const StringView> args)
			{
				if (g_consoleViewPresentation == nullptr)
				{
					return;
				}
				g_consoleViewPresentation->GetScreenFade(0)->FadeOut(args.empty() ? 0.5f : ParseFloatOr(args[0], 0.5f));
			}
		};
		zen::ConsoleCommand g_cmdScreenFadeIn{
			u8"screen.fadein",
			u8"黒から戻す。 screen.fadein [秒=0.5] [テクスチャを待つ 0|1 = 1] [待ちの上限秒 = 3]"
			u8"(待つ = 今の見え方のテクスチャが揃う・失敗・時間切れのどれかまで黒を保つ。待ち続けない)",
			[](Span<const StringView> args)
			{
				if (g_consoleViewPresentation == nullptr)
				{
					return;
				}
				const float seconds{ args.size() >= 1 ? ParseFloatOr(args[0], 0.5f) : 0.5f };
				const bool wait{ args.size() >= 2 ? ParseFloatOr(args[1], 1.0f) != 0.0f : true };
				const float maxWait{ args.size() >= 3 ? ParseFloatOr(args[2], 3.0f) : 3.0f };
				g_consoleViewPresentation->SetFadeMaxWaitSeconds(maxWait);
				g_consoleViewPresentation->GetScreenFade(0)->FadeIn(seconds, wait, maxWait);
			}
		};
	}

	/**
	* 描画の連鎖(sim と描画を重ねるモード): フレームの描画(UiApplication::DrawWindows = 全窓のグラフ構築・記録・Submit・Present・
	* 描画フレームを閉じる)を走らせるスレッド。ゲームスレッドは Kick で 1 フレームぶんを渡し、Wait で完了を待つ。同時に渡せるのは 1 フレーム。
	* TaskSystem のタスクにしないのは、worker の上では ParallelFor が inline(直列)になり、描画の並列記録が効かなくなるため。
	*/
	struct EngineLoop::RenderChain final
	{
		enum class State : uint8_t { Idle, Requested, Running, Done };

		explicit RenderChain(rhi::Device& gpu)
			: device{ gpu }
			, thread{ [this]() { Run(); } }
		{
		}

		~RenderChain()
		{
			{
				const std::scoped_lock lock{ mutex };
				quit = true;
			}
			wake.notify_all();
			if (thread.joinable())
			{
				thread.join();
			}
		}

		void Kick()
		{
			{
				const std::scoped_lock lock{ mutex };
				ZEN_ASSERT_MSG(state == State::Idle, u8"描画の連鎖が前のフレームを処理し終える前に、次のフレームを渡した");
				state = State::Requested;
			}
			wake.notify_all();
		}

		/** 手持ちのフレームを処理し終えるまで待つ。戻り値 = 待った秒数(渡していなければ 0)。 */
		double Wait()
		{
			std::unique_lock lock{ mutex };
			if (state == State::Idle)
			{
				return 0.0;
			}
			const PlatformInstant start{ PlatformInstant::Now() };
			done.wait(lock, [this]() { return state == State::Done; });
			state = State::Idle;
			// 描画の連鎖は止まった = デバイスを触るのは、待っていたこのスレッド(ゲームスレッド)へ戻る。
			device.TransferResourceOwnerToCurrentThread();
			return start.ElapsedAsSeconds();
		}

		void Run()
		{
			ZEN_PROFILE_THREAD_NAME("RenderChain");
			RenderSceneWriteGate::MarkRenderChainThread(true);
			for (;;)
			{
				{
					std::unique_lock lock{ mutex };
					wake.wait(lock, [this]() { return quit || state == State::Requested; });
					if (quit)
					{
						return;
					}
					state = State::Running;
				}
				const PlatformInstant start{ PlatformInstant::Now() };
				// このフレームの間、デバイスを触るのはこのスレッド(ゲームスレッドは、次の同期点の頭で完了を待つまで触らない)。
				device.TransferResourceOwnerToCurrentThread();
				UiApplication::GetInstance()->DrawWindows();
				{
					const std::scoped_lock lock{ mutex };
					renderSeconds = start.ElapsedAsSeconds();
					state = State::Done;
				}
				done.notify_all();
			}
		}

		std::mutex mutex{};
		std::condition_variable wake{};
		std::condition_variable done{};
		rhi::Device& device;
		State state{ State::Idle };
		bool quit{ false };
		double renderSeconds{ 0.0 }; // 最後のフレームの描画の所要時間(Wait の後にゲームスレッドが読む)
		std::thread thread;          // 最後に宣言(ほかのメンバの初期化の後に起動する)
	};

	EngineLoop::EngineLoop() = default;
	EngineLoop::~EngineLoop() = default;

	void EngineLoop::KickRenderChain()
	{
		UiApplication* const app{ UiApplication::GetInstance() };
		if (app == nullptr || app->IsExitRequested())
		{
			return; // 終了要求が来ている = 描かない(公開したフレームは、次の同期点 / Shutdown が描かずに捨てる)
		}
		if (!_renderChain)
		{
			if (!_renderSystem)
			{
				return;
			}
			_renderChain = std::make_unique<RenderChain>(_renderSystem->GetDevice());
		}
		// UI(ImGui)の構築はゲーム側の処理(コンソールの実行・デバッグ表示がゲーム側の状態を読む)= 描画へ渡す前に、ここで済ませる。
		app->BuildWindowUi();
		_renderChain->Kick();
		_renderChainKicked = true;
	}

	void EngineLoop::WaitRenderChain()
	{
		if (_renderChain)
		{
			const double waited{ _renderChain->Wait() };
			if (waited > 0.0)
			{
				g_framePhaseTimer.Move(FramePhase::Sim, FramePhase::RenderWait, waited * 1000.0);
			}
		}
	}

	void EngineLoop::CompletePublishedFrame(const bool pumpMessages)
	{
		if (!_publishedFramePending || _completingPublishedFrame)
		{
			return;
		}
		_completingPublishedFrame = true;
		const bool kicked{ _renderChainKicked };
		if (kicked)
		{
			FinishRenderChainFrame(); // 描画の連鎖へ渡してある = 完了を待つ
		}
		else
		{
			RenderPublishedFrame(pumpMessages); // 渡していない(検証モード / 重ねるモードへ切り替えた直後 / 終了要求で蹴らなかった)= ここで描く
		}
		// 描画側が描画フレームを閉じていない = 描いていない(終了要求)。その場合は退役ではなく、描かずに捨てる。
		RetireFramePacket(/*discard=*/_renderSystem && _renderSystem->IsInRenderFrame());
		// 次の描画フレームを開く(このあとの Extract が積む転送・スキニングの入力は、次に描くフレームのもの)。
		if (_renderSystem && !_renderSystem->IsInRenderFrame())
		{
			_renderSystem->BeginRenderFrame();
		}
		if (kicked && _renderSystem)
		{
			// tick の頭で配らなかった結果(ピック・撮影・メッシュの準備)を、ここで配る(描画は止まっている。この後の同期点が使える)。
			DeliverFrameResults();
		}
		_publishedFramePending = false;
		_completedPublishedFrameThisTick = true;
		_completingPublishedFrame = false;
	}

	void EngineLoop::FinishRenderChainFrame()
	{
		WaitRenderChain();
		_renderChainKicked = false;
		if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			// 描画の所要時間(描画の連鎖のスレッドで測った値。待ちを含む)。sim と並行なので、位相の合計はフレーム時間を超えうる。
			g_framePhaseTimer.Add(FramePhase::Render, _renderChain ? _renderChain->renderSeconds * 1000.0 : 0.0);
			(void)renderer->ConsumeBlockedSeconds();
			g_framePhaseTimer.AddGpuFrameMs(renderer->LatestGpuFrameMs());
		}
		// 描画の CPU 内訳は描画の連鎖が書いた = 連鎖が止まっているここで締める。
		RenderPhaseStats::EndFrame();
	}

	void EngineLoop::SetViewportClient(std::unique_ptr<IViewportClient> client)
	{
		_viewportClient = std::move(client);
	}


	void EngineLoop::RegisterWorldSubsystems(World& world)
	{
		// 標準 per-world セット。**render を最初に Register**(破棄は登録の逆順=render が最後に死ぬ。
		// physics/anim/script の書き戻しが参照する binding が生存する)。
		// 地形の世代切り替えの採用判断(ResourceGenerationSwap.md)だけはさらに前 = 消費者(描画 binder / 物理)の
		// Unregister が生きている本体へ届く(FrameBegin 位相で描画・物理より前に判断する)。
		world.Subsystems().Register<WorldTerrainGenerationAdoption>(&_tickScheduler, *_resourceManager);
		world.Subsystems().Register<WorldPlacedGenerationAdoption>(&_tickScheduler, *_resourceManager);
		world.Subsystems().Register<WorldRenderAttachment>(*_renderSystem, *_resourceManager);
		world.Subsystems().Register<WorldPhysicsAttachment>(&_tickScheduler);
		// ボディ無しの空間クエリ(床スナップ/配置/静的レイ)。物理の形状登録簿を共有するので physics の後に登録
		// (破棄は逆順=query が先に死ぬ)。編集操作は結果を即座に使うのでメッシュ形状は同期構築(tasks=null)。
		// ナビメッシュ(Docs/Design/Navigation.md N2): `nav.build` で衝突形状から作り直し、`nav.draw 1` で辺を描く。
		world.Subsystems().Register<WorldNavigation>(&_tickScheduler);
		// World Partition(Docs/Design/WorldPartition.md §14): 分割したレベルのセルを source(既定 = メインの描画カメラ)の近くだけ
		// World へ出す。FrameBegin で回る。render の後に登録 = 破棄は render より先(静的ジオメトリの受け手が生きている間に外す)。
		world.Subsystems().Register<WorldPartitionSubsystem>(&_tickScheduler);
		world.Subsystems().Register<WorldAnimationAttachment>(&_tickScheduler, *_resourceManager);
		// 入力: PlayerInputComponent の InputMappingContext を要求として調停者へ宣言し、Play 中だけ積まれる(Docs/Design/Input.md)。
		world.Subsystems().Register<WorldInputAttachment>(_inputArbiter.get(), _resourceManager.get());
		// カメラ: View ごとの CameraDirector(視点の唯一の書き手)。実行側 client / C# / Sequence がここを叩く。
		world.Subsystems().Register<WorldCameraAttachment>();
		// 起動構成(Experience / GameRules の既定。Docs/Design/GameFramework.md §3)。C# の GameSession が Play 開始時に読む。
		world.Subsystems().Register<WorldGameSettings>();
		// ゲーム用シミュレーションの門(GameFramework.md §4)。C# の GameSession が起動中は閉じ、準備完了で開く。
		world.Subsystems().Register<WorldGameplayGate>();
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
		render.Scene().GetRiverFeature().SetTaskSystem(_taskSystem.get()); // 川の流れの焼き(LBM)をワーカーへ(River.md §7)
		render.Binding().Bridge().SetTaskSystem(_taskSystem.get()); // 地形の世代切り替え: bulk 読みをワーカーへ(ResourceGenerationSwap.md §2.2)
		// ナビメッシュの部分更新(動く障害物など)をワーカーへ(Docs/Design/Navigation.md §6)。
		world.Subsystems().GetRequired<WorldNavigation>().SetTaskSystem(_taskSystem.get());
		// World Partition: エンティティの塊の spawn に資源、静的ジオメトリ(Entity を作らない個体)を描画へ届ける受け手、
		// 既定の source(メインの描画カメラ)。
		{
			WorldPartitionSubsystem& partition{ world.Subsystems().GetRequired<WorldPartitionSubsystem>() };
			partition.SetResourceManager(_resourceManager.get());
			(void)partition.RegisterStaticGeometrySink(&render.PartitionSink());
			partition.SetViewSourceProvider([this](Vector3f& outPosition)
			{
				const ViewportContext* const context{ _viewports.get(_mainViewportId) };
				const CameraState* const camera{ context != nullptr ? context->Camera() : nullptr };
				if (camera == nullptr)
				{
					return false;
				}
				outPosition = camera->position;
				return true;
			});
		}
		// Dynamic 剛体の transform 書き戻しは TransformComponent::SetLocalTransform(MarkChanged 内蔵)を
		// 通るため、描画への push 結線(旧 SetEntityMovedCallback → SyncEntity)は不要になった。
		// binder の PreRender flush(Tick 内)が変更リストを消費して同期する。
		World* worldPtr{ &world };
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };
		// メッシュ形状(凸包/トライメッシュ)の構築をワーカーへ(Collision.md §3-3-a。null なら同期構築)。
		physics.SetTaskSystem(_taskSystem.get());
		// 焼き込み配置の衝突体(PlacedInstancesComponent)が product/型メッシュを Guid で観測するため。
		physics.SetResourceManager(_resourceManager.get());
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
		// GameWorld の描画の添付(RenderScene・GPU 資源)を作る = 描画側の所有物の寿命操作。sim と描画を重ねるモードでは、
		// 描画の連鎖が手持ちのフレームを処理し終えてから行う(バリアが待つ)。
		const RenderSceneBarrierScope lifetimeBarrier{};
		// EditorWorld を複製して GameWorld を作る(play が編集世界を汚さない)。以後 WorldContext.Active() は
		// GameWorld を返し、Tick の描画/カメラ/skinned は自動でそちらを見る。
		World& gameWorld{ _worldContext.CreateGameWorld() };
		// 起動順は PopulatePlayWorld が真実: サブシステム(登録+初期化)→ 複製。複製時の NotifyEntityReady が
		// 物理/アニメ/入力の添付へ届く(逆順だと結線されず「絵は出るが動かない」になる=2026-09-14 の実害)。
		// EditorWorld と同じ標準セット(sink は挟まない=scripts は下の interop 移送が担い、以後の変化の購読は ScriptHost::EnterPlay が付ける)。
		// dev の既定マテリアルは EditorWorld PreInit が global ResourceManager(固定 Guid)へ作成済み
		// なので GameWorld で再作成しない(同一 Guid 二重 AddProcedural を避ける)。
		std::vector<ComponentHandleRemap> componentRemap{}; // コンポーネント個体の対応(スクリプトの個体 / 値の中のコンポーネント参照の写像)
		const std::vector<EntityHandleRemap> remap{ PopulatePlayWorld(gameWorld, _worldContext.Editor(),
			[this](World& world)
			{
				RegisterWorldSubsystems(world);
				// ゲーム時計は GameWorld だけが持つ(EditorWorld は実時間。Docs/Design/GameTime.md §1)。
				world.Subsystems().Register<WorldGameClock>();
				InitializeWorldSubsystems(world);
				if (WorldGameClock* const clock{ FindGameClock(world) })
				{
					// Step 幅の正本 = 物理の固定刻み。時刻の基準 = 今の編集用ワールドの時刻(描画の時刻が巻き戻らない)。
					if (const WorldPhysicsAttachment* const physics{ world.Subsystems().Get<WorldPhysicsAttachment>() })
					{
						clock->SetFixedStep(physics->GetSettings().fixedDeltaSeconds, physics->GetSettings().maxStepsPerFrame);
					}
					clock->SetStartTime(_timeSeconds);
				}
			}, &componentRemap) };
		// 起動構成(Experience / GameRules の既定)は Entity ではないので複製に乗らない。ここで写す(C# の GameSession が
		// Play 開始時に game world から読む。Docs/Design/GameFramework.md §3)。
		if (const WorldGameSettings* const from{ _worldContext.Editor().Subsystems().Get<WorldGameSettings>() })
		{
			if (WorldGameSettings* const to{ gameWorld.Subsystems().Get<WorldGameSettings>() })
			{
				to->CopyFrom(*from);
				if (to->seed == 0)
				{
					// 未指定なら実時間から決める(毎回違う)。再現したいときはログの値を --seed / game.reset に渡す。
					to->seed = DeriveSeedFromClock();
				}
				ZEN_LOG(LogEngineLoop, Info, u8"[play] seed = {Seed}(起動構成: 衝突プリセット {Presets} 件)", to->seed, to->collisionPresets.size());
			}
		}
		gameWorld.Subsystems().BeginPlay();
		// スクリプト(item 2): editor world のインスタンスを複製の game world へ移送する(remap で写像)。
		// subsystems 起動後に呼ぶ=移送インスタンスの OnAttach が transform 等を正しく読める。
		if (_scriptHost)
		{
			_scriptHost->EnterPlay(gameWorld, remap, componentRemap);
		}
		// メインビューポートの所有者を実行側 client へ交代する(視点=GameWorld の CameraDirector の確定 Frame、
		// 入力=全消費。編集側 client は配送対象から外れ、ピック/削除/自由カメラ/パッドが実行中に動かない)。
		if (!_gameViewportClient)
		{
			_gameViewportClient = std::make_unique<GameViewportClient>();
			_gameViewportClient->SetViewport(_mainViewportId);
			if (input::PlayerInput* mainPlayer{ GetPlayerInput(0) })
			{
				_gameViewportClient->BindInput(mainPlayer->System());
			}
		}
		_gameViewportClient->SetWorld(&gameWorld);
		if (_viewportClient)
		{
			// CameraComponent が無いレベルでも編集時の視点から続けて見える(カメラが現れ次第そちらへ)。
			_gameViewportClient->SetFallbackCamera(_viewportClient->Camera());
		}
		g_consoleGameViewportClient = _gameViewportClient.get(); // camera.target/camera.cut の対象
		g_consoleGameWorld = &gameWorld;
		PossessGameView(true);
		ZEN_LOG(LogEngineLoop, Info, u8"[play] GameWorld を生成して実行モードへ遷移");
	}

	void EngineLoop::RequestPause()
	{
		if (_worldContext.IsPlaying())
		{
			g_pauseCommand = PauseCommand::Pause;
		}
		else
		{
			g_pauseOnNextPlay = true;
		}
	}

	void EngineLoop::RequestResume()
	{
		g_pauseCommand = PauseCommand::Resume;
	}

	void EngineLoop::RequestSteps(const uint32_t count)
	{
		g_stepRequests += count;
	}

	void EngineLoop::ApplyPauseCommands()
	{
		WorldGameClock* const clock{ _worldContext.IsPlaying() ? FindGameClock(*_worldContext.Game()) : nullptr };
		if (clock == nullptr)
		{
			// Play 中だけ効く(edit 中の要求は捨てる = 次の Play が勝手に止まらない)。
			g_pauseCommand = PauseCommand::None;
			g_stepRequests = 0;
			return;
		}
		clock->SetStepMode(g_stepMode);
		if (g_pauseOnNextPlay)
		{
			g_pauseOnNextPlay = false;
			clock->SetPauseRequested(true); // 門が閉じていれば予約、開いていれば実効(PlayPause.md §5)
		}
		switch (g_pauseCommand)
		{
		case PauseCommand::Pause: clock->SetPauseRequested(true); break;
		case PauseCommand::Resume: clock->SetPauseRequested(false); break;
		case PauseCommand::Toggle: clock->SetPauseRequested(!clock->IsPauseRequested()); break;
		case PauseCommand::None: break;
		}
		g_pauseCommand = PauseCommand::None;
		if (g_stepRequests > 0)
		{
			clock->RequestSteps(g_stepRequests);
			g_stepRequests = 0;
		}
	}

	void EngineLoop::NotifyPlayStateIfChanged()
	{
		PlayStateInfo state{};
		if (const WorldGameClock* const clock{
			_worldContext.IsPlaying() ? FindGameClock(*_worldContext.Game()) : nullptr })
		{
			state.playing = true;
			state.pauseRequested = clock->IsPauseRequested();
			state.pauseEffective = clock->IsPauseEffective();
		}
		else
		{
			state.playing = _worldContext.IsPlaying();
		}
		if (state == _lastPlayState)
		{
			return;
		}
		_lastPlayState = state;
		ZEN_LOG(LogEngineLoop, Info, u8"[play] 状態: playing={Playing} pause={Pause}{Reserved}",
			static_cast<int32_t>(state.playing), static_cast<int32_t>(state.pauseEffective),
			(state.pauseRequested && !state.pauseEffective) ? u8"(予約中)" : u8"");
		if (_onPlayStateChanged)
		{
			_onPlayStateChanged(state);
		}
	}

	void EngineLoop::ExitPlay()
	{
		if (!_worldContext.IsPlaying())
		{
			return;
		}
		// GameWorld と、その描画の添付を壊す = 描画側の所有物の寿命操作(EnterPlay と同じ。バリアが描画の完了を待つ)。
		const RenderSceneBarrierScope lifetimeBarrier{};
		// スクリプト(item 2): game world がまだ生きているうちに editor world へ巻き戻す
		// (game インスタンス破棄 → active world を editor へ戻し editor インスタンスを復元)。
		if (_scriptHost)
		{
			_scriptHost->ExitPlay();
		}
		// 所有者を編集側へ戻し、実行側 client から GameWorld の参照を外す(World 破棄より前)。
		PossessGameView(false);
		g_consoleGameViewportClient = nullptr;
		g_consoleGameWorld = nullptr;
		if (_gameViewportClient)
		{
			_gameViewportClient->SetWorld(nullptr);
		}
		if (World* gameWorld{ _worldContext.Game() })
		{
			gameWorld->Subsystems().EndPlay();
			gameWorld->Subsystems().Deinitialize(); // render/physics/anim を逆順破棄(device より先=ここで安全)
		}
		_worldContext.DestroyGameWorld(); // Active は EditorWorld へ戻る
		ZEN_LOG(LogEngineLoop, Info, u8"[stop] GameWorld を破棄して編集モードへ遷移");
	}

	void EngineLoop::PossessGameView(const bool possess)
	{
		if (possess == _gameViewPossessed)
		{
			return;
		}
		if (possess && (!_gameViewportClient || !_worldContext.IsPlaying()))
		{
			ZEN_LOG(LogEngineLoop, Warning, u8"[play.eject] 実行モードではないため possess できません");
			return;
		}
		IViewportClient* const from{ possess ? _viewportClient.get() : static_cast<IViewportClient*>(_gameViewportClient.get()) };
		IViewportClient* const to{ possess ? static_cast<IViewportClient*>(_gameViewportClient.get()) : _viewportClient.get() };
		// 外れる側を先に非アクティブ化(押下状態/マッピングコンテキストを落とす)→ リストで同じ位置に交代 →
		// 入る側をアクティブ化して、メインビューポートの視点供給元を入る側の CameraState へ向ける。
		if (from)
		{
			from->SetInputActive(false);
		}
		_clientList.Replace(from, to);
		_clientList.SetFocus(_mainViewportId);
		if (to)
		{
			to->SetInputActive(true);
			if (ViewportContext* mainContext{ _viewports.get(_mainViewportId) })
			{
				mainContext->SetViewClient(to); // 視点を答える client の付け替え(視点もカメラカットの番号もこの client に聞く)
				// 出力の視点供給元の付け替え=不連続(自由カメラ⇄ゲームカメラは飛ぶ)。番号の一致に関係なく履歴を切る。
				mainContext->InvalidateTemporalHistory();
			}
		}
		// ゲーム側のマッピングコンテキスト(Input.json の activeByDefault)は実行側が所有者の間だけ積む。
		// 降ろすときは C# が名前で積んだ状態依存のものも含めて全部降ろす(編集側へ漏らさない)。
		// メインビューポート=プレイヤー 0。追加ペインをプレイヤー化したときは、そのペインの所有者交代で
		// 対応する番号を積み降ろしする。
		if (input::PlayerInput* mainPlayer{ GetPlayerInput(0) })
		{
			if (possess) { mainPlayer->Mappings().ActivateDefaults(); } else { mainPlayer->Mappings().DeactivateAll(); }
		}
		_gameViewPossessed = possess;
		ZEN_LOG(LogEngineLoop, Info, u8"[play] メインビューポートの所有者: {Owner}",
			possess ? u8"実行側(ゲームカメラ+ゲーム入力)" : u8"編集側(自由カメラ+編集操作)");
	}

	input::PlayerInput* EngineLoop::GetPlayerInput(const int32_t index) noexcept
	{
		return _playerInputs ? _playerInputs->Get(index) : nullptr;
	}

	int32_t EngineLoop::GetPlayerInputCount() const noexcept
	{
		return _playerInputs ? _playerInputs->Count() : 0;
	}

	int32_t EngineLoop::AddPlayerInput(const input::PlayerInputDesc& desc)
	{
		return _playerInputs ? _playerInputs->Add(desc) : -1;
	}


	void EngineLoop::PreInit()
	{
		// ジョブ基盤は全サービスより先に立てる(並列 tick / 描画準備ジョブの供給元)。
		// メインスレッドを GameThread として登録する(所有ガードのみ。GameThread 宛タスクを使い始める
		// ときに Pump(GameThread) を FrameBegin アンカー直前へ置く。早期 return 経路が増えたら RAII 化を検討)。
		_taskSystem = std::make_unique<TaskSystem>(TaskSystemDesc{ .debugName = u8"Zen" });
		_taskSystem->RegisterNamedThread(TaskExecutionTarget::GameThread);
		_tickScheduler.SetTaskSystem(_taskSystem.get());

		// ローカルプレイヤー台帳(per-world の WorldInputAttachment が参照するため、World のサブシステム登録より前に作る)。
		// プレイヤー 0 = メインビューポート(キーボード/マウス+物理パッド 0)。分割画面は AddPlayerInput で増やす。
		_playerInputs = std::make_unique<input::PlayerInputRegistry>();
		(void)_playerInputs->Add(input::PlayerInputDesc{ .keyboardMouse = true, .gamepadMask = 0x01 });
		_inputArbiter = std::make_unique<input::InputArbiter>(*_playerInputs);

		// エディタ/CLI から渡された --project=<dir> をプロジェクトルートに採用する。以後
		// Paths::ProjectSavedDirectory() が {Project}/Saved を指す(RenderGraph ダンプ等の出力先が
		// エディタと一致する)。無ければ既定(Engine の親)のまま。引用符なし・空白なしパス前提。
		// ユーザー設定の置き場所と Game.dll の規約パスが使うので、C# の起動(段階 1)より前に決める。
		if (const std::optional<StringView> project{ CommandLine::Get().GetOptionValue(u8"project") })
		{
			Paths::SetProjectDirectory(*project);
		}

		// アセットの所有/解決は ResourceManager(EngineLoop 所有・参照を渡す)。device 非依存
		// (Res* は純 CPU データ。GPU 実体はブリッジが持つ)。型 factory は合成ルートの明示登録。
		_resourceManager = std::make_unique<ResourceManager>();
		RegisterEngineResourceTypes(*_resourceManager);

		// C# スクリプティングホストの段階 1(Docs/Design/UserSettings.md §4.1): CoreCLR・ZenManaged・ユーザー設定の読み込みを、
		// デバイス(RHI)と窓を作る前に行う(デバイスと窓の作り方をユーザー設定から決めるため)。前提 = デバイスより前に要る値は
		// エンジンが定義する設定だけで完結する。ゲームアセンブリ(Game.dll)はまだ読まない(段階 2)=ゲームのコードはデバイスより前に走らない。
		// ZenManaged 未ビルド/ランタイム無しなら警告してスクリプト無しで続行する(既存の起動を壊さない)。
		const bool embedded{ CommandLine::Get().HasOption(u8"embedded") };
		_scriptHost = std::make_unique<ScriptHost>(_worldContext.Editor(), _tickScheduler);
		_scriptHost->SetResourceManager(*_resourceManager); // スクリプトのアセット API(AssetRef.Load/GetState)
		{
			ScriptHostDesc scriptDesc{};
			// ユーザー設定(Settings.toml): スタンドアロン = ユーザーごとの置き場所で、画面・画質をエンジンへ反映する。
			// エディタ埋め込み = プロジェクトの Saved(ゲームの設定だけ。エディタの表示は変えない)。--nousersettings = ファイル無し(既定値)。
			if (!CommandLine::Get().HasOption(u8"nousersettings"))
			{
				const Path settingsPath{ PathOps::Combine(
					embedded ? Paths::ProjectSavedDirectory() : Paths::UserDataDirectory(), u8"Settings.toml") };
				scriptDesc.userSettingsPath.assign(settingsPath.GetData(), settingsPath.Len());
				scriptDesc.applyUserSettingsToEngine = !embedded;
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
			// --managedDir=<dir>: ZenManaged の置き場の上書き(既定 = <binaries>/managed)。実行中のエディタが既定の出力を
			// ロックしているあいだ、別ディレクトリへビルドした ZenManaged を読ませる開発導線(csproj の /p:ZenManagedDir と対)。
			// 環境変数ではなく引数で渡す(AGENTS.md §7)。
			if (const std::optional<StringView> managedDir{ CommandLine::Get().GetOptionValue(u8"managedDir") };
				managedDir.has_value() && !managedDir->empty())
			{
				scriptDesc.managedDirectory.assign(managedDir->data(), managedDir->size());
			}
			if (!_scriptHost->Initialize(scriptDesc))
			{
				_scriptHost.reset(); // スクリプト無し運転(sink 未登録=applier は未知型を従来どおり skip)
			}
		}

		// メッシュのページストリーミングの大きさは描画系を作るときに 1 回だけ読む(RenderMeshSystem。「起動時のみ」)。--cvars の残りは
		// 描画系の後で適用するので、これらだけ先に入れる(r.SetRes と同じ。後でもう一度同じ値が入るだけ)。
		for (const std::string_view name : { "r.MeshStreaming.RootPoolMB", "r.MeshStreaming.PagePoolMB", "r.MeshStreaming.EvictGraceFrames",
			"r.MeshStreaming.WantTimeoutFrames", "r.MeshStreaming.RequestCapacity" })
		{
			ApplyCommandLineCVars(name, {});
		}

		// Rhiの初期化を行う。GPUプロファイラのバックエンドは起動引数から決めてDeviceDescで渡す。
		// 生成は合成ルート(ここ)、所有は RenderSystem(「device 寿命で1個」を所有で構造化)。
		_renderSystem = std::make_unique<RenderSystem>(rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = CommandLine::Get().HasOption(u8"gpuvalidation")
				? rhi::ValidationLevel::Full : rhi::ValidationLevel::Disabled,
			.gpuProfilerBackend = ResolveGpuProfilerBackend(CommandLine::Get()),
			.rootSignature = MakeGlobalRootSignatureDesc() }));
		rhi::Device& device{ _renderSystem->GetDevice() };
		// シーン共通の描画の全件処理(テクスチャストリーミングの見積もり)をワーカーへ分ける(null なら逐次)。
		_renderSystem->SetTaskSystem(_taskSystem.get());

		UiApplication::Initialize(std::make_shared<UiRenderer>(&device));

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

		// C# スクリプティングホストの段階 2(入力の登録先 = UiApplication ができた後): 入力・結線口の登録と、ゲームアセンブリの読み込み。
		// ゲームアセンブリは --scripts=<Game.dll の絶対パス>。
		if (_scriptHost != nullptr)
		{
			std::u8string gameAssemblyPath{};
			if (const std::optional<StringView> scripts{ CommandLine::Get().GetOptionValue(u8"scripts") })
			{
				gameAssemblyPath.assign(scripts->GetData(), scripts->Len());
			}
			else
			{
				// 未指定なら規約パス <Project>/Binaries/Managed/Game.dll(エディタが --scripts に渡すものと同じ)。
				// スタンドアロン(--project --level)で cooked レベルのスクリプトを動かすための既定。無ければ従来どおり未ロード。
				const Path candidate{ PathOps::Combine(
					PathOps::Combine(PathOps::Combine(Paths::ProjectDirectory(), u8"Binaries"), u8"Managed"), u8"Game.dll") };
				if (IFileProvider::GetPhysicalProvider().FileExists(candidate))
				{
					gameAssemblyPath.assign(candidate.GetData(), candidate.Len());
				}
			}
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
			if (!gameAssemblyPath.empty())
			{
				(void)_scriptHost->LoadGameAssembly(StringView{ gameAssemblyPath.c_str() });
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
		bool projectAssetsRegistered{ false };
		const std::optional<StringView> startupLevel{ CommandLine::Get().GetOptionValue(u8"level") };
		if (startupLevel)
		{
			// Guid → パスの供給はスタンドアロンでは自前(エディタの RegisterAssetPath push 相当):
			// <Project>/Assets の source と <Project>/Intermediate/Cooked の product を登録する(cooked 優先)。
			RegisterProjectAssets(*_resourceManager);
			projectAssetsRegistered = true;
		}
		// プロジェクト設定(cook 済み。固定の AssetId)。スタンドアロンでだけ読む(PIE はエディタが送る)。
		if (projectAssetsRegistered)
		{
			const ResourceId settingsId{ ResProjectSettings::kAssetId };
			_resourceManager->Load(Span<const ResourceId>{ &settingsId, 1 }, LoadPolicy::SelfOnly)->Wait();
			if (const TResourcePtr<ResProjectSettings> project{ _resourceManager->TryGet<ResProjectSettings>(settingsId, LoadPolicy::SelfOnly) })
			{
				if (WorldGameSettings* const settings{ _worldContext.Editor().Subsystems().Get<WorldGameSettings>() })
				{
					settings->projectExperience = project->DefaultExperience();
					settings->projectDefaultRules = String{ StringView{ project->DefaultGameRules().data(), project->DefaultGameRules().size() } };
					settings->collisionChannels = project->CollisionChannels();
					settings->collisionPresets = project->CollisionPresets();
				}
			}
		}
		// 起動時の Experience の指定(Docs/Design/GameFramework.md §2: 最初に「継承」でない層 = 起動時の指定 > レベル設定 >
		// プロジェクト設定)。`--experience=none` = 構成なしの明示。エディタの World の起動構成に書き、Play 開始時に
		// game world へ写る(EnterPlay)。解決できない指定は構成なしにせず、指定のまま(無効な id)にして起動エラーにする。
		if (const std::optional<StringView> experience{ CommandLine::Get().GetOptionValue(u8"experience") })
		{
			if (WorldGameSettings* const settings{ _worldContext.Editor().Subsystems().Get<WorldGameSettings>() })
			{
				if (*experience == StringView{ u8"none" })
				{
					settings->launchChoice = ExperienceChoice::None;
				}
				else
				{
					if (!projectAssetsRegistered)
					{
						RegisterProjectAssets(*_resourceManager);
					}
					const std::optional<Guid> guid{ ResolveStartupAsset(*experience, ResScriptData::kTypeId, u8"--experience") };
					settings->launchChoice = ExperienceChoice::Use;
					settings->launchExperience = guid.value_or(Guid{});
				}
			}
		}

		// ゲームプレイ用乱数の種(Docs/Design/GameVerificationLoop.md §6.2)。--seed=N。未指定(0)は Play 開始時に実時間から決める。
		if (const std::optional<StringView> seedText{ CommandLine::Get().GetOptionValue(u8"seed") })
		{
			if (WorldGameSettings* const settings{ _worldContext.Editor().Subsystems().Get<WorldGameSettings>() })
			{
				const String text{ *seedText };
				settings->seed = std::strtoull(reinterpret_cast<const char*>(text.GetData()), nullptr, 10);
			}
		}

		// レベルは起動構成(プロジェクト設定・--experience・--seed)を World へ書いた**後で**実体化する。スタンドアロンには明示の Play 開始の
		// 通知が無く、GameSession はスクリプトの付け外しで最初に参照された時点で起動構成を読んで始まる(GameSession.Current)。
		// 先に実体化すると、設定が入る前の空の構成で「構成なし」に決まってしまう(#122)。
		if (startupLevel)
		{
			SpawnStartupLevel(_worldContext.Editor(), *_resourceManager, *startupLevel);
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
		//   --screenshot-settle-frames=K [--screenshot-max-wait=F]: N フレーム以降、読み込み中のリソース・表示待ちのテクスチャ・
		//   mip の読み込み/追い出しが K フレーム続けて 0 になってから撮る(自動検証の撮影を収束後にする)。F フレーム(既定 1800)
		//   待っても落ち着かなければ撮らずにエラーを出して終える(撮影が無い = 呼び出し側が失敗にできる)。
		_screenshotSettleFrames = static_cast<uint32_t>(parseFrameOption(u8"screenshot-settle-frames"));
		if (const uint64_t maxWait{ parseFrameOption(u8"screenshot-max-wait") }; maxWait != 0)
		{
			_screenshotMaxWaitFrames = static_cast<uint32_t>(maxWait);
		}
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
		g_consoleResources = _resourceManager.get(); // asset.reload の対象
		g_consoleWorldContext = &_worldContext;
		SetEffectConsoleTargets(&_worldContext, _resourceManager.get(), _viewportClient.get()); // effect.spawn の対象
		_viewPresentation = std::make_unique<EngineViewPresentation>(*_renderSystem, _viewports, _mainViewportId);
		SetViewPresentation(_viewPresentation.get()); // スクリプト(Screen / Camera.Prefetch*)の口
		g_consoleViewPresentation = _viewPresentation.get();
		g_consoleMainViewportId = _mainViewportId;

		// 注入された client を id で context に疎結合し、ClientList に載せる。入力は ClientList を1つ登録。
		// context は「視点を答える client」を覚える(視点の値は持たない。Extract が client に聞いて ViewFramePacket へ写す)。
		// hit-test 矩形は毎フレーム draw item(UI layout 由来)で供給する(SetDrawItems)。
		if (_viewportClient)
		{
			_viewportClient->SetViewport(_mainViewportId);
			context->SetViewClient(_viewportClient.get());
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
		// 画面モードと大きさはユーザー設定から(Docs/Design/UserSettings.md §4。埋め込み時・設定を反映しない構成は既定のまま)。
		ScriptBootSettings bootSettings{};
		if (!mainWindowInfo.offscreen && _scriptHost != nullptr && _scriptHost->QueryBootSettings(bootSettings))
		{
			mainWindowInfo.width = bootSettings.width;
			mainWindowInfo.height = bootSettings.height;
			mainWindowInfo.displayMode = (bootSettings.windowMode == 1 ? WindowDisplayMode::Borderless : WindowDisplayMode::Windowed);
		}
		// r.SetRes(コマンドライン)はユーザー設定より強い。--cvars の他の項目より先に、窓を作る前に適用する。
		// 受け付けるのは "WxH" か空だけ(形式違いは拒否 = 値も設定元も変えない。設定元だけがコマンドラインになって
		// ユーザー設定の窓の大きさが Locked になるのを防ぐ。拒否は [cvars] の警告に出る)。
		GCVarSetRes.SetValidator([](const StringView value)
		{
			int32_t width{ 0 };
			int32_t height{ 0 };
			return value.Len() == 0 || TryParseResolution(value, width, height);
		});
		ApplyCommandLineCVars("r.SetRes", {});
		if (!mainWindowInfo.offscreen && !GCVarSetRes.Get().empty())
		{
			int32_t width{ 0 };
			int32_t height{ 0 };
			if (TryParseResolution(GCVarSetRes.Get(), width, height))
			{
				ZEN_LOG(LogEngineLoop, Info, u8"[r.SetRes] メインの窓を {Width}x{Height}(枠付き)で作ります(ユーザー設定 {UserWidth}x{UserHeight} より優先)",
					width, height, mainWindowInfo.width, mainWindowInfo.height);
				mainWindowInfo.width = width;
				mainWindowInfo.height = height;
				mainWindowInfo.displayMode = WindowDisplayMode::Windowed;
			}
			else
			{
				ZEN_LOG(LogEngineLoop, Warning, u8"[r.SetRes] 形式が違うので使いません(\"WxH\"、幅 320..16384・高さ 240..16384): {Value}",
					GCVarSetRes.Get());
			}
		}
		UiApplication::GetInstance()->AddWindow(_mainWindow, mainWindowInfo);
		// 以後の r.SetRes の変更(コンソール)は実行中の窓へ反映する。埋め込み時は窓の大きさをエディタが決めるので受けない。
		if (!mainWindowInfo.offscreen)
		{
			GCVarSetRes.SetOnChanged([this](const CVarString& cvar)
			{
				if (cvar.Get().empty())
				{
					return; // 空 = ユーザー設定に任せる(今の窓は変えない)
				}
				int32_t width{ 0 };
				int32_t height{ 0 };
				PlatformBaseWindow* const window{ _mainWindow != nullptr ? _mainWindow->GetPlatformWindow() : nullptr };
				if (!TryParseResolution(cvar.Get(), width, height))
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[r.SetRes] 形式が違うので使いません(\"WxH\"、幅 320..16384・高さ 240..16384): {Value}",
						cvar.Get());
				}
				else if (window == nullptr || !window->SetDisplayMode(WindowDisplayMode::Windowed, width, height))
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[r.SetRes] 窓を {Width}x{Height} にできませんでした", width, height);
				}
				else
				{
					ZEN_LOG(LogEngineLoop, Info, u8"[r.SetRes] 窓を {Width}x{Height}(枠付き)にしました", width, height);
				}
			});
		}
		if (_scriptHost != nullptr)
		{
			// 以後の画面の設定の変更は、実行中の窓へ反映する(ボーダーレス ⇔ 窓・大きさ)。
			_scriptHost->SetWindowModeHandler(
				[](void* user, const int32_t windowMode, const int32_t width, const int32_t height) -> int32_t
				{
					auto* const self{ static_cast<EngineLoop*>(user) };
					PlatformBaseWindow* const window{ self->_mainWindow != nullptr ? self->_mainWindow->GetPlatformWindow() : nullptr };
					return window != nullptr
						&& window->SetDisplayMode((windowMode == 1 ? WindowDisplayMode::Borderless : WindowDisplayMode::Windowed), width, height) ? 1 : 0;
				},
				this);
			_scriptHost->NotifyMainWindowCreated();
		}

		// ゲームUI(ZnUiCore)。ctor が入力リスナーを登録するため、viewport client(_clientList)より
		// 先に生成する(配信順: ImGui → ゲームUI → カメラ。UIがヒットした入力をカメラへ漏らさない)。
		_uiSystem = std::make_unique<UiSystem>();
		// cooked UI レイアウト(.znasset)のロード元。UI は Res* を所有しない(引くだけ)。
		_uiSystem->SetResourceManager(_resourceManager.get());

		// アクション入力ハブ。パッドのポーリングはここの 1 箇所(Tick 冒頭)だけで、消費側は
		// アクションを読むだけ。調停はマッピングコンテキストの priority+consume(UI フォーカス中は
		// UiNav が奪い、それ以外はエディタカメラへ流れる)= Unity のアクションマップ切替と同型。
		_gamepadDevice = input::CreateDefaultGamepadDevice();
		// キーボード/マウスもパッドと同じく供給元にする(状態記録のみ・イベント非消費。各プレイヤーへ配る)。
		// 配送順は下(ImGui → ゲーム UI → スクリプト状態 → ここ → viewport client)=UI が消費した入力は届かない。
		_keyboardMouseBridge = std::make_unique<input::KeyboardMouseBridge>();
		input::InputSystem& mainInput{ GetPlayerInput(0)->System() };
		_uiSystem->SetInputSystem(&mainInput);
		if (_viewportClient)
		{
			_viewportClient->BindInput(mainInput);
		}

		// C# スクリプトへのアクション入力(FrameContext 経由=毎フレーム 1 回のスナップショット)。
		// InputSystem::Tick は Update 位相より前に走るため、スクリプトは同フレームの値を見る。
		if (_scriptHost)
		{
			// 全プレイヤーのアクション状態を 1 つのバッファへ(player 欄で区別。C# は (player, nameHash) で引く)。
			_scriptHost->SetActionSnapshotProvider(
				[](void* user, ScriptHost::ScriptActionState* out, const int32_t capacity) -> int32_t
				{
					auto* const loop{ static_cast<EngineLoop*>(user) };
					int32_t written{ 0 };
					for (int32_t playerIndex{ 0 }; playerIndex < loop->GetPlayerInputCount() && written < capacity; ++playerIndex)
					{
						const input::PlayerInput* player{ loop->GetPlayerInput(playerIndex) };
						input::InputActionSnapshot buffer[128];
						const int32_t count = player->System().SnapshotActions(
							buffer, std::min<int32_t>(capacity - written, static_cast<int32_t>(std::size(buffer))));
						for (int32_t index = 0; index < count; ++index)
						{
							out[written++] = ScriptHost::ScriptActionState{
								.nameHash = buffer[index].nameHash,
								.x = buffer[index].value.x,
								.y = buffer[index].value.y,
								.z = buffer[index].value.z,
								.event = static_cast<uint8_t>(buffer[index].event),
								.active = buffer[index].active ? uint8_t{ 1 } : uint8_t{ 0 },
								.player = static_cast<uint8_t>(playerIndex),
								.padding = 0,
							};
						}
					}
					return written;
				},
				this);
			// C# PlayTestContext.Inject / input.inject → そのプレイヤーの InputSystem::Inject(GameVerificationLoop.md §4)。
			_scriptHost->SetInputInjectHandler(
				[](void* user, const int32_t playerIndex, const char* nameUtf8, const float x, const float y, const float z,
					const uint32_t delayTicks, const uint32_t holdTicks, const int32_t pressedEvent) -> int32_t
				{
					auto* const loop{ static_cast<EngineLoop*>(user) };
					input::PlayerInput* const player{ loop->GetPlayerInput(playerIndex) };
					return player != nullptr
							&& player->System().Inject(StringView{ reinterpret_cast<const char8_t*>(nameUtf8) },
								input::InputActionValue{ x, y, z }, delayTicks, holdTicks, pressedEvent != 0)
						? 1 : 0;
				},
				this);
			// C# Input.SetContextActive(name|asset, active, player) → そのプレイヤーの InputMappingSet。
			// 不明なプレイヤー/名前/id は 0(false)。
			_scriptHost->SetInputContextHandler(
				[](void* user, const int32_t playerIndex, const char* nameUtf8, const int32_t active) -> int32_t
				{
					auto* const loop{ static_cast<EngineLoop*>(user) };
					input::PlayerInput* const player{ loop->GetPlayerInput(playerIndex) };
					return player != nullptr
							&& player->Mappings().SetContextActive(StringView{ reinterpret_cast<const char8_t*>(nameUtf8) }, active != 0)
						? 1 : 0;
				},
				this);
			_scriptHost->SetInputContextByIdHandler(
				[](void* user, const int32_t playerIndex, const uint64_t guidLow, const uint64_t guidHigh, const int32_t active) -> int32_t
				{
					auto* const loop{ static_cast<EngineLoop*>(user) };
					input::PlayerInput* const player{ loop->GetPlayerInput(playerIndex) };
					return player != nullptr && player->Mappings().SetContextActive(Guid{ guidLow, guidHigh }, active != 0) ? 1 : 0;
				},
				this);
		}

		if (_keyboardMouseBridge)
		{
			UiApplication::GetInstance()->AddInputListener(_keyboardMouseBridge.get());
		}
		UiApplication::GetInstance()->AddInputListener(&_clientList);

		if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			renderer->SetRenderSystem(_renderSystem.get());
			renderer->SetTaskSystem(_taskSystem.get()); // RenderGraph の並列コマンド記録用
			renderer->SetGameUiSource(&_uiSystem->GetDrawList());
			renderer->SetGameUiFontAtlas(_uiSystem->GetFontAtlasSource()); // FreeType アトラスの GPU 反映(null=ImGui 経路)
			renderer->SetGameUiCursorProvider([]() -> CursorShape
			{
				// UiSystem はプロセスに 1 つ(g_uiSystem)。ImGui が矢印のときだけ参照される。
				return UiSystem::GetCursorForRenderer();
			});
			// メイン窓のデバッグ表示(World Partition の格子 = `wp.Debug.Map 1`)。遊んでいる間は game world を出す。
			renderer->SetWindowImGuiDraw(*_mainWindow, [](ImGuiContext* context, void* user)
			{
				EngineLoop* const self{ static_cast<EngineLoop*>(user) };
				World* const world{ self->GetGameWorld() != nullptr ? self->GetGameWorld() : &self->GetEditorWorld() };
				DrawWorldPartitionDebugMap(context, world);
			}, this);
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
				previewContext->SetViewClient(_viewportClient.get());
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
		// 例: --cvars="r.VolumetricClouds.ResolutionDivisor=2,r.AutoExposure=0"。r.SetRes は窓を作る前に適用済み。
		ApplyCommandLineCVars({}, "r.SetRes");

		_lastTickTime = PlatformInstant::Now();

	}

	void EngineLoop::Tick()
	{
		// フレームペーシングの起点。フレーム末の Wait() がここから 1/MaxFPS 秒の地点まで待つ。
		const auto maxFps{ GCVarMaxFps.Get() };
		_frameLimiter.SetRate(maxFps > 0 ? static_cast<uint32_t>(maxFps) : 0u);
		_frameLimiter.Start();

		// 描画フレームを開く(Device のフレーム進行・アップロードページ回収・ピック結果の回収は RenderSystem が所有。
		// ここは Device を直接進めない)。閉じるのは描画側(UiRenderer::EndFrame → RenderSystem::EndRenderFrame)。
		// 位置が tick の先頭なのは暫定(RenderSystem::BeginRenderFrame のコメント参照)。
		g_framePhaseTimer.Begin(FramePhase::BeginFrame);
		// sim と描画を重ねるモードで、前の tick のフレームを描画の連鎖が処理している間は、描画側の状態に触らない
		// (描画フレームを開く・結果を配るのは、同期点の頭で描画の完了を待った後 = FinishRenderChainFrame の後)。
		// OS メッセージは、ここ(ウィンドウのスレッド)で処理する: 入力が今 tick の sim に届く。リサイズなどの寿命操作はバリアが描画を待つ。
		_completedPublishedFrameThisTick = false;
		_pumpedMessagesThisTick = false;
		if (GCVarFramePacketOverlap.Get() != 0)
		{
			(void)UiApplication::GetInstance()->PumpMessages();
			_pumpedMessagesThisTick = true;
		}
		if (_renderChainKicked)
		{
			// 描画の連鎖が走っている: 描画側の状態に触らない。
		}
		else if (_renderSystem)
		{
			// 遅らせて消費する検証モード(r.FramePacket.DeferConsume)では、前の tick の描画の直後に次の描画フレームを開いてある。
			if (!_renderSystem->IsInRenderFrame())
			{
				_renderSystem->BeginRenderFrame();
			}
			// 描画側が回収した結果(ピック・撮影)を宛先の ViewportContext へ配る。描画側 → ゲーム側が越える唯一の点(描画は走っていない)。
			DeliverFrameResults();
		}
		// 描画フレーム番号(view.FrameIndex / 履歴パリティ / readback リング / binder の BeginFrame が使う系列)。
		// sim フレーム番号(_frameCount = tick 数)とは別系列: 描画を発行しなかった tick では進まない。
		// (描画の連鎖が走っている間は読まない。この値を使うのは描画側が無い時の代替だけ。)
		const uint64_t renderFrameIndex{ _renderSystem && !_renderChainKicked ? _renderSystem->RenderFrameIndex() : _frameCount };

		// デバッグ切替(task.SingleThreaded)をフレーム境界で TaskSystem へ反映する。
		if (_taskSystem)
		{
			_taskSystem->SetSingleThreaded(GCVarTaskSingleThreaded.Get());
		}

		// フレーム時刻は先頭で 1 回だけ計測し、全位相が同一の dt/frameNumber を共有する。
		const float fixedDeltaSeconds{ GCVarFixedDeltaSeconds.Get() };
		// 撮影の待ち合わせ中(--screenshot-settle-frames。--screenshot-frame 以降・撮るまで)は時刻を進めない:
		// 読み込みが落ち着くまでの待ち時間が実行ごとに違っても、撮影時のシミュレーション時刻は同じになる。
		const bool holdingForScreenshot{ _screenshotSettleFrames != 0 && _screenshotFrame != 0 && !_screenshotDone
			&& _frameCount >= _screenshotFrame };
		const float deltaSeconds{ holdingForScreenshot ? 0.0f
			: fixedDeltaSeconds > 0.0f ? fixedDeltaSeconds : static_cast<float>(_lastTickTime.ElapsedAsSeconds()) };
		_lastTickTime = PlatformInstant::Now();
		_timeSeconds += deltaSeconds;
		const TickInfo tickInfo{ .deltaSeconds = deltaSeconds, .frameNumber = _frameCount };

		// 非同期ロード完了の適用(ローダスレッドの decode 済み Resource を正本へ登録)。FrameBegin より前=
		// 同フレームの SceneSync/遅延解決が新しい正本を見られる。
		g_framePhaseTimer.Begin(FramePhase::Sim);
		if (_resourceManager)
		{
			_resourceManager->PumpLoads();
		}

		// FrameBegin: 外部入力の取り込み(エディタ等)。アップロード Flush 前=ここで積んだ GPU 転送は
		// 同フレームで届く。
		_tickScheduler.Tick(TickGroup::FrameBegin, tickInfo);

		// デバッグ用 Pause/Step(Docs/Design/PlayPause.md §2): コマンドを反映してから、このフレームを進めるかと
		// Step の消費を確定する(FrameBegin で play が始まった場合も、このフレームから時計が働く)。
		// ExitPlay(Update 中の Stop 要求)で時計ごと消え得るので、ポインタは使うたびに引き直す。
		const auto gameClock = [this]() -> WorldGameClock*
		{
			return _worldContext.IsPlaying() ? FindGameClock(*_worldContext.Game()) : nullptr;
		};
		ApplyPauseCommands();
		if (WorldGameClock* const clock{ gameClock() })
		{
			clock->BeginFrame(deltaSeconds);
		}
		// 止まったフレームでは、ゲーム用の入力評価とゲーム UI の入力配送を行わない(PlayPause.md §9)。
		// 押した瞬間の判定に使う前回状態が「最後に進めたフレーム」のまま残り、Step で差が出る。
		const bool gameAdvancing{ !_worldContext.IsPlaying() || IsGameAdvancing(*_worldContext.Game()) };

		// アクション入力の評価(パッドポーリング→アクション状態更新)。フレームで 1 回だけ。
		// UI 配送(nav アクション消費)とカメラ更新(_clientList.Update)より前に置く。
		{
			// 物理デバイスの状態はここで 1 回だけ採り、各プレイヤーが自分の割り当て分を流し込んで評価する。
			input::GamepadState pads[8]{};
			if (_gamepadDevice)
			{
				for (uint8_t deviceIndex{ 0 }; deviceIndex < static_cast<uint8_t>(std::size(pads)); ++deviceIndex)
				{
					const bool connected{ _gamepadDevice->Poll(deviceIndex, pads[deviceIndex]) };
					pads[deviceIndex].connected = connected && pads[deviceIndex].connected;
				}
			}
			if (_playerInputs && gameAdvancing)
			{
				// Step のフレームは Step 幅で評価する(長押しの経過時間は進めた分だけ進む)。
				const float inputDelta{ _worldContext.IsPlaying()
					? UiDeltaSeconds(*_worldContext.Game(), deltaSeconds) : deltaSeconds };
				_playerInputs->ForEach([&](input::PlayerInput& player)
				{
					player.Tick(inputDelta, _keyboardMouseBridge.get(), Span<const input::GamepadState>{ pads, std::size(pads) });
				});
			}
			if (_keyboardMouseBridge)
			{
				// 全プレイヤーへ配り終えたので変化/量をクリア(押下状態は保持)。止まったフレームも毎フレーム捨てる
				// (Pause 中のマウス移動量を貯めると、再開した瞬間にゲームのカメラが飛ぶ)。
				_keyboardMouseBridge->EndFrame();
			}
		}

		// ゲームUIの入力配送(キュー放流+ジェスチャ時間前進)。Update 位相より前=クリック等の
		// UI状態変化がゲームロジックから同フレームで見える。時間は UI 時間(止まったフレームは配送しない)。
		if (_uiSystem && gameAdvancing)
		{
			_uiSystem->DispatchInput(_worldContext.IsPlaying()
				? UiDeltaSeconds(*_worldContext.Game(), deltaSeconds) : deltaSeconds);
		}

		// client(CameraState)を更新する。RenderView は描画時に ViewportContext がサイズ確定後に生成する。
		_clientList.Update(deltaSeconds);

		// Update: ゲーム/カメラ更新の位相。
		_tickScheduler.Tick(TickGroup::Update, tickInfo);

		// 実行側 client の要求(Escape=Stop / F8=Eject)と console(play.eject)の所有者切替を消費する。
		// Stop は policy(PlaySession)へ返す=状態の真実を 1 箇所に保つ。未結線なら機構を直接叩く。
		if (_gameViewportClient)
		{
			switch (_gameViewportClient->TryConsumePendingPlayCommand())
			{
			case GameViewportClient::PendingPlayCommand::Stop:
				if (_onStopRequested) { _onStopRequested(); } else { ExitPlay(); }
				break;
			case GameViewportClient::PendingPlayCommand::Eject:
				g_possessRequest = PossessRequest::Eject;
				break;
			default: break;
			}
		}
		if (g_possessRequest != PossessRequest::None)
		{
			const PossessRequest request{ g_possessRequest };
			g_possessRequest = PossessRequest::None;
			PossessGameView(request == PossessRequest::Possess
				|| (request == PossessRequest::Toggle && !_gameViewPossessed));
		}

		// 視点の確定(client の LateUpdate = CameraDirector::Advance)は PreRender tick の**後**(下)。C# の PreRender 位相
		// (カメラ追従)が書いたカメラ Entity の transform を同じフレームで写すため(PhysicsDisplayInterpolation.md D6)。

		if (ViewportContext* mainContext{ _viewports.get(_mainViewportId) })
		{
			// メインビューポートを Active World の描画シーンへ追従させる(play=GameWorld / 編集=EditorWorld)。
			// scene 差し替えは毎フレームのポインタ更新のみ(pipeline/viewstate は viewport ID キーで再利用)。
			// 視点の供給元(client の CameraState)は所有者交代時(PossessGameView)に付け替え済み。
			if (WorldRenderAttachment* activeRender{ _worldContext.Active().Subsystems().Get<WorldRenderAttachment>() })
			{
				mainContext->SetScene(&activeRender->Scene());
			}
		}

		// Engine のフレーム番号/経過時間を各 ViewportContext へ配る(描画=UiApplication::Tick より前)。
		// 履歴テクスチャのパリティや per-view 定数の frameIndex、マテリアルの Time ノードがこの値を参照する。
		//
		// 同時に **ショーフラグを効かせるか**を決める: エディタの「表示 ▾」は編集中の見え方を弄る道具なので、
		// PIE(GameWorld を描いている viewport)では無視する。判定は play 状態のグローバルではなく
		// **その viewport が GameWorld のシーンを描いているか**で行う — プレビュー/サムネイル窓は play 中も
		// 自分のシーンを描くので、グローバル判定だと巻き込んでしまう。フラグ自体は消さない(Stop で戻る)。
		//
		// **時刻はそのビューが映しているシーンの時計**(Docs/Design/PlayPause.md §7.2): GameWorld のシーンは
		// ゲーム時計の環境時計(デバッグ Pause で止まる・Play 開始時点の時刻から続く)、それ以外(編集用ワールド・
		// プレビュー)は実時間。同じシーンを映すビューは全て同じ時刻になるので、シーン単位の時間の消費者
		// (エフェクト・海)とビュー単位の消費者(雲)が食い違わない。
		// 先にこのフレームで進んだ分を時計へ積む(準備完了の瞬間に止まったフレームは積まない)。
		const WorldGameClock* const clockForRender{ gameClock() };
		if (WorldGameClock* const clock{ gameClock() })
		{
			clock->EndSimulation();
		}
		NotifyPlayStateIfChanged();
		const RenderScene* playScene{ nullptr };
		if (_worldContext.IsPlaying())
		{
			if (const WorldRenderAttachment* gameRender{
				_worldContext.Game()->Subsystems().Get<WorldRenderAttachment>() })
			{
				playScene = &gameRender->Scene();
			}
		}
		for (ViewportContext& context : _viewports)
		{
			context.SetFrameCount(renderFrameIndex);
			const bool showsGame{ playScene != nullptr && context.Scene() == playScene };
			context.SetTimeSeconds(showsGame && clockForRender != nullptr
				? clockForRender->EnvironmentTimeSeconds() : _timeSeconds);
			context.Settings().applyShowFlags =
				!(playScene != nullptr && context.Scene() == playScene);
		}


		// effect.spawn の周回移動(移動する発生源の検証)。
		{
			static double lastEffectTime{ -1.0 };
			TickEffectConsole(lastEffectTime >= 0.0 ? static_cast<float>(std::clamp(_timeSeconds - lastEffectTime, 0.0, 0.1)) : 0.0f);
			lastEffectTime = _timeSeconds;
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

		// 自動化: --exec-at=<frame>:<line;line…>(複数指定可)。指定フレームの先頭でコンソール行を実行する
		// (CI/スモーク/エージェントの runtime.run 用。1 フレーム目の初期化も、状態が出来上がった後の操作も同じ形)。
		// 実行結果(「不明なコマンド/変数: …」を含む)は必ずログへ出す — 捨てると失敗が無音になり、
		// 存在しないコマンドを投げても分からない(2026-09-27 に実際に踏んだ)。
		{
			const CommandLine& commandLine{ CommandLine::Get() };
			const size_t numExecAt{ commandLine.GetNumOptionValues(u8"exec-at") };
			for (size_t index{ 0 }; index < numExecAt; ++index)
			{
				const std::optional<StringView> value{ commandLine.GetOptionValue(u8"exec-at", index) };
				if (!value)
				{
					continue;
				}
				const char8_t* data{ value->data() };
				const size_t size{ value->size() };
				size_t colon{ 0 };
				while (colon < size && data[colon] != u8':')
				{
					++colon;
				}
				const String frameText{ StringView{ data, colon } };
				const uint64_t frame{ std::strtoull(reinterpret_cast<const char*>(frameText.GetData()), nullptr, 10) };
				if (colon >= size || frame == 0)
				{
					if (_frameCount == 1)
					{
						ZEN_LOG(LogEngineLoop, Warning, u8"[--exec-at] 形式は <frame>:<line;line…>(frame は 1 以上): {Value}", *value);
					}
					continue;
				}
				if (_frameCount != frame)
				{
					continue;
				}
				size_t begin{ colon + 1 };
				while (begin < size)
				{
					size_t lineEnd{ begin };
					while (lineEnd < size && data[lineEnd] != u8';')
					{
						++lineEnd;
					}
					if (lineEnd > begin)
					{
						const StringView line{ data + begin, lineEnd - begin };
						const ConsoleRegistry::ExecuteResult result{ ConsoleRegistry::Get().ExecuteWithStatus(line) };
						if (result.succeeded)
						{
							ZEN_LOG(LogEngineLoop, Info, u8"[--exec-at {Frame}] {Line} -> {Result}", frame, line, result.message);
						}
						else
						{
							ZEN_LOG(LogEngineLoop, Warning, u8"[--exec-at {Frame}] {Line} -> {Result}", frame, line, result.message);
						}
					}
					begin = lineEnd + 1;
				}
			}
		}

		// 自動化: 指定フレームでスクリーンショット発行 / 終了(CI・自動チューニング用)。
		if (_screenshotFrame != 0 && !_screenshotDone && _frameCount >= _screenshotFrame)
		{
			bool shoot{ _screenshotSettleFrames == 0 };
			if (!shoot)
			{
				const TextureStreamer::Stats streaming{ _renderSystem->GetRenderTextureSystem().GetStreamer().GetStats() };
				const uint32_t inFlightLoads{ _resourceManager->CountInFlightLoads() };
				const uint32_t pendingTextures{ _renderSystem->GetRenderTextureSystem().PendingTextureCount() };
				// 「静か」= 直近で何も起きていない、だけでなく「要求を満たした」(目標 mip = 常駐 mip・転送中なし)まで見る。
				// I/O 待ち・予算による保留は目標と常駐の不一致として残るので、落ち着かずに上限でエラーになる。
				// メッシュの GPU への準備(§7-6)が残っている間は、まだ出ていない物がある。
				// 「描画側の待ち行列に残っている数」+「結線層が頼んで、まだ結果を受け取っていない数」。
				// マテリアルの PSO の準備(同じく §7-6)も数える(名前は pendingMeshes のまま = 「準備の残り」)。
				size_t pendingMeshes{ _renderSystem->GetRenderMeshSystem().PendingPreparationCount()
					+ _renderSystem->GetMaterialShaderCache().PendingDeferredCreationCount() };
				if (WorldRenderAttachment* const render{ _worldContext.Editor().Subsystems().Get<WorldRenderAttachment>() })
				{
					pendingMeshes += render->Binding().Bridge().PreparingMeshCount() + render->Binding().Bridge().PreparingMaterialCount();
				}
				if (World* const gameWorld{ _worldContext.Game() })
				{
					if (WorldRenderAttachment* const render{ gameWorld->Subsystems().Get<WorldRenderAttachment>() })
					{
						pendingMeshes += render->Binding().Bridge().PreparingMeshCount() + render->Binding().Bridge().PreparingMaterialCount();
					}
				}
				const bool quiet{ inFlightLoads == 0 && pendingTextures == 0 && pendingMeshes == 0 && streaming.mipsStreamedInLastFrame == 0
					&& streaming.mipsDroppedLastFrame == 0 && streaming.pendingTails == 0
					&& streaming.unsettledTextures == 0 && streaming.inFlightMips == 0 };
				// メッシュのページストリーミング(Docs/Design/MeshStreaming.md §9): 読み込み・導入待ちが無く、最後の導入より後の
				// 読み戻しを回収している。
				const MeshStreamer& meshStreamer{ _renderSystem->GetRenderMeshSystem().Streamer() };
				const bool meshQuiet{ meshStreamer.IsSettled() };
				_screenshotQuietFrames = (quiet && meshQuiet) ? _screenshotQuietFrames + 1 : 0;
				shoot = _screenshotQuietFrames >= _screenshotSettleFrames;
				if (!shoot && _frameCount >= _screenshotFrame + _screenshotMaxWaitFrames)
				{
					ZEN_LOG(LogEngineLoop, Error,
						u8"[screenshot] {Wait} フレーム待っても落ち着かないので撮らずに終了する(読み込み中 {Loads} / 表示待ちテクスチャ {Pending}"
						u8" / 直近の mip 読み込み {In} 追い出し {Out} / mip tail 読み込み中 {Tails} / 目標と常駐が違うテクスチャ {Unsettled}"
						u8" / 転送中の mip {InFlight} / メッシュのページ 読み込み中 {MeshLoading} 待ち {MeshWaiting} 収束 {MeshSettled})",
						_screenshotMaxWaitFrames, inFlightLoads, pendingTextures, streaming.mipsStreamedInLastFrame,
						streaming.mipsDroppedLastFrame, streaming.pendingTails, streaming.unsettledTextures, streaming.inFlightMips,
						meshStreamer.GetStats().policy.loading, meshStreamer.GetStats().policy.wantedNotLoaded, meshQuiet ? 1u : 0u);
					_screenshotDone = true;
					_exitRequested = true;
				}
			}
			if (shoot)
			{
				if (UiRenderer* renderer{ UiApplication::GetInstance() != nullptr
					? UiApplication::GetInstance()->GetRenderer() : nullptr })
				{
					renderer->RequestScreenshot(_screenshotName);
				}
				_screenshotDone = true;
				if (_screenshotSettleFrames != 0)
				{
					ZEN_LOG(LogEngineLoop, Info, u8"[screenshot] フレーム {Frame} で撮影(落ち着いてから {Quiet} フレーム)",
						_frameCount, _screenshotQuietFrames);
					// 待ち合わせ付きでは --exit-frame は「ここまでしか走らない」上限。撮ったら書き出し(非同期・数フレーム後)を
					// 待って終える。
					if (_exitFrame != 0)
					{
						_exitFrame = _frameCount + 30;
					}
				}
			}
		}
		if ((_exitFrame != 0 && _frameCount >= _exitFrame) || g_quitRequested)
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
			// 要求は viewport(ゲーム側)に置く。次の Extract が PickRequestFramePacket へ移す。
			if (ViewportContext* const context{ _viewports.get(_mainViewportId) })
			{
				context->RequestPick(width, height);
			}
			ZEN_LOG(LogEngineLoop, Info, u8"[PickDiag] フレーム {Frame} で中央へピック要求", _frameCount);
		}
		// 診断の結果受け取り(要求の往復 = 受け渡し口 → 描画 → readback → 受け渡し口 を 1 本で確認できる)。
		if (_pickFrame != 0 && _frameCount > _pickFrame && _renderSystem)
		{
			uint32_t pickingId{ 0 };
			ViewportContext* const pickContext{ _viewports.get(_mainViewportId) };
			if (pickContext != nullptr && pickContext->TryTakePickResult(pickingId))
			{
				uint64_t entityRaw{ 0 };
				if (WorldRenderAttachment* render{ _worldContext.Active().Subsystems().Get<WorldRenderAttachment>() })
				{
					entityRaw = render->Binding().ResolvePickingId(pickingId);
				}
				ZEN_LOG(LogEngineLoop, Info, u8"[PickDiag] フレーム {Frame} で結果 pickingId={Id} entity={Entity}",
					_frameCount, pickingId, entityRaw);
			}
		}

		// PreRender: 描画発行の直前=CPU 状態が今フレームの描画へ反映される最終点
		// (ギズモ追従・ピック橋渡し等のエディタ連携はサブシステムがここに登録する)。
		_tickScheduler.Tick(TickGroup::PreRender, tickInfo);

		// LateUpdate: ワールドから視点を解決する client(実行側=CameraDirector の Frame を読む)の更新。
		// Update 位相と PreRender 位相の後=今フレームのゲーム/物理移動と、C# PreRender のカメラ追従を反映した視点で描く
		// (以前は Update の直後で、PreRender で動くカメラ追従を 1 フレーム遅れで写していた。PhysicsDisplayInterpolation.md D6)。
		// エンジンは C# を知らない: スクリプトはカメラエンティティの transform を動かす/Director へ「どれを映すか」を
		// 指示するだけ、client は確定 Frame を読むだけ。
		_clientList.LateUpdate(deltaSeconds);
		// 視点の不連続(カメラカット/テレポート)は、Extract が視点と一緒に各 viewport の client から読む
		// (ViewportContext::ConsumeCameraCut。番号の真実は client=Director の Frame。連続ブレンドでは進まない)。

		// ---- 検証モード(r.FramePacket.DeferConsume。§7-5 の段 3): 前の tick で公開したフレームパケットを、今 tick の sim の後に消費する ----
		// スレッドは増やさずに「公開した後にゲーム側が 1 フレーム進んでも、描画が壊れない」を確かめる。位置は sim の全位相の後・
		// 同期点(遅延破棄の flush と Extract)の前 = 重ね方のモデル A(描画 N が終わってから同期点 N+1 に入る)と同じ順。
		// 公開済みのパケットが残っていれば、CVar に関わらず先に消費する(モードを切った tick の持ち越しぶん)。
		// 重ねるモード(r.FramePacket.Overlap)は、同じ順序のまま、描画 N を別のスレッドで sim N+1 と並行に走らせる。
		// ここ(同期点 N+1 の頭)では、走らせる代わりに完了を待つ。
		const bool overlap{ GCVarFramePacketOverlap.Get() != 0 };
		const bool deferConsume{ overlap || GCVarFramePacketDeferConsume.Get() != 0 };
		if (_frameHandoff && _frameHandoff->Published() != nullptr)
		{
			_publishedFramePending = true; // モードを切った tick の持ち越しぶんも、ここで片付ける
			CompletePublishedFrame(/*pumpMessages=*/!_pumpedMessagesThisTick);
			_pumpedMessagesThisTick = true;
			g_framePhaseTimer.Begin(FramePhase::Sim);
		}
		else if (deferConsume && !_pumpedMessagesThisTick)
		{
			// 持ち越したフレームを、フレームの途中の窓 / バリアが先に片付けた(その時は OS メッセージを処理していない)。
			(void)UiApplication::GetInstance()->PumpMessages();
			_pumpedMessagesThisTick = true;
		}
		// 今 tick の中で、持ち越したフレームを片付けた(ここ、または途中の窓 / バリア)。
		const bool consumedDeferred{ _completedPublishedFrameThisTick };

		// **遅延破棄の同期点**(Docs/Design/DeferredDestroy.md): 全位相(FrameBegin/Update/PreRender)で要求された破棄を
		// ここでまとめて実行する。描画へ渡す前 = 破棄済みのものが今フレームに描かれない。観測者の通知(binder の解放・
		// スクリプトの detach・物理の unbind)もここで飛び、破棄が積む変更マークは下の Extract が同フレームで拾う。
		// PostRender で要求された破棄は次フレームのこの点で実行される。
		// 破棄通知による binding の解放は描画シーンへの書き込みなので、同期点の窓(RenderSceneWriteGate の SyncWindow)を開く。
		{
			const RenderSceneSyncWindowScope destroySyncWindow{};
			_worldContext.Editor().FlushPendingDestroys();
			if (World* gameWorld{ _worldContext.Game() })
			{
				gameWorld->FlushPendingDestroys();
			}
		}

		// ---- PreDraw: ゲーム側の、描画へ渡す物の準備(可視化・ギズモ・ゲーム UI・viewport の矩形)----
		// ここまでがゲーム側の仕事。描画シーンにも描画側の状態にも書かない(下の Extract がまとめて渡す)。
		g_framePhaseTimer.Begin(FramePhase::PreDraw);
		// コンポーネント可視化(viz.Mode / viz.<型>): 登録済み visualizer がこの world の描画シーンのキューへ発行する
		// (World::DebugDrawSink = そのシーンのビューにだけ出る。プレビュー等の他シーンへは漏れない)。
		// 描画フラッシュ(UiApplication::Tick)より前・one-shot なので毎フレームここで積み直す。
		{
			WorldRenderAttachment* activeRender{
				_worldContext.Active().Subsystems().Get<WorldRenderAttachment>() };
			// 表示中の分類 = この world を描くビューのショーフラグの和(どのビューでも隠れている分類は発行しない)。
			ComponentVisualizeContext vizContext{ .shownCategories = 0u, .playWorld = _worldContext.IsPlaying() };
			for (const ViewportContext& context : _viewports)
			{
				if (activeRender == nullptr || context.Scene() != &activeRender->Scene())
				{
					continue;
				}
				for (uint32_t category{ 0 }; category < kDebugDrawCategoryCount; ++category)
				{
					const ShowFlags flag{ ShowFlagForDebugCategory(static_cast<DebugDrawCategory>(category)) };
					if (flag == ShowFlags::None || context.Settings().IsShown(flag))
					{
						vizContext.shownCategories |= DebugDrawCategoryBit(static_cast<DebugDrawCategory>(category));
					}
				}
			}
			WorldDebugVisualizer::Get().VisualizeWorld(_worldContext.Active(), vizContext);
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
		//
		// ホバー/ドラッグの解決(Update)は入力処理なので**ゲーム側のここ**で行い、見た目だけを描画入力として
		// 公開する(GizmoPass は公開済みの GizmoDrawState を読むだけ = 描画パスがギズモ本体を読み書きしない)。
		// 視点は担当 view の今のカメラ(全位相の更新の後 = この後の Extract が描画へ渡すのと同じ値)。
		{
			const ViewportId focusedViewport{ _clientList.Focus() };
			TransformGizmo& gizmo{ TransformGizmo::Get() };
			gizmo.SetActiveViewId(focusedViewport == ViewportId::invalid() ? 0 : focusedViewport.raw);
			const ViewportId gizmoViewport{ focusedViewport == ViewportId::invalid() ? _mainViewportId : focusedViewport };
			if (const ViewportContext* gizmoContext{ _viewports.get(gizmoViewport) })
			{
				const CameraState* const camera{ gizmoContext->Camera() };
				const uint32_t width{ gizmoContext->GetViewport().Width() };
				const uint32_t height{ gizmoContext->GetViewport().Height() };
				if (camera != nullptr && width > 0 && height > 0)
				{
					const RenderView gizmoView{ BuildRenderView(*camera, width, height) };
					gizmo.Update(TransformGizmo::MakeFrameView(gizmoView));
				}
			}
			gizmo.PublishDrawState();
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
			// ゲーム UI のアニメは UI 時間(デバッグ Pause で止まる。レイアウトは止まっていても毎フレーム行う)。
			_uiSystem->Update(_worldContext.IsPlaying() ? UiDeltaSeconds(*_worldContext.Game(), deltaSeconds) : deltaSeconds,
				uiWidth, uiHeight, uiDpiScale);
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

		// ---- Extract: ゲーム側 → 描画側の受け渡しはここだけ(ExtractFrame)----
		// 全位相の更新(カメラ LateUpdate・PreRender のプレビュー/サムネイル更新・上の PreDraw)より後・描画発行より前。
		// 以後、描画(UiRenderer → RenderViewport)はフレームパケットと描画側の状態だけを読む。
		g_framePhaseTimer.Begin(FramePhase::Extract);
		// 描画フレーム番号は今の値を渡す(検証モードで先に消費した tick では、tick の先頭より 1 つ進んでいる)。
		ExtractFrame(deltaSeconds, _renderSystem ? _renderSystem->RenderFrameIndex() : renderFrameIndex, consumedDeferred);

		// OSメッセージのポンプと描画処理を実行(検証モードでは次の tick の sim の後まで遅らせる)。
		if (overlap)
		{
			KickRenderChain(); // 重ねるモード: このフレームの描画を描画の連鎖へ渡す。以後、次の同期点の頭まで描画側の状態に触らない
		}
		else if (!deferConsume)
		{
			RenderPublishedFrame(/*pumpMessages=*/!_pumpedMessagesThisTick);
			_pumpedMessagesThisTick = true;
		}
		// PostRender: 描画発行の後(readback 消費・World への書き戻し)。
		g_framePhaseTimer.Begin(FramePhase::PostRender);
		_tickScheduler.Tick(TickGroup::PostRender, tickInfo);


		// 描画アスペクトのフレーム末処理(prevTransform 追従 + retire 済み旧 GPU 実体の破棄)は描画側の
		// RenderSystem::EndRenderFrame(UiApplication::Tick の末尾)が全シーン分を行う。ここには無い。

		// 参照ゼロになった非正本 Resource(CPU データ)の回収。
		if (_resourceManager)
		{
			_resourceManager->CollectGarbage();
		}

		// 描画フレームは通常、描画側(UiRenderer::EndFrame)が閉じている。描画を 1 度も発行しなかった tick
		// (終了要求で UiApplication::Tick が早期 return した等)だけ、開きっぱなしにしないようここで閉じる。
		// 検証モードでは閉じない・退役させない(公開したパケットと開いた描画フレームを次の tick へ持ち越す)。
		if (!deferConsume)
		{
			// 描画側が閉じていない = このフレームは描いていない。描画側で適用する変更(フォントアトラス)が未適用のまま残るので、
			// 退役ではなく「描かずに捨てる」にする(起きるのは終了要求の tick だけ = 描画側の状態ごと捨てる)。
			const bool notDrawn{ _renderSystem && _renderSystem->IsInRenderFrame() };
			if (notDrawn)
			{
				_renderSystem->EndRenderFrame();
			}
			RetireFramePacket(/*discard=*/notDrawn); // 描画フレームは閉じている = 描画はもうパケットを読まない
		}
		else if (_frameHandoff && _frameHandoff->Published() != nullptr)
		{
			// 公開済みのフレームを次の tick へ持ち越す。以後、同期点の窓 / バリアへ入る経路は、先にこのフレームを片付ける
			// (RenderSceneWriteGate の待ち。次の tick の同期点の頭より前に、プレビューの flush や寿命操作が来てもよい)。
			_publishedFramePending = true;
			RenderSceneWriteGate::SetRenderChainWaiter(
				[](void* const user) { static_cast<EngineLoop*>(user)->CompletePublishedFrame(/*pumpMessages=*/false); }, this);
		}
		g_framePhaseTimer.EndFrame(GCVarStatsFramePhases.Get());
		// 描画の CPU 内訳(stats.RenderPhases。Render 位相の中身。Docs/Design/RenderPhaseStats.md)も同じフレーム境界で締める。
		// 描画の連鎖が走っている間は触らない(FinishRenderChainFrame が、連鎖が止まった所で締める)。
		if (!_renderChainKicked)
		{
			RenderPhaseStats::EndFrame();
		}
		ReportOutOfWindowSceneWrites(_frameCount);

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

	void EngineLoop::RenderPublishedFrame(const bool pumpMessages)
	{
		// OSメッセージのポンプと描画処理を実行。描画(UiRenderer)は公開済みのフレームパケットと描画側の状態だけを読む。
		// pumpMessages = false: OS メッセージは処理しない(tick の頭で済ませた / フレームの途中の窓 / バリアから呼ばれた)。
		g_framePhaseTimer.Begin(FramePhase::Render);
		if (pumpMessages)
		{
			UiApplication::GetInstance()->Tick();
		}
		else if (UiApplication* const app{ UiApplication::GetInstance() }; !app->IsExitRequested())
		{
			app->BuildWindowUi();
			app->DrawWindows();
		}

		g_framePhaseTimer.Begin(FramePhase::PostRender);
		if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			g_framePhaseTimer.Move(FramePhase::Render, FramePhase::RenderWait, renderer->ConsumeBlockedSeconds() * 1000.0);
			// GPU 壁時計: UiRenderer::BeginFrame(Tick の中)が MaxFramesInFlight 前のフレームの計測を回収した値。
			// Tick の後に読む = 今フレームで回収した値(0 = 未回収。平均に数えない)。
			g_framePhaseTimer.AddGpuFrameMs(renderer->LatestGpuFrameMs());
		}
	}

	void EngineLoop::ExtractFrame(const float deltaSeconds, const uint64_t renderFrameIndex, const bool refreshViewFrameIndex)
	{
		if (!_frameHandoff)
		{
			_frameHandoff = std::make_unique<FrameHandoff>();
		}
		UiRenderer* const renderer{ UiApplication::GetInstance()->GetRenderer() };

		// ---- 1. 保持型シーンへの変更 ----
		// 変更検出の flush: セッターの MarkChanged / 構造変更が積んだ「変更 Entity リスト」を描画へ反映する(binder が SyncEntity)。
		// editor/game 両 world を flush する(非アクティブ側の binding も新鮮に保つ = play 終了時の巻き戻りが即時。
		// プレビュー World は PreviewSessionSubsystem 等の所有側が自前で flush する)。窓の外で起きた破棄の解放もここで行われる。
		// FlushChangedEntities は自分で同期点の窓(RenderSceneWriteGate の SyncWindow)を開く。
		// 所有 packet(ライト)は適用せずに残し、下でフレームパケットへ載せる。
		if (WorldRenderAttachment* editorRender{ _worldContext.Editor().Subsystems().Get<WorldRenderAttachment>() })
		{
			editorRender->Binding().FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
		}
		if (World* gameWorld{ _worldContext.Game() })
		{
			if (WorldRenderAttachment* gameRender{ gameWorld->Subsystems().Get<WorldRenderAttachment>() })
			{
				gameRender->Binding().FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
			}
		}

		// ---- 2. 毎フレームの入力(スキニング)----
		WorldRenderAttachment* skinAttachment{ nullptr };
		// スキンメッシュの今フレーム状態を確定(ping-pong flip+palette+境界の push+離散 LOD 選択)。
		// アニメ評価(PreRender tick)より後・描画より前に 1 回。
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
			// 描画シーンへは書かない(Deferred): 求めた入力は下でフレームパケットへ載せ、公開の後に適用する。
			render->Binding().UpdateSkinnedFrames(renderFrameIndex,
				_worldContext.Active().Subsystems().Get<WorldAnimationAttachment>(), lodView, RenderSceneBinder::SyncPointApply::Deferred);
			skinAttachment = render;
		}

		// 画面フェードをメイン viewport の設定へ写す(view の入力を写す前)。ゲーム側の更新だが、暗転明けの先読みが
		// 今フレームに結線されたメッシュを見る必要があるので、上の flush より後に置く。
		if (_viewPresentation)
		{
			_viewPresentation->Update(deltaSeconds);
		}

		// デバッグ描画を描画入力として公開する(今フレームの生産者 = 各位相の tick と PreDraw の VisualizeWorld は発行済み)。
		// 公開と同時に寿命を進める(one-shot 消去・timed 減衰)。以後に積まれた線分は次フレームの公開に載る。
		if (_renderSystem)
		{
			_renderSystem->PublishDebugDraw(deltaSeconds);
		}

		// ---- 3. viewport の寸法 ----
		// オフスクリーンを合成先の矩形(draw item。PreDraw で発行済み)の寸法に追従させる(**変化時のみ** = リサイズドラッグ中の
		// RT 再確保を毎フレームにしない)。サイズが変わったら視点履歴(TAA 等)は無効化する。
		_framePacketDrawItems.clear();
		if (renderer != nullptr)
		{
			renderer->GatherViewportDrawItems(_framePacketDrawItems);
		}
		for (const ViewportDrawItem& item : _framePacketDrawItems)
		{
			ViewportContext* const context{ _viewports.get(item.id) };
			if (context == nullptr || item.width == 0 || item.height == 0)
			{
				continue;
			}
			Viewport& viewport{ context->GetViewport() };
			if (viewport.Width() != item.width || viewport.Height() != item.height)
			{
				viewport.Resize(item.width, item.height);
				context->InvalidateTemporalHistory();
			}
		}

		// ---- 4. フレームパケットの組み立て(値を写すだけ)----
		FramePacketSet& packets{ _frameHandoff->BeginBuild(_frameCount, _timeSeconds, deltaSeconds) };

		// 資産の準備と退役: 上の flush で結線層が積んだ分を、エディタ World → ゲーム World の順に置く。適用は公開の後(下)。
		// 描画物への変更そのものは、コマンド列(RenderCommandsFramePacket)が運ぶ(下の PublishRenderCommands)。
		const auto addSceneUpdate = [&](WorldRenderAttachment* const attachment)
		{
			if (attachment == nullptr)
			{
				return;
			}
			// メッシュの GPU への準備の要求(上の flush で結線層が積んだ分。§7-6)。描画側の待ち行列へ渡すのは公開の後(下)。
			{
				std::vector<RenderMeshSystem::PrepareRequest> requests{};
				std::vector<RenderMeshSystem::SkinnedPrepareRequest> skinnedRequests{};
				const bool hasRequests{ attachment->Binding().Bridge().TakePendingMeshPreparations(requests) };
				const bool hasSkinnedRequests{ attachment->Binding().Bridge().TakePendingSkinnedMeshPreparations(skinnedRequests) };
				if (hasRequests || hasSkinnedRequests)
				{
					FramePacketWriter<MeshPrepareFramePacket> prepare{ packets.Create<MeshPrepareFramePacket>(FrameSceneKey::Of(&attachment->Scene())) };
					prepare->requests = std::move(requests);
					prepare->skinnedRequests = std::move(skinnedRequests);
				}
				// 消えた世代の GPU 実体の退役(同じく flush で積まれた分)。適用は、全 scene の更新の後(下)。
				std::vector<RenderAssetKey> retires{};
				std::vector<RenderAssetKey> skinnedRetires{};
				if (attachment->Binding().Bridge().TakePendingMeshRetires(retires, skinnedRetires))
				{
					FramePacketWriter<MeshRetireFramePacket> retire{ packets.Create<MeshRetireFramePacket>(FrameSceneKey::Of(&attachment->Scene())) };
					retire->keys = std::move(retires);
					retire->skinnedKeys = std::move(skinnedRetires);
				}
			}
		};
		addSceneUpdate(_worldContext.Editor().Subsystems().Get<WorldRenderAttachment>());
		if (World* const gameWorld{ _worldContext.Game() })
		{
			addSceneUpdate(gameWorld->Subsystems().Get<WorldRenderAttachment>());
		}

		// スキニングの入力(上で結線層が求めたパレット・境界・LOD)。適用は公開の後(scene の更新の後)。
		const RenderScene* skinScene{ nullptr };
		if (skinAttachment != nullptr)
		{
			SkinFrameUpdate skinFrame{};
			if (skinAttachment->Binding().TakePendingSkinFrame(skinFrame))
			{
				FramePacketWriter<SkinFramePacket> skin{ packets.Create<SkinFramePacket>(FrameSceneKey::Of(&skinAttachment->Scene())) };
				skin->scene = &skinAttachment->Scene();
				skin->update = std::move(skinFrame);
				skinScene = &skinAttachment->Scene();
			}
		}

		// ギズモの見た目(PreDraw の PublishDrawState の公開値)。
		packets.Create<GizmoFramePacket>()->state = TransformGizmo::Get().PublishedDrawState();

		// view ごとの入力: 全 viewport の今の視点・設定・時刻・scene と、追従後の寸法・履歴の世代を値で写す。
		// 以後、描画(RenderViewport)はこの値だけを読む = client の CameraState / Settings() を描画中に覗かない。
		for (ViewportContext& context : _viewports)
		{
			if (refreshViewFrameIndex)
			{
				// 検証モードで先に前のパケットを消費した tick: tick の先頭で入れた描画フレーム番号は、もう消費済みのフレームのもの。
				context.SetFrameCount(renderFrameIndex);
			}
			// 視点: viewport の client に聞く(持ち主は client。viewport は写しを持たない)。カメラカットの番号も同じ client から
			// 同じ時点で読み、変わっていれば履歴の世代を進める(下で historyEpoch として写す)。
			if (const IViewportClient* const viewClient{ context.ViewClient() })
			{
				context.ConsumeCameraCut(viewClient->CameraCutSerial());
			}
			const CameraState* const camera{ context.Camera() };
			RenderScene* const scene{ context.Scene() };
			{
				FramePacketWriter<ViewFramePacket> view{ packets.Create<ViewFramePacket>(context.Id()) };
				view->viewport = context.Id();
				view->outputWidth = context.GetViewport().Width();
				view->outputHeight = context.GetViewport().Height();
				view->hasCamera = camera != nullptr;
				if (camera != nullptr)
				{
					view->camera = *camera;
				}
				view->scene = scene;
				view->sceneEpoch = scene != nullptr ? scene->Epoch() : 0;
				view->frameCount = context.FrameCount();
				view->timeSeconds = context.TimeSecondsPrecise();
				view->settings = context.Settings();
				view->historyEpoch = context.History().epoch;
			}
			context.NoteSubmittedCamera(camera); // ゲーム側の控え(画面に出ている絵と同じカメラで解く入力処理用)

			// ポストプロセスの基底(基底を持つ view だけ。毎フレーム、持ち主の今の値を写す = 入力。描画側は持ち越さない)。
			if (const PostProcessSnapshot* const base{ context.PostProcessBase() })
			{
				FramePacketWriter<PostProcessFramePacket> postProcess{ packets.Create<PostProcessFramePacket>(context.Id()) };
				postProcess->base.CopyFrom(*base);
			}
			uint32_t pickX{ 0 };
			uint32_t pickY{ 0 };
			// 要求(ピック・撮影): viewport に置かれた未処理の要求を、要求のフレームパケットへ移す。
			if (context.TakePickRequest(pickX, pickY))
			{
				FramePacketWriter<PickRequestFramePacket> pick{ packets.Create<PickRequestFramePacket>(context.Id()) };
				pick->x = pickX;
				pick->y = pickY;
			}
			if (context.TakeCaptureRequest())
			{
				packets.Create<CaptureRequestFramePacket>(context.Id()).Register();
			}
			// デバッグ線: view が描くシーンごとに 1 回だけ、公開済みの線分(上の PublishDebugDraw)を写す。
			if (scene != nullptr && packets.Find<DebugLinesFramePacket>(FrameSceneKey::Of(scene)) == nullptr)
			{
				const TArray<DebugLineSegment>& published{ scene->DebugLines().PublishedSegments() };
				const Span<DebugLineSegment> copy{ packets.AllocateArray<DebugLineSegment>(published.Num()) };
				for (size_t i{ 0 }; i < copy.size(); ++i)
				{
					new (&copy[i]) DebugLineSegment{ published[static_cast<TArray<DebugLineSegment>::SizeType>(i)] };
				}
				packets.Create<DebugLinesFramePacket>(FrameSceneKey::Of(scene))->lines = Span<const DebugLineSegment>{ copy.data(), copy.size() };
			}
		}

		// ゲーム UI(PreDraw で paint 済みの DrawList)をウィンドウごとに値で写す。以後、描画はゲーム側の DrawList を読まない。
		if (renderer != nullptr)
		{
			renderer->BuildGameUiFramePackets(packets);
		}

		// 保持型の物への変更のコマンド(ライト・静的メッシュ・髪。全 scene で 1 本。上の flush で結線層が積んだ分)を、列ごと載せる。
		// 以後にゲーム側が積むコマンドは、次のフレームの列に入る。
		if (_renderSystem)
		{
			PublishRenderCommands(*_renderSystem, packets);
		}

		// ---- 5. 公開 ----
		_frameHandoff->Publish();
		// ここから退役まで、描画はこのフレームの入力を読む = CVar への書き込みを溜める(描画は 1 フレームの間ずっと同じ値を読む)。
		ConsoleRegistry::Get().SetDeferWrites(true);
		const FramePacketSet* const published{ _frameHandoff->Published() };

		// ---- 6. 適用 ----
		// 適用: コマンドを保持型シーンへ流す(描画側の仕事。今は公開の直後に同じスレッドで行う。重ねる段では描画の連鎖の先頭)。
		// 描画シーンへの書き込みなので同期点の窓を開く(RenderSceneWriteGate)。
		// 描画の連鎖が別にある時(r.FramePacket.Overlap)にゲームスレッドがここを走らせた回数は、ゲートが数える(§7-7 の段 B0)。
		const RenderChainWorkScope applyAsRenderSide{ u8"EngineLoop::ExtractFrame(適用)" };
		// コマンドを、積んだ順に適用する(資産の退役・スキニングの入力より前)。
		if (_renderSystem)
		{
			const RenderSceneSyncWindowScope applyWindow{};
			(void)ApplyRenderCommands(*_renderSystem, *published);
		}

		// メッシュの準備の要求を描画側の待ち行列へ渡す(作るのは次の描画フレームの頭 = RenderMeshSystem::BeginFrame)。
		if (_renderSystem)
		{
			for (const MeshPrepareFramePacket& prepare : published->All<MeshPrepareFramePacket>())
			{
				ApplyMeshPrepare(*_renderSystem, prepare);
				published->MarkApplied(prepare);
			}
			// 消えた世代の GPU 実体を退役させる(全 scene の更新の後 = その世代を指す描画物はもう無い)。
			for (const MeshRetireFramePacket& retire : published->All<MeshRetireFramePacket>())
			{
				ApplyMeshRetire(*_renderSystem, retire);
				published->MarkApplied(retire);
			}
		}

		// スキニングの入力を書く(scene の更新の後 = 今フレームに足されたスキンメッシュは作られている)。
		if (_renderSystem && skinScene != nullptr)
		{
			const SkinFramePacket* const skin{ published->Find<SkinFramePacket>(FrameSceneKey::Of(skinScene)) };
			if (skin != nullptr && skin->scene != nullptr && _renderSystem->IsLiveScene(skin->scene, skin->update.sceneEpoch))
			{
				const RenderSceneSyncWindowScope applyWindow{};
				(void)ApplySkinFrame(*skin->scene, skin->update);
			}
		}

		// ---- 7. 積まれた転送の submit ----
		// フレーム中に積まれたバッチ転送(メッシュ VB/IB・スキン済み VB ヘッダ等)を描画発行の直前に 1 回だけ submit する
		// (同一 Graphics キューの FIFO 順序が描画前の完了を保証する)。位置は **scene の更新とスキニングの入力の適用 / FlushChangedEntities /
		// PreRender より後**: それらが積む転送(SetFrameBounds の dst 量子化ヘッダ、Acquire の VB ヘッダ)を今フレームの描画が読むため。
		if (_renderSystem)
		{
			_renderSystem->GetUploads().Flush();
		}

		if (renderer != nullptr)
		{
			renderer->SetFramePackets(published);
		}
	}

	void EngineLoop::DeliverFrameResults()
	{
		if (!_frameResults)
		{
			_frameResults = std::make_unique<FrameResults>();
		}
		if (_renderSystem)
		{
			CollectPickResults(*_renderSystem, *_frameResults);
			// メッシュの GPU への準備の結果は、頼んだ結線層へ配る(viewport 宛てではない)。結線層は次の同期点で、
			// その資産を待っていた entity を結び直す。
			CollectMeshPreparationResults(*_renderSystem, *_frameResults);
			if (!_frameResults->preparedMeshes.empty())
			{
				const Span<const RenderMeshSystem::PrepareResult> prepared{
					_frameResults->preparedMeshes.data(), _frameResults->preparedMeshes.size() };
				if (WorldRenderAttachment* const render{ _worldContext.Editor().Subsystems().Get<WorldRenderAttachment>() })
				{
					render->Binding().OnMeshPreparationResults(prepared);
				}
				if (World* const gameWorld{ _worldContext.Game() })
				{
					if (WorldRenderAttachment* const render{ gameWorld->Subsystems().Get<WorldRenderAttachment>() })
					{
						render->Binding().OnMeshPreparationResults(prepared);
					}
				}
			}
		}
		if (UiRenderer* const renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			renderer->CollectCaptureResults(*_frameResults);
			renderer->DeliverScreenshotNotifications(); // 窓のスクリーンショットの完了も、ここ(ゲーム側)で知らせる
		}
		(void)zen::DeliverFrameResults(*_frameResults, _viewports); // 宛先の viewport がもう無い結果は捨てる
	}

	void EngineLoop::RetireFramePacket(const bool discard)
	{
		if (!_frameHandoff || _frameHandoff->Published() == nullptr)
		{
			return; // このフレームは公開していない
		}
		if (UiRenderer* const renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			renderer->SetFramePackets(nullptr);
		}
		if (discard)
		{
			_frameHandoff->Discard(); // 描かずに捨てる(終了時)。未適用の変更は描画側の状態ごと捨てる
		}
		else
		{
			_frameHandoff->Retire();
		}
		// 描画はフレームの入力を読み終えた = 溜めた CVar の書き込みを積んだ順に適用する(変更通知もここで飛ぶ)。
		ConsoleRegistry::Get().FlushDeferredWrites();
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
		GCVarSetRes.SetOnChanged({}); // this を捕まえた通知を外す(CVar は静的寿命)
		// 重ねるモード: 描画の連鎖が手持ちのフレームを処理し終えるのを待ち、描いたフレームを退役させてから、連鎖のスレッドを畳む。
		RenderSceneWriteGate::SetRenderChainWaiter(nullptr, nullptr); // 以後の窓 / バリアは待たない(下で自分で片付ける)
		if (_renderChainKicked)
		{
			WaitRenderChain();
			_renderChainKicked = false;
			if (!(_renderSystem && _renderSystem->IsInRenderFrame()))
			{
				RetireFramePacket(/*discard=*/false); // 描画フレームは閉じている = 描き終えたフレーム
			}
		}
		_publishedFramePending = false;
		_renderChain.reset();
		// 検証モード(r.FramePacket.DeferConsume)で持ち越した分を畳む: 公開したまま消費していないパケットを捨て、
		// 開いたままの描画フレームを閉じる(以降の破棄が「描画フレームの外」で行われる前提を保つ)。
		// 描いていないフレームなので、描画側で適用する変更(フォントアトラス)は未適用のまま = Retire ではなく Discard。
		if (_frameHandoff && _frameHandoff->Published() != nullptr)
		{
			RetireFramePacket(/*discard=*/true);
		}
		if (_renderSystem && _renderSystem->IsInRenderFrame())
		{
			_renderSystem->EndRenderFrame();
		}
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
		g_consoleResources = nullptr;
		g_consoleWorldContext = nullptr;
		g_consoleViewPresentation = nullptr;
		SetViewPresentation(nullptr);
		_viewPresentation.reset();
		SetEffectConsoleTargets(nullptr, nullptr, nullptr);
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
		_gameViewportClient.reset();       // ExitPlay 済(上)=配送対象からは外れている
		_viewportClient.reset();
		_renderSystem.reset();     // 最後: 共有資源(マテリアルバッファ/PSO/シェーダ)→ device の順で死ぬ
	}
}
