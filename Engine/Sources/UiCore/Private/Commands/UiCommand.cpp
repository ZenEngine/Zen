#include <ZnUiCore/Commands/UiCommand.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/UiRoot.h>

namespace zen::ui
{
	namespace
	{
		struct KeyName final
		{
			Key key;
			const char8_t* name;
		};

		constexpr KeyName kKeyNames[]{
			{ Key::Tab, u8"Tab" }, { Key::LeftArrow, u8"Left" }, { Key::RightArrow, u8"Right" }, { Key::UpArrow, u8"Up" },
			{ Key::DownArrow, u8"Down" }, { Key::PageUp, u8"PageUp" }, { Key::PageDown, u8"PageDown" }, { Key::Home, u8"Home" },
			{ Key::End, u8"End" }, { Key::Insert, u8"Insert" }, { Key::Delete, u8"Delete" }, { Key::Backspace, u8"Backspace" },
			{ Key::Space, u8"Space" }, { Key::Enter, u8"Enter" }, { Key::Escape, u8"Esc" },
			{ Key::F1, u8"F1" }, { Key::F2, u8"F2" }, { Key::F3, u8"F3" }, { Key::F4, u8"F4" }, { Key::F5, u8"F5" }, { Key::F6, u8"F6" },
			{ Key::F7, u8"F7" }, { Key::F8, u8"F8" }, { Key::F9, u8"F9" }, { Key::F10, u8"F10" }, { Key::F11, u8"F11" }, { Key::F12, u8"F12" },
			{ Key::Comma, u8"," }, { Key::Period, u8"." }, { Key::Minus, u8"-" }, { Key::Equal, u8"=" }, { Key::Slash, u8"/" },
			{ Key::Semicolon, u8";" }, { Key::Apostrophe, u8"'" }, { Key::LeftBracket, u8"[" }, { Key::RightBracket, u8"]" },
			{ Key::Backslash, u8"\\" }, { Key::GraveAccent, u8"`" },
		};

		[[nodiscard]] bool EqualsIgnoreCase(const StringView a, const char8_t* const b) noexcept
		{
			return a.EqualsIgnoreCase(StringView{ b });
		}
	}

	void UiChordToString(const InputChord& chord, String& out)
	{
		out = String{};
		if (chord.key == Key::Unknown)
		{
			return;
		}
		const auto has{ [&](const KeyModifier m) { return (static_cast<uint8_t>(chord.modifiers) & static_cast<uint8_t>(m)) != 0; } };
		if (has(KeyModifier::Ctrl)) { out.Append(StringView{ u8"Ctrl+" }); }
		if (has(KeyModifier::Shift)) { out.Append(StringView{ u8"Shift+" }); }
		if (has(KeyModifier::Alt)) { out.Append(StringView{ u8"Alt+" }); }
		if (has(KeyModifier::Super)) { out.Append(StringView{ u8"Win+" }); }
		if (chord.key >= Key::A && chord.key <= Key::Z)
		{
			const char8_t letter[2]{ static_cast<char8_t>(u8'A' + (static_cast<int>(chord.key) - static_cast<int>(Key::A))), 0 };
			out.Append(StringView{ letter });
			return;
		}
		if (chord.key >= Key::Num0 && chord.key <= Key::Num9)
		{
			const char8_t digit[2]{ static_cast<char8_t>(u8'0' + (static_cast<int>(chord.key) - static_cast<int>(Key::Num0))), 0 };
			out.Append(StringView{ digit });
			return;
		}
		for (const KeyName& entry : kKeyNames)
		{
			if (entry.key == chord.key)
			{
				out.Append(StringView{ entry.name });
				return;
			}
		}
		out.Append(StringView{ u8"?" });
	}

