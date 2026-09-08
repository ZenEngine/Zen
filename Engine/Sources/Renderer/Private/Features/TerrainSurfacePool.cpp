#include "TerrainSurfacePool.h"
#include <ZnRhi/Rhi.h>

namespace zen
{
	namespace
	{
		rhi::TextureHandle CreateSurfaceTexture(rhi::Device& device, const rhi::TextureFormat format, const char8_t* name)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = kTerrainSurfaceSize;
			desc.height = kTerrainSurfaceSize;
			desc.format = format;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopySource;
			desc.debugName = name;
			return device.CreateTexture(desc);
		}
	}

	TerrainSurfacePool::~TerrainSurfacePool()
	{
		for (TerrainSurfaceSet& set : _free)
		{
			if (set.albedo.IsValid()) _device.DestroyTexture(set.albedo);
			if (set.normal.IsValid()) _device.DestroyTexture(set.normal);
			if (set.params.IsValid()) _device.DestroyTexture(set.params);
		}
		_free.clear();
	}

	TerrainSurfaceSet TerrainSurfacePool::Acquire()
	{
		if (!_free.empty())
		{
			TerrainSurfaceSet set{ _free.back() };
			_free.pop_back();
			return set;
		}
		TerrainSurfaceSet set{};
		set.albedo = CreateSurfaceTexture(_device, rhi::TextureFormat::R8G8B8A8_Unorm, u8"TerrainSurfaceAlbedo");
		set.normal = CreateSurfaceTexture(_device, rhi::TextureFormat::R8G8_Unorm, u8"TerrainSurfaceNormal");
		set.params = CreateSurfaceTexture(_device, rhi::TextureFormat::R8G8B8A8_Unorm, u8"TerrainSurfaceParams");
		set.albedoSrv = _device.GetSrvIndex(set.albedo);
		set.normalSrv = _device.GetSrvIndex(set.normal);
		set.paramsSrv = _device.GetSrvIndex(set.params);
		set.initialized = false;
		++_created;
		return set;
	}

	void TerrainSurfacePool::Release(TerrainSurfaceSet& set)
	{
		if (set.IsValid())
		{
			_free.push_back(set); // 中身は次の Acquire 先が全面再合成する(initialized は保持 = 状態追跡用)
		}
		set = TerrainSurfaceSet{};
	}
}
