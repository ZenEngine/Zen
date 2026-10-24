#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderer/TerrainGenerationRef.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Functional/InplaceFunction.h>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class GpuUploadManager;
	class MaterialSystem;

	/**
	* 地形 GPU 実体の **renderer 側ランタイム所有者**(RenderMeshSystem と同形。プロセスで 1 個・全シーン共有)。
	*
	* 世代の寿命(ResourceGenerationSwap.md §2.6 = 保持そのものを根拠にする):
	*  - 新世代は新キー(id + generation)で Resolve が生成する。
	*  - hot-reload は `Supersede(id)`: 常駐中の全世代を「置き換え予定」にし、その世代以下の再生成を禁止する。
	*    **旧世代は Find 可・描画可のまま**(保持者が新世代へ付け替えるまで使い続ける = ちらつかない)。
	*  - 退役 = Supersede 済み かつ 保持(TerrainGenerationRef)0。`DrainRetired`(描画フレーム末)が判定して retire へ
	*    移し(退役リスナーへ通知)、**その次の** DrainRetired で実破棄する(同フレームの描画が読んでいない保証 +
	*    in-flight の GPU 参照は RHI の遅延破棄が守る)。
	*  - `Invalidate(id)` は強制退役(保持数を見ない。リスナーが保持者を外す)。終了処理/テスト用で、reload は使わない。
	*/
	class ZNRENDERER_API RenderTerrainSystem final
	{
	public:
		RenderTerrainSystem(rhi::Device& device, GpuUploadManager& uploads, MaterialSystem& materials);
		~RenderTerrainSystem();

		RenderTerrainSystem(const RenderTerrainSystem&) = delete;
		RenderTerrainSystem& operator=(const RenderTerrainSystem&) = delete;

		/**
		* view から GPU 実体を解決する(常駐済みキーは既存)。生成失敗は nullptr(キャッシュしない)。
		* **Supersede 済みの世代(その id で置き換え予定にした最大世代以下)は再生成しない = nullptr**: 旧 ResTerrain を
		* 握ったままの参照者(再ロード直後の component / エディタのサブシステム)が退役した世代を復活させ、GPU 実体の
		* 二重生成・編集セッションの二重張り直し・ちらつきを起こしていた(2026-09-27)。生成してよいのは現行世代だけ。
		* 常駐中なら Supersede 済みでも既存を返す(旧世代は保持者が付け替えるまで使える)。
		*/
		[[nodiscard]] const TerrainRenderResource* Resolve(const RenderAssetKey& key, const TerrainRenderView& view);

		/** 常駐済みならその実体(生成しない)。参照するだけの利用者(状態確認・世代比較)はこちらを使う。 */
		[[nodiscard]] const TerrainRenderResource* Find(const RenderAssetKey& key) const noexcept;
		/** 常駐中の世代の層テクスチャ SRV を書き換える(TerrainRenderResource::SetLayerTextures)。true = 書き換えた。 */
		bool SetLayerTextures(const RenderAssetKey& key, uint32_t layer, uint32_t albedoSrv, uint32_t normalSrv, uint32_t armSrv);

		/** key の世代が Supersede 済み(= その id で置き換え予定にした最大世代以下)か = 生成禁止。生成側の事前判定用。 */
		[[nodiscard]] bool IsSupersededGeneration(const RenderAssetKey& key) const noexcept;

		/**
		* 実体を保持する(保持している間は破棄されない)。resource は本システムが所有する常駐中の実体(Resolve/Find の戻り値)。
		* 所有外(retire 済み・別システム)なら空のハンドル。
		*/
		[[nodiscard]] TerrainGenerationRef Hold(const TerrainRenderResource& resource);
		/** 現在の保持数(テスト/診断用。所有外は 0)。 */
		[[nodiscard]] uint32_t HoldCount(const TerrainRenderResource& resource) const noexcept;

		/**
		* id の常駐中の全世代を「置き換え予定」にする(reload)。以後、その最大世代以下の Resolve は再生成しない。
		* 実体は Find 可・描画可のまま残り、保持 0 になった世代から DrainRetired が退役させる。true = 常駐世代があった。
		*/
		bool Supersede(const Guid& id);
		/**
		* id の全世代を **強制的に** retire へ移す(実破棄は DrainRetired)。移す前に全 retire リスナーへ通知する =
		* 全シーンの保持者(TerrainFeature インスタンス / 編集セッション / 侵食ベイク)が生ポインタを手放す。
		* 保持数は見ない(残った TerrainGenerationRef は空振りになる)。reload は Supersede を使う。
		*/
		bool Invalidate(const Guid& id);
		/**
		* 描画フレーム末の同期点: (1) 前回 retire した実体を実破棄、(2) Supersede 済み かつ 保持 0 の実体を retire へ
		* (退役リスナーへ通知)。2 段にするのは「retire したフレームの描画がまだその実体を読んでいない」ことを保証するため。
		*/
		void DrainRetired();

		/** retire 直前通知(resource はまだ生きている。通知内で Invalidate/Resolve を呼ばないこと)。 */
		using RetireListener = InplaceFunction<void(const TerrainRenderResource&), 32>;
		[[nodiscard]] uint32_t AddRetireListener(RetireListener listener);
		void RemoveRetireListener(uint32_t token);

		[[nodiscard]] size_t Count() const noexcept { return _terrains.size(); }

		/** 共有トポロジのキー(TerrainRenderView の同名 4 値)。同じキー = 同じ頂点列/meshlet = GPU 実体を共有できる。 */
		struct TopologyKey final
		{
			float sampleSpacing{ 0.0f };
			float heightOffset{ 0.0f };
			float heightScale{ 0.0f };
			uint32_t lodCount{ 0 };
			[[nodiscard]] bool operator==(const TopologyKey&) const noexcept = default;
		};
		struct TopologyKeyHash final
		{
			[[nodiscard]] size_t operator()(const TopologyKey& key) const noexcept;
		};
		/** そのキーの共有トポロジが常駐しているか(準備側が CPU の頂点列生成を省く判定)。 */
		[[nodiscard]] bool HasSharedTopology(const TopologyKey& key) const noexcept { return _sharedTopology.contains(key); }
		[[nodiscard]] size_t SharedTopologyCount() const noexcept { return _sharedTopology.size(); }
		/**
		* 常駐中の実体 1 ノードの WorldData u8 層を上書きする(TerrainRenderResource::UploadWorldDataLayer)。
		* resource はこのシステムが所有する実体(Resolve/Find の戻り値)。所有外・retire 済みは false。
		*/
		bool UploadWorldDataLayer(const TerrainRenderResource& resource, uint32_t nodeIndex, uint32_t slot, Span<const uint8_t> data);

	private:
		friend class TerrainGenerationRef;
		void AddHold(const TerrainRenderResource* resource) noexcept;
		void ReleaseHold(const TerrainRenderResource* resource) noexcept;
		void RetireEntry(const RenderAssetKey& key);
		/** キーの共有トポロジを取る(無ければ view.topology(事前構築)か BuildTopology で作って常駐)。参照 +1。 */
		[[nodiscard]] Span<const StaticMeshRenderResource> AcquireSharedTopology(const TopologyKey& key, const TerrainRenderView& view);
		/** 参照 −1。0 になったら実破棄(呼び手 = DrainRetired の実破棄段 = その実体を読んだ描画は終わっている)。 */
		void ReleaseSharedTopology(const TopologyKey& key);

		struct Owned final
		{
			std::unique_ptr<TerrainRenderResource> resource{};
			TopologyKey topology{};
			uint32_t holds{ 0 };
			bool superseded{ false };
		};
		struct Retired final
		{
			std::unique_ptr<TerrainRenderResource> resource{};
			TopologyKey topology{};
		};
		struct SharedTopology final
		{
			std::vector<StaticMeshRenderResource> lods{};
			uint32_t refs{ 0 };
		};

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		MaterialSystem& _materials;
		std::unordered_map<RenderAssetKey, Owned, RenderAssetKeyHash> _terrains{};
		std::unordered_map<const TerrainRenderResource*, RenderAssetKey> _keyOf{}; // 常駐中の実体 → キー(保持の逆引き)
		std::vector<Retired> _retired{};
		std::unordered_map<TopologyKey, SharedTopology, TopologyKeyHash> _sharedTopology{}; // 世代間で共有(§3-6)
		/** id → Supersede/Invalidate で置き換え予定にした最大世代(この世代以下の Resolve は再生成しない)。 */
		std::unordered_map<Guid, uint32_t> _supersededGeneration{};
		struct ListenerEntry final
		{
			uint32_t token{ 0 };
			RetireListener listener{};
		};
		std::vector<ListenerEntry> _retireListeners{};
		uint32_t _nextListenerToken{ 1 };
	};
}
