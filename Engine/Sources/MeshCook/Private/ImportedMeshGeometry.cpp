#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnAsset/AssetFile.h>
#include <cstring>

namespace zen
{
	namespace
	{
		//--- 書き込み(追記 memcpy)---

		void AppendBytes(std::vector<std::byte>& out, const void* data, size_t size)
		{
			const size_t at{ out.size() };
			out.resize(at + size);
			if (size > 0)
			{
				std::memcpy(out.data() + at, data, size);
			}
		}

		template <typename T>
		void AppendPod(std::vector<std::byte>& out, const T& value)
		{
			AppendBytes(out, &value, sizeof(T));
		}

		template <typename T>
		void AppendArray(std::vector<std::byte>& out, const std::vector<T>& values)
		{
			AppendBytes(out, values.data(), values.size() * sizeof(T));
		}

		//--- 読み取り(境界チェック付きカーソル)---

		struct GeoCursor final
		{
			const std::byte* p{ nullptr };
			const std::byte* end{ nullptr };
			bool err{ false };

			explicit GeoCursor(Span<const std::byte> s) noexcept : p{ s.data() }, end{ s.data() + s.size() } {}

			[[nodiscard]] size_t Remaining() const noexcept { return static_cast<size_t>(end - p); }

			bool Read(void* out, size_t size) noexcept
			{
				if (err || Remaining() < size)
				{
					err = true;
					return false;
				}
				std::memcpy(out, p, size);
				p += size;
				return true;
			}

			template <typename T>
			[[nodiscard]] T Pod() noexcept
			{
				T value{};
				(void)Read(&value, sizeof(T));
				return value;
			}

			template <typename T>
			bool Array(std::vector<T>& out, size_t count) noexcept
			{
				const size_t bytes{ count * sizeof(T) };
				if (err || Remaining() < bytes)
				{
					err = true;
					return false;
				}
				out.resize(count);
				return Read(out.data(), bytes);
			}
		};

		void AppendCommon(std::vector<std::byte>& out, ImportedMeshKind kind, const RenderMeshData& mesh)
		{
			AppendPod(out, kImportedMeshGeometryMagic);
			AppendPod(out, kImportedMeshGeometryVersion);
			AppendPod(out, static_cast<uint16_t>(kind));
			AppendPod(out, static_cast<uint32_t>(sizeof(StaticMeshVertex)));
			AppendPod(out, static_cast<uint32_t>(mesh.vertices.size()));
			AppendPod(out, static_cast<uint32_t>(mesh.indices.size()));
			AppendPod(out, static_cast<uint32_t>(mesh.subMeshes.size()));
			const float bounds[6]{
				mesh.boundsMin.GetX(), mesh.boundsMin.GetY(), mesh.boundsMin.GetZ(),
				mesh.boundsMax.GetX(), mesh.boundsMax.GetY(), mesh.boundsMax.GetZ() };
			AppendBytes(out, bounds, sizeof(bounds));
			AppendArray(out, mesh.subMeshes);
			AppendArray(out, mesh.vertices);
			AppendArray(out, mesh.indices);
		}

		// v3 の末尾ブロック(追加の頂点属性)。
		void AppendVertexAttributes(std::vector<std::byte>& out, const RenderMeshData& mesh)
		{
			const bool has{ !mesh.vertexAttributes.empty() };
			AppendPod(out, has ? mesh.vertexAttributeFlags : 0u);
			AppendPod(out, static_cast<uint32_t>(sizeof(StaticMeshVertexAttributes)));
			if (has)
			{
				AppendArray(out, mesh.vertexAttributes);
			}
		}

