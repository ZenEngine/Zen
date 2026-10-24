// 焼き込み配置(Docs/Design/ProceduralLandscape.md §6)の焼きを C ABI で公開するツール DLL。
// エディタ/CLI(C# ZenEditor.Placement)が P/Invoke する。入力 = レシピ('PLRC')+ cooked 地形 product(WorldData)+ 台帳('PLOV')
// + 前回 product(差分再焼き)。出力 = 'PLCD' product(.znasset)+ 占有マスク(raw)。決定経路は PlacementCook(整数のみ)。
#include <ZnPlacementCook/PlacementBake.h>
#include <ZnPlacementCook/PlacementOverrides.h>
#include <ZnPlacementCook/PlacementProduct.h>
#include <ZnPlacementCook/PlacementRecipe.h>
#include <ZnPlacementCook/PlacementViability.h>
#include <ZnPlacementCook/PlacementCook.products.generated.h>
#include <ZnTerrainCook/TerrainProduct.h>
#include <ZnTerrainCook/WorldDataBuild.h> // TerrainNodeWorldDataChunk
#include <ZnTerrainCook/TerrainCook.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/AssetTypeNames.h> // AssetTypeIds(正典型名から導出)
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Modules/ModuleManager.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

// ツール DLL のモジュール宣言(DLL 時のメモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, PlacementBakeHost)

namespace
{
	using namespace zen;

	[[nodiscard]] const char8_t* AsU8(const char* s) noexcept { return reinterpret_cast<const char8_t*>(s); }

