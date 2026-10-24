#include "FbxImport.h"
#include <ZnCore/Strings/String.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace zen
{
	namespace
	{
		[[nodiscard]] Vector3f ToVector3f(const ufbx_vec3& value) noexcept
		{
			return Vector3f{ static_cast<float>(value.x), static_cast<float>(value.y), static_cast<float>(value.z) };
		}

		[[nodiscard]] LinearColor ToLinearColor(const ufbx_vec4& value) noexcept
		{
			return LinearColor{
				static_cast<float>(value.x),
				static_cast<float>(value.y),
				static_cast<float>(value.z),
				static_cast<float>(value.w)
			};
		}

		[[nodiscard]] ufbx_vec3 Normalized(ufbx_vec3 v) noexcept
		{
			const ufbx_real length{ std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z) };
			if (length > 0.0)
			{
				v.x /= length;
				v.y /= length;
				v.z /= length;
			}
			return v;
		}

		/** 点を bakeTransform で変換(null なら素通し)。 */
		[[nodiscard]] Vector3f TransformPoint(const ufbx_matrix* m, const ufbx_vec3& p) noexcept
		{
			return m != nullptr ? ToVector3f(ufbx_transform_position(m, p)) : ToVector3f(p);
		}

		/**
		* 面内方向(接線/従接線)を bakeTransform の線形部で変換して正規化(null なら素通し)。
		* 接線は面に沿うベクトルなので通常の線形変換が正しい(inverse-transpose が要るのは法線だけ)。
		*/
		[[nodiscard]] Vector3f TransformDirection(const ufbx_matrix* m, const ufbx_vec3& d) noexcept
		{
			if (m == nullptr)
			{
				return ToVector3f(d);
			}
			return ToVector3f(Normalized(ufbx_transform_direction(m, d)));
		}

		/**
		* 法線を bake 変換の **inverse-transpose** 線形部で変換して正規化(null なら素通し)。
		* 線形部そのままだと非一様スケールで法線が面に直交しなくなる(ランタイム側の余因子行列化と同じ理由)。
		* 引数は bake 変換の逆行列(呼び出し側がメッシュごとに 1 回だけ計算する)。
		* ufbx 行列は列ベクトル規約(v' = M·v、cols[i] が基底)なので、転置適用は
		* out_i = Σ_j inv[j][i]·d_j = dot(inv.cols[i], d) になる。
		*/
		[[nodiscard]] Vector3f TransformNormal(const ufbx_matrix* inverseBakeTransform, const ufbx_vec3& d) noexcept
		{
			if (inverseBakeTransform == nullptr)
			{
				return ToVector3f(d);
			}
			const ufbx_matrix& inv{ *inverseBakeTransform };
			ufbx_vec3 v{};
			v.x = inv.cols[0].x * d.x + inv.cols[0].y * d.y + inv.cols[0].z * d.z;
			v.y = inv.cols[1].x * d.x + inv.cols[1].y * d.y + inv.cols[1].z * d.z;
			v.z = inv.cols[2].x * d.x + inv.cols[2].y * d.y + inv.cols[2].z * d.z;
			return ToVector3f(Normalized(v));
		}

		/**
		* スムージンググループの生値(ByPolygon 整数マスク)。ufbx は `face_smoothing` を bool にしか
		* 持たないので、`ufbx_load_opts.retain_dom` で保持した DOM から LayerElementSmoothing の
		* 整数配列を読み直す(FBX SDK と同じ情報量を維持する)。
		*/
		struct FbxSmoothingSource final
		{
			const int32_t* groups32{ nullptr };
			const int64_t* groups64{ nullptr };
			size_t count{ 0 };
			const bool* faceSmooth{ nullptr }; // DOM 不在時の近似(ufbx の bool)
			size_t faceSmoothCount{ 0 };
		};

		[[nodiscard]] bool DomStringEquals(const ufbx_dom_value& value, const char* text) noexcept
		{
			return value.type == UFBX_DOM_VALUE_STRING && value.value_str.length == std::strlen(text)
				&& std::memcmp(value.value_str.data, text, value.value_str.length) == 0;
		}

		[[nodiscard]] FbxSmoothingSource ResolveSmoothingSource(const ufbx_mesh& fbxMesh) noexcept
		{
			FbxSmoothingSource source{};
			if (fbxMesh.face_smoothing.count > 0)
			{
				source.faceSmooth = fbxMesh.face_smoothing.data;
				source.faceSmoothCount = fbxMesh.face_smoothing.count;
			}
			const ufbx_dom_node* dom{ fbxMesh.element.dom_node };
			if (dom == nullptr)
			{
				return source;
			}
			// 複数レイヤーがあり得るが、FBX SDK の GetElementSmoothing()(レイヤー 0)と同じく先頭を採る。
			for (size_t childIndex = 0; childIndex < dom->children.count; ++childIndex)
			{
				const ufbx_dom_node* layer{ dom->children.data[childIndex] };
				if (layer->name.length != 21 || std::memcmp(layer->name.data, "LayerElementSmoothing", 21) != 0)
				{
					continue;
				}
				const ufbx_dom_node* mapping{ ufbx_dom_find(layer, "MappingInformationType") };
				if (mapping == nullptr || mapping->values.count == 0 || !DomStringEquals(mapping->values.data[0], "ByPolygon"))
				{
					return source; // ByEdge 等は FBX SDK 時代も未対応(Unspecified)
				}
				const ufbx_dom_node* smoothing{ ufbx_dom_find(layer, "Smoothing") };
				if (smoothing == nullptr || smoothing->values.count == 0)
				{
					return source;
				}
				const ufbx_dom_value& array{ smoothing->values.data[0] };
				if (array.type == UFBX_DOM_VALUE_ARRAY_I32)
				{
					source.groups32 = static_cast<const int32_t*>(array.value_blob.data);
					source.count = array.value_blob.size / sizeof(int32_t);
				}
				else if (array.type == UFBX_DOM_VALUE_ARRAY_I64)
				{
					source.groups64 = static_cast<const int64_t*>(array.value_blob.data);
					source.count = array.value_blob.size / sizeof(int64_t);
				}
				return source;
			}
			return source;
		}

		struct FbxResolvedSmoothing final
		{
			uint32_t group{ 0 };
			MeshSmoothingMode mode{ MeshSmoothingMode::Unspecified };
		};

		/**
		* smoothing の欠落と明示指定を区別して取り込む:
		* 要素なし = Unspecified(角度しきい値で生成)、値 0 = 明示 Hard、値 != 0 = GroupMask。
		* 値 0 を Unspecified に潰すと「明示ハードエッジ」が角度判定で平滑化されてしまう。
		* DOM が無い場合は ufbx の bool を使う(false = Hard、true = 全スムース面で 1 グループ共有)。
		*/
		[[nodiscard]] FbxResolvedSmoothing ResolveSmoothing(const FbxSmoothingSource& source, size_t polygonIndex) noexcept
		{
			if (polygonIndex < source.count)
			{
				const uint32_t group{ source.groups32 != nullptr
					? static_cast<uint32_t>(source.groups32[polygonIndex])
					: static_cast<uint32_t>(source.groups64[polygonIndex]) };
				return FbxResolvedSmoothing{ group, group == 0 ? MeshSmoothingMode::Hard : MeshSmoothingMode::GroupMask };
			}
			if (polygonIndex < source.faceSmoothCount)
			{
				const bool smooth{ source.faceSmooth[polygonIndex] };
				return FbxResolvedSmoothing{ smooth ? 1u : 0u, smooth ? MeshSmoothingMode::GroupMask : MeshSmoothingMode::Hard };
			}
			return {};
		}

		[[nodiscard]] MeshPolygonGroupId ResolvePolygonGroup(const ufbx_mesh& fbxMesh, const std::vector<MeshPolygonGroupId>& polygonGroupMap, size_t polygonIndex) noexcept
		{
			// face_material が無い = FBX にマテリアル要素が無い(FBX SDK の GetElementMaterial()==null と同じ扱い)。
			if (polygonGroupMap.empty() || polygonIndex >= fbxMesh.face_material.count)
				return MeshPolygonGroupId::Invalid();

			const uint32_t materialIndex{ fbxMesh.face_material.data[polygonIndex] };
			if (materialIndex >= polygonGroupMap.size())
				return MeshPolygonGroupId::Invalid();

			return polygonGroupMap[materialIndex];
		}

		void ImportTangents(const ufbx_mesh& fbxMesh, MeshDescriptor& outMesh, MeshFaceVertexId faceVertex, size_t polygonVertexIndex, bool importTangents, bool importBitangents, const ufbx_matrix* bakeTransform)
		{
			if (importTangents && fbxMesh.vertex_tangent.exists && polygonVertexIndex < fbxMesh.vertex_tangent.indices.count)
			{
				outMesh.SetFaceVertexTangent(faceVertex, TransformDirection(bakeTransform, ufbx_get_vertex_vec3(&fbxMesh.vertex_tangent, polygonVertexIndex)));
			}

			if (importBitangents && fbxMesh.vertex_bitangent.exists && polygonVertexIndex < fbxMesh.vertex_bitangent.indices.count)
			{
				outMesh.SetFaceVertexBitangent(faceVertex, TransformDirection(bakeTransform, ufbx_get_vertex_vec3(&fbxMesh.vertex_bitangent, polygonVertexIndex)));
			}
		}

		void ImportColors(const ufbx_mesh& fbxMesh, MeshDescriptor& outMesh, MeshFaceVertexId faceVertex, size_t polygonVertexIndex, uint32_t maxColorChannels)
		{
			uint32_t colorChannelCount = std::min<uint32_t>(maxColorChannels, std::min<uint32_t>(kMaxMeshColorChannels, static_cast<uint32_t>(fbxMesh.color_sets.count)));
			for (uint32_t colorChannel = 0; colorChannel < colorChannelCount; ++colorChannel)
			{
				const ufbx_vertex_vec4& vertexColor{ fbxMesh.color_sets.data[colorChannel].vertex_color };
				if (vertexColor.exists && polygonVertexIndex < vertexColor.indices.count)
					outMesh.SetFaceVertexColor(faceVertex, colorChannel, ToLinearColor(ufbx_get_vertex_vec4(&vertexColor, polygonVertexIndex)));
			}
		}

		[[nodiscard]] std::string ToStdString(const ufbx_string& text)
		{
			return std::string{ text.data, text.length };
		}
	}

	void ConfigureFbxLoadOptions(ufbx_load_opts& opts, const char upAxisOverride)
	{
		opts = ufbx_load_opts{};
		opts.retain_dom = true; // スムージンググループの整数マスク(FbxImport.cpp)
		opts.ignore_embedded = true; // 埋め込みテクスチャは使わない(パスだけ manifest へ)
		opts.load_external_files = false;
		opts.geometry_transform_handling = UFBX_GEOMETRY_TRANSFORM_HANDLING_PRESERVE; // geo は自前で焼く
		opts.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_PRESERVE;
		opts.space_conversion = UFBX_SPACE_CONVERSION_TRANSFORM_ROOT;
		if (upAxisOverride == 'z' || upAxisOverride == 'Z' || upAxisOverride == 'y' || upAxisOverride == 'Y')
		{
			// 宣言を無視して root に回転を置く: Z 上は「Z 上・右手系」→「Y 上・右手系」(X 軸まわり -90°)、
			// Y 上は変換なし(identity)。
			const bool wantZ{ upAxisOverride == 'z' || upAxisOverride == 'Z' };
			opts.use_root_transform = true;
			opts.root_transform = ufbx_transform{};
			opts.root_transform.rotation.x = wantZ ? -0.70710678118654752 : 0.0;
			opts.root_transform.rotation.w = wantZ ? 0.70710678118654752 : 1.0;
			opts.root_transform.scale.x = 1.0;
			opts.root_transform.scale.y = 1.0;
			opts.root_transform.scale.z = 1.0;
		}
		else
		{
			opts.target_axes = ufbx_axes_right_handed_y_up;
		}
	}

	ufbx_matrix FbxSceneSpace::DeepGlobal(const ufbx_node& node) const noexcept
	{
		return ufbx_matrix_mul(&node.node_to_world, &axisRotationInverse);
	}

	ufbx_matrix FbxSceneSpace::DeepWorld(const ufbx_matrix& converted) const noexcept
	{
		return ufbx_matrix_mul(&converted, &axisRotationInverse);
	}

	ufbx_matrix FbxSceneSpace::GeometryBake(const ufbx_node& node) const noexcept
	{
		return ufbx_matrix_mul(&axisRotation, &node.geometry_to_node);
	}

	FbxSceneSpace MakeFbxSceneSpace(const ufbx_scene& scene, const double metersPerFbxUnit) noexcept
	{
		FbxSceneSpace space{};
		space.metersPerFbxUnit = metersPerFbxUnit;
		// TRANSFORM_ROOT: 軸変換は root ノードの local transform(回転のみ。unit 変換は使わないので scale=1)。
		ufbx_transform rotationOnly{ scene.root_node->local_transform };
		rotationOnly.translation = ufbx_vec3{};
		rotationOnly.scale.x = 1.0;
		rotationOnly.scale.y = 1.0;
		rotationOnly.scale.z = 1.0;
		space.axisRotation = ufbx_transform_to_matrix(&rotationOnly);
		space.axisRotationInverse = ufbx_matrix_invert(&space.axisRotation);
		return space;
	}

	FbxMeshImportResult AppendFbxMeshToMeshDescriptor(const ufbx_mesh& fbxMesh, const ufbx_node* node, MeshDescriptor& outMesh, const FbxMeshImportOptions& options,
		const ufbx_matrix* bakeTransform)
	{
		const size_t controlPointCount = fbxMesh.num_vertices;
		if (controlPointCount == 0 || fbxMesh.vertices.data == nullptr)
			return FbxMeshImportResult::NullMesh;

		const size_t polygonCount = fbxMesh.num_faces;
		const ufbx_vec3* controlPoints = fbxMesh.vertices.data;

		size_t faceVertexCount = 0;
		for (size_t polygonIndex = 0; polygonIndex < polygonCount; ++polygonIndex)
		{
			const uint32_t polygonSize = fbxMesh.faces.data[polygonIndex].num_indices;
			if (polygonSize < 3)
				return FbxMeshImportResult::InvalidPolygon;
			faceVertexCount += polygonSize;
		}

		outMesh.Reserve(
			outMesh.GetPointCount() + controlPointCount,
			outMesh.GetPolygonCount() + polygonCount,
			outMesh.GetFaceVertexCount() + faceVertexCount);

		// 法線の inverse-transpose 変換用にメッシュごと 1 回だけ逆行列を作る(TransformNormal 参照)。
		const ufbx_matrix inverseBake{ bakeTransform ? ufbx_matrix_invert(bakeTransform) : ufbx_identity_matrix };
		const ufbx_matrix* inverseBakeTransform{ bakeTransform ? &inverseBake : nullptr };

		std::vector<MeshPointId> pointMap{};
		pointMap.reserve(controlPointCount);
		for (size_t controlPointIndex = 0; controlPointIndex < controlPointCount; ++controlPointIndex)
		{
			MeshPointId point = outMesh.AddPoint(TransformPoint(bakeTransform, controlPoints[controlPointIndex]));
			outMesh.SetPointSourceIndex(point, static_cast<uint32_t>(controlPointIndex));
			pointMap.push_back(point);
		}

		// ブレンドシェイプ → モーフターゲット。チャンネルごとに target shape を全て取り込む
		// (in-between が複数ある場合は "<channel>/<shape>"、1 つだけなら "<channel>")。
		// ufbx は shape を control point ごとの位置デルタ(疎)で持つ。デルタは bake の線形部でそのまま変換される。
		// shape 側の法線は持たない(cook が必要なら位置から再計算する方針。SkinnedMesh 側の消費は未実装)。
		if (options.importMorphTargets)
		{
			for (size_t deformerIndex = 0; deformerIndex < fbxMesh.blend_deformers.count; ++deformerIndex)
			{
				const ufbx_blend_deformer* blendShape{ fbxMesh.blend_deformers.data[deformerIndex] };
				if (blendShape == nullptr)
					continue;
				for (size_t channelIndex = 0; channelIndex < blendShape->channels.count; ++channelIndex)
				{
					const ufbx_blend_channel* channel{ blendShape->channels.data[channelIndex] };
					if (channel == nullptr)
						continue;
					const size_t shapeCount{ channel->keyframes.count };
					for (size_t shapeIndex = 0; shapeIndex < shapeCount; ++shapeIndex)
					{
						const ufbx_blend_shape* shape{ channel->keyframes.data[shapeIndex].shape };
						if (shape == nullptr)
							continue;
						std::string name{ ToStdString(channel->name) };
						if (shapeCount > 1)
						{
							name += '/';
							name += shape->name.length > 0 ? ToStdString(shape->name) : std::to_string(shapeIndex);
						}
						const MeshMorphTargetId target = outMesh.AddMorphTarget(zen::AsUtf8(name.c_str()));
						for (size_t offsetIndex = 0; offsetIndex < shape->num_offsets; ++offsetIndex)
						{
							const uint32_t controlPointIndex{ shape->offset_vertices.data[offsetIndex] };
							if (controlPointIndex >= controlPointCount)
								continue; // 基準メッシュの範囲外(壊れた shape)は読み飛ばす
							const ufbx_vec3 offset{ shape->position_offsets.data[offsetIndex] };
							if (offset.x == 0.0 && offset.y == 0.0 && offset.z == 0.0)
								continue;
							// 位置デルタ = 線形部のみで変換(平行移動は打ち消される)。正規化はしない。
							const Vector3f delta{ bakeTransform != nullptr
								? ToVector3f(ufbx_transform_direction(bakeTransform, offset)) : ToVector3f(offset) };
							if (delta.GetX() != 0.0f || delta.GetY() != 0.0f || delta.GetZ() != 0.0f)
								outMesh.SetMorphPointDelta(target, pointMap[controlPointIndex], delta);
						}
					}
				}
			}
		}

		// polygon group = materialSlot は **マテリアル単位に統合**する。ノードのマテリアルリストに
		// 同一マテリアルが重複していても slot は増えない(UE/Unity と同じ「slot=マテリアル単位」)。
		// マテリアル列はノードのインスタンス別リスト(ufbx_node.materials。空ならメッシュ側)。
		std::vector<MeshPolygonGroupId> polygonGroupMap{}; // node material index → 統合後 group
		if (options.importMaterials)
		{
			const ufbx_material_list& materials{ (node != nullptr && node->materials.count > 0) ? node->materials : fbxMesh.materials };
			polygonGroupMap.reserve(materials.count);

			std::unordered_map<const ufbx_material*, MeshPolygonGroupId> uniqueGroups{};
			uint32_t nextSlot{ static_cast<uint32_t>(outMesh.GetPolygonGroupCount()) };
			for (size_t materialIndex = 0; materialIndex < materials.count; ++materialIndex)
			{
				const ufbx_material* material = materials.data[materialIndex];
				if (const auto it{ uniqueGroups.find(material) }; it != uniqueGroups.end())
				{
					polygonGroupMap.push_back(it->second);
					continue;
				}
				const MeshPolygonGroupId group{ outMesh.AddPolygonGroup(
					material != nullptr ? zen::AsUtf8(material->name.data) : zen::StringView{}, nextSlot++) };
				uniqueGroups.emplace(material, group);
				polygonGroupMap.push_back(group);
			}
		}

		const FbxSmoothingSource smoothingSource{ ResolveSmoothingSource(fbxMesh) };
		const uint32_t uvChannelCount = options.importTexCoords
			? std::min<uint32_t>(options.maxTexCoordChannels, std::min<uint32_t>(kMaxMeshTexCoordChannels, static_cast<uint32_t>(fbxMesh.uv_sets.count)))
			: 0u;

		std::vector<MeshPointId> polygonPoints{};
		for (size_t polygonIndex = 0; polygonIndex < polygonCount; ++polygonIndex)
		{
			const ufbx_face face{ fbxMesh.faces.data[polygonIndex] };
			const uint32_t polygonSize = face.num_indices;
			polygonPoints.clear();
			polygonPoints.reserve(polygonSize);

			for (uint32_t localFaceVertexIndex = 0; localFaceVertexIndex < polygonSize; ++localFaceVertexIndex)
			{
				const size_t polygonVertexIndex{ static_cast<size_t>(face.index_begin) + localFaceVertexIndex };
				if (polygonVertexIndex >= fbxMesh.vertex_indices.count)
					return FbxMeshImportResult::InvalidPolygon;
				const uint32_t controlPointIndex = fbxMesh.vertex_indices.data[polygonVertexIndex];
				if (controlPointIndex >= controlPointCount)
					return FbxMeshImportResult::InvalidPolygon;

				polygonPoints.push_back(pointMap[controlPointIndex]);
			}

			const FbxResolvedSmoothing smoothing{ ResolveSmoothing(smoothingSource, polygonIndex) };
			MeshPolygonId polygon = outMesh.AddPolygon(polygonPoints, ResolvePolygonGroup(fbxMesh, polygonGroupMap, polygonIndex), smoothing.group, smoothing.mode);
			if (!polygon.IsValid())
				return FbxMeshImportResult::InvalidPolygon;

			for (uint32_t localFaceVertexIndex = 0; localFaceVertexIndex < polygonSize; ++localFaceVertexIndex)
			{
				const size_t polygonVertexIndex{ static_cast<size_t>(face.index_begin) + localFaceVertexIndex };
				MeshFaceVertexId faceVertex = outMesh.GetPolygonFaceVertexId(polygon, localFaceVertexIndex);

				if (options.importNormals && fbxMesh.vertex_normal.exists && polygonVertexIndex < fbxMesh.vertex_normal.indices.count)
				{
					outMesh.SetFaceVertexNormal(faceVertex, TransformNormal(inverseBakeTransform, ufbx_get_vertex_vec3(&fbxMesh.vertex_normal, polygonVertexIndex)));
				}

				ImportTangents(fbxMesh, outMesh, faceVertex, polygonVertexIndex, options.importTangents, options.importBitangents, bakeTransform);

				for (uint32_t uvChannel = 0; uvChannel < uvChannelCount; ++uvChannel)
				{
					const ufbx_vertex_vec2& vertexUv{ fbxMesh.uv_sets.data[uvChannel].vertex_uv };
					if (!vertexUv.exists || polygonVertexIndex >= vertexUv.indices.count)
						continue;
					const ufbx_vec2 uv{ ufbx_get_vertex_vec2(&vertexUv, polygonVertexIndex) };
					float v = static_cast<float>(uv.y);
					if (options.flipTexCoordV)
						v = 1.0f - v;

					outMesh.SetFaceVertexTexCoord(faceVertex, uvChannel, MeshTexCoord2f{ static_cast<float>(uv.x), v });
				}

				if (options.importVertexColors)
					ImportColors(fbxMesh, outMesh, faceVertex, polygonVertexIndex, options.maxColorChannels);
			}
		}

		// connectivity(edge/point隣接)は遅延構築(AddPolygon が InvalidateConnectivity 済み)。
		// ここで eager に再構築すると、メッシュ追加ごとに蓄積全体を作り直し O(メッシュ数×総数) になる
		// (Sponza 等の多メッシュFBXでハング)。cook 直前の PrepareMeshDescriptorForCook(Validate)が
		// 最終形に対して 1 回だけ構築する。
		return FbxMeshImportResult::Succeeded;
	}
}
