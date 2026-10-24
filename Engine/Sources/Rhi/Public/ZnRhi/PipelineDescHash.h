#pragma once
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace zen::rhi
{
	/**
	* パイプライン記述の 128 ビット内容ハッシュ(FNV-1a 64 × 2 シード。衝突は実用上無視できる)。
	*
	* 用途は 2 つ: Renderer の PsoCache(同一記述の PSO を 1 つに畳む)と、RHI の PipelineLibrary(保存した PSO バイナリの名前。
	* Docs/Design/PipelineLibrary.md)。**同じ関数を両方が使う**(二重実装にしない)。
	*
	* **メンバ単位**で流し込む(struct を丸ごと memcpy するとパディングの不定値が混ざる)。シェーダは中身を流し込む。
	* debugName は同一性に含めない。**記述(Graphics/Mesh/ComputePipelineDesc・RasterDesc・DepthStencilDesc・RenderTargetBlendDesc)に
	* メンバを足したらここにも足すこと**(漏れると別の PSO が同一視される。RhiTests PipelineLibrary.DistinguishesEveryDescField にも項目を足す)。
	*/
	struct PipelineDescHash final
	{
		uint64_t lo{ 0 };
		uint64_t hi{ 0 };

		[[nodiscard]] bool operator==(const PipelineDescHash&) const = default;

		[[nodiscard]] static PipelineDescHash Of(const GraphicsPipelineDesc& desc) noexcept;
		[[nodiscard]] static PipelineDescHash Of(const MeshPipelineDesc& desc) noexcept;
		[[nodiscard]] static PipelineDescHash Of(const ComputePipelineDesc& desc) noexcept;

		/** 追加の入力(ルートシグネチャのバイト列・デバイスの検証フラグなど)を混ぜた別のハッシュを返す。 */
		[[nodiscard]] PipelineDescHash Combined(zen::Span<const std::byte> extra) const noexcept;
		[[nodiscard]] PipelineDescHash Combined(uint64_t extra) const noexcept;

		struct Hasher final
		{
			[[nodiscard]] size_t operator()(const PipelineDescHash& key) const noexcept
			{
				return static_cast<size_t>(key.lo ^ (key.hi * 0x9E3779B97F4A7C15ull));
			}
		};
	};

	namespace pipeline_desc_hash_detail
	{
		/** 流し込み器。公開するのはテスト(入力漏れの検出)から個別の項目を叩けるようにするため。 */
		struct Sink final
		{
			uint64_t lo{ 14695981039346656037ull }; // FNV offset basis
			uint64_t hi{ 0xCBF29CE484222325ull ^ 0x9E3779B97F4A7C15ull }; // 別シード

			void Bytes(const void* data, size_t size) noexcept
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
			void Shader(zen::Span<const std::byte> bytecode) noexcept
			{
				const uint64_t size{ bytecode.size() };
				Pod(size); // 空/非空の区別と連結曖昧性の除去
				if (!bytecode.empty())
				{
					Bytes(bytecode.data(), bytecode.size());
				}
			}
			void Raster(const RasterDesc& raster) noexcept
			{
				Pod(raster.cullMode);
				Pod(raster.frontCounterClockwise);
				Pod(raster.wireframe);
				Pod(raster.depthClipEnable);
				Pod(raster.depthBias);
				Pod(raster.depthBiasClamp);
				Pod(raster.slopeScaledDepthBias);
			}
			void StencilFace(const StencilFaceDesc& face) noexcept
			{
				Pod(face.compareOp);
				Pod(face.failOp);
				Pod(face.passOp);
				Pod(face.depthFailOp);
			}
			void DepthStencil(const DepthStencilDesc& depthStencil) noexcept
			{
				Pod(depthStencil.depthTestEnable);
				Pod(depthStencil.depthWriteEnable);
				Pod(depthStencil.depthCompareOp);
				Pod(depthStencil.stencilTestEnable);
				Pod(depthStencil.stencilReadMask);
				Pod(depthStencil.stencilWriteMask);
				StencilFace(depthStencil.frontFace);
				StencilFace(depthStencil.backFace);
			}
			void Blend(const RenderTargetBlendDesc& blend) noexcept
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
			[[nodiscard]] PipelineDescHash Finish() const noexcept { return PipelineDescHash{ lo, hi }; }
		};
	}

	inline PipelineDescHash PipelineDescHash::Of(const GraphicsPipelineDesc& desc) noexcept
	{
		pipeline_desc_hash_detail::Sink sink{};
		sink.Pod(static_cast<uint8_t>(1)); // 種別タグ(graphics)
		sink.Shader(desc.vertexShader);
		sink.Shader(desc.pixelShader);
		sink.Pod(desc.topology);
		sink.Raster(desc.raster);
		sink.DepthStencil(desc.depthStencil);
		sink.Targets(desc);
		return sink.Finish();
	}

	inline PipelineDescHash PipelineDescHash::Of(const MeshPipelineDesc& desc) noexcept
	{
		pipeline_desc_hash_detail::Sink sink{};
		sink.Pod(static_cast<uint8_t>(2)); // 種別タグ(mesh)
		sink.Shader(desc.amplificationShader);
		sink.Shader(desc.meshShader);
		sink.Shader(desc.pixelShader);
		sink.Raster(desc.raster);
		sink.DepthStencil(desc.depthStencil);
		sink.Targets(desc);
		return sink.Finish();
	}

	inline PipelineDescHash PipelineDescHash::Of(const ComputePipelineDesc& desc) noexcept
	{
		pipeline_desc_hash_detail::Sink sink{};
		sink.Pod(static_cast<uint8_t>(3)); // 種別タグ(compute)
		sink.Shader(desc.computeShader);
		return sink.Finish();
	}

	inline PipelineDescHash PipelineDescHash::Combined(const zen::Span<const std::byte> extra) const noexcept
	{
		pipeline_desc_hash_detail::Sink sink{ .lo = lo, .hi = hi };
		sink.Shader(extra);
		return sink.Finish();
	}

	inline PipelineDescHash PipelineDescHash::Combined(const uint64_t extra) const noexcept
	{
		pipeline_desc_hash_detail::Sink sink{ .lo = lo, .hi = hi };
		sink.Pod(extra);
		return sink.Finish();
	}
}
