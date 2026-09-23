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
	class EntityComponent;
	class TypeInfo;
	class World;
	struct WorldTransform;

	/**
	* コンポーネント 1 型ぶんのデバッグ可視化(配置ギズモ)。component のプロパティと world transform
	* だけを読み、DebugDraw::* へ線分を発行する(one-shot = 毎フレーム積み直し)。描画側の状態
	* (GPU リソース等)には依存しない = Engine 層で完結する。
	*
	* 型別のトグルは各実装が自前の CVar(`viz.<名前>`)で持つ(<see cref="IsEnabled"/>)。
	* 全体のモード(Off/選択中のみ/全部)は WorldDebugVisualizer 側の `viz.Mode` が握る。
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

		virtual void Visualize(const EntityComponent& component, const WorldTransform& transform,
			bool selected) const = 0;
	};

	/**
	* コンポーネント可視化の統一入口(**グローバルサービス**。DebugDrawQueue / TransformGizmo と同格)。
	*
	* - 登録: 起動時に <see cref="RegisterEngineVisualizers"/>(明示登録。static 登録は不採用)。
	*   プラグイン/上位モジュールは Register で自型の visualizer を足せる。
	* - 駆動: EngineLoop が毎フレーム <see cref="VisualizeWorld"/> を呼ぶ(描画フラッシュより前)。
	*   発行は visualizer の <see cref="IComponentVisualizer::Category"/> のスコープで囲む
	*   (= ビューポートのショーフラグで per-view に消せる)。
	*   World を走査し、`viz.Mode`(0=Off / 1=選択中のみ / 2=全部)と型別トグルで絞って発行する。
	* - 選択: エディタの選択セット(EntityHandle raw)を <see cref="SetSelectedEntities"/> で受ける
	*   (SceneSync が binder への通知と同じ場所で push)。
	*/
	class ZNENGINE_API WorldDebugVisualizer final
	{
	public:
		[[nodiscard]] static WorldDebugVisualizer& Get() noexcept;

		WorldDebugVisualizer(const WorldDebugVisualizer&) = delete;
		WorldDebugVisualizer& operator=(const WorldDebugVisualizer&) = delete;

		void Register(std::unique_ptr<IComponentVisualizer> visualizer);

		/** エディタ選択セットの差し替え(raw 0 は無視)。 */
		void SetSelectedEntities(Span<const uint64_t> entityRaws);

		/** 毎フレーム 1 回(描画フラッシュ前)。viz.Mode=0 は即 return(走査コストなし)。 */
		void VisualizeWorld(World& world);

	private:
		WorldDebugVisualizer() = default;

		std::vector<std::unique_ptr<IComponentVisualizer>> _visualizers{};
		std::vector<const IComponentVisualizer*> _activeScratch{}; // VisualizeWorld のフレーム内スクラッチ(再利用)
		std::unordered_set<uint64_t> _selected{};
	};

	class ResourceManager;

	/**
	* エンジン標準の visualizer 群(ReflectionProbe / ライト / コライダー)を登録する(起動時に 1 回)。
	* resources = コンポーネントの TResourcePtr は id のみ(未解決)のことがあるため、メッシュコリジョン等の
	* アセット実体を要する可視化はここから解決する(描画 binder と同じ規約)。
	*/
	ZNENGINE_API void RegisterEngineVisualizers(ResourceManager& resources);
}
