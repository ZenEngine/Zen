#include <ZnRenderer/StaticMesh.h>
#include <ZnRhi/Rhi.h>
#include <cstring>

namespace zen
{
	StaticMesh StaticMesh::Create(
		rhi::Device& device,
		Span<const std::byte> vertexData, uint32_t vertexStride,
		Span<const std::byte> indexData, rhi::IndexFormat indexFormat,
		Span<const SubMesh> subMeshes,
		const char8_t* debugName)
	{
		StaticMesh mesh{};
		mesh._vertexStride = vertexStride;
		mesh._indexFormat = indexFormat;
		mesh._indexSizeInBytes = static_cast<uint32_t>(indexData.size());
		mesh._subMeshes.assign(subMeshes.data(), subMeshes.data() + subMeshes.size());

		rhi::BufferDesc vertexDesc{};
		vertexDesc.sizeInBytes = vertexData.size();
		vertexDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		vertexDesc.memory = rhi::MemoryAccess::Upload;
		vertexDesc.debugName = debugName;
		mesh._vertexBuffer = device.CreateBuffer(vertexDesc);
		if (vertexData.size() > 0)
		{
			std::memcpy(device.GetMappedAddress(mesh._vertexBuffer), vertexData.data(), vertexData.size());
		}

		rhi::BufferDesc indexDesc{};
		indexDesc.sizeInBytes = indexData.size();
		indexDesc.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
		indexDesc.memory = rhi::MemoryAccess::Upload;
		indexDesc.debugName = debugName;
		mesh._indexBuffer = device.CreateBuffer(indexDesc);
		if (indexData.size() > 0)
		{
			std::memcpy(device.GetMappedAddress(mesh._indexBuffer), indexData.data(), indexData.size());
		}

		return mesh;
	}

	void StaticMesh::Destroy(rhi::Device& device)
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
