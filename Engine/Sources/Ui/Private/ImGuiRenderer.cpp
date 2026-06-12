#include <ZnUi/ImGuiRenderer.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>

#include <imgui.h>
#include <backends/imgui_impl_win32.h>

#include "Shaders/ImGuiVS.h"
#include "Shaders/ImGuiPS.h"

#include <cstring>

namespace zen
{
	namespace
	{
		/** シェーダ(ImGui.hlsl)のPushConstantsと一致させること。 */
		struct ImGuiPushConstants final
		{
			float scale[2];
			float translate[2];
			uint32_t vertexBufferIndex;
			uint32_t vertexOffsetBytes;
			uint32_t textureIndex;
			uint32_t padding;
		};
		static_assert(sizeof(ImDrawVert) == 20, "シェーダの頂点ストライドと一致しない");
		static_assert(sizeof(ImDrawIdx) == 2, "IndexFormat::Uint16前提");
	}

	ImGuiRenderer::ImGuiRenderer(rhi::Device& device, void* windowHandle)
		: _device{ device }
	{
		IMGUI_CHECKVERSION();
		ImGui::CreateContext();
		ImGuiIO& io{ ImGui::GetIO() };
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
		io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
		io.BackendRendererName = "ZenRhi(bindless)";
		ImGui::StyleColorsDark();

		ImGui_ImplWin32_Init(windowHandle);

		CreateFontTexture();
		CreatePipeline();
	}

	ImGuiRenderer::~ImGuiRenderer()
	{
		// GPUが使用中でもRHIの遅延破棄が寿命を保証する。
		if (_fontTexture.IsValid())
		{
			_device.DestroyTexture(_fontTexture);
		}
		if (_pipeline.IsValid())
		{
			_device.DestroyPipeline(_pipeline);
		}
		ImGui_ImplWin32_Shutdown();
		ImGui::DestroyContext();
	}

	void ImGuiRenderer::CreateFontTexture()
	{
		ImGuiIO& io{ ImGui::GetIO() };
		unsigned char* pixels{ nullptr };
		int width{ 0 };
		int height{ 0 };
		io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

		rhi::TextureCreateDesc desc{};
		desc.width = static_cast<uint32_t>(width);
		desc.height = static_cast<uint32_t>(height);
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		desc.debugName = "ImGuiFontAtlas";
		_fontTexture = _device.CreateTexture(desc);
		ZEN_ASSERT(_fontTexture.IsValid());

		// ステージングバッファへ行ピッチを合わせてコピーし、テクスチャへ転送する。
		const rhi::TextureUploadLayout layout{ _device.GetTextureUploadLayout(_fontTexture, 0) };
		const rhi::BufferDesc stagingDesc
		{
			.sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopySrc,
			.memory = rhi::MemoryAccess::Upload,
			.debugName = "ImGuiFontUpload"
		};
		const rhi::BufferHandle staging{ _device.CreateBuffer(stagingDesc) };

		uint8_t* mapped{ static_cast<uint8_t*>(_device.GetMappedAddress(staging)) };
		const uint32_t sourceRowBytes{ static_cast<uint32_t>(width) * 4 };
		for (uint32_t row{ 0 }; row < layout.numRows; ++row)
		{
			std::memcpy(mapped + row * layout.rowPitchInBytes, pixels + row * sourceRowBytes, sourceRowBytes);
		}

		rhi::CommandContext* commandContext{ _device.AcquireContext(rhi::CommandQueueType::Graphics) };
		commandContext->TextureLayoutBarrier(rhi::TextureBarrier
			{
				.texture = _fontTexture,
				.before = rhi::PipelineAccess::Undefined,
				.after = rhi::PipelineAccess::CopyDst
			});
		commandContext->CopyBufferToTexture(_fontTexture, 0, 0, staging, 0);
		commandContext->TextureLayoutBarrier(rhi::TextureBarrier
			{
				.texture = _fontTexture,
				.before = rhi::PipelineAccess::CopyDst,
				.after = rhi::PipelineAccess::SrvPixel
			});

		rhi::CommandContext* contexts[]{ commandContext };
		const rhi::SyncPoint syncPoint{ _device.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts) };
		_device.WaitCpu(syncPoint);
		_device.DestroyBuffer(staging);

