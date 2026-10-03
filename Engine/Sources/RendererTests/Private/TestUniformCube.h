#pragma once

#include <ZnRhi/Rhi.h>

#include <cstdint>
#include <cstring>
#include <vector>

// RendererTests 共有: 一様な環境キューブ(= 一様な HDRI)を置くヘルパー。
namespace zen::test
{
	/** float → half(最近接丸め)。環境キューブは実描画と同じ RGBA16F で置く。 */
	[[nodiscard]] inline uint16_t FloatToHalf(const float value)
	{
		uint32_t bits{};
		std::memcpy(&bits, &value, sizeof(bits));
		const uint32_t sign{ (bits >> 16) & 0x8000u };
		const int32_t exponent{ static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 };
		const uint32_t mantissa{ bits & 0x7FFFFFu };
		if (exponent >= 16) { return static_cast<uint16_t>(sign | 0x7BFFu); }
		if (exponent >= -14)
		{
			const uint32_t half{ (static_cast<uint32_t>(exponent + 15) << 10) | (mantissa >> 13) };
			const uint32_t round{ ((mantissa & 0x1FFFu) > 0x1000u) ? 1u : 0u };
			return static_cast<uint16_t>(sign | (half + round));
		}
		if (exponent < -25) { return static_cast<uint16_t>(sign); }
		const uint32_t full{ mantissa | 0x800000u };
		const int32_t shift{ -exponent - 1 };
		const uint32_t denorm{ (full + (1u << (shift - 1))) >> shift };
		return static_cast<uint16_t>(sign | (denorm >> 13));
	}

