#include <ZnGroomAlembic/GroomAlembicImport.h>
#include <ZnGroomCook/GroomCook.h>
#include <ZenTesting/TempDirectory.h>

// テストの .abc を書く(Ogawa)。
#include <Alembic/AbcCoreOgawa/All.h>
#include <Alembic/AbcGeom/All.h>

#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// Alembic の曲線 → GroomSource(Docs/Design/StrandHair.md §2.3)。テストの中で Alembic の書き込み API で .abc を作って読む。
namespace zen::test
{
	namespace
	{
		namespace Abc = Alembic::Abc;
		namespace AbcGeom = Alembic::AbcGeom;

		struct CurvesDesc final
		{
			std::vector<Imath::V3f> positions{};
			std::vector<int32_t> counts{};
			std::vector<float> widths{};           // 空 = 幅なし
			AbcGeom::GeometryScope widthScope{ AbcGeom::kVertexScope };
			AbcGeom::CurveType type{ AbcGeom::kLinear };
			std::vector<int32_t> groupIds{};       // 空 = 無し(曲線ごと)
			std::vector<Imath::V2f> rootUvs{};     // 空 = 無し(曲線ごと)
			Imath::V3d translation{ 0.0, 0.0, 0.0 }; // 親の Xform(0 なら Xform を置かない)
		};

		/** .abc を書く(ストリーム経由 = 日本語のパスも書ける)。 */
		void WriteAlembic(const std::filesystem::path& path, const std::vector<CurvesDesc>& objects)
		{
			std::ofstream stream{ path, std::ios::binary };
			ASSERT_TRUE(stream.is_open());
			{
				Abc::OArchive archive{ Alembic::AbcCoreOgawa::WriteArchive()(&stream, Abc::MetaData{}), Abc::kWrapExisting };
				uint32_t index{ 0 };
				for (const CurvesDesc& desc : objects)
				{
					Abc::OObject parent{ archive, Abc::kTop };
					AbcGeom::OXform xform{};
					if (desc.translation != Imath::V3d{ 0.0, 0.0, 0.0 })
					{
						xform = AbcGeom::OXform{ parent, "xform" + std::to_string(index) };
						AbcGeom::XformSample sample{};
						sample.setTranslation(desc.translation);
						xform.getSchema().set(sample);
						parent = xform;
					}
					AbcGeom::OCurves curves{ parent, "curves" + std::to_string(index) };
					const AbcGeom::OFloatGeomParam::Sample widths{ desc.widths.empty()
						? AbcGeom::OFloatGeomParam::Sample{}
						: AbcGeom::OFloatGeomParam::Sample{ Abc::FloatArraySample{ desc.widths }, desc.widthScope } };
					const AbcGeom::OCurvesSchema::Sample sample{ Abc::P3fArraySample{ desc.positions }, Abc::Int32ArraySample{ desc.counts },
						desc.type, AbcGeom::kNonPeriodic, widths };
					if (!desc.groupIds.empty())
					{
						AbcGeom::OInt32GeomParam group{ curves.getSchema().getArbGeomParams(), "groom_group_id", false, AbcGeom::kUniformScope, 1 };
						group.set(AbcGeom::OInt32GeomParam::Sample{ Abc::Int32ArraySample{ desc.groupIds }, AbcGeom::kUniformScope });
					}
					if (!desc.rootUvs.empty())
					{
						AbcGeom::OV2fGeomParam uv{ curves.getSchema().getArbGeomParams(), "groom_root_uv", false, AbcGeom::kUniformScope, 1 };
						uv.set(AbcGeom::OV2fGeomParam::Sample{ Abc::V2fArraySample{ desc.rootUvs }, AbcGeom::kUniformScope });
					}
					curves.getSchema().set(sample);
					++index;
				}
			}
		}

		[[nodiscard]] String ToUtf8(const std::filesystem::path& path)
		{
			const std::u8string text{ path.u8string() };
			return String{ text.c_str() };
		}
	}