	bool UiChordFromString(const StringView text, InputChord& out)
	{
		out = InputChord{};
		std::size_t start{ 0 };
		while (start < text.Len())
		{
			std::size_t end{ start };
			while (end < text.Len() && text[end] != u8'+')
			{
				++end;
			}
			const StringView part{ text.SubStr(start, end - start) };
			const bool last{ end >= text.Len() };
			if (!last)
			{
				if (EqualsIgnoreCase(part, u8"Ctrl")) { out.modifiers = out.modifiers | KeyModifier::Ctrl; }
				else if (EqualsIgnoreCase(part, u8"Shift")) { out.modifiers = out.modifiers | KeyModifier::Shift; }
				else if (EqualsIgnoreCase(part, u8"Alt")) { out.modifiers = out.modifiers | KeyModifier::Alt; }
				else if (EqualsIgnoreCase(part, u8"Win") || EqualsIgnoreCase(part, u8"Super")) { out.modifiers = out.modifiers | KeyModifier::Super; }
				else { return false; }
			}
			else
			{
				if (part.Len() == 1)
				{
					const char8_t c{ part[0] };
					if (c >= u8'A' && c <= u8'Z') { out.key = static_cast<Key>(static_cast<int>(Key::A) + (c - u8'A')); return true; }
					if (c >= u8'a' && c <= u8'z') { out.key = static_cast<Key>(static_cast<int>(Key::A) + (c - u8'a')); return true; }
					if (c >= u8'0' && c <= u8'9') { out.key = static_cast<Key>(static_cast<int>(Key::Num0) + (c - u8'0')); return true; }
				}
				for (const KeyName& entry : kKeyNames)
				{
					if (EqualsIgnoreCase(part, entry.name))
					{
						out.key = entry.key;
						return true;
					}
				}
				return false;
			}
			start = end + 1;
		}
		return false;
	}

	//--- UiCommandRegistry

	void UiCommandRegistry::Register(const UiCommandDesc& desc)
	{
		for (UiCommandDesc& existing : _commands)
		{
			if (existing.id == desc.id)
			{
				existing = desc;
				if (desc.defaultChord.key != Key::Unknown)
				{
					Bind(desc.defaultChord, desc.id);
				}
				return;
			}
		}
		_commands.Add(desc);
		if (desc.defaultChord.key != Key::Unknown)
		{
			Bind(desc.defaultChord, desc.id);
		}
	}

	const UiCommandDesc* UiCommandRegistry::Find(const UiCommandId id) const noexcept
	{
		for (const UiCommandDesc& desc : _commands)
		{
			if (desc.id == id)
			{
				return &desc;
			}
		}
		return nullptr;
	}

	void UiCommandRegistry::Bind(const InputChord& chord, const UiCommandId id)
	{
		Unbind(id);
		_bindings.Add(Binding{ chord, id });
	}

	void UiCommandRegistry::Unbind(const UiCommandId id)
	{
		for (std::size_t i{ _bindings.Num() }; i-- > 0;)
		{
			if (_bindings[i].id == id)
			{
				_bindings.RemoveAt(i);
			}
		}
	}

	InputChord UiCommandRegistry::FindChord(const UiCommandId id) const noexcept
	{
		for (const Binding& binding : _bindings)
		{
			if (binding.id == id)
			{
				return binding.chord;
			}
		}
		return InputChord{};
	}

	void UiCommandRegistry::FindCommands(const InputChord& chord, TArray<UiCommandId>& out) const
	{
		for (const Binding& binding : _bindings)
		{
			if (binding.chord == chord)
			{
				out.Add(binding.id);
			}
		}
	}

	void UiCommandRegistry::SetGlobalHandler(const UiCommandId id, UiCommandHandler&& handler)
	{
		for (GlobalHandler& global : _globals)
		{
			if (global.id == id)
			{
				global.handler = std::move(handler);
				return;
			}
		}
		_globals.Add(GlobalHandler{ id, std::move(handler) });
	}

	const UiCommandHandler* UiCommandRegistry::FindGlobalHandler(const UiCommandId id) const noexcept
	{
		for (const GlobalHandler& global : _globals)
		{
			if (global.id == id)
			{
				return &global.handler;
			}
		}
		return nullptr;
	}

