#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuSkyAtmosphere.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	class PsoCache;
	class ShaderLibrary;

	/**
	* 大気散乱(Hillaire 2020)の FeatureProcessor。**単一レコードの保持型**: World 側の
	* SkyAtmosphereComponent から結線層(RenderSceneBinder)が Set/Clear するパラメータと、
	* スカイ用 PSO 群(LUT 生成 CS ×4 + レイマーチ VS/PS)を所有する。
	* draw packet は出さないので IRenderFeature ではない(RenderPipeline が LUT パス群と
	* フルスクリーンパスを積む際にパラメータと PSO を pull する)。
	*
	* LUT のうち**透過率 LUT と多重散乱 LUT は大気の組成だけで決まる**(ビュー・カメラ・太陽の向きに依存しない)ので、
	* このシーンの永続テクスチャとして持ち、組成が変わったときだけ作り直す(全ビュー・全フレームで共有 = 同じ計算を
	* 二重にしない)。スカイビュー LUT と空気遠近 LUT はビュー依存なので、ビューごとのトランジェントのまま。
	* 作り直しの判定と「作れた」の確定は SkyAtmosphereRenderer が行う(確定はグラフの実行後。下の StaticLut* 群)。
	*/
	class ZNRENDERER_API SkyAtmosphereFeature final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"SkyAtmosphereFeature" };

		// LUT 解像度(シェーダ側の想定と合わせる。AP は kApVolumeResolution=32 固定)。
		static constexpr uint32_t kTransmittanceLutWidth{ 256 };
		static constexpr uint32_t kTransmittanceLutHeight{ 64 };
		static constexpr uint32_t kMultiScatteringLutRes{ 32 };
		static constexpr uint32_t kSkyViewLutWidth{ 192 };
		static constexpr uint32_t kSkyViewLutHeight{ 108 };
		static constexpr uint32_t kAerialPerspectiveResolution{ 32 };

		SkyAtmosphereFeature(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~SkyAtmosphereFeature();

		SkyAtmosphereFeature(const SkyAtmosphereFeature&) = delete;
		SkyAtmosphereFeature& operator=(const SkyAtmosphereFeature&) = delete;

		/** 大気パラメータを設定する(結線層が component 同期時に呼ぶ)。以後 IsActive() = true。 */
		void SetParameters(const SkyAtmosphereParams& params) noexcept;

		/** 大気を外す(component 削除時)。以後 IsActive() = false でスカイパスは積まれない。 */
		void ClearParameters() noexcept;

		[[nodiscard]] bool IsActive() const noexcept { return _active; }
		[[nodiscard]] const SkyAtmosphereParams& Parameters() const noexcept { return _params; }

		/**
		* 太陽方向の大気透過率(CPU 積分。GPU の透過率 LUT = Common.slang IntegrateOpticalDepth と同式・40 サンプル)。
		* 海洋 forward / 不透明ライティングの太陽項に掛けて、夕日で太陽が赤く暗くなる(スカイと同じ大気で整合)。
		* sunDirectionWorld = 太陽へ向かう方向(Y-up)。altitudeKm = 受光点の海抜。太陽が地平線下なら 0
		* (地平線 ±0.5° で滑らかに落とす)。大気非アクティブ時は呼ばず 1 を使うこと。
		*/
		[[nodiscard]] static Vector3f ComputeSunTransmittance(const SkyAtmosphereParams& params,
			const Vector3f& sunDirectionWorld, float altitudeKm) noexcept;

		//--- RenderPipeline が pull する PSO 群。
		[[nodiscard]] rhi::PipelineHandle TransmittanceLutPipeline() const noexcept { return _transmittanceLutPipeline; }
		[[nodiscard]] rhi::PipelineHandle MultiScatteringLutPipeline() const noexcept { return _multiScatteringLutPipeline; }
		[[nodiscard]] rhi::PipelineHandle SkyViewLutPipeline() const noexcept { return _skyViewLutPipeline; }
		[[nodiscard]] rhi::PipelineHandle AerialPerspectiveLutPipeline() const noexcept { return _aerialPerspectiveLutPipeline; }
		[[nodiscard]] rhi::PipelineHandle RayMarchingPipeline() const noexcept { return _rayMarchingPipeline; }

		//--- ビュー非依存の LUT(透過率 / 多重散乱)の永続テクスチャと作り直しの判定。描画中(シーンは const)に更新する
		//    キャッシュなので mutable(パラメータ・IsActive など観測できる状態は変えない)---

		/** 永続テクスチャを(まだ無ければ)作る。スカイを描くシーンだけが確保する。 */
		void EnsureStaticLutTextures() const;
		[[nodiscard]] rhi::TextureHandle TransmittanceLutTexture() const noexcept { return _transmittanceLut; }
		[[nodiscard]] rhi::TextureHandle MultiScatteringLutTexture() const noexcept { return _multiScatteringLut; }

		/** 一度でも書き終えたか(= 永続テクスチャが定常状態 SrvCompute にある。未なら import 時の現状態は Undefined)。 */
		[[nodiscard]] bool StaticLutsInitialized() const noexcept { return _staticLutsInitialized; }

		/**
		* key(LUT の入力 = ビュー・太陽に依存する欄を除いた定数のバイト列)の LUT が書き終わっているか。
		* 大気の組成・LUT 解像度・積分設定のどれかが変われば key が変わる。
		*/
		[[nodiscard]] bool StaticLutsUpToDate(Span<const std::byte> key) const noexcept;

		/**
		* key の LUT を積んだことを記録し、世代番号を返す。グラフの実行後(書き込みが実際に行われたとき)に
		* <see cref="CommitStaticLuts"/> へその世代番号を渡す。実行されずに捨てられたグラフの分は確定しない。
		*/
		[[nodiscard]] uint64_t BeginStaticLutBuild(Span<const std::byte> key) const;

		/** 世代 generation の構築が実行された(最新の Begin の世代のときだけ key を確定する)。 */
		void CommitStaticLuts(uint64_t generation) const noexcept;

		/** 確定した構築の回数(テスト・計測用)。 */
		[[nodiscard]] uint64_t StaticLutBuildCount() const noexcept { return _staticLutBuildCount; }

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _transmittanceLutPipeline{};
		rhi::PipelineHandle _multiScatteringLutPipeline{};
		rhi::PipelineHandle _skyViewLutPipeline{};
		rhi::PipelineHandle _aerialPerspectiveLutPipeline{};
		rhi::PipelineHandle _rayMarchingPipeline{};
		SkyAtmosphereParams _params{};
		bool _active{ false };

		mutable rhi::TextureHandle _transmittanceLut{};
		mutable rhi::TextureHandle _multiScatteringLut{};
		mutable std::vector<std::byte> _staticLutKey{};        // 確定済みの LUT の入力(空 = まだ無い)
		mutable std::vector<std::byte> _pendingStaticLutKey{}; // 積んだが未確定の入力
		mutable uint64_t _pendingStaticLutGeneration{ 0 };
		mutable uint64_t _staticLutBuildCount{ 0 };
		mutable bool _staticLutsInitialized{ false };
	};
}