	/**
	* 2 本の曲線(3 点・2 点)を、平行移動した Xform の子に置き、頂点ごとの幅・曲線ごとの group / root UV を付ける。
	* 位置は親の変換と単位の倍率を掛けたもの、半径 = 幅 / 2 × 倍率、点の範囲・グループ・UV がそのまま入る。
	*/
	TEST(GroomAlembicImport, CurvesWithParentTransformWidthsAndGroomAttributes)
	{
		const TempDirectory scratch{ "zen-groom-alembic" };
		const std::filesystem::path path{ scratch.Path() / "groom.abc" };
		CurvesDesc desc{};
		desc.positions = { { 0, 0, 0 }, { 0, 1, 0 }, { 0, 2, 0 }, { 1, 0, 0 }, { 1, 1, 0 } };
		desc.counts = { 3, 2 };
		desc.widths = { 0.2f, 0.1f, 0.05f, 0.4f, 0.2f };
		desc.groupIds = { 2, 5 };
		desc.rootUvs = { { 0.25f, 0.5f }, { 0.75f, 0.125f } };
		desc.translation = Imath::V3d{ 10.0, 0.0, -5.0 };
		WriteAlembic(path, { desc });

		GroomAlembicImportSettings settings{};
		settings.unitScale = 0.01f; // cm → m
		const GroomAlembicImportResult result{ ImportGroomAlembic(ToUtf8(path), settings) };
		ASSERT_TRUE(result.ok) << AsChar(result.error.c_str());
		EXPECT_EQ(result.curveObjects, 1u);
		EXPECT_EQ(result.skippedStrands, 0u);
		EXPECT_TRUE(result.hasWidths);
		EXPECT_TRUE(result.hasGroupIds);
		EXPECT_TRUE(result.hasRootUvs);
		ASSERT_EQ(result.source.strands.size(), 2u);
		ASSERT_EQ(result.source.positions.size(), 5u);
		EXPECT_EQ(result.source.strands[0].firstPoint, 0u);
		EXPECT_EQ(result.source.strands[0].pointCount, 3u);
		EXPECT_EQ(result.source.strands[1].firstPoint, 3u);
		EXPECT_EQ(result.source.strands[1].pointCount, 2u);
		EXPECT_EQ(result.source.strands[0].group, 2u);
		EXPECT_EQ(result.source.strands[1].group, 5u);
		EXPECT_FLOAT_EQ(result.source.strands[1].rootU, 0.75f);
		EXPECT_FLOAT_EQ(result.source.strands[1].rootV, 0.125f);
		// (0, 2, 0) + (10, 0, −5) = (10, 2, −5) × 0.01。
		EXPECT_NEAR(result.source.positions[2].GetX(), 0.10f, 1.0e-6f);
		EXPECT_NEAR(result.source.positions[2].GetY(), 0.02f, 1.0e-6f);
		EXPECT_NEAR(result.source.positions[2].GetZ(), -0.05f, 1.0e-6f);
		EXPECT_NEAR(result.source.radii[0], 0.2f * 0.5f * 0.01f, 1.0e-7f);
		EXPECT_NEAR(result.source.radii[3], 0.4f * 0.5f * 0.01f, 1.0e-7f);
	}

	/**
	* 幅のスコープ: 定数(1 個)と曲線ごと。幅の無い曲線は既定の半径。3 次の曲線は数えて折れ線として読む。
	* 点が 2 未満の曲線は捨てて数える。複数の ICurves を 1 つの GroomSource に集める。
	*/
	TEST(GroomAlembicImport, WidthScopesDefaultsCubicAndDegenerateCurves)
	{
		const TempDirectory scratch{ "zen-groom-alembic" };
		const std::filesystem::path path{ scratch.Path() / "scopes.abc" };
		CurvesDesc constant{};
		constant.positions = { { 0, 0, 0 }, { 0, 1, 0 }, { 5, 5, 5 } };
		constant.counts = { 2, 1 }; // 2 本目は 1 点 = 捨てる
		constant.widths = { 0.01f };
		constant.widthScope = AbcGeom::kConstantScope;
		CurvesDesc uniform{};
		uniform.positions = { { 0, 0, 0 }, { 0, 1, 0 }, { 1, 0, 0 }, { 1, 1, 0 } };
		uniform.counts = { 2, 2 };
		uniform.widths = { 0.02f, 0.04f };
		uniform.widthScope = AbcGeom::kUniformScope;
		CurvesDesc none{};
		none.positions = { { 0, 0, 0 }, { 0, 1, 0 }, { 0, 2, 0 }, { 0, 3, 0 } };
		none.counts = { 4 };
		none.type = AbcGeom::kCubic;
		WriteAlembic(path, { constant, uniform, none });

		GroomAlembicImportSettings settings{};
		settings.defaultRadius = 0.0001f;
		const GroomAlembicImportResult result{ ImportGroomAlembic(ToUtf8(path), settings) };
		ASSERT_TRUE(result.ok) << AsChar(result.error.c_str());
		EXPECT_EQ(result.curveObjects, 3u);
		EXPECT_EQ(result.cubicCurveObjects, 1u);
		EXPECT_EQ(result.skippedStrands, 1u);
		ASSERT_EQ(result.source.strands.size(), 4u);
		EXPECT_FLOAT_EQ(result.source.radii[0], 0.005f);
		EXPECT_FLOAT_EQ(result.source.radii[1], 0.005f);
		const uint32_t uniformSecond{ result.source.strands[2].firstPoint };
		EXPECT_FLOAT_EQ(result.source.radii[uniformSecond], 0.02f);
		const uint32_t noneFirst{ result.source.strands[3].firstPoint };
		EXPECT_FLOAT_EQ(result.source.radii[noneFirst], 0.0001f);
		EXPECT_EQ(result.source.strands[3].pointCount, 4u);
	}

