#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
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
	* アップスケーラ SDK(XeSS/FSR 等)向けの**密な**モーションベクタ(Passes/UpscalerVelocity.slang)。
	* エンジンの velocity(UV 空間・動的メッシュのみ・静的画素は 0)を、SDK の低解像度 MV 規約
	* 「全画素・内部解像度ピクセル単位・現在 → 前フレーム(prev = cur + mv)・ジッタを含まない」へ変換する。
	* 静的画素は深度 + prevViewProj のカメラ再投影(TAA resolve の静的経路と同じ式)、空は無限遠として方向だけ再投影する。
	* 出力 RG16F(内部解像度)。膨張(closest-depth dilation)は SDK 側の仕事なので行わない。
	* プラグイン(別モジュール)が使うので公開ヘッダ。
	*/
	class ZNRENDERER_API UpscalerVelocityPass final
	{
	public:
		UpscalerVelocityPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~UpscalerVelocityPass();

		UpscalerVelocityPass(const UpscalerVelocityPass&) = delete;
		UpscalerVelocityPass& operator=(const UpscalerVelocityPass&) = delete;

		/** velocity(エンジン規約)+ 深度 → 密なピクセル単位 MV(RG16F)。view の per-view 定数(b1)を使う。 */
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle velocity, RGTextureHandle sceneDepth,
			const RenderView& view);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
	};
}
