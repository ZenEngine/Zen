#include "FbxImport.h"
#include <ZnCore/Strings/String.h>

#if ZEN_WITH_FBXSDK
#include <fbxsdk.h>

#include <algorithm>
#include <unordered_map>
#include <vector>
#endif

namespace zen
{
#if ZEN_WITH_FBXSDK
	namespace
	{
		[[nodiscard]] Vector3f ToVector3f(const FbxVector4& value) noexcept
		{
			return Vector3f{ static_cast<float>(value[0]), static_cast<float>(value[1]), static_cast<float>(value[2]) };
		}

		[[nodiscard]] LinearColor ToLinearColor(const FbxColor& value) noexcept
		{
			return LinearColor{
				static_cast<float>(value.mRed),
				static_cast<float>(value.mGreen),
				static_cast<float>(value.mBlue),
				static_cast<float>(value.mAlpha)
			};
		}

		/** 点を bakeTransform で変換(null なら素通し)。 */
		[[nodiscard]] Vector3f TransformPoint(const FbxAMatrix* m, const FbxVector4& p) noexcept
		{
			return m != nullptr ? ToVector3f(m->MultT(p)) : ToVector3f(p);
		}

		/**
		* 方向(法線/接線)を bakeTransform の線形部で変換して正規化(null なら素通し)。
		* 非一様スケールの法線は厳密には inverse-transpose だが、当面は線形部+正規化の近似で足りる。
		*/
		[[nodiscard]] Vector3f TransformDirection(const FbxAMatrix* m, const FbxVector4& d) noexcept
		{
			if (m == nullptr)
			{
				return ToVector3f(d);
			}
			static const FbxVector4 kOrigin{ 0.0, 0.0, 0.0, 1.0 };
			FbxVector4 v{ m->MultT(d) - m->MultT(kOrigin) };
			v.Normalize();
			return ToVector3f(v);
		}

		template<typename ElementType>
		[[nodiscard]] int32_t ResolveLayerElementIndex(const ElementType* element, int32_t controlPointIndex, int32_t polygonVertexIndex, int32_t polygonIndex) noexcept
		{
			if (!element)
				return -1;

			int32_t mappedIndex = -1;
			switch (element->GetMappingMode())
			{
			case FbxLayerElement::eByControlPoint:
				mappedIndex = controlPointIndex;
				break;
			case FbxLayerElement::eByPolygonVertex:
				mappedIndex = polygonVertexIndex;
				break;
			case FbxLayerElement::eByPolygon:
				mappedIndex = polygonIndex;
				break;
			case FbxLayerElement::eAllSame:
				mappedIndex = 0;
				break;
			default:
				return -1;
			}

			switch (element->GetReferenceMode())
			{
			case FbxLayerElement::eDirect:
				return mappedIndex;
			case FbxLayerElement::eIndex:
			case FbxLayerElement::eIndexToDirect:
				if (mappedIndex < 0 || mappedIndex >= element->GetIndexArray().GetCount())
					return -1;
				return element->GetIndexArray().GetAt(mappedIndex);
			default:
				return -1;
			}
		}

		[[nodiscard]] MeshPolygonGroupId ResolvePolygonGroup(const FbxMesh& fbxMesh, const std::vector<MeshPolygonGroupId>& polygonGroupMap, int32_t polygonIndex) noexcept
		{
			const FbxGeometryElementMaterial* materialElement = fbxMesh.GetElementMaterial();
			if (!materialElement || polygonGroupMap.empty())
				return MeshPolygonGroupId::Invalid();

			int32_t materialIndex = 0;
			switch (materialElement->GetMappingMode())
			{
			case FbxLayerElement::eAllSame:
				materialIndex = 0;
				break;
			case FbxLayerElement::eByPolygon:
				materialIndex = polygonIndex;
				break;
			default:
				return MeshPolygonGroupId::Invalid();
			}

			if (materialElement->GetReferenceMode() == FbxLayerElement::eIndexToDirect || materialElement->GetReferenceMode() == FbxLayerElement::eIndex)
			{
				if (materialIndex < 0 || materialIndex >= materialElement->GetIndexArray().GetCount())
					return MeshPolygonGroupId::Invalid();
				materialIndex = materialElement->GetIndexArray().GetAt(materialIndex);
			}

			if (materialIndex < 0 || static_cast<size_t>(materialIndex) >= polygonGroupMap.size())
				return MeshPolygonGroupId::Invalid();

			return polygonGroupMap[materialIndex];
		}

		[[nodiscard]] uint32_t ResolveSmoothingGroup(const FbxMesh& fbxMesh, int32_t polygonIndex) noexcept
		{
			const FbxGeometryElementSmoothing* smoothing = fbxMesh.GetElementSmoothing();
			if (!smoothing)
				return 0;
			int32_t smoothingIndex = ResolveLayerElementIndex(smoothing, 0, 0, polygonIndex);
			if (smoothingIndex < 0 || smoothingIndex >= smoothing->GetDirectArray().GetCount())
				return 0;

			return static_cast<uint32_t>(smoothing->GetDirectArray().GetAt(smoothingIndex));
		}

