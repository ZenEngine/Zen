#pragma once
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

	/** エディタ床グリッドの設定。間隔はワールド単位、色は tonemap 後 LDR の表示値 rgb + 強度(a)。 */
	struct GridSettings final
	{
		float minorSpacing{ 1.0f };    // 細線の間隔(m)
		float majorSpacing{ 10.0f };   // 太線の間隔(m)
		float minorLineWidth{ 1.0f };  // 細線の線幅(テクセル)
		float majorLineWidth{ 1.8f };  // 太線・軸線の線幅(テクセル。太くして 10m 階層を強調)
		float horizonFade{ 0.10f };    // 地平線フェード閾値(abs(rayDir.y) の smoothstep 0..this)。放射状ムラを避けるため距離フェードは使わない
		// 落ち着いたグレー。minor は控えめ・major を主線に。
		float minorColor[4]{ 0.5f, 0.5f, 0.52f, 0.35f };
		float majorColor[4]{ 0.7f, 0.7f, 0.72f, 0.85f };
		float axisColorX[4]{ 0.8f, 0.25f, 0.25f, 1.0f };  // ワールド X 軸 = 赤
		float axisColorZ[4]{ 0.25f, 0.45f, 0.85f, 1.0f }; // ワールド Z 軸 = 青
	};

	/**
	* Y=0 平面へ無限グリッドを解析描画するフルスクリーンパス(エディタ床グリッド)。
	* シーン深度(reverse-Z)を SRV で読んで深度テストし、HDR シーンカラーへ
	* プリマルチプライドアルファで合成する(Grid.slang)。ON/OFF は view 設定(RenderViewSettings.showGrid)。
	*/
	class GridPass final
	{
	public:
		GridPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~GridPass();

		GridPass(const GridPass&) = delete;
		GridPass& operator=(const GridPass&) = delete;

		[[nodiscard]] GridSettings& Settings() noexcept { return _settings; }
		[[nodiscard]] const GridSettings& Settings() const noexcept { return _settings; }

		/**
		* グリッドを graph へ積み、合成後の HDR シーンカラー(入力と同じハンドル)を返す。
		* sceneDepth は G-Buffer の reverse-Z 深度(ShaderResource)。view は b1 定数(viewProj/invViewProj)を供給する。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneColor,
			RGTextureHandle sceneDepth, RenderView& view);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		GridSettings _settings{};
	};
}
