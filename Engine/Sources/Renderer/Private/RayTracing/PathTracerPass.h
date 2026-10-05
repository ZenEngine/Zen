#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class DirectionalLightFeature;
	class MaterialSystem;
	class PointLightFeature;
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;
	class SpotLightFeature;

	/** パストレーサへの入力(RT シーン + ライト + マテリアル + 空)。SRV はフレーム内で安定な値。 */
	struct PathTracerInputs final
	{
		uint32_t tlasSrv{ 0xFFFFFFFFu };
		uint32_t shadeTableSrv{ 0xFFFFFFFFu };
		uint32_t shadeTableOffset{ 0 };
		uint32_t skyCubeSrv{ 0xFFFFFFFFu };                     // スカイ放射輝度キューブ(無効=空は黒)
		const MaterialSystem* materials{ nullptr };             // BufferSrvIndex は record 時に pull(再生成対策)
		const DirectionalLightFeature* directionalLights{ nullptr };
		const PointLightFeature* pointLights{ nullptr };
		const SpotLightFeature* spotLights{ nullptr };
		uint32_t subsurfaceProfileSrv{ 0xFFFFFFFFu };           // 肌のプロファイルの表(無効 = 肌も拡散面として描く)
	};

	/** パストレーサの設定(CVar 由来。RenderPipeline が毎フレーム充填)。 */
	struct PathTracerSettings final
	{
		uint32_t maxBounces{ 4 };    // 最大バウンス数(1 = 直接光のみ)
		float radianceClamp{ 0.0f }; // パス放射輝度の上限(0 = クランプなし=完全無バイアス)
		uint32_t subsurfaceMaxSteps{ 128 }; // 肌のランダムウォークの散乱回数の上限(0 = 無効 = 肌も拡散面として描く)
	};

	/**
	* リファレンス・パストレーサ(PathTracer.slang の CS)。DXR インライン RayQuery で 1 ピクセル
	* 1 パス/フレームを描き、per-view の蓄積テクスチャ(RGBA32F)へ逐次平均で収束させる。
	* カメラ(unjittered viewProj)の変化・リサイズで蓄積を自動リセットする。
	* 出力(蓄積 cur)は HDR 放射輝度で、そのままシーンカラーとして AutoExposure/Tonemap が消費する
	* (露出・トーンマップをラスタと共有=参照比較が成立する)。
	*/
	class PathTracerPass final
	{
	public:
		PathTracerPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~PathTracerPass();

		PathTracerPass(const PathTracerPass&) = delete;
		PathTracerPass& operator=(const PathTracerPass&) = delete;

		/** DXR 対応デバイスで PSO を構築できたか(false なら呼び出し側はパスをスキップ)。 */
		[[nodiscard]] bool IsSupported() const noexcept { return _pipeline.IsValid(); }

		/** 1 サンプルぶんのトレース+蓄積を積み、蓄積結果(新しいシーンカラー)を返す。設定は呼び出しごとに受け取る。 */
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, const PathTracerInputs& inputs, RenderView& view,
			const PathTracerSettings& settings);

	private:
		/** 蓄積状態(単一。パイプライン = 1 viewport 専属)。 */
		struct ViewState final
		{
			explicit ViewState(rhi::Device& device)
				: accumulation{ device, u8"PathTracerAccum" }
			{
			}
			HistoryTexture accumulation;
			Matrix44f lastViewProj{ Matrix44f::Identity };
			uint32_t sampleCount{ 0 }; // 蓄積済みサンプル数
			bool hasLast{ false };
		};

		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		ViewState _viewState;
	};
}
