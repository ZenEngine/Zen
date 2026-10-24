// Zen-TerrainCookHost.dll: 地形 cook 本体(旧 Zen-TerrainCooker.exe の main.cpp から移設)+ セクタ差分ライブ反映。
// 入力: bulk "SourceFile" = 高さ生ファイル(EXR or .r16)、"MaterialIdFile" = マテリアル ID(PNG、任意)。
// payload(ZTFS v2)から SectorsX/Z, HeightScale/Offset, SourceFormat, SourceWidth/Height, Origin, Layers[],
// EditLayers[] / Patches[] / Splines[] / WorldData 定数を直読みし、ノード構築の前に全体場へ合成する。
// 決定性: 編集層の合成・WorldData 派生層は GPU/差分更新とバイト一致する契約なので /fp:fast を TU 単位で外す。
#pragma float_control(precise, on)
#pragma fp_contract(off)
#include <TerrainCookHost.h>

#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Math/MathUtility.h> // Math::DegreesToRadians(角度変換の正典)
#include <ZnTerrainCook/TerrainProduct.h>
#include <ZnTerrainCook/TerrainBuild.h>
#include <ZnTerrainCook/WorldDataBuild.h>
#include <ZnTerrainCook/EditLayerCompose.h>
#include <ZnTerrainCook/TerrainPatch.h>
#include <ZnTerrainCook/FlowBuild.h>
#include <ZnTerrainCook/OcclusionBuild.h>
#include <ZnTerrainCook/TopographyBuild.h>
#include <ZnTerrainCook/DistanceField.h>
#include <ZnTerrainCook/FieldStack.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/FieldTaggedReader.h>

#include <algorithm>
#include <cstdarg>
#include <cstring>
#include <cfloat>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <optional>
#include <string>
#include <vector>

// ツール DLL のモジュール宣言(DLL 時のメモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, TerrainCookHost)

namespace
{
	// ---- ログ(呼び出しごとのシンク。null なら stdout/stderr) ----
	struct LogSink final
	{
		ZenTerrainLogFn fn{ nullptr };
		void* user{ nullptr };

		void Write(int level, const char* format, ...) const
		{
			char line[2048];
			va_list args;
			va_start(args, format);
			std::vsnprintf(line, sizeof(line), format, args);
			va_end(args);
			if (fn != nullptr)
			{
				fn(user, level, line);
				return;
			}
			if (level >= 2)
			{
				std::fprintf(stderr, "%s\n", line);
			}
			else
			{
				std::printf("%s\n", line);
			}
		}
	};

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

	constexpr float kSpacing{ zen::kTerrainSampleSpacingMeters };
	/**
	* ライブ差分が返す距離場の slot = ランタイムの GPU 行スロット(Engine の TerrainWorldDataSlot / ZnShaders.Terrain.WorldData と同じ並び。
	* cook 側の TerrainWorldDataLayer とは Height/MaterialId のぶんずれる)。エディタはこの値をそのまま TerrainWorldDataUploadMsg.slot に載せる。
	*/
	constexpr uint32_t kGpuSlotDistanceWater{ 6 };
	constexpr uint32_t kGpuSlotDistanceRoad{ 7 };
	constexpr uint32_t kGpuSlotRelief{ 16 };
	constexpr uint32_t kGpuSlotSunExposure{ 17 };
	/** SunExposure の計算格子(2 m = 0.5 m × 4。Occlusion と同じ)。 */
	constexpr uint32_t kSunExposureFactor{ 4 };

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
	/** Field のスタックの 1 行(C# TerrainFieldRow。Kind: 0 = 手描き / 1 = 参照 / 2 = ボリューム)。 */
	struct CookFieldRow final
	{
		uint32_t kind{ 0 };
		bool visible{ true };
		zen::TerrainFieldReferenceParams reference{};
		std::string source{}; // 参照元(計画の source 行。組み込みの Field 名)
	};

	/** 計画の 1 Field(C# TerrainFieldPlan の field 行)。rows = FieldRows の添字(−1 = 暗黙のボリューム)。 */
	struct CookFieldPlan final
	{
		uint8_t slot{ 0 };
		zen::TerrainFieldKind kind{ zen::TerrainFieldKind::Weight };
		uint8_t defaultValue{ 0 };
		std::vector<int32_t> rows{};

		[[nodiscard]] uint32_t SlotCount() const noexcept { return kind == zen::TerrainFieldKind::Vector2 ? 2u : 1u; }
	};


	/**
	* ソース .znasset を読んだ結果(payload のパラメータ + デコード済み高さ + マテリアル ID + パッチ/スプライン)。
	* 編集層の bulk は合成のときに名前で読む(層数×全体場を同時に持たない)。
	*/
	struct TerrainSource final
	{
		std::string path{};
		zen::AssetFileHeader header{};
		std::optional<zen::FieldTaggedValue> root{};
		uint32_t width{ 0 }, height{ 0 };
		uint32_t sectorsX{ 0 }, sectorsZ{ 0 };
		float origin[3]{ 0.0f, 0.0f, 0.0f };
		bool seaLevelEnabled{ false };
		float seaLevel{ 0.0f };
		uint32_t occlusionDirections{ 8 };
		float occlusionScanRange{ 32.0f };
		float roadDistanceRange{ 64.0f };
		float waterDistanceRange{ 64.0f };
		// 地形解析層(§13.19。C# TerrainAsset の既定と一致)。
		float reliefRadius{ 32.0f };
		float reliefRange{ 8.0f };
		float sunNoonAzimuthDeg{ -90.0f };
		float sunNoonElevationDeg{ 60.0f };
		uint32_t sunSamples{ 8 };
		float sunScanRange{ 64.0f };
		std::vector<zen::TerrainLayerRecord> layers{};
		/** 実高さ(m。穴 = FLT_MAX)。 */
		std::vector<float> heights{};
		/** ソースのマテリアル ID(PNG)。空 = 無し。 */
		std::vector<uint8_t> materialIds{};
		std::vector<zen::TerrainPatchDesc> patches{};
		std::vector<CookSpline> splines{};
		std::vector<zen::TerrainSplineDesc> splineDescs{}, roadDescs{}, waterDescs{};
		bool anyPatchMaterial{ false };
		bool anySplineMaterial{ false };
		// Field のスタック(Docs/Design/TerrainFields.md §3)。行 = payload の FieldRows(添字 = bulk "FieldRowTargets[iii]" / "FieldRowStrengths[iii]")、
		// 計画 = C# TerrainFieldPlan の側入力(Field → スロット・型・既定値・行の順・参照元。cook は Field ID を解釈しない)。
		std::vector<CookFieldRow> fieldRows{};
		std::vector<CookFieldPlan> fieldPlans{};

		[[nodiscard]] size_t Texels() const noexcept { return static_cast<size_t>(width) * height; }
	};

	/** ソースを読む。戻り値 = 終了コード(0 成功。旧 exe と同じ番号)。 */
	[[nodiscard]] bool ReadFieldPlan(const std::string& fieldsPath, TerrainSource& src, const LogSink& log);