		// bindless SRVインデックスがそのままImTextureIDになる。
		io.Fonts->SetTexID(static_cast<ImTextureID>(_device.GetSrvIndex(_fontTexture)));
	}

	void ImGuiRenderer::CreatePipeline()
	{
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = std::span<const std::byte>{ reinterpret_cast<const std::byte*>(g_ImGuiVS), sizeof(g_ImGuiVS) };
		desc.pixelShader = std::span<const std::byte>{ reinterpret_cast<const std::byte*>(g_ImGuiPS), sizeof(g_ImGuiPS) };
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
		desc.debugName = "ImGuiPipeline";

		_pipeline = _device.CreateGraphicsPipeline(desc);
		ZEN_ASSERT(_pipeline.IsValid());
	}

	void ImGuiRenderer::NewFrame()
	{
		ImGui_ImplWin32_NewFrame();
		ImGui::NewFrame();
	}

	void ImGuiRenderer::Render(rhi::CommandContext& commandContext)
	{
		ImGui::Render();
		const ImDrawData* drawData{ ImGui::GetDrawData() };
		if (!drawData || drawData->CmdListsCount == 0 || drawData->TotalVtxCount == 0
			|| drawData->DisplaySize.x <= 0.0f || drawData->DisplaySize.y <= 0.0f)
		{
			return;
		}

		// 頂点・インデックスをフレームのトランジェントメモリへまとめてコピーする。
		const uint64_t vertexBytes{ static_cast<uint64_t>(drawData->TotalVtxCount) * sizeof(ImDrawVert) };
		const uint64_t indexBytes{ static_cast<uint64_t>(drawData->TotalIdxCount) * sizeof(ImDrawIdx) };
		const rhi::TransientAllocation vertexMemory{ _device.AllocateTransient(vertexBytes, 4) };
		const rhi::TransientAllocation indexMemory{ _device.AllocateTransient(indexBytes, 4) };

		{
			uint8_t* vertexDst{ static_cast<uint8_t*>(vertexMemory.cpuAddress) };
			uint8_t* indexDst{ static_cast<uint8_t*>(indexMemory.cpuAddress) };
			for (int listIndex{ 0 }; listIndex < drawData->CmdListsCount; ++listIndex)
			{
				const ImDrawList* drawList{ drawData->CmdLists[listIndex] };
				std::memcpy(vertexDst, drawList->VtxBuffer.Data, drawList->VtxBuffer.Size * sizeof(ImDrawVert));
				std::memcpy(indexDst, drawList->IdxBuffer.Data, drawList->IdxBuffer.Size * sizeof(ImDrawIdx));
				vertexDst += drawList->VtxBuffer.Size * sizeof(ImDrawVert);
				indexDst += drawList->IdxBuffer.Size * sizeof(ImDrawIdx);
			}
		}

		commandContext.SetPipeline(_pipeline);
		commandContext.SetIndexBuffer(indexMemory.gpuAddress, indexBytes, rhi::IndexFormat::Uint16);

		ImGuiPushConstants pushConstants{};
		pushConstants.scale[0] = 2.0f / drawData->DisplaySize.x;
		pushConstants.scale[1] = -2.0f / drawData->DisplaySize.y;
		pushConstants.translate[0] = -1.0f - drawData->DisplayPos.x * pushConstants.scale[0];
		pushConstants.translate[1] = 1.0f - drawData->DisplayPos.y * pushConstants.scale[1];
		pushConstants.vertexBufferIndex = vertexMemory.srvIndex;

		const ImVec2 clipOffset{ drawData->DisplayPos };
		uint32_t vertexBase{ 0 };
		uint32_t indexBase{ 0 };
		for (int listIndex{ 0 }; listIndex < drawData->CmdListsCount; ++listIndex)
		{
			const ImDrawList* drawList{ drawData->CmdLists[listIndex] };
			for (int commandIndex{ 0 }; commandIndex < drawList->CmdBuffer.Size; ++commandIndex)
			{
				const ImDrawCmd& command{ drawList->CmdBuffer[commandIndex] };
				if (command.UserCallback)
				{
					command.UserCallback(drawList, &command);
					continue;
				}

				const float clipLeft{ command.ClipRect.x - clipOffset.x };
				const float clipTop{ command.ClipRect.y - clipOffset.y };
				const float clipRight{ command.ClipRect.z - clipOffset.x };
				const float clipBottom{ command.ClipRect.w - clipOffset.y };
				if (clipRight <= clipLeft || clipBottom <= clipTop)
				{
					continue;
				}

				commandContext.SetScissorRect(rhi::ScissorRect
					{
						.left = static_cast<int32_t>(clipLeft > 0.0f ? clipLeft : 0.0f),
						.top = static_cast<int32_t>(clipTop > 0.0f ? clipTop : 0.0f),
						.right = static_cast<int32_t>(clipRight),
						.bottom = static_cast<int32_t>(clipBottom)
					});

				pushConstants.vertexOffsetBytes = vertexMemory.offsetInBytes + (vertexBase + command.VtxOffset) * sizeof(ImDrawVert);
				pushConstants.textureIndex = static_cast<uint32_t>(command.GetTexID());
				commandContext.SetPushConstants(pushConstants);

				commandContext.DrawIndexed(command.ElemCount, 1, indexBase + command.IdxOffset, 0, 0);
			}
			vertexBase += static_cast<uint32_t>(drawList->VtxBuffer.Size);
			indexBase += static_cast<uint32_t>(drawList->IdxBuffer.Size);
		}
	}
}
