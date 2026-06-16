#include "ConsoleWindow.h"

#include <ZnCore/Console/Console.h>
#include <imgui.h>
#include <cstdio>

namespace zen
{
	namespace
	{
		[[nodiscard]] StringView NameToken(const char* buffer)
		{
			const StringView all{ AsUtf8(buffer) };
			const size_t space{ all.find(u8' ') };
			return (space == StringView::npos) ? all : all.substr(0, space);
		}

		[[nodiscard]] String LongestCommonPrefix(const std::vector<String>& items)
		{
			if (items.empty())
			{
				return {};
			}
			String prefix{ items[0] };
			for (size_t i{ 1 }; i < items.size(); ++i)
			{
				size_t j{ 0 };
				while (j < prefix.size() && j < items[i].size() && prefix[j] == items[i][j])
				{
					++j;
				}
				prefix.resize(j);
			}
			return prefix;
		}

		int InputCallbackThunk(ImGuiInputTextCallbackData* data)
		{
			return static_cast<ConsoleWindow*>(data->UserData)->OnInputCallback(data);
		}
	}

	String ConsoleWindow::BuildCompletion(StringView current, const String& name) const
	{
		const size_t space{ current.find(u8' ') };
		if (space != StringView::npos)
		{
			return name + String{ current.substr(space) };
		}
		return name + u8" ";
	}

	void ConsoleWindow::ApplyCompletion(const String& name)
	{
		const String result{ BuildCompletion(AsUtf8(_inputBuffer), name) };
		std::snprintf(_inputBuffer, sizeof(_inputBuffer), "%s", AsChar(result.c_str()));
		_selectedCompletion = -1;
	}

	int ConsoleWindow::OnInputCallback(ImGuiInputTextCallbackData* data)
	{
		switch (data->EventFlag)
		{
		case ImGuiInputTextFlags_CallbackEdit:
			_selectedCompletion = -1;
			_historyPos = -1;
			break;

		case ImGuiInputTextFlags_CallbackHistory:
			if (!_completions.empty())
			{
				const int count{ static_cast<int>(_completions.size()) };
				if (data->EventKey == ImGuiKey_UpArrow)
				{
					_selectedCompletion = (_selectedCompletion <= 0) ? count - 1 : _selectedCompletion - 1;
				}
				else if (data->EventKey == ImGuiKey_DownArrow)
				{
					_selectedCompletion = (_selectedCompletion + 1) % count;
				}
				_scrollSelectionIntoView = true;
			}
			else if (!_history.empty())
			{
				const int prev{ _historyPos };
				if (data->EventKey == ImGuiKey_UpArrow)
				{
					_historyPos = (_historyPos == -1) ? static_cast<int>(_history.size()) - 1
						: (_historyPos > 0 ? _historyPos - 1 : 0);
				}
				else if (data->EventKey == ImGuiKey_DownArrow)
				{
					if (_historyPos != -1 && ++_historyPos >= static_cast<int>(_history.size()))
					{
						_historyPos = -1;
					}
				}
				if (prev != _historyPos)
				{
					const String text{ _historyPos >= 0 ? _history[_historyPos] : String{} };
					data->DeleteChars(0, data->BufTextLen);
					data->InsertChars(0, AsChar(text.c_str()));
				}
			}
			break;

		case ImGuiInputTextFlags_CallbackCompletion:
		{
			if (_selectedCompletion >= 0 && _selectedCompletion < static_cast<int>(_completions.size()))
			{
				const String completed{ BuildCompletion(AsUtf8(data->Buf), _completions[_selectedCompletion]) };
				data->DeleteChars(0, data->BufTextLen);
				data->InsertChars(0, AsChar(completed.c_str()));
				_selectedCompletion = -1;
				return 0;
			}

			const StringView all{ AsUtf8(data->Buf) };
			if (all.find(u8' ') != StringView::npos)
			{
				return 0;
			}
			const std::vector<String> matches{ ConsoleRegistry::Get().GetCompletions(all) };
			if (matches.empty())
			{
				return 0;
			}

			const String completed{ matches.size() == 1 ? matches[0] + u8" " : LongestCommonPrefix(matches) };
			data->DeleteChars(0, data->BufTextLen);
			data->InsertChars(0, AsChar(completed.c_str()));
			break;
		}
		}
		return 0;
	}

	void ConsoleWindow::ExecuteInput()
	{
		const StringView input{ AsUtf8(_inputBuffer) };
		if (input.empty())
		{
			return;
		}

		_log.push_back(String{ u8"> " } + String{ input });
		_log.push_back(ConsoleRegistry::Get().Execute(input, CVarSetBy::Console));
		if (_history.empty() || _history.back() != input)
		{
			_history.emplace_back(input);
		}
		_historyPos = -1;
		_inputBuffer[0] = '\0';
		_selectedCompletion = -1;
		_scrollToBottom = true;
		_refocusInput = true;
	}

