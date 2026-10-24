#pragma once
#include <ZnAsset/AssetTypeNames.h> // 正典型名(cooker と共有)
#include <ZnAsset/AssetFile.h>    // BulkChunkRef(遅延 bulk 読みの索引)
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnTerrainCook/TerrainProduct.h> // TerrainProduct / TerrainNodeRecord / TerrainLayerRecord(wire 宣言)
#include <ZnTerrainCook/WorldDataBuild.h> // TerrainWorldDataLayer(派生層の識別・量子化の単一真実)
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace zen
{
	/**
	* 地形資産(Resource 層。**純 CPU データ**)。cooked `.znasset`(Zen-TerrainCooker 出力の product blob
	* `TerrainProduct`)を **view として保持**し、ノード列/層をそのまま公開する(wire フィールドの写し取りはしない)。
	* GPU 実体(ノード別 R16 高さテクスチャ・マテリアル ID・頂点バッファ)は renderer 側の RenderTerrainSystem が
	* Guid+世代キーで所有し、RenderIntegration のブリッジが橋渡しする。
	*
	* bulk(ノード高さ u16 257² / マテリアル ID u8 / 物理 float32)は**遅延読み**: `NodeHeights` 等が毎回
	* `ReadAssetBulkChunk` で読む(CPU 常駐しない=GPU 化後は自然に非常駐。EvictBulk は no-op 同然)。
	* 物理高さ(LOD0 全セクタ連結 float32)だけは `PhysicsHeights` が初回に常駐させ、EvictBulk で解放する。
	* 正典型名は C# `TerrainAsset` の `[AssetType]` と一致させること(`ZN_ASSET_TYPE` 参照)。
	*/
	class ResTerrain final : public Resource
	{
	public:
		ZN_ASSET_TYPE(AssetTypeNames::kTerrain);

		ResTerrain() = default;
		ResTerrain(ResTerrain&&) noexcept = default;
		ResTerrain& operator=(ResTerrain&&) noexcept = default;
		ResTerrain(const ResTerrain&) = delete;
		ResTerrain& operator=(const ResTerrain&) = delete;


		/** cooked `.znasset`(`TerrainProduct` blob)を view 化する(device 非依存)。 */
		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		//--- residency: 物理高さ(float32)だけが CPU bulk(ノード高さは常に遅延読み=常駐しない)。
		[[nodiscard]] bool SupportsBulkEviction() const override { return true; }
		void EvictBulk() override
		{
			_physicsHeights.clear();
			_physicsHeights.shrink_to_fit();
			_physicsLoaded = false;
		}
		[[nodiscard]] bool HasBulkResident() const override { return _physicsLoaded; }
		void AdoptBulk(Resource& fresh) override
		{
			if (fresh.TypeId() == kTypeId)
			{
				ResTerrain& other{ static_cast<ResTerrain&>(fresh) };
				if (other._physicsLoaded)
				{
					_physicsHeights = std::move(other._physicsHeights);
					_physicsLoaded = true;
				}
			}
		}

		/** product root(ロード済みなら非 null)。 */
		[[nodiscard]] const TerrainProduct* Product() const noexcept { return _root; }
		[[nodiscard]] Span<const TerrainNodeRecord> Nodes() const noexcept { return _nodes; }
		[[nodiscard]] Span<const TerrainLayerRecord> Layers() const noexcept { return _layers; }
		[[nodiscard]] bool IsLoaded() const noexcept { return _root != nullptr; }

		/** LOD l の格子幅/高さ(ノード数。ceil(sectors / 2^l))。 */
		[[nodiscard]] uint32_t GridWidth(uint32_t lod) const noexcept
		{
			return _root ? (_root->sectorsX + (1u << lod) - 1) >> lod : 0u;
		}
		[[nodiscard]] uint32_t GridHeight(uint32_t lod) const noexcept
		{
			return _root ? (_root->sectorsZ + (1u << lod) - 1) >> lod : 0u;
		}
		/**
		* 子ノード index((dx,dz) ∈ {0,1}²)。子が格子外なら kTerrainInvalidNode。
		* record の childBase 規約(childBase + dz*gridW(lod-1) + dx)を 1 箇所に閉じる。
		*/
		[[nodiscard]] ZNENGINE_API uint32_t ChildIndex(uint32_t nodeIndex, uint32_t dx, uint32_t dz) const noexcept;

		/** ノードの高さ(u16 257²)を bulk から読む(毎回ディスク I/O。呼び側=bridge が GPU へ 1 回だけ上げる)。 */
		[[nodiscard]] ZNENGINE_API bool ReadNodeHeights(uint32_t nodeIndex, std::vector<uint16_t>& out) const;
		/** ノードのマテリアル ID(u8 257²)。無ければ false(全 0 扱い)。 */
		[[nodiscard]] ZNENGINE_API bool ReadNodeMaterialIds(uint32_t nodeIndex, std::vector<uint8_t>& out) const;
		/**
		* ノードの WorldData 派生層(u8 257²。ProceduralLandscape.md §4。値の意味は WorldDataBuild.h の量子化)。
		* 旧 cooked(chunk 無し)は false。
		*/
		[[nodiscard]] ZNENGINE_API bool ReadNodeWorldData(uint32_t nodeIndex, TerrainWorldDataLayer layer, std::vector<uint8_t>& out) const;
		[[nodiscard]] bool HasWorldData() const noexcept
		{
			return !_nodes.empty() && _nodes[0].slopeChunk != kTerrainInvalidChunk;
		}
		/** 層が cooked に存在するか(全ノード一様に持つので先頭ノードで判定。TerrainCook lib を持たないモジュールからも呼べるよう非 inline)。 */
		[[nodiscard]] ZNENGINE_API bool HasWorldDataLayer(TerrainWorldDataLayer layer) const noexcept;

		/**
		* 物理高さ(LOD0 全セクタ連結 float32。セクタ順 = lod==0 の record 採番順 = z 外側 x 内側)。
		* 初回呼び出しで bulk を常駐させる(以後 Evict まで参照可)。失敗は空 Span。
		*/
		[[nodiscard]] ZNENGINE_API Span<const float> PhysicsHeights() const;
		/**
		* 物理高さの書き換え口(エディタの地形編集セッションが合成済み高さを書き戻す)。常駐させてから可変 Span を返す。
		* cooked bulk は変えない(保存 → 再 cook が正本)。Evict されると cooked の値へ戻る。
		*/
		[[nodiscard]] ZNENGINE_API Span<float> MutablePhysicsHeights();

	private:
		const TerrainProduct* _root{ nullptr };
		Span<const TerrainNodeRecord> _nodes{};
		Span<const TerrainLayerRecord> _layers{};
		std::vector<BulkChunkRef> _bulkChunks{}; // ヘッダの bulk 索引(遅延読み用)
		std::u8string _path{};                   // 遅延 bulk 読みのファイルパス
		mutable std::vector<float> _physicsHeights{}; // 遅延常駐(const 参照からも読めるよう mutable)
		mutable bool _physicsLoaded{ false };
	};
}
