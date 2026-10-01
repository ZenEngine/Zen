#include "GltfImport.h"

#include <ZnCore/Misc/ThirdPartyWarnings.h>
#include <ZnCore/Strings/String.h>
#include <ZnMesh/MeshAttributeChannel.h>
#include <ZnMesh/MeshTypes.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <tiny_gltf_v3.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <unordered_map>

namespace zen
{
	namespace
	{
		[[nodiscard]] std::string_view ToView(const tg3_str& text)
		{
			return text.data != nullptr ? std::string_view{ text.data, text.len } : std::string_view{};
		}

		// accessor の生バッファ view(stride 解決済み)。component_type/normalized を保持し
		// float への正規化読み出しを提供する。sparse は未対応(呼び出し側で警告)。
		struct AccessorView final
		{
			const uint8_t* data{ nullptr };
			size_t stride{ 0 };
			size_t count{ 0 };
			int32_t componentType{ 0 };
			int32_t numComponents{ 0 };
			int32_t normalized{ 0 };

			[[nodiscard]] bool IsValid() const { return data != nullptr; }

			// 要素 elem の成分 comp を float として読む(整数型は spec どおり normalized 変換)。
			[[nodiscard]] float ReadFloat(size_t elem, int comp) const
			{
				const uint8_t* p{ data + elem * stride };
				switch (componentType)
				{
				case TG3_COMPONENT_TYPE_FLOAT:
				{
					float value{};
					std::memcpy(&value, p + comp * 4, 4);
					return value;
				}
				case TG3_COMPONENT_TYPE_UNSIGNED_BYTE:
				{
					const uint8_t value{ p[comp] };
					return normalized != 0 ? static_cast<float>(value) / 255.0f : static_cast<float>(value);
				}
				case TG3_COMPONENT_TYPE_BYTE:
				{
					const int8_t value{ static_cast<int8_t>(p[comp]) };
					if (normalized == 0)
					{
						return static_cast<float>(value);
					}
					const float scaled{ static_cast<float>(value) / 127.0f };
					return scaled < -1.0f ? -1.0f : scaled;
				}
				case TG3_COMPONENT_TYPE_UNSIGNED_SHORT:
				{
					uint16_t value{};
					std::memcpy(&value, p + comp * 2, 2);
					return normalized != 0 ? static_cast<float>(value) / 65535.0f : static_cast<float>(value);
				}
				case TG3_COMPONENT_TYPE_SHORT:
				{
					int16_t value{};
					std::memcpy(&value, p + comp * 2, 2);
					if (normalized == 0)
					{
						return static_cast<float>(value);
					}
					const float scaled{ static_cast<float>(value) / 32767.0f };
					return scaled < -1.0f ? -1.0f : scaled;
				}
				default:
					return 0.0f;
				}
			}

			// 要素 elem を index として読む(POSITION 数を超える値は呼び出し側で検証)。
			[[nodiscard]] uint32_t ReadIndex(size_t elem) const
			{
				const uint8_t* p{ data + elem * stride };
				switch (componentType)
				{
				case TG3_COMPONENT_TYPE_UNSIGNED_BYTE:
					return p[0];
				case TG3_COMPONENT_TYPE_UNSIGNED_SHORT:
				{
					uint16_t value{};
					std::memcpy(&value, p, 2);
					return value;
				}
				case TG3_COMPONENT_TYPE_UNSIGNED_INT:
				{
					uint32_t value{};
					std::memcpy(&value, p, 4);
					return value;
				}
				default:
					return 0;
				}
			}
		};

		[[nodiscard]] AccessorView MakeAccessorView(const tg3_model& model, const int32_t accessorIndex)
		{
			AccessorView view{};
			if (accessorIndex < 0 || static_cast<uint32_t>(accessorIndex) >= model.accessors_count)
			{
				return view;
			}
			const tg3_accessor& accessor{ model.accessors[accessorIndex] };
			if (accessor.sparse.is_sparse != 0)
			{
				std::printf("[warn] sparse accessor %d not supported, attribute skipped\n", accessorIndex);
				RecordGltfGeometryUnsupported("sparse accessor は未対応(該当の属性を捨てた)");
				return view;
			}
			if (accessor.buffer_view < 0 || static_cast<uint32_t>(accessor.buffer_view) >= model.buffer_views_count)
			{
				return view;
			}
			const tg3_buffer_view& bufferView{ model.buffer_views[accessor.buffer_view] };
			if (bufferView.buffer < 0 || static_cast<uint32_t>(bufferView.buffer) >= model.buffers_count)
			{
				return view;
			}
			const tg3_buffer& buffer{ model.buffers[bufferView.buffer] };
			const int32_t stride{ tg3_accessor_byte_stride(&accessor, &bufferView) };
			if (stride <= 0 || buffer.data.data == nullptr)
			{
				return view;
			}
			const size_t begin{ static_cast<size_t>(bufferView.byte_offset + accessor.byte_offset) };
			const size_t elementSize{
				static_cast<size_t>(tg3_component_size(accessor.component_type))
					* static_cast<size_t>(tg3_num_components(accessor.type)) };
			const size_t end{ begin
				+ (accessor.count > 0 ? (accessor.count - 1) * static_cast<size_t>(stride) : 0) + elementSize };
			if (accessor.count == 0 || elementSize == 0 || end > buffer.data.count)
			{
				return view;
			}
			view.data = buffer.data.data + begin;
			view.stride = static_cast<size_t>(stride);
			view.count = static_cast<size_t>(accessor.count);
			view.componentType = accessor.component_type;
			view.numComponents = tg3_num_components(accessor.type);
			view.normalized = accessor.normalized;
			return view;
		}

