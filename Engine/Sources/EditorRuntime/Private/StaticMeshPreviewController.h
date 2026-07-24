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
	* StaticMesh プレビューのアセット固有コントローラ。汎用 PreviewScene(ステージ)の上に
	* 「単一メッシュエンティティの張り替え+ロード完了の反映+bounds への FocusOn」だけを載せる。
	* Material プレビュー等は同じ PreviewViewportSession に別コントローラを差す(scene は共通)。
	*
	* - 表示差し替えは requestId 付き(最新以外のロード完了は無視=A→B 連打で A が勝たない)
	* - アセットパス(Guid→cooked パス)の登録は供給側の責務(エディタの RegisterAssetPath /
	*   スタンドアロンは asset.registerfile)。未登録の間は Prefetch を周期リトライする
	*/
	class StaticMeshPreviewController final
	{
	public:
		StaticMeshPreviewController(PreviewScene& scene, ResourceManager& resources);

		/** 表示する StaticMesh を差し替える(非同期ロードを起こす。requestId は呼び出し側の単調増加値)。 */
		void ShowMesh(const Guid& meshGuid, uint64_t requestId, bool refocus = true);

		/** 指定アセットを表示中か(再 cook 後のリロード対象判定)。 */
		[[nodiscard]] bool IsShowing(const Guid& meshGuid) const
		{
			return _pendingMeshGuid == meshGuid && !(_meshEntity == EntityId{});
		}

		/**
		* 表示中メッシュを再解決する(保存→再 cook 後。呼び出し側が ResourceManager::Reload 済み前提)。
		* カメラは動かさない(FocusOn しない)。
		*/
		void Refresh();

		/** 毎フレーム(描画発行前): 保留ロードの完了監視 → 再同期+FocusOn(最新 requestId のみ)。 */
		void Update(IViewportClient* client);

		/** プレビュー中メッシュの内包コリジョン(凸包/トライメッシュ)をワイヤ描画する(preview.collision)。 */
		void DrawCollision();

		/**
		* コリジョン表示オーバーライド(エディタの Generate/Clear 直後=**未保存**データの即時表示)。
		* 設定中は cooked 内包データの代わりにこちらを描く。保存→再 cook のリロード(Refresh)で
		* 破棄され cooked 表示へ戻る。空データ = 「コリジョン無し」の表示(Clear 直後)。
		* レイアウトは生成 API と同じ(ハル順連結 float3 + ハルごとの点数/インデックス数)。
		*/
		void SetCollisionOverride(std::vector<float> pointsXyz, std::vector<uint32_t> hullPointCounts,
			std::vector<uint32_t> indices, std::vector<uint32_t> hullIndexCounts);

	private:
		PreviewScene& _scene;
		ResourceManager& _resources;
		EntityId _meshEntity{};
		Guid _pendingMeshGuid{};
		uint64_t _latestRequestId{ 0 };
		bool _focusPending{ false };     // ロード完了監視中(名前は歴史的経緯。完了時の FocusOn は下のフラグ)
		bool _refocusOnReady{ true };    // 完了時にカメラをフレーミングするか(Refresh は false)
		uint32_t _retryCountdown{ 0 }; // パス登録が後着したときのロード再試行(Prefetch は冪等)

		// コリジョン表示オーバーライド(未保存の生成結果。Refresh=再 cook 反映で破棄)。
		bool _collisionOverrideActive{ false };
		std::vector<float> _overridePointsXyz{};
		std::vector<uint32_t> _overrideHullPointCounts{};
		std::vector<uint32_t> _overrideIndices{};
		std::vector<uint32_t> _overrideHullIndexCounts{};
	};
}
