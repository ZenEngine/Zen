#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRenderer/Pipeline/RenderPipelineProducts.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/StringId.h>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace zen
{
	struct RenderPipelineNodeRequest;

	/**
	* compile の入力 1 件(Recipe の要求 or AddNode の実体)。宣言は静的 `describe` から取る(インスタンス不要)。
	* AddNode で渡された実体は `instance` を持ち、宣言はその Declare() から取る。
	*/
	struct RenderPipelineNodeCandidate final
	{
		StringId instanceId{};
		StringId typeId{};
		RenderPipelineNodeDescribeFn describe{ nullptr };   // 静的宣言(instance == null のとき必須)
		RenderPipelineNodeFactory factory{ nullptr };       // 検証を通った後に生成する(instance == null のとき必須)
		IRenderPipelineNode* instance{ nullptr };           // 既存の実体(AddNode / Rebuild で流用)
		const RenderPipelineNodeRequest* request{ nullptr }; // 生成時に BuildContext へ渡す
	};

	/**
	* **compile 済みの実行計画**(不変・共有可能)。候補列(Recipe 順)と各ノードの**静的**宣言から、
	*  - instanceId の重複、成果の型指紋の矛盾、producer の不在・重複(**分岐ごと**)、能力の不在・重複、循環、位相逆走、
	*    成果の相の逆行(BuildGraph 生成を PrepareView で読む)、同一位相キーの Modifies の曖昧順序 を検証し
	*    (違反ノードは外し、外れたことで壊れる依存を収束まで再検証)、
	*  - 依存(Produces→Requires/Optional/Modifies/ModifiesIfPresent、After/Before)を満たす実行順を
	*    位相+優先度をタイブレークに**分岐ごと**に導出し(辺は同じ分岐を走るノード間にだけ張る)、
	*  - 全成果の固定 slot 配置(RenderPipelineProductLayout)と能力の provider 表を作る。
	* インスタンス(PSO 等)は **検証を通った後**に RenderPipeline が生成し、<see cref="Bind"/> で計画に結び付ける。
	* 実行時の可変状態(成果ストア・警告の 1 回化)は RenderPipelineExecution が持つ = 計画自体はスレッド間で共有できる。
	*/
	struct ZNRENDERER_API RenderPipelinePlan final
	{
		struct Entry final
		{
			IRenderPipelineNode* node{ nullptr };    // Bind 後に有効(検証で外れたノードは生成されない = null)
			RenderPipelineNodeDeclaration declaration{};
			uint32_t recipeIndex{ 0 };  // Recipe での並び(同順位のタイブレーク)
			bool enabled{ true };       // 検証で外れたら false
		};

		std::vector<Entry> entries{};                                   // 実行順(enabled のものが有効。無効は末尾へ)
		std::vector<IRenderPipelineNode*> order{};                      // enabled のノード(全分岐の和の実行順。診断/FindNode 用)
		std::vector<IRenderPipelineNode*> branches[kRenderBranchCount]{}; // RenderBranch ごとの実行列(実行の真実)
		std::vector<std::u8string> errors{};                            // 検証エラー(ログ済み。テスト/診断用)
		std::unordered_map<uint32_t, IRenderPipelineNode*> capabilityProviders{}; // 能力名 → provider(実行順で先勝ち)
		RenderPipelineProductLayout layout{};                           // 成果の固定 slot 配置

		[[nodiscard]] const Entry* Find(StringId instanceId) const noexcept;
		[[nodiscard]] const Entry* Find(const IRenderPipelineNode* node) const noexcept;
		[[nodiscard]] const std::vector<IRenderPipelineNode*>& Branch(const RenderBranch branch) const noexcept
		{
			return branches[static_cast<size_t>(branch)];
		}
		[[nodiscard]] IRenderPipelineNode* CapabilityProvider(StringId capability) const noexcept;

		/**
		* 候補列(Recipe 順)から計画を作る(検証・順序・配置。インスタンスは作らない)。
		* missingIds = 登録簿に無くて作れなかった要求(検証エラーとして記録する)。
		*/
		[[nodiscard]] static std::unique_ptr<RenderPipelinePlan> Compile(Span<const RenderPipelineNodeCandidate> candidates,
			Span<const StringId> missingIds = {});

		/** 生成済みのインスタンスを entries(enabled・実行順)へ結び付け、order / branches / capabilityProviders を確定する。 */
		void Bind(Span<IRenderPipelineNode* const> enabledNodesInEntryOrder);

	private:
		std::vector<uint32_t> _branchOrder[kRenderBranchCount]{}; // 分岐ごとの entries index 列(Bind が node へ写す)
	};
}
