#include "UiBatchRenderer.h"

#include "ImGuiFontProvider.h"

#include <ZnCore/AssertionMacros.h>
#include <ZnUi/ImGuiRenderer.h>
#include <ZnRhi/Rhi.h>

#include <imgui.h>

#include "Shaders/ZenUiVS.h"
#include "Shaders/ZenUiPS.h"

#include <cstring>

namespace zen
{
	namespace
	{
		/** シェーダ(ZenUi.hlsl)のPushConstantsと一致させること。 */
		struct ZenUiPushConstants final
		{
			float scale[2];
			float translate[2];
			uint32_t vertexBufferIndex;
			uint32_t vertexOffsetBytes;
			uint32_t textureIndex;
			uint32_t padding;
		};

		/** 「テクスチャ無し」(頂点カラーのみ)のシェーダ側センチネル。 */
		constexpr uint32_t kNoTextureSentinel{ 0xFFFFFFFFu };

		static_assert(sizeof(ui::UiVertex) == 20, "シェーダの頂点ストライドと一致しない");
	}

	UiBatchRenderer::UiBatchRenderer(rhi::Device& device, ImGuiRenderer& imgui)
		: _device{ device }
		, _imgui{ imgui }
	{
		CreatePipeline();
	}

	UiBatchRenderer::~UiBatchRenderer()
	{
		if (_pipeline.IsValid())
		{
			_device.DestroyPipeline(_pipeline);
		}
	}

	void UiBatchRenderer::CreatePipeline()
	{
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = Span<const std::byte>{ reinterpret_cast<const std::byte*>(g_ZenUiVS), sizeof(g_ZenUiVS) };
		desc.pixelShader = Span<const std::byte>{ reinterpret_cast<const std::byte*>(g_ZenUiPS), sizeof(g_ZenUiPS) };
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.blend[0] = rhi::RenderTargetBlendDesc
		{
			.blendEnable = true,
			.srcColor = rhi::BlendFactor::SrcAlpha,
			.dstColor = rhi::BlendFactor::InvSrcAlpha,
			.colorOp = rhi::BlendOp::Add,
			.srcAlpha = rhi::BlendFactor::One,
			.dstAlpha = rhi::BlendFactor::InvSrcAlpha,
			.alphaOp = rhi::BlendOp::Add,
			.writeMask = 0xF
		};
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.debugName = u8"ZenUiPipeline";

		_pipeline = _device.CreateGraphicsPipeline(desc);
		ZEN_ASSERT(_pipeline.IsValid());
	}

	uint32_t UiBatchRenderer::ResolveTexture(const uint32_t texture)
	{
		if (texture == ui::kUiTextureNone)
		{
			return kNoTextureSentinel;
		}
		if (texture == ImGuiFontProvider::kFontAtlasTexture)
		{
			// atlas は成長で SRV index が変わるため、描画のたびに現在値へ解決する。
			return static_cast<uint32_t>(ImGui::GetIO().Fonts->TexData->GetTexID());
		}
		// 予約: 2以降はゲームテクスチャ(M5でブリッジ/レジストリ経由の解決に置き換える)。
		return texture - 2;
	}

	void UiBatchRenderer::Render(
		rhi::CommandContext& commandContext, const ui::UiDrawList& drawList,
		const uint32_t framebufferWidth, const uint32_t framebufferHeight)
	{
		// このパスは ImGui パスより先に GPU 実行される。shaping が要求した新グリフを
		// atlas テクスチャへ反映してから描く(SRV index の解決もこの後)。
		_imgui.ProcessTextureRequests();

		const Span<const ui::UiVertex> vertices{ drawList.Vertices() };
		const Span<const uint32_t> indices{ drawList.Indices() };
		const Span<const ui::UiDrawCommand> commands{ drawList.Commands() };
		if (commands.empty() || vertices.empty() || framebufferWidth == 0 || framebufferHeight == 0)
		{
			return;
		}

		const uint64_t vertexBytes{ vertices.size_bytes() };
		const uint64_t indexBytes{ indices.size_bytes() };
		const rhi::TransientAllocation vertexMemory{ _device.AllocateTransient(vertexBytes, 4) };
		const rhi::TransientAllocation indexMemory{ _device.AllocateTransient(indexBytes, 4) };
		std::memcpy(vertexMemory.cpuAddress, vertices.data(), vertexBytes);
		std::memcpy(indexMemory.cpuAddress, indices.data(), indexBytes);

		commandContext.SetPipeline(_pipeline);
		commandContext.SetIndexBuffer(indexMemory.gpuAddress, indexBytes, rhi::IndexFormat::Uint32);

		ZenUiPushConstants pushConstants{};
		pushConstants.scale[0] = 2.0f / static_cast<float>(framebufferWidth);
		pushConstants.scale[1] = -2.0f / static_cast<float>(framebufferHeight);
		pushConstants.translate[0] = -1.0f;
		pushConstants.translate[1] = 1.0f;
		pushConstants.vertexBufferIndex = vertexMemory.srvIndex;
		pushConstants.vertexOffsetBytes = vertexMemory.offsetInBytes;

		for (const ui::UiDrawCommand& command : commands)
		{
			if (command.indexCount == 0)
			{
				continue;
			}
			const float clipLeft{ command.clipRect.Left() > 0.0f ? command.clipRect.Left() : 0.0f };
			const float clipTop{ command.clipRect.Top() > 0.0f ? command.clipRect.Top() : 0.0f };
			const float clipRight{ command.clipRect.Right() };
			const float clipBottom{ command.clipRect.Bottom() };
			if (clipRight <= clipLeft || clipBottom <= clipTop)
			{
				continue;
			}
			commandContext.SetScissorRect(rhi::ScissorRect
				{
					.left = static_cast<int32_t>(clipLeft),
					.top = static_cast<int32_t>(clipTop),
					.right = static_cast<int32_t>(clipRight),
					.bottom = static_cast<int32_t>(clipBottom)
				});

			pushConstants.textureIndex = ResolveTexture(command.texture);
			commandContext.SetPushConstants(pushConstants);
			commandContext.DrawIndexed(command.indexCount, 1, command.indexOffset, 0, 0);
		}
	}
}
