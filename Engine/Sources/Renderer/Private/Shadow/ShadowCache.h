#pragma once
#include "ShadowClipmap.h"
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuSceneArray.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class MaterialCollectionBuffer;
	class MaterialSystem;
	class MeshletScene;
	class RenderGraph;

	/**
	* 太陽の影のキャッシュの CPU 側(Docs/Design/ShadowCache.md §4): 静的 / 動的の分類、汚れたタイルの決定、層ビットの
	* アップロード、段ごとの永続キャッシュ(R32_Float・トーラス)。パイプライン(= 1 viewport)ごとに 1 つ
	* (CascadedShadowRenderer が持つ)。
	*
	* 分類(§4.1。宣言は無いので観測した状態で決める):
	*  - 形が毎フレーム変わりうるもの(スキン・植生の風・頂点の差し替え・GPU 直書き範囲・Time を読む Masked)= 常に動的。
	*  - 追加されたもの = すぐ静的(境界を汚す)。transform / メッシュが変わったもの = 動的(静的だったなら変わる前の境界を汚す)。
	*    settleFrames 動かなければ静的へ戻す(今の境界を汚す)。境界が同じままの変化(マテリアルの結線など)= 静的のまま境界を汚す。
	*  - 解放 = 静的だったなら境界を汚す。
	* 汚す契機は他に: メッシュのページ常駐の変化(そのメッシュの静的なインスタンス)、テクスチャの常駐 mip・コレクションの値・
	* マテリアルのパラメータブロックの変化(Masked の静的なインスタンス)、窓のスクロール(入ってきたタイル)、全段を捨てる事象
	* (太陽・深度の範囲・設定・形を変える CVar・シーンの差し替え・フレームの飛び・r.Shadow.Cache.Invalidate)。
	*/
	class ZNRENDERER_API ShadowClipmapCache final
	{
	public:
		explicit ShadowClipmapCache(rhi::Device& device);
		~ShadowClipmapCache();
		ShadowClipmapCache(const ShadowClipmapCache&) = delete;
		ShadowClipmapCache& operator=(const ShadowClipmapCache&) = delete;

		struct FrameInputs final
		{
			const MeshletScene* scene{ nullptr };               // null = メッシュレット無し(キャッシュしない = 毎フレーム全部)
			const MaterialSystem* materials{ nullptr };         // null 可(パラメータブロックの版を見ない)
			const MaterialCollectionBuffer* collections{ nullptr }; // null 可
			Vector3f cameraPosition{};
			Vector3f lightDirection{ 0.0f, -1.0f, 0.0f };
			ShadowClipmapSettings settings{};
			uint64_t frameIndex{ 0 };       // デバイスのフレーム番号(飛んだら全段を捨てる)
			uint64_t shapeHash{ 0 };        // 描く形を変える設定(LOD のしきい値・寄与カリング・バイアスなど)。変わったら全段を捨てる
			bool cacheEnabled{ true };      // false = クリップマップだけ(毎フレーム全部描く。r.Shadow.Cache 1)
			bool forceRebuild{ false };     // 毎フレーム全タイルを汚す(同値の比較用。r.Shadow.Cache.ForceRebuild)
			uint32_t invalidateCounter{ 0 }; // 値が変わったフレームに全段を捨てる(r.Shadow.Cache.Invalidate)
			uint32_t settleFrames{ 60 };     // 動いた物を静的へ戻すまでのフレーム数
		};

		/** フレームの計画。useCache = false なら汚れビットは全部立つ(層で分けずに全部描く)。 */
		struct FramePlan final
		{
			ShadowClipmapLayout layout{};
			ShadowClipmapTileMask dirty[kShadowClipmapLevels]{};
			bool useCache{ false };
			RGBufferHandle layerBits{};          // 層ビット(useCache のときだけ有効。カリングが読みを宣言する)
			uint32_t layerBitsSrv{ 0xFFFFFFFFu };
			// 統計(stats.ShadowCache)。
			uint32_t staticInstances{ 0 };
			uint32_t dynamicInstances{ 0 };
			uint32_t dirtyAabbs{ 0 };
			bool fullInvalidate{ false };
			bool logOverflowed{ false }; // 変化の記録を読み落とした(数え直した = 全段を捨てた)
		};

		/**
		* フレームの頭(影のパスを積む前)に 1 回: 変化の記録を読んで分類し、汚れたタイルを決め、層ビットを graph へアップロードする。
		* layout.valid = false(太陽が無効など)なら影を描かない。
		*/
		[[nodiscard]] FramePlan BeginFrame(RenderGraph& graph, const FrameInputs& inputs);

		/** 段のキャッシュ(R32_Float・解像度²)を graph へ import する(1 グラフ 1 回。BeginFrame の後)。 */
		[[nodiscard]] RGTextureHandle ImportCache(RenderGraph& graph, uint32_t level);

		/** 試験用の故障の注入(わざと壊して試験が落ちることを確かめる)。 */
		struct DebugFaults final
		{
			bool skipMoveInvalidation{ false };    // 静的 → 動的で変わる前の境界を汚さない
			bool skipScrollInvalidation{ false };  // スクロールで入ったタイルを汚さない
			bool skipStreamingInvalidation{ false }; // ページ常駐の変化で汚さない
			bool skipLogOverflowRecovery{ false };   // 変化の記録を読み落としても数え直さない
			bool skipMaskInvalidation{ false };      // Masked の静的なキャスターをマテリアル・コレクション・mip の変化で汚さない
		};
		[[nodiscard]] DebugFaults& Faults() noexcept { return _faults; }

		/** 統計・試験用: スロットが静的か。 */
		[[nodiscard]] bool IsStaticSlot(uint32_t slot) const noexcept;

	private:
		enum class SlotKind : uint8_t
		{
			Absent = 0,
			Static = 1,
			Settling = 2, // 動いた(settleFrames 待ち)= 動的
			Volatile = 3, // 常に動的
		};
		struct SlotState final
		{
			float aabbMin[3]{};
			float aabbMax[3]{};
			uint64_t changeFrame{ 0 };
			uint64_t maskRevision{ 0 }; // Masked の静的なスロット: 最後に描いたときのパラメータブロックの版(最大)
			uint64_t transformKey{ 0 }; // transform のハッシュ(MeshletShadowCacheSlot::transformKey。変われば「動いた」)
			uint32_t streamIndex{ 0xFFFFFFFFu };
			SlotKind kind{ SlotKind::Absent };
			bool masked{ false };
		};

		void ResetClassification(const MeshletScene& scene, uint64_t frame);
		void ApplySlotChange(const MeshletScene& scene, uint32_t slot, uint64_t frame);
		void SetStatic(uint32_t slot, bool isStatic);
		void EnsureLayerWords(uint32_t wordCount);
		void DirtyBox(const SlotState& state);
		[[nodiscard]] uint64_t MaskRevisionOf(const MeshletScene& scene, uint32_t slot) const;
		void EnsureTextures(uint32_t resolution);

		rhi::Device& _device;
		DebugFaults _faults{};

		// ---- 分類 ----
		const MeshletScene* _scene{ nullptr };
		uint64_t _sceneSequence{ 0 };     // MeshletScene::ChangeSequence の読んだ位置
		uint64_t _residencySequence{ 0 }; // MeshStreamer::ResidencyChangeSequence の読んだ位置
		std::vector<SlotState> _slots{};
		std::vector<uint32_t> _settling{}; // Settling のスロット
		std::vector<uint32_t> _layerWords{}; // CPU の層ビット(_layerBits の正本)
		TGpuSceneArray<uint32_t> _layerBits;
		uint32_t _staticCount{ 0 };
		uint64_t _textureSerial{ 0 };
		uint64_t _collectionSerial{ 0 };
		uint64_t _materialRevision{ 0 };
		const MaterialSystem* _materials{ nullptr };

		// ---- フレームごとの汚れ(BeginFrame の中だけ) ----
		std::vector<SlotState> _dirtyBoxes{};

		// ---- 形 ----
		ShadowClipmapLayout _layout{};
		bool _hasLayout{ false };
		float _depthCenter{ 0.0f };
		bool _hasDepthCenter{ false };
		Vector3f _lightDirection{};
		uint64_t _shapeHash{ 0 };
		uint64_t _lastFrame{ 0 };
		bool _hasFrame{ false };
		bool _lastCacheEnabled{ false };
		uint32_t _invalidateCounter{ 0 };
		uint32_t _sunChangeHistory{ 0 }; // 直近 8 フレームの太陽の変化(bit = 1 フレーム)

		// ---- 永続キャッシュ ----
		rhi::TextureHandle _cache[kShadowClipmapLevels]{};
		rhi::PipelineAccess _cacheAccess[kShadowClipmapLevels]{};
		uint32_t _cacheResolution{ 0 };
		bool _cacheValid[kShadowClipmapLevels]{}; // false = 中身が未定義(全タイルを汚す)
	};
}
