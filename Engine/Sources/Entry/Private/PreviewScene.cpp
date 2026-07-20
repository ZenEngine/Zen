#include "PreviewScene.h"

#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>

#include <ZnCore/Logging/Log.h>

#include <algorithm>
#include <cmath>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPreviewScene, Info, All);
	}

	PreviewScene::PreviewScene(RenderSystem& renderSystem, ResourceManager& resources)
		: _world{ std::make_unique<World>() }
		, _resources{ resources }
	{
		_render = &_world->AttachWorldSubsystem(
			std::make_unique<WorldRenderAttachment>(*_world, renderSystem, resources));

		// 標準ステージのライティング(--devsky と同じ昼光。プレビューは「アセットが見える」ことが正義)。
		SkyAtmosphereParams skyParams{};
		skyParams.sunDirection[0] = 0.473f;
		skyParams.sunDirection[1] = 0.743f;
		skyParams.sunDirection[2] = 0.473f;
		skyParams.sunIlluminance[0] = 10.0f;
		skyParams.sunIlluminance[1] = 10.0f;
		skyParams.sunIlluminance[2] = 9.2f;
		_render->Scene().GetSkyAtmosphereFeature().SetParameters(skyParams);

		// プレビューはアセットを見るための背景=雲は不要(描画コストも削る)。空の散乱だけ残す。
		_render->Scene().SetVolumetricCloudsEnabled(false);
	}

	PreviewScene::~PreviewScene()
	{
		// ordered detach(World dtor の残存 check を満たす)。RenderSystem より先に呼ばれる前提。
		_world->DetachWorldSubsystem<WorldRenderAttachment>();
		_render = nullptr;
		_world.reset();
	}

	RenderScene& PreviewScene::Scene() noexcept
	{
		return _render->Scene();
	}

	void PreviewScene::SetStaticMesh(const Guid& meshGuid, const uint64_t requestId)
	{
		_latestRequestId = requestId;
		_pendingMeshGuid = meshGuid;
		_focusPending = true;

		// 単一アセットエンティティ(初回生成・以後張り替え)。
		if (_meshEntity == EntityId{})
		{
			_meshEntity = _world->CreateEntity("preview-asset");
			Entity* entity{ _world->GetEntity(_meshEntity) };
			entity->AddComponent(new TransformComponent());
			entity->AddComponent(new StaticMeshComponent());
		}
		Entity* entity{ _world->GetEntity(_meshEntity) };
		StaticMeshComponent* meshComponent{ entity->FindComponentByType<StaticMeshComponent>() };
		TResourcePtr<ResStaticMesh> meshRef{};
		meshRef.SetAssetId(meshGuid);
		meshComponent->SetMesh(std::move(meshRef));

		// 非同期ロードを起こす(完了は Update のポーリングが拾う。パス登録は供給側の責務)。
		const AssetId id{ meshGuid };
		_resources.Prefetch(Span<const AssetId>{ &id, 1 });

		// 描画へ通知(初回=Ready、以後=再同期)。メッシュ未ロード中は binder が未解決として扱い、
		// Ready 後の再同期で実体が付く。
		_world->NotifyEntityReady(_meshEntity);
	}

	void PreviewScene::Update(IViewportClient* client)
	{
		if (!_focusPending || _meshEntity == EntityId{})
		{
			return;
		}
		// 最新要求のメッシュだけを監視する(古い要求のロード完了は自然に無視される=単一 pending)。
		const TResourcePtr<ResStaticMesh> mesh{ _resources.TryGet<ResStaticMesh>(AssetId{ _pendingMeshGuid }) };
		if (!mesh)
		{
			// パス登録(RegisterAssetPath)が Open より遅れて届く経路(エディタの非同期 cook)がある。
			// Prefetch は冪等なので周期的に再試行し、登録が届き次第ロードが立ち上がる。
			if (++_retryCountdown >= 30)
			{
				_retryCountdown = 0;
				const AssetId id{ _pendingMeshGuid };
				_resources.Prefetch(Span<const AssetId>{ &id, 1 });
			}
			return;
		}
		_focusPending = false;

		// メッシュ解決の再同期(binder が vertexBuffer/bounds を引き直す)。
		if (Entity* entity{ _world->GetEntity(_meshEntity) })
		{
			_render->Binding().SyncEntity(*entity, _meshEntity);
		}

		// bounds へフレーミング(orbit カメラの FocusOn。IViewportClient の既定は no-op)。
		if (client != nullptr)
		{
			const Vector3f& boundsMin{ mesh->BoundsMin() };
			const Vector3f& boundsMax{ mesh->BoundsMax() };
			const Vector3f center{
				(boundsMin.GetX() + boundsMax.GetX()) * 0.5f,
				(boundsMin.GetY() + boundsMax.GetY()) * 0.5f,
				(boundsMin.GetZ() + boundsMax.GetZ()) * 0.5f };
			const float extentX{ boundsMax.GetX() - boundsMin.GetX() };
			const float extentY{ boundsMax.GetY() - boundsMin.GetY() };
			const float extentZ{ boundsMax.GetZ() - boundsMin.GetZ() };
			const float radius{ 0.5f * std::sqrt(extentX * extentX + extentY * extentY + extentZ * extentZ) };
			const float distance{ (std::max)(radius * 2.2f, 1.0f) }; // 全体が収まる寄り(縮退 bounds は既定距離)
			client->FocusOn(center, distance);
			ZEN_LOG(LogPreviewScene, Info,
				u8"プレビュー: メッシュ Ready → FocusOn(center=({X},{Y},{Z}) distance={Distance})",
				center.GetX(), center.GetY(), center.GetZ(), distance);
		}
	}

	void PreviewScene::EndFrame()
	{
		_render->EndFrame();
	}
}
