#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRenderCore/DebugDrawCategory.h>
#include <cstdint>
#include <memory>
#include <unordered_set>
#include <vector>

namespace zen
{
	class DebugDrawQueue;
	class EntityComponent;
	class TypeInfo;
	class World;
	struct WorldTransform;

	/**
	* visualizer がどの個体を描くか(`viz.Mode`=1 の既定動作での方針)。
	*  - AllInstances: 選択に関係なく全個体(スプラインの曲線・プレイヤー開始地点・地形ボリュームの足跡・
	*    ショーフラグで明示的に出したコリジョン)。**置いた物がどこにあるか**を示す印。
	*  - SelectedOnly: 選択中の個体だけ(ライトの減衰範囲・プローブの影響境界・デカールの投影ボックス)。
	*    **範囲**の表示で、全個体ぶん出すと画面が埋まる。
	*/
	enum class ComponentVisualizerScope : uint8_t
	{
		AllInstances,
		SelectedOnly,
	};

	/** DebugDrawCategory 1 つぶんのビット(<see cref="ComponentVisualizeContext::shownCategories"/> 用)。 */
	[[nodiscard]] constexpr uint32_t DebugDrawCategoryBit(const DebugDrawCategory category) noexcept
	{
		return 1u << static_cast<uint32_t>(category);
	}

	/**
	* 1 フレームの可視化の入力(書き手 = フレーム駆動側)。
	*/
	struct ComponentVisualizeContext final
	{
		/**
		* この world を描くビューのどれかで表示中の分類(DebugDrawCategoryBit の和)。どのビューでも
		* 隠れている分類の visualizer は呼ばない(= 既定で非表示のコリジョンに全コライダーぶんの線を積まない)。
		* 描く側(DebugDrawPass)もビューごとにショーフラグで絞るので、ここは発行量を減らすための枝刈り。
		*/
		uint32_t shownCategories{ ~0u };
		/**
		* プレイ中の world(PIE)。配置ギズモは編集の道具なので出さない(`viz.Mode`=2 のときだけ出す)。
		* エディタの無いスタンドアロン起動は <see cref="WorldDebugVisualizer::SetEditorAttached"/> 側で落とす。
		*/
		bool playWorld{ false };
	};

	/**
	* コンポーネント 1 型ぶんのデバッグ可視化(配置ギズモ)。component のプロパティと world transform
	* だけを読み、渡されたキュー(その World の描画シーンのもの)へ線分を発行する(one-shot = 毎フレーム積み直し)。描画側の状態
	* (GPU リソース等)には依存しない = Engine 層で完結する。
	*
	* 型別のトグルは各実装が自前の CVar(`viz.<名前>`)で持つ(<see cref="IsEnabled"/>)。
	* どの個体を描くか(全個体 / 選択中だけ)は各実装の <see cref="Scope"/>。全体のモード
	* (Off / 既定 = 各 visualizer の方針 / 全部)は WorldDebugVisualizer 側の `viz.Mode` が握る。
	*/
	class ZNENGINE_API IComponentVisualizer
	{
	public:
		virtual ~IComponentVisualizer() = default;

		/** 対象 component 型(派生も含めてマッチ = TypeInfo::IsChildOf)。 */
		[[nodiscard]] virtual const TypeInfo& TargetType() const = 0;

		/** 型別トグル(`viz.<名前>` CVar)。false なら Visualize は呼ばれない。 */
		[[nodiscard]] virtual bool IsEnabled() const = 0;

		/**
		* 発行する線分の用途分類。**ビューポートのショーフラグ**(「表示 ▾」)がこの分類で絞るので、
		* CVar = エンジン全体のトグル / 分類 = この viewport だけ切る口、の二層になる。
		* Default を返すとどのビューでも消せない = 分類を持つなら必ず返すこと。
		*/
		[[nodiscard]] virtual DebugDrawCategory Category() const = 0;

		/** どの個体を描くか(`viz.Mode`=1 のとき効く。2 = 全部は方針を無視して全個体)。 */
		[[nodiscard]] virtual ComponentVisualizerScope Scope() const = 0;

