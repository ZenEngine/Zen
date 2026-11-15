#include "UiFontAtlasUploader.h"
#include "GameUiFramePacket.h"

#include <ZnCore/AssertionMacros.h>
#include <ZnRhi/Rhi.h>

#include <cstring>

namespace zen
{
	UiFontAtlasUploader::UiFontAtlasUploader(rhi::Device& device)
		: _device{ device }
	{
	}

	UiFontAtlasUploader::~UiFontAtlasUploader()
	{
		for (const PageGpu& page : _pages)
		{
			if (page.texture.IsValid())
			{
				_device.DestroyTexture(page.texture);
			}
		}
	}

	uint32_t UiFontAtlasUploader::Resolve(const uint32_t textureId, const uint32_t invalidIndex) const noexcept
	{
		if (!Owns(textureId))
		{
			return invalidIndex;
		}
		const std::size_t index{ static_cast<std::size_t>(textureId - kFirstTextureId) };
		return index < _pages.size() && _pages[index].texture.IsValid() ? _pages[index].srvIndex : invalidIndex;
	}

	void UiFontAtlasUploader::Apply(const Span<const UiFontAtlasPageUpdate> updates)
	{
		for (const UiFontAtlasPageUpdate& update : updates)
		{
			const std::size_t i{ update.pageIndex };
			if (i >= _pages.size())
			{
				_pages.resize(i + 1);
			}
			PageGpu& gpu{ _pages[i] };
			bool firstCreate{ false };
			if (!gpu.texture.IsValid())
			{
				rhi::TextureCreateDesc desc{};
				desc.width = update.width;
				desc.height = update.height;
				desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = u8"UiFontAtlasPage";
				gpu.texture = _device.CreateTexture(desc);
				ZEN_ASSERT(gpu.texture.IsValid());
				gpu.srvIndex = static_cast<uint32_t>(_device.GetSrvIndex(gpu.texture));
				gpu.width = update.width;
				gpu.height = update.height;
				firstCreate = true;
			}
			Upload(gpu, update, firstCreate);
		}
	}

	void UiFontAtlasUploader::Upload(const PageGpu& page, const UiFontAtlasPageUpdate& source, const bool firstCreate)
	{
		// ImGuiRenderer::UploadTexturePixels と同じ経路(ステージング → コピー → CPU 待ち)。
		// グリフ追加時のみ走るので同期待ちで十分。
		const rhi::TextureUploadLayout layout{ _device.GetTextureUploadLayout(page.texture, 0) };
		const rhi::BufferDesc stagingDesc
		{
			.sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopySrc,
			.memory = rhi::MemoryAccess::Upload,
			.debugName = u8"UiFontAtlasUpload"
		};
		const rhi::BufferHandle staging{ _device.CreateBuffer(stagingDesc) };
		uint8_t* const mapped{ static_cast<uint8_t*>(_device.GetMappedAddress(staging)) };
		const uint32_t sourceRowBytes{ source.width * 4 };
		const uint8_t* const pixels{ source.pixels.data() };
		for (uint32_t row{ 0 }; row < layout.numRows && row < source.height; ++row)
		{
			std::memcpy(mapped + row * layout.rowPitchInBytes, pixels + static_cast<std::size_t>(row) * sourceRowBytes, sourceRowBytes);
		}

		rhi::CommandContext* const commandContext{ _device.AcquireContext(rhi::CommandQueueType::Graphics) };
		commandContext->TextureLayoutBarrier(rhi::TextureBarrier
			{
				.texture = page.texture,
				.before = firstCreate ? rhi::PipelineAccess::Undefined : rhi::PipelineAccess::SrvPixel,
				.after = rhi::PipelineAccess::CopyDst
			});
		commandContext->CopyBufferToTexture(page.texture, 0, 0, staging, 0);
		commandContext->TextureLayoutBarrier(rhi::TextureBarrier
			{
				.texture = page.texture,
				.before = rhi::PipelineAccess::CopyDst,
				.after = rhi::PipelineAccess::SrvPixel
			});
		rhi::CommandContext* contexts[]{ commandContext };
		const rhi::SyncPoint syncPoint{ _device.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts) };
		_device.WaitCpu(syncPoint);
		_device.DestroyBuffer(staging);
	}
}
