#include <ZnEntry/EngineLoop.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnRhi/Rhi.h>
#include <ZnUi/UiApplication.h>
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
#include <ZnRenderer/SkyAtmosphereFeature.h> // --devsky(スタンドアロンの空/太陽)
#include "MeshPreviewHost.h" // アセットプレビュー窓(第 2 OS ウィンドウ)の自己完結ホスト
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <cstdlib>
#include <string>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Debug/ComponentVisualizer.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnScripting/ScriptHost.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnRenderIntegration/DevContent.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/GameCamera.h> // ResolveActiveCamera(アクティブ CameraComponent → CameraState)
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h> // AsChar(camera.set の数値パース)
#include <charconv>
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

		// camera.set.ue の水平FOV→垂直FOV変換に使う、現在ビューポートのアスペクト取得用。
		ViewportContextRegistry* g_consoleViewportRegistry{ nullptr };
		ViewportId g_consoleViewportId{};

		[[nodiscard]] float ConsoleViewportAspect()
		{
			if (g_consoleViewportRegistry != nullptr)
			{
				if (const ViewportContext* ctx{ g_consoleViewportRegistry->get(g_consoleViewportId) })
				{
					const uint32_t w{ ctx->GetViewport().Width() };
					const uint32_t h{ ctx->GetViewport().Height() };
					if (w > 0 && h > 0)
					{
						return static_cast<float>(w) / static_cast<float>(h);
					}
				}
			}
			return 16.0f / 9.0f; // フォールバック(未初期化 / サイズ未確定)
		}

		[[nodiscard]] float ParseFloatOr(StringView text, float fallback)
		{
			float value{ fallback };
			const char* first{ AsChar(text.data()) };
			const auto result{ std::from_chars(first, first + text.size(), value) };
			return (result.ec == std::errc{}) ? value : fallback;
		}

		constexpr float kDegToRad{ 3.14159265358979323846f / 180.0f };
		constexpr float kRadToDeg{ 180.0f / 3.14159265358979323846f };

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
					yaw = ParseFloatOr(args[3], yaw * kRadToDeg) * kDegToRad;
					pitch = ParseFloatOr(args[4], pitch * kRadToDeg) * kDegToRad;
				}
				if (args.size() >= 6)
				{
					fov = ParseFloatOr(args[5], fov * kRadToDeg) * kDegToRad;
				}
				g_consoleViewportClient->SetCameraPose(position, yaw, pitch, fov);
				ZEN_LOG(LogEngineLoop, Info, u8"[camera.set] pos=({X},{Y},{Z}) yaw={Yaw} pitch={Pitch} fov={Fov}",
					position.GetX(), position.GetY(), position.GetZ(), yaw * kRadToDeg, pitch * kRadToDeg, fov * kRadToDeg);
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
					yaw * kRadToDeg, pitch * kRadToDeg, fov * kRadToDeg);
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

		// camera.set.ue X Y Z [hFovDeg] — UE の Location(cm・Z-up・左手)と水平FOV(度)を受け、Zen 座標系
		// (m・Y-up・右手)と垂直FOV へ変換して設定する(UE との A-B 比較用)。回転は現在値を維持する
		// (向きは手動で合わせる想定)。位置: Zen=(UE.Y, UE.Z, -UE.X)/100、vFov=2*atan(tan(hFov/2)/aspect)。
		zen::ConsoleCommand g_cmdCameraSetUe{
			u8"camera.set.ue",
			u8"UE の位置とFOVで設定(A-B比較用)。 camera.set.ue X Y Z [hFovDeg](UE単位: cm/水平FOV度)",
			[](Span<const StringView> args)
			{
				if (g_consoleViewportClient == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.set.ue] ビューポート未初期化");
					return;
				}
				if (args.size() < 3)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.set.ue] 引数不足。 camera.set.ue X Y Z [hFovDeg]");
					return;
				}
				Vector3f curPos{};
				float yaw{ 0.0f };
				float pitch{ 0.0f };
				float fov{ 0.0f };
				(void)g_consoleViewportClient->GetCameraPose(curPos, yaw, pitch, fov); // 回転/FOV は現在値を維持

				// UE Location(cm, Z-up, 左手) → Zen(m, Y-up, 右手)。
				const float ueX{ ParseFloatOr(args[0], 0.0f) };
				const float ueY{ ParseFloatOr(args[1], 0.0f) };
				const float ueZ{ ParseFloatOr(args[2], 0.0f) };
				const Vector3f position{ ueY * 0.01f, ueZ * 0.01f, -ueX * 0.01f };

				// UE 水平FOV(度) → Zen 垂直FOV(省略時は現在値のまま)。
				const float aspect{ ConsoleViewportAspect() };
				if (args.size() >= 4)
				{
					const float hFovDeg{ ParseFloatOr(args[3], 90.0f) };
					fov = 2.0f * std::atan(std::tan(0.5f * hFovDeg * kDegToRad) / aspect);
				}

				g_consoleViewportClient->SetCameraPose(position, yaw, pitch, fov);
				ZEN_LOG(LogEngineLoop, Info,
					u8"[camera.set.ue] Zen pos=({X},{Y},{Z}) vFov={Fov} (aspect={A})",
					position.GetX(), position.GetY(), position.GetZ(), fov * kRadToDeg, aspect);
			}
		};

		// camera.get.ue — 現在の視点を UE の Location(cm)と水平FOV(度)へ変換して出力(UE へ貼る用)。
		zen::ConsoleCommand g_cmdCameraGetUe{
			u8"camera.get.ue",
			u8"現在の視点を UE パラメータ(Location cm / 水平FOV度)で出力",
			[](Span<const StringView>)
			{
				Vector3f pos{};
				float yaw{ 0.0f };
				float pitch{ 0.0f };
				float fov{ 0.0f };
				if (g_consoleViewportClient == nullptr || !g_consoleViewportClient->GetCameraPose(pos, yaw, pitch, fov))
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.get.ue] 視点を取得できません");
					return;
				}
				// Zen(m, Y-up, 右手) → UE(cm, Z-up, 左手): UE=(-Zen.z, Zen.x, Zen.y)*100。
				const float ueX{ -pos.GetZ() * 100.0f };
				const float ueY{ pos.GetX() * 100.0f };
				const float ueZ{ pos.GetY() * 100.0f };
				const float aspect{ ConsoleViewportAspect() };
				const float hFovDeg{ 2.0f * std::atan(std::tan(0.5f * fov) * aspect) * kRadToDeg };
				ZEN_LOG(LogEngineLoop, Info,
					u8"[camera.get.ue] Location=({X}, {Y}, {Z}) hFov={F}",
					ueX, ueY, ueZ, hFovDeg);
			}
		};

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

	void EngineLoop::SetPreviewViewportClientFactory(std::function<std::unique_ptr<IViewportClient>()> factory)
	{
		_previewClientFactory = std::move(factory);
	}

	void EngineLoop::RequestMeshPreviewOpen(const Guid& meshGuid, const uint64_t requestId, const uint64_t sessionId)
	{
		if (_meshPreviewHost)
		{
			_meshPreviewHost->RequestOpen(meshGuid, requestId, sessionId);
		}
	}

	void EngineLoop::RequestMeshPreviewClose()
	{
		if (_meshPreviewHost)
		{
			_meshPreviewHost->RequestClose();
		}
	}

	void EngineLoop::SetMeshPreviewReadyCallback(std::function<void(uint64_t, uint64_t)> callback)
	{
		_meshPreviewReadyCallback = std::move(callback);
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
			.gpuProfilerBackend = ResolveGpuProfilerBackend(CommandLine::Get()) }));
		rhi::Device& device{ _renderSystem->GetDevice() };

		UiApplication::Initialize(std::make_shared<UiRenderer>(&device));

		// アセットの所有/解決は ResourceManager(EngineLoop 所有・参照を渡す)。device 非依存
		// (Res* は純 CPU データ。GPU 実体はブリッジが持つ)。型 factory は合成ルートの明示登録。
		_resourceManager = std::make_unique<ResourceManager>();
		RegisterEngineResourceTypes(*_resourceManager);

		// アセットプレビュー窓(第 2 OS ウィンドウ)は自己完結ホストへ。PreInit 前に注入された factory/ready
		// コールバックをここで引き渡す(以後 EngineLoop は汎用フック=ProcessRequests/UpdateAndDraw/EndFrame で駆動)。
		_meshPreviewHost = std::make_unique<MeshPreviewHost>(*_renderSystem, *_resourceManager, _viewports);
		_meshPreviewHost->SetClientFactory(std::move(_previewClientFactory));
		_meshPreviewHost->SetReadyCallback(std::move(_meshPreviewReadyCallback));

		// コンポーネント可視化(配置ギズモ)の標準セットを登録(明示登録。factory と同じ流儀)。
		RegisterEngineVisualizers();

		// World へ描画アスペクト一式(scene/bridge/binding)を添付する。内部の寿命順は添付物のメンバ順で
		// 型として固定。取り外しは Shutdown が device より先に行う(World dtor の残存 check が契約を守る)。
		WorldRenderAttachment& render{ _world.AttachWorldSubsystem(
			std::make_unique<WorldRenderAttachment>(_world, *_renderSystem, *_resourceManager)) };
		// DrawPacket 収集の並列化(チャンク分割)に使う TaskSystem を注入する(null なら逐次のまま)。
		render.Scene().GetMeshFeature().SetTaskSystem(_taskSystem.get());

		// dev の既定マテリアル(fallback)を用意(一時的 dev content。GPU 化はブリッジ経由)。
		CreateDevMaterialContent(*_resourceManager, *_renderSystem, render.Bridge());

		// World へ物理アスペクト(Jolt)を添付する。固定タイムステップは Update 位相
		// (priority 100 = ゲームロジックの後)。Dynamic の transform 書き戻しは描画へ push する
		// (SyncEntity = スクリプトの onEntityMutated と同じ唯一の更新起点)。
		WorldPhysicsAttachment& physics{ _world.AttachWorldSubsystem(
			std::make_unique<WorldPhysicsAttachment>(_world, &_tickScheduler)) };
		physics.SetEntityMovedCallback([this](EntityId id)
			{
				if (Entity* entity{ _world.GetEntity(id) })
				{
					GetWorldRenderAttachment(_world).Binding().SyncEntity(*entity, id);
				}
			});

		// World へアニメーションアスペクトを添付する(PreRender 位相でポーズ評価。
		// 描画への palette/境界の受け渡しは下の UpdateSkinnedFrames が引く)。
		(void)_world.AttachWorldSubsystem(
			std::make_unique<WorldAnimationAttachment>(_world, &_tickScheduler, *_resourceManager));

		// エディタ/CLI から渡された --project=<dir> をプロジェクトルートに採用する。以後
		// Paths::ProjectSavedDirectory() が {Project}/Saved を指す(RenderGraph ダンプ等の出力先が
		// エディタと一致する)。無ければ既定(Engine の親)のまま。引用符なし・空白なしパス前提。
		if (const std::optional<StringView> project{ CommandLine::Get().GetOptionValue(u8"project") })
		{
			Paths::SetProjectDirectory(*project);
		}

		// C# スクリプティングホスト(CoreCLR)。ZenManaged 未ビルド/ランタイム無しなら警告してスクリプト
		// 無しで続行する(既存の起動を壊さない)。ゲームアセンブリは --scripts=<Game.dll の絶対パス>。
		_scriptHost = std::make_unique<ScriptHost>(_world, _tickScheduler);
		_scriptHost->SetResourceManager(*_resourceManager); // スクリプトのアセット API(AssetRef.Load/GetState)
		{
			ScriptHostDesc scriptDesc{};
			if (const std::optional<StringView> scripts{ CommandLine::Get().GetOptionValue(u8"scripts") })
			{
				scriptDesc.gameAssemblyPath.assign(scripts->GetData(), scripts->Len());
			}
			if (_scriptHost->Initialize(scriptDesc))
			{
				// スクリプト用入力スナップショット(状態記録のみ・イベント非消費・静的寿命)。
				// 既知の限界: ImGui(コンソール等)が入力をキャプチャ中の key-up は届かない(稀にスタック。
				// 対策する場合は OnFocusChanged/キャプチャ開始で状態クリアを足す)。
				UiApplication::GetInstance()->AddInputListener(&ScriptHost::InputListener());
				// SceneSync からの結線口(未知型名→スクリプト routing)を World へ添付。
				_world.AttachWorldSubsystem<ScriptComponentSink>(_scriptHost->CreateSink());
				// スクリプトの transform 書き込みを描画へ push(binder の SyncEntity=既存の唯一の更新起点)。
				_scriptHost->SetEntityMutatedCallback([this](EntityId id)
					{
						if (Entity* entity{ _world.GetEntity(id) })
						{
							GetWorldRenderAttachment(_world).Binding().SyncEntity(*entity, id);
						}
					});
				// スクリプト型 schema(エディタ統合)は managed 側がゲームアセンブリの(再)ロードごとに
				// <Project>/Intermediate/Reflection/scripts.schema.json へ自動出力する(エディタが watch)。
			}
			else
			{
				_scriptHost.reset(); // スクリプト無し運転(sink 未添付=applier は未知型を従来どおり skip)
			}
		}

		// World の中身(メッシュ/ライト)は SceneSync(エディタのレベル)から入る。スタンドアロン起動時は
		// レベル未接続のため何も描かれない(意図どおり。dev 用の仮ライトは廃止=ライトはレベルに置く)。

		// 開発用(--devsky): スタンドアロン(レベル未接続)でも空+太陽+雲を検証できるように、
		// 既定パラメータの大気を有効化する(自動チューニング/CI 用。太陽は仰角 ~48°)。
		if (CommandLine::Get().HasOption(u8"devsky"))
		{
			SkyAtmosphereParams skyParams{};
			skyParams.sunDirection[0] = 0.473f;
			skyParams.sunDirection[1] = 0.743f;
			skyParams.sunDirection[2] = 0.473f;
			skyParams.sunIlluminance[0] = 10.0f;
			skyParams.sunIlluminance[1] = 10.0f;
			skyParams.sunIlluminance[2] = 9.2f;
			render.Scene().GetSkyAtmosphereFeature().SetParameters(skyParams);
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

		// 注入された client を id で context に疎結合し、ClientList に載せる。入力は ClientList を1つ登録。
		// context は client の CameraState を参照する(RenderView は描画時に context が生成)。
		// hit-test 矩形は毎フレーム draw item(UI layout 由来)で供給する(SetDrawItems)。
		g_consoleViewportRegistry = &_viewports; // camera.set.ue のアスペクト参照
		g_consoleViewportId = _mainViewportId;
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
		UiApplication::GetInstance()->AddWindow(_mainWindow);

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

		UiApplication::GetInstance()->AddInputListener(&_clientList);

		if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			renderer->SetRenderSystem(_renderSystem.get());
			renderer->SetTaskSystem(_taskSystem.get()); // RenderGraph の並列コマンド記録用
			renderer->SetViewportRegistry(&_viewports); // 矩形は毎フレーム draw item で供給(Tick)
			renderer->SetGameUiSource(&_uiSystem->GetDrawList());
		}

		// 開発用(--devpreview): 2 個目の World+描画添付+viewport を作り、小窓合成を実証する
		// (マルチワールド/複数 viewport の土台確認。UiViewport ウィジェット化までの暫定経路)。
		// プレビュー側は別パラメータの空だけを描く=メインと目視で区別できる。
		if (CommandLine::Get().HasOption(u8"devpreview"))
		{
			_previewWorld = std::make_unique<World>();
			WorldRenderAttachment& preview{ _previewWorld->AttachWorldSubsystem(
				std::make_unique<WorldRenderAttachment>(*_previewWorld, *_renderSystem, *_resourceManager)) };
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
		// 例: --cvars="r.cloud.coverage=0.5,r.cloud.extinction=80"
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
		const TickInfo tickInfo{ .deltaSeconds = deltaSeconds, .frameNumber = _frameCount };

		// 非同期ロード完了の適用(ローダスレッドの decode 済み Resource を正本へ登録)。FrameBegin より前=
		// 同フレームの SceneSync/遅延解決が新しい正本を見られる。
		if (_resourceManager)
		{
			_resourceManager->PumpLoads();
		}

		// アセットプレビュー窓の pending 要求(open/close/mesh)を適用する(コンソール実行中=描画中や
		// SceneSync ポンプ中に窓を触らないための遅延点)。
		if (_meshPreviewHost)
		{
			_meshPreviewHost->ProcessRequests();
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

		// フレーム中に積まれたバッチ転送(メッシュ VB/IB 等)を描画前に 1 回だけ submit する
		// (同一 Graphics キューの FIFO 順序が描画前の完了を保証する)。
		if (_renderSystem)
		{
			_renderSystem->GetUploads().Flush();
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
			if (g_useGameCamera && ResolveActiveCamera(_world, _gameCamera))
			{
				mainContext->SetCamera(&_gameCamera);
			}
			else if (_viewportClient)
			{
				mainContext->SetCamera(&_viewportClient->Camera());
			}
		}

		// Engine のフレーム番号を各 ViewportContext へ配る(描画=UiApplication::Tick より前)。
		// 履歴テクスチャのパリティや per-view 定数の frameIndex がこの値を参照する。
		for (ViewportContext& context : _viewports)
		{
			context.SetFrameCount(_frameCount);
		}


		// 自動化: --exec="cmd1;cmd2" を最初のフレームで実行する(CI/スモーク用の起動時コンソール)。
		if (_frameCount == 1)
		{
			if (const std::optional<StringView> exec{ CommandLine::Get().GetOptionValue(u8"exec") })
			{
				const char8_t* execData{ exec->data() };
				const size_t execSize{ exec->size() };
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

		// スキンメッシュの今フレーム状態を確定(ping-pong flip+palette+境界の push)。
		// アニメ評価(PreRender tick)より後・描画(UiApplication::Tick)より前に 1 回。
		if (WorldRenderAttachment* render{ _world.FindWorldSubsystem<WorldRenderAttachment>() })
		{
			render->Binding().UpdateSkinnedFrames(_frameCount,
				_world.FindWorldSubsystem<WorldAnimationAttachment>());
		}

		// コンポーネント可視化(viz.Mode / viz.<型>): 登録済み visualizer が DebugDrawQueue へ発行する。
		// 描画フラッシュ(UiApplication::Tick)より前・one-shot なので毎フレームここで積み直す。
		WorldDebugVisualizer::Get().VisualizeWorld(_world);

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

		// アセットプレビュー窓: カメラ更新+ロード完了の反映(FocusOn)+全面 1 item の発行(自己完結ホスト)。
		if (_meshPreviewHost)
		{
			_meshPreviewHost->UpdateAndDraw(deltaSeconds);
		}

		// OSメッセージのポンプと描画処理を実行。
		UiApplication::GetInstance()->Tick();

		// PostRender: 描画発行の後(readback 消費・World への書き戻し)。
		_tickScheduler.Tick(TickGroup::PostRender, tickInfo);

		// デバッグ描画キューをフレーム末に前進(全ビューポートの flush が読んだ後)。one-shot を消し timed を減衰。
		DebugDrawQueue::Get().EndFrame(deltaSeconds);

		// TAA velocity 用: prevTransform を現 transform へ追従(フレーム末に 1 回・ビュー数非依存)。
		// ワールドの描画アスペクトのフレーム末処理(prevTransform 追従 + retire 済み旧 GPU 実体の破棄)。
		if (WorldRenderAttachment* render{ _world.FindWorldSubsystem<WorldRenderAttachment>() })
		{
			render->EndFrame();
		}
		if (_meshPreviewHost)
		{
			_meshPreviewHost->EndFrame(); // プレビュー World の retire も毎フレーム前進(非表示中も安全)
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
		// 最初に worker を静止させる(tick/収集ジョブが renderer/world 参照を持つため、リソース破棄より
		// 先に全ジョブを join する)。Shutdown は冪等(ThreadPool 側 CAS ガード)なので dtor 経由の再実行も安全。
		if (_taskSystem)
		{
			_taskSystem->UnregisterNamedThread(TaskExecutionTarget::GameThread);
			_taskSystem->Shutdown();
		}

		// スクリプトを World より先に畳む(managed が entity ハンドルを参照しているため)。
		// sink(World 添付)→ ホストの順(sink はホストへの転送口なのでホストより先に外す)。
		if (_scriptHost)
		{
			_world.DetachWorldSubsystem<ScriptComponentSink>();
			_scriptHost->Shutdown();
			_scriptHost.reset();
		}

		// プレビュー窓: listener(生ポインタ)を UiApplication 破棄前に外す(以後の通知防止。
		// 窓/PreviewScene の破棄はホスト dtor=下の reset)。
		if (_meshPreviewHost)
		{
			_meshPreviewHost->DetachInput();
		}

		// デバイスより先にUI側(スワップチェーン・リソースプール)を破棄する。
		// UiSystem(DrawList 所有)は GameUi パスの供給元なので UiApplication(レンダラ)より後に消す。
		UiApplication::Shutdown();
		_uiSystem.reset();
		_mainWindow.reset();
		// 物理アスペクトを World より先に外す(observer/tick の RAII 解除。剛体は GPU 非依存だが
		// 描画 SyncEntity へのコールバックが render 添付を参照するため、render より先に畳む)。
		_world.DetachWorldSubsystem<WorldAnimationAttachment>();
		_world.DetachWorldSubsystem<WorldPhysicsAttachment>();

		// GPU リソース所有者を device(RenderSystem 内)破棄前に解放する。
		_meshPreviewHost.reset();  // プレビュー窓(PreviewScene の描画添付を ordered detach)
		_viewports.reset();        // ViewportContext 群(scene/deferred 参照を断つ)
		// 描画アスペクト(binding→bridge→scene の順で死ぬ=添付物のメンバ順)を device より先に外す。
		// 取り外し漏れは World dtor の残存 check が捕まえる(契約のコメント運用への逆戻り防止)。
		_world.DetachWorldSubsystem<WorldRenderAttachment>();
		if (_previewWorld)
		{
			_previewWorld->DetachWorldSubsystem<WorldRenderAttachment>();
			_previewWorld.reset();
		}
		_resourceManager.reset();  // 所有アセット(CPU データ)を解放(参照が残る分は zombie で遅延)
		g_consoleViewportClient = nullptr; // client 破棄前に無効化
		_viewportClient.reset();
		_renderSystem.reset();     // 最後: 共有資源(マテリアルバッファ/PSO/シェーダ)→ device の順で死ぬ
	}
}