	[[nodiscard]] bool ReadFileBytes(const char* path, std::vector<std::byte>& out)
	{
		std::ifstream in{ path, std::ios::binary };
		if (!in)
		{
			return false;
		}
		in.seekg(0, std::ios::end);
		const std::streamoff size{ in.tellg() };
		in.seekg(0, std::ios::beg);
		out.resize(static_cast<size_t>(size));
		return size == 0 || static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), size));
	}

	/** cooked 地形 product → 焼きの WorldData(全体場・整数)。LOD0 ノードを global 格子へ並べる(境界共有)。 */
	struct TerrainWorldDataFields final
	{
		std::vector<uint16_t> height{};
		std::vector<uint8_t> u8[kPlacementWorldDataLayerCount]{};
		uint32_t width{ 0 };
		uint32_t height_{ 0 };
		uint32_t sectorsX{ 0 };
		uint32_t sectorsZ{ 0 };
		float originX{ 0.0f }, originY{ 0.0f }, originZ{ 0.0f };
		float heightOffset{ 0.0f }, heightScale{ 1.0f };
	};

	[[nodiscard]] Fixed ToFixed(const float v) noexcept
	{
		const double scaled{ static_cast<double>(v) * 65536.0 };
		return static_cast<Fixed>(scaled >= 0.0 ? std::floor(scaled + 0.5) : -std::floor(-scaled + 0.5));
	}

	/** ノードの u8 チャンク index を層ごとに返す(無い層は kTerrainInvalidChunk)。配置の層並び → cook の層並び(WorldDataBuild.h)。 */
	[[nodiscard]] uint32_t NodeLayerChunk(const TerrainNodeRecord& node, const PlacementWorldDataLayer layer) noexcept
	{
		switch (layer)
		{
		case PlacementWorldDataLayer::Slope: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::Slope);
		case PlacementWorldDataLayer::Curvature: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::Curvature);
		case PlacementWorldDataLayer::MaterialId: return node.materialChunk;
		case PlacementWorldDataLayer::Flow: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::Flow);
		case PlacementWorldDataLayer::Occlusion: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::Occlusion);
		case PlacementWorldDataLayer::DistanceWater: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::DistanceWater);
		case PlacementWorldDataLayer::DistanceRoad: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::DistanceRoad);
		case PlacementWorldDataLayer::DistanceObject: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::DistanceObject);
		case PlacementWorldDataLayer::Occupancy: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::Occupancy);
		case PlacementWorldDataLayer::Paint0: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::Paint0);
		case PlacementWorldDataLayer::Paint1: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::Paint1);
		case PlacementWorldDataLayer::Paint2: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::Paint2);
		case PlacementWorldDataLayer::Paint3: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::Paint3);
		case PlacementWorldDataLayer::BiomeId: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::BiomeId);
		case PlacementWorldDataLayer::BiomeWeight: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::BiomeWeight);
		case PlacementWorldDataLayer::Relief: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::Relief);
		case PlacementWorldDataLayer::SunExposure: return TerrainNodeWorldDataChunk(node, TerrainWorldDataLayer::SunExposure);
		default: return kTerrainInvalidChunk;
		}
	}

	[[nodiscard]] bool LoadTerrainWorldData(const char* path, TerrainWorldDataFields& out, Guid& outGuid)
	{
		const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(AsU8(path)) };
		if (!header || header->assetTypeId != AssetTypeIds::kTerrain)
		{
			return false;
		}
		outGuid = header->assetGuid;
		ProductStorage payload{};
		if (!ReadAssetPayload(AsU8(path), *header, payload))
		{
			return false;
		}
		const std::optional<ProductView<TerrainProduct>> view{ ProductView<TerrainProduct>::Open(payload.Bytes()) };
		if (!view)
		{
			return false;
		}
		const TerrainProduct& root{ view->Root() };
		const std::optional<Span<const TerrainNodeRecord>> nodes{ view->TryResolve(root.nodes) };
		if (!nodes || root.sectorsX == 0 || root.sectorsZ == 0 || root.samplesPerNode != kTerrainSamplesPerNode)
		{
			return false;
		}
		out.sectorsX = root.sectorsX;
		out.sectorsZ = root.sectorsZ;
		out.width = root.sectorsX * kTerrainQuadsPerNode + 1;
		out.height_ = root.sectorsZ * kTerrainQuadsPerNode + 1;
		out.originX = root.originX;
		out.originY = root.originY;
		out.originZ = root.originZ;
		out.heightOffset = root.heightOffset;
		out.heightScale = root.heightScale;
		const size_t texels{ static_cast<size_t>(out.width) * out.height_ };
		out.height.assign(texels, 0);
		bool layerPresent[kPlacementWorldDataLayerCount]{};
		std::vector<std::byte> bytes{};
		for (const TerrainNodeRecord& node : *nodes)
		{
			if (node.lod != 0)
			{
				continue;
			}
			const uint32_t x0{ static_cast<uint32_t>(node.gridX) * kTerrainQuadsPerNode };
			const uint32_t z0{ static_cast<uint32_t>(node.gridZ) * kTerrainQuadsPerNode };
			if (node.heightChunk >= header->bulkChunks.size() || !ReadAssetBulkChunk(AsU8(path), header->bulkChunks[node.heightChunk], bytes)
				|| bytes.size() < static_cast<size_t>(kTerrainSamplesPerNode) * kTerrainSamplesPerNode * 2)
			{
				return false;
			}
			for (uint32_t j = 0; j < kTerrainSamplesPerNode; ++j)
			{
				std::memcpy(out.height.data() + static_cast<size_t>(z0 + j) * out.width + x0,
					bytes.data() + static_cast<size_t>(j) * kTerrainSamplesPerNode * 2, kTerrainSamplesPerNode * 2);
			}
			for (uint32_t l = 1; l < kPlacementWorldDataLayerCount; ++l)
			{
				const uint32_t chunk{ NodeLayerChunk(node, static_cast<PlacementWorldDataLayer>(l)) };
				if (chunk == kTerrainInvalidChunk || chunk >= header->bulkChunks.size())
				{
					continue;
				}
				if (!ReadAssetBulkChunk(AsU8(path), header->bulkChunks[chunk], bytes)
					|| bytes.size() < static_cast<size_t>(kTerrainSamplesPerNode) * kTerrainSamplesPerNode)
				{
					continue;
				}
				if (!layerPresent[l])
				{
					out.u8[l].assign(texels, 0);
					layerPresent[l] = true;
				}
				for (uint32_t j = 0; j < kTerrainSamplesPerNode; ++j)
				{
					std::memcpy(out.u8[l].data() + static_cast<size_t>(z0 + j) * out.width + x0,
						bytes.data() + static_cast<size_t>(j) * kTerrainSamplesPerNode, kTerrainSamplesPerNode);
				}
			}
		}
		return true;
	}

	void BuildView(const TerrainWorldDataFields& fields, PlacementWorldDataView& view)
	{
		view = {};
		view.sectorsX = fields.sectorsX;
		view.sectorsZ = fields.sectorsZ;
		view.heightOffset = ToFixed(fields.heightOffset);
		view.heightScale = ToFixed(fields.heightScale);
		PlacementWorldDataLayerView& h{ view.layers[static_cast<uint32_t>(PlacementWorldDataLayer::Height)] };
		h.data = fields.height.data();
		h.width = fields.width;
		h.height = fields.height_;
		h.texelsPerSector = kTerrainQuadsPerNode;
		h.bytesPerTexel = 2;
		for (uint32_t l = 1; l < kPlacementWorldDataLayerCount; ++l)
		{
			if (fields.u8[l].empty())
			{
				continue;
			}
			PlacementWorldDataLayerView& v{ view.layers[l] };
			v.data = fields.u8[l].data();
			v.width = fields.width;
			v.height = fields.height_;
			v.texelsPerSector = kTerrainQuadsPerNode;
			v.bytesPerTexel = 1;
		}
	}

	/** 根元パッチ raw(u32 count + {f32 x, f32 z, f32 radius, f32 height, u32 layerIndex}×count)。Fixed → float(入力データ側なので浮動小数でよい)。 */
	[[nodiscard]] bool WriteRootPatchesRaw(const char* path, const PlacementBakeResult& result, const Span<const PlacementLayerDesc> layers)
	{
		std::vector<PlacementRootPatch> patches{};
		CollectPlacementRootPatches(result, layers, patches);
		std::ofstream out{ path, std::ios::binary };
		if (!out)
		{
			return false;
		}
		const uint32_t count{ static_cast<uint32_t>(patches.size()) };
		out.write(reinterpret_cast<const char*>(&count), 4);
		for (const PlacementRootPatch& p : patches)
		{
			const float record[4]{ static_cast<float>(p.x) / 65536.0f, static_cast<float>(p.z) / 65536.0f,
				static_cast<float>(p.radius) / 65536.0f, static_cast<float>(p.height) / 65536.0f };
			out.write(reinterpret_cast<const char*>(record), sizeof(record));
			out.write(reinterpret_cast<const char*>(&p.layerIndex), 4);
		}
		return static_cast<bool>(out);
	}

	struct PreviousProduct final
	{
		std::string path{};
		AssetFileHeader header{};
	};

	bool ReadPreviousChunk(void* context, const uint32_t chunkIndex, std::vector<std::byte>& outBytes)
	{
		const PreviousProduct* prev{ static_cast<const PreviousProduct*>(context) };
		if (prev == nullptr || chunkIndex >= prev->header.bulkChunks.size())
		{
			return false;
		}
		return ReadAssetBulkChunk(AsU8(prev->path.c_str()), prev->header.bulkChunks[chunkIndex], outBytes);
	}

	[[nodiscard]] bool LoadPreviousResult(const char* path, PlacementBakeResult& out)
	{
		PreviousProduct prev{};
		prev.path = path;
		const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(AsU8(path)) };
		if (!header || header->assetTypeId != AssetTypeIds::kPlacedInstances)
		{
			return false;
		}
		prev.header = *header;
		ProductStorage payload{};
		if (!ReadAssetPayload(AsU8(path), *header, payload))
		{
			return false;
		}
		const std::optional<ProductView<PlacementProduct>> view{ ProductView<PlacementProduct>::Open(payload.Bytes()) };
		if (!view)
		{
			return false;
		}
		const std::optional<Span<const PlacementSectorRecord>> sectors{ view->TryResolve(view->Root().sectors) };
		const std::optional<Span<const PlacementTypeRecord>> types{ view->TryResolve(view->Root().types) };
		if (!sectors || !types)
		{
			return false;
		}
		return DecodePlacementProductResult(view->Root(), *sectors, *types, &ReadPreviousChunk, &prev, out);
	}
}

