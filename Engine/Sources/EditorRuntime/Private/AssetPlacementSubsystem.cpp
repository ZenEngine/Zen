#include <ZnEditorRuntime/AssetPlacementSubsystem.h>

#include <ZnEditorRuntime/EditorLinkMessages.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorRuntime.products.generated.h> // ProductTraits(Register/Send の型キー)

#include <ZnAsset/AssetTypeNames.h> // 正典型名 / 導出 ID
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/PrefabInstantiator.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/RenderViewBuilder.h>
#include <ZnRenderCore/RenderView.h>

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

#include <cmath>
#include <cstring>

#include <vector>

namespace zen
{
	namespace
	{
		// カーソル UV [0,1] → 近平面(reverse-Z: z=1)のワールド点を逆投影する
		// (TransformGizmo.cpp / Grid.slang と同じ NaN 回避)。
		Vector3f NearWorldFromUv(const Matrix44f& invViewProj, float u, float v)
		{
			const float ndcX{ u * 2.0f - 1.0f };
			const float ndcY{ 1.0f - v * 2.0f };
			float m[16];
			std::memcpy(m, &invViewProj, sizeof(m));
			const float hx{ m[0] * ndcX + m[4] * ndcY + m[8] + m[12] };
			const float hy{ m[1] * ndcX + m[5] * ndcY + m[9] + m[13] };
			const float hz{ m[2] * ndcX + m[6] * ndcY + m[10] + m[14] };
			const float hw{ m[3] * ndcX + m[7] * ndcY + m[11] + m[15] };
			const float invW{ (std::abs(hw) > 1.0e-12f) ? (1.0f / hw) : 0.0f };
			return Vector3f{ hx * invW, hy * invW, hz * invW };
		}

		// カーソル UV → ワールドレイ。透視は原点=カメラ・方向=カメラ→近平面点。正射影はレイが平行で、
		// 近平面はカメラ背後へ張り出している(RenderViewBuilder)ため、近平面点の視軸成分を落として
		// カメラ平面上の点を原点にする(TransformGizmo::PointerRay と同形)。
		void PlacementRayFromUv(const Matrix44f& invViewProj, const CameraState& camera,
			float u, float v, Vector3f& outOrigin, Vector3f& outDir)
		{
			const Vector3f nearWorld{ NearWorldFromUv(invViewProj, u, v) };
			if (camera.projection == CameraProjection::Orthographic)
			{
				const Vector3f forward{ camera.Forward() };
				const Vector3f offset{ nearWorld - camera.position };
				outOrigin = camera.position + offset - forward * Vector3f::Dot(offset, forward);
				outDir = forward;
				return;
			}
			outOrigin = camera.position;
			const Vector3f dir{ nearWorld - camera.position };
			const float length{ dir.Length() };
			outDir = (length > 1.0e-8f) ? dir * (1.0f / length) : Vector3f{ 0.0f, 0.0f, -1.0f };
		}

		// レイと接地平面(Y=0)の交差。前方(t>0)のみ true。
		bool RayGround(const Vector3f& rayOrigin, const Vector3f& rayDir, Vector3f& outHit)
		{
			if (std::abs(rayDir.GetY()) < 1.0e-6f)
			{
				return false;
			}
			const float t{ -rayOrigin.GetY() / rayDir.GetY() };
			if (t <= 0.0f)
			{
				return false;
			}
			outHit = rayOrigin + rayDir * t;
			return true;
		}
	}

	AssetPlacementSubsystem::AssetPlacementSubsystem(EditorEngine& editor, World& world,
		ResourceManager& resources, IViewportClient& client,
		ViewportContextRegistry& viewports, TickScheduler& tickScheduler) noexcept
		: EditorSubsystem{ editor }
		, _world{ world }
		, _resources{ resources }
		, _client{ client }
		, _viewports{ viewports }
		, _tickScheduler{ tickScheduler }
	{
	}

	AssetPlacementSubsystem::~AssetPlacementSubsystem() = default;

	void AssetPlacementSubsystem::DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const
	{
		builder.Required<EditorLinkSubsystem>(); // 受信(dispatcher)と交点送信の両方
	}

