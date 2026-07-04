#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class ShaderLibrary;

	/** バッファ可視化モード。シェーダ側 DebugView.slang の kDebugView* と値を一致させること。 */
	enum class DebugViewMode : int32_t
	{
		None = 0,
		Albedo,
		Normal,
		Roughness,
		Metallic,
		Depth,
		Ssao,
		SceneColorHdr,

		Count
	};

	/** DebugViewPass::AddPass へ渡す可視化対象のハンドル束(RenderPipeline がその場で詰める)。 */
	struct DebugViewInputs final
	{
		RGTextureHandle albedo{};        // G-Buffer0
		RGTextureHandle normal{};        // G-Buffer1(oct 法線)
		RGTextureHandle rm{};            // G-Buffer2(roughness/metallic)
		RGTextureHandle depth{};         // 深度(reverse-Z)
		RGTextureHandle ssao{};          // SSAO AO term(R8_Uint)
		RGTextureHandle sceneColorHdr{}; // HDR シーンカラー
	};

	/**
	* バッファ可視化(デバッグビュー)のフルスクリーンパス。コンソール変数 `r.DebugView`(RenderPipeline が
	* 毎フレーム読む)で切り替え、選択バッファを表示用 LDR へ変換して返す。
	* 可視化中は最終出力へ寄与しないパス(ライティング/スカイ/トーンマップ等)が RenderGraph の
	* 参照カウントカリングで自動的に消えるため、専用の分岐は不要。
	*/
	class DebugViewPass final
	{
	public:
		DebugViewPass(rhi::Device& device, ShaderLibrary& shaders);
		~DebugViewPass();

		DebugViewPass(const DebugViewPass&) = delete;
		DebugViewPass& operator=(const DebugViewPass&) = delete;

		/** 可視化パスを graph へ積み、LDR 出力(B8G8R8A8)のハンドルを返す。mode は None/Count 以外であること。 */
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, const DebugViewInputs& inputs,
			uint32_t width, uint32_t height, DebugViewMode mode, float exposure, float nearPlane);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
	};
}
