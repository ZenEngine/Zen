#include "StaticMeshPreviewController.h"

#include <ZnRenderIntegration/PreviewScene.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>

#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Debug/CollisionDebugDraw.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/IViewportClient.h>
#include "PreviewCameraFit.h"

#include <ZnRenderCore/DebugDraw.h>

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnEngine/Assets/ResourceLoadRequest.h>
#include <ZnCore/Math/Color.h>
#include <cstdint>
#include <utility>
#include <vector>


namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMeshPreviewController, Info, All);

		// ロード停滞の警告しきい値(フレーム ≈ 10 秒)。リトライは無言・無限なので、依存が壊れて
		// 解決しない場合に原因(どの Guid が未解決か)をログへ1回だけ出す(リトライ自体は続ける)。
		constexpr uint32_t kStaticMeshPreviewControllerLoadStallWarnFrames{ 600 };
	}

	StaticMeshPreviewController::StaticMeshPreviewController(PreviewScene& scene, ResourceManager& resources)
		: _scene{ scene }
		, _resources{ resources }
	{
	}

	void StaticMeshPreviewController::ShowMesh(const Guid& meshGuid, const uint64_t requestId,
		const bool refocus)
	{
		ShowInternal(meshGuid, requestId, refocus, /*skinned*/ false);
	}

	void StaticMeshPreviewController::ShowSkinnedMesh(const Guid& meshGuid, const uint64_t requestId,
		const bool refocus)
	{
		ShowInternal(meshGuid, requestId, refocus, /*skinned*/ true);
	}

	void StaticMeshPreviewController::ShowInternal(const Guid& meshGuid, const uint64_t requestId,
		const bool refocus, const bool skinned)
	{
		_latestRequestId = requestId;
		_pendingMeshGuid = meshGuid;
		_focusPending = true;
		_refocusOnReady = refocus;
		_loadStallFrames = 0;

		World& world{ _scene.GetWorld() };
		// 型(Static⇄Skinned)が変わったらエンティティごと作り直す(コンポーネント差し替えより単純確実)。
		if (_meshEntity != EntityHandle{} && _skinned != skinned)
		{
			world.DestroyEntityImmediate(_meshEntity);
			_meshEntity = EntityHandle{};
		}
		_skinned = skinned;
		// 単一アセットエンティティ(初回生成・以後張り替え)。
		if (_meshEntity == EntityHandle{})
		{
			_meshEntity = world.CreateEntity("preview-asset");
			Entity* entity{ world.GetEntity(_meshEntity) };
			entity->AddComponent(new TransformComponent());
			if (skinned)
			{
				// AnimationComponent は付けない=バインドポーズ表示(ビューアの既定)。
				entity->AddComponent(new SkinnedMeshComponent());
			}
			else
			{
				entity->AddComponent(new StaticMeshComponent());
			}
		}
		Entity* entity{ world.GetEntity(_meshEntity) };
		if (skinned)
		{
			TResourcePtr<ResSkinnedMesh> meshRef{};
			meshRef.SetResourceId(ResourceId{ meshGuid });
			entity->FindComponentByType<SkinnedMeshComponent>()->SetMesh(std::move(meshRef));
		}
		else
		{
			TResourcePtr<ResStaticMesh> meshRef{};
			meshRef.SetResourceId(ResourceId{ meshGuid });
			entity->FindComponentByType<StaticMeshComponent>()->SetMesh(std::move(meshRef));
		}

		// ルート要求(Mesh open 境界)。material/skeleton は mesh product の Hard ImportMap を
		// fan-out が自動ロードする。完了は Update のポーリングが拾う。メッシュ未ロード中は
		// binder が未解決として扱い、Ready 後の再同期で実体が付く。
		const ResourceId id{ meshGuid };
		_resources.RequestRoots(Span<const ResourceId>{ &id, 1 });
		world.NotifyEntityReady(_meshEntity);
	}

	void StaticMeshPreviewController::Update(IViewportClient* client)
	{
		if (!_focusPending || _meshEntity == EntityHandle{})
		{
			return;
		}
		// 最新要求のメッシュだけを監視する(古い要求のロード完了は自然に無視される=単一 pending)。
		// bounds は Static/Skinned で Res 型が違うだけ(FocusOn 計算は共通)。
		Vector3f boundsMin{};
		Vector3f boundsMax{};
		bool resolved{ false };
		// SelfOnly: bounds(ジオメトリ)だけ要る=マテリアル閉包の合流は待たない(先行表示)。
		if (_skinned)
		{
			if (const TResourcePtr<ResSkinnedMesh> mesh{
					_resources.TryGet<ResSkinnedMesh>(ResourceId{ _pendingMeshGuid }, LoadPolicy::SelfOnly) })
			{
				resolved = true;
				boundsMin = mesh->BoundsMin();
				boundsMax = mesh->BoundsMax();
			}
		}
		else if (const TResourcePtr<ResStaticMesh> mesh{
					_resources.TryGet<ResStaticMesh>(ResourceId{ _pendingMeshGuid }, LoadPolicy::SelfOnly) })
		{
			resolved = true;
			boundsMin = mesh->BoundsMin();
			boundsMax = mesh->BoundsMax();
		}
		if (!resolved)
		{
			// パス登録(RegisterAssetPath)後着・依存失敗の再試行は ResourceManager がイベント駆動で行う
			// (登録時の自動再キュー+Ready 昇格の連鎖回復)。ここは解決を待つだけでよい。
			// 長時間解決しない = パス未登録 or 本体/Hard 依存(material 等)のロード失敗。
			// リトライは無言なので、原因調査の起点になる Guid を1回だけ警告する。
			if (++_loadStallFrames == kStaticMeshPreviewControllerLoadStallWarnFrames)
			{
				ZEN_LOG(LogMeshPreviewController, Warning,
					u8"プレビュー: StaticMesh {GuidLow:x}-{GuidHigh:x} が解決しません(パス未登録 or "
					u8"本体/Hard 依存のロード失敗。version 不一致は再 cook 対象)。リトライは継続します",
					_pendingMeshGuid.low, _pendingMeshGuid.high);
			}
			return;
		}
		_focusPending = false;
		_loadStallFrames = 0;

		// メッシュ解決=参照が実体化した「変更」としてマークする(セッター経由と同じ規約)。
		// binder の flush(セッションの UpdateAndDraw 末尾)が vertexBuffer/bounds を引き直す。
		World& world{ _scene.GetWorld() };
		if (Entity* entity{ world.GetEntity(_meshEntity) })
		{
			if (_skinned)
			{
				if (SkinnedMeshComponent* meshComponent{ entity->FindComponentByType<SkinnedMeshComponent>() })
				{
					meshComponent->MarkChanged();
				}
			}
			else if (StaticMeshComponent* meshComponent{ entity->FindComponentByType<StaticMeshComponent>() })
			{
				meshComponent->MarkChanged();
			}
		}

		// bounds へフレーミング(orbit カメラの FocusOn。IViewportClient の既定は no-op)。
		// Refresh(再 cook 反映)ではカメラを動かさない。
		if (client != nullptr && _refocusOnReady)
		{
			const Vector3f center{
				(boundsMin.GetX() + boundsMax.GetX()) * 0.5f,
				(boundsMin.GetY() + boundsMax.GetY()) * 0.5f,
				(boundsMin.GetZ() + boundsMax.GetZ()) * 0.5f };
			// カメラ姿勢込みの正確フィット(PreviewCameraFit.h。サムネイルの 3/4 ビューでも見切れない)。
			const float distance{ ComputePreviewFitDistance(
				client->Camera(), boundsMin, boundsMax, _focusDistanceScale) };
			client->FocusOn(center, distance);
			_refocusOnReady = false; // 初回フレーミングは消費済み(以降の Refresh はカメラを動かさない)
			ZEN_LOG(LogMeshPreviewController, Info,
				u8"プレビュー: メッシュ Ready → FocusOn(center=({X},{Y},{Z}) distance={Distance})",
				center.GetX(), center.GetY(), center.GetZ(), distance);
		}
	}

	void StaticMeshPreviewController::Refresh()
	{
		// 再 cook 反映 = cooked が真実に戻る。未保存データのオーバーライドは破棄する。
		_collisionOverrideActive = false;
		_overridePointsXyz.clear();
		_overrideHullPointCounts.clear();
		_overrideIndices.clear();
		_overrideHullIndexCounts.clear();
		if (_pendingMeshGuid.IsValid())
		{
			// 同じメッシュを再要求=未解決参照へ張り替え → Update のポーリングが新世代を掴む(型は現状維持)。
			// カメラは動かさない — ただし初回フレーミングがまだ済んでいない(Open 直後に cooked パス登録
			// → NotifyAssetReloaded が先着した)場合は保留中の refocus を引き継ぐ。ここで false に潰すと
			// 原点から離れたメッシュがカメラ初期位置(原点)のまま映らない。
			ShowInternal(_pendingMeshGuid, _latestRequestId + 1, /*refocus*/ _refocusOnReady, _skinned);
		}
	}

	void StaticMeshPreviewController::Hide()
	{
		// 型跨ぎの窓再利用(mesh → material/prefab)で前回の表示物を残さない片付け。
		// 保留ロードも打ち切る(_focusPending=false で Update が完了を拾わない。古い Prefetch の
		// 完了自体は無害=表示エンティティがもう無い)。
		_pendingMeshGuid = Guid{};
		_focusPending = false;
		_collisionOverrideActive = false;
		_overridePointsXyz.clear();
		_overrideHullPointCounts.clear();
		_overrideIndices.clear();
		_overrideHullIndexCounts.clear();
		if (_meshEntity == EntityHandle{})
		{
			return;
		}
		World& world{ _scene.GetWorld() };
		if (world.GetEntity(_meshEntity) != nullptr)
		{
			world.DestroyEntityImmediate(_meshEntity); // WorldObserver 経由で binder が描画側も畳む
		}
		_meshEntity = EntityHandle{};
	}

	void StaticMeshPreviewController::SetCollisionOverride(std::vector<float> pointsXyz,
		std::vector<uint32_t> hullPointCounts, std::vector<uint32_t> indices,
		std::vector<uint32_t> hullIndexCounts)
	{
		_collisionOverrideActive = true;
		_overridePointsXyz = std::move(pointsXyz);
		_overrideHullPointCounts = std::move(hullPointCounts);
		_overrideIndices = std::move(indices);
		_overrideHullIndexCounts = std::move(hullIndexCounts);
	}

	bool StaticMeshPreviewController::TryGetMeshStats(PreviewMeshStats& outStats) const
	{
		// StaticMesh 表示中のみ(SkinnedMesh の cooked は別頂点形式=対象外)。未ロード中は非表示。
		if (_skinned || _meshEntity == EntityHandle{} || !_pendingMeshGuid.IsValid())
		{
			return false;
		}
		const TResourcePtr<ResStaticMesh> mesh{ _resources.TryGet<ResStaticMesh>(
			ResourceId{ _pendingMeshGuid }, LoadPolicy::SelfOnly) };
		if (!mesh)
		{
			return false;
		}
		outStats.triangleCount = mesh->IndexCount() / 3; // cooked index は三角形リスト固定
		outStats.vertexCount = mesh->VertexCount();
		outStats.uvChannelCount = mesh->UvChannelCount();
		return true;
	}

	void StaticMeshPreviewController::DrawCollision()
	{
		if (_meshEntity == EntityHandle{} || _skinned)
		{
			return; // コリジョン表示は StaticMesh のみ(SkinnedMesh の cooked にコリジョンは無い)
		}
		World& world{ _scene.GetWorld() };

		// プレビュー中は常に強調色(凸包=緑 / complex トライメッシュ=暗緑で区別)。
		// チャネル=プレビューの RenderScene(メインビューへ線が漏れない)。
		const DebugDrawChannelScope channelScope{
			reinterpret_cast<uint64_t>(&_scene.RenderAttachment().Scene()) };
		const LinearColor hull{ 0.3f, 1.0f, 0.4f, 1.0f };
		const LinearColor trimesh{ 0.15f, 0.5f, 0.2f, 1.0f };

		// オーバーライド(Generate/Clear 直後の未保存データ)があれば cooked より優先して描く。
		if (_collisionOverrideActive)
		{
			DrawCollisionHullWires(
				Span<const float>{ _overridePointsXyz.data(), _overridePointsXyz.size() },
				Span<const uint32_t>{ _overrideHullPointCounts.data(), _overrideHullPointCounts.size() },
				Span<const uint32_t>{ _overrideIndices.data(), _overrideIndices.size() },
				Span<const uint32_t>{ _overrideHullIndexCounts.data(), _overrideHullIndexCounts.size() },
				ComputeWorldTransform(world, _meshEntity), hull);
			return;
		}

		Entity* entity{ world.GetEntity(_meshEntity) };
		const StaticMeshComponent* meshComponent{
			entity != nullptr ? entity->FindComponentByType<StaticMeshComponent>() : nullptr };
		if (meshComponent == nullptr)
		{
			return;
		}
		// コンポーネントの参照は id のみ(ShowMesh が SetResourceId で張る)で Get() は常に null。
		// 描画と同じく ResourceManager から解決する(未ロード中は何も描かない)。
		const TResourcePtr<ResStaticMesh> mesh{ _resources.TryGet<ResStaticMesh>(
			ResourceId{ meshComponent->Mesh().GetResourceId() }, LoadPolicy::SelfOnly) };
		if (!mesh)
		{
			return;
		}
		DrawStaticMeshCollision(*mesh, ComputeWorldTransform(world, _meshEntity), hull, trimesh);
	}
}
