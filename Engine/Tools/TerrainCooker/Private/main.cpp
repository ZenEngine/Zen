// terraincook: エディタの TerrainAsset(.znasset)を読み、runtime 用 cooked .znasset(TerrainProduct)を書き出す。
// 入力: bulk "SourceFile" = 高さ生ファイル(EXR or .r16)、"MaterialIdFile" = マテリアル ID(PNG、任意)。
// payload(ZTFS v2)から SectorsX/Z, HeightScale/Offset, SourceFormat, SourceWidth/Height, Origin, Layers[],
// EditLayers[] / Patches[] / Splines[] / WorldData 定数を直読みし、ノード構築の前に全体場へ合成する。
// 決定性: 編集層の合成・WorldData 派生層は GPU/差分更新とバイト一致する契約なので /fp:fast を TU 単位で外す。
#pragma float_control(precise, on)
#pragma fp_contract(off)
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Math/MathUtility.h> // Math::DegreesToRadians(角度変換の正典)
#include <ZnTerrainCook/TerrainProduct.h>
#include <ZnTerrainCook/TerrainBuild.h>
#include <ZnTerrainCook/WorldDataBuild.h>
#include <ZnTerrainCook/EditLayerCompose.h>
#include <ZnTerrainCook/TerrainPatch.h>
#include <ZnTerrainCook/FlowBuild.h>
#include <ZnTerrainCook/OcclusionBuild.h>
#include <ZnTerrainCook/DistanceField.h>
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

#include <algorithm>
#include <cstring>
#include <cfloat>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

