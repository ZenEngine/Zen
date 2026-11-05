#include "UiBatchRenderer.h"

#include "ImGuiFontProvider.h"
#include "UiFontAtlasUploader.h"

#include <ZnCore/AssertionMacros.h>
#include <ZnUi/ImGuiRenderer.h>
#include <ZnRhi/Rhi.h>

#include <imgui.h>

#include <algorithm>

#include "Shaders/ZenUiVS.h"
#include "Shaders/ZenUiPS.h"

#include <cmath>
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
			uint32_t shapeBufferIndex;
			uint32_t shapeOffsetBytes;
			uint32_t padding[3];
		};

		/** 「テクスチャ無し」/「SDF形状でない」のシェーダ側センチネル(共通の 0xFFFFFFFF)。 */
		constexpr uint32_t kNoTextureSentinel{ 0xFFFFFFFFu };

		static_assert(sizeof(ui::UiVertex) == 24, "シェーダの頂点ストライドと一致しない");
		static_assert(sizeof(ui::UiShapeParams) == 64, "シェーダの形状ストライドと一致しない");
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
		if (_pipeline10Bit.IsValid())
		{
			_device.DestroyPipeline(_pipeline10Bit);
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
		desc.colorFormats[0] = rhi::TextureFormat::R10G10B10A2_Unorm; // SDR の 10 bit のバックバッファ
		desc.debugName = u8"ZenUiPipeline10Bit";
		_pipeline10Bit = _device.CreateGraphicsPipeline(desc);
		ZEN_ASSERT(_pipeline10Bit.IsValid());
	}

	uint32_t UiBatchRenderer::ResolveTexture(const uint32_t texture) const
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
		if (UiFontAtlasUploader::Owns(texture))
		{
			// FreeType アトラスページ(UiRenderer が構築時に Sync 済み)。
			return _fontAtlas != nullptr ? _fontAtlas->Resolve(texture, kNoTextureSentinel) : kNoTextureSentinel;
		}
		// 予約: 2以降はゲームテクスチャ(M5でブリッジ/レジストリ経由の解決に置き換える)。
		return texture - 2;
	}

	void UiBatchRenderer::Render(
		rhi::CommandContext& commandContext, const ui::UiDrawList& drawList,
		const uint32_t framebufferWidth, const uint32_t framebufferHeight, const float contentScale, const Vector2f origin,
		const rhi::TextureFormat targetFormat)
	{
		// shaping が要求した新グリフの atlas 反映は、グラフ構築時の ImGuiRenderer::PrepareRender が
		// 一括処理済み(テクスチャ生成は記録スレッド不可=デバイスのスレッディング契約)。
		// ここでは現在の atlas SRV index を解決して描くだけ。
		const Span<const ui::UiVertex> vertices{ drawList.Vertices() };
		const Span<const uint32_t> indices{ drawList.Indices() };
		const Span<const ui::UiDrawCommand> commands{ drawList.Commands() };
		if (commands.empty() || vertices.empty() || framebufferWidth == 0 || framebufferHeight == 0)
		{
			return;
		}

		const Span<const ui::UiShapeParams> shapes{ drawList.Shapes() };

		const uint64_t vertexBytes{ vertices.size_bytes() };
		const uint64_t indexBytes{ indices.size_bytes() };
		const rhi::TransientAllocation vertexMemory{ _device.AllocateTransient(vertexBytes, 4) };
		const rhi::TransientAllocation indexMemory{ _device.AllocateTransient(indexBytes, 4) };
		std::memcpy(vertexMemory.cpuAddress, vertices.data(), vertexBytes);
		std::memcpy(indexMemory.cpuAddress, indices.data(), indexBytes);

		// SDF 形状パラメータ(角丸ボックスの AA/枠線/シャドウ/グロー)。無ければセンチネル。
		uint32_t shapeBufferIndex{ kNoTextureSentinel };
		uint32_t shapeOffsetBytes{ 0 };
		if (!shapes.empty())
		{
			const rhi::TransientAllocation shapeMemory{ _device.AllocateTransient(shapes.size_bytes(), 4) };
			std::memcpy(shapeMemory.cpuAddress, shapes.data(), shapes.size_bytes());
			shapeBufferIndex = shapeMemory.srvIndex;
			shapeOffsetBytes = shapeMemory.offsetInBytes;
		}

		commandContext.SetPipeline(targetFormat == rhi::TextureFormat::R10G10B10A2_Unorm ? _pipeline10Bit : _pipeline);
		commandContext.SetIndexBuffer(indexMemory.gpuAddress, indexBytes, rhi::IndexFormat::Uint32);

		// DrawList は論理px。射影で contentScale を掛けて物理pxへ(頂点は論理のまま=変換はGPU)。
		const float scale{ contentScale > 0.1f ? contentScale : 1.0f };
		ZenUiPushConstants pushConstants{};
		pushConstants.scale[0] = 2.0f * scale / static_cast<float>(framebufferWidth);
		pushConstants.scale[1] = -2.0f * scale / static_cast<float>(framebufferHeight);
		pushConstants.translate[0] = -1.0f + 2.0f * origin.GetX() / static_cast<float>(framebufferWidth);
		pushConstants.translate[1] = 1.0f - 2.0f * origin.GetY() / static_cast<float>(framebufferHeight);
		pushConstants.vertexBufferIndex = vertexMemory.srvIndex;
		pushConstants.vertexOffsetBytes = vertexMemory.offsetInBytes;
		pushConstants.shapeBufferIndex = shapeBufferIndex;
		pushConstants.shapeOffsetBytes = shapeOffsetBytes;

		for (const ui::UiDrawCommand& command : commands)
		{
			if (command.indexCount == 0)
			{
				continue;
			}
			// シザーは物理px(切り捨て/切り上げでクリップ領域を欠けさせない)。
			// origin ずらし込み。論理の負座標は origin(= 決めた解像度の左上)で切る。
			// ズーム・パンで窓の外へ出た分はフレームバッファの縁で切る。
			const float fbWidth{ static_cast<float>(framebufferWidth) };
			const float fbHeight{ static_cast<float>(framebufferHeight) };
			const float clipLeft{ (std::max)((command.clipRect.Left() > 0.0f ? command.clipRect.Left() * scale : 0.0f) + origin.GetX(), 0.0f) };
			const float clipTop{ (std::max)((command.clipRect.Top() > 0.0f ? command.clipRect.Top() * scale : 0.0f) + origin.GetY(), 0.0f) };
			const float clipRight{ (std::min)(command.clipRect.Right() * scale + origin.GetX(), fbWidth) };
			const float clipBottom{ (std::min)(command.clipRect.Bottom() * scale + origin.GetY(), fbHeight) };
			if (clipRight <= clipLeft || clipBottom <= clipTop)
			{
				continue;
			}
			commandContext.SetScissorRect(rhi::ScissorRect
				{
					.left = static_cast<int32_t>(clipLeft),
					.top = static_cast<int32_t>(clipTop),
					.right = static_cast<int32_t>(std::ceil(clipRight)),
					.bottom = static_cast<int32_t>(std::ceil(clipBottom))
				});

			pushConstants.textureIndex = ResolveTexture(command.texture);
			commandContext.SetPushConstants(pushConstants);
			commandContext.DrawIndexed(command.indexCount, 1, command.indexOffset, 0, 0);
		}
	}
}
