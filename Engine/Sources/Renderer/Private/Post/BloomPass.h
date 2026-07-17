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

	/** Bloom の設定(しきい値なしの低強度合成が既定。Bloom.slang)。 */
	struct BloomSettings final
	{
		float strength{ 0.04f };   // 合成の混合率(lerp(scene, bloom, strength))
		float radius{ 0.85f };     // アップサンプル蓄積のオクターブ減衰
		uint32_t maxMipCount{ 6 }; // ピラミッドの最大段数(半解像度から)
		bool karisAverage{ true }; // 初段ダウンサンプルの火の粉抑制
	};

	/**
	* Bloom(Jimenez 2014 系: 13 タップダウンサンプル + テントアップサンプル + しきい値なし合成)。
	* HDR シーンカラー(TAA 後)から半解像度ピラミッドを作り、合成後のシーンカラーを返す。
	* ピラミッドの各段はミップ毎に独立した transient テクスチャ(RenderGraph の
	* whole-resource バリア追跡と整合させるため。同一テクスチャの mip 間 read/write を避ける)。
	*/
	class BloomPass final
	{
	public:
		BloomPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~BloomPass();

		BloomPass(const BloomPass&) = delete;
		BloomPass& operator=(const BloomPass&) = delete;

		[[nodiscard]] BloomSettings& Settings() noexcept { return _settings; }

		/** ピラミッド+合成を積み、bloom 合成済みのシーンカラー(新規テクスチャ)を返す。 */
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneColor, const RenderView& view);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _downsamplePipeline{};
		rhi::PipelineHandle _upsamplePipeline{};
		rhi::PipelineHandle _compositePipeline{};
		BloomSettings _settings{};
	};
}
