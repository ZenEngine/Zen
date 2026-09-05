#pragma once
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnCore/Misc/StringId.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* 成果タグの**型指紋**(名前 + サイズ + 整列)。RTTI を使わないので型そのものは持てないが、
	* 同じ名前の成果を別サイズの型で読み書きする取り違えは compile(Plan)と実行時(ProductStore)の両方で捕まえる。
	* 名前(kName)が成果の同一性の契約 — 別の型に同じ名前を付けてはいけない。
	*/
	struct RenderPipelineProductTypeInfo final
	{
		StringId name{};
		uint32_t size{ 0 };
		uint32_t align{ 0 };

		[[nodiscard]] bool Matches(const RenderPipelineProductTypeInfo& other) const noexcept
		{
			return name == other.name && size == other.size && align == other.align;
		}
	};

	/** 成果へのアクセス種別(宣言との突き合わせに使う)。 */
	enum class RenderPipelineProductAccess : uint8_t
	{
		Read,     // Read<T>: Requires / Modifies / ModifiesIfPresent / Produces(自分が書いた後)
		TryRead,  // TryRead<T> / OptionalProduct<T>: 上記 + Optional
		Write,    // Write<T> / TryMutable<T>: Produces / Modifies / ModifiesIfPresent
	};

	/**
	* 成果の**生成相**(寿命)。PrepareView で書く成果(SunTransmittance/FogVolume)は BuildGraph でも読めるが、
	* BuildGraph で書く成果は PrepareView では読めない。Produces<T>(phase) で生成相、Requires/Optional<T>(readPhase) で
	* 読む相を宣言し、compile が readPhase >= 生成相 を検査する(実行時も相の逆行を違反として検出する)。
	* scene 単位の準備(PrepareScene)は成果を持たない(feature の状態として scene に残る)。
	*/
	enum class RenderProductPhase : uint8_t
	{
		ViewPrepare = 0, // PrepareView で生成/読める
		GraphBuild = 1,  // BuildGraph で生成/読める(既定)
	};

	/**
	* ノードの**宣言**(compile の入力)。位相と優先度は「既定の並び」、依存(After/Before/Requires/Optional/
	* Produces/Modifies/ModifiesIfPresent)が実行順と妥当性の真実。
	* 実行時は core が「今実行中のノードの宣言」を成果ストアへ渡し、宣言していないアクセスを検出する
	* (Read は Requires/Modifies に無ければ違反、Write は Produces/Modifies/ModifiesIfPresent に無ければ違反)。
	*/
	struct RenderPipelineNodeDeclaration final
	{
		StringId id{};                                 // インスタンス id(Recipe の NodeRequest.instanceId。既定 = kNodeId)
		StringId typeId{};                             // 型 id(kNodeId)
		RenderPhase phase{ RenderPhase::BeforeRendering };
		uint32_t priority{ 0 };                        // 位相内の既定順((phase, priority) の tuple 比較。位相を跨がない)
		RenderBranchMask branches{ RenderBranchMask::MainAndDebugView }; // 実行する分岐(AfterOutput は既定 All)
		bool branchesExplicit{ false };
		std::vector<StringId> after{};                 // これらのノードより後(不在は無視)
		std::vector<StringId> before{};                // これらのノードより前(不在は無視)
		std::vector<StringId> required{};              // 必須成果(分岐ごとに producer 必須 / 実行時不在 = ノードを飛ばす)
		std::vector<StringId> optional{};              // 任意成果(順序だけ拘束。TryRead で読む)
		std::vector<StringId> produces{};              // 生成する成果(同じ分岐では producer は 1 ノードだけ)
		std::vector<StringId> modifies{};              // 既存成果の差し替え(producer 必須 / 実行時不在 = ノードを飛ばす)
		std::vector<StringId> modifiesIfPresent{};     // 任意成果の差し替え(順序だけ拘束。実行時不在でも走る。Write 可)
		std::vector<StringId> providesCapabilities{};  // 提供する能力(IOutputServices 等。QueryCapability で返す)
		std::vector<StringId> requiresCapabilities{};  // 必要な能力(provider が無ければ compile エラー)
		std::vector<RenderPipelineProductTypeInfo> productTypes{}; // 触れる成果の型指紋(compile が矛盾を検査)
		struct ProductPhase final
		{
			StringId product{};
			RenderProductPhase phase{ RenderProductPhase::GraphBuild };
		};
		std::vector<ProductPhase> producePhases{};     // Produces の生成相(未記載 = GraphBuild)
		std::vector<ProductPhase> readPhases{};        // Requires/Optional を読む相(未記載 = GraphBuild)

		[[nodiscard]] RenderProductPhase ProducePhaseOf(const StringId product) const noexcept
		{
			return PhaseOf(producePhases, product);
		}
		[[nodiscard]] RenderProductPhase ReadPhaseOf(const StringId product) const noexcept
		{
			return PhaseOf(readPhases, product);
		}

		[[nodiscard]] bool Allows(const StringId product, const RenderPipelineProductAccess access) const noexcept
		{
			const auto has = [product](const std::vector<StringId>& list) noexcept
			{
				for (const StringId entry : list)
				{
					if (entry == product)
					{
						return true;
					}
				}
				return false;
			};
			switch (access)
			{
			case RenderPipelineProductAccess::Read:
				return has(required) || has(modifies) || has(modifiesIfPresent) || has(produces);
			case RenderPipelineProductAccess::TryRead:
				return has(required) || has(modifies) || has(modifiesIfPresent) || has(produces) || has(optional);
			case RenderPipelineProductAccess::Write:
				return has(produces) || has(modifies) || has(modifiesIfPresent);
			}
			return false;
		}

	private:
		[[nodiscard]] static RenderProductPhase PhaseOf(const std::vector<ProductPhase>& list, const StringId product) noexcept
		{
			for (const ProductPhase& entry : list)
			{
				if (entry.product == product)
				{
					return entry.phase;
				}
			}
			return RenderProductPhase::GraphBuild;
		}
	};
}
