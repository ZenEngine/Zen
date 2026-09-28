#pragma once
#include <ZnAsset/AssetTypeNames.h> // 正典型名(cooker と共有)
#include <ZnAsset/AssetFile.h>    // BulkChunkRef(遅延 bulk 読みの索引)
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnPlacementCook/PlacementProduct.h> // PlacementProduct / PlacementSectorRecord / PlacedInstanceProduct(wire 宣言)
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <string>
#include <vector>

namespace zen
{
	/**
	* 焼き込み配置の product(Docs/Design/ProceduralLandscape.md §6.4 PlacedInstanceStream。'PLCD')。
	* root(型テーブル + セクタ表)を view 化し、個体(16B × count)は**ロード時に全セクタ分をメモリへ写す**
	* (結線層は Sync のたびに読み直すため、ロード後に焼き直しでファイルが差し替わる/書き込み途中でも
	* 旧世代の個体と product 表が食い違わない)。ID テーブルは編集/台帳用で、読むたびにディスクから引く。
	*/
	class ResPlacedInstances final : public Resource
	{
	public:
		ZN_ASSET_TYPE(AssetTypeNames::kPlacedInstances);

		ResPlacedInstances() = default;
		ResPlacedInstances(ResPlacedInstances&&) noexcept = default;
		ResPlacedInstances& operator=(ResPlacedInstances&&) noexcept = default;
		ResPlacedInstances(const ResPlacedInstances&) = delete;
		ResPlacedInstances& operator=(const ResPlacedInstances&) = delete;


		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		[[nodiscard]] bool IsLoaded() const noexcept { return _root != nullptr; }
		[[nodiscard]] const PlacementProduct* Product() const noexcept { return _root; }
		[[nodiscard]] Span<const PlacementTypeRecord> Types() const noexcept { return _types; }
		[[nodiscard]] Span<const PlacementSectorRecord> Sectors() const noexcept { return _sectors; }

		/** セクタの個体(16B × instanceCount)をロード時のメモリ写しから引く(ディスク I/O なし)。個体なしは true で空。 */
		[[nodiscard]] ZNENGINE_API bool ReadSectorInstances(uint32_t sectorIndex, std::vector<PlacedInstanceProduct>& out) const;
		/** セクタの ID テーブル(編集/台帳用)。 */
		[[nodiscard]] ZNENGINE_API bool ReadSectorIds(uint32_t sectorIndex, std::vector<PlacedInstanceIdProduct>& out) const;
		/** 全セクタの個体総数。 */
		[[nodiscard]] ZNENGINE_API uint32_t TotalInstanceCount() const noexcept;
		/**
		* セクタの**結果ハッシュ**(セクタ表の値 + 個体列の中身。ロード時にローダスレッドで計算)。差分反映(ProceduralLandscape.md §13.17.1)の
		* 同一性 = 入力ハッシュではなく結果(台帳・型の参照先の差し替えで結果だけ変わる場合も拾う)。範囲外 = 0。
		*/
		[[nodiscard]] uint64_t SectorResultHash(const uint32_t sectorIndex) const noexcept
		{
			return sectorIndex < _sectorHashes.size() ? _sectorHashes[sectorIndex] : 0;
		}
		/** セクタに現れる型の集合(PlacedTypeBit。型 ≥ 63 は bit 63)。範囲外 = 0。 */
		[[nodiscard]] uint64_t SectorTypeMask(const uint32_t sectorIndex) const noexcept
		{
			return sectorIndex < _sectorTypeMasks.size() ? _sectorTypeMasks[sectorIndex] : 0;
		}

	private:
		const PlacementProduct* _root{ nullptr };
		Span<const PlacementTypeRecord> _types{};
		Span<const PlacementSectorRecord> _sectors{};
		std::vector<PlacedInstanceProduct> _instances{}; // 全セクタの個体(セクタ順に連結)
		std::vector<uint64_t> _sectorHashes{};           // セクタの結果ハッシュ(ロード時)
		std::vector<uint64_t> _sectorTypeMasks{};        // セクタに現れる型の集合(ロード時)
		std::vector<size_t> _sectorFirstInstance{};      // セクタ → _instances の先頭
		std::vector<BulkChunkRef> _bulkChunks{};
		std::u8string _path{};
	};
}
