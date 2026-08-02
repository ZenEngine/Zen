#pragma once
#include <ZnEngine/Entity/EntityId.h>
#include <ZnCore/Misc/Guid.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class IViewportClient;
	class PreviewScene;
	class ResourceManager;

	/**
	* Prefab プレビューのアセット固有コントローラ(StaticMeshPreviewController と同格)。
	* 汎用 PreviewScene(ステージ)の上に「cooked Prefab のインスタンス化+ロード完了の反映+
	* 全体 bounds への FocusOn」を載せる。
	*
	* - ResPrefab の非同期ロード → Ready フレームで SpawnPrefab(前回のインスタンスは破棄=張り替え)
	* - Prefab が参照するメッシュも非同期に解決される。各エンティティのメッシュ Ready を個別に
	*   反映(MarkChanged → binder flush)し、**全部解決 or タイムアウト**の時点で合成 bounds へ FocusOn する
	* - パス登録が Open より遅れて届く経路(エディタの非同期 cook)は Prefetch の周期リトライで拾う
	*/
	class PrefabPreviewController final
	{
	public:
		PrefabPreviewController(PreviewScene& scene, ResourceManager& resources);

		/** 表示する Prefab を差し替える(非同期ロードを起こす。requestId は呼び出し側の単調増加値)。 */
		void ShowPrefab(const Guid& prefabGuid, uint64_t requestId, bool refocus = true);

		/**
		* FocusOn の余白倍率(AABB を視錐台へ正確フィットさせた距離 × これ)。
		* 既定 1.2 = プレビュー窓の余白あり。サムネイルは寄り(1.05)を設定する。
		*/
		void SetFocusDistanceScale(const float scale) { _focusDistanceScale = scale; }

		/** 指定アセットを表示中か(再 cook 後のリロード対象判定)。 */
		[[nodiscard]] bool IsShowing(const Guid& prefabGuid) const
		{
			return _pendingPrefabGuid == prefabGuid;
		}

		/** 表示中 Prefab を再解決する(保存→再 cook 後。カメラは動かさない)。 */
		void Refresh();

		/**
		* 表示物を片付ける(spawn 済みインスタンス破棄+保留ロードの打ち切り)。
		* 窓プールの再利用で**別型**のアセット(StaticMesh/Material)を表示する前に呼ぶ。
		*/
		void Hide();

		/** 毎フレーム(描画発行前): ロード完了監視 → spawn → メッシュ解決反映 → FocusOn。 */
		void Update(IViewportClient* client);

	private:
		void DestroySpawned();

		PreviewScene& _scene;
		ResourceManager& _resources;
		std::vector<EntityId> _spawned{};      // 生成済みインスタンスの全 entity(親→子の順)
		Guid _pendingPrefabGuid{};
		uint64_t _latestRequestId{ 0 };
		bool _spawnPending{ false };           // ResPrefab のロード完了待ち
		bool _refocusOnReady{ true };
		float _focusDistanceScale{ 1.2f }; // FocusOn 距離 = AABB 正確フィット × これ(SetFocusDistanceScale)
		uint32_t _retryCountdown{ 0 };         // パス登録後着時のロード再試行(Prefetch は冪等)
		uint32_t _loadStallFrames{ 0 };        // ロード未完の連続フレーム数(しきい値で1回だけ警告)

		// spawn 後のメッシュ解決待ち(bounds が揃ってから FocusOn する)。
		bool _focusPending{ false };
		uint32_t _focusTimeoutFrames{ 0 };
	};
}
