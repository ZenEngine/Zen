#pragma once
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h> // DeclareTranslucentLightingReads(テンプレート)が graph.CreateSRV を使う = 完全型が要る(unity の並び順に依存しない)
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Color.h> // LinearColor(分離半透明の層のクリア値)
#include "../Pipeline/PipelineCommon.h"        // ShadowOutput / LocalShadowOutput / ShadowLightingParams
#include "../Lighting/ClusteredLightCulling.h" // ClusteredLightGrid
#include "../Sky/VolumetricCloudsPass.h"       // CloudShadowMapOutput

namespace zen
{
	class RenderGraph;
	class RenderGraphRegistry;
	class RenderView;
	class PointLightFeature;
	class SpotLightFeature;
	class DirectionalLightFeature;

	/**
	* 半透明パスがライティングを受ける粒(EffectSystem.md §3-2 Renderer.Lit)へ渡す照明資源(遅延ライティング / 水 / 霧と同じ)。
	* 無いもの(プレビュー等)は無効 index のまま = シェーダ側はその項を落とす。
	*/
	struct TranslucentLightingInputs final
	{
		ShadowOutput sun{};
		LocalShadowOutput local{};
		FarShadowOutput farShadow{};          // 遠景影(地形カスケード。DistantShadows.md)。半透明も不透明と同じく受ける
		CloudShadowMapOutput cloudShadow{};
		HairShadowOutput hairShadow{}; // 髪の太陽の影(valid = false ならタイル数 0)
		ClusteredLightGrid clusterGrid{};
		const PointLightFeature* pointLights{ nullptr };
		const SpotLightFeature* spotLights{ nullptr };
		const DirectionalLightFeature* directionalLights{ nullptr };
		uint32_t skyIrradianceShSrv{ rhi::InvalidBindlessIndex };
		Vector3f sunTransmittance{ 1.0f, 1.0f, 1.0f };
		ShadowLightingParams shadowParams{};
		// 環境光(遅延ライティングと同じ資源。半透明メッシュの ForwardSurfaceRadiance が読む。LitTranslucency.md §2.5)。
		uint32_t prefilteredEnvSrv{ rhi::InvalidBindlessIndex }; // 空のプリフィルタキューブ
		uint32_t envBrdfLutSrv{ rhi::InvalidBindlessIndex };     // split-sum LUT
		uint32_t reflectionProbeBufferSrv{ rhi::InvalidBindlessIndex };
		uint32_t reflectionProbeCount{ 0 };
		ProbeVolumeLightingParams probeVolume{};                  // GI プローブボリューム(無効 = 未ベイク)
	};

	/** パスが宣言した照明資源の読み(RenderGraph の Read。半透明パスとエフェクトの粒ごとの照明が同じ形で持つ)。 */
	struct TranslucentLightingReads final
	{
		RGTextureSRV shadowMaps[ShadowOutput::kCascadeCount]{};
		RGBufferReadAccess shadowFit{};
		RGTextureSRV farShadowMap{};
		RGTextureSRV spotShadowMaps[LocalShadowOutput::kMaxShadowedSpots]{};
		RGTextureSRV pointShadowMaps[LocalShadowOutput::kPointFaces]{};
		RGTextureSRV cloudShadow{};
		RGTextureSRV hairShadowDepth{};
		RGTextureSRV hairShadowLayers{};
		RGBufferReadAccess clusterLightCount{};
		RGBufferReadAccess clusterLightIndices{};
		RGBufferReadAccess clusterProbeCount{};   // 反射プローブのクラスタ割り当て(probesValid 時のみ)
		RGBufferReadAccess clusterProbeIndices{};
	};

	/** 照明資源の Read を宣言する(ラスタ / コンピュートのどちらの builder でも)。 */
	template <typename Builder>
	void DeclareTranslucentLightingReads(Builder& builder, RenderGraph& graph, const TranslucentLightingInputs& lighting,
		const rhi::PipelineAccess access, TranslucentLightingReads& reads)
	{
		for (uint32_t i{ 0 }; i < lighting.sun.count; ++i)
		{
			reads.shadowMaps[i] = builder.Read(graph.CreateSRV(lighting.sun.maps[i]), access);
		}
		if (lighting.sun.fitBuffer.IsValid())
		{
			reads.shadowFit = builder.Read(lighting.sun.fitBuffer, access);
		}
		if (lighting.farShadow.valid) // 遠景影(地形カスケード)
		{
			reads.farShadowMap = builder.Read(graph.CreateSRV(lighting.farShadow.map), access);
		}
		for (uint32_t i{ 0 }; i < lighting.local.spotCount; ++i)
		{
			reads.spotShadowMaps[i] = builder.Read(graph.CreateSRV(lighting.local.spotMaps[i]), access);
		}
		if (lighting.local.pointEnabled)
		{
			for (uint32_t i{ 0 }; i < LocalShadowOutput::kPointFaces; ++i)
			{
				reads.pointShadowMaps[i] = builder.Read(graph.CreateSRV(lighting.local.pointMaps[i]), access);
			}
		}
		if (lighting.cloudShadow.valid)
		{
			reads.cloudShadow = builder.Read(graph.CreateSRV(lighting.cloudShadow.map), access);
		}
		if (lighting.hairShadow.valid)
		{
			reads.hairShadowDepth = builder.Read(graph.CreateSRV(lighting.hairShadow.depthAtlas), access);
			reads.hairShadowLayers = builder.Read(graph.CreateSRV(lighting.hairShadow.layersAtlas), access);
		}
		if (lighting.clusterGrid.valid)
		{
			reads.clusterLightCount = builder.Read(lighting.clusterGrid.lightCountBuffer, access);
			reads.clusterLightIndices = builder.Read(lighting.clusterGrid.lightIndicesBuffer, access);
			if (lighting.clusterGrid.probesValid)
			{
				reads.clusterProbeCount = builder.Read(lighting.clusterGrid.probeCountBuffer, access);
				reads.clusterProbeIndices = builder.Read(lighting.clusterGrid.probeIndicesBuffer, access);
			}
		}
	}

