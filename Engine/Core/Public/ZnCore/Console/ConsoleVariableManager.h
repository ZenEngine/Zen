#pragma once
#include "ConsoleVariable.h"
#include <unordered_map>
#include <memory>

namespace zen
{
	/**
	 * @brief コンソール変数を管理するシングルトンクラス
	 * 
	 * このクラスは静的初期化時にコンソール変数を登録し、
	 * リンカーの最適化による削除を防ぐための仕組みを提供します。
	 */
	class ConsoleVariableManager
	{
	public:
		/**
		 * @brief シングルトンインスタンスを取得
		 */
		static ConsoleVariableManager& Get();

		/**
		 * @brief コンソール変数を登録
		 * @param variable 登録する変数のポインタ
		 * @return 登録が成功した場合true
		 */
		bool RegisterVariable(IConsoleVariable* variable);

		/**
		 * @brief コンソール変数を名前で検索
		 * @param name 変数名
		 * @return 見つかった変数のポインタ。見つからない場合nullptr
		 */
		IConsoleVariable* FindVariable(const char* name) const;

		/**
		 * @brief 登録されているすべての変数を取得
		 */
		const std::unordered_map<std::string, IConsoleVariable*>& GetAllVariables() const
		{
			return _variables;
		}

	private:
		ConsoleVariableManager() = default;
		~ConsoleVariableManager() = default;
		ConsoleVariableManager(const ConsoleVariableManager&) = delete;
		ConsoleVariableManager& operator=(const ConsoleVariableManager&) = delete;

		std::unordered_map<std::string, IConsoleVariable*> _variables;
	};
}
