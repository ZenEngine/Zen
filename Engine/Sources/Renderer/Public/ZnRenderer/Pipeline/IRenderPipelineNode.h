#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRenderer/Pipeline/RenderPipelineDeclaration.h>
#include <ZnRenderer/Pipeline/RenderPipelineDesc.h>
#include <ZnRenderer/Pipeline/RenderPipelineProducts.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Misc/StringId.h>
#include <ZnCore/Reflection/TypeInfo.h> // HashReflectedName(型キー)
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	class PsoCache;
	class ShaderLibrary;
	struct RenderFrame;
	struct RenderScenePrepareContext;
	struct RenderPipelineNodeRequest;
	class RenderPipelineRecipe;

	/** ノード生成時に渡す共有サービス(パイプライン生成時の 1 回。ノードは必要な参照を自分で保持する)。 */
	struct RenderPipelineBuildContext final
	{
		rhi::Device& device;
		ShaderLibrary& shaders;
		PsoCache& psoCache;
		const RenderPipelineDesc& settings;                    // view 種別ごとの設定(ノードが読む。構成=どのノードを積むかは Recipe)
		const RenderPipelineNodeRequest* request{ nullptr };   // Recipe の要求(instanceId / params)。AddNode 経由は null
	};

	/** Describe() が使う流暢ビルダ。 */
	class ZNRENDERER_API RenderPipelineNodeDeclarationBuilder final
	{
	public:
		explicit RenderPipelineNodeDeclarationBuilder(RenderPipelineNodeDeclaration& declaration) noexcept
			: _declaration{ declaration }
		{
		}

		RenderPipelineNodeDeclarationBuilder& Phase(const RenderPhase phase, const uint32_t priority = 0) noexcept
		{
			_declaration.phase = phase;
			_declaration.priority = priority;
			return *this;
		}
		RenderPipelineNodeDeclarationBuilder& Branches(const RenderBranchMask mask) noexcept
		{
			_declaration.branches = mask;
			_declaration.branchesExplicit = true;
			return *this;
		}
		RenderPipelineNodeDeclarationBuilder& After(const char8_t* nodeId) { _declaration.after.emplace_back(nodeId); return *this; }
		RenderPipelineNodeDeclarationBuilder& Before(const char8_t* nodeId) { _declaration.before.emplace_back(nodeId); return *this; }
		/** 必須成果。同じ分岐に producer が無ければ compile エラー。実行時に不在ならノードを飛ばす。readPhase = 読む相。 */
		template<class Tag> RenderPipelineNodeDeclarationBuilder& Requires(const RenderProductPhase readPhase = RenderProductPhase::GraphBuild)
		{
			return Product<Tag>(_declaration.required, &_declaration.readPhases, readPhase);
		}
		/** 任意成果。順序だけ拘束(producer があれば後)。TryRead / OptionalProduct で読む。 */
		template<class Tag> RenderPipelineNodeDeclarationBuilder& Optional(const RenderProductPhase readPhase = RenderProductPhase::GraphBuild)
		{
			return Product<Tag>(_declaration.optional, &_declaration.readPhases, readPhase);
		}
		/** 生成する成果。同じ分岐では producer は 1 ノードだけ。phase = 生成相(PrepareView で書くなら ViewPrepare)。 */
		template<class Tag> RenderPipelineNodeDeclarationBuilder& Produces(const RenderProductPhase phase = RenderProductPhase::GraphBuild)
		{
			return Product<Tag>(_declaration.produces, &_declaration.producePhases, phase);
		}
		/** 既存成果の差し替え(producer 必須・実行時不在ならノードを飛ばす。Read/Write 可。BuildGraph のみ)。 */
		template<class Tag> RenderPipelineNodeDeclarationBuilder& Modifies() { return Product<Tag>(_declaration.modifies, nullptr, RenderProductPhase::GraphBuild); }
		/** 任意成果の差し替え(producer が無くてもよい・実行時不在でも走る。TryRead/Write 可)。 */
		template<class Tag> RenderPipelineNodeDeclarationBuilder& ModifiesIfPresent() { return Product<Tag>(_declaration.modifiesIfPresent, nullptr, RenderProductPhase::GraphBuild); }
		/** 能力の提供(QueryCapability(C::kCapabilityName) が non-null を返すこと)。 */
		template<class C> RenderPipelineNodeDeclarationBuilder& ProvidesCapability() { _declaration.providesCapabilities.emplace_back(C::kCapabilityName); return *this; }
		/** 能力の要求(provider が無ければ compile エラー)。 */
		template<class C> RenderPipelineNodeDeclarationBuilder& RequiresCapability() { _declaration.requiresCapabilities.emplace_back(C::kCapabilityName); return *this; }

	private:
		template<class Tag>
		RenderPipelineNodeDeclarationBuilder& Product(std::vector<StringId>& list,
			std::vector<RenderPipelineNodeDeclaration::ProductPhase>* phases, const RenderProductPhase phase)
		{
			const StringId key{ RenderPipelineBlackboard::Key<Tag>() };
			list.push_back(key);
			_declaration.productTypes.push_back(RenderPipelineBlackboard::TypeInfo<Tag>());
			if (phases != nullptr && phase != RenderProductPhase::GraphBuild)
			{
				phases->push_back(RenderPipelineNodeDeclaration::ProductPhase{ key, phase });
			}
			return *this;
		}

		RenderPipelineNodeDeclaration& _declaration;
	};

	/** ノード型の静的な宣言関数(インスタンスを作らずに compile できる。ZEN_RENDER_PIPELINE_NODE が Describe として宣言する)。 */
	using RenderPipelineNodeDescribeFn = void (*)(RenderPipelineNodeDeclarationBuilder& builder);

	/**
	* **パイプライン構成上の 1 ノード**(実行位置と機能構成を決めるオーケストレータ。Unity SRP の
	* ScriptableRenderPass / O3DE の Pass Request に相当)。GPU パスそのものは RenderGraph のパス(AddXxxPass /
	* XxxRenderer)で、ノードはそれらを文脈に結び付けて graph へ積む。
	*
	* ライフサイクル(core が SortKey ではなく compile 済みの実行順で回す):
	*  - `Describe`     : **静的**(インスタンス不要)。位相・依存・成果・能力・分岐を宣言する。compile は静的宣言だけで
	*                     検証し、**通った構成だけ**インスタンス(PSO 等の GPU 資源)を生成する。
	*  - `PrepareScene` : scene につき**エンジンフレーム** 1 回(全ノード・分岐に依らない)。view を持たない文脈
	*                     (RenderScenePrepareContext)で、スキニング/海洋シミュレーション等 view 非依存の feature 更新だけを行う。
	*                     カメラ依存(地形 LOD)は PrepareView。成果は書けない(scene の feature 状態として残す)。
	*  - `PrepareView`  : view ごと・活性分岐のノードだけ。view 依存の入力供給や永続履歴の準備。ここで書く成果は
	*                     Produces<T>(ViewPrepare) で宣言する。
	*  - `BuildGraph`   : 依存順に RenderGraph へ積み、成果を ctx.Write する。Requires/Modifies の成果が揃わないときは呼ばれない。
	*
	* 契約:
	*  - 状態(PSO・永続テクスチャ)はノードが所有する。テンポラル履歴は ViewportHistory(view 単位)に置く。
	*  - 成果は ctx から読む(宣言したものだけ。宣言外のアクセス・相の逆行は違反として検出される)。
	*  - 他ノードの**振る舞い**が要るときは能力(RenderPipelineCapabilities.h)を Requires し `ctx.pipeline.Capability<C>()`。
	*    能力の実装は成果を読まず、必要な値は引数で受ける(監査は呼び出し元の宣言で行われるため)。
	*  - 標準ノード同士の内部結合(`FindNode<T>()`・null 可)は **sealed** なノードにだけ許す(登録簿が差し替えを拒否する)。
	*  - 型キーは `ZEN_RENDER_PIPELINE_NODE(u8"Id")` で宣言する(id は型ごとに一意。同型を複数積むときは Recipe で instanceId を分ける)。
	*/
	class ZNRENDERER_API IRenderPipelineNode
	{
	public:
		virtual ~IRenderPipelineNode();

		/** 型 id(表示名兼 Recipe の既定 instanceId)。 */
		[[nodiscard]] virtual const char8_t* Name() const noexcept = 0;
		/** 型キー(FindNode<T>)。ZEN_RENDER_PIPELINE_NODE が実装する。 */
		[[nodiscard]] virtual uint32_t TypeKey() const noexcept = 0;
		/** 宣言(静的 Describe への転送。AddNode で渡された実体から宣言を取るときに使う)。 */
		virtual void Declare(RenderPipelineNodeDeclarationBuilder& builder) const = 0;
		/** 提供する能力の実体(ProvidesCapability<C>() した名前に対し C* を返す。既定 = null)。 */
		[[nodiscard]] virtual void* QueryCapability(StringId capability) noexcept;

		virtual void PrepareScene(RenderScenePrepareContext& ctx);
		virtual void PrepareView(RenderFrame& ctx);
		virtual void BuildGraph(RenderFrame& ctx) = 0;
	};

	/**
	* 型キー/表示名/静的宣言の宣言(クラス本体に置く)。`id` は u8 文字列リテラル(ノード型ごとに一意)。
	* クラスは `static void Describe(RenderPipelineNodeDeclarationBuilder&)` を実装する(位相・依存・成果・能力・分岐)。
	*/
