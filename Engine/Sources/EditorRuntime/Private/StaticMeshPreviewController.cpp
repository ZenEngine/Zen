#include "StaticMeshPreviewController.h"

#include <ZnRenderIntegration/PreviewScene.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>

#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Debug/CollisionDebugDraw.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/IViewportClient.h>

#include <ZnRenderCore/DebugDraw.h>

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>

#include <algorithm>
#include <cmath>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMeshPreviewController, Info, All);

		// ロード停滞の警告しきい値(フレーム ≈ 10 秒)。リトライは無言・無限なので、依存が壊れて
		// 解決しない場合に原因(どの Guid が未解決か)をログへ1回だけ出す(リトライ自体は続ける)。
		constexpr uint32_t kLoadStallWarnFrames{ 600 };
	}

	StaticMeshPreviewController::StaticMeshPreviewController(PreviewScene& scene, ResourceManager& resources)
		: _scene{ scene }
		, _resources{ resources }
	{
	}

	void StaticMeshPreviewController::ShowMesh(const Guid& meshGuid, const uint64_t requestId,
		const bool refocus)
	{
		_latestRequestId = requestId;
		_pendingMeshGuid = meshGuid;
		_focusPending = true;
		_refocusOnReady = refocus;
		_loadStallFrames = 0;

		World& world{ _scene.GetWorld() };
		// 単一アセットエンティティ(初回生成・以後張り替え)。
		if (_meshEntity == EntityId{})
		{
			_meshEntity = world.CreateEntity("preview-asset");
			Entity* entity{ world.GetEntity(_meshEntity) };
			entity->AddComponent(new TransformComponent());
			entity->AddComponent(new StaticMeshComponent());
		}
		Entity* entity{ world.GetEntity(_meshEntity) };
		StaticMeshComponent* meshComponent{ entity->FindComponentByType<StaticMeshComponent>() };
		TResourcePtr<ResStaticMesh> meshRef{};
		meshRef.SetAssetId(meshGuid);
		meshComponent->SetMesh(std::move(meshRef));

		// 非同期ロードを起こす(完了は Update のポーリングが拾う。パス登録は供給側の責務)。
		const AssetId id{ meshGuid };
		_resources.Prefetch(Span<const AssetId>{ &id, 1 });

		// 描画へ通知(初回=Ready、以後=再同期)。メッシュ未ロード中は binder が未解決として扱い、
		// Ready 後の再同期で実体が付く。
		world.NotifyEntityReady(_meshEntity);
	}

	void StaticMeshPreviewController::Update(IViewportClient* client)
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
			// 長時間解決しない = パス未登録 or 本体/Hard 依存(material 等)のロード失敗。
			// リトライは無言なので、原因調査の起点になる Guid を1回だけ警告する。
			if (++_loadStallFrames == kLoadStallWarnFrames)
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
			if (StaticMeshComponent* meshComponent{ entity->FindComponentByType<StaticMeshComponent>() })
			{
				meshComponent->MarkChanged();
			}
		}

		// bounds へフレーミング(orbit カメラの FocusOn。IViewportClient の既定は no-op)。
		// Refresh(再 cook 反映)ではカメラを動かさない。
		if (client != nullptr && _refocusOnReady)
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
			// AABB を視錐台へ正確にフィットさせる距離(境界球だと細長い形状で過大=小さく写る)。
			// カメラは既定姿勢(-Z を見る)なので AABB 軸=ビュー軸。縦横それぞれ half/tan(fovY/2)、
			// 奥行きは手前半分を足す。アスペクトは 1 とみなす(サムネイルは正方形・横長窓では横に余裕が出るだけ)。
			// _focusDistanceScale は正確フィットに対する余白倍率。縮退 bounds は既定距離。
			const float tanHalfFov{ std::tan(client->Camera().fovYRadians * 0.5f) };
			const float fitHalf{ (std::max)(extentX, extentY) * 0.5f };
			const float distance{ (fitHalf > 1.0e-4f && tanHalfFov > 1.0e-4f)
				? _focusDistanceScale * (fitHalf / tanHalfFov + extentZ * 0.5f)
				: 1.0f };
			client->FocusOn(center, distance);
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
			// 同じメッシュを再要求=未解決参照へ張り替え → Update のポーリングが新世代を掴む。
			ShowMesh(_pendingMeshGuid, _latestRequestId + 1, /*refocus*/ false);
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
		if (_meshEntity == EntityId{})
		{
			return;
		}
		World& world{ _scene.GetWorld() };
		if (world.GetEntity(_meshEntity) != nullptr)
		{
			world.DestroyEntity(_meshEntity); // WorldObserver 経由で binder が描画側も畳む
		}
		_meshEntity = EntityId{};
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

	void StaticMeshPreviewController::DrawCollision()
	{
		if (_meshEntity == EntityId{})
		{
			return;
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
		// コンポーネントの参照は id のみ(ShowMesh が SetAssetId で張る)で Get() は常に null。
		// 描画と同じく ResourceManager から解決する(未ロード中は何も描かない)。
		const TResourcePtr<ResStaticMesh> mesh{
			_resources.TryGet<ResStaticMesh>(AssetId{ meshComponent->Mesh().AssetId() }) };
		if (!mesh)
		{
			return;
		}
		DrawStaticMeshCollision(*mesh, ComputeWorldTransform(world, _meshEntity), hull, trimesh);
	}
}