	void AssetPlacementSubsystem::Initialize(EditorSubsystemCollection& collection)
	{
		_link = &collection.GetRequired<EditorLinkSubsystem>();

		EditorMessageDispatcher& messages{ _link->Messages() };
		messages.Register<PlacementPreviewBeginMsg>(
			[this](const PlacementPreviewBeginMsg& msg, const ProductView<PlacementPreviewBeginMsg>&)
			{
				BeginPreview(msg.assetGuid, AssetTypeId{ msg.assetType }); // IPC は wire u32
			});
		messages.Register<PlacementPreviewMoveMsg>(
			[this](const PlacementPreviewMoveMsg& msg, const ProductView<PlacementPreviewMoveMsg>&)
			{
				_u = msg.u;
				_v = msg.v;
			});
		messages.Register<PlacementPreviewEndMsg>(
			[this](const PlacementPreviewEndMsg&, const ProductView<PlacementPreviewEndMsg>&)
			{
				EndPreview();
			});

		_updateTick.BindLambda([this](const TickInfo&) { UpdatePreview(); });
		_updateTick.SetGroup(TickGroup::PreRender);
		_updateTick.SetDebugName(u8"AssetPlacement.Update");
		_tickScheduler.Register(_updateTick);
	}

	void AssetPlacementSubsystem::Deinitialize()
	{
		_tickScheduler.Unregister(_updateTick);
		EndPreview();
		if (_link != nullptr)
		{
			EditorMessageDispatcher& messages{ _link->Messages() };
			messages.Unregister<PlacementPreviewBeginMsg>();
			messages.Unregister<PlacementPreviewMoveMsg>();
			messages.Unregister<PlacementPreviewEndMsg>();
			_link = nullptr;
		}
	}

	void AssetPlacementSubsystem::BeginPreview(const Guid& assetGuid, const AssetTypeId assetType)
	{
		if (assetType != ResStaticMesh::kTypeId && assetType != ResSkinnedMesh::kTypeId
			&& assetType != ResPrefab::kTypeId)
		{
			return; // 現状は StaticMesh / SkinnedMesh / Prefab のみ(未対応型はゴースト無し。ドロップは既定位置に落ちる)
		}
		EndPreview(); // 直前のドラッグの取り残し(End 欠落)を掃除してから始める

		_assetGuid = assetGuid;
		_assetType = assetType;
		_meshResolved = false;
		_prefabSpawned = false;
		_active = true;

		// ゴーストのルートは常に TransformComponent のみ。StaticMesh はここへ直付け、Prefab は
		// ロード完了後にルートの子として実体化する(追従はルートの SetLocalTransform だけで済む)。
		_ghost = _world.CreateEntity("placement-preview");
		Entity* entity{ _world.GetEntity(_ghost) };
		entity->AddComponent(new TransformComponent());
		if (assetType == ResStaticMesh::kTypeId)
		{
			entity->AddComponent(new StaticMeshComponent());
			TResourcePtr<ResStaticMesh> meshRef{};
			meshRef.SetResourceId(ResourceId{ assetGuid });
			entity->FindComponentByType<StaticMeshComponent>()->SetMesh(std::move(meshRef));
		}
		else if (assetType == ResSkinnedMesh::kTypeId)
		{
			// ゴーストは AnimationComponent なし=バインドポーズ相当で描画される(それで十分)。
			entity->AddComponent(new SkinnedMeshComponent());
			TResourcePtr<ResSkinnedMesh> meshRef{};
			meshRef.SetResourceId(ResourceId{ assetGuid });
			entity->FindComponentByType<SkinnedMeshComponent>()->SetMesh(std::move(meshRef));
		}

		// ルート要求(D&D 開始境界)。mesh/prefab とも本アセットが唯一のルートで、参照先
		// (material/texture、Prefab 内の mesh)は product の Hard ImportMap を fan-out が自動ロードする。
		const ResourceId id{ assetGuid };
		_resources.RequestRoots(Span<const ResourceId>{ &id, 1 });
		_world.NotifyEntityReady(_ghost);
	}

	void AssetPlacementSubsystem::EndPreview()
	{
		if (!(_ghost == EntityHandle{}))
		{
			_world.DestroyEntityImmediate(_ghost); // 描画結線は WorldObserver 経由で自動解放
			_ghost = EntityHandle{};
		}
		_active = false;
		_meshResolved = false;
		_prefabSpawned = false;
		_prefabMeshGuids.clear();
	}

