#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPipelineCapabilities.h>
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/Pipeline/RenderPipelineDesc.h>
#include <ZnRenderer/Pipeline/RenderPipelineExecution.h>
#include <ZnRenderer/Pipeline/RenderPipelinePlan.h>
#include <ZnRenderer/Pipeline/RenderPipelineRecipe.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderViewSettings.h>   // ViewMode(ジッタ注入の要否判定 / 分岐選択)
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Misc/StringId.h>
#include <ZnCore/Reflection/TypeInfo.h> // HashReflectedName(FindNode<T>)
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace zen
{
	class PsoCache;
	class RenderGraph;
	class RenderScene;
	class RenderView;
	class ViewportHistory;
	class ShaderLibrary;

	/**
	* 1 view を描く**実行計画の実行者**(Unity SRP の ScriptableRenderer / O3DE の RPI RenderPipeline 相当)。
	*
	* 構成(Recipe)→ 登録簿の**静的宣言**を collect → **compile・validate**(producer の存在/重複を分岐ごとに、能力、
	* 循環、id 重複、位相逆走、成果の型指紋・相、Modifies の曖昧順序)→ 通った構成だけノードを生成(PSO 等)→ 確定した
	* 実行計画(RenderPipelinePlan。不変)。フレームでは分岐を 1 つ選び、PrepareScene(scene につきエンジンフレーム 1 回・
	* 全ノード)→ PrepareView → BuildGraph を分岐の計画順に回す。Requires/Modifies の成果が揃わないノードは飛ばす(fallback)。
	* 実行ごとの可変状態(成果ストア・診断)は RenderPipelineExecution(ViewportHistory 所有)にあり、計画(Plan)は不変。
	*
	* **スレッド契約**: 1 つの RenderPipeline 実体は Render 呼び出し単位で単一スレッド(ノードはパス実体と永続リソースを
	* 所有し、その一部は view 依存の可変状態を持ち得る)。並列に描くときは **viewport ごとに別実体**を使う
	* (RenderSystem::GetOrCreateViewportPipeline がそうしている。PSO は PsoCache で共有されるので実体の重複は軽い)。
	* 同一実体で複数 view を並列構築する契約は持たない(将来 VR 左右眼で要るなら、ノードの view 依存状態を
	* ViewportHistory へ移す監査を済ませてから契約を広げる)。
	* 本クラスは「型に依らない部分」だけを持ち、描画機能の実体は各ノード(Private/Pipeline/Nodes)。
	*
	* <see cref="Render"/> は「準備済みの view(定数 upload 済み)+ scene」を受けて RenderGraph へパス群を積み、
	* 最終 lit color を返す。view の準備(camera → RenderView・per-view 定数)は結線層(RenderViewport)の責務。
	* テンポラル履歴は ViewportHistory(RenderSystem 所有・ViewportId 対応)が所有し、パイプライン再生成で失わない。
	*/
	class ZNRENDERER_API RenderPipeline final
	{
	public:
		/** 標準 Recipe(DefaultRenderPipelineRecipe(settings))で生成する。 */
		RenderPipeline(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache,
			const RenderPipelineDesc& settings = {});
		/** 明示 Recipe で生成する(settings はノードが読む view 種別設定)。 */
		RenderPipeline(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache,
			const RenderPipelineRecipe& recipe, const RenderPipelineDesc& settings);
		~RenderPipeline();

		RenderPipeline(const RenderPipeline&) = delete;
		RenderPipeline& operator=(const RenderPipeline&) = delete;

		/**
		* scene 単位の準備(スキニング/海洋シミュレーション等の view 非依存 feature 更新)を graph へ積む。
		* scene につきエンジンフレーム(device のフレーム番号)1 回だけ実際に走る(RenderScene::TryBeginFramePrepare)。
		* Render() が内部で呼ぶので通常は呼ばなくてよい。view の分岐に依らず全ノードの PrepareScene を回す。
		*/
		void PrepareScene(RenderGraph& graph, const RenderScene& scene);

		/**
		* view 1 枚ぶんのパス群を graph へ積み、最終 lit color を返す。
		* `view` はサイズ・viewProj・per-view 定数(ViewConstants)が設定済みであること。
		* `state` は view(ViewportId)対応のテンポラル状態 + 実行状態(RenderSystem::GetOrCreateViewState)。
		* `scene` が null なら空のシーンを描く(クリアのみ)。同一実体への呼び出しは直列(上のスレッド契約)。
		* 返すのは FinalColor(LDR)。`outHdrOutputColor` を渡すと、HDR 表示(view.GetDisplayOutput())で Tonemap が書いた
		* HdrOutputColor(表示リニア)をそこへ返す(SDR 表示・置き換え表示では無効ハンドル)。HdrOutput.md §3。
		*/
		[[nodiscard]] RGTextureHandle Render(RenderGraph& graph, const RenderScene* scene,
			RenderView& view, ViewportHistory& state, RGTextureHandle* outHdrOutputColor = nullptr);

		//--- 構成 ---

		/** 生成時の設定(ノードが読む)。 */
		[[nodiscard]] const RenderPipelineDesc& Settings() const noexcept { return _settings; }
		/** 採用構成(Recipe。AddNode で足したノードも要求として追記される)。 */
		[[nodiscard]] const RenderPipelineRecipe& Recipe() const noexcept { return _recipe; }
		/** compile 済みの実行計画(順序・分岐列・検証結果・成果配置。診断/テスト用)。 */
		[[nodiscard]] const RenderPipelinePlan& Plan() const noexcept { return *_plan; }
		/** 直近の compile で検証エラーが出たか(policy に従い、外して続行 or 直前の良い計画を維持している)。 */
		[[nodiscard]] bool HasValidationErrors() const noexcept;
		/** 直近の compile のエラー列(LastKnownGood で古い計画を使っていても、失敗した compile の内容)。 */
		[[nodiscard]] const std::vector<std::u8string>& LastCompileErrors() const noexcept { return _lastErrors; }

		/**
		* 診断(コンソール `renderpipeline.dump`): 計画を人が読める文字列にする — 分岐ごとの実行順と**その理由**(どの成果/After の
		* 辺で前後が決まったか。辺が無ければ位相+優先度と Recipe 順)、各ノードの宣言(Requires/Optional/Produces/Modifies/能力)、
		* 検証で外れたノードと理由、成果の配置(サイズ/整列/生成相)。execution を渡すと直近の Render の分岐と
		* 「成果不足で飛ばしたノード」も出す。将来の担当者が「なぜこの順で走っているか」をコードを読まずに答えるためのもの。
		*/
		[[nodiscard]] std::u8string DescribePlan(const RenderPipelineExecution* execution = nullptr) const;

		/**
		* 生成後にノードを足す(所有を引き取る。再 compile)。プロジェクト/エディタ機能が特定 viewport へ
		* 挿す口。全パイプライン共通なら登録簿 + Recipe で表す。**transactional**: 検証を通らなければ(policy=LastKnownGood
		* または アサート無効時)ノードは捨てられ null を返し、既存の計画/ノードは無傷。通れば追加した実体を返す。
		* instanceId = node->Name()。Recipe にも要求として追記される(Recipe() が常に現在の構成を表す)。
		*/
		IRenderPipelineNode* AddNode(std::unique_ptr<IRenderPipelineNode> node);

		/**
		* Recipe から全ノードを作り直す(登録簿の変更 = プラグイン load/unload 後、または Recipe カスタマイザの入力変化)。
		* **transactional**: 新しい構成が検証を通ったときだけ差し替え、失敗なら既存のノード/計画をそのまま残して false を返す。
		* 標準 Recipe から生成したパイプラインは Recipe を DefaultRenderPipelineRecipe(settings) で**再生成**する
		* (登録簿の Recipe カスタマイザ = プラグインの差し替えが反映される)。明示 Recipe のものはその Recipe のまま。
		* AddNode で足した所有ノードは登録簿に無いので作り直せない(警告して外す)。RenderSystem::RebuildStalePipelines が呼ぶ。
		*/
		bool Rebuild();
		/**
		* Recipe を差し替えて作り直す(transactional。失敗なら Recipe も元に戻す)。Rebuild が失敗したときの
		* フォールバック(標準 Recipe へ戻して古いプラグインコードへの参照を断つ)に使う。
		*/
		bool RebuildWithRecipe(const RenderPipelineRecipe& recipe);
		/** 生成時の登録簿世代(RenderPipelineNodeRegistry::Generation と違えば陳腐)。 */
		[[nodiscard]] uint64_t RegistryGeneration() const noexcept { return _registryGeneration; }

		/** 型キーでノードを引く(未搭載/検証で外れた場合は null。同型複数なら実行順で最初)。 */
		template<class T>
		[[nodiscard]] T* FindNode() const noexcept
		{
			return static_cast<T*>(FindNodeByKey(HashReflectedName(T::kNodeId), T::kNodeId));
		}
		/** instanceId でノードを引く(同上)。 */
		[[nodiscard]] IRenderPipelineNode* FindNode(StringId instanceId) const noexcept;

		/**
		* 能力を引く(RenderPipelineCapabilities.h)。provider が無ければ null。
		* Describe で RequiresCapability<C>() したノードからは non-null が保証される(compile が検証)。
		*/
		template<class C>
		[[nodiscard]] C* Capability() const noexcept
		{
			static const StringId key{ C::kCapabilityName };
			IRenderPipelineNode* const provider{ _plan->CapabilityProvider(key) };
			return provider != nullptr ? static_cast<C*>(provider->QueryCapability(key)) : nullptr;
		}

		/** 実行順のノード列(全分岐の和。分岐ごとの実際の列は Plan())。診断/テスト用。 */
		[[nodiscard]] const std::vector<IRenderPipelineNode*>& Nodes() const noexcept;

		/** view の表示モードから実行分岐を選ぶ(Wireframe / バッファ可視化 / 通常)。 */
		[[nodiscard]] static RenderBranch SelectBranch(ViewMode viewMode) noexcept;

		/** 成果の宣言違反の累計(全 view の Render 合算。0 が正常。テスト/診断用)。 */
		[[nodiscard]] uint32_t DeclarationViolations() const noexcept { return _declarationViolations.load(std::memory_order_relaxed); }

		//--- 結線層/エディタ向けの便宜口(能力への転送。provider 不在なら no-op)---

		/**
		* この view のテンポラル設定(内部解像度比 + サブピクセルジッタ)を解決する(ITemporalJitterProvider への転送)。
		* 置き換え表示の分岐(Wireframe / バッファ可視化)とパストレーサ有効時は active=false・等倍(ジッタ無し)。
		* provider 不在(Taa も外部アップスケーラも無い構成)も active=false。結線層(ViewportRenderer)が view を組む前に呼ぶ。
		*/
		[[nodiscard]] ITemporalJitterProvider::Result ResolveTemporalViewSetup(const RenderViewSettings& settings,
			const ITemporalJitterProvider::Request& request) const;

		/** GPU ピックを要求する(IPickingServices への転送。無ければ no-op)。 */
		void RequestPick(uint32_t x, uint32_t y);
		/** 完了したピック結果を取り出す(同上。true = outPickingId 有効。0 = 何もない)。 */
		[[nodiscard]] bool TryConsumePick(uint64_t currentFrameIndex, uint32_t& outPickingId);

	private:
		struct Owned final
		{
			std::unique_ptr<IRenderPipelineNode> node;
			StringId instanceId{};
			bool fromRecipe{ true }; // false = AddNode(登録簿に無い。Rebuild では作り直せない)
		};
		/** compile 結果 + 新たに生成したノード(採用前の一時状態。transactional な差し替えの単位)。 */
		struct Build final
		{
			std::unique_ptr<RenderPipelinePlan> plan;
			std::vector<Owned> created{}; // 検証を通って新規生成した実体(採用しなければ破棄)
		};

		[[nodiscard]] IRenderPipelineNode* FindNodeByKey(uint32_t typeKey, const char8_t* id) const noexcept;
		/**
		* Recipe から compile し、通った構成のノードを生成する(reuseExisting = 同じ instanceId の既存実体を流用)。
		* _owned は触らない。返値の plan->errors が空でなければ呼び側が policy に従って採用/破棄を決める。
		*/
		[[nodiscard]] Build Compile(bool reuseExisting);
		/** Build を採用する(所有を計画順に組み替え、計画から外れた旧ノードは逆順破棄)。 */
		void Adopt(Build&& build);
		/** 検証エラーを policy で処理する。true = 採用してよい。 */
		[[nodiscard]] bool Accept(const Build& build);

		rhi::Device& _device;
		ShaderLibrary& _shaders;
		PsoCache& _psoCache;
		RenderPipelineDesc _settings;
		RenderPipelineRecipe _recipe;
		bool _recipeIsDefault{ false };               // true = DefaultRenderPipelineRecipe(settings) 由来(Rebuild で再生成する)
		std::vector<Owned> _owned{};                  // 生成順(所有。破棄は逆順)
		std::unique_ptr<RenderPipelinePlan> _plan;    // 採用中の計画(不変。非所有ポインタの実行順)
		std::vector<std::u8string> _lastErrors{};     // 直近 compile のエラー
		uint64_t _registryGeneration{ 0 };
		std::atomic<uint32_t> _declarationViolations{ 0 };
	};
}