	void ConsoleWindow::Draw(bool* pOpen)
	{
		const ImGuiViewport* viewport{ ImGui::GetMainViewport() };
		const float drawerHeight{ viewport->WorkSize.y * 0.42f < 360.0f ? viewport->WorkSize.y * 0.42f : 360.0f };
		ImGui::SetNextWindowPos(viewport->WorkPos, ImGuiCond_Always);
		ImGui::SetNextWindowSize(ImVec2{ viewport->WorkSize.x, drawerHeight }, ImGuiCond_Always);
		ImGui::SetNextWindowFocus();

		constexpr ImGuiWindowFlags windowFlags{
			ImGuiWindowFlags_NoDecoration
			| ImGuiWindowFlags_NoMove
			| ImGuiWindowFlags_NoResize
			| ImGuiWindowFlags_NoSavedSettings
			| ImGuiWindowFlags_NoCollapse };

		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
		ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4{ 0.02f, 0.02f, 0.025f, 0.94f });
		if (!ImGui::Begin("##ConsoleDrawer", pOpen, windowFlags))
		{
			ImGui::End();
			ImGui::PopStyleColor();
			ImGui::PopStyleVar(2);
			return;
		}

		const StringView nameToken{ NameToken(_inputBuffer) };
		_completions.clear();
		if (!nameToken.empty() && AsUtf8(_inputBuffer).find(u8' ') == StringView::npos)
		{
			_completions = ConsoleRegistry::Get().GetCompletions(nameToken);
		}
		if (_selectedCompletion >= static_cast<int>(_completions.size()))
		{
			_selectedCompletion = static_cast<int>(_completions.size()) - 1;
		}

		const bool showSuggestions{ !_completions.empty()
			&& !(_completions.size() == 1 && _completions[0] == nameToken) };
		const int suggestionLines{ showSuggestions ? static_cast<int>(_completions.size() < 6 ? _completions.size() : 6) : 0 };
		const float inputHeight{ ImGui::GetFrameHeightWithSpacing() };
		const float suggestionHeight{ showSuggestions
			? suggestionLines * ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().FramePadding.y * 2.0f
			: 0.0f };

		if (ImGui::BeginChild("log", ImVec2{ 0, -(inputHeight + suggestionHeight) }, ImGuiChildFlags_None))
		{
			for (const String& line : _log)
			{
				const char* text{ AsChar(line.data()) };
				ImGui::TextUnformatted(text, text + line.size());
			}
			if (_scrollToBottom)
			{
				ImGui::SetScrollHereY(1.0f);
				_scrollToBottom = false;
			}
		}
		ImGui::EndChild();

		if (showSuggestions)
		{
			if (ImGui::BeginChild("suggestions", ImVec2{ 0, suggestionHeight }, ImGuiChildFlags_None))
			{
				for (int idx{ 0 }; idx < static_cast<int>(_completions.size()); ++idx)
				{
					const String& candidate{ _completions[idx] };
					const bool selected{ idx == _selectedCompletion };
					if (ImGui::Selectable(AsChar(candidate.c_str()), selected))
					{
						ApplyCompletion(candidate);
						_refocusInput = true;
					}
					if (selected && _scrollSelectionIntoView)
					{
						ImGui::SetScrollHereY();
					}
					if (ICVar* cvar{ ConsoleRegistry::Get().FindCVar(candidate) }; cvar && cvar->GetHelp()[0] != u8'\0')
					{
						ImGui::SameLine(220.0f);
						ImGui::TextDisabled("%s", AsChar(cvar->GetHelp()));
					}
					else if (ConsoleCommand* command{ ConsoleRegistry::Get().FindCommand(candidate) }; command && command->GetHelp()[0] != u8'\0')
					{
						ImGui::SameLine(220.0f);
						ImGui::TextDisabled("%s", AsChar(command->GetHelp()));
					}
				}
			}
			ImGui::EndChild();
			_scrollSelectionIntoView = false;
		}

		if (_refocusInput)
		{
			ImGui::SetKeyboardFocusHere();
			_refocusInput = false;
		}
		ImGui::SetNextItemWidth(-1.0f);
		const ImGuiInputTextFlags flags{
			ImGuiInputTextFlags_EnterReturnsTrue
			| ImGuiInputTextFlags_CallbackCompletion
			| ImGuiInputTextFlags_CallbackHistory
			| ImGuiInputTextFlags_CallbackEdit };
		if (ImGui::InputText("##input", _inputBuffer, sizeof(_inputBuffer), flags, &InputCallbackThunk, this))
		{
			if (_selectedCompletion >= 0 && _selectedCompletion < static_cast<int>(_completions.size()))
			{
				ApplyCompletion(_completions[_selectedCompletion]);
				_refocusInput = true;
			}
			else
			{
				ExecuteInput();
			}
		}

		ImGui::End();
		ImGui::PopStyleColor();
		ImGui::PopStyleVar(2);
	}
}
