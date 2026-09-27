#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	// G-Buffer のレイアウト(単一定義。G-Buffer 書き手=MeshFeature/VisBufferResolve/Decal と読み手=
	// SSAO/SSR/ライティング/デバッグ表示/拡張パスがこの契約を共有する)。
	inline constexpr rhi::TextureFormat kGBufferBaseColorFormat{ rhi::TextureFormat::B8G8R8A8_Unorm };
	inline constexpr rhi::TextureFormat kGBufferNormalFormat{ rhi::TextureFormat::R16G16_Float };     // octahedral 法線
	// r = roughness / g = metallic / b = clearCoat / a = clearCoatRoughness(ClearCoat.slang。非コートは b/a = 0。デカールは writeMask RG)
	inline constexpr rhi::TextureFormat kGBufferRoughnessMetallicFormat{ rhi::TextureFormat::R8G8B8A8_Unorm };
	inline constexpr rhi::TextureFormat kGBufferDepthFormat{ rhi::TextureFormat::D32_Float };         // reverse-Z(クリア 0)

	/**
	* G-Buffer(3 枚 + 深度)の RenderGraph ハンドル束。AfterGBuffer 以降のパスが読む
	* (<see cref="RenderPipelineFrame"/>.gbuffer)。baseColor.a = シェーディングモデル。
	*/
	struct GBufferOutput final
	{
		RGTextureHandle baseColor{};
		RGTextureHandle normal{};
		RGTextureHandle rm{};
		RGTextureHandle depth{};
	};
}
