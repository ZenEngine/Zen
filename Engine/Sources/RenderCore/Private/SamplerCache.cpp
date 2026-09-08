#include <ZnRenderCore/SamplerCache.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSamplerCache, Info, All);

	bool SamplerDescEquals(const rhi::SamplerDesc& a, const rhi::SamplerDesc& b) noexcept
	{
		return a.minFilter == b.minFilter
			&& a.magFilter == b.magFilter
			&& a.mipFilter == b.mipFilter
			&& a.addressU == b.addressU
			&& a.addressV == b.addressV
			&& a.addressW == b.addressW
			&& a.maxAnisotropy == b.maxAnisotropy
			&& a.compareEnable == b.compareEnable
			&& (!a.compareEnable || a.compareOp == b.compareOp)
			&& a.borderColor == b.borderColor
			&& a.mipLodBias == b.mipLodBias
			&& a.minLod == b.minLod
			&& a.maxLod == b.maxLod;
	}

	rhi::SamplerDesc SamplerCache::DefaultDesc() noexcept
	{
		rhi::SamplerDesc desc{};
		desc.minFilter = rhi::SamplerFilter::Linear;
		desc.magFilter = rhi::SamplerFilter::Linear;
		desc.mipFilter = rhi::SamplerFilter::Linear;
		desc.addressU = rhi::SamplerAddressMode::Wrap;
		desc.addressV = rhi::SamplerAddressMode::Wrap;
		desc.addressW = rhi::SamplerAddressMode::Wrap;
		desc.debugName = u8"SamplerCache.DefaultLinearWrap";
		return desc;
	}

	SamplerCache::SamplerCache(rhi::Device& device)
		: _device{ device }
	{
		// 既定サンプラは最初に確保して index 0 を占める(シェーダ側の「上位 8bit=0 → 既定」の不変条件)。
		const uint32_t index{ GetOrCreate(DefaultDesc()) };
		ZEN_ASSERT(index == kDefaultSamplerIndex);
		(void)index;
	}

	SamplerCache::~SamplerCache()
	{
		for (const Entry& entry : _entries)
		{
			if (entry.handle.IsValid())
			{
				_device.DestroySampler(entry.handle);
			}
		}
	}

	uint32_t SamplerCache::GetOrCreate(const rhi::SamplerDesc& desc)
	{
		for (const Entry& entry : _entries)
		{
			if (SamplerDescEquals(entry.desc, desc))
			{
				return entry.index;
			}
		}

		const rhi::SamplerHandle handle{ _device.CreateSampler(desc) };
		if (!handle.IsValid())
		{
			ZEN_LOG(LogSamplerCache, Warning,
				u8"動的サンプラのヒープが満杯(容量 {Cap})。既定サンプラ(LinearWrap)へ縮退します",
				rhi::BindlessSamplerCapacity);
			return kDefaultSamplerIndex;
		}

		Entry entry{};
		entry.desc = desc;
		entry.desc.debugName = nullptr;
		entry.handle = handle;
		entry.index = _device.GetSamplerIndex(handle);
		_entries.push_back(entry);
		return entry.index;
	}
}
