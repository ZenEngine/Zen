#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Misc/EnumBitFlags.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/**
	* BloomSettings のうち **上書き(Override)できる項目**。1 列挙子 = 1 フィールド(名前を揃える)。
	* ここに無いフィールド(maxMipCount / karisAverage)は品質・方針の項目で、上書きの対象にしない。
	* ビット位置はプロセス内だけの値(保存しない)ので、並べ替え・追加は自由。
	*/
	enum class BloomOverrideFlags : uint32_t
	{
		None = 0,
		Strength = 1u << 0, // BloomSettings::strength
		Radius = 1u << 1,   // BloomSettings::radius
	};
	ZEN_IMPLEMENT_FLAG_OPERATORS(BloomOverrideFlags)

	/** Bloom の設定(しきい値なしの低強度合成が既定。Bloom.slang)。 */
	struct BloomSettings final
	{
		float strength{ 0.04f };   // 合成の混合率(lerp(scene, bloom, strength))
		float radius{ 0.85f };     // アップサンプル蓄積のオクターブ減衰
		uint32_t maxMipCount{ 6 }; // ピラミッドの最大段数(半解像度から)
		bool karisAverage{ true }; // 初段ダウンサンプルの火の粉抑制

		/**
		* overrideFlags(BloomOverrideFlags のビット和)に立っている項目だけ、dst を src へ alpha ぶん寄せる(0 = dst のまま / 1 = src)。
		* 立っていない項目と BloomOverrideFlags に無い項目は触らない。引数を素の uint32_t にしているのは、
		* 設定型ごとに enum が違っても呼び出し側(型を知らない合成ループ)が同じシグネチャで呼べるようにするため。
		*/
		ZNRENDERER_API static void BlendOverridden(BloomSettings& dst, const BloomSettings& src, uint32_t overrideFlags, float alpha) noexcept;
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

		/**
		* ピラミッド+合成を積み、bloom 合成済みのシーンカラー(新規テクスチャ)を返す。
		* 設定は呼び出しごとに受け取る(パスは設定を持たない = view ごとに違う値を並列に積める)。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneColor, const RenderView& view,
			const BloomSettings& settings);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _downsamplePipeline{};
		rhi::PipelineHandle _upsamplePipeline{};
		rhi::PipelineHandle _compositePipeline{};
	};
}
