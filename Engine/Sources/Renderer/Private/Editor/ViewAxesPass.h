#pragma once
#include <ZnRenderer/Pipeline/LdrOutput.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/**
	* ビューポート右上のワールド座標軸ナビ表示。カメラ基底へ回した ±X/±Y/±Z の 6 方向を奥行き順に
	* 並べ、軸線+円+X/Y/Z の文字として CPU テッセレート(スクリーン px → NDC 直書き)し、
	* フレームリングの transient バッファ → 1 draw(ViewAxes.slang)で tonemap 後の LDR の
	* 最前面へ合成する。ON/OFF の真実は view 設定(RenderViewSettings.showViewAxes)。
	*/
	class ViewAxesPass final
	{
	public:
		ViewAxesPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~ViewAxesPass();

		ViewAxesPass(const ViewAxesPass&) = delete;
		ViewAxesPass& operator=(const ViewAxesPass&) = delete;

		/** 軸ナビの描画パスを積み、合成後の LDR カラー(入力と同じハンドル)を返す。 */
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle ldrColor, RenderView& view);

	private:
		rhi::Device& _device;
		LdrPipelines _pipeline{}; // 描く先(FinalColor)の形式で選ぶ
	};
}
