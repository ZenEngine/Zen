#pragma once
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnCore/Misc/Guid.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class IViewportClient;
	class PreviewScene;
	class ResourceManager;

	/** プレビュー中メッシュの統計(ビューポート左上の S2H オーバーレイ表示用)。 */
	struct PreviewMeshStats final
	{
		uint32_t triangleCount{ 0 };
		uint32_t vertexCount{ 0 };
		uint32_t uvChannelCount{ 0 };
	};

	/**
	* StaticMesh プレビューのアセット固有コントローラ。汎用 PreviewScene(ステージ)の上に
	* 「単一メッシュエンティティの張り替え+ロード完了の反映+bounds への FocusOn」だけを載せる。
	* Material プレビュー等は同じ PreviewViewportSession に別コントローラを差す(scene は共通)。
	*
	* - 表示差し替えは requestId 付き(最新以外のロード完了は無視=A→B 連打で A が勝たない)
	* - アセットパス(Guid→cooked パス)の登録は供給側の責務(エディタの RegisterAssetPath /
	*   スタンドアロンは asset.registerfile)。後着・失敗の再試行は ResourceManager がイベント駆動で行う
	*   (Show でルート要求を 1 回発行し、以降は解決を待つだけ)
	*/
	class StaticMeshPreviewController final
	{
	public:
		StaticMeshPreviewController(PreviewScene& scene, ResourceManager& resources);

		/** 表示する StaticMesh を差し替える(非同期ロードを起こす。requestId は呼び出し側の単調増加値)。 */
		void ShowMesh(const Guid& meshGuid, uint64_t requestId, bool refocus = true);

		/**
		* 表示する SkinnedMesh を差し替える(バインドポーズ表示。AnimationComponent は付けない)。
		* エンティティの部品(StaticMesh/SkinnedMeshComponent)は型に合わせて作り直される。
		*/
		void ShowSkinnedMesh(const Guid& meshGuid, uint64_t requestId, bool refocus = true);

		/**
		* FocusOn の余白倍率(AABB を視錐台へ正確フィットさせた距離 × これ)。
		* 既定 1.2 = プレビュー窓の余白あり。サムネイルは寄り(1.05)を設定する。
		*/
		void SetFocusDistanceScale(const float scale) { _focusDistanceScale = scale; }

		/** 指定アセットを表示中か(再 cook 後のリロード対象判定)。 */
		[[nodiscard]] bool IsShowing(const Guid& meshGuid) const
		{
			return _pendingMeshGuid == meshGuid && !(_meshEntity == EntityHandle{});
		}

		/** 表示中メッシュのエンティティ(非表示は無効 id)。アニメプレビューのポーズ供給の宛先照合用。 */
		[[nodiscard]] EntityHandle ShownEntity() const { return _meshEntity; }

		/**
		* 表示中メッシュを再解決する(保存→再 cook 後。呼び出し側が ResourceManager::Reload 済み前提)。
		* カメラは動かさない(FocusOn しない)。
		*/
		void Refresh();

		/**
		* 表示物を片付ける(メッシュエンティティ破棄+保留ロード/コリジョンオーバーライドの破棄)。
		* 窓プールの再利用で**別型**のアセット(Material 球/Prefab)を表示する前に呼ぶ
		* — 前回のメッシュが残って「開いているもの以外」が映るのを防ぐ。
		*/
		void Hide();

		/** 毎フレーム(描画発行前): 保留ロードの完了監視 → 再同期+FocusOn(最新 requestId のみ)。 */
		void Update(IViewportClient* client);

		/** プレビュー中メッシュの内包コリジョン(凸包/トライメッシュ)をワイヤ描画する(preview.collision)。 */
		void DrawCollision();

		/**
		* 表示中 StaticMesh の統計を返す(未解決/非表示/Skinned 表示中は false)。
		* セッションが毎フレーム per-view 設定(RenderViewSettings)へ写す。
		*/
		[[nodiscard]] bool TryGetMeshStats(PreviewMeshStats& outStats) const;

		/**
		* コリジョン表示オーバーライド(エディタの Generate/Clear 直後=**未保存**データの即時表示)。
		* 設定中は cooked 内包データの代わりにこちらを描く。保存→再 cook のリロード(Refresh)で
		* 破棄され cooked 表示へ戻る。空データ = 「コリジョン無し」の表示(Clear 直後)。
		* レイアウトは生成 API と同じ(ハル順連結 float3 + ハルごとの点数/インデックス数)。
		*/
		void SetCollisionOverride(std::vector<float> pointsXyz, std::vector<uint32_t> hullPointCounts,
			std::vector<uint32_t> indices, std::vector<uint32_t> hullIndexCounts);

	private:
		void ShowInternal(const Guid& meshGuid, uint64_t requestId, bool refocus, bool skinned);

		PreviewScene& _scene;
		ResourceManager& _resources;
		EntityHandle _meshEntity{};
		bool _skinned{ false }; // 現在の表示エンティティが SkinnedMeshComponent か
		Guid _pendingMeshGuid{};
		uint64_t _latestRequestId{ 0 };
		bool _focusPending{ false };     // ロード完了監視中(名前は歴史的経緯。完了時の FocusOn は下のフラグ)
		bool _refocusOnReady{ true };    // 完了時にカメラをフレーミングするか(Refresh は false)
		float _focusDistanceScale{ 1.2f }; // FocusOn 距離 = AABB 正確フィット × これ(SetFocusDistanceScale)
		uint32_t _loadStallFrames{ 0 }; // ロード未完の連続フレーム数(しきい値で1回だけ警告)

		// コリジョン表示オーバーライド(未保存の生成結果。Refresh=再 cook 反映で破棄)。
		bool _collisionOverrideActive{ false };
		std::vector<float> _overridePointsXyz{};
		std::vector<uint32_t> _overrideHullPointCounts{};
		std::vector<uint32_t> _overrideIndices{};
		std::vector<uint32_t> _overrideHullIndexCounts{};
	};
}
