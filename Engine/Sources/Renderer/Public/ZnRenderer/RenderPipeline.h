#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <memory>

namespace zen
{
	class AutoExposurePass;
	class DirectionalLightFeature;
	class RenderGraph;
	class RenderScene;
	class RenderView;
	class ShaderLibrary;
	class DebugViewPass;
	class GridPass;
	class SkyAtmosphereFeature;
	class SSAOPass;
	class TonemapPass;

	/**
	* 1 view を描く**パス構成の実行者**(O3DE の RPI RenderPipeline 相当。現状は Deferred 固定:
	* G-Buffer 3 枚 + フルスクリーンライティング)。永続リソースはライティング PSO(DeferredLighting.slang)のみ。
	*
	* <see cref="Render"/> が「準備済みの view(定数 upload 済み)+ scene」を受けて RenderGraph へパス群を積み、
	* 最終 lit color を返す。view の準備(camera → RenderView・per-view 定数)は結線層(RenderViewport)の責務。
	*
	* ライト自体は所有しない: 権威データは World の LightComponent、GPU レコードは
	* PointLightFeature / DirectionalLightFeature が保持・upload し、ライティングパスが
	* それらの BufferSrv/LightCount を pull する。G-Buffer の生成は MeshFeature(geometry)が担う。
	*/
	class ZNRENDERER_API RenderPipeline final
	{
	public:
		RenderPipeline(rhi::Device& device, ShaderLibrary& shaders);
		~RenderPipeline();

		RenderPipeline(const RenderPipeline&) = delete;
		RenderPipeline& operator=(const RenderPipeline&) = delete;

		/**
		* view 1 枚ぶんのパス群(G-Buffer → ライティング)を graph へ積み、最終 lit color を返す。
		* `view` はサイズ・viewProj・per-view 定数(ViewConstants)が設定済みであること。
		* `scene` が null なら空のシーンを描く(クリアのみ)。
		*/
		[[nodiscard]] RGTextureHandle Render(RenderGraph& graph, const RenderScene* scene, RenderView& view);

		[[nodiscard]] rhi::PipelineHandle LightingPipeline() const { return _pipeline; }

		/** SSAO(XeGTAO)パス。設定変更は Ssao().Settings() 経由(Renderer/Private/SSAOPass.h)。 */
		[[nodiscard]] SSAOPass& Ssao() noexcept { return *_ssaoPass; }
		[[nodiscard]] const SSAOPass& Ssao() const noexcept { return *_ssaoPass; }

		/** トーンマップ(GT + sRGB OETF)パス。露出変更は Tonemap().Settings() 経由(Renderer/Private/TonemapPass.h)。 */
		[[nodiscard]] TonemapPass& Tonemap() noexcept { return *_tonemapPass; }
		[[nodiscard]] const TonemapPass& Tonemap() const noexcept { return *_tonemapPass; }

		/** 自動露出(ヒストグラム + EV100)パス。r.AutoExposure で有効/無効(Renderer/Private/AutoExposurePass.h)。 */
		[[nodiscard]] AutoExposurePass& AutoExposure() noexcept { return *_autoExposurePass; }
		[[nodiscard]] const AutoExposurePass& AutoExposure() const noexcept { return *_autoExposurePass; }

	private:
		/**
		* 大気散乱のパス群(LUT 生成 CS ×4 → フルスクリーン合成)を graph へ積む。
		* LUT はトランジェント(毎フレーム再生成)。合成は sceneColor への premultiplied alpha ブレンド。
		* directionalLights は太陽方向の連動用(null 可。useDirectionalLightAsSun 時に先頭ライトを使う)。
		* 返り値はスカイ合成後の color ハンドル。
		*/
		[[nodiscard]] RGTextureHandle AddSkyAtmospherePasses(RenderGraph& graph, const SkyAtmosphereFeature& sky,
			const DirectionalLightFeature* directionalLights, RenderView& view,
			RGTextureHandle sceneDepth, RGTextureHandle sceneColor);

		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		std::unique_ptr<SSAOPass> _ssaoPass;
		std::unique_ptr<AutoExposurePass> _autoExposurePass; // 自動露出(r.AutoExposure で切り替え)
		std::unique_ptr<TonemapPass> _tonemapPass;
		std::unique_ptr<DebugViewPass> _debugViewPass; // バッファ可視化(r.DebugView で切り替え)
		std::unique_ptr<GridPass> _gridPass;           // エディタ床グリッド(r.Grid で切り替え)
	};
}
