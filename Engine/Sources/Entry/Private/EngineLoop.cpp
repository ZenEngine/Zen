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
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/DevContent.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEditorRuntime/EditorLink.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <memory>
#include <optional>


// @TODO Remove
#include <ZnUi/Widgets/UiWindow.h>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEngineLoop, Info, All);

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

	void EngineLoop::SetEditorLink(IEditorLink* link)
	{
		_editorLink = link;
	}

	void EngineLoop::PreInit()
	{
		// Rhiの初期化を行う。GPUプロファイラのバックエンドは起動引数から決めてDeviceDescで渡す。
		// 生成は合成ルート(ここ)、所有は RenderSystem(「device 寿命で1個」を所有で構造化)。
		_renderSystem = std::make_unique<RenderSystem>(rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::Disabled,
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

		// ViewportContext をレジストリ(slot_map)へ登録し、id を採番。context は視点記述子(scene/camera/size)のみで、
		// 「どう描くか」(RenderSystem)は UiRenderer が RenderViewport へ渡す。
		_mainViewportId = _viewports.emplace();
		ViewportContext* context{ _viewports.get(_mainViewportId) };
		context->SetId(_mainViewportId);
		context->SetScene(_scene.get());

		// 注入された client を id で context に疎結合し、ClientList に載せる。入力は ClientList を1つ登録。
		// context は client の CameraState を参照する(RenderView は描画時に context が生成)。
		_clientList.SetRegistry(&_viewports); // hit-test 用に viewport 矩形を参照できるように
		if (_viewportClient)
		{
			_viewportClient->SetViewport(_mainViewportId);
			context->SetCamera(&_viewportClient->Camera());
			_clientList.Add(_viewportClient.get());
			_clientList.SetFocus(_mainViewportId);
		}
		UiApplication::GetInstance()->AddInputListener(&_clientList);

		if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
		{
			renderer->SetRenderSystem(_renderSystem.get());
			renderer->SetViewport(&_viewports, _mainViewportId);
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

		// 描画データは保持型(WorldRenderBinding が World の変更時に push 済み)。ここでの毎フレーム抽出は無い。

		// OSメッセージのポンプと描画処理を実行。
		UiApplication::GetInstance()->Tick();

		if (_renderSystem)
		{
			_renderSystem->GetDevice().EndFrame();
		}
		ZEN_PROFILE_FRAME_MARK(); // Engine/RHIのフレーム境界をTracyへ通知する。
		++_frameCount;
	}

	bool EngineLoop::IsExitRequested() const
	{
		return UiApplication::GetInstance() && UiApplication::GetInstance()->IsExitRequested();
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
		_viewportClient.reset();
		_renderSystem.reset();     // 最後: 共有資源(マテリアルバッファ/PSO/シェーダ)→ device の順で死ぬ
	}
}
