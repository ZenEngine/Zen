#include <ZnEngine/Assets/ResPlacedInstances.h>
#include <ZnEngine/Assets/PlacedSectorDiff.h> // PlacedTypeBit
#include <ZnCore/Math/Hash.h>
#include <ZnPlacementCook/PlacementCook.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <cstddef>
#include <cstring>
#include <optional>
#include <utility>

namespace zen
{
	bool ResPlacedInstances::LoadProduct(ResourceLoadContext& ctx)
	{
		const std::optional<ProductView<PlacementProduct>> view{ ProductView<PlacementProduct>::Open(ctx.payload.Bytes()) };
		if (!view)
		{
			return false;
		}
		const std::optional<Span<const PlacementTypeRecord>> types{ view->TryResolve(view->Root().types) };
		const std::optional<Span<const PlacementSectorRecord>> sectors{ view->TryResolve(view->Root().sectors) };
		if (!types || !sectors)
		{
			return false;
		}
		const PlacementProduct& root{ view->Root() };
		if (root.sectorsX == 0 || root.sectorsZ == 0 || sectors->size() != static_cast<size_t>(root.sectorsX) * root.sectorsZ || root.sectorSize <= 0.0f)
		{
			return false;
		}
		const size_t bulkCount{ ctx.header.bulkChunks.size() };
		uint64_t totalInstances{ 0 };
		for (const PlacementSectorRecord& sector : *sectors)
		{
			if (sector.instanceCount == 0)
			{
				continue;
			}
			if (sector.instanceChunk >= bulkCount || (sector.idChunk != kPlacementInvalidChunk && sector.idChunk >= bulkCount))
			{
				return false;
			}
			totalInstances += sector.instanceCount;
		}

		// 個体はここで全部メモリへ写す(以後の読みはファイルに触れない = 焼き直しによる差し替え/書き込み途中の
		// ファイルを旧 product 表で解釈しない)。チャンクが個体数ぶん無い = 壊れた/食い違った product としてロード失敗。
		std::vector<PlacedInstanceProduct> instances{};
		std::vector<size_t> sectorFirst(sectors->size(), 0);
		instances.reserve(static_cast<size_t>(totalInstances));
		std::vector<std::byte> bytes{};
		for (size_t s = 0; s < sectors->size(); ++s)
		{
			const PlacementSectorRecord& sector{ (*sectors)[s] };
			sectorFirst[s] = instances.size();
			if (sector.instanceCount == 0)
			{
				continue;
			}
			const size_t needed{ static_cast<size_t>(sector.instanceCount) * sizeof(PlacedInstanceProduct) };
			if (!ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[sector.instanceChunk], bytes) || bytes.size() < needed)
			{
				return false;
			}
			const size_t first{ instances.size() };
			instances.resize(first + sector.instanceCount);
			std::memcpy(instances.data() + first, bytes.data(), needed);
		}

		// 差分反映の同一性(§13.17.1): セクタごとの結果ハッシュと型集合。ローダスレッドで計算する = 反映側(ゲームスレッド)は
		// セクタ表を比べるだけで済む(個体を読み直さない)。
		std::vector<uint64_t> sectorHashes(sectors->size(), 0);
		std::vector<uint64_t> sectorTypeMasks(sectors->size(), 0);
		for (size_t s = 0; s < sectors->size(); ++s)
		{
			const PlacementSectorRecord& sector{ (*sectors)[s] };
			uint64_t hash{ Hash::Combine64(static_cast<uint64_t>(static_cast<uint32_t>(sector.sectorX)), static_cast<uint32_t>(sector.sectorZ)) };
			uint32_t minY{}, rangeY{};
			std::memcpy(&minY, &sector.minY, sizeof(minY));
			std::memcpy(&rangeY, &sector.rangeY, sizeof(rangeY));
			hash = Hash::Combine64(hash, (static_cast<uint64_t>(minY) << 32) | rangeY);
			hash = Hash::Combine64(hash, sector.instanceCount);
			uint64_t mask{ 0 };
			const size_t first{ sectorFirst[s] };
			for (uint32_t i = 0; i < sector.instanceCount; ++i)
			{
				const PlacedInstanceProduct& inst{ instances[first + i] };
				uint64_t words[2]{};
				static_assert(sizeof(PlacedInstanceProduct) == sizeof(words));
				std::memcpy(words, &inst, sizeof(words));
				hash = Hash::Combine64(Hash::Combine64(hash, words[0]), words[1]);
				mask |= PlacedTypeBit(inst.type);
			}
			sectorHashes[s] = hash;
			sectorTypeMasks[s] = mask;
		}

		AdoptProduct(std::move(ctx.payload));
		const std::optional<ProductView<PlacementProduct>> owned{ ProductView<PlacementProduct>::Open(ProductBytes()) };
		if (!owned)
		{
			return false;
		}
		_root = &owned->Root();
		_types = *owned->TryResolve(owned->Root().types);
		_sectors = *owned->TryResolve(owned->Root().sectors);
		_instances = std::move(instances);
		_sectorFirstInstance = std::move(sectorFirst);
		_sectorHashes = std::move(sectorHashes);
		_sectorTypeMasks = std::move(sectorTypeMasks);
		_bulkChunks = ctx.header.bulkChunks;
		_path = ctx.path;
		return true;
	}

	bool ResPlacedInstances::ReadSectorInstances(const uint32_t sectorIndex, std::vector<PlacedInstanceProduct>& out) const
	{
		out.clear();
		if (sectorIndex >= _sectors.size())
		{
			return false;
		}
		const PlacementSectorRecord& sector{ _sectors[sectorIndex] };
		if (sector.instanceCount == 0)
		{
			return true;
		}
		if (sectorIndex >= _sectorFirstInstance.size())
		{
			return false;
		}
		const size_t first{ _sectorFirstInstance[sectorIndex] };
		if (first + sector.instanceCount > _instances.size())
		{
			return false;
		}
		out.assign(_instances.begin() + static_cast<std::ptrdiff_t>(first),
			_instances.begin() + static_cast<std::ptrdiff_t>(first + sector.instanceCount));
		return true;
	}

	bool ResPlacedInstances::ReadSectorIds(const uint32_t sectorIndex, std::vector<PlacedInstanceIdProduct>& out) const
	{
		out.clear();
		if (sectorIndex >= _sectors.size())
		{
			return false;
		}
		const PlacementSectorRecord& sector{ _sectors[sectorIndex] };
		if (sector.instanceCount == 0 || sector.idChunk == kPlacementInvalidChunk)
		{
			return sector.instanceCount == 0;
		}
		std::vector<std::byte> bytes{};
		if (!ReadAssetBulkChunk(_path.c_str(), _bulkChunks[sector.idChunk], bytes)
			|| bytes.size() < static_cast<size_t>(sector.instanceCount) * sizeof(PlacedInstanceIdProduct))
		{
			return false;
		}
		out.resize(sector.instanceCount);
		std::memcpy(out.data(), bytes.data(), out.size() * sizeof(PlacedInstanceIdProduct));
		return true;
	}

	uint32_t ResPlacedInstances::TotalInstanceCount() const noexcept
	{
		uint32_t total{ 0 };
		for (const PlacementSectorRecord& sector : _sectors)
		{
			total += sector.instanceCount;
		}
		return total;
	}
}
