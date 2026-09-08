// terraincook: エディタの TerrainAsset(.znasset)を読み、runtime 用 cooked .znasset(TerrainProduct)を書き出す。
// 入力: bulk[0] = 高さ生ファイル(EXR or .r16)、bulk[1] = マテリアル ID(R8 生バイト、任意)。
// payload(ZTFS v2)から SectorsX/Z, HeightScale/Offset, SourceFormat, SourceWidth/Height, Origin, Layers[] を直読み。
#include <ZnCore/Memory/Memory.h>
#include <ZnTerrainCook/TerrainProduct.h>
#include <ZnTerrainCook/TerrainBuild.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/FieldTaggedReader.h>

#define CXXOPTS_NO_EXCEPTIONS
#define CXXOPTS_NO_RTTI
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <cxxopts/cxxopts.hpp>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <cfloat>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()

namespace
{
	[[nodiscard]] const char8_t* AsU8(const std::string& s)
	{
		return reinterpret_cast<const char8_t*>(s.c_str());
	}

	[[nodiscard]] zen::Guid GuidFromRef(const zen::FieldTaggedValue* v)
	{
		zen::Guid g{};
		if (v != nullptr) { (void)v->TryGetAssetRef(g.low, g.high); }
		return g;
	}
}

int main(int argc, char** argv)
{
	cxxopts::Options options{ "terraincook", "Zen terrain cooker (TerrainAsset .znasset -> cooked TerrainProduct .znasset)." };
	options.custom_help("[options]");
	options.add_options()
		("in", "Input terrain .znasset (editor source).", cxxopts::value<std::string>(), "path")
		("out", "Output cooked .znasset.", cxxopts::value<std::string>(), "path")
		("h,help", "Show this help.");

	const cxxopts::ParseResult result{ options.parse(argc, argv) };
	if (result.count("help") > 0 || result.count("in") == 0 || result.count("out") == 0)
	{
		std::printf("%s\n", options.help().c_str());
		return result.count("help") > 0 ? 0 : 1;
	}
	const std::string inPath{ result["in"].as<std::string>() };
	const std::string outPath{ result["out"].as<std::string>() };

	const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(AsU8(inPath)) };
	if (!header || header->bulkChunks.empty())
	{
		std::fprintf(stderr, "terraincook: cannot read input or no bulk: %s\n", inPath.c_str());
		return 2;
	}

	// ---- payload(ZTFS v2)からパラメータ ----
	std::vector<std::byte> payload{};
	if (!zen::ReadAssetPayload(AsU8(inPath), *header, payload))
	{
		std::fprintf(stderr, "terraincook: cannot read payload: %s\n", inPath.c_str());
		return 2;
	}
	const std::optional<zen::FieldTaggedValue> root{ zen::ParseFieldTagged(
		zen::Span<const std::byte>{ payload.data(), payload.size() }) };
	if (!root)
	{
		std::fprintf(stderr, "terraincook: payload is not ZTFS v2: %s\n", inPath.c_str());
		return 2;
	}
	int64_t i64{ 0 };
	float f32{ 0.0f };
	// **既定値は C# TerrainAsset と一致させる**: ZTFS は既定値と等しいフィールドを省略する(疎)ため、
	// 未出現 = C# 側の既定(SourceFormat=R16 / HeightScale=100 / Sectors=0=自動)を意味する。
	uint32_t sectorsX{ 0 }, sectorsZ{ 0 }, sourceWidth{ 0 }, sourceHeight{ 0 };
	uint32_t sourceFormat{ static_cast<uint32_t>(zen::TerrainSourceFormat::R16) };
	float heightScale{ 100.0f }, heightOffset{ 0.0f };
	float origin[3]{ 0.0f, 0.0f, 0.0f };
	if (root->TryGetInt(u8"SectorsX", i64)) sectorsX = static_cast<uint32_t>(i64);
	if (root->TryGetInt(u8"SectorsZ", i64)) sectorsZ = static_cast<uint32_t>(i64);
	if (root->TryGetInt(u8"SourceWidth", i64)) sourceWidth = static_cast<uint32_t>(i64);
	if (root->TryGetInt(u8"SourceHeight", i64)) sourceHeight = static_cast<uint32_t>(i64);
	if (root->TryGetInt(u8"SourceFormat", i64)) sourceFormat = static_cast<uint32_t>(i64);
	if (root->TryGetFloat(u8"HeightScale", f32)) heightScale = f32;
	if (root->TryGetFloat(u8"HeightOffset", f32)) heightOffset = f32;
	if (root->TryGetFloat(u8"OriginX", f32)) origin[0] = f32;
	if (root->TryGetFloat(u8"OriginY", f32)) origin[1] = f32;
	if (root->TryGetFloat(u8"OriginZ", f32)) origin[2] = f32;

	std::vector<zen::TerrainLayerRecord> layers{};
	if (const zen::FieldTaggedValue* arr{ root->Field(u8"Layers") })
	{
		for (const zen::FieldTaggedValue& item : arr->Items())
		{
			if (layers.size() >= zen::kTerrainMaxLayers) break;
			zen::TerrainLayerRecord layer{};
			layer.albedo = GuidFromRef(item.Field(u8"Albedo"));
			layer.normal = GuidFromRef(item.Field(u8"Normal"));
			layer.arm = GuidFromRef(item.Field(u8"Arm"));
			if (item.TryGetFloat(u8"TilingMeters", f32)) layer.tilingMeters = f32;
			if (item.TryGetFloat(u8"HeightBlendSharpness", f32)) layer.heightBlendSharpness = f32;
			if (item.TryGetFloat(u8"CoverageSlopeStartDeg", f32)) layer.coverageSlopeStartDeg = f32;
			if (item.TryGetFloat(u8"CoverageSlopeEndDeg", f32)) layer.coverageSlopeEndDeg = f32;
			if (item.TryGetFloat(u8"CoverageHeightStart", f32)) layer.coverageHeightStart = f32;
			if (item.TryGetFloat(u8"CoverageHeightEnd", f32)) layer.coverageHeightEnd = f32;
			if (item.TryGetFloat(u8"CoverageStrength", f32)) layer.coverageStrength = f32;
			layers.push_back(layer);
		}
	}

	// ---- 高さソースのデコード ----
	std::vector<std::byte> sourceBytes{};
	if (!zen::ReadAssetBulkChunk(AsU8(inPath), header->bulkChunks[0], sourceBytes))
	{
		std::fprintf(stderr, "terraincook: cannot read height source bulk: %s\n", inPath.c_str());
		return 3;
	}
	uint32_t width{ 0 }, height{ 0 };
	std::vector<float> heights{};
	if (!zen::DecodeTerrainHeightSource(
			zen::Span<const std::byte>{ sourceBytes.data(), sourceBytes.size() },
			static_cast<zen::TerrainSourceFormat>(sourceFormat), sourceWidth, sourceHeight, width, height, heights))
	{
		std::fprintf(stderr, "terraincook: cannot decode height source (format=%u size=%ux%u bytes=%zu): %s\n",
			sourceFormat, sourceWidth, sourceHeight, sourceBytes.size(), inPath.c_str());
		std::fprintf(stderr, "terraincook: payload fields:");
		for (const auto& [name, value] : root->Fields())
		{
			std::fprintf(stderr, " %s(wire=%u)", reinterpret_cast<const char*>(name.c_str()), static_cast<unsigned>(value.Wire()));
		}
		std::fprintf(stderr, "\n");
		return 4;
	}
	// 実高さ(m)= offset + v * scale(EXR/R16 とも同じ式。EXR がメートル直書きなら scale=1/offset=0)。
	for (float& h : heights)
	{
		if (h < FLT_MAX) h = heightOffset + h * heightScale;
	}

	// セクタ数: 0 = 自動(ソース寸法から ceil((n-1)/256))。
	if (sectorsX == 0) sectorsX = zen::TerrainSectorsForSamples(width);
	if (sectorsZ == 0) sectorsZ = zen::TerrainSectorsForSamples(height);

	// ---- マテリアル ID(任意。bulk[1] = PNG。寸法はソースと一致していること)----
	std::vector<std::byte> materialBytes{};
	std::vector<uint8_t> materialDecoded{};
	const uint8_t* materialIds{ nullptr };
	if (header->bulkChunks.size() >= 2 && zen::ReadAssetBulkChunk(AsU8(inPath), header->bulkChunks[1], materialBytes))
	{
		uint32_t mw{ 0 }, mh{ 0 };
		if (zen::DecodeTerrainMaterialIdSource(
				zen::Span<const std::byte>{ materialBytes.data(), materialBytes.size() }, mw, mh, materialDecoded)
			&& mw == width && mh == height)
		{
			materialIds = materialDecoded.data();
		}
		else
		{
			std::fprintf(stderr, "terraincook: material id map ignored (not a PNG or size %ux%u != %ux%u)\n", mw, mh, width, height);
		}
	}

	// ---- ノード構築 ----
	const zen::TerrainNodeBuild build{ zen::BuildTerrainNodes(
		heights.data(), width, height, materialIds, sectorsX, sectorsZ, zen::kTerrainLodCount) };

	// 量子化パラメータは全体 min/max(product の heightOffset/Scale。ソースの値とは別物)。
	float globalMin{ 0.0f }, globalMax{ 0.0f };
	zen::ComputeTerrainHeightRange(zen::Span<const float>{ heights.data(), heights.size() }, globalMin, globalMax);
	const float quantOffset{ globalMin };
	const float quantScale{ (std::max)(globalMax - globalMin, 1.0e-3f) };

	// ---- bulk 組み立て(node 順に height[, material] → 最後に physics)----
	std::vector<zen::TerrainNodeRecord> nodes{ build.nodes };
	std::vector<std::vector<std::byte>> bulkStorage{};
	bulkStorage.reserve(nodes.size() * 2 + 1);
	for (size_t i = 0; i < nodes.size(); ++i)
	{
		std::vector<uint16_t> q{};
		float mn{ 0.0f }, mx{ 0.0f };
		zen::QuantizeTerrainHeights(
			zen::Span<const float>{ build.nodeHeights[i].data(), build.nodeHeights[i].size() },
			quantOffset, quantScale, q, mn, mx);
		nodes[i].heightChunk = static_cast<uint32_t>(bulkStorage.size());
		bulkStorage.emplace_back(reinterpret_cast<const std::byte*>(q.data()),
			reinterpret_cast<const std::byte*>(q.data()) + q.size() * sizeof(uint16_t));
		if (!build.nodeMaterials.empty() && !build.nodeMaterials[i].empty())
		{
			nodes[i].materialChunk = static_cast<uint32_t>(bulkStorage.size());
			const auto& m{ build.nodeMaterials[i] };
			bulkStorage.emplace_back(reinterpret_cast<const std::byte*>(m.data()),
				reinterpret_cast<const std::byte*>(m.data()) + m.size());
		}
	}
	// physics = LOD0 ノード(先頭 rootCount の後ろではなく lod==0 の record)を採番順に連結した float32。
	std::vector<std::byte> physics{};
	for (size_t i = 0; i < nodes.size(); ++i)
	{
		if (nodes[i].lod != 0) continue;
		const auto& h{ build.nodeHeights[i] };
		physics.insert(physics.end(), reinterpret_cast<const std::byte*>(h.data()),
			reinterpret_cast<const std::byte*>(h.data()) + h.size() * sizeof(float));
	}
	const uint32_t physicsChunk{ static_cast<uint32_t>(bulkStorage.size()) };
	bulkStorage.push_back(std::move(physics));

	std::vector<zen::Span<const std::byte>> bulks{};
	bulks.reserve(bulkStorage.size());
	for (const auto& b : bulkStorage) bulks.emplace_back(b.data(), b.size());

	zen::TerrainProductWriteDesc desc{};
	desc.root.originX = origin[0];
	desc.root.originY = origin[1];
	desc.root.originZ = origin[2];
	desc.root.sampleSpacing = zen::kTerrainSampleSpacingMeters;
	desc.root.samplesPerNode = zen::kTerrainSamplesPerNode;
	desc.root.heightOffset = quantOffset;
	desc.root.heightScale = quantScale;
	desc.root.sectorsX = sectorsX;
	desc.root.sectorsZ = sectorsZ;
	desc.root.lodCount = zen::kTerrainLodCount;
	desc.root.physicsChunk = physicsChunk;
	desc.root.rootCount = build.rootCount;
	desc.nodes = zen::Span<const zen::TerrainNodeRecord>{ nodes.data(), nodes.size() };
	desc.layers = zen::Span<const zen::TerrainLayerRecord>{ layers.data(), layers.size() };
	desc.bulkChunks = zen::Span<const zen::Span<const std::byte>>{ bulks.data(), bulks.size() };
	if (!zen::WriteTerrainProduct(AsU8(outPath), header->assetGuid, desc))
	{
		std::fprintf(stderr, "terraincook: write failed: %s\n", outPath.c_str());
		return 5;
	}
	std::printf("terraincook: %s -> %s (%ux%u src, %ux%u sectors, %zu nodes, %zu layers, range %.2f..%.2f)\n",
		inPath.c_str(), outPath.c_str(), width, height, sectorsX, sectorsZ, nodes.size(), layers.size(),
		globalMin, globalMax);
	return 0;
}
