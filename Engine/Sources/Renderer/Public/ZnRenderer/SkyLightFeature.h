#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <array>
#include <cstddef>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/**
	* スカイライト(IBL 環境光)の feature。SkyLightComponent(SpecifiedCubemap)相当の受け皿。
	*
	* 所有する永続リソース(いずれも一度焼けば SRV 状態で安定。graph はキャプチャ時のみ import):
	*  - 環境 BRDF LUT(R16G16_Float)      : split-sum 第 2 項。初回フレームに一度だけ焼く(シーン非依存)
	*  - 環境キューブマップ(RGBA16F ×6)   : Procedural(SkyView LUT)から毎フレーム焼く
	*  - 放射照度 SH9 バッファ(float4×9)  : ディフューズ項。cosine 畳み込み+1/π 込みの係数
	*  - プリフィルタ済みキューブ(ミップ=roughness): スペキュラ項
	*
	* 消費側(ライティング)は SRV アクセサ + EnvBrdfLutSrv で split-sum を評価する:
	*   diffuse  = Σ sh[i]·Y_i(N) × albedo
	*   specular = prefiltered.SampleLevel(R, roughness×(mips-1)) × (F0×lut.x + lut.y)
	* device を ctor 注入し dtor でリソース破棄(**device 破棄より前に破棄すること**)。
	*/
	class ZNRENDERER_API SkyLightFeature final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"SkyLightFeature" };

		// バンディングが見えるようなら 256x256 へ。
		static constexpr uint32_t kEnvBrdfLutWidth{ 128 };
		static constexpr uint32_t kEnvBrdfLutHeight{ 32 };

		// 環境キューブマップの面サイズと、プリフィルタのミップ段数(6 段: 128 → 4。roughness = mip/5)。
		static constexpr uint32_t kEnvCubemapSize{ 128 };
		static constexpr uint32_t kPrefilteredMipCount{ 6 };

		SkyLightFeature(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~SkyLightFeature();

		SkyLightFeature(const SkyLightFeature&) = delete;
		SkyLightFeature& operator=(const SkyLightFeature&) = delete;

		/**
		* 必要なパス群を graph へ積む。環境 BRDF LUT は未焼き込みのときだけ compute パスを 1 回積み、
		* 以後のフレームは何もしない(毎フレーム呼んでよい)。frameIndex = device のフレーム番号(RenderFrame::frameIndex)。
		*/
		void AddPasses(RenderGraph& graph, uint64_t frameIndex);

		/**
		* cooked TextureCube(ResTextureCube の TextureCube ビュー SRV)を外部ソースとして設定する。
		* 設定すると次の UpdateEnvironmentCapture で IBL(SH/プリフィルタ)を焼き直し、RenderPipeline は
		* Procedural(SkyView)キャプチャと大気散乱背景を止めてキューブを背景として直接描く
		* (EnvironmentBackgroundPass)。rhi::InvalidBindlessIndex でクリア(Procedural スカイへ戻る)。
		*/
		void SetCubeSource(uint32_t cubeSrv) noexcept;
		[[nodiscard]] bool HasCubeSource() const noexcept;
		[[nodiscard]] uint32_t CubeSourceSrv() const noexcept { return _externalCubeSrv; }

		/**
		* 外部キューブの向き(Y 軸回転 rad)と輝度スケール。変更時は次の UpdateEnvironmentCapture で
		* IBL(SH/プリフィルタ)を焼き直す(キャプチャ時にサンプル方向へ回転・輝度へスケールを掛ける=
		* 消費側のライティング/SSR/プローブは無改造)。背景パスも同じ値で描く(映り込みと背景が一致)。
		* Procedural(SkyView)キャプチャには影響しない。
		*/
		void SetCubeSourceTransform(float yawRadians, float intensity) noexcept;
		[[nodiscard]] float CubeSourceYaw() const noexcept { return _cubeSourceYaw; }
		[[nodiscard]] float CubeSourceIntensity() const noexcept { return _cubeSourceIntensity; }

		/**
		* 実際にキューブへ掛ける係数 = 環境強度 × kHdriToSceneRadiance(HDRI の相対値 → シーンカラー空間)。
		* IBL キャプチャと背景パスは**必ずこちら**を使う(生の環境強度を掛けると手続きスカイと数 EV ずれる)。
		*/
		[[nodiscard]] float CubeSourceRadianceScale() const noexcept;

		/** 外部ソースが未キャプチャなら IBL キャプチャパス群を積む(毎フレーム呼んでよい。通常は no-op)。 */
		void UpdateEnvironmentCapture(RenderGraph& graph);

		/** SH9+プリフィルタを外部キューブから焼く(equirect→cube 変換なし版)。ソース変更時に呼ぶ。 */
		void CaptureFromCube(RenderGraph& graph, uint32_t cubeSrv);

		/**
		* SkyView LUT(大気散乱が毎フレーム生成するトランジェント)からキューブへ展開して IBL 一式を焼く
		* (Procedural SkyLight = UE の Real-Time Capture 相当)。`atmosphereConstants` は
		* SkyRayMarching と同じ SkyAtmosphereConstants のバイト列(生成ミラー同型。サイズ不一致は no-op)。
		* 毎フレーム呼んでよい(128²×6 + SH/プリフィルタで軽量)。
		*/
		void CaptureFromSkyView(RenderGraph& graph, RGTextureHandle skyViewLut,
			Span<const std::byte> atmosphereConstants);

		/**
		* 手続きスカイ(SkyView)キャプチャに掛ける 強さ × 色 と、下半球を 0 にするか(SkyLightComponent の値。
		* 結線が無ければ既定 = (1,1,1)・false で従来どおり)。焼き込む前のソースキューブに掛けるので消費側は無改造。
		* 変えたら次の CaptureFromSkyView で焼き直す(焼き直しの鍵に含める)。外部キューブ経路には効かない。
		*/
		void SetProceduralScale(float r, float g, float b, bool lowerHemisphereBlack) noexcept;
		[[nodiscard]] const std::array<float, 3>& ProceduralScale() const noexcept { return _proceduralScale; }
		[[nodiscard]] bool ProceduralLowerHemisphereBlack() const noexcept { return _proceduralLowerHemisphereBlack; }

		/**
		* 消費(ライティングでのサンプル)が安全か。キャプチャの**翌フレーム**から true になる:
		* import した永続リソースの SRV への終端遷移はグラフ末尾で行われるため、キャプチャと同じ
		* フレームのライティングが読むと UAV 状態のまま読む競合になる(1 フレーム遅延で回避)。
		*/
		[[nodiscard]] bool IsReadyForSampling() const noexcept { return _readyForSampling; }

		/**
		* device のフレーム frameIndex で環境 BRDF の LUT を読めるか(焼いたフレームより後 = 焼いたグラフの終端の SRV 遷移が済んでいる)。
		* 焼いたフレームでは、同じグラフに積んだ他の view も含めて読めない(LUT は bindless 直読みで、グラフの依存を宣言しない)。
		* 空の準備(IsReadyForSampling)とは独立(空もプローブも無いシーンで反射の層だけが LUT を使う場合の判定)。
		*/
		[[nodiscard]] bool IsEnvBrdfLutReadyForSampling(const uint64_t frameIndex) const noexcept
		{
			return _envBrdfBaked && frameIndex > _envBrdfBakedFrame;
		}

		/** キャプチャ済みか(未キャプチャの間、消費側はスカイライト項をスキップする)。 */
		[[nodiscard]] bool IsCaptured() const noexcept { return _captured; }

		/** 環境 BRDF LUT の bindless SRV(x = F0 スケール, y = バイアス。UV = (NoV, roughness))。 */
		[[nodiscard]] uint32_t EnvBrdfLutSrv() const;

		/** 放射照度 SH9(float4×9、cosine 畳み込み+1/π 込み)raw バッファの bindless SRV。 */
		[[nodiscard]] uint32_t IrradianceShSrv() const;

		/**
		* 同バッファの rhi ハンドル(所有はこのクラス。破棄しないこと)。bindless SRV では届かない
		* 消費者 — CPU へ読み戻して係数そのものを検証する経路 — 用。
		*/
		[[nodiscard]] rhi::BufferHandle IrradianceShBuffer() const noexcept { return _irradianceSh; }

		/**
		* ソースキューブ(手続きスカイ / 外部キューブの向き・強度焼き込みコピー)の bindless SRV。
		* 生の放射輝度を直接引く消費者(ReflectionProbe の空補完・gi.bakevolume・パストレーサ)用。
		* 外部キューブは CaptureFromCube が yaw/intensity を掛けてここへ展開する(消費側は無改造で
		* 背景/IBL と向き・明るさが一致する)。
		*/
		[[nodiscard]] uint32_t SourceCubemapSrv() const noexcept
		{
			return static_cast<uint32_t>(_sourceCubemapSrv);
		}

		/** GGX プリフィルタ済みキューブマップ(TextureCube)の bindless SRV。 */
		[[nodiscard]] uint32_t PrefilteredCubemapSrv() const;

	private:
		void AddDebugShDump(RenderGraph& graph, uint64_t frameIndex);
		/** 焼いた結果を、同じグラフの後続パスが宣言なしの bindless で読める状態(SRV)へここで遷移させる。 */
		void PublishForBindlessReads(RenderGraph& graph, RGTextureHandle sourceCube, RGTextureHandle prefiltered,
			RGBufferHandle shBuffer);

		rhi::Device& _device;

		rhi::PipelineHandle _envBrdfPipeline{};
		rhi::PipelineHandle _skyViewToCubePipeline{}; // Procedural(SkyView LUT → キューブ)
		rhi::PipelineHandle _cubeTransformCopyPipeline{}; // 外部キューブ → ソースキューブ(yaw/intensity 焼き込み)
		rhi::PipelineHandle _irradianceShPipeline{};
		rhi::PipelineHandle _prefilterPipeline{};

		rhi::TextureHandle _envBrdfLut{};         // 永続(初回フレームに一度だけ焼く)
		rhi::TextureHandle _sourceCubemap{};      // 永続(キャプチャ時に焼き直す)
		rhi::TextureHandle _prefilteredCubemap{}; // 永続(同上)
		// 切り分け用(r.Debug.DumpSkyLightSh。MeshletCookQuality.md §89): SH9 を読み戻す先と、写したフレーム(0 = 写していない)。
		rhi::BufferHandle _debugShReadback{};
		uint64_t _debugShCopiedFrame{ 0 };
		rhi::BufferHandle _irradianceSh{};        // 永続(同上)

		// TextureCube ビュー(消費側が TextureCube<float4> で読むための専用 descriptor。既定 SRV は 2DArray)。
		rhi::DescriptorIndex _sourceCubemapSrv{ rhi::InvalidBindlessIndex };
		rhi::DescriptorIndex _prefilteredCubemapSrv{ rhi::InvalidBindlessIndex };

		bool _envBrdfBaked{ false };
		uint64_t _envBrdfBakedFrame{ 0 }; // LUT を焼いた device のフレーム番号
		bool _captured{ false };

		// 手続きスカイのキャプチャに効く入力(大気の媒質・太陽・カメラ高度)の、最後に焼いたときの値。同じなら焼き直さない
		// (空が止まっている間は IBL の焼き直し = SH9 + プリフィルタを丸ごと飛ばす)。外部キューブを焼いたら無効にする。
		static constexpr size_t kAtmosphereConstantsSize{ 272 };
		std::array<std::byte, kAtmosphereConstantsSize> _proceduralCaptureKey{}; // カメラ位置を除いた入力
		float _proceduralCaptureAltitudeKm{ 0.0f };
		uint64_t _proceduralCaptureFrame{ ~0ull }; // 最後に判定したフレーム(rhi::Device::FrameCount)
		bool _proceduralCaptureKeyValid{ false };
		std::array<float, 3> _proceduralScale{ 1.0f, 1.0f, 1.0f }; // 強さ × 色(SkyLightComponent)
		bool _proceduralLowerHemisphereBlack{ false };
		std::array<float, 3> _proceduralCaptureScale{ 1.0f, 1.0f, 1.0f }; // 最後に焼いたときの値(鍵の一部)
		bool _proceduralCaptureLowerHemisphereBlack{ false };
		bool _readyForSampling{ false };

		// 外部ソース(設定時は Procedural キャプチャより優先。所有は設定側=feature は index を預かるだけ)。
		uint32_t _externalCubeSrv{ rhi::InvalidBindlessIndex };
		bool _cubeCapturePending{ false };
		float _cubeSourceYaw{ 0.0f };       // 外部キューブの Y 軸回転(rad)
		float _cubeSourceIntensity{ 1.0f }; // 外部キューブの輝度スケール
	};
}
