#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuSkyAtmosphere.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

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
	* LUT テクスチャ自体は毎フレーム RenderGraph のトランジェントとして生成する(ここでは持たない)。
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

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _transmittanceLutPipeline{};
		rhi::PipelineHandle _multiScatteringLutPipeline{};
		rhi::PipelineHandle _skyViewLutPipeline{};
		rhi::PipelineHandle _aerialPerspectiveLutPipeline{};
		rhi::PipelineHandle _rayMarchingPipeline{};
		SkyAtmosphereParams _params{};
		bool _active{ false };
	};
}
