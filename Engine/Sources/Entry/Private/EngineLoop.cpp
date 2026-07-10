#include <ZnEntry/EngineLoop.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnRhi/Rhi.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include "SceneSyncWorldApplier.h"
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/SkyAtmosphereFeature.h> // --devsky(スタンドアロンの空/太陽)
#include <cstdlib>
#include <string>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/DevContent.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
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

	void EngineLoop::SetEditorLink(EditorLinkSubsystem* link)
	{
		_editorLink = link;
	}

	void EngineLoop::PreInit()
	{
		// Rhiの初期化を行う。GPUプロファイラのバックエンドは起動引数から決めてDeviceDescで渡す。
		// 生成は合成ルート(ここ)、所有は RenderSystem(「device 寿命で1個」を所有で構造化)。
		_renderSystem = std::make_unique<RenderSystem>(rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = CommandLine::Get().HasOption(u8"gpuvalidation")
				? rhi::ValidationLevel::Full : rhi::ValidationLevel::Disabled,
			.gpuProfilerBackend = ResolveGpuProfilerBackend(CommandLine::Get()) }));
		rhi::Device& device{ _renderSystem->GetDevice() };

		UiApplication::Initialize(std::make_shared<UiRenderer>(&device));

		// 描画対象のシーン = render features(mesh/light)の所有者。ループは feature を個別に知らない
		// (device/共有マテリアルバッファ等のグローバルサービス結線は scene の ctor が system 経由で行う)。
		_scene = std::make_unique<RenderScene>(*_renderSystem);

		// GpuOnly リソースへのバッチ転送(メッシュ VB/IB 等)。所有はここ、Retire/Flush は Tick が駆動する。
		_uploads = std::make_unique<GpuUploadManager>(device);

		// アセットの所有/解決は ResourceManager(EngineLoop 所有・参照を渡す)。
		_resourceManager = std::make_unique<ResourceManager>(device, *_uploads);
		// dev の既定マテリアル(fallback)を用意(一時的 dev content。実体は結線層の DevContent に移動済み)。
		CreateDevMaterialContent(*_resourceManager, *_renderSystem, *_uploads);

		// World ⇄ RenderScene の結線層(保持型・push 更新)。World の変更点(applier / dev 初期化)が
		// SyncEntity を呼び、毎フレームの World 全走査はしない。feature/MaterialSystem は scene 経由で内部解決。
		_renderBinding = std::make_unique<RenderSceneBinder>(_world, *_scene, *_resourceManager);
		_sceneSyncApplier = std::make_unique<SceneSyncWorldApplier>(_world, *_resourceManager, *_renderBinding);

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
			_scene->GetSkyAtmosphereFeature().SetParameters(skyParams);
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

		if (const std::optional<StringView> name{ CommandLine::Get().GetOptionValue(u8"screenshot-name") })
		{
			_screenshotName = String{ *name };
		}

		// ViewportContext をレジストリ(slot_map)へ登録し、id を採番。context は視点記述子(scene/camera/size)のみで、
		// 「どう描くか」(RenderSystem)は UiRenderer が RenderViewport へ渡す。
		_mainViewportId = _viewports.emplace();
		ViewportContext* context{ _viewports.get(_mainViewportId) };
		context->SetId(_mainViewportId);
		context->SetScene(_scene.get());

		// 注入された client を id で context に疎結合し、ClientList に載せる。入力は ClientList を1つ登録。
		// context は client の CameraState を参照する(RenderView は描画時に context が生成)。
		_clientList.SetRegistry(&_viewports); // hit-test 用に viewport 矩形を参照できるように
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
		UiApplication::GetInstance()->AddInputListener(&_clientList);

		if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			renderer->SetRenderSystem(_renderSystem.get());
			renderer->SetViewport(&_viewports, _mainViewportId);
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

		// @TODO Remove
		std::shared_ptr<UiWindow> uiWindow{ std::make_shared<UiWindow>() };
		UiApplication::GetInstance()->AddWindow(uiWindow);
	}

	void EngineLoop::ProcessEditorRuntimeMessages()
	{
		if (_editorLink == nullptr || !_sceneSyncApplier)
		{
			return;
		}

		EditorRuntimeMessage message{};
		while (_editorLink->TryDequeue(message))
		{
			if (message.type == static_cast<int32_t>(EditorRuntimeMessageType::SceneSync))
			{
				_sceneSyncApplier->Apply(Span<const std::byte>{ message.payload.data(), message.payload.size() });
			}
			else if (message.type == static_cast<int32_t>(EditorRuntimeMessageType::ConsoleCommand))
			{
				// エディタ(Output Log の入力欄)からのコンソールコマンド。結果はログ転送で
				// エディタ側へ戻る(SendLog 経由)。実行はゲームスレッド=ここで安全。
				const StringView commandLine{
					reinterpret_cast<const char8_t*>(message.payload.data()), message.payload.size() };
				const String result{ ConsoleRegistry::Get().Execute(commandLine) };
				ZEN_LOG(LogEngineLoop, Info, u8"[Console] {Result}", result.GetData());
			}
			else if (message.type == static_cast<int32_t>(EditorRuntimeMessageType::SetSelection))
			{
				// エディタの選択セット([i32 count][u64 entityId]…)。選択アウトラインの表示対象を差し替える。
				const std::byte* data{ message.payload.data() };
				const size_t size{ message.payload.size() };
				if (_renderBinding && size >= 4)
				{
					int32_t count{ 0 };
					std::memcpy(&count, data, 4);
					const size_t expected{ 4 + static_cast<size_t>(count > 0 ? count : 0) * 8 };
					if (count >= 0 && size >= expected)
					{
						std::vector<uint64_t> entityRaws{};
						entityRaws.resize(static_cast<size_t>(count));
						if (count > 0)
						{
							std::memcpy(entityRaws.data(), data + 4, static_cast<size_t>(count) * 8);
						}
						// wire はエディタ採番 id。World/binder はネイティブ EntityId なので越境変換する
						// (未知 id = 0 は SetSelectedEntities 側で自然にスキップされる)。
						for (uint64_t& raw : entityRaws)
						{
							raw = _sceneSyncApplier->ToNativeRaw(raw);
						}
						_renderBinding->SetSelectedEntities(
							Span<const uint64_t>{ entityRaws.data(), entityRaws.size() });
						ZEN_LOG(LogEngineLoop, Info, u8"[Selection] エディタから選択セットを受信: {Count} 件", count);

						// ギズモ連動: 末尾(=最後に選択された)から Transform を持つ entity をターゲットにする。
						_gizmoTargetNative = 0;
						for (auto it = entityRaws.rbegin(); it != entityRaws.rend(); ++it)
						{
							if (*it == 0)
							{
								continue;
							}
							Entity* entity{ _world.GetEntity(EntityId{ *it }) };
							TransformComponent* transform{
								entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
							if (transform != nullptr)
							{
								_gizmoTargetNative = *it;
								TransformGizmo::Get().SetPosition(transform->GetLocalTranslation());
								TransformGizmo::Get().SetRotation(transform->GetLocalRotation());
								TransformGizmo::Get().SetScale(transform->GetLocalScale());
								break;
							}
						}
						TransformGizmo::Get().SetVisible(_gizmoTargetNative != 0);
					}
				}
			}
		}
	}

	void EngineLoop::Tick()
	{
		if (_renderSystem)
		{
			_renderSystem->GetDevice().BeginFrame();
		}

		if (_uploads)
		{
			_uploads->RetireCompleted(); // フェンス完了済みアップロードページの回収
		}


		ProcessEditorRuntimeMessages();

		// フレーム中に積まれたバッチ転送(メッシュ VB/IB 等)を描画前に 1 回だけ submit する
		// (同一 Graphics キューの FIFO 順序が描画前の完了を保証する)。
		if (_uploads)
		{
			_uploads->Flush();
		}

		// client(CameraState)を更新する。RenderView は描画時に ViewportContext がサイズ確定後に生成する。
		const float deltaSeconds{ static_cast<float>(_lastTickTime.ElapsedAsSeconds()) };
		_lastTickTime = PlatformInstant::Now();
		_clientList.Update(deltaSeconds);

		// Engine のフレーム番号を各 ViewportContext へ配る(描画=UiApplication::Tick より前)。
		// 履歴テクスチャのパリティや per-view 定数の frameIndex がこの値を参照する。
		for (ViewportContext& context : _viewports)
		{
			context.SetFrameCount(_frameCount);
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

		// ---- ギズモ⇔選択エンティティの連動(描画=ギズモ Update の前): 非ドラッグ中はエンティティへ追従
		//      (エディタ側の transform 編集にも追随)。対象が消えていたら隠す。 ----
		if (_gizmoTargetNative != 0)
		{
			Entity* entity{ _world.GetEntity(EntityId{ _gizmoTargetNative }) };
			TransformComponent* transform{
				entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
			if (transform == nullptr)
			{
				_gizmoTargetNative = 0;
				TransformGizmo::Get().SetVisible(false); // 選択対象が破棄された
			}
			else if (!TransformGizmo::Get().IsDragging())
			{
				TransformGizmo::Get().SetPosition(transform->GetLocalTranslation());
				TransformGizmo::Get().SetRotation(transform->GetLocalRotation());
				TransformGizmo::Get().SetScale(transform->GetLocalScale());
			}
		}

		// ---- GPU ピッキングの橋渡し: ビューポートクリック → 要求、完了した結果 → エディタへ送信。 ----
		if (_renderSystem && _viewportClient != nullptr)
		{
			uint32_t pickX{ 0 };
			uint32_t pickY{ 0 };
			uint8_t pickModifiers{ 0 };
			if (_viewportClient->TryConsumePendingPick(pickX, pickY, pickModifiers))
			{
				_pendingPickModifiers = pickModifiers; // 結果送信時に添える(同時 in-flight は直近優先で十分)
				_renderSystem->GetRenderPipeline().RequestPick(pickX, pickY);
				ZEN_LOG(LogEngineLoop, Info, u8"[Pick] 要求 ({X}, {Y}) mods={Mods}", pickX, pickY, pickModifiers);
			}
			uint32_t pickingId{ 0 };
			if (_renderSystem->GetRenderPipeline().TryConsumePick(_frameCount, pickingId))
			{
				// pickingId → native EntityId → エディタ採番 id へ越境変換して返す
				// (エディタは自分の id 空間でしか Entity を引けない)。0 = 何もない場所(エディタ側で選択解除)。
				const uint64_t nativeRaw{ _renderBinding ? _renderBinding->ResolvePickingId(pickingId) : 0 };
				const uint64_t editorId{ nativeRaw != 0 && _sceneSyncApplier
					? _sceneSyncApplier->ToEditorId(nativeRaw) : 0 };
				ZEN_LOG(LogEngineLoop, Info, u8"[Pick] 結果 pickingId={Id} native={Raw} editor={EditorId}",
					pickingId, nativeRaw, editorId);
				if (_editorLink != nullptr)
				{
					_editorLink->SendPickResult(editorId, _pendingPickModifiers);
				}
			}
		}

		// OSメッセージのポンプと描画処理を実行。
		UiApplication::GetInstance()->Tick();

		// ---- ギズモのドラッグ書き戻し(描画=ギズモ Update の後): ドラッグ中はギズモ位置を
		//      エンティティへ反映し、描画側(メッシュ/アウトライン)を追従させる。
		//      エディタへの transform 書き戻し(live 編集同期)は未実装=エディタ側の値は据え置き。 ----
		if (_gizmoTargetNative != 0 && TransformGizmo::Get().IsDragging())
		{
			Entity* entity{ _world.GetEntity(EntityId{ _gizmoTargetNative }) };
			TransformComponent* transform{
				entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
			if (transform != nullptr && _renderBinding)
			{
				// モードに関わらずギズモの transform 全体を反映(非ドラッグ中の追従で常に entity と一致
				// しているため、ドラッグで変わった成分だけが実質更新される)。
				transform->SetLocalTransform(TransformGizmo::Get().Position(),
					TransformGizmo::Get().Rotation(), TransformGizmo::Get().Scale());
				_renderBinding->SyncEntity(*entity, EntityId{ _gizmoTargetNative });
			}
		}

		// デバッグ描画キューをフレーム末に前進(全ビューポートの flush が読んだ後)。one-shot を消し timed を減衰。
		DebugDrawQueue::Get().EndFrame(deltaSeconds);

		// TAA velocity 用: prevTransform を現 transform へ追従(フレーム末に 1 回・ビュー数非依存)。
		if (_scene)
		{
			_scene->GetMeshFeature().EndFrame();
		}

		if (_renderSystem)
		{
			_renderSystem->GetDevice().EndFrame();
		}
		ZEN_PROFILE_FRAME_MARK(); // Engine/RHIのフレーム境界をTracyへ通知する。
		++_frameCount;
	}

	bool EngineLoop::IsExitRequested() const
	{
		return _exitRequested || (UiApplication::GetInstance() && UiApplication::GetInstance()->IsExitRequested());
	}

	void EngineLoop::Shutdown()
	{
		// デバイスより先にUI側(スワップチェーン・リソースプール)を破棄する。
		UiApplication::Shutdown();
		// GPU リソース所有者を device(RenderSystem 内)破棄前に解放する。
		_viewports.reset();        // ViewportContext 群(scene/deferred 参照を断つ)
		_sceneSyncApplier.reset(); // binding より先(applier は binding を参照する)
		_renderBinding.reset();    // scene(features)より先(保持 handle を返す)
		_scene.reset();            // features(mesh/light の GPU 資源)を解放
		_resourceManager.reset();  // 所有アセットの GPU リソースを解放
		_uploads.reset();          // 転送ページ(staging)を解放(利用者が全て消えた後・device より前)
		g_consoleViewportClient = nullptr; // client 破棄前に無効化
		_viewportClient.reset();
		_renderSystem.reset();     // 最後: 共有資源(マテリアルバッファ/PSO/シェーダ)→ device の順で死ぬ
	}
}