extern "C"
{
	/**
	* 焼き。recipePath = 'PLRC'、terrainCookedPath = cooked 地形 .znasset、ledgerPath = 'PLOV'(null 可)、
	* previousProductPath = 前回の 'PLCD'(null = 全体焼き)、outputPath = 出力 .znasset、occupancyPath = 占有マスク raw
	* (u32 w, u32 h, u8[w×h]。null 可)。assetGuid16 = 出力アセットの Guid(low u64, high u64 LE)。fullBake != 0 で前回結果を無視。
	* rootPatchesPath(末尾・null 可)= 根元パッチ raw(u32 count + {f32 x, f32 z, f32 radius, f32 height, u32 layerIndex}×count。
	* 地形原点基準 m。CollectPlacementRootPatches の Fixed を float へ)。エディタが地形の Patches 層へ書き戻す(§6.3 手順 6)。
	* regionMin/Max(セクタ、両端含む。max < min = 領域なし)= 領域焼き(§8): 前回 product がある時だけ有効で、
	* 領域内の dirty(fullBake != 0 なら領域内全部)+ 依存する相 B 近傍だけを焼き、領域外の dirty は残す。
	* 戻り値: 0 成功 / 1 引数 / 2 レシピ / 3 地形 / 4 台帳 / 5 前回 product / 6 書込。
	*/
	__declspec(dllexport) int ZenBakePlacement(
		const char* recipePath, const char* terrainCookedPath, const char* ledgerPath, const char* previousProductPath,
		const char* outputPath, const char* occupancyPath, const uint8_t* assetGuid16, uint32_t seed, int fullBake,
		uint32_t* outBakedSectors, uint32_t* outInstanceCount, const char* rootPatchesPath,
		int32_t regionMinX, int32_t regionMinZ, int32_t regionMaxX, int32_t regionMaxZ)
	{
		using namespace zen;
		if (recipePath == nullptr || terrainCookedPath == nullptr || outputPath == nullptr || assetGuid16 == nullptr)
		{
			return 1;
		}
		std::vector<std::byte> recipeBytes{};
		std::vector<PlacementLayerDesc> layers{};
		if (!ReadFileBytes(recipePath, recipeBytes) || !ReadPlacementRecipe(Span<const std::byte>{ recipeBytes.data(), recipeBytes.size() }, layers))
		{
			return 2;
		}
		TerrainWorldDataFields fields{};
		Guid terrainGuid{};
		if (!LoadTerrainWorldData(terrainCookedPath, fields, terrainGuid))
		{
			return 3;
		}
		std::vector<PlacementOverride> overrides{};
		if (ledgerPath != nullptr && ledgerPath[0] != '\0')
		{
			std::vector<std::byte> ledgerBytes{};
			if (!ReadFileBytes(ledgerPath, ledgerBytes) || !ReadPlacementOverrides(Span<const std::byte>{ ledgerBytes.data(), ledgerBytes.size() }, overrides))
			{
				return 4;
			}
		}
		PlacementWorldDataView view{};
		BuildView(fields, view);
		PlacementBakeInput input{};
		input.worldData = &view;
		input.layers = Span<const PlacementLayerDesc>{ layers.data(), layers.size() };
		input.overrides = Span<const PlacementOverride>{ overrides.data(), overrides.size() };
		input.seed = seed;

		PlacementBakeResult result{};
		uint32_t baked{ 0 };
		bool incremental{ false };
		PlacementSectorRegion region{};
		region.minX = regionMinX;
		region.minZ = regionMinZ;
		region.maxX = regionMaxX;
		region.maxZ = regionMaxZ;
		const bool regional{ region.IsValid() };
		if ((fullBake == 0 || regional) && previousProductPath != nullptr && previousProductPath[0] != '\0')
		{
			PlacementBakeResult previous{};
			if (!LoadPreviousResult(previousProductPath, previous))
			{
				return 5;
			}
			if (previous.sectorsX == fields.sectorsX && previous.sectorsZ == fields.sectorsZ)
			{
				std::vector<uint32_t> expanded{};
				SelectPlacementBakeSectors(input, previous, region, regional && fullBake != 0, expanded);
				result = std::move(previous);
				BakePlacementSectors(input, Span<const uint32_t>{ expanded.data(), expanded.size() }, result);
				baked = static_cast<uint32_t>(expanded.size());
				incremental = true;
			}
		}
		if (!incremental)
		{
			result = BakePlacementFull(input);
			baked = static_cast<uint32_t>(result.sectors.size());
		}

		Guid assetGuid{};
		std::memcpy(&assetGuid, assetGuid16, sizeof(Guid));
		const PlacementProductBuild build{ WritePlacementProduct(result, input.layers, terrainGuid, fields.originX, fields.originY, fields.originZ, seed) };
		std::vector<Span<const std::byte>> bulk{};
		bulk.reserve(build.bulks.size());
		for (const std::vector<std::byte>& b : build.bulks)
		{
			bulk.push_back(Span<const std::byte>{ b.data(), b.size() });
		}
		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = AssetTypeIds::kPlacedInstances;
		header.schemaVersion = ProductTraits<PlacementProduct>::kVersion;
		header.isProduct = true;
		// ImportMap: 型テーブルのメッシュを Hard 参照に(ロード時の fan-out が閉包へ含める = 結線層は TryGet で観測するだけでよい)。
		for (const PlacementLayerDesc& layer : layers)
		{
			for (const PlacementSpeciesDesc& species : layer.species)
			{
				if (!species.meshGuid.IsValid())
				{
					continue;
				}
				bool seen{ false };
				for (const AssetImportRow& row : header.imports)
				{
					seen = seen || row.guid == species.meshGuid;
				}
				if (!seen)
				{
					AssetImportRow row{};
					row.guid = species.meshGuid;
					row.expectedTypeId = AssetTypeIds::kStaticMesh;
					row.kind = AssetRefKind::Hard;
					header.imports.push_back(row);
				}
			}
		}
		if (!SaveAssetFile(AsU8(outputPath), header, Span<const std::byte>{ build.blob.data(), build.blob.size() },
			Span<const Span<const std::byte>>{ bulk.data(), bulk.size() }))
		{
			return 6;
		}
		if (occupancyPath != nullptr && occupancyPath[0] != '\0')
		{
			std::vector<uint8_t> occupancy{};
			uint32_t ow{}, oh{};
			BuildPlacementOccupancy(result, input.layers, occupancy, ow, oh);
			std::ofstream out{ occupancyPath, std::ios::binary };
			if (!out)
			{
				return 6;
			}
			out.write(reinterpret_cast<const char*>(&ow), 4);
			out.write(reinterpret_cast<const char*>(&oh), 4);
			out.write(reinterpret_cast<const char*>(occupancy.data()), static_cast<std::streamsize>(occupancy.size()));
		}
		if (rootPatchesPath != nullptr && rootPatchesPath[0] != '\0')
		{
			if (!WriteRootPatchesRaw(rootPatchesPath, result, input.layers))
			{
				return 6;
			}
		}
		if (outBakedSectors != nullptr)
		{
			*outBakedSectors = baked;
		}
		if (outInstanceCount != nullptr)
		{
			uint32_t total{ 0 };
			for (const PlacedSectorResult& s : result.sectors)
			{
				total += static_cast<uint32_t>(s.instances.size());
			}
			*outInstanceCount = total;
		}
		return 0;
	}

	/**
	* viability ヒートマップ(§8「バイオームエディタ」の真上地図オーバーレイ)。recipePath = 'PLRC'、terrainCookedPath = cooked 地形、
	* layerIndex = レシピ内のレイヤー index、texelsPerSector = 1 セクタ(128 m)あたりのテクセル数(32 = 4 m。1..256)、
	* outputRawPath = u32 w, u32 h, u16[w×h](行優先 z 外側。焼きと同じ WorldData view を PlacementCook の決定実装で評価)。
	* outOrigin3(float×3。null 可)= 地形原点、outSectorsX/Z(null 可)= セクタ数。テクセル (i, j) の中心 = 原点 + ((i + 0.5) × 128 / tps) m。
	* 戻り値: 0 成功 / 1 引数 / 2 レシピ / 3 地形 / 6 書込。
	*/
	__declspec(dllexport) int ZenPlacementHeatmap(
		const char* recipePath, const char* terrainCookedPath, uint32_t layerIndex, uint32_t texelsPerSector,
		const char* outputRawPath, float* outOrigin3, uint32_t* outSectorsX, uint32_t* outSectorsZ)
	{
		using namespace zen;
		if (recipePath == nullptr || terrainCookedPath == nullptr || outputRawPath == nullptr || texelsPerSector == 0 || texelsPerSector > 256)
		{
			return 1;
		}
		std::vector<std::byte> recipeBytes{};
		std::vector<PlacementLayerDesc> layers{};
		if (!ReadFileBytes(recipePath, recipeBytes) || !ReadPlacementRecipe(Span<const std::byte>{ recipeBytes.data(), recipeBytes.size() }, layers)
			|| layerIndex >= layers.size())
		{
			return 2;
		}
		TerrainWorldDataFields fields{};
		Guid terrainGuid{};
		if (!LoadTerrainWorldData(terrainCookedPath, fields, terrainGuid))
		{
			return 3;
		}
		PlacementWorldDataView view{};
		BuildView(fields, view);
		const PlacementLayerDesc& layer{ layers[layerIndex] };
		const uint32_t w{ fields.sectorsX * texelsPerSector };
		const uint32_t h{ fields.sectorsZ * texelsPerSector };
		std::vector<uint16_t> values(static_cast<size_t>(w) * h, 0);
		const int64_t sectorFixed{ static_cast<int64_t>(kPlacementSectorFixed) };
		for (uint32_t j = 0; j < h; ++j)
		{
			for (uint32_t i = 0; i < w; ++i)
			{
				PlacementViabilityContext ctx{};
				ctx.worldData = &view;
				// テクセル中心(整数演算のみ = 決定経路と同じ丸め規則)。
				ctx.x = static_cast<Fixed>(((2 * static_cast<int64_t>(i) + 1) * sectorFixed) / (2 * static_cast<int64_t>(texelsPerSector)));
				ctx.z = static_cast<Fixed>(((2 * static_cast<int64_t>(j) + 1) * sectorFixed) / (2 * static_cast<int64_t>(texelsPerSector)));
				ctx.noiseSeed = 1;
				values[static_cast<size_t>(j) * w + i] = EvaluatePlacementViability(layer.viability, ctx);
			}
		}
		std::ofstream out{ outputRawPath, std::ios::binary };
		if (!out)
		{
			return 6;
		}
		out.write(reinterpret_cast<const char*>(&w), 4);
		out.write(reinterpret_cast<const char*>(&h), 4);
		out.write(reinterpret_cast<const char*>(values.data()), static_cast<std::streamsize>(values.size() * sizeof(uint16_t)));
		if (!out)
		{
			return 6;
		}
		if (outOrigin3 != nullptr)
		{
			outOrigin3[0] = fields.originX;
			outOrigin3[1] = fields.originY;
			outOrigin3[2] = fields.originZ;
		}
		if (outSectorsX != nullptr)
		{
			*outSectorsX = fields.sectorsX;
		}
		if (outSectorsZ != nullptr)
		{
			*outSectorsZ = fields.sectorsZ;
		}
		return 0;
	}

	/**
	* 焼き product('PLCD')のセクタごとの個体数(§8「バジェット」地図)。counts = u32[capacity](index = sz × sectorsX + sx。
	* null または capacity 不足なら寸法だけ返す)。outOrigin3 = product の地形原点(null 可)。戻り値: 0 成功 / 1 引数 / 5 product。
	*/
	__declspec(dllexport) int ZenReadPlacementSectorCounts(
		const char* productPath, uint32_t* outSectorsX, uint32_t* outSectorsZ, uint32_t* counts, uint32_t capacity, float* outOrigin3)
	{
		using namespace zen;
		if (productPath == nullptr || outSectorsX == nullptr || outSectorsZ == nullptr)
		{
			return 1;
		}
		PlacementBakeResult result{};
		if (!LoadPreviousResult(productPath, result))
		{
			return 5;
		}
		*outSectorsX = result.sectorsX;
		*outSectorsZ = result.sectorsZ;
		if (counts != nullptr && capacity >= result.sectors.size())
		{
			for (uint32_t s = 0; s < result.sectors.size(); ++s)
			{
				counts[s] = static_cast<uint32_t>(result.sectors[s].instances.size());
			}
		}
		if (outOrigin3 != nullptr)
		{
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(AsU8(productPath)) };
			ProductStorage payload{};
			outOrigin3[0] = outOrigin3[1] = outOrigin3[2] = 0.0f;
			if (header && ReadAssetPayload(AsU8(productPath), *header, payload))
			{
				if (const std::optional<ProductView<PlacementProduct>> view{ ProductView<PlacementProduct>::Open(payload.Bytes()) })
				{
					outOrigin3[0] = view->Root().originX;
					outOrigin3[1] = view->Root().originY;
					outOrigin3[2] = view->Root().originZ;
				}
			}
		}
		return 0;
	}

	/**
	* 焼き product('PLCD')のセクタ統計(§8「バジェット」地図)を raw へ書く。レイアウト(LE):
	* u32 'PLST', u32 version(1), u32 sectorsX, u32 sectorsZ, u32 typeCount, f32 originX, f32 originZ, f32 sectorSize,
	* 型 × typeCount { u8[16] meshGuid, u32 layerIndex, u32 speciesIndex, u32 flags },
	* セクタ × (sectorsX × sectorsZ){ u32 count, u32 pinned, u32 essential, u32 perType[typeCount] }(index = sz × sectorsX + sx)。
	* 戻り値: 0 成功 / 1 引数 / 5 product / 6 書込。
	*/
	__declspec(dllexport) int ZenWritePlacementSectorStats(const char* productPath, const char* outputRawPath)
	{
		using namespace zen;
		if (productPath == nullptr || outputRawPath == nullptr)
		{
			return 1;
		}
		PlacementBakeResult result{};
		if (!LoadPreviousResult(productPath, result))
		{
			return 5;
		}
		const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(AsU8(productPath)) };
		ProductStorage payload{};
		if (!header || !ReadAssetPayload(AsU8(productPath), *header, payload))
		{
			return 5;
		}
		const std::optional<ProductView<PlacementProduct>> view{ ProductView<PlacementProduct>::Open(payload.Bytes()) };
		if (!view)
		{
			return 5;
		}
		const std::optional<Span<const PlacementTypeRecord>> types{ view->TryResolve(view->Root().types) };
		if (!types)
		{
			return 5;
		}
		const uint32_t typeCount{ static_cast<uint32_t>(types->size()) };
		const auto typeOf{ [&](const PlacedInstanceResult& instance) -> uint32_t {
			for (uint32_t t = 0; t < typeCount; ++t)
			{
				if ((*types)[t].layerIndex == instance.layerIndex && (*types)[t].speciesIndex == instance.speciesIndex)
				{
					return t;
				}
			}
			return typeCount;
		} };
		std::ofstream out{ outputRawPath, std::ios::binary };
		if (!out)
		{
			return 6;
		}
		const auto writeU32{ [&](const uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); } };
		const auto writeF32{ [&](const float v) { out.write(reinterpret_cast<const char*>(&v), 4); } };
		writeU32(0x54534C50u); // 'PLST'
		writeU32(1u);
		writeU32(result.sectorsX);
		writeU32(result.sectorsZ);
		writeU32(typeCount);
		writeF32(view->Root().originX);
		writeF32(view->Root().originZ);
		writeF32(view->Root().sectorSize);
		for (const PlacementTypeRecord& type : *types)
		{
			out.write(reinterpret_cast<const char*>(&type.meshGuid), sizeof(Guid));
			writeU32(type.layerIndex);
			writeU32(type.speciesIndex);
			writeU32(type.flags);
		}
		std::vector<uint32_t> perType(typeCount, 0);
		for (const PlacedSectorResult& sector : result.sectors)
		{
			uint32_t pinned{ 0 }, essential{ 0 };
			std::fill(perType.begin(), perType.end(), 0u);
			for (const PlacedInstanceResult& instance : sector.instances)
			{
				pinned += (instance.flags & kPlacedFlagPinned) != 0 ? 1u : 0u;
				essential += (instance.flags & kPlacedFlagEssential) != 0 ? 1u : 0u;
				const uint32_t t{ typeOf(instance) };
				if (t < typeCount)
				{
					++perType[t];
				}
			}
			writeU32(static_cast<uint32_t>(sector.instances.size()));
			writeU32(pinned);
			writeU32(essential);
			for (const uint32_t c : perType)
			{
				writeU32(c);
			}
		}
		return out ? 0 : 6;
	}
}
