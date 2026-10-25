#include "PrefabPreviewController.h"

#include <ZnRenderIntegration/PreviewScene.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>

#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/PrefabInstantiator.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/IViewportClient.h>
#include "PreviewCameraFit.h"

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnEngine/Assets/ResourceId.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResourceLoadRequest.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Vector4.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPrefabPreview, Info, All);

		// メッシュ解決待ちの上限(フレーム)。一部のメッシュが永遠に解決しなくても(参照切れ等)、
		// 解決済み分の bounds でフレーミングして先へ進む。
		constexpr uint32_t kFocusTimeoutFrames{ 180 };

		// ロード停滞の警告しきい値(フレーム ≈ 10 秒)。リトライは無言・無限なので、依存が壊れて
		// 解決しない場合に原因(どの Guid が未解決か)をログへ1回だけ出す(リトライ自体は続ける)。
		constexpr uint32_t kPrefabPreviewControllerLoadStallWarnFrames{ 600 };
	}

	PrefabPreviewController::PrefabPreviewController(PreviewScene& scene, ResourceManager& resources)
		: _scene{ scene }
		, _resources{ resources }
	{
	}

	void PrefabPreviewController::ShowPrefab(const Guid& prefabGuid, const uint64_t requestId,
		const bool refocus)
	{
		_latestRequestId = requestId;
		_pendingPrefabGuid = prefabGuid;
		_spawnPending = true;
		_refocusOnReady = refocus;
		_focusPending = false; // spawn し直すまでフレーミングは保留
		_loadStallFrames = 0;

		// ルート要求(Prefab open 境界)。参照メッシュ/マテリアルは product の Hard ImportMap を
		// fan-out が自動ロードする。完了は Update のポーリングが拾う。
		const ResourceId id{ prefabGuid };
		_resources.RequestRoots(Span<const ResourceId>{ &id, 1 });
	}

	void PrefabPreviewController::Refresh()
	{
		if (_pendingPrefabGuid.IsValid())
		{
			// 同じ Prefab を再要求 → Update のポーリングが新世代を掴んで張り替える。カメラは動かさない
			// (初回フレーミングが未消費なら引き継ぐ。Open 直後の cooked パス登録で潰さない)。
			ShowPrefab(_pendingPrefabGuid, _latestRequestId + 1, /*refocus*/ _refocusOnReady);
		}
	}

	void PrefabPreviewController::Hide()
	{
		// 型跨ぎの窓再利用(prefab → mesh/material)で前回の spawn を残さない片付け。
		DestroySpawned();
		_pendingPrefabGuid = Guid{};
		_spawnPending = false;
		_focusPending = false;
	}

	void PrefabPreviewController::DestroySpawned()
	{
		World& world{ _scene.GetWorld() };
		// 親→子の順で入っているので、親の destroy が子孫ごと畳む。無効(破棄済み)は no-op。
		if (!_spawned.empty() && world.GetEntity(_spawned.front()) != nullptr)
		{
			world.DestroyEntityImmediate(_spawned.front());
		}
		_spawned.clear();
	}

	void PrefabPreviewController::Update(IViewportClient* client)
	{
		// ── 1) ResPrefab のロード完了待ち → spawn(張り替え) ──
		if (_spawnPending)
		{
			// SelfOnly: エンティティは先に実体化する(メッシュ/マテリアルは binder が fallback→完成で吸収)。
			const TResourcePtr<ResPrefab> prefab{
				_resources.TryGet<ResPrefab>(ResourceId{ _pendingPrefabGuid }, LoadPolicy::SelfOnly) };
			if (!prefab)
			{
				// パス登録(RegisterAssetPath)後着・依存失敗の再試行は ResourceManager がイベント駆動で
				// 行う(登録時の自動再キュー+Ready 昇格の連鎖回復)。ここは解決を待つだけでよい。
				// 長時間解決しない = パス未登録 or 本体/Hard 依存(mesh→material 等)のロード失敗。
				// リトライは無言なので、原因調査の起点になる Guid を1回だけ警告する。
				if (++_loadStallFrames == kPrefabPreviewControllerLoadStallWarnFrames)
				{
					ZEN_LOG(LogPrefabPreview, Warning,
						u8"プレビュー: Prefab {GuidLow:x}-{GuidHigh:x} が解決しません(パス未登録 or "
						u8"本体/Hard 依存のロード失敗。version 不一致は再 cook 対象)。リトライは継続します",
						_pendingPrefabGuid.low, _pendingPrefabGuid.high);
				}
				return;
			}
			_spawnPending = false;
			_loadStallFrames = 0;

			DestroySpawned();
			World& world{ _scene.GetWorld() };
			PrefabSpawnResult result{ SpawnPrefab(world, _resources, *prefab, EntityHandle{}, WorldTransform{}) };
			_spawned = std::move(result.entities);
			ZEN_LOG(LogPrefabPreview, Info, u8"プレビュー: Prefab Ready → spawn(entity {Count} 件)",
				_spawned.size());
			if (_spawned.empty())
			{
				return;
			}
			// 参照メッシュ/マテリアルのロードは Prefab product の Hard ImportMap を fan-out が
			// 自動ロード済み(ルート要求は ShowPrefab の 1 回)。ここで要求を重ねない。
			_focusPending = true;
			_focusTimeoutFrames = 0;
		}

		// ── 2) メッシュ解決の反映 + 全解決(or タイムアウト)で合成 bounds へ FocusOn ──
		if (!_focusPending)
		{
			return;
		}
		World& world{ _scene.GetWorld() };
		bool allResolved{ true };
		bool anyResolved{ false };
		std::vector<Guid> unresolvedMeshes{}; // タイムアウト時の警告用(どの参照が解決しなかったか)
		Vector3f boundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f boundsMax{ 0.0f, 0.0f, 0.0f };
		for (const EntityHandle id : _spawned)
		{
			Entity* entity{ world.GetEntity(id) };
			if (entity == nullptr)
			{
				continue;
			}
			StaticMeshComponent* meshComponent{ entity->FindComponentByType<StaticMeshComponent>() };
			if (meshComponent == nullptr || !meshComponent->Mesh().GetResourceId().IsValid())
			{
				continue;
			}
			const TResourcePtr<ResStaticMesh> mesh{ _resources.TryGet<ResStaticMesh>(
				ResourceId{ meshComponent->Mesh().GetResourceId() }, LoadPolicy::SelfOnly) };
			if (!mesh)
			{
				allResolved = false;
				unresolvedMeshes.push_back(meshComponent->Mesh().GetResourceId());
				continue;
			}
			// 解決済み分を「変更」としてマークする(フレーム内 dedup は change tick が担保。
			// 同期は binder の flush=セッション/サムネイル側の UpdateAndDraw 末尾)。
			meshComponent->MarkChanged();

			// ワールド空間の包絡球で合成 AABB を広げる(回転を保守的に含む=フレーミング用途には十分)。
			const WorldTransform transform{ ComputeWorldTransform(world, id) };
			const Vector3f& localMin{ mesh->BoundsMin() };
			const Vector3f& localMax{ mesh->BoundsMax() };
			const Vector3f localCenter{
				(localMin.GetX() + localMax.GetX()) * 0.5f,
				(localMin.GetY() + localMax.GetY()) * 0.5f,
				(localMin.GetZ() + localMax.GetZ()) * 0.5f };
			const float ex{ (localMax.GetX() - localMin.GetX()) * 0.5f };
			const float ey{ (localMax.GetY() - localMin.GetY()) * 0.5f };
			const float ez{ (localMax.GetZ() - localMin.GetZ()) * 0.5f };
			const float maxScale{ (std::max)({ std::fabs(transform.scale.GetX()),
				std::fabs(transform.scale.GetY()), std::fabs(transform.scale.GetZ()) }) };
			const float radius{ std::sqrt(ex * ex + ey * ey + ez * ez) * maxScale };
			const Vector4f transformed{ transform.ToMatrix()
				* Vector4f{ localCenter.GetX(), localCenter.GetY(), localCenter.GetZ(), 1.0f } };
			const Vector3f worldCenter{ transformed.GetX(), transformed.GetY(), transformed.GetZ() };
			const Vector3f sphereMin{ worldCenter.GetX() - radius, worldCenter.GetY() - radius,
				worldCenter.GetZ() - radius };
			const Vector3f sphereMax{ worldCenter.GetX() + radius, worldCenter.GetY() + radius,
				worldCenter.GetZ() + radius };
			if (!anyResolved)
			{
				boundsMin = sphereMin;
				boundsMax = sphereMax;
				anyResolved = true;
			}
			else
			{
				boundsMin = Vector3f{ (std::min)(boundsMin.GetX(), sphereMin.GetX()),
					(std::min)(boundsMin.GetY(), sphereMin.GetY()),
					(std::min)(boundsMin.GetZ(), sphereMin.GetZ()) };
				boundsMax = Vector3f{ (std::max)(boundsMax.GetX(), sphereMax.GetX()),
					(std::max)(boundsMax.GetY(), sphereMax.GetY()),
					(std::max)(boundsMax.GetZ(), sphereMax.GetZ()) };
			}
		}

		const bool timedOut{ ++_focusTimeoutFrames >= kFocusTimeoutFrames };
		if (!allResolved && !timedOut)
		{
			return; // まだ解決待ち(解決済み分の Sync は済んでいる)
		}
		_focusPending = false;
		// タイムアウト到達 = 一部の参照が解決しなかった。無言で進むと「表示されない」の原因が
		// 追えないので、未解決の Guid を列挙する(パス未登録 or ロード失敗=再 cook 対象)。
		for (const Guid& unresolved : unresolvedMeshes)
		{
			ZEN_LOG(LogPrefabPreview, Warning,
				u8"プレビュー: 参照メッシュ {GuidLow:x}-{GuidHigh:x} が解決しませんでした"
				u8"(パス未登録 or 本体/Hard 依存のロード失敗)",
				unresolved.low, unresolved.high);
		}
		if (!anyResolved)
		{
			return; // メッシュを持たない Prefab(ライトのみ等)。フレーミングは既定カメラのまま
		}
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
			ZEN_LOG(LogPrefabPreview, Info,
				u8"プレビュー: Prefab メッシュ解決({Status}) → FocusOn(distance={Distance})",
				timedOut ? StringView{ u8"タイムアウト・部分" } : StringView{ u8"全件" }, distance);
		}
	}
}
