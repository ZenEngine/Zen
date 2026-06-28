#include <ZnEngine/Entity/Entity.h>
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

	void Entity::CreateComponent(const TypeInfo* componentType, ComponentID parentSpatialComponentID)
	{
		if (componentType == nullptr || !componentType->CanConstruct())
		{
			return;
		}
		// 型からデフォルト構築する(EntityComponent 派生・単一継承で先頭サブオブジェクト前提)。
		// alignment は既定 new 境界内を想定(過大アラインのコンポーネントは未対応)。
		void* memory{ ::operator new(componentType->GetSize()) };
		componentType->ConstructAt(memory);
		AddComponent(static_cast<EntityComponent*>(memory), parentSpatialComponentID);
	}

	void Entity::AddComponent(EntityComponent* component, ComponentID parentSpatialComponentID)
	{
		if (component == nullptr)
		{
			return;
		}
		component->_id = ComponentID{ g_nextComponentId++ };

		// spatial は階層へ attach: parent 指定が無ければ root へ。root 不在なら自身が root。
		if (SpatialComponent* spatial{ component->AsSpatial() })
		{
			if (_rootSpatialComponent == nullptr)
			{
				_rootSpatialComponent = spatial;
			}
			else
			{
				SpatialComponent* parent{ parentSpatialComponentID.IsValid()
					? FindSpatialComponent(parentSpatialComponentID) : _rootSpatialComponent };
				if (parent == nullptr) { parent = _rootSpatialComponent; }
				spatial->_parent = parent;
				parent->_children.push_back(spatial);
			}
		}

		_components.push_back(std::unique_ptr<EntityComponent>(component));
	}

	void Entity::DestroyComponent(ComponentID componentID)
	{
		for (size_t i{ 0 }; i < _components.size(); ++i)
		{
			EntityComponent* component{ _components[i].get() };
			if (!(component->GetComponentID() == componentID))
			{
				continue;
			}

			if (SpatialComponent* spatial{ component->AsSpatial() })
			{
				// 子は親(または root)へ繋ぎ替え、自身は親の children から外す。
				SpatialComponent* parent{ spatial->_parent };
				for (SpatialComponent* child : spatial->_children)
				{
					child->_parent = parent;
					if (parent != nullptr) { parent->_children.push_back(child); }
				}
				if (parent != nullptr)
				{
					std::erase(parent->_children, spatial);
				}
				if (_rootSpatialComponent == spatial)
				{
					_rootSpatialComponent = (parent != nullptr) ? parent
						: (spatial->_children.empty() ? nullptr : spatial->_children.front());
				}
			}

			_components.erase(_components.begin() + static_cast<std::ptrdiff_t>(i));
			return;
		}
	}

	SpatialComponent* Entity::FindSpatialComponent(ComponentID id) const
	{
		for (const std::unique_ptr<EntityComponent>& component : _components)
		{
			if (component->GetComponentID() == id)
			{
				return component->AsSpatial();
			}
		}
		return nullptr;
	}
}
