#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/OceanSpectrum.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <algorithm>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class ShaderLibrary;
	class PsoCache;

	/** シミュレーション設定(スペクトル入力 + Finalize/泡の倍率)。 */
	struct OceanSimulationSettings final
	{
		OceanSpectrumSettings spectrum{};
		float amplitude{ 1.0f };      // 高さ倍率 A(H0 不変。1 = スペクトルの物理波高 Hs = 4√m0)
		float choppiness{ 1.0f };     // 横変位倍率 λ(H0 不変)
		float foamThreshold{ 0.8f };  // J < thr で泡が発生
		float foamSoftness{ 0.2f };

		[[nodiscard]] bool operator==(const OceanSimulationSettings&) const noexcept = default;
	};

	/**
	* FFT 海洋の GPU シミュレーション(Docs/Design/Ocean.md §2)。**3 スペクトルカスケード**
	* (L0 = patchLength、L1 = L0/4.13、L2 = L0/16.9。非整数比でタイル整列を防ぐ)を波数帯域の
	* ハード分割窓で回す(エネルギー二重計上なし)。毎フレーム、カスケードごとに:
	*   H0(dirty 時)→ 時間発展(z0..z3 + カスケード 0 は表面速度 z4)→ 逆 FFT → Finalize
	*   (displacement = Dx,h,Dz,∂Dx/∂z / derivs = ∂h/∂x,∂h/∂z,∂Dx/∂x,∂Dz/∂z。スペクトル厳密勾配)
	*   → mip(2×2 まで)。
	* その後 foam(白波)を移流付きで時間蓄積する(OceanFoam.slang。ワールド固定クリップマップ 2048² R16F
	* ping-pong + mip。3 カスケード合成の Jacobian は L0 周期ではないので周期テクスチャには蓄積できない)。
	* 出力の displacement / derivs / foam は bindless SRV で頂点生成 CS とリゾルブ PS が読む
	* (グラフ内の最後の宣言読み = SrvCompute|SrvNonPixel|SrvPixel の複合状態で終える)。
	* テスト用に逆 FFT / Finalize を任意のグラフハンドルで回す口(AddIfft2DPasses / AddFinalizePasses)を持つ。
	*/
	class ZNRENDERER_API OceanSimulation final
	{
	public:
		/** 0 = L0(風波の長波)/ 1 = L0/4.13 / 2 = L0/16.9(細波)/ 3 = **L0×4.73(うねり。λ ≥ L0/2 の帯域)**。 */
		static constexpr uint32_t kCascadeCount{ 4 };
		/** foam クリップマップ(ワールド固定窓)の解像度。辺長 = kFoamCoverageMeters(テクセル 1m)。
		* 窓の縁(蓄積 → 瞬時値のフォールバック)は縁 25% でブレンドするので、窓が小さいと 500m 前後に
		* 泡の質感が変わるリングが見える。2km 窓なら遷移帯は 0.75〜1km = 泡がピクセル未満に潰れる距離。 */
		static constexpr uint32_t kFoamResolution{ 1024 }; // 2026-09-06: 2048→1024(テクセル 2m。細部は PS のレースノイズが担う。sim+mip が 1/4)
		static constexpr float kFoamCoverageMeters{ 2048.0f };
		/**
		* 泡の発生式の形(2026-09-06 調整)。**蓄積 CS(OceanFoam.slang)と表示側の瞬時値(OceanShading.slang)
		* が同じ式・同じ定数を使う**ための単一の真実。片方だけ変えると、窓外/窓の縁の瞬時値が蓄積側より
		* 広く出て、蓄積を絞っても白さが減らない(表示の下限になる)。
		*/
		static constexpr float kFoamSharpen{ 4.0f };   // source の非線形化指数(発生域を細くする)
		static constexpr float kFoamCrestBias{ 0.1f }; // crest 重みの下駄(0 = 平均面以下では発生しない)
		static constexpr uint32_t kMinResolution{ 128 };
		static constexpr uint32_t kMaxResolution{ 512 };
		/** 出力テクスチャの定常状態(CS / MS / PS が読む)。 */
		static constexpr rhi::PipelineAccess kOutputSteadyAccess{
			rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::SrvNonPixel | rhi::PipelineAccess::SrvPixel };

		OceanSimulation(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~OceanSimulation();
		OceanSimulation(const OceanSimulation&) = delete;
		OceanSimulation& operator=(const OceanSimulation&) = delete;

		/** 設定を差し替える(スペクトル入力の変更 = H0 dirty、解像度の変更 = テクスチャ再生成)。 */
		/** 設定を適用。実際に変わった(テクスチャ/スペクトル/位相の再初期化が起きる)なら true。 */
		bool SetSettings(const OceanSimulationSettings& settings);
		[[nodiscard]] const OceanSimulationSettings& Settings() const noexcept { return _settings; }
		[[nodiscard]] uint32_t Resolution() const noexcept { return _settings.spectrum.resolution; }
		/** 解像度を 128/256/512 に丸める。 */
		[[nodiscard]] static uint32_t SanitizeResolution(uint32_t resolution) noexcept;
		/** displacement の mip 段数 = log2(N)(最終 mip は 2×2)。 */
		[[nodiscard]] static uint32_t MipCountForResolution(uint32_t resolution) noexcept;
		[[nodiscard]] uint32_t MipCount() const noexcept { return MipCountForResolution(_settings.spectrum.resolution); }
		/** カスケード c のスペクトル設定(patchLength / 帯域窓 / **解像度**を導出。c=0 が最長)。 */
		[[nodiscard]] static OceanSpectrumSettings CascadeSpectrum(const OceanSpectrumSettings& base, uint32_t cascade) noexcept;
		/** カスケード c の FFT 解像度。うねり(c=3。テクセル 4.7m@N=256)は λ ≥ 128m しか持たないので N/4(下限 128)で足りる
		* = IFFT 5 本 + Finalize + mip が 1/16。他は共通 N。 */
		[[nodiscard]] static uint32_t CascadeResolution(uint32_t baseResolution, uint32_t cascade) noexcept
		{
			return cascade == 3 ? (std::max)(baseResolution / 4u, kMinResolution) : baseResolution;
		}
		[[nodiscard]] uint32_t CascadeResolution(uint32_t cascade) const noexcept
		{
			return CascadeResolution(_settings.spectrum.resolution, cascade);
		}
		[[nodiscard]] float CascadePatchLength(uint32_t cascade) const noexcept
		{
			return CascadeSpectrum(_settings.spectrum, cascade).patchLength;
		}

		/** フレームのシミュレーションパス一式を積む(timeSeconds は foam の dt にも使う。
		* cameraX/Z = foam クリップマップ窓の中心にするカメラのワールド XZ)。 */
		void AddPasses(RenderGraph& graph, double timeSeconds, float cameraX, float cameraZ);

		/** 汎用 2D 逆 FFT(RG32F。inOut を行→列で in-place、scratch は同サイズの一時)。 */
		void AddIfft2DPasses(RenderGraph& graph, RGTextureHandle inOut, RGTextureHandle scratch, uint32_t resolution);
		/** Finalize(z0..z3 = 逆 FFT 済み → displacement + derivs)。 */
		void AddFinalizePasses(RenderGraph& graph, RGTextureHandle z0, RGTextureHandle z1, RGTextureHandle z2,
			RGTextureHandle z3, RGTextureHandle displacement, RGTextureHandle derivs, uint32_t resolution,
			float amplitude, float choppiness);

		/** 直近の AddPasses が import したグラフハンドル(同じグラフの構築中だけ有効)。 */
		[[nodiscard]] RGTextureHandle DisplacementHandle(uint32_t cascade) const noexcept { return _displacementHandle[cascade]; }
		[[nodiscard]] RGTextureHandle DerivsHandle(uint32_t cascade) const noexcept { return _derivsHandle[cascade]; }
		[[nodiscard]] RGTextureHandle FoamHandle() const noexcept { return _foamHandle; }
		/** テスト用: 出力テクスチャ実体(読み戻し。定常状態 = kOutputSteadyAccess)。 */
		[[nodiscard]] rhi::TextureHandle DisplacementTexture(uint32_t cascade) const noexcept { return _displacement[cascade]; }
		[[nodiscard]] rhi::TextureHandle DerivsTexture(uint32_t cascade) const noexcept { return _derivs[cascade]; }
		[[nodiscard]] uint32_t DisplacementSrv(uint32_t cascade) const noexcept { return _displacementSrv[cascade]; }
		[[nodiscard]] uint32_t DerivsSrv(uint32_t cascade) const noexcept { return _derivsSrv[cascade]; }
		/** 今フレーム書いた側の foam(AddPasses の後に読むこと)。 */
		[[nodiscard]] uint32_t FoamSrv() const noexcept { return _foamSrv[_foamIndex]; }
		/** 設定から見積もった振幅上限(全カスケード合算。amplitude / choppiness 倍率込み)。 */
		[[nodiscard]] float HeightBound() const noexcept { return _heightBound; }
		/** 風波カスケード(0..2)だけの振幅上限。泡の波頭判定はうねり(カスケード 3)を除いた高さで行う
		* (うねりは沖では砕けない。含めると「うねりの山全体が泡のシート」になる)。 */
		[[nodiscard]] float WindWaveHeightBound() const noexcept { return _heightBoundWind; }
		[[nodiscard]] float HorizontalBound() const noexcept { return _horizontalBound; }
		/** カスケード c の mip m で失われる傾き分散(amplitude² 込み。PS の有効 roughness 用)。 */
		[[nodiscard]] const OceanSlopeResidualTable& SlopeResidual(uint32_t cascade) const noexcept { return _slopeResidual[cascade]; }
		/** foam クリップマップの今フレームの窓(AddPasses の後に読む)。 */
		[[nodiscard]] float FoamOriginX() const noexcept { return _foamOriginX; }
		[[nodiscard]] float FoamOriginZ() const noexcept { return _foamOriginZ; }
		[[nodiscard]] bool FoamHistoryValid() const noexcept { return _foamHistoryValid; }
		/** 出力テクスチャが世代更新された回数(解像度変更で SRV が変わる = 利用側の再結線トリガ)。 */
		[[nodiscard]] uint32_t TextureGeneration() const noexcept { return _textureGeneration; }

	private:
		void CreateTextures();
		void DestroyTextures();
		void UpdateBounds();
		void AddMipPasses(RenderGraph& graph, RGTextureHandle texture, uint32_t resolution);

		rhi::Device& _device;
		rhi::PipelineHandle _initialSpectrumPipeline{};
		rhi::PipelineHandle _timeSpectrumPipeline{};
		rhi::PipelineHandle _ifftRowsPipeline{};
		rhi::PipelineHandle _ifftColsPipeline{};
		rhi::PipelineHandle _finalizePipeline{};
		rhi::PipelineHandle _velocityFinalizePipeline{};
		rhi::PipelineHandle _mipPipeline{};      // 1 段版(テスト/フォールバック)
		rhi::PipelineHandle _mipChainPipeline{}; // 5 段/dispatch(本番)
		rhi::PipelineHandle _foamSimPipeline{};
		rhi::PipelineHandle _foamMipPipeline{};
		rhi::TextureHandle _h0[kCascadeCount]{};           // RGBA32F: xy = h0(k), zw = h0(-k)
		rhi::TextureHandle _phase[kCascadeCount]{};        // R32F: 位相 φ = ωt の累積(長時間の fp32 桁落ち回避)
		rhi::TextureHandle _spectrum[4]{};                 // RG32F 共有(カスケード直列で使い回す): z0..z3
		rhi::TextureHandle _spectrumVel{};                 // RG32F: z4(カスケード直列で使い回す)
		rhi::TextureHandle _scratch{};                     // RG32F: IFFT 行→列の中間
		rhi::TextureHandle _velocity[kCascadeCount]{};     // RG16F: 表面水平速度(λ 済み)×カスケード(foam 移流は合成)
		rhi::TextureHandle _displacement[kCascadeCount]{}; // RGBA16F mip log2(N): (Dx·λ, h·A, Dz·λ, ∂Dx/∂z·λ)
		rhi::TextureHandle _derivs[kCascadeCount]{};       // RGBA16F mip log2(N): (∂h/∂x·A, ∂h/∂z·A, ∂Dx/∂x·λ, ∂Dz/∂z·λ)
		rhi::TextureHandle _foam[2]{};                     // R16F 2048² クリップマップ mip 付き ping-pong
		RGTextureHandle _displacementHandle[kCascadeCount]{};
		RGTextureHandle _derivsHandle[kCascadeCount]{};
		RGTextureHandle _foamHandle{};
		uint32_t _displacementSrv[kCascadeCount]{};
		uint32_t _derivsSrv[kCascadeCount]{};
		uint32_t _foamSrv[2]{};
		uint32_t _velocitySrv[kCascadeCount]{};
		uint32_t _foamIndex{ 0 };            // 今フレーム書いた側
		OceanSimulationSettings _settings{};
		float _heightBound{ 1.0f };
		float _heightBoundWind{ 1.0f }; // カスケード 0..2(風波)のみ
		float _horizontalBound{ 1.0f };
		OceanSlopeResidualTable _slopeResidual[kCascadeCount]{};
		double _lastTimeSeconds{ 0.0 }; // dt は double 差分(float だと数時間で dt が 1/2ms 単位に量子化され泡の移流が刻む)
		float _foamOriginX{ 0.0f };          // 今フレームの窓 origin(テクセル整列)
		float _foamOriginZ{ 0.0f };
		bool _foamHistoryValid{ false };     // false = 次の FoamSim は履歴を捨てる
		uint32_t _textureGeneration{ 0 };
		bool _h0Dirty{ true };
		bool _phaseValid{ false };           // false = 次の時間発展は φ = ω·time で初期化
		bool _texturesWritten{ false };      // 一度でもグラフが書いた = 以降の import は定常状態から
	};
}
