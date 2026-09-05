#pragma once

#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Delegate/Delegate.h>
#include <ZnCore/Misc/StringId.h>
#include <ZnCore/Strings/String.h>
#include <ZnUiCore/UiCoreApi.h>
#include <ZnUiCore/Widgets/UiOverlay.h>

namespace zen::ui
{
	/**
	* コマンド層(Command / Intent / Shortcut のコンテキストルーティング)。
	*
	*   KeyChord → UiCommandId → フォーカス文脈(focused から親へ)→ ハンドラ(Execute / CanExecute / IsChecked)
	*
	* - UiCommandRegistry(アプリに 1 つ): コマンドの定義(id・ラベル・説明)とキー割り当て(chord → id、複数可)、
	*   グローバルハンドラ(ツリーに無いときの受け皿)。
	* - UiCommandScope(ウィジェット): 部分木の文脈でハンドラを提供する。同じ Delete を TextBox では文字削除
	*   (OnKeyEvent が先に消費)、アセット一覧では「削除」として扱える。
	* - UiCommandRouter(UiRoot に 1 つ): 解決と実行。Menu / Button / ショートカットは全て同じ id を参照する。
	*/
	using UiCommandId = StringId;

	struct UiCommandDesc final
	{
		UiCommandId id{};
		String label;			// メニュー等の既定ラベル
		String description;		// ツールチップ
		InputChord defaultChord{};	// 既定のキー割り当て(Unknown = 無し)
	};

	struct UiCommandHandler final
	{
		TDelegate<void()> execute{};
		TDelegate<bool()> canExecute{};	// 未束縛 = 常に可
		TDelegate<bool()> isChecked{};	// 未束縛 = チェック概念なし

		[[nodiscard]] bool CanExecute() const { return !canExecute.IsBound() || canExecute.Execute(); }
		[[nodiscard]] bool HasCheck() const noexcept { return isChecked.IsBound(); }
		[[nodiscard]] bool IsChecked() const { return isChecked.IsBound() && isChecked.Execute(); }
	};

	/** "Ctrl+Shift+S" のような表示文字列。 */
	ZNUICORE_API void UiChordToString(const InputChord& chord, String& out);
	/** 表示文字列からの解析(失敗なら false。"Ctrl+O" / "Delete" / "F5" 等)。 */
	ZNUICORE_API bool UiChordFromString(StringView text, InputChord& out);

	class ZNUICORE_API UiCommandRegistry final
	{
	public:
		UiCommandRegistry() = default;
		// GlobalHandler(TDelegate)は move-only。暗黙のコピー代入が TArray<GlobalHandler> のコピーを実体化して
		// ビルドが落ちるため、レジストリ自体を non-copyable にする(所有は UiSystem の unique_ptr で 1 つ)。
		UiCommandRegistry(const UiCommandRegistry&) = delete;
		UiCommandRegistry& operator=(const UiCommandRegistry&) = delete;
		UiCommandRegistry(UiCommandRegistry&&) = default;
		UiCommandRegistry& operator=(UiCommandRegistry&&) = default;

		/** 定義を登録(同 id の再登録は上書き)。defaultChord があれば割り当ても行う。 */
		void Register(const UiCommandDesc& desc);
		[[nodiscard]] const UiCommandDesc* Find(UiCommandId id) const noexcept;

		/** キー割り当て(1 chord に複数 id 可=文脈で解決。同 id の既存割り当ては置き換える)。 */
		void Bind(const InputChord& chord, UiCommandId id);
		void Unbind(UiCommandId id);
		/** id の割り当て(無ければ Unknown)。 */
		[[nodiscard]] InputChord FindChord(UiCommandId id) const noexcept;
		/** chord に割り当てられた id(登録順)。 */
		void FindCommands(const InputChord& chord, TArray<UiCommandId>& out) const;

		/** ツリーに文脈ハンドラが無いときの受け皿(アプリ全体のコマンド)。 */
		void SetGlobalHandler(UiCommandId id, UiCommandHandler&& handler);
		[[nodiscard]] const UiCommandHandler* FindGlobalHandler(UiCommandId id) const noexcept;

		[[nodiscard]] Span<const UiCommandDesc> GetCommands() const noexcept { return Span<const UiCommandDesc>{ _commands.GetData(), _commands.Num() }; }

	private:
		struct Binding final
		{
			InputChord chord{};
			UiCommandId id{};
		};
		struct GlobalHandler final
		{
			UiCommandId id{};
			UiCommandHandler handler{};
		};

		TArray<UiCommandDesc> _commands;
		TArray<Binding> _bindings;
		TArray<GlobalHandler> _globals;
	};

	/**
	* コマンドの文脈(部分木)。ハンドラを id で提供する。フォーカス中のウィジェットから親へ辿って
	* 最初に CanExecute なハンドラが実行される(CanExecute でないものは飛ばして外側へ)。
	*/
	ZNCLASS()
	class ZNUICORE_API UiCommandScope final : public UiOverlay
	{
		ZEN_REFLECT_BODY()
	public:
		void SetHandler(UiCommandId id, UiCommandHandler&& handler);
		[[nodiscard]] const UiCommandHandler* FindCommandHandler(UiCommandId id) const noexcept override;

	private:
		struct Entry final
		{
			UiCommandId id{};
			UiCommandHandler handler{};
		};
		TArray<Entry> _handlers;
	};

	/** 解決結果(どこで見つかったか)。 */
	struct UiCommandResolution final
	{
		const UiCommandHandler* handler{ nullptr };
		const UiWidget* provider{ nullptr };	// nullptr = グローバル
	};

	class UiRoot;

	class ZNUICORE_API UiCommandRouter final
	{
	public:
		explicit UiCommandRouter(UiRoot& root) noexcept
			: _root{ &root }
		{
		}

		/** フォーカス文脈(focused → 親 → グローバル)で最初に CanExecute なハンドラ。無ければ handler=nullptr。 */
		[[nodiscard]] UiCommandResolution Resolve(UiCommandId id) const;
		/** フォーカス文脈で解決して実行。実行したら true。 */
		bool Dispatch(UiCommandId id) const;
		[[nodiscard]] bool CanExecute(UiCommandId id) const { return Resolve(id).handler != nullptr; }
		[[nodiscard]] bool IsChecked(UiCommandId id) const;
		/** ハンドラがチェック概念を持つか(メニューのチェック表示用)。 */
		[[nodiscard]] bool HasCheck(UiCommandId id) const;

		/** キーからコマンドへ(割り当て済み id のうち実行できたもの)。実行したら true。 */
		bool DispatchChord(const InputChord& chord) const;
		/** 同期判定用: このキーで実行できるコマンドがあるか(実行はしない)。 */
		[[nodiscard]] bool CanDispatchChord(const InputChord& chord) const;

	private:
		UiRoot* _root;
	};
}
