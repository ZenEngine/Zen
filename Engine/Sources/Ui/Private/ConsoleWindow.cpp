#include "ConsoleWindow.h"
#include <ZnCore/Console/Console.h>
#include <imgui.h>
#include <cstring>

namespace zen
{
	namespace
	{
		// 入力バッファの「名前トークン」部分(最初の空白まで)を返す。空白以降は引数なので補完対象外。
		[[nodiscard]] StringView NameToken(const char* buffer)
		{
			const StringView all{ AsUtf8(buffer) };
			const size_t space{ all.find(u8' ') };
			return (space == StringView::npos) ? all : all.substr(0, space);
		}

		// 候補群の最長共通前缀。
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
			return name + String{ current.substr(space) }; // 既存の引数を保持
		}
		return name + u8" "; // 名前のみ → 引数を打てるよう末尾に空白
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
			// テキストが編集されたら候補選択・履歴たどりをリセット。
			_selectedCompletion = -1;
			_historyPos = -1;
			break;

		case ImGuiInputTextFlags_CallbackHistory:
			if (!_completions.empty())
			{
				// 候補表示中: 上下矢印で候補を選択(ブラウザ/UEコンソール風)。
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
				// 候補なし: 上下矢印でコマンド履歴を復元(一般的なコンソール挙動)。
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
						_historyPos = -1; // 最新より先 → 空(現在の入力)に戻る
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
			// 選択中の候補があればそれを確定。
			if (_selectedCompletion >= 0 && _selectedCompletion < static_cast<int>(_completions.size()))
			{
				const String completed{ BuildCompletion(AsUtf8(data->Buf), _completions[_selectedCompletion]) };
				data->DeleteChars(0, data->BufTextLen);
				data->InsertChars(0, AsChar(completed.c_str()));
				_selectedCompletion = -1;
				return 0;
			}

			// 未選択時: 引数編集中(空白あり)は補完しない。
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

			// 1件なら確定(末尾に空白)、複数なら最長共通前缀まで補完。
			String completed{ matches.size() == 1 ? matches[0] + u8" " : LongestCommonPrefix(matches) };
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
		// 履歴に積む(直前と同じなら重複させない)。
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
		ImGui::SetNextWindowSize(ImVec2{ 520.0f, 440.0f }, ImGuiCond_FirstUseEver);
		if (!ImGui::Begin("Console", pOpen))
		{
			ImGui::End();
			return;
		}

		// CVar一覧(フィルタ付き)。
		ImGui::InputText("filter", _filterBuffer, sizeof(_filterBuffer));
		const StringView filter{ AsUtf8(_filterBuffer) };
		if (ImGui::BeginChild("cvars", ImVec2{ 0, 120 }, ImGuiChildFlags_Borders))
		{
			ConsoleRegistry::Get().ForEachCVar([&](ICVar& cvar)
				{
					if (cvar.IsHidden())
					{
						return;
					}
					const StringView name{ cvar.GetName() };
					if (!filter.empty() && name.find(filter) == StringView::npos)
					{
						return;
					}
					const String value{ cvar.GetValueString() };
					const char* nameChars{ AsChar(cvar.GetName()) };
					ImGui::TextUnformatted(nameChars, nameChars + name.size());
					ImGui::SameLine(220.0f);
					ImGui::TextDisabled("= %s", AsChar(value.c_str()));
					if (ImGui::IsItemHovered() && cvar.GetHelp()[0] != u8'\0')
					{
						ImGui::SetTooltip("%s", AsChar(cvar.GetHelp()));
					}
				});
		}
		ImGui::EndChild();

		// 予測変換の候補を先に計算する(レイアウトのため)。名前トークン編集中(空白なし)のみ。
		const StringView nameToken{ NameToken(_inputBuffer) };
		_completions.clear();
		if (!nameToken.empty() && AsUtf8(_inputBuffer).find(u8' ') == StringView::npos)
		{
			_completions = ConsoleRegistry::Get().GetCompletions(nameToken);
		}
		// 候補が縮んだら選択をクランプ。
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

		// 出力ログ(残りを埋める)。
		if (ImGui::BeginChild("log", ImVec2{ 0, -(inputHeight + suggestionHeight) }, ImGuiChildFlags_Borders))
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

		// 予測変換の候補(入力欄の真上に表示。クリックで補完)。
		if (showSuggestions)
		{
			if (ImGui::BeginChild("suggestions", ImVec2{ 0, suggestionHeight }, ImGuiChildFlags_Borders))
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
					// 上下矢印で選んだ候補を可視範囲へ。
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

		// 入力行(Tab補完を有効化)。
		if (_refocusInput)
		{
			ImGui::SetKeyboardFocusHere();
			_refocusInput = false;
		}
		ImGui::SetNextItemWidth(-1.0f);
		const ImGuiInputTextFlags flags{
			ImGuiInputTextFlags_EnterReturnsTrue
			| ImGuiInputTextFlags_CallbackCompletion // Tab
			| ImGuiInputTextFlags_CallbackHistory    // 上下矢印
			| ImGuiInputTextFlags_CallbackEdit };    // 編集で選択リセット
		if (ImGui::InputText("##input", _inputBuffer, sizeof(_inputBuffer), flags, &InputCallbackThunk, this))
		{
			// 候補を選択中ならEnterで確定、そうでなければ実行(ブラウザ検索風)。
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
	}
}
