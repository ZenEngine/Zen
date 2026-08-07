#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <algorithm>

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

	void SkinnedMeshRenderResource::AddLod(rhi::Device& device, GpuUploadManager& uploads,
		const SkinnedRenderMeshView& data, const float screenSize, const char8_t* debugName)
	{
		ZEN_EXPECTS(data.weights.size() == data.base.vertices.size());
		ZEN_EXPECTS(data.inverseBind.size() == data.skinJointPathHashes.size() * 12);
		ZEN_EXPECTS(data.jointBounds.size() == data.skinJointPathHashes.size());

		SkinnedMeshLodRenderData lod{};
		lod.base = StaticMeshRenderResource::Create(device, uploads, data.base, debugName);

		rhi::BufferDesc weightDesc{};
		weightDesc.sizeInBytes = data.weights.size() * sizeof(SkinWeight);
		weightDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		weightDesc.memory = rhi::MemoryAccess::GpuOnly;
		weightDesc.debugName = debugName;
		lod.weightBuffer = device.CreateBuffer(weightDesc);
		uploads.UploadBuffer(lod.weightBuffer, 0, Span<const std::byte>{
			reinterpret_cast<const std::byte*>(data.weights.data()), weightDesc.sizeInBytes });

		lod.skinJointPathHashes.assign(data.skinJointPathHashes.begin(), data.skinJointPathHashes.end());
		lod.inverseBind.assign(data.inverseBind.begin(), data.inverseBind.end());
		lod.jointBounds.assign(data.jointBounds.begin(), data.jointBounds.end());
		lod.screenSize = screenSize;
		_lods.push_back(std::move(lod));
	}

	const StaticMeshRenderResource& SkinnedMeshRenderResource::LodBase(const uint32_t lod) const
	{
		return lod == 0 ? _base : _lods[lod - 1].base;
	}

	rhi::BufferHandle SkinnedMeshRenderResource::LodWeightBuffer(const uint32_t lod) const
	{
		return lod == 0 ? _weightBuffer : _lods[lod - 1].weightBuffer;
	}

	Span<const uint64_t> SkinnedMeshRenderResource::LodSkinJointPathHashes(const uint32_t lod) const
	{
		const std::vector<uint64_t>& hashes{ lod == 0 ? _skinJointPathHashes : _lods[lod - 1].skinJointPathHashes };
		return Span<const uint64_t>{ hashes.data(), hashes.size() };
	}

	Span<const float> SkinnedMeshRenderResource::LodInverseBind(const uint32_t lod) const
	{
		const std::vector<float>& bind{ lod == 0 ? _inverseBind : _lods[lod - 1].inverseBind };
		return Span<const float>{ bind.data(), bind.size() };
	}

	Span<const float> SkinnedMeshRenderResource::LodJointBounds(const uint32_t lod) const
	{
		const std::vector<float>& bounds{ lod == 0 ? _jointBounds : _lods[lod - 1].jointBounds };
		return Span<const float>{ bounds.data(), bounds.size() };
	}

	float SkinnedMeshRenderResource::LodScreenSize(const uint32_t lod) const
	{
		return lod == 0 ? 1.0f : _lods[lod - 1].screenSize;
	}

	uint32_t SkinnedMeshRenderResource::MaxSkinJointCount() const
	{
		size_t maxJoints{ _skinJointPathHashes.size() };
		for (const SkinnedMeshLodRenderData& lod : _lods)
		{
			maxJoints = (std::max)(maxJoints, lod.skinJointPathHashes.size());
		}
		return static_cast<uint32_t>(maxJoints);
	}

	void SkinnedMeshRenderResource::Destroy(rhi::Device& device)
	{
		_base.Destroy(device);
		if (_weightBuffer.IsValid())
		{
			device.DestroyBuffer(_weightBuffer);
			_weightBuffer = {};
		}
		for (SkinnedMeshLodRenderData& lod : _lods)
		{
			lod.base.Destroy(device);
			if (lod.weightBuffer.IsValid())
			{
				device.DestroyBuffer(lod.weightBuffer);
				lod.weightBuffer = {};
			}
		}
		_lods.clear();
	}
}