	/**
	* 全テクセルが同一放射輝度のキューブ(= 一様な HDRI)。TextureCube ビューの SRV を返す。
	* 生成したテクスチャは owned へ積む(破棄は呼び手の責任)。
	*/
	[[nodiscard]] inline uint32_t CreateUniformCubeSrv(rhi::Device& device, const float radiance,
		std::vector<rhi::TextureHandle>& owned)
	{
		// 32 px × RGBA16F = 256B/行 = 行ピッチ整列。8 px にすると Debug の
		// GetTextureUploadLayout 検算(フォーマット表 vs D3D12 フットプリント)に引っかかる。
		constexpr uint32_t kFace{ 32 };
		rhi::TextureCreateDesc desc{};
		desc.width = kFace;
		desc.height = kFace;
		desc.depthOrArraySize = 6;
		desc.format = rhi::TextureFormat::R16G16B16A16_Float;
		desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		desc.debugName = u8"SkyLightUnitsUniformCube";
		const rhi::TextureHandle cube{ device.CreateTexture(desc) };
		owned.push_back(cube);

		std::vector<uint16_t> face(static_cast<size_t>(kFace) * kFace * 4);
		for (size_t i{ 0 }; i < static_cast<size_t>(kFace) * kFace; ++i)
		{
			face[i * 4 + 0] = FloatToHalf(radiance);
			face[i * 4 + 1] = FloatToHalf(radiance);
			face[i * 4 + 2] = FloatToHalf(radiance);
			face[i * 4 + 3] = FloatToHalf(1.0f);
		}

		rhi::CommandContext* context{ device.AcquireContext(rhi::CommandQueueType::Graphics) };
		context->TextureLayoutBarrier({ .texture = cube,
			.before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
		std::vector<rhi::BufferHandle> stagings{};
		for (uint32_t slice{ 0 }; slice < 6; ++slice)
		{
			// レイアウトは**ミップ**引数(スライスではない)。1 ミップなので常に 0。
			const rhi::TextureUploadLayout layout{ device.GetTextureUploadLayout(cube, 0) };
			const rhi::BufferHandle staging{ device.CreateBuffer({ .sizeInBytes = layout.totalBytes,
				.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
				.debugName = u8"SkyLightUnitsCubeStaging" }) };
			uint8_t* mapped{ static_cast<uint8_t*>(device.GetMappedAddress(staging)) };
			for (uint32_t y{ 0 }; y < kFace; ++y)
			{
				std::memcpy(mapped + y * layout.rowPitchInBytes,
					reinterpret_cast<const uint8_t*>(face.data()) + static_cast<size_t>(y) * kFace * 8,
					static_cast<size_t>(kFace) * 8);
			}
			context->CopyBufferToTexture(cube, 0, slice, staging, 0);
			stagings.push_back(staging);
		}
		context->TextureLayoutBarrier({ .texture = cube,
			.before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
		rhi::CommandContext* contexts[]{ context };
		device.WaitCpu(device.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
		for (const rhi::BufferHandle staging : stagings) { device.DestroyBuffer(staging); }

		const rhi::TextureViewDesc cubeView{ .dimension = rhi::TextureViewDimension::TextureCube };
		return device.GetSrvIndex(cube, cubeView);
	}

	/**
	* mip ごとに一様な放射輝度のキューブ(mip m の全テクセル = mipRadiance[m])。粗さ → mip の補間(プリフィルタ済みキューブの
	* 引き方)を確かめる。最小 mip も 32 px 以上に保つ(行ピッチ整列。CreateUniformCubeSrv と同じ理由)= 面は 32 × 2^(mips−1)。
	*/
	[[nodiscard]] inline uint32_t CreateMipCubeSrv(rhi::Device& device, const std::vector<float>& mipRadiance,
		std::vector<rhi::TextureHandle>& owned)
	{
		const uint32_t mips{ static_cast<uint32_t>(mipRadiance.size()) };
		const uint32_t face0{ 32u << (mips - 1) };
		rhi::TextureCreateDesc desc{};
		desc.width = face0;
		desc.height = face0;
		desc.depthOrArraySize = 6;
		desc.numMipLevels = static_cast<uint8_t>(mips);
		desc.format = rhi::TextureFormat::R16G16B16A16_Float;
		desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		desc.debugName = u8"TestMipCube";
		const rhi::TextureHandle cube{ device.CreateTexture(desc) };
		owned.push_back(cube);

		rhi::CommandContext* context{ device.AcquireContext(rhi::CommandQueueType::Graphics) };
		context->TextureLayoutBarrier({ .texture = cube,
			.before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
		std::vector<rhi::BufferHandle> stagings{};
		for (uint32_t mip{ 0 }; mip < mips; ++mip)
		{
			const uint32_t size{ face0 >> mip };
			std::vector<uint16_t> face(static_cast<size_t>(size) * size * 4);
			for (size_t i{ 0 }; i < static_cast<size_t>(size) * size; ++i)
			{
				face[i * 4 + 0] = FloatToHalf(mipRadiance[mip]);
				face[i * 4 + 1] = FloatToHalf(mipRadiance[mip]);
				face[i * 4 + 2] = FloatToHalf(mipRadiance[mip]);
				face[i * 4 + 3] = FloatToHalf(1.0f);
			}
			for (uint32_t slice{ 0 }; slice < 6; ++slice)
			{
				const rhi::TextureUploadLayout layout{ device.GetTextureUploadLayout(cube, mip) };
				const rhi::BufferHandle staging{ device.CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"TestMipCubeStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(device.GetMappedAddress(staging)) };
				for (uint32_t y{ 0 }; y < size; ++y)
				{
					std::memcpy(mapped + y * layout.rowPitchInBytes,
						reinterpret_cast<const uint8_t*>(face.data()) + static_cast<size_t>(y) * size * 8,
						static_cast<size_t>(size) * 8);
				}
				context->CopyBufferToTexture(cube, mip, slice, staging, 0);
				stagings.push_back(staging);
			}
		}
		context->TextureLayoutBarrier({ .texture = cube,
			.before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
		rhi::CommandContext* contexts[]{ context };
		device.WaitCpu(device.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
		for (const rhi::BufferHandle staging : stagings) { device.DestroyBuffer(staging); }

		const rhi::TextureViewDesc cubeView{ .dimension = rhi::TextureViewDimension::TextureCube };
		return device.GetSrvIndex(cube, cubeView);
	}
}
