#include <ZnRenderer/ViewState.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnEditorRuntime/AssetThumbnailSubsystem.h>

#include "AnimationPreviewController.h"
#include "MaterialPreviewController.h"
#include "PrefabPreviewController.h"
#include "StaticMeshPreviewController.h"

#include <ZnEditorRuntime/EditorLinkMessages.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorMessageDispatcher.h>
#include <ZnEditorRuntime/EditorRuntime.products.generated.h>
#include <ZnEditorRuntime/EditorViewportClient.h> // CreateEditorViewportClient(orbit)

#include <ZnAsset/AssetTypeNames.h> // 正典型名 / 導出 ID
#include <ZnEngine/Assets/ResourceId.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResTextureCube.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/IViewportClient.h>

#include <ZnRenderIntegration/PreviewScene.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRhi/RhiTypes.h> // rhi::InvalidBindlessIndex

#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Math/MathUtility.h> // Math::DegreesToRadians(正典)
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Misc/Paths.h> // Path.h(PathOps)込み

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogAssetThumbnail, Info, All);

		constexpr uint32_t kLoadTimeoutFrames{ 600 };  // ~10 秒(ロード/パス登録待ちの上限)
		constexpr uint32_t kWarmupFramesMesh{ 4 };     // Ready 後の猶予(バインド反映)
		constexpr uint32_t kWarmupFramesPrefab{ 60 };  // 参照メッシュ群の解決待ち(~1 秒)
		constexpr uint32_t kCaptureTimeoutFrames{ 300 };
		constexpr uint32_t kEnvironmentWaitTimeoutFrames{ 300 };   // 既定環境ロード待ちの上限(~5 秒)
		constexpr uint32_t kEnvironmentSettleFrames{ 2 };          // SetCubeSource → IBL 反映(翌フレーム)+1

		/**
		* サムネイルのキーライト(スタジオ照明相当)を常設する。カメラは既定姿勢(-Z を見る)のまま
		* FocusOn するだけなので、固定のワールド方向 = 実質カメラ相対。斜め上前方(yaw -30°/pitch -40°)
		* から白の平行光を当てる。影は落とさない(1 発描きの SDSM 収束待ちを避ける+黒影で潰さない)。
		*/
		void AddThumbnailKeyLight(PreviewScene& scene)
		{
			World& world{ scene.GetWorld() };
			const EntityHandle lightId{ world.CreateEntity("thumbnail-key-light") };
			Entity* entity{ world.GetEntity(lightId) };
			TransformComponent* transform{ new TransformComponent() };
			// 進行方向 = 回転 × forward(-Z)(RenderSceneBinder と同じ規約)。
			const Quaternion rotation{ Quaternion::FromRotationY(Math::DegreesToRadians(-30.0f))
				* Quaternion::FromRotationX(Math::DegreesToRadians(-40.0f)) };
			transform->SetLocalTransform(Vector3f{ 0.0f, 0.0f, 0.0f }, rotation, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			DirectionalLightComponent* light{ new DirectionalLightComponent() };
			light->SetIntensity(100000.0f); // 快晴日中相当の lux(プリ露出後 ~1.5=EV100 0 の固定露出と整合)
			light->SetCastShadows(false);
			entity->AddComponent(light);
			world.NotifyEntityReady(lightId);
		}
	}

	/** ステージの実体(型ごとに独立 PreviewScene=前ジョブのエンティティが次の絵に混ざらない)。 */
	struct AssetThumbnailSubsystem::Stage final
	{
		std::unique_ptr<PreviewScene> meshScene{};
		std::unique_ptr<PreviewScene> prefabScene{};
		std::unique_ptr<PreviewScene> materialScene{};
		std::unique_ptr<PreviewScene> animScene{};
		std::unique_ptr<StaticMeshPreviewController> meshController{};
		std::unique_ptr<PrefabPreviewController> prefabController{};
		std::unique_ptr<MaterialPreviewController> materialController{};
		// AnimClip: 見た目メッシュ(SkinnedMesh エンティティ)+ポーズ供給(プレビュー窓と同じ組み合わせ)。
		std::unique_ptr<StaticMeshPreviewController> animMeshController{};
		std::unique_ptr<AnimationPreviewController> animController{};
		std::unique_ptr<IViewportClient> client{};
		ViewportId viewportId{ ViewportId::invalid() };
		// この view のポストプロセスの基底(固定露出)。ここが持ち主で、viewport(ViewportContext)と値を共有する。
		std::shared_ptr<PostProcessSnapshot> postProcessBase{ std::make_shared<PostProcessSnapshot>() };

		// 既定環境(プレビュー窓と同じ同梱 HDR キューブ。無効=手続きスカイのまま)。
		ResourceId defaultEnvironmentCube{};
		uint32_t environmentCubeSrv{ rhi::InvalidBindlessIndex };
		uint32_t framesSinceEnvironmentApplied{ 0 };

		/** 生きている全シーン(型別ステージ)を列挙する(環境の一括適用用)。 */
		[[nodiscard]] std::array<PreviewScene*, 4> Scenes() noexcept
		{
			return { meshScene.get(), prefabScene.get(), materialScene.get(), animScene.get() };
		}
	};

	AssetThumbnailSubsystem::AssetThumbnailSubsystem(EditorEngine& editor, RenderSystem& renderSystem,
		ResourceManager& resources, ViewportContextRegistry& viewports, TickScheduler& tickScheduler)
		: EditorSubsystem{ editor }
		, _renderSystem{ renderSystem }
		, _resources{ resources }
		, _viewports{ viewports }
		, _tickScheduler{ tickScheduler }
	{
	}

	AssetThumbnailSubsystem::~AssetThumbnailSubsystem()
	{
		if (_stage != nullptr && _stage->viewportId != ViewportId::invalid())
		{
			_viewports.erase(_stage->viewportId);
			_renderSystem.DestroyViewportPipeline(_stage->viewportId.raw);
			_renderSystem.DestroyViewState(_stage->viewportId.raw);
		}
	}

	void AssetThumbnailSubsystem::DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const
	{
		builder.Required<EditorLinkSubsystem>(); // 要求の受信+結果の送信先
	}

	void AssetThumbnailSubsystem::Initialize(EditorSubsystemCollection& collection)
	{
		_link = &collection.GetRequired<EditorLinkSubsystem>();
		_link->Messages().Register<RenderAssetThumbnailMsg>(
			[this](const RenderAssetThumbnailMsg& msg, const ProductView<RenderAssetThumbnailMsg>&)
			{
				// IPC メッセージは wire の u32(C# ミラー)。ここで強型へ読み替える。
				Request(msg.assetGuid, AssetTypeId{ msg.assetType }, msg.size,
					msg.skeletonGuid, msg.skinnedMeshGuid);
			});

		_processTick.BindLambda([this](const TickInfo&) { ProcessQueue(); });
		_processTick.SetGroup(TickGroup::FrameBegin);
		_processTick.SetDebugName(u8"Thumbnail.ProcessQueue");
		_tickScheduler.Register(_processTick);

		_updateTick.BindLambda([this](const TickInfo& tick) { Update(tick.deltaSeconds); });
		_updateTick.SetGroup(TickGroup::PreRender);
		_updateTick.SetDebugName(u8"Thumbnail.Update");
		_tickScheduler.Register(_updateTick);
		// フレーム末の retire 前進 / prevTransform 追従は描画側(RenderSystem::EndRenderFrame)が全シーン分を行う。
	}

	void AssetThumbnailSubsystem::Deinitialize()
	{
		if (_link != nullptr)
		{
			_link->Messages().Unregister<RenderAssetThumbnailMsg>();
		}
		_tickScheduler.Unregister(_updateTick);
		_tickScheduler.Unregister(_processTick);
		_queue.clear();
		_phase = Phase::Idle;
		_link = nullptr;
	}

	void AssetThumbnailSubsystem::Request(const Guid& assetGuid, const AssetTypeId assetType, const uint32_t size,
		const Guid& skeletonGuid, const Guid& skinnedMeshGuid)
	{
		if (!assetGuid.IsValid())
		{
			return;
		}
		// 同一アセットの重複要求は最後勝ち(古い方を消す)。サイズは 64..1024 に clamp。
		for (auto it = _queue.begin(); it != _queue.end();)
		{
			it = (it->guid == assetGuid) ? _queue.erase(it) : it + 1;
		}
		_queue.push_back(PendingRequest{
			.guid = assetGuid, .assetType = assetType, .size = std::clamp(size, 64u, 1024u),
			.skeletonGuid = skeletonGuid, .skinnedMeshGuid = skinnedMeshGuid });
	}

	void AssetThumbnailSubsystem::EnsureStage()
	{
		if (_stage != nullptr)
		{
			return;
		}
		_stage = std::make_unique<Stage>();
		_stage->viewportId = _viewports.emplace();
		ViewportContext* context{ _viewports.get(_stage->viewportId) };
		context->SetId(_stage->viewportId);
		// サムネイルはエディタ装飾なし(グリッド/ギズモ/SSR なし)+固定露出+TAA 履歴なしの 1 発描き。
		// 表示モードは per-view の ViewMode が唯一の真実(既定 Lit のまま)= どの viewport の
		// 可視化中でもサムネは常に Lit で焼ける(パストレーサも view の設定なので波及しない)。
		// environmentBackground=false: 環境は IBL にだけ使い、背景は無地のチェッカーボード
		// (被写体のシルエットを立てる。ContentBrowser の小さい表示サイズでは写真背景はノイズになる)。
		(void)_renderSystem.GetOrCreateViewportPipeline(_stage->viewportId.raw,
			RenderPipelineDesc{ .editorOverlays = false, .showGizmo = false, .enableSsr = false, .enableLocalExposure = false,
				.environmentBackground = false });
		(void)_renderSystem.GetOrCreateViewState(_stage->viewportId.raw);
		{
			// 固定露出(Manual)。view の基底(Override 付き)= Volume が入っても基底として下に敷かれる。
			// 値はこのサブシステムが持ち、viewport へ関連付ける。描画へは毎フレームの入力(PostProcessFramePacket)として写しが渡る。
			_stage->postProcessBase->Edit<ExposureParams>([](ExposureParams& exposure) { exposure.override_mode = true; exposure.mode = ExposureMode::Manual; });
			context->SetPostProcessBase(_stage->postProcessBase);
		}
		context->Settings().showGrid = false;
		context->Settings().showEditorIcons = false; // サムネにライト等の開発アイコンを焼き込まない

		// 既定環境 = エンジン同梱の cooked TextureCube(プレビュー窓と同じ絵作り)。無ければ手続きスカイ。
		const Path cookedPath{ PathOps::Combine(Paths::EngineDirectory(),
			u8"Content/Preview/DefaultEnvironment.cooked.znasset") };
		_stage->defaultEnvironmentCube = _resources.RegisterAssetFile(cookedPath.c_str());
		if (_stage->defaultEnvironmentCube.IsValid())
		{
			_resources.RequestRoots(Span<const ResourceId>{ &_stage->defaultEnvironmentCube, 1 });
		}
		else
		{
			ZEN_LOG(LogAssetThumbnail, Info,
				u8"サムネイル: 既定環境アセットなし({Path})— 手続きスカイを使用します", cookedPath.GetData());
		}

		_stage->client = CreateEditorViewportClient();
		_stage->client->SetViewport(_stage->viewportId);
		// 3/4 ビュー(やや横+見下ろし)で撮る。正面撮りは奥行き・上面が見えず形状が読めない。
		// キーライト(yaw -30°/pitch -40°)と同じ側から見下ろすので被写体の可視面が明るく写る。
		// 位置は各コントローラの FocusOn がこの視線方向に沿って再配置する(姿勢はここで固定)。
		{
			Vector3f position{};
			float yaw{ 0.0f };
			float pitch{ 0.0f };
			float fovY{ 0.0f };
			(void)_stage->client->GetCameraPose(position, yaw, pitch, fovY);
			_stage->client->SetCameraPose(position,
				Math::DegreesToRadians(-30.0f), Math::DegreesToRadians(-20.0f), fovY);
		}
		context->SetCamera(&_stage->client->Camera());
	}

	void AssetThumbnailSubsystem::ProcessQueue()
	{
		if (_phase != Phase::Idle || _queue.empty())
		{
			return;
		}
		_current = _queue.front();
		_queue.pop_front();
		EnsureStage();

		// 対象型のステージへ切り替え(型ごとに独立シーン=前ジョブの内容が混入しない)。
		ViewportContext* context{ _viewports.get(_stage->viewportId) };
		Viewport& viewport{ context->GetViewport() };
		if (viewport.Width() != _current.size || viewport.Height() != _current.size)
		{
			viewport.Resize(_current.size, _current.size);
		}
		context->InvalidateTemporalHistory(); // ジョブごとに行列・TAA・露出の履歴を世代ごと切る(前ジョブの残像防止)

		// 型別シーンの遅延生成(共通のスタジオ設定: キーライト常設+解決済みなら既定環境も適用)。
		const auto createScene{ [this]() -> std::unique_ptr<PreviewScene>
		{
			std::unique_ptr<PreviewScene> scene{ std::make_unique<PreviewScene>(_renderSystem, _resources) };
			AddThumbnailKeyLight(*scene);
			if (_stage->environmentCubeSrv != rhi::InvalidBindlessIndex)
			{
				scene->SetEnvironmentCube(_stage->environmentCubeSrv);
			}
			return scene;
		} };

		const uint64_t requestId{ ++_requestCounter };
		switch (_current.assetType.value)
		{
		case ResStaticMesh::kTypeId.value:
			if (_stage->meshScene == nullptr)
			{
				_stage->meshScene = createScene();
				_stage->meshController =
					std::make_unique<StaticMeshPreviewController>(*_stage->meshScene, _resources);
				_stage->meshController->SetFocusDistanceScale(1.05f); // サムネイルは寄りで撮る(正確フィット+5%)

			}
			context->SetScene(&_stage->meshScene->Scene());
			_stage->meshController->ShowMesh(_current.guid, requestId);
			break;
		case ResSkinnedMesh::kTypeId.value:
			// StaticMesh と同じステージ/コントローラ(エンティティは型に合わせて作り直される)。
			// AnimationComponent は付かない = バインドポーズを撮る。
			if (_stage->meshScene == nullptr)
			{
				_stage->meshScene = createScene();
				_stage->meshController =
					std::make_unique<StaticMeshPreviewController>(*_stage->meshScene, _resources);
				_stage->meshController->SetFocusDistanceScale(1.05f);
			}
			context->SetScene(&_stage->meshScene->Scene());
			_stage->meshController->ShowSkinnedMesh(_current.guid, requestId);
			break;
		case ResPrefab::kTypeId.value:
			if (_stage->prefabScene == nullptr)
			{
				_stage->prefabScene = createScene();
				_stage->prefabController =
					std::make_unique<PrefabPreviewController>(*_stage->prefabScene, _resources);
				_stage->prefabController->SetFocusDistanceScale(1.05f); // サムネイルは寄りで撮る(正確フィット+5%)

			}
			context->SetScene(&_stage->prefabScene->Scene());
			_stage->prefabController->ShowPrefab(_current.guid, requestId);
			break;
		case AssetTypeIds::kMaterialInstance.value: // cook 産物は 'MATL'(自己完結)なので Material と同経路
		case ResMaterial::kTypeId.value:
			if (_stage->materialScene == nullptr)
			{
				_stage->materialScene = createScene();
				_stage->materialController =
					std::make_unique<MaterialPreviewController>(*_stage->materialScene, _resources);
				_stage->materialController->SetFocusDistance(1.15f); // サムネイルは球を大きく(接触フィット+15%)
			}
			context->SetScene(&_stage->materialScene->Scene());
			_stage->materialController->ShowMaterial(_current.guid, requestId);
			break;
		case ResAnimClip::kTypeId.value:
			if (!_current.skeletonGuid.IsValid())
			{
				ZEN_LOG(LogAssetThumbnail, Warning,
					u8"サムネイル: AnimClip に骨格が同梱されていません。要求を破棄します: asset={GuidLow:x}",
					_current.guid.low);
				return;
			}
			if (_stage->animScene == nullptr)
			{
				_stage->animScene = createScene();
				_stage->animMeshController =
					std::make_unique<StaticMeshPreviewController>(*_stage->animScene, _resources);
				_stage->animController =
					std::make_unique<AnimationPreviewController>(*_stage->animScene, _resources);
			}
			context->SetScene(&_stage->animScene->Scene());
			if (_current.skinnedMeshGuid.IsValid())
			{
				// 見た目メッシュ(refocus=false: フレーミングは anim コントローラの bind pose fit が担う。
				// palette は Update の BeginFrame が animController から引く)。
				_stage->animMeshController->ShowSkinnedMesh(_current.skinnedMeshGuid, requestId, /*refocus*/ false);
			}
			else
			{
				_stage->animMeshController->Hide(); // ボーン表示のみ
			}
			_stage->animController->ShowClip(_current.skeletonGuid, _current.guid, requestId);
			// 時刻 0 で静止(ビューアの初期ポーズと同じ)。seekSeq≠0 で time を適用させる。
			_stage->animController->SetPlaybackState(/*playing*/ false, /*loop*/ true, /*rate*/ 1.0f,
				/*time*/ 0.0f, /*seekSeq*/ 1, /*selectedJoint*/ 0);
			break;
		default:
			ZEN_LOG(LogAssetThumbnail, Warning,
				u8"サムネイル: 未対応のアセット型({Type:x})。要求を破棄します", _current.assetType.value);
			return; // Idle のまま(次の要求へ)
		}
		_phase = Phase::Loading;
		_framesInPhase = 0;
	}

	bool AssetThumbnailSubsystem::IsCurrentAssetReady() const
	{
		const ResourceId id{ _current.guid };
		switch (_current.assetType.value)
		{
		case ResStaticMesh::kTypeId.value: return static_cast<bool>(_resources.TryGet<ResStaticMesh>(id));
		case ResSkinnedMesh::kTypeId.value: return static_cast<bool>(_resources.TryGet<ResSkinnedMesh>(id));
		case ResPrefab::kTypeId.value:     return static_cast<bool>(_resources.TryGet<ResPrefab>(id));
		case AssetTypeIds::kMaterialInstance.value: // cook 産物は 'MATL' = ResMaterial で立つ
		case ResMaterial::kTypeId.value:   return static_cast<bool>(_resources.TryGet<ResMaterial>(id));
		case ResAnimClip::kTypeId.value:
			// clip + skeleton(+見た目メッシュ)。メッシュはマテリアル等の依存連鎖で遅れるので待つ。
			return _resources.TryGet<ResAnimClip>(id)
				&& _resources.TryGet<ResSkeleton>(ResourceId{ _current.skeletonGuid })
				&& (!_current.skinnedMeshGuid.IsValid()
					|| _resources.TryGet<ResSkinnedMesh>(ResourceId{ _current.skinnedMeshGuid }));
		default:                     return false;
		}
	}

	void AssetThumbnailSubsystem::AbortCurrent(const char8_t* reason)
	{
		ZEN_LOG(LogAssetThumbnail, Warning, u8"サムネイル生成を中止({Reason}): asset={GuidLow:x}",
			StringView{ reason }, _current.guid.low);
		_phase = Phase::Idle;
	}

	void AssetThumbnailSubsystem::UpdateEnvironment()
	{
		if (_stage == nullptr || !_stage->defaultEnvironmentCube.IsValid())
		{
			return;
		}
		if (_stage->environmentCubeSrv != rhi::InvalidBindlessIndex)
		{
			// 適用済み: IBL 焼き直し(SetCubeSource の翌フレーム反映)の経過を数える(capture のゲート)。
			++_stage->framesSinceEnvironmentApplied;
			return;
		}
		const TResourcePtr<ResTextureCube> cube{
			_resources.TryGet<ResTextureCube>(_stage->defaultEnvironmentCube) };
		if (!cube)
		{
			// パス登録後着・失敗の再試行は ResourceManager がイベント駆動で行う(登録時の自動再キュー)。
			// ルート要求は初期化時に発行済み=ここは解決を待つだけでよい。
			return;
		}
		// GPU 実体は全シーン共有(RenderTextureSystem=Guid キー)なので、どのシーンの bridge で
		// 解決しても同じ SRV になる。解決できたら生きている全シーンへ一括適用する。
		for (PreviewScene* scene : _stage->Scenes())
		{
			if (scene == nullptr)
			{
				continue;
			}
			const uint32_t cubeSrv{ scene->RenderAttachment().Bridge().ResolveTextureCube(*cube) };
			if (cubeSrv != rhi::InvalidBindlessIndex)
			{
				_stage->environmentCubeSrv = cubeSrv;
				break;
			}
		}
		if (_stage->environmentCubeSrv != rhi::InvalidBindlessIndex)
		{
			for (PreviewScene* scene : _stage->Scenes())
			{
				if (scene != nullptr)
				{
					scene->SetEnvironmentCube(_stage->environmentCubeSrv);
				}
			}
			ZEN_LOG(LogAssetThumbnail, Info, u8"サムネイル環境: TextureCube Ready(face={Face} mips={Mips})",
				cube->FaceSize(), cube->MipCount());
		}
	}

	void AssetThumbnailSubsystem::Update(const float deltaSeconds)
	{
		if (_phase == Phase::Idle || _stage == nullptr)
		{
			return;
		}
		++_framesInPhase;

		// コントローラ駆動(ロード完了の反映と FocusOn。対象外のコントローラは pending 無し=no-op)。
		if (_stage->client != nullptr)
		{
			_stage->client->Update(deltaSeconds);
		}
		if (_stage->meshController != nullptr)
		{
			_stage->meshController->Update(_stage->client.get());
		}
		if (_stage->prefabController != nullptr)
		{
			_stage->prefabController->Update(_stage->client.get());
		}
		if (_stage->materialController != nullptr)
		{
			_stage->materialController->Update(_stage->client.get());
		}
		if (_stage->animController != nullptr)
		{
			_stage->animMeshController->Update(_stage->client.get());
			// ポーズ供給の宛先はボーン描画判定より前に確定する(メッシュ駆動中はボーンを描かない)。
			_stage->animController->SetDrivenEntity(_stage->animMeshController->ShownEntity());
			_stage->animController->Update(_stage->client.get(), deltaSeconds);
		}
		UpdateEnvironment();

		// 変更検出の flush: サムネイル用 World も EngineLoop の flush 経路の外=ここで消費する
		// (コントローラ更新の後・キャプチャ要求判定の前=同フレームの描画に反映される)。
		if (_stage->meshScene != nullptr)
		{
			_stage->meshScene->GetWorld().FlushPendingDestroys(); // 遅延破棄の同期点(描画反映の直前)
			_stage->meshScene->RenderAttachment().Binding().FlushChangedEntities();
		}
		if (_stage->prefabScene != nullptr)
		{
			_stage->prefabScene->GetWorld().FlushPendingDestroys(); // 遅延破棄の同期点(描画反映の直前)
			_stage->prefabScene->RenderAttachment().Binding().FlushChangedEntities();
		}
		if (_stage->materialScene != nullptr)
		{
			_stage->materialScene->GetWorld().FlushPendingDestroys(); // 遅延破棄の同期点(描画反映の直前)
			_stage->materialScene->RenderAttachment().Binding().FlushChangedEntities();
		}
		if (_stage->animScene != nullptr)
		{
			_stage->animScene->GetWorld().FlushPendingDestroys(); // 遅延破棄の同期点(描画反映の直前)
			_stage->animScene->RenderAttachment().Binding().FlushChangedEntities();
		}

		// スキンメッシュの palette / 境界 / 離散 LOD 確定(EngineLoop はアクティブ World しか
		// BeginFrame を配らない=サムネイル用 World はここで自分で配る)。フレーム番号は ViewportContext の
		// FrameCount(SkinningFeature の dedupe が view.FrameIndex() と同一系列である必要がある)。
		// SkinnedMesh: ポーズ供給なし = binder が identity へ戻す = バインドポーズ表示。
		// AnimClip: animController(ISkinnedPoseSource)が時刻 0 のサンプル済みポーズを供給する。
		{
			PreviewScene* skinScene{ nullptr };
			const ISkinnedPoseSource* poseSource{ nullptr };
			if (_current.assetType == ResSkinnedMesh::kTypeId)
			{
				skinScene = _stage->meshScene.get();
			}
			else if (_current.assetType == ResAnimClip::kTypeId)
			{
				skinScene = _stage->animScene.get();
				poseSource = _stage->animController.get();
			}
			if (skinScene != nullptr)
			{
				SkinnedLodView lodView{};
				if (_stage->client != nullptr)
				{
					const CameraState& camera{ _stage->client->Camera() };
					lodView.position = camera.position;
					lodView.tanHalfFovY = std::tan(camera.fovYRadians * 0.5f);
					lodView.valid = true; // LOD 選択の視点=サムネイルカメラ(寄り=最上位 LOD が出る)
				}
				const ViewportContext* context{ _viewports.get(_stage->viewportId) };
				skinScene->RenderAttachment().Binding().BeginFrame(
					context != nullptr ? context->FrameCount() : 0, poseSource, lodView);
			}
		}

		UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() };
		if (renderer == nullptr)
		{
			AbortCurrent(u8"レンダラなし");
			return;
		}

		switch (_phase)
		{
		case Phase::Loading:
			if (IsCurrentAssetReady())
			{
				_phase = Phase::Warmup;
				_framesInPhase = 0;
			}
			else if (_framesInPhase > kLoadTimeoutFrames)
			{
				AbortCurrent(u8"ロードタイムアウト");
			}
			break;
		case Phase::Warmup:
		{
			// prefab は参照メッシュ群の非同期解決を待つ(コントローラが解決都度マーク → flush 反映/FocusOn する)。
			const uint32_t warmup{
				_current.assetType == ResPrefab::kTypeId ? kWarmupFramesPrefab : kWarmupFramesMesh };
			// 既定環境がある場合は IBL の反映を待ってから撮る(未適用のまま撮ると暗い絵で確定する)。
			// ロードが遅延/失敗しても上限で諦めて撮る(手続きスカイ+キーライトの絵)。
			const bool environmentSettled{ !_stage->defaultEnvironmentCube.IsValid()
				|| _stage->framesSinceEnvironmentApplied >= kEnvironmentSettleFrames
				|| _framesInPhase > kEnvironmentWaitTimeoutFrames };
			// テクスチャのピクセルは非同期に読む(表示できるまで材質は既定値)= 読み込み中が残っていれば待つ。
			// GPU 実体は全シーン共有なので、どのシーンの bridge で聞いても同じ。遅延/失敗しても上限で諦めて撮る。
			bool texturesSettled{ true };
			for (PreviewScene* scene : _stage->Scenes())
			{
				if (scene != nullptr)
				{
					texturesSettled = scene->RenderAttachment().Bridge().PendingTextureCount() == 0
						|| _framesInPhase > kLoadTimeoutFrames;
					break;
				}
			}
			if (_framesInPhase >= warmup && environmentSettled && texturesSettled)
			{
				if (ViewportContext* const captureContext{ _viewports.get(_stage->viewportId) })
				{
					captureContext->RequestCapture(); // 要求は viewport に置く。次の Extract が CaptureRequestFramePacket へ移す
				}
				_phase = Phase::CaptureWait;
				_framesInPhase = 0;
			}
			break;
		}
		case Phase::CaptureWait:
		{
			ViewportCaptureResult capture{};
			ViewportContext* const captureContext{ _viewports.get(_stage->viewportId) };
			if (captureContext == nullptr || !captureContext->TryTakeCapture(capture))
			{
				if (_framesInPhase > kCaptureTimeoutFrames)
				{
					AbortCurrent(u8"capture タイムアウト");
				}
				return;
			}
			// BGRA8(トーンマップ出力 B8G8R8A8_Unorm=sRGB エンコード済み)→ RGBA8。
			// B/R をスウィズルしつつ行ピッチ(256B 整列)を詰める。
			std::vector<uint8_t> rgba(static_cast<size_t>(capture.width) * capture.height * 4u);
			for (uint32_t y = 0; y < capture.height; ++y)
			{
				const auto* sourceRow{ reinterpret_cast<const uint8_t*>(
					capture.pixels.data() + static_cast<size_t>(y) * capture.rowPitchInBytes) };
				uint8_t* destRow{ rgba.data() + static_cast<size_t>(y) * capture.width * 4u };
				for (uint32_t x = 0; x < capture.width; ++x)
				{
					destRow[x * 4 + 0] = sourceRow[x * 4 + 2]; // R ← B 位置
					destRow[x * 4 + 1] = sourceRow[x * 4 + 1]; // G
					destRow[x * 4 + 2] = sourceRow[x * 4 + 0]; // B ← R 位置
					destRow[x * 4 + 3] = 255;
				}
			}
			_link->Send<AssetThumbnailReadyMsg>(
				[this, &capture, &rgba](ProductBlobBuilder<AssetThumbnailReadyMsg>& builder)
				{
					builder.Root().assetGuid = _current.guid;
					builder.Root().width = capture.width;
					builder.Root().height = capture.height;
					builder.Root().rgba = builder.Append(Span<const uint8_t>{ rgba.data(), rgba.size() });
				});
			ZEN_LOG(LogAssetThumbnail, Info, u8"サムネイル送信: asset={GuidLow:x} ({W}x{H})",
				_current.guid.low, capture.width, capture.height);
			_phase = Phase::Idle;
			break;
		}
		case Phase::Idle:
			break;
		}
	}
}
