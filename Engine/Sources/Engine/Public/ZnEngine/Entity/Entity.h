#pragma once
#include "SpatialComponent.h"
#include <ZnCore/Containers/InplaceVector.h>
#include <memory>

namespace zen
{
	class TypeInfo; // ZnCore/Reflection/TypeInfo.h(= C++ の型情報。C# 側ミラーは ZnClass)

	/**
	* シーンの配置オブジェクト。コンポーネントの集合を所有する(EE 流)。spatial component は親子階層を成し、
	* 最初の spatial が root になる。EntityWorld が Entity を所有(slot_map)。
	* unique_ptr 所有なので Entity は move-only(slot_map は move 可)。
	*/
	class Entity
	{
	public:
		/**
		* 型からコンポーネントを生成して追加する。spatial は親(未指定なら root、root 不在なら自身が root)へ attach。
		* `componentType` は EntityComponent 派生かつ reflection 登録(ZEN_REFLECT)済みでデフォルト構築可能なこと。
		*/
		void CreateComponent(const TypeInfo* componentType, ComponentID parentSpatialComponentID = ComponentID());

		/** 既存コンポーネントを追加し所有を引き取る(spatial は親 or root へ attach)。component は new 済みであること。 */
		void AddComponent(EntityComponent* component, ComponentID parentSpatialComponentID = ComponentID());

		/** このエンティティのコンポーネントを破棄する。 */
		void DestroyComponent(ComponentID componentID);

	private:
		[[nodiscard]] SpatialComponent* FindSpatialComponent(ComponentID id) const;

		SpatialComponent* _rootSpatialComponent{ nullptr };          // 非所有ビュー(_components が所有)
		InplaceVector<std::unique_ptr<EntityComponent>, 2> _components{}; // 所有
	};
}
