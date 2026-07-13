#pragma once

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Strings/String.h>
#include <ZnUiCore/UiCoreApi.h>

#include <memory>

namespace zen::ui
{
	class UiWidget;

	/**
	* 型名 → ウィジェット生成(マークアップ/エディタがツリーを組む入口)。
	*
	* リフレクションの TypeInfo は「プロパティの読み書き」は担うが「生成」は担わないため、
	* 型名からインスタンスを作るこのレジストリが要る。標準ウィジェットは UiCore が起動時に
	* 自己登録し、ゲーム/プラグインの独自ウィジェットは ZEN_UI_REGISTER_WIDGET で足す。
	*/
	namespace UiWidgetFactory
	{
		using CreateFn = std::unique_ptr<UiWidget> (*)();

		ZNUICORE_API void Register(StringView typeName, CreateFn create);

		/** 型名からウィジェットを生成する(未登録なら nullptr)。 */
		[[nodiscard]] ZNUICORE_API std::unique_ptr<UiWidget> Create(StringView typeName);

		[[nodiscard]] ZNUICORE_API bool IsRegistered(StringView typeName);

		/** 登録済み型名の一覧(エディタのパレット表示用)。 */
		[[nodiscard]] ZNUICORE_API Span<const String> RegisteredTypes();
	}

	/** 静的自己登録ヘルパ(翻訳単位に1つ置く)。 */
	class ZNUICORE_API UiWidgetRegistrar final
	{
	public:
		UiWidgetRegistrar(const StringView typeName, const UiWidgetFactory::CreateFn create)
		{
			UiWidgetFactory::Register(typeName, create);
		}
	};
}

// 一意な変数名の生成(型名が修飾名だと ## で連結できないため行番号を使う)。
#define ZEN_PRIVATE_UI_CONCAT_IMPL(a, b) a##b
#define ZEN_PRIVATE_UI_CONCAT(a, b) ZEN_PRIVATE_UI_CONCAT_IMPL(a, b)

/**
* 型を生成レジストリへ登録する(cpp に書く。修飾名可)。
* **登録名はリフレクションの型名**(TypeInfo::GetName)をそのまま使う=マークアップの type 文字列と
* リフレクションの型名が構造的に一致する(手書きの文字列がずれる余地を残さない)。
*/
#define ZEN_UI_REGISTER_WIDGET(Type) \
	namespace \
	{ \
		const ::zen::ui::UiWidgetRegistrar ZEN_PRIVATE_UI_CONCAT(s_zenUiRegistrar_, __LINE__){ \
			Type::StaticTypeInfo().GetName(), \
			[]() -> std::unique_ptr<::zen::ui::UiWidget> { return std::make_unique<Type>(); } }; \
	}
