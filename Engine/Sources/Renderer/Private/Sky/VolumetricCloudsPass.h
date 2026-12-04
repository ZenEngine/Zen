#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRenderer/VolumetricCloudsFeature.h> // CloudWeatherState / VolumetricCloudsSettings / VolumetricCloudsParams
#include <ZnShaders/VolumetricClouds/CloudRayMarching.PsCloudRayMarching.g.h> // 太陽密度グリッドのスナップショット定数
#include <cstdint>

namespace zen
{
	class DirectionalLightFeature;
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;
	struct SkyAtmosphereParams;

	/** 雲影マップ(AddShadowMapPass の成果。ライティングが太陽光へ乗算する)。valid=false は雲影なし。 */
	struct CloudShadowMapOutput final
	{
		RGTextureHandle map{};
		Vector3f centerWs{};
		Vector3f axisU{};
		Vector3f axisV{};
		float extentWs{ 0.0f };
		bool valid{ false };
	};


	/**
	* ボリューメトリック雲 "Skies"(Nubis Evolved 2022 + Nubis³ 2023 準拠)。
	* 起動時にノイズ(128^3 Alligator/Curly-Alligator)・Vertical Profile LUT・cirrus テクスチャを焼き、
	* NDF(16km)は生成器 CS で毎フレーム作る(Influence NDF を外部から重ねられる)。
	*/
	class VolumetricCloudsPass final
	{
	public:
		static constexpr uint32_t kBaseNoiseResolution{ 128 };
		static constexpr uint32_t kBaseNoiseMipCount{ 5 };
		// 前作(Horizon Zero Dawn)の密度の式だけが読む高周波の 3D ノイズ(2015 p34: 32^3)。r.VolumetricClouds.DensityModel 1 用。
		static constexpr uint32_t kDetailNoiseResolution{ 32 };
		static constexpr uint32_t kDetailNoiseMipCount{ 3 };
		static constexpr uint32_t kVpLutResolution{ 128 };
		static constexpr uint32_t kCirrusResolution{ 512 };
		static constexpr uint32_t kNdfResolution{ 512 };
		static constexpr uint32_t kNdfMipCount{ 6 };   // 512 → 16(31m → 1km テクセル。地平線帯の 0.3km ステップを平均側で読む)
		static constexpr uint32_t kSunGridResolutionXY{ 128 }; // 2023 p124 は 256(4km マップ)。Skies は 24km なので 128(190m ボクセル)で十分
		static constexpr uint32_t kSunGridResolutionZ{ 32 };

		VolumetricCloudsPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~VolumetricCloudsPass();

		VolumetricCloudsPass(const VolumetricCloudsPass&) = delete;
		VolumetricCloudsPass& operator=(const VolumetricCloudsPass&) = delete;

		/** シーンから適用済みの設定(書き手は ApplySceneParams だけ。外からは読み取りのみ)。 */
		[[nodiscard]] const VolumetricCloudsSettings& Settings() const noexcept { return _settings; }

		[[nodiscard]] const CloudWeatherState& WeatherState() const noexcept { return _weather; }
		/** 天候状態を blendSeconds かけて target へ lerp する(0 = 即時)。 */
		void SetWeatherState(const CloudWeatherState& target, float blendSeconds) noexcept;

		/**
		* シーンの VolumetricCloudsFeature(= VolumetricCloudComponent)のパラメータを取り込む。
		* revision が前回と同じなら何もしない(毎フレーム呼んでよい)。見た目設定は即時、天候状態は
		* params.weatherBlendSeconds かけて遷移する(初回は即時)。r.cloud.* の CVar はこの上に上書きされる。
		*/
		void ApplySceneParams(const VolumetricCloudsParams& params, uint32_t revision) noexcept;

		/**
		* Influence NDF(2022 p74-76): 外部テクスチャ 2 枚(A=coverage,bottomType,topType,minHeight01 /
		* B=maxHeight01,cirrusCoverage,cirrusType,mask)の SRV。InvalidBindlessIndex で無効。
		*/
		void SetInfluenceNdf(uint32_t srvA, uint32_t srvB, float strength) noexcept
		{
			_influenceASrv = srvA;
			_influenceBSrv = srvB;
			_influenceStrength = strength;
		}

		/** 低周波の 3D ノイズを外部のテクスチャで置き換える(0xFFFFFFFF = 焼いたノイズ)。VolumetricCloudsFeature::SetBaseNoiseOverride から来る。 */
		void SetBaseNoiseOverride(uint32_t srv) noexcept
		{
			if (srv != _baseNoiseOverrideSrv)
			{
				// 太陽の密度グリッドは周回の開始時に取った定数(ノイズの SRV 番号を含む)で残りのスライスを作る。
				// 途中でノイズを替えたら周回をやり直す(古いノイズのスライスが混ざる / 外した SRV を次のフレームも読むのを防ぐ)。
				_baseNoiseOverrideSrv = srv;
				_sunGridRestartPending = true;
			}
		}

