#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/EntityHandle.h>

namespace zen
{
	class Entity;
	class EntityComponent;
	class ScriptComponent;

	/**
	* World の構造変更(entity 破棄・component 追加/削除)の購読口。
	* SceneSync 経由か直接 API(<see cref="World::DestroyEntity"/> / <see cref="Entity::DestroyComponent"/>)かに
	* よらず必ず発火する=描画 binding / スクリプトインスタンス等の「World 外の付随状態」がリークしない土台。
	*
	* 規約:
	*  - 登録は非所有(<see cref="World::AddObserver"/>)。購読者は自分の ctor/dtor で RAII 登録/解除する
	*    (World より先に解除する契約。World dtor の残存 check が守る)
	*  - 破棄の通知は**実際に壊す直前**に飛ぶ。遅延 API(DestroyEntity / DestroyComponent)なら同期点
	*    World::FlushPendingDestroys の中、即時 API(*Immediate)ならその呼び出しの中(Docs/Design/DeferredDestroy.md)
	*  - コールバック中に World を変更しない・観測者の登録/解除をしない(単一書き手のゲームスレッド前提)。
	*    例外: 遅延破棄の**要求**は可(キューへ積まれるだけで、同じ flush の続きで処理される)
	*  - World 破棄時(dtor)は通知しない(観読者は既に解除済みの契約)
	*/
	class ZNENGINE_API WorldObserver
	{
	public:
		virtual ~WorldObserver() = default;

		/**
		* entity 破棄の**直前**(components はまだ読める)。子孫を含む各 entity について、
		* 子が先・親が後の順で呼ばれる。このとき component 単位の OnComponentRemoving は呼ばれない
		* (entity 全体の破棄に含意される=購読者は entity 単位で後始末する)。
		*/
		virtual void OnEntityDestroyed(EntityHandle id, Entity& entity)
		{
			(void)id; (void)entity;
		}

		/** component 追加の**直後**(フィールドは呼び出し側の初期値のまま。プロパティ適用は後から来ることがある)。 */
		virtual void OnComponentAdded(EntityHandle id, Entity& entity, EntityComponent& component)
		{
			(void)id; (void)entity; (void)component;
		}

		/** component 破棄の**直前**(まだ読める)。 */
		virtual void OnComponentRemoving(EntityHandle id, Entity& entity, EntityComponent& component)
		{
			(void)id; (void)entity; (void)component;
		}

		/**
		* entity が**完成した**(component が全て付き、フィールドも適用済み)。生成器が明示的に発火する。
		*
		* OnComponentAdded ではフィールドがまだ初期値なので、描画側はそこで同期しても正しい値を得られない
		* (変更検出=MarkChanged 経由の反映は PreRender flush 時点なのでフィールド適用済み)。Prefab の
		* 実体化のように「Engine 内で entity を組み立てて**同フレーム即時に**描画へ乗せる」経路のために、
		* **完成の通知**を分けて持つ。
		* World::CreateEntity 自体は発火しない(組み立て途中を観測させないため)。
		*/
		virtual void OnEntityReady(EntityHandle id, Entity& entity)
		{
			(void)id; (void)entity;
		}

		/**
		* 既存のスクリプトのアンカーの値(<see cref="ScriptComponent::GetFields"/>)が置き換わった(エディタの編集の再送・
		* cooked の spawn で参照を引いた後の値)。新しいアンカーの値は OnComponentAdded の時点で既に入っている。
		* スクリプトの値はこの 2 つの通知だけで届く = どの World でも同じ経路(Docs/Design/LevelTransition.md §2.1)。
		*/
		virtual void OnScriptValuesChanged(EntityHandle id, Entity& entity, ScriptComponent& anchor)
		{
			(void)id; (void)entity; (void)anchor;
		}

		/**
		* スクリプトの取り付けのバッチ(入れ子可)。begin〜end の間に取り付いたスクリプトは、インスタンスの生成と値の適用まで
		* で止め、ライフサイクル(取り付け完了・有効化)は end でまとめて呼ぶ = 初期化コードに「参照先がまだ居ない途中の状態」を
		* 見せない。まとめて個体を作る経路(cooked の spawn / エディタのスナップショット)が <see cref="World::BeginAttachBatch"/> で括る。
		*/
		virtual void OnAttachBatchBegin() {}
		virtual void OnAttachBatchEnd() {}
	};
}
