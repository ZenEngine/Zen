#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen
{
	class RayTracingScene;
	class RenderGraph;
	class RenderView;
	class ShaderLibrary;

	/**
	* プローブベイク(Passes/ProbeBake.slang)。1 点からインライン RayQuery で球状にトレースし、
	* 放射輝度を SH9(SkyLight と同レイアウトの float4×9)へ焼く。レイが可視性を正確に運ぶため、
	* 空 SH 直採用と違い屋内で空の寄与が正しく消える(=青被りの物理的解決)。
	*
	* - RequestBake(位置) → 次に RT シーンが ready のフレームで 1 回焼く(コンソール gi.bakeprobe)。
	* - fallbackShSrv に前回のベイク結果を渡すので、繰り返しベイクすると多バウンスへ収束する。
	* - 消費: IsReady() なら IrradianceShSrv() を DeferredLighting の skyIrradianceShIndex に差し替える。
	*/
	class ProbeBakePass final
	{
	public:
		ProbeBakePass(rhi::Device& device, ShaderLibrary& shaders);
		~ProbeBakePass();

		ProbeBakePass(const ProbeBakePass&) = delete;
		ProbeBakePass& operator=(const ProbeBakePass&) = delete;

		void RequestBake(const Vector3f& position)
		{
			_pending = true;
			_position = position;
		}

		/** ベイク結果(単一+ボリューム)を破棄して空 SH アンビエントへ戻す(gi.clearprobe)。 */
		void Clear()
		{
			_ready = false;
			_volumeReady = false;
			_volumeBaking = false;
		}

		[[nodiscard]] bool IsReady() const noexcept { return _ready; }
		[[nodiscard]] bool HasPendingBake() const noexcept { return _pending; }
		[[nodiscard]] uint32_t IrradianceShSrv() const;

		/**
		* ベイク要求があり RT シーンが ready ならベイクパスを積む(1 回で消費)。
		* skyCubeSrv = ミス時の空放射輝度(SkyLight キャプチャ)。fallbackShSrv = ヒット面の間接光近似。
		*/
		void AddPass(RenderGraph& graph, const RayTracingScene& rtScene, uint32_t skyCubeSrv,
			uint32_t fallbackShSrv, const Vector3f& sunDirection, const Vector3f& sunIlluminance);

		//------------------------------------------------------------------
		// プローブボリューム(gi.bakevolume): 空間変化する GI。SH9 アトラス+グリッドパラメータが契約で、
		// 生産者(静的ベイク→将来はライブ更新/アセットロード)を差し替えても消費側は不変。
		//------------------------------------------------------------------

		/**
		* グリッドベイクを要求する。counts = ceil(size/spacing)+1(軸ごと 2..kMaxProbesPerAxis、
		* 総数が kMaxTotalProbes を超える場合は spacing を自動で広げる)。ベイク中は volume 無効
		* (空 SH へフォールバック)で、全プローブ完了時に有効化される。
		*/
		void RequestVolumeBake(const Vector3f& boundsMin, const Vector3f& boundsMax, float spacing);

		/** ボリュームベイクのタイムスライス(1 フレーム kProbesPerFrame 個)。要求消化中のみパスを積む。 */
		void AddVolumePass(RenderGraph& graph, const RayTracingScene& rtScene, uint32_t skyCubeSrv,
			uint32_t fallbackShSrv, const Vector3f& sunDirection, const Vector3f& sunIlluminance);

		[[nodiscard]] bool HasPendingVolumeWork() const noexcept { return _volumeBaking; }
		[[nodiscard]] bool VolumeReady() const noexcept { return _volumeReady; }
		[[nodiscard]] uint32_t VolumeAtlasSrv() const;
		[[nodiscard]] const Vector3f& GridOrigin() const noexcept { return _gridOrigin; }
		[[nodiscard]] const Vector3f& GridSpacing() const noexcept { return _gridSpacing; }
		[[nodiscard]] const uint32_t* GridCounts() const noexcept { return _gridCounts; }

		/**
		* プローブ格子のデバッグ球(r.GI.ShowProbes)。各プローブ位置に SH で陰影づけした小球を
		* HDR シーンカラーへ描く(遮蔽はシーン深度 SRV との手動比較)。ベイク中も描く(進捗が見える)。
		* アトラス未生成(一度も gi.bakevolume していない)なら no-op。
		*/
		[[nodiscard]] RGTextureHandle AddDebugSpheresPass(RenderGraph& graph, RGTextureHandle sceneColor,
			RGTextureHandle sceneDepth, RenderView& view);

	private:
		static constexpr uint32_t kProbesPerFrame{ 64 };     // タイムスライス(64×16384 レイ/フレーム)
		static constexpr uint32_t kMaxProbesPerAxis{ 64 };
		static constexpr uint32_t kMaxTotalProbes{ 65536 };  // アトラス上限 65536×144B ≈ 9.4MB

		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};        // CsProbeBake(単一)
		rhi::PipelineHandle _volumePipeline{};  // CsProbeVolumeBake(グリッド)
		rhi::PipelineHandle _debugSpheresPipeline{}; // GiProbeDebug(デバッグ球・HDR ラスタ)
		rhi::BufferHandle _shBuffer{};          // 単一: float4×9(144B)。UAV(ベイク)+SRV(ライティング)
		Vector3f _position{};
		bool _pending{ false };
		bool _ready{ false };

		// ボリューム状態。アトラスはピンポン: front=消費(ライティング/デバッグ球/再ベイクの間接光源)、
		// back=ベイク書き込み。完了時にスワップ(再ベイク中も front の照明が生き続ける)。
		rhi::BufferHandle _volumeAtlases[2]{};  // 各プローブ数×144B
		uint32_t _volumeFront{ 0 };
		uint32_t _volumeCapacityProbes{ 0 };
		Vector3f _gridOrigin{};
		Vector3f _gridSpacing{ 1.0f, 1.0f, 1.0f };
		uint32_t _gridCounts[3]{ 0, 0, 0 };
		uint32_t _volumeTotalProbes{ 0 };
		uint32_t _volumeNextProbe{ 0 };
		bool _volumeBaking{ false };
		bool _volumeReady{ false };
	};
}