	[[nodiscard]] int ReadTerrainSource(const std::string& inPath, const std::string& fieldsPath, TerrainSource& src, const LogSink& log)
	{
		src.path = inPath;
		const std::optional<zen::AssetFileHeader> header{ zen::ReadAssetFileHeader(AsU8(inPath)) };
		if (!header || header->bulkChunks.empty())
		{
			log.Write(2, "terraincook: cannot read input or no bulk: %s", inPath.c_str());
			return 2;
		}
		src.header = *header;

		// ---- payload(ZTFS v2)からパラメータ ----
		std::vector<std::byte> payload{};
		if (!zen::ReadAssetPayload(AsU8(inPath), src.header, payload))
		{
			log.Write(2, "terraincook: cannot read payload: %s", inPath.c_str());
			return 2;
		}
		src.root = zen::ParseFieldTagged(zen::Span<const std::byte>{ payload.data(), payload.size() });
		if (!src.root)
		{
			log.Write(2, "terraincook: payload is not ZTFS v2: %s", inPath.c_str());
			return 2;
		}
		const zen::FieldTaggedValue& root{ *src.root };
		int64_t i64{ 0 };
		float f32{ 0.0f };
		bool b1{ false };
		// **既定値は C# TerrainAsset と一致させる**: ZTFS は既定値と等しいフィールドを省略する(疎)ため、
		// 未出現 = C# 側の既定(SourceFormat=R16 / HeightScale=100 / Sectors=0=自動)を意味する。
		uint32_t sourceWidth{ 0 }, sourceHeight{ 0 };
		uint32_t sourceFormat{ static_cast<uint32_t>(zen::TerrainSourceFormat::R16) };
		float heightScale{ 100.0f }, heightOffset{ 0.0f };
		if (root.TryGetInt(u8"SectorsX", i64)) src.sectorsX = static_cast<uint32_t>(i64);
		if (root.TryGetInt(u8"SectorsZ", i64)) src.sectorsZ = static_cast<uint32_t>(i64);
		if (root.TryGetInt(u8"SourceWidth", i64)) sourceWidth = static_cast<uint32_t>(i64);
		if (root.TryGetInt(u8"SourceHeight", i64)) sourceHeight = static_cast<uint32_t>(i64);
		if (root.TryGetInt(u8"SourceFormat", i64)) sourceFormat = static_cast<uint32_t>(i64);
		if (root.TryGetFloat(u8"HeightScale", f32)) heightScale = f32;
		if (root.TryGetFloat(u8"HeightOffset", f32)) heightOffset = f32;
		if (root.TryGetFloat(u8"OriginX", f32)) src.origin[0] = f32;
		if (root.TryGetFloat(u8"OriginY", f32)) src.origin[1] = f32;
		if (root.TryGetFloat(u8"OriginZ", f32)) src.origin[2] = f32;
		// WorldData 定数(ProceduralLandscape.md §4.1。C# TerrainAsset の既定と一致)。
		if (root.TryGetBool(u8"SeaLevelEnabled", b1)) src.seaLevelEnabled = b1;
		if (root.TryGetFloat(u8"SeaLevel", f32)) src.seaLevel = f32;
		if (root.TryGetInt(u8"OcclusionDirections", i64)) src.occlusionDirections = static_cast<uint32_t>((std::max)(i64, int64_t{ 1 }));
		if (root.TryGetFloat(u8"OcclusionScanRange", f32)) src.occlusionScanRange = f32;
		if (root.TryGetFloat(u8"RoadDistanceRange", f32)) src.roadDistanceRange = f32;
		if (root.TryGetFloat(u8"WaterDistanceRange", f32)) src.waterDistanceRange = f32;
		if (root.TryGetFloat(u8"ReliefRadius", f32)) src.reliefRadius = f32;
		if (root.TryGetFloat(u8"ReliefRange", f32)) src.reliefRange = f32;
		if (root.TryGetFloat(u8"SunNoonAzimuth", f32)) src.sunNoonAzimuthDeg = f32;
		if (root.TryGetFloat(u8"SunNoonElevation", f32)) src.sunNoonElevationDeg = f32;
		if (root.TryGetInt(u8"SunSamples", i64)) src.sunSamples = static_cast<uint32_t>(std::clamp<int64_t>(i64, 1, 64));
		if (root.TryGetFloat(u8"SunScanRange", f32)) src.sunScanRange = f32;
		// Field のスタックの行(TerrainFields.md §3。疎 = 既定値は省略: Kind 0 / Visible true / InMin 0 / InMax 1 / OutMin 0 / OutMax 1)。
		if (const zen::FieldTaggedValue* arr{ root.Field(u8"FieldRows") })
		{
			for (const zen::FieldTaggedValue& item : arr->Items())
			{
				CookFieldRow row{};
				if (item.TryGetInt(u8"Kind", i64)) row.kind = static_cast<uint32_t>(i64);
				if (item.TryGetBool(u8"Visible", b1)) row.visible = b1;
				if (item.TryGetFloat(u8"InMin", f32)) row.reference.inMin = f32;
				if (item.TryGetFloat(u8"InMax", f32)) row.reference.inMax = f32;
				if (item.TryGetFloat(u8"OutMin", f32)) row.reference.outMin = f32;
				if (item.TryGetFloat(u8"OutMax", f32)) row.reference.outMax = f32;
				src.fieldRows.push_back(std::move(row));
			}
		}

		if (const zen::FieldTaggedValue* arr{ root.Field(u8"Layers") })
		{
			for (const zen::FieldTaggedValue& item : arr->Items())
			{
				if (src.layers.size() >= zen::kTerrainMaxLayers) break;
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
				src.layers.push_back(layer);
			}
		}

		// ---- bulk の名前解決(C# は宣言パスの ordinal 順で並べる = "MaterialIdFile" が "SourceFile" より先に
		//      来る。BulkNames が無い旧ファイルだけ位置 [0]=高さ / [1]=ID にフォールバック)----
		const auto bulkIndexOf{ [&](std::u8string_view name, size_t fallback) -> size_t {
			if (src.header.bulkNames.empty()) return fallback < src.header.bulkChunks.size() ? fallback : static_cast<size_t>(-1);
			return src.header.FindBulkChunk(name);
		} };
		const size_t sourceChunk{ bulkIndexOf(u8"SourceFile", 0) };
		const size_t materialChunk{ bulkIndexOf(u8"MaterialIdFile", 1) };
		if (sourceChunk == static_cast<size_t>(-1))
		{
			log.Write(2, "terraincook: height source bulk (SourceFile) not found: %s", inPath.c_str());
			return 2;
		}

		// ---- 高さソースのデコード ----
		std::vector<std::byte> sourceBytes{};
		if (!zen::ReadAssetBulkChunk(AsU8(inPath), src.header.bulkChunks[sourceChunk], sourceBytes))
		{
			log.Write(2, "terraincook: cannot read height source bulk: %s", inPath.c_str());
			return 3;
		}
		if (!zen::DecodeTerrainHeightSource(
				zen::Span<const std::byte>{ sourceBytes.data(), sourceBytes.size() },
				static_cast<zen::TerrainSourceFormat>(sourceFormat), sourceWidth, sourceHeight, src.width, src.height, src.heights))
		{
			log.Write(2, "terraincook: cannot decode height source (format=%u size=%ux%u bytes=%zu): %s",
				sourceFormat, sourceWidth, sourceHeight, sourceBytes.size(), inPath.c_str());
			std::string fields{ "terraincook: payload fields:" };
			for (const auto& [name, value] : root.Fields())
			{
				fields += ' ';
				fields += reinterpret_cast<const char*>(name.c_str());
				fields += "(wire=" + std::to_string(static_cast<unsigned>(value.Wire())) + ")";
			}
			log.Write(2, "%s", fields.c_str());
			return 4;
		}
		// 実高さ(m)= offset + v * scale(EXR/R16 とも同じ式。EXR がメートル直書きなら scale=1/offset=0)。
		for (float& h : src.heights)
		{
			if (h < FLT_MAX) h = heightOffset + h * heightScale;
		}
		const uint32_t width{ src.width }, height{ src.height };
		const size_t texels{ src.Texels() };

		// セクタ数: 0 = 自動(ソース寸法から ceil((n-1)/256))。
		if (src.sectorsX == 0) src.sectorsX = zen::TerrainSectorsForSamples(width);
		if (src.sectorsZ == 0) src.sectorsZ = zen::TerrainSectorsForSamples(height);

		// ---- マテリアル ID(任意。bulk "MaterialIdFile" = PNG。寸法はソースと一致していること)----
		// MaterialBaseVisible = false(マテリアルのスタックの「取り込み ID マップ」行が非表示。§13.20)= 読まない = 無しと同じ。
		bool materialBaseVisible{ true };
		(void)root.TryGetBool(u8"MaterialBaseVisible", materialBaseVisible);
		if (materialBaseVisible && materialChunk != static_cast<size_t>(-1))
		{
			std::vector<std::byte> materialBytes{};
			if (zen::ReadAssetBulkChunk(AsU8(inPath), src.header.bulkChunks[materialChunk], materialBytes) && !materialBytes.empty())
			{
				uint32_t mw{ 0 }, mh{ 0 };
				std::vector<uint8_t> materialDecoded{};
				if (zen::DecodeTerrainMaterialIdSource(
						zen::Span<const std::byte>{ materialBytes.data(), materialBytes.size() }, mw, mh, materialDecoded)
					&& mw == width && mh == height)
				{
					src.materialIds = std::move(materialDecoded);
				}
				else
				{
					log.Write(1, "terraincook: material id map ignored (not a PNG or size %ux%u != %ux%u)", mw, mh, width, height);
				}
			}
		}

		// ---- パッチ / スプライン(ProceduralLandscape.md §3.1。座標は地形原点からの m → テクセルへ換算)----
		// 既定値は C# TerrainPatch / TerrainSpline / TerrainSplinePoint と一致(疎な ZTFS)。
		if (const zen::FieldTaggedValue* arr{ root.Field(u8"Patches") })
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
				// 属性ペイント(§13.15)。C# PaintSlot = -1(無し)/ 0..3。
				if (item.TryGetInt(u8"PaintSlot", i64)) p.paintSlot = (i64 >= 0 && i64 < 4) ? static_cast<uint8_t>(i64) : zen::kTerrainPatchNoPaint;
				if (item.TryGetInt(u8"PaintValue", i64)) p.paintValue = static_cast<uint8_t>(std::clamp<int64_t>(i64, 0, 255));
				if (item.TryGetInt(u8"PaintBlend", i64)) p.paintBlend = static_cast<zen::TerrainPatchBlend>(std::clamp<int64_t>(i64, 0, 3));
				p.centerX = centerX / kSpacing;
				p.centerZ = centerZ / kSpacing;
				p.halfSizeX = halfX / kSpacing;
				p.halfSizeZ = halfZ / kSpacing;
				p.cornerRadius = corner / kSpacing;
				p.rotationRadians = zen::Math::DegreesToRadians(rotationDeg);
				src.patches.push_back(p);
			}
		}
		if (const zen::FieldTaggedValue* arr{ root.Field(u8"Splines") })
		{
			src.splines.reserve(arr->Items().size());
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
				src.splines.push_back(std::move(s));
			}
			for (CookSpline& s : src.splines)
			{
				s.desc.points = zen::Span<const zen::TerrainSplinePoint>{ s.points.data(), s.points.size() };
			}
		}
		for (const CookSpline& s : src.splines)
		{
			src.splineDescs.push_back(s.desc);
			if (s.kind == CookSplineKind::Road) src.roadDescs.push_back(s.desc);
			if (s.kind == CookSplineKind::Water) src.waterDescs.push_back(s.desc);
		}
		src.anyPatchMaterial = std::any_of(src.patches.begin(), src.patches.end(),
			[](const zen::TerrainPatchDesc& p) { return p.materialId != zen::kTerrainPatchNoMaterial; });
		src.anySplineMaterial = std::any_of(src.splines.begin(), src.splines.end(),
			[](const CookSpline& s) { return s.desc.materialId != zen::kTerrainPatchNoMaterial; });
		(void)texels;
		if (!fieldsPath.empty() && !ReadFieldPlan(fieldsPath, src, log))
		{
			return 2;
		}
		return 0;
	}

	/**
	* Field の計画(C# TerrainFieldPlan の側入力)を読む。形式: 先頭 "zenfields 1"、
	* "field <slot> <kind> <default> <row|v>..." / "source <row> <name>"。範囲外の行・スロットは警告して捨てる。
	*/
	bool ReadFieldPlan(const std::string& fieldsPath, TerrainSource& src, const LogSink& log)
	{
		std::ifstream file{ fieldsPath };
		if (!file)
		{
			log.Write(2, "terraincook: cannot read field plan: %s", fieldsPath.c_str());
			return false;
		}
		std::string line{};
		if (!std::getline(file, line) || line.rfind("zenfields 1", 0) != 0)
		{
			log.Write(2, "terraincook: field plan has no 'zenfields 1' header: %s", fieldsPath.c_str());
			return false;
		}
		while (std::getline(file, line))
		{
			std::istringstream in{ line };
			std::string tag{};
			in >> tag;
			if (tag == "field")
			{
				int slot{ -1 }, kind{ 0 }, def{ 0 };
				in >> slot >> kind >> def;
				CookFieldPlan plan{};
				plan.kind = static_cast<zen::TerrainFieldKind>(std::clamp(kind, 0, 2));
				if (slot < 0 || slot + static_cast<int>(plan.SlotCount()) > 4)
				{
					log.Write(1, "terraincook: field plan: slot %d out of range (ignored)", slot);
					continue;
				}
				plan.slot = static_cast<uint8_t>(slot);
				plan.defaultValue = static_cast<uint8_t>(std::clamp(def, 0, 255));
				std::string token{};
				while (in >> token)
				{
					if (token == "v")
					{
						plan.rows.push_back(-1);
						continue;
					}
					const int row{ std::atoi(token.c_str()) };
					if (row < 0 || row >= static_cast<int>(src.fieldRows.size()))
					{
						log.Write(1, "terraincook: field plan: row %d out of range (ignored)", row);
						continue;
					}
					plan.rows.push_back(row);
				}
				src.fieldPlans.push_back(std::move(plan));
			}
			else if (tag == "source")
			{
				int row{ -1 };
				std::string name{};
				in >> row >> name;
				if (row >= 0 && row < static_cast<int>(src.fieldRows.size()))
				{
					src.fieldRows[static_cast<size_t>(row)].source = name;
				}
			}
		}
		return true;
	}

	/** 編集レイヤースタックの合成結果。ids は空 = ID 出力なし(materialIds はソースの ID か nullptr)。 */
	struct ComposedStack final
	{
		std::vector<float> heights{};
		std::vector<uint8_t> composedIds{};
		const uint8_t* materialIds{ nullptr };
		uint32_t editLayerCount{ 0 };
		uint32_t generatedLayerCount{ 0 };
	};

	/**
	* 編集レイヤースタックの合成(ProceduralLandscape.md §3.2。EditLayerCompose.h が単一真実)。
	* payload の EditLayers[i] ↔ bulk "EditLayerHeightDeltas[iii]" / "EditLayerMaterialIds[iii]" / "EditLayerMaterialWeights[iii]"。
	* Kind: Paint / Procedural = 保存された差分をそのまま(Procedural は侵食/外部ツールの出力を bulk に持つだけ)。
	*       Patches / Splines = 生成層: その位置までの合成結果をベースに RasterizeTerrainPatchLayer で差分を作る
	*       (層ごとに逐次合成する = 一括合成と同じ演算列でバイト一致)。
	*/
	void ComposeEditLayers(const TerrainSource& src, ComposedStack& out)
	{
		const uint32_t width{ src.width }, height{ src.height };
		const size_t texels{ src.Texels() };
		out.heights = src.heights;
		out.composedIds.clear();
		out.materialIds = src.materialIds.empty() ? nullptr : src.materialIds.data();
		out.editLayerCount = 0;
		out.generatedLayerCount = 0;
		std::vector<float>& heights{ out.heights };
		const uint8_t* materialIds{ out.materialIds };
		std::vector<uint8_t>& composedIds{ out.composedIds };
		const zen::FieldTaggedValue* arr{ src.root ? src.root->Field(u8"EditLayers") : nullptr };
		if (arr == nullptr)
		{
			return;
		}
		int64_t i64{ 0 };
		float f32{ 0.0f };
		bool b1{ false };
		std::vector<std::vector<std::byte>> bulkScratch{};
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
				const size_t chunk{ src.header.FindBulkChunk(reinterpret_cast<const char8_t*>(name)) };
				if (chunk != static_cast<size_t>(-1) && src.header.bulkChunks[chunk].size >= texels) anyIds = true;
				if (kind == static_cast<uint32_t>(zen::TerrainEditLayerKind::Patches) && src.anyPatchMaterial) anyIds = true;
				if (kind == static_cast<uint32_t>(zen::TerrainEditLayerKind::Splines) && src.anySplineMaterial) anyIds = true;
				++li;
			}
		}
		if (anyIds)
		{
			composedIds.assign(texels, 0);
			if (materialIds != nullptr) std::memcpy(composedIds.data(), materialIds, texels);
			materialIds = composedIds.data();
			out.materialIds = materialIds;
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
			// マテリアルのスタックで非表示(§13.20)= この層のマテリアルの寄与だけ外す(高さは残る)。
			if (item.TryGetBool(u8"MaterialVisible", b1) && !b1) layer.weightAlpha = 0.0f;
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
					const zen::Span<const zen::TerrainPatchDesc> ps{ isPatches ? src.patches.data() : nullptr, isPatches ? src.patches.size() : 0 };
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
						followPoints.reserve(src.splines.size());
						for (const CookSpline& s : src.splines)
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
					const bool hasMaterial{ isPatches ? src.anyPatchMaterial : src.anySplineMaterial };
					genDelta.assign(texels, 0);
					if (hasMaterial) { genIds.assign(texels, 0); genWeights.assign(texels, 0); }
					zen::RasterizeTerrainPatchLayer(heights.data(), width, height, ps, ss, layer.heightUnit,
						genDelta.data(), hasMaterial ? genIds.data() : nullptr, hasMaterial ? genWeights.data() : nullptr);
					layer.heightDelta = genDelta.data();
					layer.materialId = hasMaterial ? genIds.data() : nullptr;
					layer.materialWeight = hasMaterial ? genWeights.data() : nullptr;
					++out.generatedLayerCount;
				}
			}
			else
			{
				char name[64]{};
				const auto readLayerBulk{ [&](const char* prefix, size_t elementSize) -> const std::byte* {
					std::snprintf(name, sizeof(name), "%s[%03zu]", prefix, layerIndex);
					return ReadNamedBulk(src.path, src.header, name, texels * elementSize, bulkScratch);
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
		out.editLayerCount = static_cast<uint32_t>(layerIndex);
	}

	/** Road 距離場の種(道路スプラインの占有)。戻り値 = 種になる入力があるか(無ければ層なし)。 */
	[[nodiscard]] bool BuildRoadMask(const TerrainSource& src, std::vector<uint8_t>& mask)
	{
		if (src.roadDescs.empty())
		{
			return false;
		}
		mask.assign(src.Texels(), 0);
		zen::RasterizeSplineMask(src.width, src.height, zen::Span<const zen::TerrainSplineDesc>{ src.roadDescs.data(), src.roadDescs.size() }, mask.data());
		return true;
	}

	/** Water 距離場の種(海面以下 ∪ 水スプライン)。heights = 合成済み。戻り値 = 種になる入力があるか。 */
	[[nodiscard]] bool BuildWaterMask(const TerrainSource& src, const std::vector<float>& heights, std::vector<uint8_t>& mask)
	{
		if (!src.seaLevelEnabled && src.waterDescs.empty())
		{
			return false;
		}
		const size_t texels{ src.Texels() };
		mask.assign(texels, 0);
		if (!src.waterDescs.empty())
		{
			zen::RasterizeSplineMask(src.width, src.height, zen::Span<const zen::TerrainSplineDesc>{ src.waterDescs.data(), src.waterDescs.size() }, mask.data());
		}
		if (src.seaLevelEnabled)
		{
			for (size_t i = 0; i < texels; ++i)
			{
				if (heights[i] < FLT_MAX && heights[i] <= src.seaLevel) mask[i] = 1;
			}
		}
		return true;
	}

	[[nodiscard]] zen::TerrainReliefParams ReliefParamsOf(const TerrainSource& src) noexcept
	{
		zen::TerrainReliefParams p{};
		p.radiusMeters = src.reliefRadius;
		p.rangeMeters = src.reliefRange;
		return p;
	}

	[[nodiscard]] zen::TerrainSunExposureParams SunParamsOf(const TerrainSource& src) noexcept
	{
		zen::TerrainSunExposureParams p{};
		p.noonAzimuthRadians = zen::Math::DegreesToRadians(src.sunNoonAzimuthDeg);
		p.noonElevationRadians = zen::Math::DegreesToRadians(std::clamp(src.sunNoonElevationDeg, 0.0f, 90.0f));
		p.sampleCount = src.sunSamples;
		p.scanRangeMeters = src.sunScanRange;
		return p;
	}

	/** Relief の全体場(0.5 m・u8)。cook とライブ差分が同じ関数を通る。 */
	void BuildReliefField(const TerrainSource& src, const std::vector<float>& heights, std::vector<uint8_t>& out)
	{
		out.resize(src.Texels());
		zen::BuildTerrainRelief(heights.data(), src.width, src.height, kSpacing, ReliefParamsOf(src), out.data());
	}

	/** SunExposure の全体場(2 m で計算 → 0.5 m へ最近傍で持ち上げ = Occlusion と同じ規則)。 */
	void BuildSunExposureField(const TerrainSource& src, const std::vector<float>& heights, std::vector<uint8_t>& out)
	{
		std::vector<float> coarse{};
		uint32_t cw{ 0 }, ch{ 0 };
		zen::DownsampleHeightField(heights.data(), src.width, src.height, kSunExposureFactor, coarse, cw, ch);
		std::vector<uint8_t> sun(static_cast<size_t>(cw) * ch);
		zen::BuildTerrainSunExposure(coarse.data(), cw, ch, kSpacing * static_cast<float>(kSunExposureFactor), SunParamsOf(src), sun.data());
		zen::UpsampleNearest(sun.data(), cw, ch, kSunExposureFactor, src.width, src.height, out);
	}

	/** 参照元の値(物理単位)。Slope は u8 から度へ戻したものを遅延で作る。 */
	struct FieldSources final
	{
		const std::vector<float>* heights{ nullptr };
		const uint8_t* slope{ nullptr };
		std::vector<float> slopeDegrees{};

		[[nodiscard]] const float* Of(const std::string& name, size_t texels)
		{
			if (name == "Height") return heights != nullptr ? heights->data() : nullptr;
			if (name == "Slope" && slope != nullptr)
			{
				if (slopeDegrees.empty())
				{
					slopeDegrees.resize(texels);
					for (size_t i = 0; i < texels; ++i) slopeDegrees[i] = zen::DequantizeTerrainSlope(slope[i]);
				}
				return slopeDegrees.data();
			}
			return nullptr;
		}
	};

	/**
	* 1 Field の成分 c を評価する(既定値から計画の行を順に。stopRow の行に来たらそこで止める = その行の「下」)。
	* FieldStack.h が合成の単一真実(TerrainFields.md §3.2)。
	*/
	void EvaluateFieldComponent(const TerrainSource& src, const CookFieldPlan& plan, uint32_t c, FieldSources& sources,
		int32_t stopRow, std::vector<uint8_t>& field)
	{
		const uint32_t width{ src.width }, height{ src.height };
		const size_t texels{ src.Texels() };
		const uint32_t components{ plan.SlotCount() };
		const zen::TerrainFieldKind texelKind{ plan.kind == zen::TerrainFieldKind::Vector2 ? zen::TerrainFieldKind::Weight : plan.kind };
		const zen::Span<const zen::TerrainPatchDesc> patches{ src.patches.data(), src.patches.size() };
		std::vector<std::vector<std::byte>> storage{};
		field.assign(texels, plan.defaultValue);
		for (const int32_t index : plan.rows)
		{
			if (index == stopRow && stopRow >= 0) break;
			if (index < 0)
			{
				zen::RasterizeTerrainPatchPaint(width, height, patches, static_cast<uint8_t>(plan.slot + c), field.data()); // 暗黙のボリューム
				continue;
			}
			const CookFieldRow& row{ src.fieldRows[static_cast<size_t>(index)] };
			if (!row.visible) continue;
			if (row.kind == 0) // 手描き
			{
				char name[64]{};
				storage.clear();
				std::snprintf(name, sizeof(name), "FieldRowTargets[%03d]", index);
				const std::byte* target{ ReadNamedBulk(src.path, src.header, name, texels * components, storage) };
				std::snprintf(name, sizeof(name), "FieldRowStrengths[%03d]", index);
				const std::byte* strength{ ReadNamedBulk(src.path, src.header, name, texels, storage) };
				if (target == nullptr || strength == nullptr) continue;
				zen::ComposeTerrainFieldPaintRow(texelKind, reinterpret_cast<const uint8_t*>(target) + c * texels,
					reinterpret_cast<const uint8_t*>(strength), width, height, zen::TerrainWorldDataRect{}, field.data());
			}
			else if (row.kind == 1) // 参照
			{
				if (const float* source{ sources.Of(row.source, texels) })
				{
					zen::ComposeTerrainFieldReferenceRow(texelKind, source, row.reference, width, height, zen::TerrainWorldDataRect{}, field.data());
				}
			}
			else if (row.kind == 2) // ボリューム
			{
				zen::RasterizeTerrainPatchPaint(width, height, patches, static_cast<uint8_t>(plan.slot + c), field.data());
			}
		}
	}

	/** 評価済みの Field(ペイントスロット 0..3。空 = 層なし)。 */
	struct EvaluatedFields final
	{
		std::vector<uint8_t> slots[4]{};
	};

	/**
	* Field のスタックを計画どおりに全部評価する。heights = 編集層を合成した後の高さ(参照元 Height)、
	* slope = 同じ高さから作った Slope 層(u8。参照元 Slope は度へ戻して使う)。
	*/
	void EvaluateFields(const TerrainSource& src, const std::vector<float>& heights, const uint8_t* slope, EvaluatedFields& out)
	{
		FieldSources sources{};
		sources.heights = &heights;
		sources.slope = slope;
		for (const CookFieldPlan& plan : src.fieldPlans)
		{
			for (uint32_t c = 0; c < plan.SlotCount(); ++c)
			{
				EvaluateFieldComponent(src, plan, c, sources, -1, out.slots[plan.slot + c]);
			}
		}
	}

	[[nodiscard]] int CookTerrainImpl(const std::string& inPath, const std::string& fieldsPath, const std::string& outPath, const LogSink& log)
	{
		TerrainSource src{};
		if (const int code{ ReadTerrainSource(inPath, fieldsPath, src, log) }; code != 0)
		{
			return code;
		}
		const uint32_t width{ src.width }, height{ src.height };
		const size_t texels{ src.Texels() };
		const uint32_t sectorsX{ src.sectorsX }, sectorsZ{ src.sectorsZ };

		ComposedStack composed{};
		ComposeEditLayers(src, composed);
		std::vector<float>& heights{ composed.heights };
		const uint8_t* materialIds{ composed.materialIds };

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
		// Occlusion(有限範囲・2 m = factor 4)。
		{
			constexpr uint32_t kOcclusionFactor{ 4 };
			std::vector<float> coarse{};
			uint32_t cw{ 0 }, ch{ 0 };
			zen::DownsampleHeightField(heights.data(), width, height, kOcclusionFactor, coarse, cw, ch);
			zen::TerrainOcclusionParams params{};
			params.directionCount = src.occlusionDirections;
			params.scanRangeMeters = src.occlusionScanRange;
			std::vector<uint8_t> occ(static_cast<size_t>(cw) * ch);
			zen::BuildTerrainOcclusion(coarse.data(), cw, ch, kSpacing * static_cast<float>(kOcclusionFactor), params, occ.data());
			zen::UpsampleNearest(occ.data(), cw, ch, kOcclusionFactor, width, height, fieldOf(zen::TerrainWorldDataLayer::Occlusion));
		}
		// Relief(有限範囲・0.5 m・累積和)/ SunExposure(有限範囲・2 m)。§13.19
		BuildReliefField(src, heights, fieldOf(zen::TerrainWorldDataLayer::Relief));
		BuildSunExposureField(src, heights, fieldOf(zen::TerrainWorldDataLayer::SunExposure));
		// Distance: Road(道路スプラインの占有 → R 打ち切り厳密 EDT・Log)。
		{
			std::vector<uint8_t> mask{};
			if (BuildRoadMask(src, mask))
			{
				fieldOf(zen::TerrainWorldDataLayer::DistanceRoad).resize(texels);
				zen::BuildTruncatedEdt(mask.data(), width, height, kSpacing, src.roadDistanceRange,
					fieldOf(zen::TerrainWorldDataLayer::DistanceRoad).data(), zen::TerrainDistanceEncoding::Log);
			}
		}
		// Distance: Water(海面以下 ∪ 水スプライン → EDT・Log)。
		{
			std::vector<uint8_t> mask{};
			if (BuildWaterMask(src, heights, mask))
			{
				fieldOf(zen::TerrainWorldDataLayer::DistanceWater).resize(texels);
				zen::BuildTruncatedEdt(mask.data(), width, height, kSpacing, src.waterDistanceRange,
					fieldOf(zen::TerrainWorldDataLayer::DistanceWater).data(), zen::TerrainDistanceEncoding::Log);
			}
		}
		// Paint0..3 = Field のスタックの評価結果(TerrainFields.md §3。計画の無いスロットは層なし)。Biome = 入力 bulk をそのまま。
		{
			EvaluatedFields evaluated{};
			EvaluateFields(src, heights, fieldOf(zen::TerrainWorldDataLayer::Slope).data(), evaluated);
			const zen::TerrainWorldDataLayer paintLayers[4]{ zen::TerrainWorldDataLayer::Paint0, zen::TerrainWorldDataLayer::Paint1,
				zen::TerrainWorldDataLayer::Paint2, zen::TerrainWorldDataLayer::Paint3 };
			for (uint32_t slot = 0; slot < 4; ++slot)
			{
				if (!evaluated.slots[slot].empty()) fieldOf(paintLayers[slot]) = std::move(evaluated.slots[slot]);
			}
			std::vector<std::vector<std::byte>> storage{};
			const auto copyField{ [&](const char* name, zen::TerrainWorldDataLayer l) {
				const std::byte* bytes{ ReadNamedBulk(inPath, src.header, name, texels, storage) };
				if (bytes == nullptr) return;
				fieldOf(l).assign(reinterpret_cast<const uint8_t*>(bytes), reinterpret_cast<const uint8_t*>(bytes) + texels);
			} };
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
				const std::byte* bytes{ ReadNamedBulk(inPath, src.header, "PlacementOccupancy", static_cast<size_t>(ow) * oh, storage) };
				if (bytes != nullptr) { gw = ow; gh = oh; }
				else if (ow2 > 0 && oh2 > 0)
				{
					bytes = ReadNamedBulk(inPath, src.header, "PlacementOccupancy", static_cast<size_t>(ow2) * oh2, storage);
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
			log.Write(0, "terraincook: holes (material id 255): %llu physics samples", static_cast<unsigned long long>(holeSamples));
		}
		const uint32_t physicsChunk{ static_cast<uint32_t>(bulkStorage.size()) };
		bulkStorage.push_back(std::move(physics));

		std::vector<zen::Span<const std::byte>> bulks{};
		bulks.reserve(bulkStorage.size());
		for (const auto& b : bulkStorage) bulks.emplace_back(b.data(), b.size());

		zen::TerrainProductWriteDesc desc{};
		desc.root.originX = src.origin[0];
		desc.root.originY = src.origin[1];
		desc.root.originZ = src.origin[2];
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
		desc.layers = zen::Span<const zen::TerrainLayerRecord>{ src.layers.data(), src.layers.size() };
		desc.bulkChunks = zen::Span<const zen::Span<const std::byte>>{ bulks.data(), bulks.size() };
		if (!zen::WriteTerrainProduct(AsU8(outPath), src.header.assetGuid, desc))
		{
			log.Write(2, "terraincook: write failed: %s", outPath.c_str());
			return 5;
		}
		uint32_t worldDataLayerMask{ 0 };
		for (uint32_t l = 0; l < zen::kTerrainWorldDataLayerCount; ++l)
		{
			if (!fields[l].empty()) worldDataLayerMask |= 1u << l;
		}
		log.Write(0, "terraincook: %s -> %s (%ux%u src, %ux%u sectors, %zu nodes, %zu layers, range %.2f..%.2f, "
			"edit layers %u (%u generated, %zu patches, %zu splines), worlddata mask 0x%04x)",
			inPath.c_str(), outPath.c_str(), width, height, sectorsX, sectorsZ, nodes.size(), src.layers.size(),
			globalMin, globalMax, composed.editLayerCount, composed.generatedLayerCount, src.patches.size(), src.splines.size(), worldDataLayerMask);
		return 0;
	}

	/** 2 つのマスクが違うテクセルの AABB(半開)。同じなら Empty。 */
	[[nodiscard]] zen::TerrainWorldDataRect DiffRect(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, uint32_t width, uint32_t height)
	{
		zen::TerrainWorldDataRect r{};
		bool any{ false };
		uint32_t x0{ width }, z0{ height }, x1{ 0 }, z1{ 0 };
		for (uint32_t z = 0; z < height; ++z)
		{
			const uint8_t* ra{ a.data() + static_cast<size_t>(z) * width };
			const uint8_t* rb{ b.data() + static_cast<size_t>(z) * width };
			if (std::memcmp(ra, rb, width) == 0) continue;
			for (uint32_t x = 0; x < width; ++x)
			{
				if (ra[x] == rb[x]) continue;
				any = true;
				x0 = (std::min)(x0, x);
				x1 = (std::max)(x1, x + 1);
				z0 = (std::min)(z0, z);
				z1 = (std::max)(z1, z + 1);
			}
		}
		if (any) { r.x0 = x0; r.z0 = z0; r.x1 = x1; r.z1 = z1; }
		return r;
	}

	/**
	* 距離場 1 層の差分: 旧/新の種マスク(空 = 層なし)から新しい全体場を作り、変わった矩形(ハロ = ceil(R/spacing)込み)と共に返す。
	* 種が旧新とも無ければ何もしない。片方だけ無い = 層の出現/消滅 → 全体を変わった矩形として渡す(ランタイム側は層のテクスチャを作る)。
	*/
	void EmitDistanceDiff(uint32_t slot, bool haveOld, const std::vector<uint8_t>& maskOld, bool haveNew, const std::vector<uint8_t>& maskNew,
		uint32_t width, uint32_t height, float rangeMeters, ZenTerrainLiveFieldFn onField, void* user, const LogSink& log)
	{
		if (!haveOld && !haveNew)
		{
			return;
		}
		zen::TerrainWorldDataRect dirty{};
		if (haveOld && haveNew)
		{
			dirty = DiffRect(maskOld, maskNew, width, height);
			if (dirty.Empty())
			{
				return;
			}
			const uint32_t halo{ zen::TerrainDistanceHaloTexels(kSpacing, rangeMeters) };
			dirty.x0 = dirty.x0 > halo ? dirty.x0 - halo : 0;
			dirty.z0 = dirty.z0 > halo ? dirty.z0 - halo : 0;
			dirty.x1 = (std::min)(dirty.x1 + halo, width);
			dirty.z1 = (std::min)(dirty.z1 + halo, height);
		}
		else
		{
			dirty.x0 = 0; dirty.z0 = 0; dirty.x1 = width; dirty.z1 = height;
		}
		std::vector<uint8_t> field(static_cast<size_t>(width) * height, 255);
		if (haveNew)
		{
			zen::BuildTruncatedEdt(maskNew.data(), width, height, kSpacing, rangeMeters, field.data(), zen::TerrainDistanceEncoding::Log);
		}
		log.Write(0, "terraincook: live diff slot %u rect [%u,%u)x[%u,%u)", slot, dirty.x0, dirty.x1, dirty.z0, dirty.z1);
		if (onField != nullptr)
		{
			onField(user, slot, width, height, field.data(), dirty.x0, dirty.z0, dirty.x1, dirty.z1);
		}
	}

	[[nodiscard]] int LiveDiffImpl(const std::string& oldPath, const std::string& oldFields, const std::string& newPath, const std::string& newFields,
		bool fieldsOnly, ZenTerrainLiveSectorFn onSector, ZenTerrainLiveFieldFn onField, void* user, const LogSink& log)
	{
		TerrainSource oldSrc{}, newSrc{};
		if (const int code{ ReadTerrainSource(oldPath, oldFields, oldSrc, log) }; code != 0) return code;
		if (const int code{ ReadTerrainSource(newPath, newFields, newSrc, log) }; code != 0) return code;
		if (oldSrc.width != newSrc.width || oldSrc.height != newSrc.height
			|| oldSrc.sectorsX != newSrc.sectorsX || oldSrc.sectorsZ != newSrc.sectorsZ)
		{
			log.Write(1, "terraincook: live diff: dimensions differ (%ux%u/%ux%u vs %ux%u/%ux%u) = needs a full cook",
				oldSrc.width, oldSrc.height, oldSrc.sectorsX, oldSrc.sectorsZ, newSrc.width, newSrc.height, newSrc.sectorsX, newSrc.sectorsZ);
			return 6;
		}
		const uint32_t width{ newSrc.width }, height{ newSrc.height };
		ComposedStack oldStack{}, newStack{};
		ComposeEditLayers(oldSrc, oldStack);
		ComposeEditLayers(newSrc, newStack);

		uint32_t changedSectors{ 0 };
		if (!fieldsOnly)
		{
			// ---- 高さ: セクタ 257²(共有境界・場の外は端の値を複製 = cook のセクタ組み立てと同じ edge clamp)で新 − 旧 ----
			constexpr uint32_t kQuads{ zen::kTerrainSamplesPerNode - 1 };
			constexpr size_t kSamples{ static_cast<size_t>(zen::kTerrainSamplesPerNode) * zen::kTerrainSamplesPerNode };
			std::vector<float> offsets(kSamples);
			for (uint32_t sz = 0; sz < newSrc.sectorsZ; ++sz)
			{
				for (uint32_t sx = 0; sx < newSrc.sectorsX; ++sx)
				{
					bool any{ false };
					for (uint32_t r = 0; r < zen::kTerrainSamplesPerNode; ++r)
					{
						const uint32_t z{ (std::min)(sz * kQuads + r, height - 1) };
						for (uint32_t c = 0; c < zen::kTerrainSamplesPerNode; ++c)
						{
							const uint32_t x{ (std::min)(sx * kQuads + c, width - 1) };
							const size_t i{ static_cast<size_t>(z) * width + x };
							const float a{ oldStack.heights[i] }, b{ newStack.heights[i] };
							float d{ 0.0f };
							if (a < FLT_MAX && b < FLT_MAX)
							{
								d = b - a;
							}
							offsets[static_cast<size_t>(r) * zen::kTerrainSamplesPerNode + c] = d;
							any = any || (d != 0.0f);
						}
					}
					if (any)
					{
						++changedSectors;
						if (onSector != nullptr)
						{
							onSector(user, sx, sz, offsets.data());
						}
					}
				}
			}

			// ---- 地形解析層(§13.19): 高さが変わったセクタの外接矩形 + ハロ。エディタは触ったノード(と祖先)を全体場から作り直すので、
			//      場は全体を新しい高さで計算して渡す(距離場と同じ)。Relief は累積和で安い・SunExposure は 2 m 格子。----
			if (changedSectors > 0)
			{
				uint32_t sx0{ newSrc.sectorsX }, sz0{ newSrc.sectorsZ }, sx1{ 0 }, sz1{ 0 };
				for (uint32_t sz = 0; sz < newSrc.sectorsZ; ++sz)
				{
					for (uint32_t sx = 0; sx < newSrc.sectorsX; ++sx)
					{
						bool any{ false };
						for (uint32_t r = 0; r < zen::kTerrainSamplesPerNode && !any; ++r)
						{
							const uint32_t z{ (std::min)(sz * kQuads + r, height - 1) };
							for (uint32_t c = 0; c < zen::kTerrainSamplesPerNode; ++c)
							{
								const size_t i{ static_cast<size_t>(z) * width + (std::min)(sx * kQuads + c, width - 1) };
								if (oldStack.heights[i] != newStack.heights[i]) { any = true; break; }
							}
						}
						if (!any) continue;
						sx0 = (std::min)(sx0, sx); sz0 = (std::min)(sz0, sz);
						sx1 = (std::max)(sx1, sx + 1); sz1 = (std::max)(sz1, sz + 1);
					}
				}
				const zen::TerrainWorldDataRect changed{ sx0 * kQuads, sz0 * kQuads, (std::min)(sx1 * kQuads + 1, width), (std::min)(sz1 * kQuads + 1, height) };
				const auto emit{ [&](uint32_t slot, const std::vector<uint8_t>& field, uint32_t halo) {
					zen::TerrainWorldDataRect r{};
					r.x0 = changed.x0 > halo ? changed.x0 - halo : 0;
					r.z0 = changed.z0 > halo ? changed.z0 - halo : 0;
					r.x1 = (std::min)(changed.x1 + halo, width);
					r.z1 = (std::min)(changed.z1 + halo, height);
					log.Write(0, "terraincook: live diff slot %u rect [%u,%u)x[%u,%u)", slot, r.x0, r.x1, r.z0, r.z1);
					if (onField != nullptr)
					{
						onField(user, slot, width, height, field.data(), r.x0, r.z0, r.x1, r.z1);
					}
				} };
				std::vector<uint8_t> relief{}, sun{};
				BuildReliefField(newSrc, newStack.heights, relief);
				emit(kGpuSlotRelief, relief, zen::TerrainReliefHaloTexels(kSpacing, ReliefParamsOf(newSrc)));
				BuildSunExposureField(newSrc, newStack.heights, sun);
				emit(kGpuSlotSunExposure, sun, (zen::TerrainSunExposureHaloTexels(kSpacing * static_cast<float>(kSunExposureFactor), SunParamsOf(newSrc)) + 1) * kSunExposureFactor);
			}

			// ---- 距離場(有限範囲 R): 種マスクの差から新しい全体場 + 変わった矩形 ----
			{
				std::vector<uint8_t> maskOld{}, maskNew{};
				const bool haveOld{ BuildRoadMask(oldSrc, maskOld) };
				const bool haveNew{ BuildRoadMask(newSrc, maskNew) };
				EmitDistanceDiff(kGpuSlotDistanceRoad, haveOld, maskOld, haveNew, maskNew,
					width, height, newSrc.roadDistanceRange, onField, user, log);
			}
			{
				std::vector<uint8_t> maskOld{}, maskNew{};
				const bool haveOld{ BuildWaterMask(oldSrc, oldStack.heights, maskOld) };
				const bool haveNew{ BuildWaterMask(newSrc, newStack.heights, maskNew) };
				EmitDistanceDiff(kGpuSlotDistanceWater, haveOld, maskOld, haveNew, maskNew,
					width, height, newSrc.waterDistanceRange, onField, user, log);
			}
		}
		// ---- Field(TerrainFields.md §3): 旧新を全体の場で評価し(= 変わっていない周囲の入力も読む)、変わった矩形を GPU スロット 10..13 へ ----
		{
			const size_t texels{ static_cast<size_t>(width) * height };
			const auto evaluate{ [&](const TerrainSource& s, const ComposedStack& stack, EvaluatedFields& out) {
				if (s.fieldPlans.empty()) return;
				std::vector<uint8_t> slope(texels);
				zen::BuildTerrainWorldDataField(stack.heights.data(), width, height, kSpacing, slope.data(), nullptr);
				EvaluateFields(s, stack.heights, slope.data(), out);
			} };
			EvaluatedFields fieldsOld{}, fieldsNew{};
			evaluate(oldSrc, oldStack, fieldsOld);
			evaluate(newSrc, newStack, fieldsNew);
			for (uint32_t slot = 0; slot < 4; ++slot)
			{
				std::vector<uint8_t>& before{ fieldsOld.slots[slot] };
				std::vector<uint8_t>& after{ fieldsNew.slots[slot] };
				if (before.empty() && after.empty()) continue;
				if (before.empty()) before.assign(texels, 0); // 層なし = 0
				if (after.empty()) after.assign(texels, 0);
				const zen::TerrainWorldDataRect dirty{ DiffRect(before, after, width, height) };
				if (dirty.Empty()) continue;
				const uint32_t gpuSlot{ 10u + slot };
				log.Write(0, "terraincook: live diff field slot %u rect [%u,%u)x[%u,%u)", gpuSlot, dirty.x0, dirty.x1, dirty.z0, dirty.z1);
				if (onField != nullptr)
				{
					onField(user, gpuSlot, width, height, after.data(), dirty.x0, dirty.z0, dirty.x1, dirty.z1);
				}
			}
		}
		log.Write(0, "terraincook: live diff %s -> %s: %u sectors changed (%zu -> %zu splines, %u -> %u generated layers)",
			oldPath.c_str(), newPath.c_str(), changedSectors, oldSrc.splines.size(), newSrc.splines.size(),
			oldStack.generatedLayerCount, newStack.generatedLayerCount);
		return 0;
	}
	[[nodiscard]] int EvaluateFieldImpl(const std::string& inPath, const std::string& fieldsPath, int32_t slot, int32_t row,
		uint8_t* outField, uint32_t outCapacity, uint32_t* outWidth, uint32_t* outHeight, uint32_t* outComponents, const LogSink& log)
	{
		TerrainSource src{};
		if (const int code{ ReadTerrainSource(inPath, fieldsPath, src, log) }; code != 0) return code;
		const CookFieldPlan* plan{ nullptr };
		for (const CookFieldPlan& p : src.fieldPlans)
		{
			if (p.slot == slot) plan = &p;
		}
		if (plan == nullptr)
		{
			log.Write(1, "terraincook: evaluate field: slot %d is not in the field plan", slot);
			return 7;
		}
		const size_t texels{ src.Texels() };
		const uint32_t components{ plan->SlotCount() };
		if (outWidth != nullptr) *outWidth = src.width;
		if (outHeight != nullptr) *outHeight = src.height;
		if (outComponents != nullptr) *outComponents = components;
		if (outField == nullptr || outCapacity < texels * components)
		{
			return 8; // 大きさだけ返す(呼び手が確保し直して呼ぶ)
		}
		ComposedStack composed{};
		ComposeEditLayers(src, composed);
		std::vector<uint8_t> slope(texels);
		zen::BuildTerrainWorldDataField(composed.heights.data(), src.width, src.height, kSpacing, slope.data(), nullptr);
		FieldSources sources{};
		sources.heights = &composed.heights;
		sources.slope = slope.data();
		std::vector<uint8_t> field{};
		for (uint32_t c = 0; c < components; ++c)
		{
			EvaluateFieldComponent(src, *plan, c, sources, row, field);
			std::memcpy(outField + c * texels, field.data(), texels);
		}
		return 0;
	}
}

extern "C"
{
	int ZenTerrainEvaluateField(const char* inPath, const char* fieldsPath, int32_t slot, int32_t stopRow,
		uint8_t* outField, uint32_t outCapacity, uint32_t* outWidth, uint32_t* outHeight, uint32_t* outComponents,
		ZenTerrainLogFn log, void* logUser)
	{
		const LogSink sink{ log, logUser };
		if (inPath == nullptr || inPath[0] == '\0' || fieldsPath == nullptr || fieldsPath[0] == '\0')
		{
			sink.Write(2, "terraincook: invalid arguments (inPath/fieldsPath)");
			return 1;
		}
		return EvaluateFieldImpl(inPath, fieldsPath, slot, stopRow, outField, outCapacity, outWidth, outHeight, outComponents, sink);
	}

	int ZenCookTerrain(const char* inPath, const char* fieldsPath, const char* outPath, ZenTerrainLogFn log, void* logUser)
	{
		const LogSink sink{ log, logUser };
		if (inPath == nullptr || inPath[0] == '\0' || outPath == nullptr || outPath[0] == '\0')
		{
			sink.Write(2, "terraincook: invalid arguments (inPath/outPath)");
			return 1;
		}
		return CookTerrainImpl(inPath, fieldsPath != nullptr ? fieldsPath : "", outPath, sink);
	}

	int ZenTerrainLiveDiff(const char* oldPath, const char* oldFieldsPath, const char* newPath, const char* newFieldsPath, uint32_t flags,
		ZenTerrainLiveSectorFn onSector, ZenTerrainLiveFieldFn onField, ZenTerrainLogFn log, void* logUser)
	{
		const LogSink sink{ log, logUser };
		if (oldPath == nullptr || oldPath[0] == '\0' || newPath == nullptr || newPath[0] == '\0')
		{
			sink.Write(2, "terraincook: invalid arguments (oldPath/newPath)");
			return 1;
		}
		return LiveDiffImpl(oldPath, oldFieldsPath != nullptr ? oldFieldsPath : "", newPath, newFieldsPath != nullptr ? newFieldsPath : "",
			(flags & ZEN_TERRAIN_LIVE_DIFF_FIELDS_ONLY) != 0, onSector, onField, logUser, sink);
	}
}
