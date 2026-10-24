#include "EffectPreviewController.h"
#include "PreviewCameraFit.h"

#include <ZnRenderIntegration/PreviewScene.h>
#include <ZnRenderer/EffectFeature.h>
#include <ZnRenderer/RenderScene.h>

#include <ZnMeshCook/RenderMesh.h> // RenderMeshData / BuildMeshlets / WriteMeshAssetFile
#include <ZnMeshCook/MeshCook.products.generated.h> // ProductTraits<MeshProduct>(生成物の版判定)
#include <ZnAsset/AssetFile.h> // ReadAssetFileHeader

#include <ZnEngine/Assets/ResEffect.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/EffectComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/IViewportClient.h>

#include <ZnFileSystem/IFileProvider.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Math/MathUtility.h> // Math::DegreesToRadians
#include <ZnCore/Misc/Paths.h>

#include <ZnCore/Math/Quaternion.h>

#include <algorithm>
#include <cmath>
#include <optional>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEffectPreview, Info, All);

		// 床の固定 identity(手続き生成資産。プレビュー球と同じ扱い)。
		constexpr Guid kPreviewFloorGuid{ 0x5A656E5072657646ull, 0x6C6F6F7230303031ull };
		constexpr float kFloorHalfSize{ 20.0f };      // 40m 四方
		constexpr float kFloorUvPerMeter{ 0.125f };   // fallback のチェッカー(1 UV に 8 マス)の 1 マス = 1m
		constexpr float kStatsInterval{ 0.25f };      // 指標の送信間隔(秒)
		constexpr float kLoopEmptySeconds{ 1.0f };    // loop: 粒が全部消えてからこの秒数で流し直す
		constexpr float kMoveRadius{ 1.5f };          // move: 発生源の円の半径(m)
		constexpr float kMoveRadiansPerSecond{ 1.5707963f }; // move: 90°/秒
		constexpr float kRefitSeconds{ 1.0f };        // 実測の広がりへ寄せ直す時刻

		/** y=0 の正方形(上向き。2 三角形)。 */
		RenderMeshData BuildFloorMesh()
		{
			RenderMeshData mesh{};
			const float h{ kFloorHalfSize };
			const float corners[4][2]{ { -h, -h }, { -h, h }, { h, h }, { h, -h } };
			for (const auto& c : corners)
			{
				StaticMeshVertex vertex{};
				vertex.position[0] = c[0];
				vertex.position[1] = 0.0f;
				vertex.position[2] = c[1];
				vertex.normal[1] = 1.0f;
				vertex.uv[0] = c[0] * kFloorUvPerMeter;
				vertex.uv[1] = c[1] * kFloorUvPerMeter;
				vertex.tangent[0] = 1.0f;
				vertex.tangent[3] = 1.0f;
				mesh.vertices.push_back(vertex);
			}
			// 表 = (e1 × e2) が +Y(プレビュー球と同じ向きの規約)。
			mesh.indices = { 0, 1, 2, 0, 2, 3 };
			mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = 6, .materialSlot = 0 });
			mesh.boundsMin = Vector3f{ -h, 0.0f, -h };
			mesh.boundsMax = Vector3f{ h, 0.0f, h };
			return mesh;
		}

		bool IsFloorFileCurrent(const Path& path)
		{
			if (!IFileProvider::GetPhysicalProvider().FileExists(path.c_str()))
			{
				return false;
			}
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
			return header.has_value()
				&& header->assetTypeId == ResStaticMesh::kTypeId
				&& header->schemaVersion == ProductTraits<MeshProduct>::kVersion;
		}

		[[nodiscard]] bool Outside(const Vector3f& min, const Vector3f& max, const Vector3f& boundsMin, const Vector3f& boundsMax)
		{
			return min.GetX() < boundsMin.GetX() || min.GetY() < boundsMin.GetY() || min.GetZ() < boundsMin.GetZ()
				|| max.GetX() > boundsMax.GetX() || max.GetY() > boundsMax.GetY() || max.GetZ() > boundsMax.GetZ();
		}
	}

	EffectPreviewController::EffectPreviewController(PreviewScene& scene, ResourceManager& resources)
		: _scene{ scene }
		, _resources{ resources }
	{
	}

	void EffectPreviewController::ShowEffect(const Guid& effectGuid, const uint64_t requestId)
	{
		_latestRequestId = requestId;
		_effectGuid = effectGuid;
		_refocusOnReady = true;
		_refitPending = true;
		_restarts = 0;
		SpawnEffect();
		UpdateFloor();
		_scene.Scene().GetEffectFeature().SetStatsEnabled(true);
	}

	void EffectPreviewController::Refresh()
	{
		if (_effectGuid.IsValid())
		{
			SpawnEffect(); // 再 cook の結果を最初から見る(カメラは動かさない = _refocusOnReady はそのまま)
		}
	}

	void EffectPreviewController::SetState(const EffectPreviewState& state)
	{
		_loop = state.loop;
		if (_move != state.move)
		{
			_move = state.move;
			_moveAngle = 0.0f;
			UpdateMotion(0.0f); // 止めたら原点へ戻す
		}
		if (_floor != state.floor)
		{
			_floor = state.floor;
			UpdateFloor();
		}
		if (state.restartSeq != _restartSeq)
		{
			_restartSeq = state.restartSeq;
			if (_effectGuid.IsValid())
			{
				SpawnEffect();
			}
		}
		_paused = state.paused;
		_scene.Scene().GetEffectFeature().SetSimulationPaused(_paused);
		_scene.Scene().GetEffectFeature().SetHiddenParts(Span<const uint8_t>{ state.hiddenParts.data(), state.hiddenParts.size() });
		if (state.snapshotSeq != _snapshotSeq)
		{
			_snapshotSeq = state.snapshotSeq;
			_snapshotWanted = state.snapshotSeq;
			_scene.Scene().GetEffectFeature().RequestSnapshot();
		}
	}

	void EffectPreviewController::SpawnEffect()
	{
		DestroyEffect();
		World& world{ _scene.GetWorld() };
		_effectEntity = world.CreateEntity("preview-effect");
		Entity* entity{ world.GetEntity(_effectEntity) };
		entity->AddComponent(new TransformComponent());
		entity->AddComponent(new EffectComponent());
		TResourcePtr<ResEffect> effect{};
		effect.SetResourceId(ResourceId{ _effectGuid });
		entity->FindComponentByType<EffectComponent>()->SetEffect(effect);
		const ResourceId id{ _effectGuid };
		_resources.RequestRoots(Span<const ResourceId>{ &id, 1 });
		world.NotifyEntityReady(_effectEntity);
		_moveAngle = 0.0f;
		UpdateMotion(0.0f);

		_ready = false;
		_time = 0.0f;
		_sinceEmpty = 0.0f;
		_sawParticles = false;
		_lastStep = UINT32_MAX;
		_windowSeconds = 0.0f;
		_windowSpawned.clear();
		_maxAlive.clear();
		_windowChannels.clear();
		_hasLatest = false;
		++_restarts;
	}

	void EffectPreviewController::DestroyEffect()
	{
		if (_effectEntity == EntityHandle{})
		{
			return;
		}
		World& world{ _scene.GetWorld() };
		if (world.GetEntity(_effectEntity) != nullptr)
		{
			world.DestroyEntityImmediate(_effectEntity); // binder が GPU 実体を返す
		}
		_effectEntity = EntityHandle{};
	}

	Guid EffectPreviewController::EnsureFloor()
	{
		if (_floorReady)
		{
			return _floorGuid;
		}
		const Path directory{ PathOps::Combine(Paths::ProjectSavedDirectory(), u8"Preview") };
		const Path path{ PathOps::Combine(directory, u8"preview_floor.znasset") };
		if (!IsFloorFileCurrent(path))
		{
			IFileProvider::GetPhysicalProvider().MakeDirectoryTree(directory);
			RenderMeshData floor{ BuildFloorMesh() };
			BuildMeshlets(floor);
			if (!WriteMeshAssetFile(path.c_str(), kPreviewFloorGuid, floor))
			{
				ZEN_LOG(LogEffectPreview, Error, u8"プレビューの床の書き出しに失敗: {Path}", StringView{ path.c_str() });
				return Guid{};
			}
		}
		_resources.RegisterAssetPath(ResourceId{ kPreviewFloorGuid }, std::u8string{ path.c_str() });
		_floorGuid = kPreviewFloorGuid;
		_floorReady = true;
		return _floorGuid;
	}

	void EffectPreviewController::UpdateFloor()
	{
		World& world{ _scene.GetWorld() };
		const bool want{ _floor && _effectGuid.IsValid() };
		if (!want)
		{
			if (_floorEntity != EntityHandle{} && world.GetEntity(_floorEntity) != nullptr)
			{
				world.DestroyEntityImmediate(_floorEntity);
			}
			_floorEntity = EntityHandle{};
			return;
		}
		if (_floorEntity != EntityHandle{} && world.GetEntity(_floorEntity) != nullptr)
		{
			return;
		}
		const Guid floorGuid{ EnsureFloor() };
		if (!floorGuid.IsValid())
		{
			return;
		}
		_floorEntity = world.CreateEntity("preview-effect-floor");
		Entity* entity{ world.GetEntity(_floorEntity) };
		entity->AddComponent(new TransformComponent());
		entity->AddComponent(new StaticMeshComponent());
		TResourcePtr<ResStaticMesh> mesh{};
		mesh.SetResourceId(ResourceId{ floorGuid });
		entity->FindComponentByType<StaticMeshComponent>()->SetMesh(std::move(mesh));
		const ResourceId id{ floorGuid };
		_resources.RequestRoots(Span<const ResourceId>{ &id, 1 });
		world.NotifyEntityReady(_floorEntity);
	}

	void EffectPreviewController::Hide()
	{
		DestroyEffect();
		_effectGuid = Guid{};
		UpdateFloor(); // _effectGuid 無効 = 床も片付ける
		_hasLatest = false;
		_statsPending = false;
		_snapshotWanted = 0;
		_snapshotPending = false;
		_paused = false;
		_scene.Scene().GetEffectFeature().SetStatsEnabled(false);
		_scene.Scene().GetEffectFeature().SetSimulationPaused(false); // 窓プールの再利用で別型を表示する(このシーンの feature は共有)
		_scene.Scene().GetEffectFeature().SetHiddenParts(Span<const uint8_t>{});
	}

	void EffectPreviewController::Update(IViewportClient* client, const float deltaSeconds)
	{
		if (!_effectGuid.IsValid() || _effectEntity == EntityHandle{})
		{
			return;
		}
		if (!_ready)
		{
			const TResourcePtr<ResEffect> effect{ _resources.TryGet<ResEffect>(ResourceId{ _effectGuid }) };
			if (!effect || !effect->IsLoaded())
			{
				return; // ロード待ち(再試行は ResourceManager がイベント駆動で行う)
			}
			_ready = true;
			if (client != nullptr && _refocusOnReady)
			{
				// 斜め上から見下ろす(サムネイルと同じ 3/4 ビュー。床と粒の広がりが読める)。bounds は保守的な
				// 最大範囲なので、ぴったりより少し寄せる。
				Vector3f position{};
				float yaw{ 0.0f };
				float pitch{ 0.0f };
				float fovY{ 0.0f };
				(void)client->GetCameraPose(position, yaw, pitch, fovY);
				client->SetCameraPose(position, Math::DegreesToRadians(-30.0f), Math::DegreesToRadians(-20.0f), fovY);
				const Vector3f min{ effect->BoundsMin() };
				const Vector3f max{ effect->BoundsMax() };
				const Vector3f center{ (min + max) * 0.5f };
				client->FocusOn(center, ComputePreviewFitDistance(client->Camera(), min, max, 0.8f));
				_refocusOnReady = false;
			}
			ZEN_LOG(LogEffectPreview, Info, u8"Effect プレビュー Ready({GuidLow})", _effectGuid.low);
		}
		if (!_paused)
		{
			UpdateMotion(deltaSeconds); // 止めている間は発生源も止める(再開したら続きから)
		}
		CollectStats(_paused ? 0.0f : deltaSeconds); // 止めている間は時刻も loop の待ちも進めない
		CollectSnapshot();
		if (_refitPending && _time >= kRefitSeconds)
		{
			_refitPending = false;
			RefitCamera(client);
		}
	}

	void EffectPreviewController::UpdateMotion(const float deltaSeconds)
	{
		if (_effectEntity == EntityHandle{})
		{
			return;
		}
		Entity* entity{ _scene.GetWorld().GetEntity(_effectEntity) };
		TransformComponent* transform{ entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
		if (transform == nullptr)
		{
			return;
		}
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		if (_move)
		{
			_moveAngle += deltaSeconds * kMoveRadiansPerSecond;
			position = Vector3f{ std::cos(_moveAngle) * kMoveRadius, 0.0f, std::sin(_moveAngle) * kMoveRadius };
		}
		else if (deltaSeconds > 0.0f)
		{
			return; // 止まっている間は毎フレーム書かない
		}
		transform->SetLocalTransform(position, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
	}

	void EffectPreviewController::RefitCamera(IViewportClient* client)
	{
		// 資産の bounds は保守的な最大範囲で、実際の粒はずっと小さいことが多い(火花 0.06m など)。
		// 開いて 1 秒の実測の広がりへ寄せ直す(以降はユーザーのカメラ操作を尊重して動かさない)。
		if (client == nullptr || !_hasLatest)
		{
			return;
		}
		bool any{ false };
		Vector3f min{};
		Vector3f max{};
		for (const EffectPreviewStatsInfo::Part& p : _latest.parts)
		{
			if (!p.hasBounds || p.alive == 0)
			{
				continue;
			}
			min = any ? Vector3f{ (std::min)(min.GetX(), p.boundsMin.GetX()), (std::min)(min.GetY(), p.boundsMin.GetY()),
				(std::min)(min.GetZ(), p.boundsMin.GetZ()) } : p.boundsMin;
			max = any ? Vector3f{ (std::max)(max.GetX(), p.boundsMax.GetX()), (std::max)(max.GetY(), p.boundsMax.GetY()),
				(std::max)(max.GetZ(), p.boundsMax.GetZ()) } : p.boundsMax;
			any = true;
		}
		if (!any)
		{
			return;
		}
		if (_move)
		{
			// 発生源が回る円も入れる(1 秒では円を一周していない)。
			min = Vector3f{ (std::min)(min.GetX(), -kMoveRadius), min.GetY(), (std::min)(min.GetZ(), -kMoveRadius) };
			max = Vector3f{ (std::max)(max.GetX(), kMoveRadius), max.GetY(), (std::max)(max.GetZ(), kMoveRadius) };
		}
		// 小さすぎる広がりは 1m 角まで広げる(1 粒だけ・点に寄りすぎない)。
		const Vector3f center{ (min + max) * 0.5f };
		const Vector3f half{ Vector3f{ (std::max)((max.GetX() - min.GetX()) * 0.5f, 0.5f),
			(std::max)((max.GetY() - min.GetY()) * 0.5f, 0.5f), (std::max)((max.GetZ() - min.GetZ()) * 0.5f, 0.5f) } };
		client->FocusOn(center, ComputePreviewFitDistance(client->Camera(), center - half, center + half, 1.3f));
	}

	void EffectPreviewController::CollectStats(const float deltaSeconds)
	{
		_time += deltaSeconds;
		_windowSeconds += deltaSeconds;

		std::vector<EffectStats> all{};
		_scene.Scene().GetEffectFeature().CollectStats(all);
		// プレビューの World には Effect が 1 つだけ(流し直しの直後は古い実体の最後の統計が混ざり得るので、
		// 流し直してから最初に来た instance に揃える必要は無い: 古い実体は Destroy で feature から消えている)。
		const EffectStats* newest{ nullptr };
		for (const EffectStats& s : all)
		{
			if (newest == nullptr || s.step > newest->step)
			{
				newest = &s;
			}
		}

		const TResourcePtr<ResEffect> effect{ _resources.TryGet<ResEffect>(ResourceId{ _effectGuid }) };
		if (newest != nullptr && newest->step != _lastStep)
		{
			_lastStep = newest->step;
			const size_t partCount{ newest->parts.size() };
			_windowSpawned.resize(partCount, 0);
			_maxAlive.resize(partCount, 0);
			_windowChannels.resize(newest->channels.size());
			uint32_t totalAlive{ 0 };
			_latest.parts.resize(partCount);
			for (size_t i = 0; i < partCount; ++i)
			{
				const EffectPartStats& p{ newest->parts[i] };
				_windowSpawned[i] += p.spawned;
				_maxAlive[i] = (std::max)(_maxAlive[i], p.alive);
				totalAlive += p.alive;
				EffectPreviewStatsInfo::Part& out{ _latest.parts[i] };
				out.capacity = p.capacity;
				out.alive = p.alive;
				out.nanCount = p.nanCount;
				out.maxAlive = _maxAlive[i];
				out.hasBounds = p.hasBounds;
				out.boundsMin = p.boundsMin;
				out.boundsMax = p.boundsMax;
				out.outOfBounds = p.hasBounds && effect
					&& Outside(p.boundsMin, p.boundsMax, effect->BoundsMin(), effect->BoundsMax());
			}
			for (size_t i = 0; i < newest->channels.size(); ++i)
			{
				_windowChannels[i].written += newest->channels[i].written;
				_windowChannels[i].overflow += newest->channels[i].overflow;
				_windowChannels[i].droppedByGeneration += newest->channels[i].droppedByGeneration;
			}
			_hasLatest = true;

			if (totalAlive > 0)
			{
				_sawParticles = true;
				_sinceEmpty = 0.0f;
			}
		}

		// loop: 一度でも粒が出て、全部消えてから kLoopEmptySeconds たったら流し直す(一度きりの burst を見続ける)。
		if (_hasLatest && _sawParticles)
		{
			uint32_t totalAlive{ 0 };
			for (const EffectPreviewStatsInfo::Part& p : _latest.parts)
			{
				totalAlive += p.alive;
			}
			if (totalAlive == 0)
			{
				_sinceEmpty += deltaSeconds;
				if (_loop && _sinceEmpty >= kLoopEmptySeconds)
				{
					SpawnEffect(); // 流し直した回数も数える
					return;
				}
			}
		}

		if (_windowSeconds >= kStatsInterval && _hasLatest)
		{
			const float seconds{ _windowSeconds };
			for (size_t i = 0; i < _latest.parts.size() && i < _windowSpawned.size(); ++i)
			{
				_latest.parts[i].spawnedPerSecond = static_cast<uint32_t>(static_cast<float>(_windowSpawned[i]) / seconds + 0.5f);
				_windowSpawned[i] = 0;
			}
			_latest.channels = _windowChannels;
			for (EffectPreviewStatsInfo::Channel& c : _windowChannels)
			{
				c = {};
			}
			_latest.time = _time;
			_latest.restarts = _restarts > 0 ? _restarts - 1 : 0; // 最初の表示は流し直しに数えない
			_windowSeconds = 0.0f;
			_statsPending = true;
		}
	}

	void EffectPreviewController::CollectSnapshot()
	{
		std::vector<EffectSnapshot> all{};
		_scene.Scene().GetEffectFeature().TakeSnapshots(all);
		if (all.empty() || _snapshotWanted == 0)
		{
			return;
		}
		// プレビューの World には Effect が 1 つだけ。流し直しの直後に古い実体の分が混ざっても、新しい実体(serial が大きい)を採る。
		EffectSnapshot* newest{ nullptr };
		for (EffectSnapshot& s : all)
		{
			if (newest == nullptr || s.instance > newest->instance)
			{
				newest = &s;
			}
		}
		_snapshot.snapshotSeq = _snapshotWanted;
		_snapshot.snapshot = std::move(*newest);
		_snapshotWanted = 0;
		_snapshotPending = true;
	}

	bool EffectPreviewController::ConsumeSnapshot(EffectPreviewSnapshotInfo& out)
	{
		if (!_snapshotPending)
		{
			return false;
		}
		_snapshotPending = false;
		out = std::move(_snapshot);
		_snapshot = {};
		return true;
	}

	bool EffectPreviewController::ConsumeStats(EffectPreviewStatsInfo& out)
	{
		if (!_statsPending)
		{
			return false;
		}
		_statsPending = false;
		out = _latest;
		return true;
	}
}
