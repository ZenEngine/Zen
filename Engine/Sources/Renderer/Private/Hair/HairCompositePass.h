#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/**
	* 髪の画素を前フレームへ戻す変換(速度の出力。Core.View の ScreenVelocityFromReprojection へ渡す 2 つの行列)。
	* 毛ごとの動き(シミュレーション)が入るまでは、インスタンスの剛体の動き + カメラの動き。
	*/
	struct HairMotion final
	{
		Matrix44f clipToCurClip{ Matrix44f::Identity };  // ジッタ入りの現クリップ → ジッタ無しの現クリップ
		Matrix44f clipToPrevClip{ Matrix44f::Identity }; // ジッタ入りの現クリップ → 前フレームのクリップ
	};
	[[nodiscard]] ZNRENDERER_API HairMotion MakeHairMotion(const RenderView& view, const Matrix44f& localToWorld,
		const Matrix44f& prevLocalToWorld);

	/**
	* 髪のラスタの出力をシーンへ移す(Passes/HairComposite.slang。Docs/Design/StrandHair.md §4.4 / §4.5)。
	* - 色: SceneColor = SceneColor × 透過率 + 髪の色(α 乗算済み)
	* - 深度: HairDepth のある画素だけ、SceneDepth(reverse-Z)へ書く
	* - 速度: HairDepth のある画素だけ、速度バッファ(R16G16F。UV 差分)へ書く
	*/
	class ZNRENDERER_API HairCompositePass final
	{
	public:
		HairCompositePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~HairCompositePass();
		HairCompositePass(const HairCompositePass&) = delete;
		HairCompositePass& operator=(const HairCompositePass&) = delete;

		[[nodiscard]] bool IsValid() const noexcept
		{
			return _colorPipeline.IsValid() && _depthPipeline.IsValid() && _velocityPipeline.IsValid();
		}

		void AddColor(RenderGraph& graph, RGTextureHandle hairColor, RGTextureHandle sceneColor);
		void AddDepth(RenderGraph& graph, const RenderView& view, RGTextureHandle hairDepth, RGTextureHandle sceneDepth);
		void AddVelocity(RenderGraph& graph, const RenderView& view, RGTextureHandle hairDepth, RGTextureHandle velocity,
			const HairMotion& motion);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _colorPipeline{};
		rhi::PipelineHandle _depthPipeline{};
		rhi::PipelineHandle _velocityPipeline{};
	};
}
