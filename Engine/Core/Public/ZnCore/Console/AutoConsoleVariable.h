#pragma once
#include "ConsoleVariable.h"
#include "ConsoleVariableManager.h"

namespace zen
{
	/**
	 * @brief 自動登録コンソール変数
	 * 
	 * このクラスのstatic変数として宣言することで、
	 * プログラム起動時に自動的にコンソール変数が登録されます。
	 * 
	 * UEのFAutoConsoleVariableと同様の仕組みで、
	 * コンストラクタの副作用により登録処理が行われるため、
	 * リンカーの最適化によって削除されることはありません。
	 * 
	 * 使用例:
	 * @code
	 * static zen::AutoConsoleVariable<int32_t> CVarDebugLevel(
	 *     "debug.level",
	 *     "デバッグレベル (0=無効, 1=基本, 2=詳細)",
	 *     1
	 * );
	 * @endcode
	 */
	template<typename T>
	class AutoConsoleVariable
	{
	public:
		/**
		 * @brief コンストラクタ
		 * @param name 変数名
		 * @param help 変数の説明
		 * @param defaultValue デフォルト値
		 */
		AutoConsoleVariable(const char* name, const char* help, const T& defaultValue)
			: _variable(name, help, defaultValue)
		{
			// コンストラクタで登録処理を実行
			// この副作用により、リンカーはこの変数を削除できない
			ConsoleVariableManager::Get().RegisterVariable(&_variable);
		}

		// コピー/ムーブ禁止
		AutoConsoleVariable(const AutoConsoleVariable&) = delete;
		AutoConsoleVariable& operator=(const AutoConsoleVariable&) = delete;
		AutoConsoleVariable(AutoConsoleVariable&&) = delete;
		AutoConsoleVariable& operator=(AutoConsoleVariable&&) = delete;

		/**
		 * @brief 値を取得
		 */
		const T& GetValue() const { return _variable.GetValue(); }

		/**
		 * @brief 値を設定
		 */
		void SetValue(const T& value) { _variable.SetValue(value); }

		/**
		 * @brief 内部の変数オブジェクトを取得
		 */
		TConsoleVariable<T>& GetVariable() { return _variable; }
		const TConsoleVariable<T>& GetVariable() const { return _variable; }

		/**
		 * @brief operator->でアクセス可能にする
		 */
		TConsoleVariable<T>* operator->() { return &_variable; }
		const TConsoleVariable<T>* operator->() const { return &_variable; }

	private:
		TConsoleVariable<T> _variable;
	};

	/**
	 * @brief リンカーの最適化を防ぐためのヘルパー関数
	 * 
	 * この関数は実際には使用されませんが、
	 * コンパイラ/リンカーに対して変数が参照されていることを示すために使用できます。
	 * 
	 * 注: 通常はコンストラクタの副作用だけで十分ですが、
	 * 追加の保証が必要な場合に使用できます。
	 */
	template<typename T>
	void KeepConsoleVariableAlive(const AutoConsoleVariable<T>& var)
	{
		// volatileを使用してコンパイラの最適化を防ぐ
		volatile const void* ptr = &var;
		(void)ptr;
	}
}

/**
 * @brief コンソール変数を定義するマクロ
 * 
 * プラットフォーム固有の属性を使用して、
 * より確実にリンカーの最適化を防ぐことができます。
 */
#if defined(__GNUC__) || defined(__clang__)
	// GCC/Clangでは__attribute__((used))を使用
	#define ZEN_DEFINE_CONSOLE_VARIABLE(Type, VarName, Name, Help, DefaultValue) \
		__attribute__((used)) static zen::AutoConsoleVariable<Type> VarName(Name, Help, DefaultValue)
#elif defined(_MSC_VER)
	// MSVCでは#pragma sectionとcommentを使用
	#define ZEN_DEFINE_CONSOLE_VARIABLE(Type, VarName, Name, Help, DefaultValue) \
		__pragma(comment(linker, "/include:" #VarName)) \
		static zen::AutoConsoleVariable<Type> VarName(Name, Help, DefaultValue)
#else
	// その他のコンパイラでは通常の定義
	#define ZEN_DEFINE_CONSOLE_VARIABLE(Type, VarName, Name, Help, DefaultValue) \
		static zen::AutoConsoleVariable<Type> VarName(Name, Help, DefaultValue)
#endif
