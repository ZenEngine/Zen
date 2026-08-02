#pragma once
#include <ZnEngine/Entity/EntityId.h>
#include <ZnCore/Misc/Guid.h>
#include <cstdint>

namespace zen
{
	class IViewportClient;
	class PreviewScene;
	class ResourceManager;

	/**
	* Material プレビューのアセット固有コントローラ(StaticMeshPreviewController と同格)。
	* 汎用 PreviewScene(ステージ)の上に「プレビュー球 + OverrideMaterials[0] = 対象マテリアル」を載せる。
	*
	* プレビュー球はエディタ資産に依存しない**手続き生成**: 初回に UV 球を組んで
	* Saved/Preview/preview_sphere.znasset へ書き出し、固定 Guid で RegisterAssetPath する
	* (以後の表示・別セッションはその cooked を通常経路でロードする=特例パスを作らない)。
	*/
	class MaterialPreviewController final
	{
	public:
		MaterialPreviewController(PreviewScene& scene, ResourceManager& resources);

		/** 表示するマテリアルを差し替える(非同期ロードを起こす。requestId は呼び出し側の単調増加値)。 */
		void ShowMaterial(const Guid& materialGuid, uint64_t requestId, bool refocus = true);

		/**
		* FocusOn の距離(半径 0.5 のプレビュー球に対する絶対値。60° FOV の球接触フィット = 1.0)。
		* 既定 1.6 = プレビュー窓の余白あり。サムネイルは寄り(1.15)を設定する。
		*/
		void SetFocusDistance(const float distance) { _focusDistance = distance; }

		/** 指定アセットを表示中か(再 cook 後のリロード対象判定)。 */
		[[nodiscard]] bool IsShowing(const Guid& materialGuid) const
		{
			return _pendingMaterialGuid == materialGuid;
		}

		/**
		* 表示中マテリアルを再解決する(保存→再 cook 後。呼び出し側が ResourceManager::Reload 済み前提)。
		* カメラは動かさない(FocusOn しない)。
		*/
		void Refresh();

		/** 毎フレーム(描画発行前): ロード完了監視 → 球へ再バインド → FocusOn。 */
		void Update(IViewportClient* client);

		/**
		* 表示物を片付ける(プレビュー球エンティティ破棄+保留バインドの打ち切り)。
		* 窓プールの再利用で**別型**のアセット(StaticMesh/Prefab)を表示する前に呼ぶ
		* — 前回の球が残って対象メッシュと重なって映るのを防ぐ。球アセット(cooked)の登録は
		* プロセス内で共有のまま(_sphereReady は落とさない=次回 ShowMaterial は再生成なし)。
		*/
		void Hide();

	private:
		/** プレビュー球を一度だけ生成・登録し、その Guid を返す(失敗は無効 Guid)。 */
		[[nodiscard]] Guid EnsureSphere();

		PreviewScene& _scene;
		ResourceManager& _resources;
		EntityId _sphereEntity{};
		Guid _pendingMaterialGuid{};
		float _focusDistance{ 1.6f }; // FocusOn 距離(SetFocusDistance。球接触フィット=1.0)
		bool _refocusOnReady{ true }; // 完了時にカメラをフレーミングするか(Refresh は false)
		uint64_t _latestRequestId{ 0 };
		uint32_t _retryCountdown{ 0 };
		bool _bindPending{ false };
		bool _sphereReady{ false };
		Guid _sphereGuid{};
	};
}
