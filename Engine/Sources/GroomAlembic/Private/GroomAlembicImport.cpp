#include <ZnGroomAlembic/GroomAlembicImport.h>

// Alembic(例外を使う)。本 TU は /EHsc(GroomAlembic.sharpmake.cs)。
#include <Alembic/AbcCoreFactory/All.h>
#include <Alembic/AbcGeom/All.h>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace zen
{
	namespace
	{
		namespace Abc = Alembic::Abc;
		namespace AbcGeom = Alembic::AbcGeom;

		[[nodiscard]] String ToString(const std::string& text)
		{
			return String{ reinterpret_cast<const char8_t*>(text.c_str()) };
		}

		/** 幅・属性の配列の 1 要素を、曲線 c・頂点 v に対して引く(スコープ = 要素数で判定)。 */
		struct ScopedIndex final
		{
			size_t count{ 0 };          // 配列の要素数
			size_t totalVertices{ 0 };
			size_t curveCount{ 0 };

			[[nodiscard]] bool Valid() const noexcept
			{
				return count == 1 || count == curveCount || count == totalVertices;
			}
			[[nodiscard]] size_t At(const size_t curve, const size_t vertex) const noexcept
			{
				if (count == totalVertices)
				{
					return vertex;
				}
				if (count == curveCount)
				{
					return curve;
				}
				return 0;
			}
		};

		struct Reader final
		{
			const GroomAlembicImportSettings& settings;
			GroomAlembicImportResult& result;
			Abc::ISampleSelector selector;

			void Visit(const Abc::IObject& object, const Imath::M44d& parentToWorld)
			{
				for (size_t i{ 0 }; i < object.getNumChildren(); ++i)
				{
					const Abc::IObject child{ object.getChild(i) };
					Imath::M44d childToWorld{ parentToWorld };
					if (AbcGeom::IXform::matches(child.getHeader()))
					{
						AbcGeom::IXform xform{ child, Abc::kWrapExisting };
						AbcGeom::XformSample sample{};
						xform.getSchema().get(sample, selector);
						// Alembic は行ベクトル(p' = p × M)。子 → 世界 = 子の局所 × 親 → 世界。
						childToWorld = sample.getInheritsXforms() ? sample.getMatrix() * parentToWorld : sample.getMatrix();
					}
					else if (AbcGeom::ICurves::matches(child.getHeader()))
					{
						ReadCurves(AbcGeom::ICurves{ child, Abc::kWrapExisting }, parentToWorld);
					}
					Visit(child, childToWorld);
				}
			}

			void ReadCurves(const AbcGeom::ICurves& curves, const Imath::M44d& toWorld)
			{
				const AbcGeom::ICurvesSchema& schema{ curves.getSchema() };
				AbcGeom::ICurvesSchema::Sample sample{};
				schema.get(sample, selector);
				const Abc::P3fArraySamplePtr positions{ sample.getPositions() };
				const Abc::Int32ArraySamplePtr counts{ sample.getCurvesNumVertices() };
				if (!positions || !counts)
				{
					return;
				}
				++result.curveObjects;
				if (sample.getType() != AbcGeom::kLinear)
				{
					++result.cubicCurveObjects; // 制御点を折れ線として読む(既知の近似)
				}
				const size_t curveCount{ counts->size() };
				const size_t totalVertices{ positions->size() };

				// 幅(直径)。頂点 / 曲線 / 定数。
				Abc::FloatArraySamplePtr widths{};
				const AbcGeom::IFloatGeomParam widthParam{ schema.getWidthsParam() };
				if (widthParam.valid())
				{
					widths = widthParam.getExpandedValue(selector).getVals();
				}
				const ScopedIndex widthIndex{ widths ? widths->size() : 0, totalVertices, curveCount };
				const bool useWidths{ widths && widthIndex.Valid() };
				result.hasWidths = result.hasWidths || useWidths;

				// 属性の規約(任意): groom_group_id(曲線ごとの整数)/ groom_root_uv(曲線ごとの 2 次元)。
				Abc::Int32ArraySamplePtr groupIds{};
				Abc::V2fArraySamplePtr rootUvs{};
				const Abc::ICompoundProperty arbitrary{ schema.getArbGeomParams() };
				if (arbitrary.valid())
				{
					if (const Abc::PropertyHeader* header{ arbitrary.getPropertyHeader("groom_group_id") };
						header != nullptr && AbcGeom::IInt32GeomParam::matches(*header))
					{
						groupIds = AbcGeom::IInt32GeomParam{ arbitrary, "groom_group_id" }.getExpandedValue(selector).getVals();
					}
					if (const Abc::PropertyHeader* header{ arbitrary.getPropertyHeader("groom_root_uv") };
						header != nullptr && AbcGeom::IV2fGeomParam::matches(*header))
					{
						rootUvs = AbcGeom::IV2fGeomParam{ arbitrary, "groom_root_uv" }.getExpandedValue(selector).getVals();
					}
				}
				const bool useGroupIds{ groupIds && groupIds->size() == curveCount };
				const bool useRootUvs{ rootUvs && rootUvs->size() == curveCount };
				result.hasGroupIds = result.hasGroupIds || useGroupIds;
				result.hasRootUvs = result.hasRootUvs || useRootUvs;

				const float scale{ settings.unitScale };
				size_t vertex{ 0 };
				for (size_t curve{ 0 }; curve < curveCount; ++curve)
				{
					const int32_t count{ (*counts)[curve] };
					if (count < 2 || vertex + static_cast<size_t>(count) > totalVertices)
					{
						++result.skippedStrands;
						vertex += static_cast<size_t>((std::max)(count, 0));
						continue;
					}
					GroomSourceStrand strand{};
					strand.firstPoint = static_cast<uint32_t>(result.source.positions.size());
					strand.pointCount = static_cast<uint32_t>(count);
					if (useGroupIds)
					{
						strand.group = static_cast<uint8_t>(std::clamp((*groupIds)[curve], 0, 255));
					}
					if (useRootUvs)
					{
						strand.rootU = (*rootUvs)[curve].x;
						strand.rootV = (*rootUvs)[curve].y;
					}
					for (int32_t k{ 0 }; k < count; ++k, ++vertex)
					{
						const Imath::V3f& local{ (*positions)[vertex] };
						Imath::V3d world{};
						toWorld.multVecMatrix(Imath::V3d{ local.x, local.y, local.z }, world);
						result.source.positions.push_back(Vector3f{ static_cast<float>(world.x) * scale,
							static_cast<float>(world.y) * scale, static_cast<float>(world.z) * scale });
						const float radius{ useWidths ? (*widths)[widthIndex.At(curve, vertex)] * 0.5f * scale : settings.defaultRadius };
						result.source.radii.push_back((std::max)(radius, 0.0f));
					}
					result.source.strands.push_back(strand);
				}
			}
		};
	}

	GroomAlembicImportResult ImportGroomAlembic(const StringView path, const GroomAlembicImportSettings& settings)
	{
		GroomAlembicImportResult result{};
		try
		{
			// 日本語のパスも開けるように、ストリームを自分で開いて渡す(Alembic の文字列パスは狭い文字)。
			const std::filesystem::path filePath{ std::u8string_view{ path.data(), path.size() } };
			auto stream{ std::make_unique<std::ifstream>(filePath, std::ios::binary) };
			if (!stream->is_open())
			{
				result.error = String{ u8"ファイルを開けない: " } + String{ path };
				return result;
			}
			std::vector<std::istream*> streams{ stream.get() };
			Alembic::AbcCoreFactory::IFactory factory{};
			Alembic::AbcCoreFactory::IFactory::CoreType coreType{};
			const Abc::IArchive archive{ factory.getArchive(streams, coreType) };
			if (!archive.valid())
			{
				result.error = String{ u8"Alembic(Ogawa)として読めない: " } + String{ path };
				return result;
			}
			Reader reader{ settings, result, Abc::ISampleSelector{ settings.sampleTime } };
			Imath::M44d identity{};
			identity.makeIdentity();
			reader.Visit(archive.getTop(), identity);
		}
		catch (const std::exception& exception)
		{
			result = GroomAlembicImportResult{};
			result.error = String{ u8"Alembic の読み込みに失敗: " } + ToString(exception.what());
			return result;
		}
		catch (...)
		{
			result = GroomAlembicImportResult{};
			result.error = String{ u8"Alembic の読み込みに失敗(不明な例外)" };
			return result;
		}
		if (result.source.strands.empty())
		{
			result.error = result.curveObjects == 0 ? String{ u8"曲線(ICurves)が 1 つも無い" } : String{ u8"有効な曲線(点 2 以上)が無い" };
			return result;
		}
		result.ok = true;
		return result;
	}
}
