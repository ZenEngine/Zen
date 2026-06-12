#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <algorithm>

namespace zen
{
	namespace
	{
		[[nodiscard]] bool DescMatches(const rhi::TextureDesc& a, const rhi::TextureDesc& b)
		{
			return a.width == b.width
				&& a.height == b.height
				&& a.depthOrArraySize == b.depthOrArraySize
				&& a.format == b.format
				&& a.numMipLevels == b.numMipLevels
				&& a.numSamples == b.numSamples
				&& a.dimension == b.dimension
				&& a.usage == b.usage
				&& a.srgb == b.srgb;
		}

		[[nodiscard]] bool DescMatches(const rhi::BufferDesc& a, const rhi::BufferDesc& b)
		{
			return a.sizeInBytes == b.sizeInBytes
				&& a.usage == b.usage
				&& a.memory == b.memory;
		}
	}

	RenderGraphResourcePool::RenderGraphResourcePool(rhi::Device& device)
		: _device{ device }
	{
	}

	RenderGraphResourcePool::~RenderGraphResourcePool()
	{
		for (const TextureEntry& entry : _textures)
		{
			_device.DestroyTexture(entry.handle);
		}
		for (const BufferEntry& entry : _buffers)
		{
			_device.DestroyBuffer(entry.handle);
		}
	}

	RenderGraphResourcePool::AcquiredTexture RenderGraphResourcePool::AcquireTexture(const rhi::TextureDesc& desc, const char* name)
	{
		for (TextureEntry& entry : _textures)
		{
			if (!entry.inUse && DescMatches(entry.desc, desc))
			{
				entry.inUse = true;
				entry.framesSinceUse = 0;
				return AcquiredTexture{ .handle = entry.handle, .lastAccess = entry.lastAccess };
			}
		}

		rhi::TextureCreateDesc createDesc{};
		static_cast<rhi::TextureDesc&>(createDesc) = desc;
		createDesc.debugName = name;

		const rhi::TextureHandle handle{ _device.CreateTexture(createDesc) };
		ZEN_ASSERT(handle.IsValid());

		_textures.push_back(TextureEntry
			{
				.desc = desc,
				.handle = handle,
				.lastAccess = rhi::PipelineAccess::Undefined,
				.framesSinceUse = 0,
				.inUse = true
			});
		return AcquiredTexture{ .handle = handle, .lastAccess = rhi::PipelineAccess::Undefined };
	}

	void RenderGraphResourcePool::ReleaseTexture(rhi::TextureHandle handle, rhi::PipelineAccess lastAccess)
	{
		for (TextureEntry& entry : _textures)
		{
			if (entry.handle == handle)
			{
				ZEN_ASSERT(entry.inUse);
				entry.inUse = false;
				entry.lastAccess = lastAccess;
				return;
			}
		}
		ZEN_ASSERT_NOENTRY(); // プール外のハンドルが返却された。
	}

	RenderGraphResourcePool::AcquiredBuffer RenderGraphResourcePool::AcquireBuffer(const rhi::BufferDesc& desc, const char* name)
	{
		for (BufferEntry& entry : _buffers)
		{
			if (!entry.inUse && DescMatches(entry.desc, desc))
			{
				entry.inUse = true;
				entry.framesSinceUse = 0;
				return AcquiredBuffer{ .handle = entry.handle, .lastAccess = entry.lastAccess };
			}
		}

		rhi::BufferDesc createDesc{ desc };
		createDesc.debugName = name;

		const rhi::BufferHandle handle{ _device.CreateBuffer(createDesc) };
		ZEN_ASSERT(handle.IsValid());

		_buffers.push_back(BufferEntry
			{
				.desc = desc,
				.handle = handle,
				.lastAccess = rhi::PipelineAccess::Undefined,
				.framesSinceUse = 0,
				.inUse = true
			});
		return AcquiredBuffer{ .handle = handle, .lastAccess = rhi::PipelineAccess::Undefined };
	}

	void RenderGraphResourcePool::ReleaseBuffer(rhi::BufferHandle handle, rhi::PipelineAccess lastAccess)
	{
		for (BufferEntry& entry : _buffers)
		{
			if (entry.handle == handle)
			{
				ZEN_ASSERT(entry.inUse);
				entry.inUse = false;
				entry.lastAccess = lastAccess;
				return;
			}
		}
		ZEN_ASSERT_NOENTRY();
	}

	void RenderGraphResourcePool::EndFrame()
	{
		// 一定フレーム使われなかったエントリを破棄する(RHI側でGPU完了まで遅延解放される)。
		std::erase_if(_textures, [this](TextureEntry& entry)
			{
				if (entry.inUse)
				{
					return false;
				}
				if (++entry.framesSinceUse < FramesUntilEviction)
				{
					return false;
				}
				_device.DestroyTexture(entry.handle);
				return true;
			});

		std::erase_if(_buffers, [this](BufferEntry& entry)
			{
				if (entry.inUse)
				{
					return false;
				}
				if (++entry.framesSinceUse < FramesUntilEviction)
				{
					return false;
				}
				_device.DestroyBuffer(entry.handle);
				return true;
			});
	}
}
