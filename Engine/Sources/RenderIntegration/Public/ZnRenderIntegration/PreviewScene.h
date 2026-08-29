#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <cstdint>
#include <memory>

namespace zen
{
	class RenderScene;
	class RenderSystem;
	class ResourceManager;
	class World;
	class WorldRenderAttachment;

	/**
	* アセットプレビュー用の軽量ステージ(再利用部品)。所有するのは:
	*  - 独立 World + 描画添付(WorldRenderAttachment)
	*  - 標準ライティング(devsky 相当の昼光。雲なし)
	*  - 環境の切り替え口(cooked TextureCube の SRV を受け取るだけ — ロード/GPU 化は呼び出し側)
	*
	* 持たないもの(意図的): 表示アセットの読み込み/エンティティ(= コントローラの責務。
	* StaticMeshPreviewController 等)、ウィンドウ/viewport/view mode(= セッションの責務)、
	* HDR ファイルのデコード(= PreviewEnvironmentMap。将来は EnvironmentAsset 化で置き換え)。
	* メッシュビューアが最初の乗り手で、マテリアル/プレハブプレビューやサムネイル生成も同じ部品に載せる。
	*/
	class ZNRENDERINTEGRATION_API PreviewScene final
	{
	public:
		PreviewScene(RenderSystem& renderSystem, ResourceManager& resources);
		~PreviewScene();

		PreviewScene(const PreviewScene&) = delete;
		PreviewScene& operator=(const PreviewScene&) = delete;

		[[nodiscard]] World& GetWorld() noexcept { return *_world; }
		[[nodiscard]] RenderScene& Scene() noexcept;
		[[nodiscard]] WorldRenderAttachment& RenderAttachment() noexcept { return *_render; }

		/**
		* cooked TextureCube(ResTextureCube の cube ビュー SRV)を環境ソースに設定する。
		* rhi::InvalidBindlessIndex で手続きスカイへ戻す。
		*/
		void SetEnvironmentCube(uint32_t cubeSrv);

		/** 環境キューブの向き(Y 軸回転 rad)と輝度スケール(SkyLight へ転送。変更時に IBL 焼き直し)。 */
		void SetEnvironmentTransform(float yawRadians, float intensity);

		/** 毎フレーム(描画発行後): 描画添付の retire 前進(メイン World の EndFrame と同じ契約)。 */
		void EndFrame();

	private:
		std::unique_ptr<World> _world;
		WorldRenderAttachment* _render{ nullptr }; // World 添付(所有は World のサブシステムコレクション)
	};
}