#define ZEN_RENDER_PIPELINE_NODE(id)                                                            \
	static constexpr const char8_t* kNodeId{ id };                                              \
	[[nodiscard]] const char8_t* Name() const noexcept override { return kNodeId; }              \
	[[nodiscard]] uint32_t TypeKey() const noexcept override { return ::zen::HashReflectedName(kNodeId); } \
	void Declare(::zen::RenderPipelineNodeDeclarationBuilder& builder) const override { Describe(builder); }

	/** ノードの生成関数(1 パイプラインにつき 1 回。検証を通った構成に対してだけ呼ばれる。null は返さない)。 */
	using RenderPipelineNodeFactory = std::unique_ptr<IRenderPipelineNode> (*)(const RenderPipelineBuildContext& context);

	/** 標準の factory(explicit T(const RenderPipelineBuildContext&) を持つノード型用。Registry::Register<T> が使う)。 */
	template<class T>
	std::unique_ptr<IRenderPipelineNode> MakeRenderPipelineNode(const RenderPipelineBuildContext& context)
	{
		return std::make_unique<T>(context);
	}

	/** 登録簿の 1 項目(ノード型)。 */
	struct RenderPipelineNodeType final
	{
		StringId id{};
		RenderPipelineNodeFactory factory{ nullptr };
		RenderPipelineNodeDescribeFn describe{ nullptr }; // 静的宣言(インスタンス不要で compile する)
		bool sealed{ false };                              // true = 差し替え不可(他の標準ノードが具象型で結合している)
	};

	/**
	* 標準 Recipe の**カスタマイザ**(プラグインが既定構成へ介入する口)。DefaultRenderPipelineRecipe(settings) の末尾で
	* 登録順に呼ばれ、Recipe を書き換える(例: XeSS プラグインが r.XeSS 有効時に Taa を外して自分のノードを Output の前へ挿す)。
	* 判断材料(CVar 等)が変わったら NotifyRecipeInputsChanged() で世代を進める = 標準 Recipe 由来のパイプラインが
	* 次の取得時に作り直される(RenderSystem::GetOrCreateViewportPipeline / RebuildStalePipelines)。
	*/
	using RenderPipelineRecipeCustomizer = void (*)(RenderPipelineRecipe& recipe, const RenderPipelineDesc& settings);

	/**
	* **利用可能なノード型**の登録簿(O3DE の Pass Template 登録に相当)。登録しただけでは実行されない —
	* どのノードを採用するかは <see cref="RenderPipelineRecipe"/> が決める(登録 = 語彙、Recipe = 構成)。
	* エンジン標準は RegisterDefaultRenderPipelineNodes()(**未登録の id だけ**登録する = プラグインが同じ id を
	* 先に登録していても標準実装で上書きされない)。プロジェクト/プラグインは起動時に Register する(同一 id は上書き。
	* ただし **sealed** な標準ノードは差し替えできない = 拒否してエラーログ)。
	* 登録内容が変わると Generation が進む。既存パイプラインはプラグイン由来のノードを所有しているので、
	* unload 前に RenderSystem::RebuildStalePipelines() で Recipe から作り直す(古い DLL のコードを指したまま残さない)。
	* 標準 Recipe への介入は Recipe カスタマイザ(AddRecipeCustomizer)で行う(同じ世代機構に乗る)。
	*/
	class ZNRENDERER_API RenderPipelineNodeRegistry final
	{
	public:
		[[nodiscard]] static RenderPipelineNodeRegistry& Get() noexcept;

		RenderPipelineNodeRegistry(const RenderPipelineNodeRegistry&) = delete;
		RenderPipelineNodeRegistry& operator=(const RenderPipelineNodeRegistry&) = delete;

		/** 登録(同一 id の再登録は上書き。プラグインの差し替えもこれ)。false = sealed な id を差し替えようとした(拒否)。 */
		bool Register(const char8_t* id, RenderPipelineNodeFactory factory, RenderPipelineNodeDescribeFn describe);
		/** 未登録のときだけ登録する(エンジン標準用。true = 登録した)。 */
		bool RegisterIfAbsent(const char8_t* id, RenderPipelineNodeFactory factory, RenderPipelineNodeDescribeFn describe, bool sealed = false);

		/**
		* 型から 1 行で登録する(kNodeId / factory / static Describe を型から取る)。ノード型の要件 = ZEN_RENDER_PIPELINE_NODE +
		* `static void Describe(RenderPipelineNodeDeclarationBuilder&)` + `explicit T(const RenderPipelineBuildContext&)`。
		* 定型(id・factory・Describe の 3 点セットを手で並べる)を無くす = 新ノードの追加はクラス 1 つ + この 1 行。
		*/
		template<class T>
		bool Register()
		{
			return Register(T::kNodeId, &MakeRenderPipelineNode<T>, &T::Describe);
		}
		template<class T>
		bool RegisterIfAbsent(const bool sealed = false)
		{
			return RegisterIfAbsent(T::kNodeId, &MakeRenderPipelineNode<T>, &T::Describe, sealed);
		}
		template<class T>
		void Unregister()
		{
			Unregister(T::kNodeId);
		}
		/** 登録解除(プラグイン unload 用。未登録は no-op。sealed は解除できない)。 */
		void Unregister(const char8_t* id);
		[[nodiscard]] const RenderPipelineNodeType* Find(StringId id) const noexcept;
		[[nodiscard]] bool IsSealed(StringId id) const noexcept;
		[[nodiscard]] size_t Count() const noexcept { return _entries.size(); }
		/** 登録内容の世代(Register/Unregister/Clear で進む。パイプラインの陳腐化判定)。 */
		[[nodiscard]] uint64_t Generation() const noexcept { return _generation; }
		/** 登録を全て外す(テスト用。sealed も外す。カスタマイザも外す)。 */
		void Clear();

		//--- 標準 Recipe のカスタマイザ(プラグイン用) ---

		/** カスタマイザを登録する(同一 id は上書き)。世代が進む。 */
		void AddRecipeCustomizer(const char8_t* id, RenderPipelineRecipeCustomizer customizer);
		/** カスタマイザを外す(未登録は no-op)。世代が進む。 */
		void RemoveRecipeCustomizer(const char8_t* id);
		/** カスタマイザの判断材料(CVar 等)が変わった = 標準 Recipe 由来のパイプラインを作り直すべき。世代が進む。 */
		void NotifyRecipeInputsChanged() noexcept { ++_generation; }
		/** 登録順に全カスタマイザを適用する(DefaultRenderPipelineRecipe が呼ぶ)。 */
		void ApplyRecipeCustomizers(RenderPipelineRecipe& recipe, const RenderPipelineDesc& settings) const;
		[[nodiscard]] size_t RecipeCustomizerCount() const noexcept { return _customizers.size(); }

	private:
		struct Customizer final
		{
			StringId id{};
			RenderPipelineRecipeCustomizer fn{ nullptr };
		};
		RenderPipelineNodeRegistry() = default;
		std::vector<RenderPipelineNodeType> _entries{};
		std::vector<Customizer> _customizers{};
		uint64_t _generation{ 1 };
	};

	/** エンジン標準ノード群を登録する(未登録の id だけ。冪等)。RenderSystem の生成時と RenderPipeline の生成時に呼ばれる。 */
	ZNRENDERER_API void RegisterDefaultRenderPipelineNodes();
}