		[[nodiscard]] CloudShadowMapOutput AddShadowMapPass(RenderGraph& graph, const SkyAtmosphereParams& skyParams,
			const DirectionalLightFeature* directionalLights, RenderView& view);

		[[nodiscard]] RGTextureHandle AddPasses(RenderGraph& graph, const SkyAtmosphereParams& skyParams,
			const DirectionalLightFeature* directionalLights, RenderView& view,
			RGTextureHandle sceneDepth, RGTextureHandle sceneColor, uint32_t debugMode,
			uint32_t skyIrradianceShSrv, RGTextureHandle skyTransmittanceLut,
			RGTextureHandle skyAerialPerspectiveLut, HistoryTexture& viewHistory, HistoryTexture& viewDistanceHistory);

	private:
		struct FrameConstants;
		void BuildFrameConstants(const SkyAtmosphereParams& skyParams, const DirectionalLightFeature* directionalLights,
			RenderView& view, FrameConstants& out);
		void AdvanceWeather(float dtSeconds) noexcept;
		bool RefreshNoiseSet();               // CVar のノイズセット変更を検出(再ベイク要求)。true = サンプル可
		void AddNdfGeneratePass(RenderGraph& graph, const FrameConstants& fc, uint32_t target);
		void AddNdfMipPasses(RenderGraph& graph, uint32_t target); // 生成直後に mip 1.. を 2x2 箱で作る
		/** 太陽グリッドの周回をやり直すべきか(太陽 2°/層/カメラ離脱/設定 revision)。EnsureNdf が 1 フレーム 1 回評価する。 */
		[[nodiscard]] bool ShouldRestartSunGrid(const FrameConstants& fc) const noexcept;
		void EnsureNdf(RenderGraph& graph, const FrameConstants& fc, RenderView& view);
		void AddSunGridPass(RenderGraph& graph, FrameConstants& fc, RenderView& view, RGTextureHandle& outReadGrid);

		rhi::Device& _device;
		uint32_t _appliedSceneRevision{ 0 }; // ApplySceneParams が最後に取り込んだ feature の revision(0 = 未取り込み)
		rhi::PipelineHandle _bakeBasePipeline{};
		rhi::PipelineHandle _bakeVpLutPipeline{};
		rhi::PipelineHandle _bakeCirrusPipeline{};
		rhi::PipelineHandle _ndfGeneratePipeline{};
		rhi::PipelineHandle _ndfDownsamplePipeline{};
		rhi::PipelineHandle _shadowMapPipeline{};
		rhi::PipelineHandle _sunGridPipeline{};
		rhi::PipelineHandle _rayMarchingPipeline{};
		rhi::PipelineHandle _temporalResolvePipeline{};
		rhi::PipelineHandle _compositePipeline{};