	/** 開けない・Alembic でない・曲線が無いは ok = false で理由を返す(黙って空を返さない)。日本語のパスも開ける。 */
	TEST(GroomAlembicImport, ErrorsAreReportedAndNonAsciiPathsOpen)
	{
		const TempDirectory scratch{ "zen-groom-alembic" };
		const GroomAlembicImportResult missing{ ImportGroomAlembic(ToUtf8(scratch.Path() / "missing.abc"), {}) };
		EXPECT_FALSE(missing.ok);
		EXPECT_FALSE(missing.error.empty());

		const std::filesystem::path garbage{ scratch.Path() / "garbage.abc" };
		{
			std::ofstream stream{ garbage, std::ios::binary };
			stream << "this is not an alembic archive";
		}
		const GroomAlembicImportResult notAlembic{ ImportGroomAlembic(ToUtf8(garbage), {}) };
		EXPECT_FALSE(notAlembic.ok);
		EXPECT_FALSE(notAlembic.error.empty());

		const std::filesystem::path empty{ scratch.Path() / "empty.abc" };
		WriteAlembic(empty, {});
		const GroomAlembicImportResult noCurves{ ImportGroomAlembic(ToUtf8(empty), {}) };
		EXPECT_FALSE(noCurves.ok);
		EXPECT_EQ(noCurves.curveObjects, 0u);

		const std::filesystem::path japanese{ scratch.Path() / std::filesystem::path{ u8"髪のテスト.abc" } };
		CurvesDesc desc{};
		desc.positions = { { 0, 0, 0 }, { 0, 1, 0 } };
		desc.counts = { 2 };
		WriteAlembic(japanese, { desc });
		const GroomAlembicImportResult result{ ImportGroomAlembic(ToUtf8(japanese), {}) };
		EXPECT_TRUE(result.ok) << AsChar(result.error.c_str());
	}

	/** 読んだソースはそのまま cook できる(取り込み → cook の往復)。 */
	TEST(GroomAlembicImport, ImportedSourceCooks)
	{
		const TempDirectory scratch{ "zen-groom-alembic" };
		const std::filesystem::path path{ scratch.Path() / "cook.abc" };
		CurvesDesc desc{};
		for (int32_t strand{ 0 }; strand < 200; ++strand)
		{
			const float x{ static_cast<float>(strand % 20) * 0.5f };
			const float z{ static_cast<float>(strand / 20) * 0.5f };
			for (int32_t k{ 0 }; k < 12; ++k)
			{
				desc.positions.push_back({ x + 0.1f * static_cast<float>(k), 10.0f - static_cast<float>(k), z });
			}
			desc.counts.push_back(12);
		}
		desc.widths = { 0.008f };
		desc.widthScope = AbcGeom::kConstantScope;
		WriteAlembic(path, { desc });

		GroomAlembicImportSettings settings{};
		settings.unitScale = 0.01f;
		const GroomAlembicImportResult imported{ ImportGroomAlembic(ToUtf8(path), settings) };
		ASSERT_TRUE(imported.ok) << AsChar(imported.error.c_str());
		ASSERT_EQ(imported.source.strands.size(), 200u);
		const GroomCookResult cooked{ CookGroom(imported.source, GroomCookSettings{}) };
		ASSERT_TRUE(cooked.ok) << AsChar(cooked.error.c_str());
		EXPECT_EQ(cooked.cooked.strands.size(), 200u);
		EXPECT_FALSE(cooked.cooked.clusters.empty());
	}
}
