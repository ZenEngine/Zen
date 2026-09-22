#include <ZnEngine/Entity/ComponentFieldBinding.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstring>

namespace zen
{
	ComponentFieldBindings::ComponentFieldBindings(World& world)
		: _world{ world }
	{
		_world.AddObserver(*this);
	}

	ComponentFieldBindings::~ComponentFieldBindings()
	{
		_world.RemoveObserver(*this);
	}

	uint32_t ComponentFieldBindings::Bind(const ComponentFieldTarget& target)
	{
		Entry entry{};
		entry.target = target;
		_entries.push_back(entry);
		return static_cast<uint32_t>(_entries.size() - 1);
	}

	uint32_t ComponentFieldBindings::BindTransform(EntityHandle entity)
	{
		Entry entry{};
		entry.target.entity = entity;
		entry.target.componentTypeId = TransformComponent::StaticTypeInfo().GetTypeId();
		entry.target.fieldId = 0;
		entry.isTransform = true;
		_entries.push_back(entry);
		return static_cast<uint32_t>(_entries.size() - 1);
	}

	bool ComponentFieldBindings::Resolve(Entry& entry)
	{
		entry.component = nullptr;
		entry.offset = 0;
		entry.size = 0;
		entry.bitMask = 0;
		entry.resolved = false;
		if (entry.isTransform)
		{
			Entity* entity{ _world.GetEntity(entry.target.entity) };
			TransformComponent* transform{ entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
			if (transform == nullptr)
			{
				entry.missing = true;
				return false;
			}
			entry.component = transform;
			entry.resolved = true;
			entry.missing = false;
			return true;
		}
		const ResolvedComponentField resolved{ ResolveComponentField(
			_world, entry.target.entity, entry.target.componentTypeId, entry.target.fieldId) };
		if (!resolved.IsValid())
		{
			entry.missing = true;
			return false;
		}
		entry.component = resolved.component;
		entry.offset = resolved.offset;
		entry.size = resolved.size;
		entry.bitMask = resolved.bitMask;
		entry.setterFn = resolved.setterFn;
		entry.resolved = true;
		entry.missing = false;
		return true;
	}

	ComponentFieldBindings::Entry* ComponentFieldBindings::Ready(uint32_t index)
	{
		if (index >= _entries.size())
		{
			return nullptr;
		}
		Entry& entry{ _entries[index] };
		if (!entry.resolved)
		{
			if (entry.missing || !Resolve(entry))
			{
				return nullptr;
			}
		}
		return &entry;
	}

	bool ComponentFieldBindings::IsBound(uint32_t index)
	{
		return Ready(index) != nullptr;
	}

	bool ComponentFieldBindings::Write(uint32_t index, const void* value, uint32_t size)
	{
		Entry* entry{ Ready(index) };
		if (entry == nullptr || entry->isTransform || value == nullptr || size != entry->size || size == 0)
		{
			return false;
		}
		if (entry->setterFn != nullptr)
		{
			// 「正しい書き込み口」を 1 回の解決でキャッシュ済み = 毎フレームは分岐 1 つ+直の関数呼び出し
			// (UE が ProcessEvent を捨ててネイティブ accessor の fast path へ戻ったのと同じ形)。
			entry->setterFn(entry->component, value);
		}
		else if (entry->bitMask != 0)
		{
			// ビットフィールド: 自分のビットだけを変える(同じバイトの隣のフラグを保つ)。
			uint8_t& storage{ *(reinterpret_cast<uint8_t*>(entry->component) + entry->offset) };
			storage = static_cast<uint8_t>(*static_cast<const bool*>(value) ? (storage | entry->bitMask) : (storage & ~entry->bitMask));
		}
		else
		{
			std::memcpy(reinterpret_cast<std::byte*>(entry->component) + entry->offset, value, size);
		}
		// setter 内の MarkChanged と重複してもフレーム内 dedup(change tick)で 1 回に畳まれる。
		entry->component->MarkChanged();
		return true;
	}

	bool ComponentFieldBindings::Read(uint32_t index, void* outValue, uint32_t size)
	{
		Entry* entry{ Ready(index) };
		if (entry == nullptr || entry->isTransform || outValue == nullptr || size != entry->size || size == 0)
		{
			return false;
		}
		if (entry->bitMask != 0)
		{
			*static_cast<bool*>(outValue) = (*(reinterpret_cast<const uint8_t*>(entry->component) + entry->offset) & entry->bitMask) != 0;
			return true;
		}
		std::memcpy(outValue, reinterpret_cast<const std::byte*>(entry->component) + entry->offset, size);
		return true;
	}

	bool ComponentFieldBindings::WriteTransform(
		uint32_t index, const Vector3f& translation, const Quaternion& rotation, const Vector3f& scale)
	{
		Entry* entry{ Ready(index) };
		if (entry == nullptr || !entry->isTransform)
		{
			return false;
		}
		static_cast<TransformComponent*>(entry->component)->SetLocalTransform(translation, rotation, scale);
		return true;
	}

	bool ComponentFieldBindings::ReadTransform(
		uint32_t index, Vector3f& outTranslation, Quaternion& outRotation, Vector3f& outScale)
	{
		Entry* entry{ Ready(index) };
		if (entry == nullptr || !entry->isTransform)
		{
			return false;
		}
		const auto* transform{ static_cast<const TransformComponent*>(entry->component) };
		outTranslation = transform->GetLocalTranslation();
		outRotation = transform->GetLocalRotation();
		outScale = transform->GetLocalScale();
		return true;
	}

	void ComponentFieldBindings::InvalidateAll() noexcept
	{
		for (Entry& entry : _entries)
		{
			entry.resolved = false;
			entry.missing = false;
			entry.component = nullptr;
		}
	}

	void ComponentFieldBindings::Clear() noexcept
	{
		_entries.clear();
	}

	void ComponentFieldBindings::OnEntityDestroyed(EntityHandle id, Entity&)
	{
		for (Entry& entry : _entries)
		{
			if (entry.target.entity == id)
			{
				entry.resolved = false;
				entry.missing = true; // 生き返らない(世代付き id)。明示上書きで別 id を束縛し直す
				entry.component = nullptr;
			}
		}
	}

	void ComponentFieldBindings::OnComponentAdded(EntityHandle id, Entity&, EntityComponent&)
	{
		// 同じエンティティへコンポーネントが増えた = 以前「無い」と判定したものが現れたかもしれない。次の Write で再解決。
		for (Entry& entry : _entries)
		{
			if (entry.target.entity == id && !entry.resolved)
			{
				entry.missing = false;
			}
		}
	}

	void ComponentFieldBindings::OnComponentRemoving(EntityHandle id, Entity&, EntityComponent& component)
	{
		for (Entry& entry : _entries)
		{
			if (entry.target.entity == id && entry.component == &component)
			{
				entry.resolved = false;
				entry.missing = false; // 再追加され得るので再試行は許す(次の Write)
				entry.component = nullptr;
			}
		}
	}
}
