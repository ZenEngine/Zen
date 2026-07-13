#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h> // 構造変更(component 追加/削除)の観測者への通知点
#include <ZnCore/Reflection/TypeInfo.h>
#include <new>
#include <utility>

namespace zen
{
	namespace
	{
		// コンポーネント ID 採番(当面プロセス内ユニーク・単一スレッド前提)。
		uint64_t g_nextComponentId{ 1 };
	}

	EntityComponent* Entity::CreateComponent(const TypeInfo* componentType)
	{
		if (componentType == nullptr || !componentType->CanConstruct())
		{
			return nullptr;
		}
		// 型からデフォルト構築する(EntityComponent 派生・単一継承で先頭サブオブジェクト前提)。
		// alignment は既定 new 境界内を想定(過大アラインのコンポーネントは未対応)。
		void* memory{ ::operator new(componentType->GetSize()) };
		componentType->ConstructAt(memory);
		EntityComponent* component{ static_cast<EntityComponent*>(memory) };
		AddComponent(component);
		return component;
	}

	void Entity::AddComponent(EntityComponent* component)
	{
		if (component == nullptr)
		{
			return;
		}
		component->_id = ComponentID{ g_nextComponentId++ };
		_components.push_back(std::unique_ptr<EntityComponent>(component)); // フラット(階層なし)
		// World 所属エンティティなら観測者へ通知する(World 未所属=単体構築のテスト等は無通知)。
		if (_world != nullptr)
		{
			_world->NotifyComponentAdded(_id, *this, *component);
		}
	}

	EntityComponent* Entity::FindComponentByType(TSubclassOf<EntityComponent> componentClass)
	{
		const TypeInfo* type{ componentClass.Get() };
		if (type == nullptr)
		{
			return nullptr;
		}
		for (const std::unique_ptr<EntityComponent>& component : _components)
		{
			// 実型の完全一致(&TypeInfo は型ごとに一意)。派生を拾いたい場面は FindComponentByType<T>() を使う。
			if (&component->GetTypeInfo() == type)
			{
				return component.get();
			}
		}
		return nullptr;
	}

	void Entity::DestroyComponent(ComponentID componentID)
	{
		for (size_t i{ 0 }; i < _components.size(); ++i)
		{
			if (_components[i]->GetComponentID() == componentID)
			{
				// 破棄の直前に通知する(観測者はまだ component を読める。binding/スクリプトの後始末点)。
				if (_world != nullptr)
				{
					_world->NotifyComponentRemoving(_id, *this, *_components[i]);
				}
				_components.erase(_components.begin() + static_cast<std::ptrdiff_t>(i));
				return;
			}
		}
	}
}
