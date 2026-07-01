#pragma once
#include "EntityComponent.h"
#include "EntityId.h"
#include <ZnEngine/EngineApi.h>
#include <ZnCore/Containers/InplaceVector.h>
#include <memory>
#include <string>
#include <vector>

namespace zen
{
	class TypeInfo;     // ZnCore/Reflection/TypeInfo.h(= C++ の型情報。C# 側ミラーは ZnClass)
	class EntityWorld;  // 階層(親子)の張り替えを管理する所有者

	/**
	* シーンの配置オブジェクト(Unity の GameObject 相当)。コンポーネントの集合を<b>フラット</b>に所有する
	* (コンポーネント間の階層は持たない)。transform の親子は<b>エンティティ階層</b>(<see cref="GetChildren"/>)で表し、
	* 張り替えは <see cref="EntityWorld"/> が管理する。EntityWorld が Entity を所有(slot_map)。move-only。
	*/
	class Entity
	{
	public:
		// ----- 名前(GameObject 名相当)-----
		[[nodiscard]] const std::string& GetName() const noexcept { return _name; }
		void SetName(std::string name) { _name = std::move(name); }

		// ----- エンティティ階層(transform 親子)。張り替えは EntityWorld::SetParent / Reparent -----
		[[nodiscard]] EntityId GetParent() const noexcept { return _parent; }
		[[nodiscard]] const std::vector<EntityId>& GetChildren() const noexcept { return _children; }

		// ----- コンポーネント(フラット)-----
		/**
		* 型からコンポーネントを生成して追加する(フラット)。
		* `componentType` は EntityComponent 派生かつ reflection 登録(ZEN_REFLECT)済みでデフォルト構築可能なこと。
		*/
		ZNENGINE_API void CreateComponent(const TypeInfo* componentType);

		/** 既存コンポーネントを追加し所有を引き取る(フラット)。component は new 済みであること。 */
		ZNENGINE_API void AddComponent(EntityComponent* component);

		/** このエンティティのコンポーネントを破棄する。 */
		ZNENGINE_API void DestroyComponent(ComponentID componentID);

		/** 所有する各コンポーネントへ fn(EntityComponent&) を適用する(ライト収集などの走査用)。 */
		template<typename F>
		void ForEachComponent(F&& fn) const
		{
			for (const std::unique_ptr<EntityComponent>& component : _components)
			{
				fn(*component);
			}
		}

	private:
		friend class EntityWorld; // _name/_parent/_children は EntityWorld(階層の真実)が更新する

		std::string _name;
		EntityId _parent{};                  // 既定(raw 0)= ルート(親なし)
		std::vector<EntityId> _children{};

		InplaceVector<std::unique_ptr<EntityComponent>, 2> _components{}; // 所有(フラット)
	};
}
