#pragma once
#include "SsrPass.h"
#include "../Pipeline/PipelineCommon.h" // ProbeVolumeLightingParams
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;
	class MaterialSystem;

	/** RT 反射のトレースが読むシーンの入力(すべて bindless。無効値は rhi::InvalidBindlessIndex)。 */
	struct ReflectionsTraceInputs final
	{
		uint32_t tlasSrv{ rhi::InvalidBindlessIndex };
		uint32_t shadeTableSrv{ rhi::InvalidBindlessIndex };
		uint32_t shadeTableOffset{ 0 };
		const MaterialSystem* materials{ nullptr }; // ヒット面のベースカラーの所在の読み先(null = 灰)
		uint32_t skyCubeSrv{ rhi::InvalidBindlessIndex }; // 空のソースキューブ(無効 = 空へのレイは信頼度 0)
		Vector3f sunDirection{ 0.0f, 0.0f, 0.0f };   // 太陽へ向かう方向(ゼロ = 太陽無し)
		Vector3f sunIlluminance{ 0.0f, 0.0f, 0.0f };
		uint32_t pointLightBufferSrv{ rhi::InvalidBindlessIndex };
		uint32_t pointLightCount{ 0 };
		uint32_t spotLightBufferSrv{ rhi::InvalidBindlessIndex };
		uint32_t spotLightCount{ 0 };
		ProbeVolumeLightingParams probeVolume{}; // ヒット面の間接光(無効 = 0)
	};

	/**
	* RT 反射(r.Reflections.Mode 3。Docs/Design/RayTracedReflectionsImplementationPlan.md)。
	* 1 画素 1 本の反射レイを TLAS へ飛ばし(Passes/Reflections.slang)、SSR と同じ形のヒットレコードを書いて、
	* SSR の resolve / テンポラル蓄積(SsrPass::AddResolveAndTemporal)へ流す。出力の契約は SsrProduct と同じ
	* (rgb = プリフィルタ済み放射輝度、a = 信頼度。ライティングが最上層として合成する)。
	* SSR と違い前フレームの色を使わない = 色履歴の無い初回 / リサイズのフレームでも映る。
	*/
	class ReflectionsPass final
	{
	public:
		/** ヒット 1 点で評価するローカルライト(点 + スポット)の上限。ライトごとにシャドウレイを 1 本撃つため。 */
		static constexpr uint32_t kMaxLocalLightsPerHit{ 16 };

		ReflectionsPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);

		ReflectionsPass(const ReflectionsPass&) = delete;
		ReflectionsPass& operator=(const ReflectionsPass&) = delete;

		/** トレース → resolve → テンポラルを積み、ライティングが読む term(= history の cur)を返す。 */
		[[nodiscard]] RGTextureHandle AddRtPasses(RenderGraph& graph, const RenderView& view, const SsrInputs& gbuffer,
			uint32_t width, uint32_t height, const ReflectionsTraceInputs& inputs, HistoryTexture& history);

		/** RT のトレースを積めるか(RT 対応デバイスで PSO を作れた)。偽なら AddRtPasses を呼ばない。 */
		[[nodiscard]] bool IsSupported() const noexcept;

		/** r.Reflections.MaxRoughness(テスト・統計用)。 */
		[[nodiscard]] static float MaxRoughness() noexcept;

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _tracePipeline{};
		SsrPass _resolve; // resolve / テンポラル(SSR と同じパス。トレースは使わない)
		bool _lightLimitLogged{ false };
	};
}
