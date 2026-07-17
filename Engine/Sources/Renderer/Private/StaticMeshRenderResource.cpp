#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRhi/Rhi.h>
#include "MeshVertexPack.h" // 20B パックフォーマット(位置 fp32 / 法線 oct-snorm16 / UV half)
#include <algorithm>
#include <cfloat>
#include <cstring>
#include <vector>

namespace zen
{
	StaticMeshRenderResource StaticMeshRenderResource::Create(
		rhi::Device& device, GpuUploadManager& uploads,
		Span<const std::byte> vertexData, uint32_t vertexStride,
		Span<const std::byte> indexData, rhi::IndexFormat indexFormat,
		Span<const SubMesh> subMeshes,
		const char8_t* debugName)
	{
		StaticMeshRenderResource mesh{};
		mesh._vertexStride = vertexStride;
		mesh._indexFormat = indexFormat;
		mesh._indexSizeInBytes = static_cast<uint32_t>(indexData.size());
		mesh._subMeshes.assign(subMeshes.data(), subMeshes.data() + subMeshes.size());

		// ローカル AABB(頂点レイアウトは先頭 12B = float3 position 前提。BLAS と同じ契約)。
		// GI のプローブ配置などワールド範囲の見積もりに使う。
		if (vertexData.size() >= vertexStride && vertexStride >= 12)
		{
			float boundsMin[3]{ FLT_MAX, FLT_MAX, FLT_MAX };
			float boundsMax[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
			const size_t vertexCount{ vertexData.size() / vertexStride };
			for (size_t v{ 0 }; v < vertexCount; ++v)
			{
				float p[3];
				std::memcpy(p, vertexData.data() + v * vertexStride, sizeof(p));
				for (int axis{ 0 }; axis < 3; ++axis)
				{
					boundsMin[axis] = (std::min)(boundsMin[axis], p[axis]);
					boundsMax[axis] = (std::max)(boundsMax[axis], p[axis]);
				}
			}
			mesh._boundsMin = Vector3f{ boundsMin[0], boundsMin[1], boundsMin[2] };
			mesh._boundsMax = Vector3f{ boundsMax[0], boundsMax[1], boundsMax[2] };
		}

		// Default ヒープ(VRAM)常駐。書き込みは GpuUploadManager のバッチ転送(描画前 Flush)で行う。
		rhi::BufferDesc vertexDesc{};
		vertexDesc.sizeInBytes = vertexData.size();
		vertexDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		vertexDesc.memory = rhi::MemoryAccess::GpuOnly;
		vertexDesc.debugName = debugName;
		mesh._vertexBuffer = device.CreateBuffer(vertexDesc);
		uploads.UploadBuffer(mesh._vertexBuffer, 0, vertexData);

		rhi::BufferDesc indexDesc{};
		indexDesc.sizeInBytes = indexData.size();
		// ShaderResource: レイトレースのヒットシェーディング(PrimitiveIndex→頂点)が raw SRV で読む。
		indexDesc.usage = rhi::BufferUsage::Index | rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		indexDesc.memory = rhi::MemoryAccess::GpuOnly;
		indexDesc.debugName = debugName;
		mesh._indexBuffer = device.CreateBuffer(indexDesc);
		uploads.UploadBuffer(mesh._indexBuffer, 0, indexData);

		return mesh;
	}

	StaticMeshRenderResource StaticMeshRenderResource::Create(
		rhi::Device& device, GpuUploadManager& uploads, const RenderMeshData& data, const char8_t* debugName)
	{
		// cooked payload(RenderMeshData)→ GPU リソース。submesh は StaticMeshSubMesh→SubMesh へ変換。
		std::vector<SubMesh> subMeshes;
		subMeshes.reserve(data.subMeshes.size());
		for (const StaticMeshSubMesh& sm : data.subMeshes)
		{
			subMeshes.push_back(SubMesh{ sm.indexCount, sm.firstIndex, 0, sm.materialSlot });
		}
		// fp32 頂点(32B)を **GPU パックフォーマット(20B)**へ量子化(法線=oct-snorm16 / UV=half、位置は無圧縮)。
		// 全 vertex-pull シェーダは共有デコード(ZnShaders.Scene.MeshVertex)で読む。位置は offset 0 の fp32 なので
		// RT BLAS(R32G32B32_FLOAT)も generic Create の AABB 計算も無改修で通る。
		std::vector<std::byte> packedVertices(data.vertices.size() * kPackedMeshVertexStride);
		for (size_t i{ 0 }; i < data.vertices.size(); ++i)
		{
			PackMeshVertex(data.vertices[i], packedVertices.data() + i * kPackedMeshVertexStride);
		}
		const Span<const std::byte> vertexBytes{ packedVertices.data(), packedVertices.size() };
		const Span<const std::byte> indexBytes{
			reinterpret_cast<const std::byte*>(data.indices.data()), data.indices.size() * sizeof(uint32_t) };
		StaticMeshRenderResource mesh{ Create(device, uploads, vertexBytes, kPackedMeshVertexStride,
			indexBytes, rhi::IndexFormat::Uint32, Span<const SubMesh>{ subMeshes.data(), subMeshes.size() }, debugName) };

		// メッシュレット一式(schema v2)。無ければレガシー描画のまま(HasMeshlets()=false)。
		// [meshlets][lods][meshletVertices][meshletTriangles] を 1 本の raw バッファへ連結する
		// (シェーダは各セクションの byte offset からロード=SRV は 1 個で済む)。
		if (!data.meshlets.empty() && !data.meshletLods.empty())
		{
			const size_t meshletBytes{ data.meshlets.size() * sizeof(StaticMeshMeshlet) };
			const size_t lodBytes{ data.meshletLods.size() * sizeof(StaticMeshMeshletLod) };
			const size_t vertexIndexBytes{ data.meshletVertices.size() * sizeof(uint32_t) };
			const size_t triangleBytes{ data.meshletTriangles.size() * sizeof(uint32_t) };
			// クラスタ LOD DAG のカル専用配列(v3。meshlets と同数の並列。v2 は空 = 0 バイト)。
			const bool hasCullInfo{ data.meshletCullInfo.size() == data.meshlets.size() };
			const size_t cullInfoBytes{ hasCullInfo ? data.meshletCullInfo.size() * sizeof(MeshletCullInfo) : 0 };

			mesh._meshletCount = static_cast<uint32_t>(data.meshlets.size());
			mesh._meshletLodsOffsetBytes = static_cast<uint32_t>(meshletBytes);
			mesh._meshletVerticesOffsetBytes = static_cast<uint32_t>(meshletBytes + lodBytes);
			mesh._meshletTrianglesOffsetBytes = static_cast<uint32_t>(meshletBytes + lodBytes + vertexIndexBytes);
			const size_t cullInfoOffset{ meshletBytes + lodBytes + vertexIndexBytes + triangleBytes };
			mesh._meshletCullInfoOffsetBytes = hasCullInfo ? static_cast<uint32_t>(cullInfoOffset) : 0u;
			mesh._meshletLods.reserve(data.meshletLods.size());
			for (const StaticMeshMeshletLod& lod : data.meshletLods)
			{
				mesh._meshletLods.push_back(MeshletLodRange{ lod.meshletOffset, lod.meshletCount, lod.error });
			}

			rhi::BufferDesc meshletDesc{};
			meshletDesc.sizeInBytes = meshletBytes + lodBytes + vertexIndexBytes + triangleBytes + cullInfoBytes;
			meshletDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
			meshletDesc.memory = rhi::MemoryAccess::GpuOnly;
			meshletDesc.debugName = debugName;
			mesh._meshletBuffer = device.CreateBuffer(meshletDesc);
			uploads.UploadBuffer(mesh._meshletBuffer, 0, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(data.meshlets.data()), meshletBytes });
			uploads.UploadBuffer(mesh._meshletBuffer, meshletBytes, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(data.meshletLods.data()), lodBytes });
			uploads.UploadBuffer(mesh._meshletBuffer, meshletBytes + lodBytes, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(data.meshletVertices.data()), vertexIndexBytes });
			uploads.UploadBuffer(mesh._meshletBuffer, meshletBytes + lodBytes + vertexIndexBytes, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(data.meshletTriangles.data()), triangleBytes });
			if (hasCullInfo)
			{
				uploads.UploadBuffer(mesh._meshletBuffer, cullInfoOffset, Span<const std::byte>{
					reinterpret_cast<const std::byte*>(data.meshletCullInfo.data()), cullInfoBytes });
			}
		}
		return mesh;
	}

	void StaticMeshRenderResource::Destroy(rhi::Device& device)
	{
		if (_meshletBuffer.IsValid())
		{
			device.DestroyBuffer(_meshletBuffer);
			_meshletBuffer = {};
			_meshletCount = 0;
			_meshletLods.clear();
		}
		if (_indexBuffer.IsValid())
		{
			device.DestroyBuffer(_indexBuffer);
			_indexBuffer = {};
		}
		if (_vertexBuffer.IsValid())
		{
			device.DestroyBuffer(_vertexBuffer);
			_vertexBuffer = {};
		}
	}
}
