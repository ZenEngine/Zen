#include <ZnRenderer/PsoCache.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	PsoCache::PsoCache(rhi::Device& device)
		: _device{ device }
	{
	}

	PsoCache::~PsoCache()
	{
		for (auto& [key, handle] : _pipelines)
		{
			if (handle.IsValid())
			{
				_device.DestroyPipeline(handle);
			}
		}
	}

	rhi::PipelineHandle PsoCache::GetOrCreate(const rhi::GraphicsPipelineDesc& desc)
	{
		const auto [it, inserted]{ _pipelines.try_emplace(rhi::PipelineDescHash::Of(desc)) };
		if (inserted)
		{
			it->second = _device.CreateGraphicsPipeline(desc);
		}
		return it->second;
	}

	rhi::PipelineHandle PsoCache::GetOrCreate(const rhi::MeshPipelineDesc& desc)
	{
		const auto [it, inserted]{ _pipelines.try_emplace(rhi::PipelineDescHash::Of(desc)) };
		if (inserted)
		{
			it->second = _device.CreateMeshPipeline(desc);
		}
		return it->second;
	}

	rhi::PipelineHandle PsoCache::GetOrCreate(const rhi::ComputePipelineDesc& desc)
	{
		const auto [it, inserted]{ _pipelines.try_emplace(rhi::PipelineDescHash::Of(desc)) };
		if (inserted)
		{
			it->second = _device.CreateComputePipeline(desc);
		}
		return it->second;
	}
}