	//--- UiCommandScope

	void UiCommandScope::SetHandler(const UiCommandId id, UiCommandHandler&& handler)
	{
		for (Entry& entry : _handlers)
		{
			if (entry.id == id)
			{
				entry.handler = std::move(handler);
				return;
			}
		}
		_handlers.Add(Entry{ id, std::move(handler) });
	}

	const UiCommandHandler* UiCommandScope::FindCommandHandler(const UiCommandId id) const noexcept
	{
		for (const Entry& entry : _handlers)
		{
			if (entry.id == id)
			{
				return &entry.handler;
			}
		}
		return nullptr;
	}

	//--- UiCommandRouter

	UiCommandResolution UiCommandRouter::Resolve(const UiCommandId id) const
	{
		// フォーカス文脈: focused → 親。無効な部分木は飛ばす。CanExecute でないハンドラは外側へ譲る。
		for (const UiWidget* widget{ _root->GetInputDispatcher().GetFocusManager().GetFocused() }; widget != nullptr; widget = widget->GetParent())
		{
			if (!widget->IsEnabledInHierarchy())
			{
				continue;
			}
			if (const UiCommandHandler* const handler{ widget->FindCommandHandler(id) })
			{
				if (handler->CanExecute())
				{
					return UiCommandResolution{ handler, widget };
				}
			}
		}
		// フォーカスが無い/文脈に無い: 最前面レイヤー(モーダル優先)のルート自身が持つハンドラ。
		if (const UiWidget* const navigationRoot{ _root->GetInputDispatcher().GetNavigationRoot() })
		{
			if (const UiCommandHandler* const handler{ navigationRoot->FindCommandHandler(id) })
			{
				if (handler->CanExecute())
				{
					return UiCommandResolution{ handler, navigationRoot };
				}
			}
		}
		if (const UiCommandRegistry* const registry{ _root->GetCommandRegistry() })
		{
			if (const UiCommandHandler* const handler{ registry->FindGlobalHandler(id) })
			{
				if (handler->CanExecute())
				{
					return UiCommandResolution{ handler, nullptr };
				}
			}
		}
		return UiCommandResolution{};
	}

	bool UiCommandRouter::Dispatch(const UiCommandId id) const
	{
		const UiCommandResolution resolution{ Resolve(id) };
		if (resolution.handler == nullptr)
		{
			return false;
		}
		resolution.handler->execute.ExecuteIfBound();
		return true;
	}

	bool UiCommandRouter::IsChecked(const UiCommandId id) const
	{
		const UiCommandResolution resolution{ Resolve(id) };
		return resolution.handler != nullptr && resolution.handler->IsChecked();
	}

	bool UiCommandRouter::HasCheck(const UiCommandId id) const
	{
		const UiCommandResolution resolution{ Resolve(id) };
		return resolution.handler != nullptr && resolution.handler->HasCheck();
	}

	bool UiCommandRouter::CanDispatchChord(const InputChord& chord) const
	{
		const UiCommandRegistry* const registry{ _root->GetCommandRegistry() };
		if (registry == nullptr || chord.key == Key::Unknown)
		{
			return false;
		}
		TArray<UiCommandId> ids;
		registry->FindCommands(chord, ids);
		for (const UiCommandId id : ids)
		{
			if (CanExecute(id))
			{
				return true;
			}
		}
		return false;
	}

	bool UiCommandRouter::DispatchChord(const InputChord& chord) const
	{
		const UiCommandRegistry* const registry{ _root->GetCommandRegistry() };
		if (registry == nullptr || chord.key == Key::Unknown)
		{
			return false;
		}
		TArray<UiCommandId> ids;
		registry->FindCommands(chord, ids);
		for (const UiCommandId id : ids)
		{
			if (Dispatch(id))
			{
				return true;
			}
		}
		return false;
	}
}