		void ImportTangents(const FbxMesh& fbxMesh, MeshDescriptor& outMesh, MeshFaceVertexId faceVertex, int32_t controlPointIndex, int32_t polygonVertexIndex, int32_t polygonIndex, bool importTangents, bool importBitangents, const FbxAMatrix* bakeTransform)
		{
			if (importTangents)
			{
				const FbxGeometryElementTangent* tangent = fbxMesh.GetElementTangent();
				int32_t tangentIndex = ResolveLayerElementIndex(tangent, controlPointIndex, polygonVertexIndex, polygonIndex);
				if (tangentIndex >= 0 && tangentIndex < tangent->GetDirectArray().GetCount())
					outMesh.SetFaceVertexTangent(faceVertex, TransformDirection(bakeTransform, tangent->GetDirectArray().GetAt(tangentIndex)));
			}

			if (importBitangents)
			{
				const FbxGeometryElementBinormal* bitangent = fbxMesh.GetElementBinormal();
				int32_t bitangentIndex = ResolveLayerElementIndex(bitangent, controlPointIndex, polygonVertexIndex, polygonIndex);
				if (bitangentIndex >= 0 && bitangentIndex < bitangent->GetDirectArray().GetCount())
					outMesh.SetFaceVertexBitangent(faceVertex, TransformDirection(bakeTransform, bitangent->GetDirectArray().GetAt(bitangentIndex)));
			}
		}

		void ImportColors(const FbxMesh& fbxMesh, MeshDescriptor& outMesh, MeshFaceVertexId faceVertex, int32_t controlPointIndex, int32_t polygonVertexIndex, int32_t polygonIndex, uint32_t maxColorChannels)
		{
			uint32_t colorChannelCount = std::min<uint32_t>(maxColorChannels, std::min<uint32_t>(kMaxMeshColorChannels, static_cast<uint32_t>(fbxMesh.GetElementVertexColorCount())));
			for (uint32_t colorChannel = 0; colorChannel < colorChannelCount; ++colorChannel)
			{
				const FbxGeometryElementVertexColor* vertexColor = fbxMesh.GetElementVertexColor(static_cast<int>(colorChannel));
				int32_t colorIndex = ResolveLayerElementIndex(vertexColor, controlPointIndex, polygonVertexIndex, polygonIndex);
				if (colorIndex >= 0 && colorIndex < vertexColor->GetDirectArray().GetCount())
					outMesh.SetFaceVertexColor(faceVertex, colorChannel, ToLinearColor(vertexColor->GetDirectArray().GetAt(colorIndex)));
			}
		}
	}
#endif

