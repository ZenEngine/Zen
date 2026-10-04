#include <ZnRenderer/DisplayCompositor.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>
#include <cmath>

// DisplayComposite.slang の DisplayCompositeConstants(b2)の生成ミラー。
#include <Passes/DisplayComposite.PsCompositeHdr.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	namespace
	{
		constexpr uint32_t kEncodeScRgb{ 1 }; // DisplayComposite.slang の kEncodeScRgb
		constexpr uint32_t kEncodeHdr10{ 2 }; // 同 kEncodeHdr10

		[[nodiscard]] rhi::PipelineHandle CreatePipeline(ShaderLibrary& shaders, PsoCache& psoCache, const char* entry,
			const rhi::TextureFormat format, const char8_t* debugName)
		{
			// フルスクリーン三角形・深度/ブレンド無し(合成は PS 内で行う)。
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.DisplayComposite", "VsDisplayComposite");
			desc.pixelShader = shaders.GetBytecode("Passes.DisplayComposite", entry);
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = format;
			desc.depthFormat = rhi::TextureFormat::Undefined;
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		}

		[[nodiscard]] float SrgbToLinear(const float c) noexcept
		{
			return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
		}

		[[nodiscard]] RGTextureHandle CreateTarget(RenderGraph& graph, const char8_t* name, const uint32_t width, const uint32_t height,
			const rhi::TextureFormat format, const LinearColor& clearColor = LinearColor{ 0.0f, 0.0f, 0.0f, 0.0f })
		{
			rhi::TextureDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = format;
			desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
			// 生成時のクリア値 = 実際にクリアする色(一致しないと D3D12 が遅いクリアになる旨の警告を出す)。
			desc.clearColor[0] = clearColor.GetR();
			desc.clearColor[1] = clearColor.GetG();
			desc.clearColor[2] = clearColor.GetB();
			desc.clearColor[3] = clearColor.GetA();
			return graph.CreateTexture(name, desc);
		}

		[[nodiscard]] RGTextureHandle AddClear(RenderGraph& graph, const char8_t* passName, const RGTextureHandle target,
			const LinearColor& clearColor)
		{
			struct ClearData
			{
				RGTextureHandle output{};
			};
			const ClearData& cleared{ graph.AddRasterPass<ClearData>(
				passName,
				[&](RasterPassBuilder& builder, ClearData& passData)
				{
					passData.output = builder.UseColorTarget(graph.CreateRTV(target), rhi::RenderTargetAction::Clear_Store, clearColor);
				},
				[](const RenderGraphRegistry& /*registry*/, const ClearData& /*passData*/, rhi::CommandContext& /*commandContext*/)
				{
				}) };
			return cleared.output;
		}

		struct FullscreenPassData
		{
			RGTextureSRV hdr{};
			RGTextureSRV sdr{};
			RGTextureHandle output{};
		};

		// 入力 2 枚(どちらも省略可)→ output の矩形(rect が 0 寸法なら全面)へ 1 回描く共通の記録。
		[[nodiscard]] RGTextureHandle RecordFullscreen(RenderGraph& graph, rhi::Device& device, const char8_t* passName, const rhi::PipelineHandle pipeline,
			const RGTextureHandle hdr, const RGTextureHandle sdr, const RGTextureHandle output, const rhi::RenderTargetAction action,
			const int32_t x, const int32_t y, const uint32_t width, const uint32_t height, const shadergen::gDisplayCompositeConstantsCB& base)
		{
			const FullscreenPassData& pass{ graph.AddRasterPass<FullscreenPassData>(
				passName,
				[&](RasterPassBuilder& builder, FullscreenPassData& passData)
				{
					if (hdr.IsValid())
					{
						passData.hdr = builder.Read(graph.CreateSRV(hdr));
					}
					if (sdr.IsValid())
					{
						passData.sdr = builder.Read(graph.CreateSRV(sdr));
					}
					passData.output = builder.UseColorTarget(graph.CreateRTV(output), action);
				},
				[device = &device, pipeline, base, x, y, width, height](
					const RenderGraphRegistry& registry, const FullscreenPassData& passData, rhi::CommandContext& commandContext)
				{
					shadergen::gDisplayCompositeConstantsCB constants{ base };
					constants.hdrIndex = passData.hdr.IsValid() ? registry.GetSrvIndex(passData.hdr) : rhi::InvalidBindlessIndex;
					constants.sdrIndex = passData.sdr.IsValid() ? registry.GetSrvIndex(passData.sdr) : rhi::InvalidBindlessIndex;
					constants.destOriginX = x;
					constants.destOriginY = y;
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					// fullscreen triangle を矩形の viewport/scissor に絞って描く = 入力全面 → 矩形へ 1:1。
					commandContext.SetViewport(rhi::Viewport{
						static_cast<float>(x), static_cast<float>(y), static_cast<float>(width), static_cast<float>(height) });
					commandContext.SetScissorRect(rhi::ScissorRect{
						x, y, x + static_cast<int32_t>(width), y + static_cast<int32_t>(height) });
					commandContext.Draw(3, 1, 0, 0);
				}) };
			return pass.output;
		}
	}

	DisplayCompositor::DisplayCompositor(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		_compositeHdrPipeline = CreatePipeline(shaders, psoCache, "PsCompositeHdr",
			rhi::TextureFormat::R16G16B16A16_Float, u8"DisplayCompositeHdr");
		_encodeScRgbPipeline = CreatePipeline(shaders, psoCache, "PsDisplayEncode",
			rhi::TextureFormat::R16G16B16A16_Float, u8"DisplayEncodeScRgb");
		_encodeHdr10Pipeline = CreatePipeline(shaders, psoCache, "PsDisplayEncode",
			rhi::TextureFormat::R10G10B10A2_Unorm, u8"DisplayEncodeHdr10");
		_sdrResolvePipeline = CreatePipeline(shaders, psoCache, "PsSdrResolve",
			rhi::TextureFormat::B8G8R8A8_Unorm, u8"DisplaySdrResolve");
	}

	float DisplayCompositor::PaperWhiteScale(const float paperWhiteNits) noexcept
	{
		return (paperWhiteNits > 1.0f ? paperWhiteNits : 1.0f) / 100.0f;
	}

	RGTextureHandle DisplayCompositor::AddComposeTarget(RenderGraph& graph, const uint32_t width, const uint32_t height,
		const LinearColor& clearColorSrgb, const float paperWhiteNits)
	{
		const float scale{ PaperWhiteScale(paperWhiteNits) };
		const LinearColor clearLinear{
			SrgbToLinear(clearColorSrgb.GetR()) * scale,
			SrgbToLinear(clearColorSrgb.GetG()) * scale,
			SrgbToLinear(clearColorSrgb.GetB()) * scale,
			1.0f };
		return AddClear(graph, u8"ClearDisplayCompose",
			CreateTarget(graph, u8"DisplayCompose", width, height, rhi::TextureFormat::R16G16B16A16_Float, clearLinear), clearLinear);
	}

	RGTextureHandle DisplayCompositor::AddUiLayer(RenderGraph& graph, const uint32_t width, const uint32_t height)
	{
		return AddClear(graph, u8"ClearDisplayUiLayer",
			CreateTarget(graph, u8"DisplayUiLayer", width, height, rhi::TextureFormat::B8G8R8A8_Unorm), LinearColor{ 0.0f, 0.0f, 0.0f, 0.0f });
	}

	RGTextureHandle DisplayCompositor::AddViewportComposite(RenderGraph& graph, const RGTextureHandle composeTarget,
		const RGTextureHandle hdrColor, const RGTextureHandle sdrColor, const int32_t x, const int32_t y,
		const uint32_t width, const uint32_t height, const float paperWhiteNits) const
	{
		shadergen::gDisplayCompositeConstantsCB constants{};
		constants.paperWhiteScale = PaperWhiteScale(paperWhiteNits);
		constants.sdrIsOverlay = hdrColor.IsValid() ? 1u : 0u;
		return RecordFullscreen(graph, _device, u8"DisplayCompositeViewport", _compositeHdrPipeline, hdrColor, sdrColor, composeTarget,
			rhi::RenderTargetAction::Load_Store, x, y, width, height, constants);
	}

	RGTextureHandle DisplayCompositor::AddEncode(RenderGraph& graph, const RGTextureHandle composeTarget, const RGTextureHandle uiLayer,
		const RGTextureHandle backBuffer, const DisplayOutputMode mode, const float paperWhiteNits) const
	{
		const rhi::TextureDesc& desc{ graph.GetTextureDesc(backBuffer) };
		shadergen::gDisplayCompositeConstantsCB constants{};
		constants.paperWhiteScale = PaperWhiteScale(paperWhiteNits);
		constants.sdrIsOverlay = 1u;
		constants.encodeMode = mode == DisplayOutputMode::Hdr10 ? kEncodeHdr10 : kEncodeScRgb;
		const rhi::PipelineHandle pipeline{ mode == DisplayOutputMode::Hdr10 ? _encodeHdr10Pipeline : _encodeScRgbPipeline };
		return RecordFullscreen(graph, _device, u8"DisplayEncode", pipeline, composeTarget, uiLayer, backBuffer,
			rhi::RenderTargetAction::DontLoad_Store, 0, 0, desc.width, desc.height, constants);
	}

	RGTextureHandle DisplayCompositor::AddSdrResolve(RenderGraph& graph, const RGTextureHandle hdrColor, const RGTextureHandle sdrColor,
		const uint32_t width, const uint32_t height, const float paperWhiteNits, const bool sdrIsOverlay) const
	{
		shadergen::gDisplayCompositeConstantsCB constants{};
		constants.paperWhiteScale = PaperWhiteScale(paperWhiteNits);
		constants.sdrIsOverlay = sdrIsOverlay ? 1u : 0u;
		const RGTextureHandle target{ CreateTarget(graph, u8"DisplaySdrResolve", width, height, rhi::TextureFormat::B8G8R8A8_Unorm) };
		return RecordFullscreen(graph, _device, u8"DisplaySdrResolve", _sdrResolvePipeline, hdrColor, sdrColor, target,
			rhi::RenderTargetAction::DontLoad_Store, 0, 0, width, height, constants);
	}
}