// EXE のモジュール宣言(メモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_APPLICATION(TerrainCooker)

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

	/** C# TerrainSplineKind と同値(Docs/Design/ProceduralLandscape.md §3.1 Spline。Road/Water は距離場の種になる)。 */
	enum class CookSplineKind : uint32_t
	{
		Generic = 0,
		Road = 1,
		Water = 2,
	};

	/** payload の Splines[] 1 本(点列の所有 + 種別)。TerrainSplineDesc は点列の Span を持つだけなので別に所有する。 */
	struct CookSpline final
	{
		std::vector<zen::TerrainSplinePoint> points{};
		zen::TerrainSplineDesc desc{};
		CookSplineKind kind{ CookSplineKind::Generic };
		/** 描く先の Splines 層(EditLayers[i].Id)。hasLayer=false = 全ての Splines 層(旧データ互換)。§13.2 */
		bool hasLayer{ false };
		std::byte layerId[16]{};
		/** true = 点の height はオフセット。層を生成するときにその場所の高さ(下位層の合成)を足す(§13.8 地形に沿う)。 */
		bool followTerrain{ false };
	};

	/** 名前付き bulk を読む(無い / 短い = nullptr)。読んだバイト列は storage が所有する。 */
	[[nodiscard]] const std::byte* ReadNamedBulk(
		const std::string& inPath, const zen::AssetFileHeader& header, const char* name, size_t minBytes,
		std::vector<std::vector<std::byte>>& storage)
	{
		const size_t chunk{ header.FindBulkChunk(reinterpret_cast<const char8_t*>(name)) };
		if (chunk == static_cast<size_t>(-1)) return nullptr;
		std::vector<std::byte> bytes{};
		if (!zen::ReadAssetBulkChunk(AsU8(inPath), header.bulkChunks[chunk], bytes) || bytes.size() < minBytes)
		{
			return nullptr; // 空 = 寄与なし / 寸法不一致 = 無視
		}
		storage.push_back(std::move(bytes));
		return storage.back().data();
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
	bool b1{ false };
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
	// WorldData 定数(ProceduralLandscape.md §4.1。C# TerrainAsset の既定と一致)。
	bool seaLevelEnabled{ false };
	float seaLevel{ 0.0f };
	uint32_t occlusionDirections{ 8 };
	float occlusionScanRange{ 32.0f };
	float roadDistanceRange{ 64.0f };
	float waterDistanceRange{ 64.0f };
	if (root->TryGetBool(u8"SeaLevelEnabled", b1)) seaLevelEnabled = b1;
	if (root->TryGetFloat(u8"SeaLevel", f32)) seaLevel = f32;
	if (root->TryGetInt(u8"OcclusionDirections", i64)) occlusionDirections = static_cast<uint32_t>((std::max)(i64, int64_t{ 1 }));
	if (root->TryGetFloat(u8"OcclusionScanRange", f32)) occlusionScanRange = f32;
	if (root->TryGetFloat(u8"RoadDistanceRange", f32)) roadDistanceRange = f32;
	if (root->TryGetFloat(u8"WaterDistanceRange", f32)) waterDistanceRange = f32;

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

	// ---- bulk の名前解決(C# は宣言パスの ordinal 順で並べる = "MaterialIdFile" が "SourceFile" より先に
	//      来る。BulkNames が無い旧ファイルだけ位置 [0]=高さ / [1]=ID にフォールバック)----
	const auto bulkIndexOf{ [&](std::u8string_view name, size_t fallback) -> size_t {
		if (header->bulkNames.empty()) return fallback < header->bulkChunks.size() ? fallback : static_cast<size_t>(-1);
		return header->FindBulkChunk(name);
	} };
	const size_t sourceChunk{ bulkIndexOf(u8"SourceFile", 0) };
	const size_t materialChunk{ bulkIndexOf(u8"MaterialIdFile", 1) };
	if (sourceChunk == static_cast<size_t>(-1))
	{
		std::fprintf(stderr, "terraincook: height source bulk (SourceFile) not found: %s\n", inPath.c_str());
		return 2;
	}

	// ---- 高さソースのデコード ----
	std::vector<std::byte> sourceBytes{};
	if (!zen::ReadAssetBulkChunk(AsU8(inPath), header->bulkChunks[sourceChunk], sourceBytes))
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
	const size_t texels{ static_cast<size_t>(width) * height };
	constexpr float kSpacing{ zen::kTerrainSampleSpacingMeters };

	// セクタ数: 0 = 自動(ソース寸法から ceil((n-1)/256))。
	if (sectorsX == 0) sectorsX = zen::TerrainSectorsForSamples(width);
	if (sectorsZ == 0) sectorsZ = zen::TerrainSectorsForSamples(height);

	// ---- マテリアル ID(任意。bulk "MaterialIdFile" = PNG。寸法はソースと一致していること)----
	std::vector<std::byte> materialBytes{};
	std::vector<uint8_t> materialDecoded{};
	const uint8_t* materialIds{ nullptr };
	if (materialChunk != static_cast<size_t>(-1) && zen::ReadAssetBulkChunk(AsU8(inPath), header->bulkChunks[materialChunk], materialBytes))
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

	// ---- パッチ / スプライン(ProceduralLandscape.md §3.1。座標は地形原点からの m → テクセルへ換算)----
	// 既定値は C# TerrainPatch / TerrainSpline / TerrainSplinePoint と一致(疎な ZTFS)。
	std::vector<zen::TerrainPatchDesc> patches{};
	if (const zen::FieldTaggedValue* arr{ root->Field(u8"Patches") })
	{
		for (const zen::FieldTaggedValue& item : arr->Items())
		{
			zen::TerrainPatchDesc p{};
			float centerX{ 0.0f }, centerZ{ 0.0f }, halfX{ 8.0f }, halfZ{ 8.0f }, rotationDeg{ 0.0f }, corner{ 0.0f };
			p.falloff = 0.25f;
			if (item.TryGetInt(u8"Shape", i64)) p.shape = static_cast<zen::TerrainPatchShape>(i64);
			if (item.TryGetFloat(u8"CenterX", f32)) centerX = f32;
			if (item.TryGetFloat(u8"CenterZ", f32)) centerZ = f32;
			if (item.TryGetFloat(u8"HalfSizeX", f32)) halfX = f32;
			if (item.TryGetFloat(u8"HalfSizeZ", f32)) halfZ = f32;
			if (item.TryGetFloat(u8"RotationDeg", f32)) rotationDeg = f32;
			if (item.TryGetFloat(u8"CornerRadius", f32)) corner = f32;
			if (item.TryGetFloat(u8"Falloff", f32)) p.falloff = f32;
			if (item.TryGetInt(u8"Blend", i64)) p.blend = static_cast<zen::TerrainPatchBlend>(i64);
			if (item.TryGetInt(u8"Priority", i64)) p.priority = static_cast<int32_t>(i64);
			if (item.TryGetFloat(u8"HeightValue", f32)) p.heightValue = f32;
			if (item.TryGetInt(u8"MaterialId", i64)) p.materialId = static_cast<uint8_t>(std::clamp<int64_t>(i64, 0, 255));
			if (item.TryGetFloat(u8"WeightScale", f32)) p.weightScale = f32;
			p.centerX = centerX / kSpacing;
			p.centerZ = centerZ / kSpacing;
			p.halfSizeX = halfX / kSpacing;
			p.halfSizeZ = halfZ / kSpacing;
			p.cornerRadius = corner / kSpacing;
			p.rotationRadians = zen::Math::DegreesToRadians(rotationDeg);
			patches.push_back(p);
		}
	}
	std::vector<CookSpline> splines{};
	if (const zen::FieldTaggedValue* arr{ root->Field(u8"Splines") })
	{
		splines.reserve(arr->Items().size());
		for (const zen::FieldTaggedValue& item : arr->Items())
		{
			CookSpline s{};
			if (item.TryGetInt(u8"Kind", i64)) s.kind = static_cast<CookSplineKind>(i64);
			if (item.TryGetBool(u8"Closed", b1)) s.desc.closed = b1;
			if (item.TryGetBool(u8"FollowTerrain", b1)) s.followTerrain = b1;
			if (item.TryGetInt(u8"Blend", i64)) s.desc.blend = static_cast<zen::TerrainPatchBlend>(i64);
			if (item.TryGetInt(u8"Priority", i64)) s.desc.priority = static_cast<int32_t>(i64);
			if (item.TryGetInt(u8"MaterialId", i64)) s.desc.materialId = static_cast<uint8_t>(std::clamp<int64_t>(i64, 0, 255));
			if (const zen::FieldTaggedValue* lid{ item.Field(u8"LayerId") })
			{
				std::byte g[16]{};
				if (lid->TryGetGuidBytes(g))
				{
					bool any{ false };
					for (const std::byte b : g) any = any || (b != std::byte{ 0 });
					if (any) { s.hasLayer = true; std::memcpy(s.layerId, g, 16); }
				}
			}
			if (const zen::FieldTaggedValue* pts{ item.Field(u8"Points") })
			{
				for (const zen::FieldTaggedValue& pt : pts->Items())
				{
					zen::TerrainSplinePoint q{};
					float x{ 0.0f }, z{ 0.0f }, halfWidth{ 2.0f }, shoulder{ 1.0f };
					if (pt.TryGetFloat(u8"X", f32)) x = f32;
					if (pt.TryGetFloat(u8"Z", f32)) z = f32;
					if (pt.TryGetFloat(u8"HalfWidth", f32)) halfWidth = f32;
					if (pt.TryGetFloat(u8"Height", f32)) q.height = f32;
					if (pt.TryGetFloat(u8"Shoulder", f32)) shoulder = f32;
					if (pt.TryGetFloat(u8"EmbankmentDrop", f32)) q.embankmentDrop = f32;
					q.x = x / kSpacing;
					q.z = z / kSpacing;
					q.halfWidth = halfWidth / kSpacing;
					q.shoulder = shoulder / kSpacing;
					s.points.push_back(q);
				}
			}
			if (s.points.empty()) continue;
			splines.push_back(std::move(s));
		}
		for (CookSpline& s : splines)
		{
			s.desc.points = zen::Span<const zen::TerrainSplinePoint>{ s.points.data(), s.points.size() };
		}
	}
	std::vector<zen::TerrainSplineDesc> splineDescs{}, roadDescs{}, waterDescs{};
	for (const CookSpline& s : splines)
	{
		splineDescs.push_back(s.desc);
		if (s.kind == CookSplineKind::Road) roadDescs.push_back(s.desc);
		if (s.kind == CookSplineKind::Water) waterDescs.push_back(s.desc);
	}
	const bool anyPatchMaterial{ std::any_of(patches.begin(), patches.end(),
		[](const zen::TerrainPatchDesc& p) { return p.materialId != zen::kTerrainPatchNoMaterial; }) };
	const bool anySplineMaterial{ std::any_of(splines.begin(), splines.end(),
		[](const CookSpline& s) { return s.desc.materialId != zen::kTerrainPatchNoMaterial; }) };

	// ---- 編集レイヤースタックの合成(ProceduralLandscape.md §3.2。EditLayerCompose.h が単一真実)----
	// payload の EditLayers[i] ↔ bulk "EditLayerHeightDeltas[iii]" / "EditLayerMaterialIds[iii]" / "EditLayerMaterialWeights[iii]"。
	// Kind: Paint / Procedural = 保存された差分をそのまま(Procedural は侵食/外部ツールの出力を bulk に持つだけ)。
	//       Patches / Splines = 生成層: その位置までの合成結果をベースに RasterizeTerrainPatchLayer で差分を作る
	//       (層ごとに逐次合成する = 一括合成と同じ演算列でバイト一致)。
	std::vector<std::vector<std::byte>> bulkScratch{};
	std::vector<uint8_t> composedIds{};
	uint32_t editLayerCount{ 0 }, generatedLayerCount{ 0 };
	if (const zen::FieldTaggedValue* arr{ root->Field(u8"EditLayers") })
	{
		// ID 出力の有無を先に決める(無ければ materialChunk を持たない = 従来どおり)。
		bool anyIds{ materialIds != nullptr };
		{
			size_t li{ 0 };
			for (const zen::FieldTaggedValue& item : arr->Items())
			{
				uint32_t kind{ static_cast<uint32_t>(zen::TerrainEditLayerKind::Paint) };
				if (item.TryGetInt(u8"Kind", i64)) kind = static_cast<uint32_t>(i64);
				char name[64]{};
				std::snprintf(name, sizeof(name), "EditLayerMaterialIds[%03zu]", li);
				const size_t chunk{ header->FindBulkChunk(reinterpret_cast<const char8_t*>(name)) };
				if (chunk != static_cast<size_t>(-1) && header->bulkChunks[chunk].size >= texels) anyIds = true;
				if (kind == static_cast<uint32_t>(zen::TerrainEditLayerKind::Patches) && anyPatchMaterial) anyIds = true;
				if (kind == static_cast<uint32_t>(zen::TerrainEditLayerKind::Splines) && anySplineMaterial) anyIds = true;
				++li;
			}
		}
		if (anyIds)
		{
			composedIds.assign(texels, 0);
			if (materialIds != nullptr) std::memcpy(composedIds.data(), materialIds, texels);
			materialIds = composedIds.data();
		}
		size_t layerIndex{ 0 };
		for (const zen::FieldTaggedValue& item : arr->Items())
		{
			zen::TerrainEditLayerInput layer{};
			uint32_t kind{ static_cast<uint32_t>(zen::TerrainEditLayerKind::Paint) };
			if (item.TryGetInt(u8"Kind", i64)) kind = static_cast<uint32_t>(i64);
			if (item.TryGetBool(u8"Visible", b1)) layer.visible = b1;
			if (item.TryGetFloat(u8"HeightAlpha", f32)) layer.heightAlpha = f32;
			if (item.TryGetFloat(u8"WeightAlpha", f32)) layer.weightAlpha = f32;
			if (item.TryGetFloat(u8"HeightUnit", f32)) layer.heightUnit = f32;
			std::vector<int16_t> genDelta{};
			std::vector<uint8_t> genIds{}, genWeights{};
			bulkScratch.clear();
			const bool generated{ kind == static_cast<uint32_t>(zen::TerrainEditLayerKind::Patches)
				|| kind == static_cast<uint32_t>(zen::TerrainEditLayerKind::Splines) };
			if (generated)
			{
				if (layer.visible)
				{
					const bool isPatches{ kind == static_cast<uint32_t>(zen::TerrainEditLayerKind::Patches) };
					const zen::Span<const zen::TerrainPatchDesc> ps{ isPatches ? patches.data() : nullptr, isPatches ? patches.size() : 0 };
					// Splines 層: LayerId で束縛されたスプラインはその層だけに、束縛なしは全 Splines 層に描く(§13.2)。
					std::vector<zen::TerrainSplineDesc> layerSplines{};
					std::vector<std::vector<zen::TerrainSplinePoint>> followPoints{}; // 地形に沿うスプラインの解決済み点列(この層の合成前の高さ)
					if (!isPatches)
					{
						std::byte layerGuid[16]{};
						const zen::FieldTaggedValue* idField{ item.Field(u8"Id") };
						const bool hasId{ idField != nullptr && idField->TryGetGuidBytes(layerGuid) };
						// その場所の高さ(バイリニア。穴は近傍の有効値、全部穴なら 0)。
						const auto baseHeightAt{ [&](const float x, const float z) -> float {
							const float cx{ std::clamp(x, 0.0f, static_cast<float>(width - 1)) };
							const float cz{ std::clamp(z, 0.0f, static_cast<float>(height - 1)) };
							const uint32_t x0{ static_cast<uint32_t>(cx) }, z0{ static_cast<uint32_t>(cz) };
							const uint32_t x1{ (std::min)(x0 + 1u, width - 1u) }, z1{ (std::min)(z0 + 1u, height - 1u) };
							const float tx{ cx - static_cast<float>(x0) }, tz{ cz - static_cast<float>(z0) };
							const float samples[4]{ heights[z0 * width + x0], heights[z0 * width + x1], heights[z1 * width + x0], heights[z1 * width + x1] };
							const float weights[4]{ (1.0f - tx) * (1.0f - tz), tx * (1.0f - tz), (1.0f - tx) * tz, tx * tz };
							float sum{ 0.0f }, weightSum{ 0.0f };
							for (int k = 0; k < 4; ++k)
							{
								if (samples[k] < FLT_MAX) { sum += samples[k] * weights[k]; weightSum += weights[k]; }
							}
							return weightSum > 0.0f ? sum / weightSum : 0.0f;
						} };
						followPoints.reserve(splines.size());
						for (const CookSpline& s : splines)
						{
							if (s.hasLayer && !(hasId && std::memcmp(s.layerId, layerGuid, 16) == 0)) continue;
							if (!s.followTerrain)
							{
								layerSplines.push_back(s.desc);
								continue;
							}
							std::vector<zen::TerrainSplinePoint> resolved{ s.points };
							for (zen::TerrainSplinePoint& q : resolved)
							{
								q.height += baseHeightAt(q.x, q.z);
							}
							followPoints.push_back(std::move(resolved));
							zen::TerrainSplineDesc desc{ s.desc };
							desc.points = zen::Span<const zen::TerrainSplinePoint>{ followPoints.back().data(), followPoints.back().size() };
							layerSplines.push_back(desc);
						}
					}
					const zen::Span<const zen::TerrainSplineDesc> ss{ isPatches ? nullptr : layerSplines.data(), isPatches ? 0 : layerSplines.size() };
					const bool hasMaterial{ isPatches ? anyPatchMaterial : anySplineMaterial };
					genDelta.assign(texels, 0);
					if (hasMaterial) { genIds.assign(texels, 0); genWeights.assign(texels, 0); }
					zen::RasterizeTerrainPatchLayer(heights.data(), width, height, ps, ss, layer.heightUnit,
						genDelta.data(), hasMaterial ? genIds.data() : nullptr, hasMaterial ? genWeights.data() : nullptr);
					layer.heightDelta = genDelta.data();
					layer.materialId = hasMaterial ? genIds.data() : nullptr;
					layer.materialWeight = hasMaterial ? genWeights.data() : nullptr;
					++generatedLayerCount;
				}
			}
			else
			{
				char name[64]{};
				const auto readLayerBulk{ [&](const char* prefix, size_t elementSize) -> const std::byte* {
					std::snprintf(name, sizeof(name), "%s[%03zu]", prefix, layerIndex);
					return ReadNamedBulk(inPath, *header, name, texels * elementSize, bulkScratch);
				} };
				layer.heightDelta = reinterpret_cast<const int16_t*>(readLayerBulk("EditLayerHeightDeltas", 2));
				layer.materialId = reinterpret_cast<const uint8_t*>(readLayerBulk("EditLayerMaterialIds", 1));
				layer.materialWeight = reinterpret_cast<const uint8_t*>(readLayerBulk("EditLayerMaterialWeights", 1));
			}
			// 1 層ずつ in-place 合成(高さ h = h + scale × delta、ID は重みで置換。一括合成と同じ演算列)。
			zen::ComposeTerrainEditLayers(heights.data(), materialIds, width, height,
				zen::Span<const zen::TerrainEditLayerInput>{ &layer, 1 },
				heights.data(), anyIds ? composedIds.data() : nullptr);
			++layerIndex;
		}
		editLayerCount = static_cast<uint32_t>(layerIndex);
	}

	// ---- ノード構築 ----
	const zen::TerrainNodeBuild build{ zen::BuildTerrainNodes(
		heights.data(), width, height, materialIds, sectorsX, sectorsZ, zen::kTerrainLodCount) };

	// ---- WorldData(ProceduralLandscape.md §4.1)= 全体場で計算してからノードへスライス/間引き(セクタ境界が構造的に一致)----
	// 各層は 0.5 m 格子の u8 全体場に揃えてから同じ規則でノード化する(粗い層は最近傍で持ち上げる)。
	std::vector<uint8_t> fields[zen::kTerrainWorldDataLayerCount]{};
	const auto fieldOf{ [&](zen::TerrainWorldDataLayer l) -> std::vector<uint8_t>& { return fields[static_cast<uint32_t>(l)]; } };
	// Slope / Curvature(局所・0.5 m)。
	fieldOf(zen::TerrainWorldDataLayer::Slope).resize(texels);
	fieldOf(zen::TerrainWorldDataLayer::Curvature).resize(texels);
	zen::BuildTerrainWorldDataField(heights.data(), width, height, kSpacing,
		fieldOf(zen::TerrainWorldDataLayer::Slope).data(), fieldOf(zen::TerrainWorldDataLayer::Curvature).data());
	// Flow(大域・4 m = factor 8 の箱平均で全体計算 → 最近傍で持ち上げ)。
	{
		constexpr uint32_t kFlowFactor{ 8 };
		std::vector<float> coarse{};
		uint32_t cw{ 0 }, ch{ 0 };
		zen::DownsampleHeightField(heights.data(), width, height, kFlowFactor, coarse, cw, ch);
		std::vector<uint8_t> flow(static_cast<size_t>(cw) * ch);
		zen::BuildTerrainFlow(coarse.data(), cw, ch, flow.data());
		zen::UpsampleNearest(flow.data(), cw, ch, kFlowFactor, width, height, fieldOf(zen::TerrainWorldDataLayer::Flow));
	}
	// Occlusion(有限範囲・2 m = factor 4。走査距離 = 層定数 OcclusionScanRange)。
	{
		constexpr uint32_t kOcclusionFactor{ 4 };
		std::vector<float> coarse{};
		uint32_t cw{ 0 }, ch{ 0 };
		zen::DownsampleHeightField(heights.data(), width, height, kOcclusionFactor, coarse, cw, ch);
		zen::TerrainOcclusionParams params{};
		params.directionCount = occlusionDirections;
		params.scanRangeMeters = occlusionScanRange;
		std::vector<uint8_t> occ(static_cast<size_t>(cw) * ch);
		zen::BuildTerrainOcclusion(coarse.data(), cw, ch, kSpacing * static_cast<float>(kOcclusionFactor), params, occ.data());
		zen::UpsampleNearest(occ.data(), cw, ch, kOcclusionFactor, width, height, fieldOf(zen::TerrainWorldDataLayer::Occlusion));
	}
	// Distance: Road(道路スプラインの占有 → R 打ち切り厳密 EDT・Log)。
	if (!roadDescs.empty())
	{
		std::vector<uint8_t> mask(texels, 0);
		zen::RasterizeSplineMask(width, height, zen::Span<const zen::TerrainSplineDesc>{ roadDescs.data(), roadDescs.size() }, mask.data());
		fieldOf(zen::TerrainWorldDataLayer::DistanceRoad).resize(texels);
		zen::BuildTruncatedEdt(mask.data(), width, height, kSpacing, roadDistanceRange,
			fieldOf(zen::TerrainWorldDataLayer::DistanceRoad).data(), zen::TerrainDistanceEncoding::Log);
	}
	// Distance: Water(海面以下 ∪ 水スプライン → EDT・Log)。
	if (seaLevelEnabled || !waterDescs.empty())
	{
		std::vector<uint8_t> mask(texels, 0);
		if (!waterDescs.empty())
		{
			zen::RasterizeSplineMask(width, height, zen::Span<const zen::TerrainSplineDesc>{ waterDescs.data(), waterDescs.size() }, mask.data());
		}
		if (seaLevelEnabled)
		{
			for (size_t i = 0; i < texels; ++i)
			{
				if (heights[i] < FLT_MAX && heights[i] <= seaLevel) mask[i] = 1;
			}
		}
		fieldOf(zen::TerrainWorldDataLayer::DistanceWater).resize(texels);
		zen::BuildTruncatedEdt(mask.data(), width, height, kSpacing, waterDistanceRange,
			fieldOf(zen::TerrainWorldDataLayer::DistanceWater).data(), zen::TerrainDistanceEncoding::Log);
	}
	// Paint0..3 / Biome = 入力 bulk をそのまま(ソース解像度 u8。無ければ層なし)。
	{
		std::vector<std::vector<std::byte>> storage{};
		const auto copyField{ [&](const char* name, zen::TerrainWorldDataLayer l) {
			const std::byte* bytes{ ReadNamedBulk(inPath, *header, name, texels, storage) };
			if (bytes == nullptr) return;
			fieldOf(l).assign(reinterpret_cast<const uint8_t*>(bytes), reinterpret_cast<const uint8_t*>(bytes) + texels);
		} };
		copyField("WorldDataPaint[000]", zen::TerrainWorldDataLayer::Paint0);
		copyField("WorldDataPaint[001]", zen::TerrainWorldDataLayer::Paint1);
		copyField("WorldDataPaint[002]", zen::TerrainWorldDataLayer::Paint2);
		copyField("WorldDataPaint[003]", zen::TerrainWorldDataLayer::Paint3);
		copyField("BiomeIds", zen::TerrainWorldDataLayer::BiomeId);
		copyField("BiomeWeights", zen::TerrainWorldDataLayer::BiomeWeight);
		// 配置占有(焼き込み配置の最終集合。1 m 格子 = ceil(w/2) × ceil(h/2)、境界共有無しの w/2 × h/2 も可)。
		// Occupancy = ×2 持ち上げ、DistanceObject = 1 m 格子で EDT(R = 32 m)してから持ち上げ。
		{
			constexpr uint32_t kOccupancyFactor{ 2 };
			constexpr float kObjectDistanceRange{ 32.0f };
			const uint32_t ow{ (width + kOccupancyFactor - 1) / kOccupancyFactor };
			const uint32_t oh{ (height + kOccupancyFactor - 1) / kOccupancyFactor };
			const uint32_t ow2{ width / kOccupancyFactor }, oh2{ height / kOccupancyFactor };
			uint32_t gw{ 0 }, gh{ 0 };
			const std::byte* bytes{ ReadNamedBulk(inPath, *header, "PlacementOccupancy", static_cast<size_t>(ow) * oh, storage) };
			if (bytes != nullptr) { gw = ow; gh = oh; }
			else if (ow2 > 0 && oh2 > 0)
			{
				bytes = ReadNamedBulk(inPath, *header, "PlacementOccupancy", static_cast<size_t>(ow2) * oh2, storage);
				if (bytes != nullptr) { gw = ow2; gh = oh2; }
			}
			if (bytes != nullptr)
			{
				const uint8_t* occ{ reinterpret_cast<const uint8_t*>(bytes) };
				zen::UpsampleNearest(occ, gw, gh, kOccupancyFactor, width, height, fieldOf(zen::TerrainWorldDataLayer::Occupancy));
				std::vector<uint8_t> dist(static_cast<size_t>(gw) * gh);
				zen::BuildTruncatedEdt(occ, gw, gh, kSpacing * static_cast<float>(kOccupancyFactor), kObjectDistanceRange,
					dist.data(), zen::TerrainDistanceEncoding::Log);
				zen::UpsampleNearest(dist.data(), gw, gh, kOccupancyFactor, width, height, fieldOf(zen::TerrainWorldDataLayer::DistanceObject));
			}
		}
	}
	// 全層を同じ規則でノード化(空の層はノードも空 = chunk 無し)。
	std::vector<std::vector<uint8_t>> worldDataNodes[zen::kTerrainWorldDataLayerCount]{};
	for (uint32_t l = 0; l < zen::kTerrainWorldDataLayerCount; ++l)
	{
		if (fields[l].empty()) continue;
		worldDataNodes[l] = zen::BuildTerrainWorldDataNodeLayer(build, sectorsX, sectorsZ, zen::kTerrainLodCount,
			fields[l].data(), width, height);
	}

	// 量子化パラメータは全体 min/max(product の heightOffset/Scale。ソースの値とは別物)。
	float globalMin{ 0.0f }, globalMax{ 0.0f };
	zen::ComputeTerrainHeightRange(zen::Span<const float>{ heights.data(), heights.size() }, globalMin, globalMax);
	const float quantOffset{ globalMin };
	const float quantScale{ (std::max)(globalMax - globalMin, 1.0e-3f) };

	// ---- bulk 組み立て(node 順に height[, material], WorldData 層(enum 順) → 最後に physics)----
	std::vector<zen::TerrainNodeRecord> nodes{ build.nodes };
	std::vector<std::vector<std::byte>> bulkStorage{};
	bulkStorage.reserve(nodes.size() * (2 + zen::kTerrainWorldDataLayerCount) + 1);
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
		for (uint32_t l = 0; l < zen::kTerrainWorldDataLayerCount; ++l)
		{
			if (worldDataNodes[l].empty() || worldDataNodes[l][i].empty()) continue;
			const auto& bytes{ worldDataNodes[l][i] };
			zen::SetTerrainNodeWorldDataChunk(nodes[i], static_cast<zen::TerrainWorldDataLayer>(l), static_cast<uint32_t>(bulkStorage.size()));
			bulkStorage.emplace_back(reinterpret_cast<const std::byte*>(bytes.data()),
				reinterpret_cast<const std::byte*>(bytes.data()) + bytes.size());
		}
	}
	// physics = LOD0 ノード(先頭 rootCount の後ろではなく lod==0 の record)を採番順に連結した float32。
	// 穴(ProceduralLandscape.md §3.4: MaterialID 255)は FLT_MAX = HeightField の非衝突サンプル。描画用の高さ chunk は
	// 有限値のまま(頂点生成が穴の三角形を退化させる)。
	std::vector<std::byte> physics{};
	uint64_t holeSamples{ 0 };
	for (size_t i = 0; i < nodes.size(); ++i)
	{
		if (nodes[i].lod != 0) continue;
		std::vector<float> h{ build.nodeHeights[i] };
		if (i < build.nodeMaterials.size() && build.nodeMaterials[i].size() == h.size())
		{
			const std::vector<uint8_t>& ids{ build.nodeMaterials[i] };
			for (size_t t = 0; t < h.size(); ++t)
			{
				if (ids[t] == zen::kTerrainHoleMaterialId)
				{
					h[t] = FLT_MAX;
					++holeSamples;
				}
			}
		}
		physics.insert(physics.end(), reinterpret_cast<const std::byte*>(h.data()),
			reinterpret_cast<const std::byte*>(h.data()) + h.size() * sizeof(float));
	}
	if (holeSamples > 0)
	{
		std::fprintf(stdout, "terraincook: holes (material id 255): %llu physics samples\n", static_cast<unsigned long long>(holeSamples));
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
	uint32_t worldDataLayerMask{ 0 };
	for (uint32_t l = 0; l < zen::kTerrainWorldDataLayerCount; ++l)
	{
		if (!fields[l].empty()) worldDataLayerMask |= 1u << l;
	}
	std::printf("terraincook: %s -> %s (%ux%u src, %ux%u sectors, %zu nodes, %zu layers, range %.2f..%.2f, "
		"edit layers %u (%u generated, %zu patches, %zu splines), worlddata mask 0x%04x)\n",
		inPath.c_str(), outPath.c_str(), width, height, sectorsX, sectorsZ, nodes.size(), layers.size(),
		globalMin, globalMax, editLayerCount, generatedLayerCount, patches.size(), splines.size(), worldDataLayerMask);
	return 0;
}