	FbxMeshImportResult AppendFbxMeshToMeshDescriptor(const fbxsdk::FbxMesh& fbxMesh, MeshDescriptor& outMesh, const FbxMeshImportOptions& options,
		const fbxsdk::FbxAMatrix* bakeTransform)
	{
#if ZEN_WITH_FBXSDK
		const int32_t controlPointCount = fbxMesh.GetControlPointsCount();
		if (controlPointCount <= 0)
			return FbxMeshImportResult::NullMesh;

		const int32_t polygonCount = fbxMesh.GetPolygonCount();
		const FbxVector4* controlPoints = fbxMesh.GetControlPoints();
		if (!controlPoints)
			return FbxMeshImportResult::NullMesh;

		int32_t faceVertexCount = 0;
		for (int32_t polygonIndex = 0; polygonIndex < polygonCount; ++polygonIndex)
		{
			int32_t polygonSize = fbxMesh.GetPolygonSize(polygonIndex);
			if (polygonSize < 3)
				return FbxMeshImportResult::InvalidPolygon;
			faceVertexCount += polygonSize;
		}

		outMesh.Reserve(
			outMesh.GetPointCount() + static_cast<size_t>(controlPointCount),
			outMesh.GetPolygonCount() + static_cast<size_t>(polygonCount),
			outMesh.GetFaceVertexCount() + static_cast<size_t>(faceVertexCount));

		std::vector<MeshPointId> pointMap{};
		pointMap.reserve(static_cast<size_t>(controlPointCount));
		for (int32_t controlPointIndex = 0; controlPointIndex < controlPointCount; ++controlPointIndex)
		{
			MeshPointId point = outMesh.AddPoint(TransformPoint(bakeTransform, controlPoints[controlPointIndex]));
			outMesh.SetPointSourceIndex(point, static_cast<uint32_t>(controlPointIndex));
			pointMap.push_back(point);
		}

		// polygon group = materialSlot は **FbxSurfaceMaterial 単位に統合**する。ノードのマテリアルリストに
		// 同一マテリアルが重複していても slot は増えない(UE/Unity と同じ「slot=マテリアル単位」)。
		std::vector<MeshPolygonGroupId> polygonGroupMap{}; // node material index → 統合後 group
		if (options.importMaterials)
		{
			const FbxNode* node = fbxMesh.GetNode();
			int32_t materialCount = node ? node->GetMaterialCount() : 0;
			polygonGroupMap.reserve(static_cast<size_t>(std::max(0, materialCount)));

			std::unordered_map<const FbxSurfaceMaterial*, MeshPolygonGroupId> uniqueGroups{};
			uint32_t nextSlot{ static_cast<uint32_t>(outMesh.GetPolygonGroupCount()) };
			for (int32_t materialIndex = 0; materialIndex < materialCount; ++materialIndex)
			{
				const FbxSurfaceMaterial* material = node->GetMaterial(materialIndex);
				if (const auto it{ uniqueGroups.find(material) }; it != uniqueGroups.end())
				{
					polygonGroupMap.push_back(it->second);
					continue;
				}
				const char* materialName = material ? material->GetName() : nullptr;
				const MeshPolygonGroupId group{ outMesh.AddPolygonGroup(
					materialName ? zen::AsUtf8(materialName) : zen::StringView{}, nextSlot++) };
				uniqueGroups.emplace(material, group);
				polygonGroupMap.push_back(group);
			}
		}

		FbxStringList uvSetNames{};
		if (options.importTexCoords)
			fbxMesh.GetUVSetNames(uvSetNames);

		std::vector<MeshPointId> polygonPoints{};
		int32_t polygonVertexIndex = 0;
		for (int32_t polygonIndex = 0; polygonIndex < polygonCount; ++polygonIndex)
		{
			int32_t polygonSize = fbxMesh.GetPolygonSize(polygonIndex);
			polygonPoints.clear();
			polygonPoints.reserve(static_cast<size_t>(polygonSize));

			for (int32_t localFaceVertexIndex = 0; localFaceVertexIndex < polygonSize; ++localFaceVertexIndex)
			{
				int32_t controlPointIndex = fbxMesh.GetPolygonVertex(polygonIndex, localFaceVertexIndex);
				if (controlPointIndex < 0 || controlPointIndex >= controlPointCount)
					return FbxMeshImportResult::InvalidPolygon;

				polygonPoints.push_back(pointMap[controlPointIndex]);
			}

			MeshPolygonId polygon = outMesh.AddPolygon(polygonPoints, ResolvePolygonGroup(fbxMesh, polygonGroupMap, polygonIndex), ResolveSmoothingGroup(fbxMesh, polygonIndex));
			if (!polygon.IsValid())
				return FbxMeshImportResult::InvalidPolygon;

			for (int32_t localFaceVertexIndex = 0; localFaceVertexIndex < polygonSize; ++localFaceVertexIndex, ++polygonVertexIndex)
			{
				MeshFaceVertexId faceVertex = outMesh.GetPolygonFaceVertexId(polygon, static_cast<uint32_t>(localFaceVertexIndex));
				int32_t controlPointIndex = fbxMesh.GetPolygonVertex(polygonIndex, localFaceVertexIndex);

				if (options.importNormals)
				{
					FbxVector4 normal{};
					if (fbxMesh.GetPolygonVertexNormal(polygonIndex, localFaceVertexIndex, normal))
						outMesh.SetFaceVertexNormal(faceVertex, TransformDirection(bakeTransform, normal));
				}

				ImportTangents(fbxMesh, outMesh, faceVertex, controlPointIndex, polygonVertexIndex, polygonIndex, options.importTangents, options.importBitangents, bakeTransform);

				if (options.importTexCoords)
				{
					uint32_t uvChannelCount = std::min<uint32_t>(options.maxTexCoordChannels, std::min<uint32_t>(kMaxMeshTexCoordChannels, static_cast<uint32_t>(uvSetNames.GetCount())));
					for (uint32_t uvChannel = 0; uvChannel < uvChannelCount; ++uvChannel)
					{
						FbxVector2 uv{};
						bool unmapped = false;
						if (fbxMesh.GetPolygonVertexUV(polygonIndex, localFaceVertexIndex, uvSetNames[static_cast<int>(uvChannel)], uv, unmapped) && !unmapped)
						{
							float v = static_cast<float>(uv[1]);
							if (options.flipTexCoordV)
								v = 1.0f - v;

							outMesh.SetFaceVertexTexCoord(faceVertex, uvChannel, MeshTexCoord2f{ static_cast<float>(uv[0]), v });
						}
					}
				}

				if (options.importVertexColors)
					ImportColors(fbxMesh, outMesh, faceVertex, controlPointIndex, polygonVertexIndex, polygonIndex, options.maxColorChannels);
			}
		}

		// connectivity(edge/point隣接)は遅延構築(AddPolygon が InvalidateConnectivity 済み)。
		// ここで eager に再構築すると、メッシュ追加ごとに蓄積全体を作り直し O(メッシュ数×総数) になる
		// (Sponza 等の多メッシュFBXでハング)。BuildRenderMesh は connectivity を使わないので呼ばない。
		return FbxMeshImportResult::Succeeded;
#else
		(void)fbxMesh;
		(void)outMesh;
		(void)options;
		(void)bakeTransform;
		return FbxMeshImportResult::FbxSdkNotEnabled;
#endif
	}
}