		// v3 の末尾ブロックを読む(v2 = ブロック無し = 追加属性なし)。未知の flags・stride 違いは破損。
		bool ParseVertexAttributes(GeoCursor& c, uint16_t version, RenderMeshData& out)
		{
			if (version < 3)
			{
				return true;
			}
			const uint32_t flags{ c.Pod<uint32_t>() };
			if (c.Pod<uint32_t>() != sizeof(StaticMeshVertexAttributes)) { return false; }
			if ((flags & ~kMeshVertexAttributeAll) != 0) { return false; }
			if (flags != 0)
			{
				if (!c.Array(out.vertexAttributes, out.vertices.size())) { return false; }
			}
			out.vertexAttributeFlags = flags;
			return !c.err;
		}

		// 共通部を読む。kind 不一致・stride 不一致・破損は false(fail-loud)。outVersion = 読んだ版(v2 / v3)。
		bool ParseCommon(GeoCursor& c, ImportedMeshKind expectedKind, RenderMeshData& out, uint16_t& outVersion)
		{
			if (c.Pod<uint32_t>() != kImportedMeshGeometryMagic) { return false; }
			outVersion = c.Pod<uint16_t>();
			if (outVersion < kImportedMeshGeometryMinVersion || outVersion > kImportedMeshGeometryVersion) { return false; }
			if (c.Pod<uint16_t>() != static_cast<uint16_t>(expectedKind)) { return false; }
			if (c.Pod<uint32_t>() != sizeof(StaticMeshVertex)) { return false; }
			const uint32_t vertexCount{ c.Pod<uint32_t>() };
			const uint32_t indexCount{ c.Pod<uint32_t>() };
			const uint32_t subMeshCount{ c.Pod<uint32_t>() };
			float bounds[6]{};
			if (!c.Read(bounds, sizeof(bounds))) { return false; }
			out.boundsMin = Vector3f{ bounds[0], bounds[1], bounds[2] };
			out.boundsMax = Vector3f{ bounds[3], bounds[4], bounds[5] };
			if (!c.Array(out.subMeshes, subMeshCount)) { return false; }
			if (!c.Array(out.vertices, vertexCount)) { return false; }
			if (!c.Array(out.indices, indexCount)) { return false; }
			return !c.err;
		}