	/** 遅延ライティングの定数ミラーを照明資源から充填する(実行時。registry で Read を SRV index に解決)。 */
	void FillTranslucentLightingConstants(generated::targets::windows_dx12::gLightingConstantsCB& light,
		const TranslucentLightingInputs& lighting, const TranslucentLightingReads& reads, const RenderGraphRegistry& registry);

	struct RenderFrame;

	/** frame の共通の値から照明資源を集める(AddTranslucency / AddEffectSimulation / HairRenderer。無いものは無効のまま)。 */
	[[nodiscard]] TranslucentLightingInputs GatherTranslucentLightingInputs(const RenderFrame& ctx);

	/**
	* HDR シーンカラー(SceneColorHdr)のフォーマット単一定義。RenderPipeline のターゲット生成と
	* 半透明 forward PSO(MaterialShaderCache)が共有する(ターゲット/PSO の不一致防止)。
	*/
	inline constexpr rhi::TextureFormat kSceneColorHdrFormat{ rhi::TextureFormat::R16G16B16A16_Float };

	/**
	* 半透明 forward パス(TranslucencyPass.md)。スカイ/雲の**後**・TAA の**前**の HDR 段で、
	* Translucent リスト(遠→手前ソート済み。PSO/b1 は packet が運ぶ = GBuffer リストと同じ規約)を
	* SceneColorHdr へ合成する。深度は read-only(テストのみ・書き込み無し)。
	* パスは提出元(メッシュ/VFX)を知らない: 責務はターゲット結線と実行だけ。
	*/
	class TranslucentPass final
	{
	public:
		explicit TranslucentPass(rhi::Device& device) : _device{ device } {}

		TranslucentPass(const TranslucentPass&) = delete;
		TranslucentPass& operator=(const TranslucentPass&) = delete;

		/**
		* 半透明合成を graph へ積み、合成後の SceneColor ハンドルを返す。`packets` は Translucent
		* リスト(graph フレームメモリ上・ソート済み)。空なら何もしない(sceneColor をそのまま返す)。
		* oceanCopyColor/Depth = 海洋 forward の不透明シーンコピー(有効なら PS 読みを宣言 =
		* コピー CS → このパスの遷移がグラフ内で張られる。packet 側は bindless の安定 SRV で読む)。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneColor,
			RGTextureHandle sceneDepth, RenderView& view, Span<const DrawPacket> packets, const TranslucentLightingInputs& lighting,
			RGTextureHandle oceanCopyColor = {}, RGTextureHandle oceanCopyDepth = {});

		/**
		* 分離半透明の層(TranslucencyPass.md §10): TranslucentAfterDof リストを SceneColorHdr と同じ形式の新しい層
		* (rgb = premultiplied 色・クリア 0 / a = 透過率・クリア 1)へ描いて返す。深度は AddPass と同じ read-only。
		* PostProcess が DOF / モーションブラーの後・Bloom の前に scene × a + rgb で重ねる(SeparateTranslucencyCompositePass)。
		* `packets` が空なら無効ハンドル(層を作らない)。
		*/
		[[nodiscard]] RGTextureHandle AddSeparateLayerPass(RenderGraph& graph, RGTextureHandle sceneDepth, RenderView& view,
			Span<const DrawPacket> packets, const TranslucentLightingInputs& lighting);

	private:
		/** 両パスの共通部(ターゲットと Load / Clear の違いだけ)。 */
		[[nodiscard]] RGTextureHandle AddDrawPass(RenderGraph& graph, const char8_t* passName, RGTextureHandle target,
			rhi::RenderTargetAction targetAction, const LinearColor& clearColor, RGTextureHandle sceneDepth, RenderView& view,
			Span<const DrawPacket> packets, const TranslucentLightingInputs& lighting,
			RGTextureHandle oceanCopyColor, RGTextureHandle oceanCopyDepth);

		rhi::Device& _device; // パス定数(b2)の upload
	};
}