		/** draw = この World の描画シーンのデバッグ線キュー(WorldDebugVisualizer が渡す。分類のスコープは囲み済み)。 */
		virtual void Visualize(const EntityComponent& component, const WorldTransform& transform,
			bool selected, DebugDrawQueue& draw) const = 0;
	};

	/**
	* コンポーネント可視化の統一入口(**グローバルサービス**。TransformGizmo と同格)。発行先は World ごと(World::DebugDrawSink)。
	*
	* - 登録: 起動時に <see cref="RegisterEngineVisualizers"/>(明示登録。static 登録は不採用)。
	*   プラグイン/上位モジュールは Register で自型の visualizer を足せる。
	* - 駆動: EngineLoop が毎フレーム <see cref="VisualizeWorld"/> を呼ぶ(描画フラッシュより前)。
	*   発行は visualizer の <see cref="IComponentVisualizer::Category"/> のスコープで囲む
	*   (= ビューポートのショーフラグで per-view に消せる)。
	*   visualizer の対象型ごとに World の型索引(`World::ComponentsOf(type)`。Docs/Design/WorldTypeIndex.md §6。Entity 数に
	*   依存しない)を回し、`viz.Mode`(0=Off / 1=各 visualizer の方針(<see cref="IComponentVisualizer::Scope"/>)/
	*   2=全個体)・型別トグル・表示中の分類(<see cref="ComponentVisualizeContext"/>)で絞って発行する。
	* - 選択: エディタの選択セット(EntityHandle raw)を <see cref="SetSelectedEntities"/> で受ける
	*   (SceneSync が binder への通知と同じ場所で push)。
	*/
	class ZNENGINE_API WorldDebugVisualizer final
	{
	public:
		[[nodiscard]] static WorldDebugVisualizer& Get() noexcept;

		/** テスト用の独立インスタンス(本番はグローバルの <see cref="Get"/> だけを使う)。 */
		WorldDebugVisualizer() = default;
		WorldDebugVisualizer(const WorldDebugVisualizer&) = delete;
		WorldDebugVisualizer& operator=(const WorldDebugVisualizer&) = delete;

		void Register(std::unique_ptr<IComponentVisualizer> visualizer);

		/** エディタ選択セットの差し替え(raw 0 は無視)。 */
		void SetSelectedEntities(Span<const uint64_t> entityRaws);

		/**
		* この world を編集中のエディタが繋がっているか(書き手 = SceneSync。毎フレーム)。false のとき
		* (スタンドアロン起動・エディタ未接続)は配置ギズモを出さない(`viz.Mode`=2 のときだけ出す)。
		*/
		void SetEditorAttached(const bool attached) noexcept { _editorAttached = attached; }

		/** 毎フレーム 1 回(描画フラッシュ前)。viz.Mode=0 / 描く visualizer が無いときは即 return(走査コストなし)。 */
		void VisualizeWorld(World& world, const ComponentVisualizeContext& context = {});

	private:
		std::vector<std::unique_ptr<IComponentVisualizer>> _visualizers{};
		std::vector<const IComponentVisualizer*> _activeScratch{}; // VisualizeWorld のフレーム内スクラッチ(再利用)
		std::unordered_set<uint64_t> _selected{};
		bool _editorAttached{ false };
	};

	class ResourceManager;

	/**
	* エンジン標準の visualizer 群(ReflectionProbe / ライト / コライダー)を登録する(起動時に 1 回)。
	* resources = コンポーネントの TResourcePtr は id のみ(未解決)のことがあるため、メッシュコリジョン等の
	* アセット実体を要する可視化はここから解決する(描画 binder と同じ規約)。
	*/
	ZNENGINE_API void RegisterEngineVisualizers(ResourceManager& resources);

	/** 同上を指定の登録先へ(テストが独立インスタンスで本番の visualizer を検証するため)。 */
	ZNENGINE_API void RegisterEngineVisualizers(WorldDebugVisualizer& registry, ResourceManager& resources);
}