		// source .znasset の bulk[0] を取り出す(payload=C# ZTFS は読まない・触らない)。
		bool ReadGeometryBulk(const char8_t* path, AssetTypeId expectedTypeId, std::vector<std::byte>& outBlob)
		{
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) };
			if (!header || header->assetTypeId != expectedTypeId || header->bulkChunks.empty())
			{
				return false;
			}
			return ReadAssetBulkChunk(path, header->bulkChunks[0], outBlob);
		}
	}

	std::vector<std::byte> BuildImportedMeshGeometry(const RenderMeshData& mesh)
	{
		std::vector<std::byte> out{};
		out.reserve(64 + mesh.subMeshes.size() * sizeof(StaticMeshSubMesh)
			+ mesh.vertices.size() * sizeof(StaticMeshVertex) + mesh.indices.size() * sizeof(uint32_t));
		AppendCommon(out, ImportedMeshKind::Static, mesh);
		AppendVertexAttributes(out, mesh);
		return out;
	}

	bool ParseImportedMeshGeometry(Span<const std::byte> blob, RenderMeshData& outMesh)
	{
		GeoCursor c{ blob };
		outMesh = RenderMeshData{};
		uint16_t version{ 0 };
		if (!ParseCommon(c, ImportedMeshKind::Static, outMesh, version)) { return false; }
		if (!ParseVertexAttributes(c, version, outMesh)) { return false; }
		return c.Remaining() == 0; // 末尾に余りバイト = 破損/契約違反
	}

	bool ReadImportedMeshGeometryFromAsset(const char8_t* path, RenderMeshData& outMesh)
	{
		std::vector<std::byte> blob{};
		if (!ReadGeometryBulk(path, AssetTypeIds::kStaticMesh, blob)) { return false; }
		return ParseImportedMeshGeometry(Span<const std::byte>{ blob.data(), blob.size() }, outMesh);
	}

	std::vector<std::byte> BuildImportedSkinnedMeshGeometry(const SkinnedRenderMeshData& mesh)
	{
		std::vector<std::byte> out{};
		AppendCommon(out, ImportedMeshKind::Skinned, mesh.base);
		AppendPod(out, static_cast<uint32_t>(mesh.skinJointPathHashes.size()));
		AppendPod(out, static_cast<uint32_t>(sizeof(SkinWeight)));
		const float quant[6]{
			mesh.quantBoundsMin.GetX(), mesh.quantBoundsMin.GetY(), mesh.quantBoundsMin.GetZ(),
			mesh.quantBoundsMax.GetX(), mesh.quantBoundsMax.GetY(), mesh.quantBoundsMax.GetZ() };
		AppendBytes(out, quant, sizeof(quant));
		AppendArray(out, mesh.weights);
		AppendArray(out, mesh.skinJointPathHashes);
		AppendArray(out, mesh.inverseBind);
		AppendArray(out, mesh.jointBounds);
		AppendVertexAttributes(out, mesh.base);
		return out;
	}

	bool ParseImportedSkinnedMeshGeometry(Span<const std::byte> blob, SkinnedRenderMeshData& outMesh)
	{
		GeoCursor c{ blob };
		const Guid keepSkeleton{ outMesh.skeletonGuid }; // 契約: skeletonGuid はこの codec の外(C# 所有)
		outMesh = SkinnedRenderMeshData{};
		outMesh.skeletonGuid = keepSkeleton;
		uint16_t version{ 0 };
		if (!ParseCommon(c, ImportedMeshKind::Skinned, outMesh.base, version)) { return false; }
		const uint32_t jointCount{ c.Pod<uint32_t>() };
		if (c.Pod<uint32_t>() != sizeof(SkinWeight)) { return false; }
		float quant[6]{};
		if (!c.Read(quant, sizeof(quant))) { return false; }
		outMesh.quantBoundsMin = Vector3f{ quant[0], quant[1], quant[2] };
		outMesh.quantBoundsMax = Vector3f{ quant[3], quant[4], quant[5] };
		if (!c.Array(outMesh.weights, outMesh.base.vertices.size())) { return false; }
		if (!c.Array(outMesh.skinJointPathHashes, jointCount)) { return false; }
		if (!c.Array(outMesh.inverseBind, static_cast<size_t>(jointCount) * 12)) { return false; }
		if (!c.Array(outMesh.jointBounds, jointCount)) { return false; }
		if (!ParseVertexAttributes(c, version, outMesh.base)) { return false; }
		return !c.err && c.Remaining() == 0;
	}

	bool ReadImportedSkinnedMeshGeometryFromAsset(const char8_t* path, SkinnedRenderMeshData& outMesh)
	{
		std::vector<std::byte> blob{};
		if (!ReadGeometryBulk(path, AssetTypeIds::kSkinnedMesh, blob)) { return false; }
		return ParseImportedSkinnedMeshGeometry(Span<const std::byte>{ blob.data(), blob.size() }, outMesh);
	}

	bool ReadImportedSkinnedMeshGeometryLodsFromAsset(
		const char8_t* path, std::vector<SkinnedRenderMeshData>& outLods)
	{
		outLods.clear();
		const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) };
		if (!header || header->assetTypeId != AssetTypeIds::kSkinnedMesh)
		{
			return false;
		}
		for (size_t chunkIndex = 1; chunkIndex < header->bulkChunks.size(); ++chunkIndex)
		{
			std::vector<std::byte> blob{};
			if (!ReadAssetBulkChunk(path, header->bulkChunks[chunkIndex], blob))
			{
				return false;
			}
			SkinnedRenderMeshData lod{};
			if (!ParseImportedSkinnedMeshGeometry(Span<const std::byte>{ blob.data(), blob.size() }, lod))
			{
				return false; // LOD blob 破損 = fail-loud(黙って LOD を落とさない)
			}
			outLods.push_back(std::move(lod));
		}
		return true;
	}
}
