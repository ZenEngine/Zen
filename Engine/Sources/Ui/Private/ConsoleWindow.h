#pragma once
#include <ZnCore/Strings/String.h>
#include <vector>

struct ImGuiInputTextCallbackData;

namespace zen
{
	/**
	* ConsoleRegistryのCVar/コマンドを表示・実行するImGuiウィンドウ。
	* 入力行の実行履歴、CVar一覧(フィルタ)、コマンド入力、予測変換(Tab補完+候補リスト)を提供する。
	*/
	class ConsoleWindow final
	{
	public:
		void Draw(bool* pOpen, bool expanded);

		/** ImGuiのInputTextコールバック(Tab補完)。内部用。 */
		int OnInputCallback(ImGuiInputTextCallbackData* data);

	private:
		void ExecuteInput();
		void ApplyCompletion(const String& name);
		/** 現在の入力(nameToken)をnameで置換した確定文字列を作る。引数部は保持。 */
		[[nodiscard]] String BuildCompletion(StringView current, const String& name) const;

		char _inputBuffer[256]{};
		char _filterBuffer[128]{};
		std::vector<String> _log{};
		std::vector<String> _history{};       // 実行済みコマンドの履歴(古い→新しい)
		int _historyPos{ -1 };                // 履歴たどり位置(-1=現在の入力)
		std::vector<String> _completions{};   // 現在の入力に対する予測候補
		int _selectedCompletion{ -1 };        // 上下矢印で選択中の候補(-1=未選択)
		bool _scrollToBottom{ false };
		bool _refocusInput{ false };
		String _pendingCompletionName{};
		bool _spaceCompletionActive{ false };
		bool _scrollSelectionIntoView{ false }; // 選択候補を可視範囲にスクロール
	};
}