	void AssetPlacementSubsystem::UpdatePrefabResolve()
	{
		// ── 1) ResPrefab のロード完了待ち → ゴーストルート直下へインスタンス化 ──
		// (PrefabPreviewController と同じ機構。cooked Prefab をそのまま spawn する)
		if (!_prefabSpawned)
		{
			// SelfOnly: ゴーストは即応が正義(見た目の完成は binder の fallback→Ready 再同期が吸収)。
			const TResourcePtr<ResPrefab> prefab{
				_resources.TryGet<ResPrefab>(ResourceId{ _assetGuid }, LoadPolicy::SelfOnly) };
			if (!prefab)
			{
				// 再試行は ResourceManager がイベント駆動で行う(登録時の自動再キュー+Ready 連鎖回復)。
				return;
			}
			_prefabSpawned = true;

			const PrefabSpawnResult result{
				SpawnPrefab(_world, _resources, *prefab, _ghost, WorldTransform{}) };

			// 参照メッシュの把握のみ(ロードは Prefab product の Hard ImportMap を fan-out が
			// 自動ロード済み=ルート要求は BeginPreview の 1 回。ここで要求を重ねない)。
			_prefabMeshGuids.clear();
			for (const EntityHandle spawnedId : result.entities)
			{
				if (Entity* spawned{ _world.GetEntity(spawnedId) })
				{
					if (StaticMeshComponent* mesh{ spawned->FindComponentByType<StaticMeshComponent>() };
						mesh != nullptr && mesh->Mesh().GetResourceId().IsValid())
					{
						_prefabMeshGuids.push_back(mesh->Mesh().GetResourceId());
					}
				}
			}
			_meshResolved = _prefabMeshGuids.empty(); // メッシュ無し Prefab(ライトのみ等)は即完了
			// 描画結線は SpawnPrefab のコンポーネント追加が変更リストへ積み済み → binder の PreRender flush
			// (SyncEntity はサブツリー再帰=子孫ごと結線)。
			return;
		}

		// ── 2) 参照メッシュ解決の反映(全件揃うまで周期的に再同期。ロードの再試行は
		// ResourceManager がイベント駆動で行うため、ここは解決を待つだけでよい) ──
		if (_meshResolved)
		{
			return;
		}
		bool allResolved{ true };
		for (const Guid& meshGuid : _prefabMeshGuids)
		{
			if (!_resources.TryGet<ResStaticMesh>(ResourceId{ meshGuid }, LoadPolicy::SelfOnly))
			{
				allResolved = false;
				break;
			}
		}
		// 解決済み分から順に実体を載せる周期再同期(冪等)。マークだけ積み、同期は flush に任せる。
		_world.AddChangedEntity(_ghost);
		if (allResolved)
		{
			_meshResolved = true;
		}
	}

	void AssetPlacementSubsystem::UpdatePreview()
	{
		if (!_active)
		{
			return;
		}
		Entity* entity{ _world.GetEntity(_ghost) };
		ViewportContext* context{ _viewports.get(_client.Viewport()) };
		if (entity == nullptr || context == nullptr)
		{
			return;
		}

		if (_assetType == ResPrefab::kTypeId)
		{
			UpdatePrefabResolve();
		}
		// メッシュ解決の再同期(binder が実体を引き直す)。パス後着・依存失敗の再試行は
		// ResourceManager がイベント駆動で行うため、ここは解決を待つだけでよい。
		else if (!_meshResolved)
		{
			const bool resolved{ (_assetType == ResSkinnedMesh::kTypeId)
				? static_cast<bool>(_resources.TryGet<ResSkinnedMesh>(ResourceId{ _assetGuid }, LoadPolicy::SelfOnly))
				: static_cast<bool>(_resources.TryGet<ResStaticMesh>(ResourceId{ _assetGuid }, LoadPolicy::SelfOnly)) };
			if (resolved)
			{
				_meshResolved = true;
				// 参照が実体化した=「変更」としてマークし、binder の flush が実体を引き直す。
				if (_assetType == ResSkinnedMesh::kTypeId)
				{
					if (SkinnedMeshComponent* mesh{ entity->FindComponentByType<SkinnedMeshComponent>() })
					{
						mesh->MarkChanged();
					}
				}
				else if (StaticMeshComponent* mesh{ entity->FindComponentByType<StaticMeshComponent>() })
				{
					mesh->MarkChanged();
				}
			}
		}

		const uint32_t width{ context->GetViewport().Width() };
		const uint32_t height{ context->GetViewport().Height() };
		const CameraState* camera{ context->Camera() };
		if (camera == nullptr || width == 0 || height == 0)
		{
			return;
		}

		// TAA ジッタ前(unjittered)の viewProj でレイ復元。
		const RenderView view{ BuildRenderView(*camera, width, height) };
		const Matrix44f invViewProj{ view.ViewProj().InverseFast() };
		Vector3f rayOrigin{};
		Vector3f rayDir{};
		PlacementRayFromUv(invViewProj, *camera, _u, _v, rayOrigin, rayDir);

		Vector3f hit{};
		const bool valid{ RayGround(rayOrigin, rayDir, hit) };
		if (valid)
		{
			// セッターが MarkChanged する(本 tick は PreRender=同フレームの flush が描画へ反映する)。
			entity->FindComponentByType<TransformComponent>()->SetLocalTransform(
				hit, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		}
		if (_link != nullptr)
		{
			PlacementPreviewTransformMsg transform{};
			transform.translation = hit;
			transform.valid = valid ? 1 : 0;
			_link->Send(transform);
		}
	}
}
