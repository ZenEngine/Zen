#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <cstdint>
#include <memory>

namespace zen
{
	class ReflectionsPass;
	struct RenderFrame;

	/** r.Reflections.Mode の値(Docs/Design/RayTracedReflectionsImplementationPlan.md D1)。 */
	enum class ReflectionsMode : uint8_t
	{
		Legacy = 0,     // 従来の SSR(SsrNode。r.SSR とショーフラグの現行動作)
		ProbesOnly = 1, // 画面 / レイの反射なし(ローカルプローブ → スカイの層だけ)
		SsrOnly = 2,    // 新経路の SSR(未実装 = 従来 SSR へ落とす)
		RtOnly = 3,     // RT だけ
		Hybrid = 4,     // SSR → 外れを RT(未実装 = 従来 SSR へ落とす)
	};

	/**
	* 反射の層の新経路(BeforeLighting+45: ライト入力 30・TLAS / プローブ 40 の後、Lighting 50 の前)。
	* r.Reflections.Mode 0 では何も積まない(SsrNode が従来どおり)。1〜4 では SsrNode が退き、ここが ReflectionsProduct を作る。
	* 要求したモードが実行できないとき(未実装・RT 非対応・TLAS 未準備)は従来 SSR へ落とし、理由を 1 回だけ警告する。
	*/
	class ReflectionsNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Reflections")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit ReflectionsNode(const RenderPipelineBuildContext& context);
		~ReflectionsNode() override;

		void BuildGraph(RenderFrame& ctx) override;

		/** 要求モード(r.Reflections.Mode を 0..4 へ丸めた値)。 */
		[[nodiscard]] static ReflectionsMode RequestedMode() noexcept;

		/**
		* 要求モードがレイを撃つか(= TLAS の読み手。RT の消費者ゲートが PrepareScene で使う。view より前なので CVar だけで決める)。
		* 未実装で従来 SSR へ落とすモード(Hybrid)は撃たない。Hybrid を実装したらここへ足すこと。
		*/
		[[nodiscard]] static bool RequestedModeTracesRays() noexcept;

		/** このフレームの実効モード(実行できない要求は Legacy へ落ちる)。 */
		[[nodiscard]] static ReflectionsMode EffectiveMode(const RenderFrame& ctx);

		/** 従来の SsrNode が反射の層を作るべきか(= 実効モードが Legacy)。 */
		[[nodiscard]] static bool UsesLegacySsr(const RenderFrame& ctx) { return EffectiveMode(ctx) == ReflectionsMode::Legacy; }

	private:
		rhi::Device& _device;
		std::unique_ptr<ReflectionsPass> _pass;
	};
}
