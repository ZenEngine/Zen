#include <ZnCore/Containers/Span.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>
#include <cstddef>
#include <type_traits>

namespace zen
{
	namespace
	{
		/**
		* 記述の正準ハッシュ(FNV-1a 64 ×2 シード)。**メンバ単位**で流し込む(struct を丸ごと memcpy
		* するとパディングの不定値が混ざるため)。debugName は同一性に含めない。
		*/
		struct DescHasher final
		{
			uint64_t lo{ 14695981039346656037ull }; // FNV offset basis
			uint64_t hi{ 0xCBF29CE484222325ull ^ 0x9E3779B97F4A7C15ull }; // 別シード

			void Bytes(const void* data, const size_t size) noexcept
			{
				const auto* p{ static_cast<const unsigned char*>(data) };
				for (size_t i = 0; i < size; ++i)
				{
					lo = (lo ^ p[i]) * 1099511628211ull;
					hi = (hi ^ p[i]) * 0x00000100000001B3ull ^ (hi >> 47);
				}
			}

			template<typename T>
			void Pod(const T& value) noexcept
			{
				static_assert(std::is_trivially_copyable_v<T>);
				Bytes(&value, sizeof(value));
			}

			void Shader(const Span<const std::byte> bytecode) noexcept
			{
				const uint64_t size{ bytecode.size() };
				Pod(size); // 空/非空の区別と連結曖昧性の除去
				if (!bytecode.empty())
				{
					Bytes(bytecode.data(), bytecode.size());
				}
			}

			void Raster(const rhi::RasterDesc& raster) noexcept
			{
				Pod(raster.cullMode);
				Pod(raster.frontCounterClockwise);
				Pod(raster.wireframe);
				Pod(raster.depthClipEnable);
				Pod(raster.depthBias);
				Pod(raster.depthBiasClamp);
				Pod(raster.slopeScaledDepthBias);
			}

			void DepthStencil(const rhi::DepthStencilDesc& depthStencil) noexcept
			{
				Pod(depthStencil.depthTestEnable);
				Pod(depthStencil.depthWriteEnable);
				Pod(depthStencil.depthCompareOp);
			}

			void Blend(const rhi::RenderTargetBlendDesc& blend) noexcept
			{
				Pod(blend.blendEnable);
				Pod(blend.srcColor);
				Pod(blend.dstColor);
				Pod(blend.colorOp);
				Pod(blend.srcAlpha);
				Pod(blend.dstAlpha);
				Pod(blend.alphaOp);
				Pod(blend.writeMask);
			}

			/** 色ターゲット群 + 深度(graphics/mesh 共通の後半)。未使用スロットは同一性に含めない。 */
			template<typename TDesc>
			void Targets(const TDesc& desc) noexcept
			{
				Pod(desc.numColorTargets);
				for (uint32_t i = 0; i < desc.numColorTargets; ++i)
				{
					Blend(desc.blend[i]);
					Pod(desc.colorFormats[i]);
					Pod(desc.colorSrgb[i]);
				}
				Pod(desc.depthFormat);
				Pod(desc.numSamples);
			}
		};
	}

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
		DescHasher hasher{};
		hasher.Pod(static_cast<uint8_t>(1)); // 種別タグ(graphics)
		hasher.Shader(desc.vertexShader);
		hasher.Shader(desc.pixelShader);
		hasher.Pod(desc.topology);
		hasher.Raster(desc.raster);
		hasher.DepthStencil(desc.depthStencil);
		hasher.Targets(desc);
		const auto [it, inserted]{ _pipelines.try_emplace(Key{ hasher.lo, hasher.hi }) };
		if (inserted)
		{
			it->second = _device.CreateGraphicsPipeline(desc);
		}
		return it->second;
	}

	rhi::PipelineHandle PsoCache::GetOrCreate(const rhi::MeshPipelineDesc& desc)
	{
		DescHasher hasher{};
		hasher.Pod(static_cast<uint8_t>(2)); // 種別タグ(mesh)
		hasher.Shader(desc.amplificationShader);
		hasher.Shader(desc.meshShader);
		hasher.Shader(desc.pixelShader);
		hasher.Raster(desc.raster);
		hasher.DepthStencil(desc.depthStencil);
		hasher.Targets(desc);
		const auto [it, inserted]{ _pipelines.try_emplace(Key{ hasher.lo, hasher.hi }) };
		if (inserted)
		{
			it->second = _device.CreateMeshPipeline(desc);
		}
		return it->second;
	}

	rhi::PipelineHandle PsoCache::GetOrCreate(const rhi::ComputePipelineDesc& desc)
	{
		DescHasher hasher{};
		hasher.Pod(static_cast<uint8_t>(3)); // 種別タグ(compute)
		hasher.Shader(desc.computeShader);
		const auto [it, inserted]{ _pipelines.try_emplace(Key{ hasher.lo, hasher.hi }) };
		if (inserted)
		{
			it->second = _device.CreateComputePipeline(desc);
		}
		return it->second;
	}
}
