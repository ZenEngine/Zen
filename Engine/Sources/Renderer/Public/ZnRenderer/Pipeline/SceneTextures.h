#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Color.h>

namespace zen
{
	// G-Buffer のレイアウト(単一定義。G-Buffer 書き手=MeshFeature/VisBufferResolve/Decal と読み手=
	// SSAO/SSR/ライティング/デバッグ表示/拡張パスがこの契約を共有する)。
	inline constexpr rhi::TextureFormat kGBufferBaseColorFormat{ rhi::TextureFormat::B8G8R8A8_Unorm };
	// ベースカラーは 8 bit の sRGB で持つ(TextureDesc::srgb。RTV は書き込みで符号化・SRV は読み出しで線形へ戻す = GPU が自動で行う)。
	// 線形のまま 8 bit だと暗いアルベド(水 0.003 など)が 1〜数段にしかならず、チャンネルごとの段のずれが色の塊になる(運河の「油膜」)。
	// sRGB の形式は UAV にできないので、UAV で書くコンピュートのリゾルブだけはシェーダで符号化する(VisBufferResolve.slang)。
	// A(シェーディングモデルの印)は sRGB の変換の対象外 = 線形のまま。
	inline constexpr bool kGBufferBaseColorSrgb{ true };
	inline constexpr rhi::TextureFormat kGBufferNormalFormat{ rhi::TextureFormat::R16G16_Float };     // octahedral 法線
	// r = roughness / g = metallic / b = clearCoat / a = clearCoatRoughness(ClearCoat.slang。非コートは b/a = 0。デカールは writeMask RG)
	inline constexpr rhi::TextureFormat kGBufferRoughnessMetallicFormat{ rhi::TextureFormat::R8G8B8A8_Unorm };
	inline constexpr rhi::TextureFormat kGBufferDepthFormat{ rhi::TextureFormat::D32_Float };         // reverse-Z(クリア 0)
	// rgb = エミッシブ(シーンカラーの空間 = 物理輝度 × kLightPreExposure)/ a = マテリアル AO(1 = 遮蔽なし)。
	// Unlit(baseColor.a = 224/255)は rgb = Unlit の色。Docs/Design/GBufferEmissiveAoUnlit.md・ZnShaders.Shading.GBufferEmissive。
	inline constexpr rhi::TextureFormat kGBufferEmissiveFormat{ rhi::TextureFormat::R16G16B16A16_Float };
	// G-Buffer3 のクリア値(エミッシブ 0・AO 1。シェーダの kGBufferEmissiveClear と同じ)。
	inline constexpr float kGBufferEmissiveClearColor[4]{ 0.0f, 0.0f, 0.0f, 1.0f };
	/** 同じ値の LinearColor(`UseColorTarget` の Clear_Store へ渡す。省略すると (0,0,0,0) でクリアされ AO = 0 になる)。 */
	[[nodiscard]] inline LinearColor GBufferEmissiveClearLinearColor() noexcept
	{
		return LinearColor{ kGBufferEmissiveClearColor[0], kGBufferEmissiveClearColor[1], kGBufferEmissiveClearColor[2],
			kGBufferEmissiveClearColor[3] };
	}

	/**
	* G-Buffer(4 枚 + 深度)の RenderGraph ハンドル束。AfterGBuffer 以降のパスが読む
	* (<see cref="RenderPipelineFrame"/>.gbuffer)。baseColor.a = シェーディングモデル。
	*/
	struct GBufferOutput final
	{
		RGTextureHandle baseColor{};
		RGTextureHandle normal{};
		RGTextureHandle rm{};
		RGTextureHandle depth{};
		RGTextureHandle emissive{}; // G-Buffer3(kGBufferEmissiveFormat)
	};
}
