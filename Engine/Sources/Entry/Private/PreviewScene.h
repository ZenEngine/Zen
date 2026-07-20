#pragma once
#include <ZnEngine/Entity/EntityId.h>
#include <ZnCore/Misc/Guid.h>
#include <cstdint>
#include <memory>

namespace zen
{
	class IViewportClient;
	class RenderScene;
	class RenderSystem;
	class ResourceManager;
	class World;
	class WorldRenderAttachment;

	/**
	* アセットプレビュー用の軽量ステージ(UE の FPreviewScene 相当の再利用部品)。
	* 「独立 World+描画添付+標準ライティング+単一アセットエンティティの張り替え口」を 1 個に束ねる。
	* メッシュビューアが最初の乗り手で、将来のマテリアル/プレハブプレビューやサムネイル生成
	* (オフスクリーン+readback)も同じ部品に載せる想定。
	*
	* - 表示物の差し替えは requestId 付き(最新以外のロード完了は無視=A→B 連打で A が勝たない)
	* - アセットパス(Guid→cooked パス)の登録は供給側の責務(エディタが SceneSync の
	*   RegisterAssetPath を先に送る。スタンドアロンは ResourceManager::RegisterAssetFile)
	* - 破棄は ordered detach(描画添付 → World。RenderSystem より先に破棄すること)
	*/
	class PreviewScene final
	{
	public:
		PreviewScene(RenderSystem& renderSystem, ResourceManager& resources);
		~PreviewScene();

		PreviewScene(const PreviewScene&) = delete;
		PreviewScene& operator=(const PreviewScene&) = delete;

		[[nodiscard]] World& GetWorld() noexcept { return *_world; }
		[[nodiscard]] RenderScene& Scene() noexcept;

		/**
		* 表示する StaticMesh を差し替える(非同期ロードを起こし、Ready になったフレームで
		* 描画へ再同期+カメラ FocusOn)。requestId は呼び出し側の単調増加値 — 最新以外の完了は破棄。
		*/
		void SetStaticMesh(const Guid& meshGuid, uint64_t requestId);

		/** 毎フレーム(描画発行前): 保留ロードの完了監視 → 再同期+FocusOn(最新 requestId のみ)。 */
		void Update(IViewportClient* client);

		/** 毎フレーム(描画発行後): 描画添付の retire 前進(メイン World の EndFrame と同じ契約)。 */
		void EndFrame();

	private:
		std::unique_ptr<World> _world;
		ResourceManager& _resources;
		WorldRenderAttachment* _render{ nullptr }; // World 添付(所有は World。dtor で detach)
		EntityId _meshEntity{};
		Guid _pendingMeshGuid{};
		uint64_t _latestRequestId{ 0 };
		bool _focusPending{ false };
		uint32_t _retryCountdown{ 0 }; // パス登録が後着したときのロード再試行(Prefetch は冪等)
	};
}
