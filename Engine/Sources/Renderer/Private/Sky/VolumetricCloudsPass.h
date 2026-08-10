#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class DirectionalLightFeature;
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;
	struct SkyAtmosphereParams;

	/** 雲の見た目パラメータ(CPU 側定数。将来 component 化する)。 */
	struct VolumetricCloudsSettings final
	{
		float cloudBottomKm{ 1.5f };     // 雲層の下端(地表からの高度 km。雲底は平ら)
		float cloudTopKm{ 5.0f };        // 雲頂の上限(NDF の高さ変化がここまで持ち上げる)
		float coverage{ 0.65f };         // 雲量バイアス [0,1](自動チューニングで決定)
		float cloudType{ 0.5f };         // 0=層雲(wispy)寄り 1=積雲(billowy)寄り
		float noiseScale{ 0.18f };       // ノイズ合成の周波数(1/km ≈ 5.6km タイル。freq4 チャンネルで ~1.4km 形状)
		float msDepthPower{ 0.5f };      // 多重散乱の深さ項 pow(attenuated_light, p)。大きいほど陰影のコントラストが立つ
		float msHeightPower{ 0.35f };    // 多重散乱の高さ項 pow(height_fraction, p)
		float extinction{ 85.0f };       // 消散係数の最大値(1/km)
		float ambientStrength{ 1.0f };   // 環境光の倍率(1=空 SH の実放射照度そのまま。SH 無し時は太陽比 0.16 へ内部フォールバック)
		float phasePrimaryG{ 0.7f };     // 一次散乱 HG g(強い前方=銀縁)
		float phaseSecondaryG{ 0.2f };   // 二次(多重)散乱 HG g(広い)
		float maxMarchKm{ 40.0f };       // マーチ距離上限
		uint32_t stepCount{ 128 };       // ビューレイの最大反復数
		float temporalBlend{ 0.9f };     // 時間蓄積の履歴混合率(縞/ノイズを消す。カメラカットで自動リセット)
	};

	/**
	* ボリューメトリック雲(Nubis2 "NUBIS EVOLVED" / Nubis3 の Skies / Vertical Profile Model 準拠)。
	* - 密度: dimensional_profile(NDF × Vertical Profile)で noise_composite(wispy/billowy)を持ち上げる
	* - ライティング: Direct(T×HG1 + ms_volume×HG2) + Ambient(pow(1-dp, 0.5))
	* ノイズ合成 128^3(MIP 付き)と NDF 512^2 は永続テクスチャへ初回のみ焼き、以後は安定 bindless SRV で
	* 読む(SkyLightFeature と同じ bake-once。焼いた翌フレームからサンプル可能)。
	* 描画はスカイ空間(惑星中心・Z-up・km)・premultiplied alpha 合成で、スカイの後に乗せる。
	* 段階3 で HistoryTexture による 16 フレーム時間償却(資料の temporal upscaling)へ拡張する。
	*/
	class VolumetricCloudsPass final
	{
	public:
		static constexpr uint32_t kNoiseResolution{ 128 };
		static constexpr uint32_t kNoiseMipCount{ 5 }; // 128 → 8(距離 MIP サンプル用)
		static constexpr uint32_t kWeatherMapResolution{ 512 };

		VolumetricCloudsPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~VolumetricCloudsPass();

		VolumetricCloudsPass(const VolumetricCloudsPass&) = delete;
		VolumetricCloudsPass& operator=(const VolumetricCloudsPass&) = delete;

		[[nodiscard]] VolumetricCloudsSettings& Settings() noexcept { return _settings; }
		[[nodiscard]] const VolumetricCloudsSettings& Settings() const noexcept { return _settings; }

		/**
		* ノイズベイク(初回のみ)+ 雲レイマーチを graph へ積み、合成後の color を返す。
		* skyParams はスカイ空間の単位系(kilometersPerWorldUnit/bottomRadiusKm)と太陽の共有元
		* (SkyAtmosphere 非アクティブ時は既定値でよい)。
		*/
		/**
		* debugMode: 0=通常 2=dimensional profile 3=noise composite 4=density(白黒可視化)。
		* skyIrradianceShSrv: 空の放射照度 SH9(raw SRV)。雲の環境光色(天頂の空色)に使う。無効=太陽色フォールバック。
		* skyTransmittanceLut: 大気透過率 LUT(SkyAtmosphere パスが同一グラフで生成)。太陽色の
		* 大気減衰(夕焼けの赤)に使う。無効ハンドル = 透過率 1(スカイ非アクティブ時)。
		*/
		[[nodiscard]] RGTextureHandle AddPasses(RenderGraph& graph, const SkyAtmosphereParams& skyParams,
			const DirectionalLightFeature* directionalLights, RenderView& view,
			RGTextureHandle sceneDepth, RGTextureHandle sceneColor, uint32_t debugMode,
			uint32_t skyIrradianceShSrv, RGTextureHandle skyTransmittanceLut, HistoryTexture& viewHistory);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _noisePipeline{};
		rhi::PipelineHandle _weatherMapPipeline{};
		rhi::PipelineHandle _rayMarchingPipeline{};      // MRT2(散乱+距離)・ブレンドなし
		rhi::PipelineHandle _temporalResolvePipeline{};  // 時間蓄積 CS
		rhi::PipelineHandle _compositePipeline{};        // 蓄積結果 → シーンカラー(premult blend)

		// 永続テクスチャ(初回に一度だけ焼く)。SRV は安定 bindless index をキャッシュする。
		rhi::TextureHandle _noiseComposite{}; // 128^3 RGBA8(R/G=wispy 低/高, B/A=billowy 低/高)+ MIP
		rhi::TextureHandle _weatherMap{};     // 512^2 RGBA8 NDF(coverage/bottomType/topType/高さ変化)
		uint32_t _noiseCompositeSrv{ 0 };
		uint32_t _weatherMapSrv{ 0 };

		bool _noiseBaked{ false };       // ベイクパスを積んだか
		bool _readyForSampling{ false }; // ベイク翌フレームから true(終端 SRV 遷移がグラフ末尾のため)

		VolumetricCloudsSettings _settings{};
	};
}
