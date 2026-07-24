#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <cstddef>

namespace zen
{
	SkinnedMeshRenderResource SkinnedMeshRenderResource::Create(
		rhi::Device& device, GpuUploadManager& uploads, const SkinnedRenderMeshData& data, const char8_t* debugName)
	{
		return Create(device, uploads, data.View(), debugName);
	}

	SkinnedMeshRenderResource SkinnedMeshRenderResource::Create(
		rhi::Device& device, GpuUploadManager& uploads, const SkinnedRenderMeshView& data, const char8_t* debugName)
	{
		ZEN_EXPECTS(data.weights.size() == data.base.vertices.size());
		ZEN_EXPECTS(data.inverseBind.size() == data.skinJointPathHashes.size() * 12);
		ZEN_EXPECTS(data.jointBounds.size() == data.skinJointPathHashes.size());

		SkinnedMeshRenderResource mesh{};
		mesh._base = StaticMeshRenderResource::Create(device, uploads, data.base, debugName);

		rhi::BufferDesc weightDesc{};
		weightDesc.sizeInBytes = data.weights.size() * sizeof(SkinWeight);
		weightDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		weightDesc.memory = rhi::MemoryAccess::GpuOnly;
		weightDesc.debugName = debugName;
		mesh._weightBuffer = device.CreateBuffer(weightDesc);
		uploads.UploadBuffer(mesh._weightBuffer, 0, Span<const std::byte>{
			reinterpret_cast<const std::byte*>(data.weights.data()), weightDesc.sizeInBytes });

		mesh._skinJointPathHashes.assign(data.skinJointPathHashes.begin(), data.skinJointPathHashes.end());
		mesh._inverseBind.assign(data.inverseBind.begin(), data.inverseBind.end());
		mesh._jointBounds.assign(data.jointBounds.begin(), data.jointBounds.end());
		mesh._quantBoundsMin = data.quantBoundsMin;
		mesh._quantBoundsMax = data.quantBoundsMax;
		return mesh;
	}

	void SkinnedMeshRenderResource::Destroy(rhi::Device& device)
	{
		_base.Destroy(device);
		if (_weightBuffer.IsValid())
		{
			device.DestroyBuffer(_weightBuffer);
			_weightBuffer = {};
		}
	}
}
