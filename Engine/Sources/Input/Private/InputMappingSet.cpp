#include <ZnInput/InputMappingSet.h>

namespace zen::input
{
	InputMappingSet::~InputMappingSet()
	{
		DeactivateAll();
	}

	void InputMappingSet::AddContext(const InputContextDesc& desc, const Span<const InputActionDesc> actions, const bool activeByDefault)
	{
		if (_input != nullptr)
		{
			for (const InputActionDesc& action : actions)
			{
				_input->RegisterAction(action);
			}
		}
		auto context{ std::make_unique<InputMappingContext>(desc.name.ToView()) };
		for (const InputBindingDesc& binding : desc.bindings)
		{
			context->AddBinding(binding);
		}
		// 同一性: id(非ゼロ)優先、無ければ名前。既存は差し替える(積んでいたら一旦降ろす=古いポインタを残さない)。
		Entry* existing{ desc.id.IsValid() ? FindEntry(desc.id) : nullptr };
		if (existing == nullptr)
		{
			existing = FindEntry(desc.name.ToView());
		}
		if (existing != nullptr)
		{
			SetEntryActive(*existing, false);
			existing->context = std::move(context);
			existing->id = desc.id;
			existing->priority = desc.priority;
			existing->activeByDefault = activeByDefault;
			return;
		}
		_entries.push_back(Entry{
			.context = std::move(context),
			.id = desc.id,
			.priority = desc.priority,
			.activeByDefault = activeByDefault,
			.active = false });
	}

	bool InputMappingSet::RemoveContext(const Guid& id)
	{
		for (size_t i{ 0 }; i < _entries.size(); ++i)
		{
			if (id.IsValid() && _entries[i].id == id)
			{
				SetEntryActive(_entries[i], false);
				_entries.erase(_entries.begin() + static_cast<std::ptrdiff_t>(i));
				return true;
			}
		}
		return false;
	}

	void InputMappingSet::SetEntryActive(Entry& entry, const bool active)
	{
		if (entry.active == active || _input == nullptr)
		{
			return;
		}
		if (active)
		{
			_input->AddMappingContext(*entry.context, entry.priority);
		}
		else
		{
			_input->RemoveMappingContext(*entry.context);
		}
		entry.active = active;
	}

	bool InputMappingSet::SetContextActive(const StringView name, const bool active)
	{
		Entry* entry{ FindEntry(name) };
		if (entry == nullptr || _input == nullptr)
		{
			return false;
		}
		SetEntryActive(*entry, active);
		return true;
	}

	bool InputMappingSet::SetContextActive(const Guid& id, const bool active)
	{
		Entry* entry{ FindEntry(id) };
		if (entry == nullptr || _input == nullptr)
		{
			return false;
		}
		SetEntryActive(*entry, active);
		return true;
	}

	bool InputMappingSet::IsContextActive(const StringView name) const noexcept
	{
		const Entry* entry{ FindEntry(name) };
		return entry != nullptr && entry->active;
	}

	bool InputMappingSet::IsContextActive(const Guid& id) const noexcept
	{
		const Entry* entry{ FindEntry(id) };
		return entry != nullptr && entry->active;
	}

	void InputMappingSet::ActivateDefaults()
	{
		for (Entry& entry : _entries)
		{
			if (entry.activeByDefault)
			{
				SetEntryActive(entry, true);
			}
		}
	}

	void InputMappingSet::DeactivateAll()
	{
		for (Entry& entry : _entries)
		{
			SetEntryActive(entry, false);
		}
	}

	void InputMappingSet::Clear()
	{
		DeactivateAll();
		_entries.clear();
	}

	size_t InputMappingSet::ActiveContextCount() const noexcept
	{
		size_t count{ 0 };
		for (const Entry& entry : _entries)
		{
			count += entry.active ? 1u : 0u;
		}
		return count;
	}

	InputMappingSet::Entry* InputMappingSet::FindEntry(const StringView name) noexcept
	{
		for (Entry& entry : _entries)
		{
			if (entry.context->GetName() == name)
			{
				return &entry;
			}
		}
		return nullptr;
	}

	const InputMappingSet::Entry* InputMappingSet::FindEntry(const StringView name) const noexcept
	{
		for (const Entry& entry : _entries)
		{
			if (entry.context->GetName() == name)
			{
				return &entry;
			}
		}
		return nullptr;
	}

	InputMappingSet::Entry* InputMappingSet::FindEntry(const Guid& id) noexcept
	{
		if (!id.IsValid())
		{
			return nullptr;
		}
		for (Entry& entry : _entries)
		{
			if (entry.id == id)
			{
				return &entry;
			}
		}
		return nullptr;
	}

	const InputMappingSet::Entry* InputMappingSet::FindEntry(const Guid& id) const noexcept
	{
		if (!id.IsValid())
		{
			return nullptr;
		}
		for (const Entry& entry : _entries)
		{
			if (entry.id == id)
			{
				return &entry;
			}
		}
		return nullptr;
	}
}