		rhi::TextureHandle _baseNoise{};
		rhi::TextureHandle _detailNoise{}; // 前作の密度の式用(kDetailNoiseResolution)
		rhi::TextureHandle _vpLut{};
		rhi::TextureHandle _cirrusTex{};
		// NDF はダブルバッファ: 太陽グリッドは 32 スライスを複数フレームで焼くので、周回開始時の NDF(_ndfLatest)で
		// 焼き、完成した周回と同じ世代をメイン/影が読む(_ndfRead)。片方だけだと完成グリッドが常に 1 世代古い NDF 由来になる。
		rhi::TextureHandle _ndfA[2]{};
		rhi::TextureHandle _ndfB[2]{};
		rhi::TextureHandle _sunGrid[2]{};        // 太陽/天頂密度グリッド(ダブルバッファ。書き込み中と読み出し用)
		uint32_t _sunGridSrv[2]{ 0, 0 };
		bool _sunGridImported[2]{ false, false };
		uint32_t _sunGridWriteIndex{ 0 };
		uint32_t _sunGridSliceCursor{ 0 };
		bool _sunGridReadValid{ false };
		generated::targets::windows_dx12::VolumetricCloudsConstants _sunGridSnapshot[2]{}; // 周回開始時の定数(全スライスで同一)
		/** カメラカット検出(履歴の無効化)。view state(HistoryTexture)ごとに前フレームのカメラを覚える。 */
		struct PrevCamera final
		{
			const void* key{ nullptr };
			Vector3f positionWs{};
			Vector3f forwardWs{};
			float projScaleY{ 0.0f }; // 射影行列の y スケール(= 1/tan(fov/2))。FOV 変更のカット検出
			bool valid{ false };
		};
		PrevCamera _prevCameras[8]{};
		bool _sunGridRestartPending{ false };    // 設定(feature revision)変更 → グリッド周回をやり直す
		bool _historyInvalidatePending{ false }; // 同 → 雲の色/距離履歴を捨てる(全ビュー)
		uint64_t _historyInvalidateArmedFrame{ ~0ull }; // 最初に捨てたフレーム(そのフレームが過ぎたら pending を下ろす)
		Vector3f _sunGridOriginKm[2]{};          // 各バッファの XY 中心(スカイ空間)
		float _sunGridExtentKm[2]{ 0.0f, 0.0f };
		float _sunGridLayerMinKm[2]{ 0.0f, 0.0f };
		float _sunGridLayerMaxKm[2]{ 0.0f, 0.0f };
		uint32_t _baseNoiseSrv{ 0 };
		uint32_t _detailNoiseSrv{ 0 };
		uint32_t _vpLutSrv{ 0 };
		uint32_t _cirrusSrv{ 0 };
		uint32_t _ndfASrv[2]{ 0, 0 };
		uint32_t _ndfBSrv[2]{ 0, 0 };
		uint32_t _ndfRead{ 0 };   // メイン/影が読む世代
		uint32_t _ndfLatest{ 0 }; // 直近に生成した世代(グリッド周回の開始時に採用 → 完成時に _ndfRead へ)
		uint32_t _sunGridNdfIndex[2]{ 0, 0 }; // 各グリッドバッファの周回が使う NDF 世代
		uint64_t _sunGridFrameIndex{ ~0ull };  // スライス書き込みはフレームに 1 回(複数ビューで周回が進み過ぎない)

		uint32_t _influenceASrv{ 0xFFFFFFFFu };
		uint32_t _baseNoiseOverrideSrv{ 0xFFFFFFFFu };
		uint32_t _influenceBSrv{ 0xFFFFFFFFu };
		float _influenceStrength{ 1.0f };

		bool _noiseBaked{ false };
		int32_t _bakedNoiseSet{ -1 }; // ベイク済みノイズセット(CVar 変更で再ベイク)
		bool _readyForSampling{ false };
		bool _ndfGeneratedThisFrame{ false };
		uint64_t _ndfFrameIndex{ ~0ull };      // last generated frame
		/** NDF 生成器の入力(これが変わったときだけ再生成。風はサンプル時に適用するので入力に含まれない)。 */
		struct NdfInputs final
		{
			CloudWeatherState weather{};
			float evolutionTimeQuantized{ -1.0f };
			uint32_t influenceA{ 0xFFFFFFFFu };
			uint32_t influenceB{ 0xFFFFFFFFu };
			float influenceStrength{ 1.0f };
			uint32_t densityModel{ 0 }; // 生成器が書く地図の並びが変わる(0 = Forbidden West の 5 項目、1 = 前作の RGB)
			bool operator==(const NdfInputs& o) const noexcept;
		};
		NdfInputs _lastNdfInputs{};
		bool _ndfEverGenerated{ false };
		uint64_t _ndfImportFrameIndex{ ~0ull }; // last imported frame
		const RenderGraph* _ndfImportGraph{ nullptr }; // import したグラフ(窓ごとに別グラフ = 同フレームでも再 import が要る)
		uint64_t _ndfDecisionFrameIndex{ ~0ull }; // 再生成/周回の判断はフレーム 1 回
		RGTextureHandle _ndfAHandle[2]{}; // 今フレームの import ハンドル(読み側が Read 宣言して UAV→SRV 遷移を得る)
		RGTextureHandle _ndfBHandle[2]{};
		bool _ndfImported[2]{ false, false };
		float _prevTimeSeconds{ -1.0f };
		uint32_t _prevTemporalEpoch{ 0 }; // 前回の履歴世代(変わったら時刻の差を取らない)
		uint64_t _prevFrameIndex{ ~0ull };
		float _frameDtSeconds{ 0.0f };
		float _evolutionTime{ 0.0f };
		float _windOffsetKm[2]{ 0.0f, 0.0f }; // 風の累積オフセット(毎フレーム v×dt を加算。壁時計の wrap で飛ばない)
		float _windDeltaKm[2]{ 0.0f, 0.0f };  // 今フレームの移流(再投影補償と同じ値)
		float _windRiseKm{ 0.0f };            // 3D ノイズを上向きに流した累積(風速 × windRiseRatio × dt)。再投影補償には入れない(水平の 1 割)

		VolumetricCloudsSettings _settings{};
		CloudWeatherState _weather{};
		CloudWeatherState _weatherTarget{};
		float _weatherBlendRemaining{ 0.0f };
	};
}