		[[nodiscard]] int32_t FindAttribute(const tg3_primitive& primitive, const char* name)
		{
			for (uint32_t i = 0; i < primitive.attributes_count; ++i)
			{
				if (ToView(primitive.attributes[i].key) == name)
				{
					return primitive.attributes[i].value;
				}
			}
			return -1;
		}
	}

	GltfMeshImportResult AppendGltfMeshToMeshDescriptor(
		const tg3_model& model, const tg3_mesh& mesh,
		const std::vector<std::string>& materialNames, const float unitScale, MeshDescriptor& outMesh)
	{
		const std::string meshName{ ToView(mesh.name) };

		// polygon group = materialSlot は **マテリアル単位に統合**(FBX 経路と同じ)。
		std::unordered_map<int32_t, MeshPolygonGroupId> groupByMaterial{};
		const auto resolveGroup = [&](const int32_t materialIndex) -> MeshPolygonGroupId
		{
			if (const auto it{ groupByMaterial.find(materialIndex) }; it != groupByMaterial.end())
			{
				return it->second;
			}
			const char* name{ materialIndex >= 0 && static_cast<size_t>(materialIndex) < materialNames.size()
				? materialNames[materialIndex].c_str() : nullptr };
			const uint32_t nextSlot{ static_cast<uint32_t>(outMesh.GetPolygonGroupCount()) };
			const MeshPolygonGroupId group{ outMesh.AddPolygonGroup(
				name != nullptr ? AsUtf8(name) : StringView{}, nextSlot) };
			groupByMaterial.emplace(materialIndex, group);
			return group;
		};

		size_t triangleCount{ 0 };
		bool anyNormalProvided{ false };
		bool anyNormalMissing{ false };

		for (uint32_t primitiveIndex = 0; primitiveIndex < mesh.primitives_count; ++primitiveIndex)
		{
			const tg3_primitive& primitive{ mesh.primitives[primitiveIndex] };
			// mode 省略(-1)は仕様の既定 = TRIANGLES。それ以外の位相は未対応(黙って捨てない)。
			if (primitive.mode != TG3_MODE_TRIANGLES && primitive.mode != -1)
			{
				std::printf("[warn] mesh '%s' primitive %u: non-triangle mode %d not supported, skipped\n",
					meshName.c_str(), primitiveIndex, primitive.mode);
				RecordGltfGeometryUnsupported("三角形以外の primitive(mode " + std::to_string(primitive.mode) + ")は未対応(捨てた)");
				continue;
			}

			const AccessorView positions{ MakeAccessorView(model, FindAttribute(primitive, "POSITION")) };
			if (!positions.IsValid() || positions.numComponents < 3)
			{
				std::printf("[warn] mesh '%s' primitive %u: missing/invalid POSITION, skipped\n",
					meshName.c_str(), primitiveIndex);
				continue;
			}
			const AccessorView normals{ MakeAccessorView(model, FindAttribute(primitive, "NORMAL")) };
			const AccessorView texCoords{ MakeAccessorView(model, FindAttribute(primitive, "TEXCOORD_0")) };
			if (FindAttribute(primitive, "TEXCOORD_1") >= 0)
			{
				std::printf("[warn] mesh '%s' primitive %u: TEXCOORD_1+ not imported (UV0 only)\n",
					meshName.c_str(), primitiveIndex);
				RecordGltfGeometryUnsupported("TEXCOORD_1(第 2 UV)は未対応(UV0 だけ取り込んだ)");
			}
			if (FindAttribute(primitive, "COLOR_0") >= 0)
			{
				std::printf("[warn] mesh '%s' primitive %u: COLOR_0 not imported\n", meshName.c_str(), primitiveIndex);
				RecordGltfGeometryUnsupported("COLOR_0(頂点カラー)は未対応(捨てた)");
			}

			// primitive ごとに point を追加する(primitive 間の位置共有は BuildRenderMesh の溶接に任せる)。
			std::vector<MeshPointId> pointMap{};
			pointMap.reserve(positions.count);
			for (size_t vertexIndex = 0; vertexIndex < positions.count; ++vertexIndex)
			{
				const Vector3f position{
					positions.ReadFloat(vertexIndex, 0) * unitScale,
					positions.ReadFloat(vertexIndex, 1) * unitScale,
					positions.ReadFloat(vertexIndex, 2) * unitScale };
				pointMap.push_back(outMesh.AddPoint(position));
			}

			// index 列(index 無し primitive は暗黙の 0..N-1)。
			AccessorView indices{};
			size_t indexCount{ positions.count };
			if (primitive.indices >= 0)
			{
				indices = MakeAccessorView(model, primitive.indices);
				if (!indices.IsValid())
				{
					std::printf("[warn] mesh '%s' primitive %u: invalid index accessor, skipped\n",
						meshName.c_str(), primitiveIndex);
					continue;
				}
				indexCount = indices.count;
			}
			const auto readIndex = [&](const size_t i) -> uint32_t
			{
				return indices.IsValid() ? indices.ReadIndex(i) : static_cast<uint32_t>(i);
			};

			const MeshPolygonGroupId group{ resolveGroup(primitive.material) };
			const bool hasNormals{ normals.IsValid() && normals.numComponents >= 3 };
			const bool hasTexCoords{ texCoords.IsValid() && texCoords.numComponents >= 2 };
			anyNormalProvided = anyNormalProvided || hasNormals;

			for (size_t triangleBegin = 0; triangleBegin + 2 < indexCount; triangleBegin += 3)
			{
				const uint32_t i0{ readIndex(triangleBegin) };
				const uint32_t i1{ readIndex(triangleBegin + 1) };
				const uint32_t i2{ readIndex(triangleBegin + 2) };
				if (i0 >= pointMap.size() || i1 >= pointMap.size() || i2 >= pointMap.size())
				{
					std::printf("[warn] mesh '%s' primitive %u: index out of range, triangle skipped\n",
						meshName.c_str(), primitiveIndex);
					continue;
				}
				// glTF の CCW 巻き順のまま追加する(座標系パススルー。BuildRenderMesh も CCW 既定)。
				const MeshPolygonId polygon{ outMesh.AddTriangle(pointMap[i0], pointMap[i1], pointMap[i2], group) };
				if (!polygon.IsValid())
				{
					continue;
				}
				++triangleCount;
				const uint32_t sourceIndices[3]{ i0, i1, i2 };
				for (uint32_t corner = 0; corner < 3; ++corner)
				{
					const MeshFaceVertexId faceVertex{ outMesh.GetPolygonFaceVertexId(polygon, corner) };
					const size_t source{ sourceIndices[corner] };
					if (hasNormals)
					{
						outMesh.SetFaceVertexNormal(faceVertex, Vector3f{
							normals.ReadFloat(source, 0),
							normals.ReadFloat(source, 1),
							normals.ReadFloat(source, 2) });
					}
					if (hasTexCoords)
					{
						// V フリップしない: glTF は top-left origin = エンジン規約(FBX だけが反転)。
						outMesh.SetFaceVertexTexCoord(faceVertex, 0, MeshTexCoord2f{
							texCoords.ReadFloat(source, 0),
							texCoords.ReadFloat(source, 1) });
					}
				}
			}
			if (!hasNormals)
			{
				anyNormalMissing = true;
			}
		}

		if (triangleCount == 0)
		{
			return GltfMeshImportResult::Empty;
		}

		// NORMAL 全欠落はジオメトリから計算する。供給/欠落が混在する場合、計算は既存法線も
		// 上書きしてしまうため供給側を優先して計算しない(欠落分はゼロ法線=要素は稀)。
		if (anyNormalMissing && !anyNormalProvided)
		{
			outMesh.ComputeFaceVertexNormals();
		}
		else if (anyNormalMissing)
		{
			std::printf("[warn] mesh '%s': some primitives lack NORMAL while others provide it; "
				"missing normals left unset\n", meshName.c_str());
			RecordGltfGeometryUnsupported("mesh '" + meshName + "': NORMAL の有無が primitive で混在(欠けた法線は未設定)");
		}
		return GltfMeshImportResult::Succeeded;
	}

	namespace
	{
		[[nodiscard]] std::vector<std::string>& GeometryUnsupported()
		{
			static std::vector<std::string> messages{};
			return messages;
		}
	}

	void RecordGltfGeometryUnsupported(std::string message)
	{
		std::vector<std::string>& messages{ GeometryUnsupported() };
		if (std::find(messages.begin(), messages.end(), message) == messages.end())
		{
			messages.push_back(std::move(message));
		}
	}

	std::vector<std::string> TakeGltfGeometryUnsupported()
	{
		std::vector<std::string> result{};
		result.swap(GeometryUnsupported());
		return result;
	}
}
