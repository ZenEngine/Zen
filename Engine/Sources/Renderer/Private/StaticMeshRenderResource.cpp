#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRhi/Rhi.h>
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
		const Span<const std::byte> vertexBytes{
			reinterpret_cast<const std::byte*>(data.vertices.data()), data.vertices.size() * sizeof(StaticMeshVertex) };
		const Span<const std::byte> indexBytes{
			reinterpret_cast<const std::byte*>(data.indices.data()), data.indices.size() * sizeof(uint32_t) };
		return Create(device, uploads, vertexBytes, static_cast<uint32_t>(sizeof(StaticMeshVertex)),
			indexBytes, rhi::IndexFormat::Uint32, Span<const SubMesh>{ subMeshes.data(), subMeshes.size() }, debugName);
	}

	void StaticMeshRenderResource::Destroy(rhi::Device& device)
	{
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
