#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRhi/Rhi.h>
#include <cstring>
#include <cstdint>

namespace zen
{
	TextureRenderResource TextureRenderResource::Create(
		rhi::Device& device, uint32_t width, uint32_t height, rhi::TextureFormat format,
		Span<const std::byte> pixels, const char8_t* debugName)
	{
		TextureRenderResource resource{};

		rhi::TextureCreateDesc desc{};
		desc.width = width;
		desc.height = height;
		desc.format = format;
		desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		desc.debugName = debugName;
		resource._texture = device.CreateTexture(desc);
		resource._srvIndex = device.GetSrvIndex(resource._texture);

		// ステージングバッファへ行ピッチを合わせてコピーし、テクスチャへ転送する(ImGuiRenderer と同手順)。
		const rhi::TextureUploadLayout layout{ device.GetTextureUploadLayout(resource._texture, 0) };
		const rhi::BufferDesc stagingDesc
		{
			.sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopySrc,
			.memory = rhi::MemoryAccess::Upload,
			.debugName = u8"TextureUpload"
		};
		const rhi::BufferHandle staging{ device.CreateBuffer(stagingDesc) };

		uint8_t* mapped{ static_cast<uint8_t*>(device.GetMappedAddress(staging)) };
		const uint8_t* src{ reinterpret_cast<const uint8_t*>(pixels.data()) };
		// 入力は密に詰まった前提。行サイズ/行数は layout から取る(RGBA8=width*4/height、BC7=blocksX*16/blocksY)。
		// → これで BC ブロック圧縮形式も RGBA8 も同一コードでアップロードできる。
		const uint32_t sourceRowBytes{ static_cast<uint32_t>(layout.rowSizeInBytes) };
		for (uint32_t row{ 0 }; row < layout.numRows; ++row)
		{
			std::memcpy(mapped + row * layout.rowPitchInBytes, src + static_cast<size_t>(row) * sourceRowBytes, sourceRowBytes);
		}

		rhi::CommandContext* commandContext{ device.AcquireContext(rhi::CommandQueueType::Graphics) };
		commandContext->TextureLayoutBarrier(rhi::TextureBarrier
			{ .texture = resource._texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
		commandContext->CopyBufferToTexture(resource._texture, 0, 0, staging, 0);
		commandContext->TextureLayoutBarrier(rhi::TextureBarrier
			{ .texture = resource._texture, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvPixel });

		rhi::CommandContext* contexts[]{ commandContext };
		const rhi::SyncPoint syncPoint{ device.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts) };
		device.WaitCpu(syncPoint);
		device.DestroyBuffer(staging);

		return resource;
	}

	void TextureRenderResource::Destroy(rhi::Device& device)
	{
		if (_texture.IsValid())
		{
			device.DestroyTexture(_texture);
			_texture = {};
		}
		_srvIndex = rhi::InvalidBindlessIndex;
	}
}
