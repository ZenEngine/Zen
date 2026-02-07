#pragma once
#include <ZnMinimalCore/CoreTypes.h>
#include <string>
#include <functional>

namespace zen
{
	/**
	 * @brief コンソール変数の基底クラス
	 */
	class IConsoleVariable
	{
	public:
		virtual ~IConsoleVariable() = default;

		/**
		 * @brief 変数名を取得
		 */
		virtual const char* GetName() const = 0;

		/**
		 * @brief 変数の説明を取得
		 */
		virtual const char* GetHelp() const = 0;

		/**
		 * @brief 文字列として値を取得
		 */
		virtual std::string GetString() const = 0;

		/**
		 * @brief 文字列から値を設定
		 */
		virtual void SetFromString(const std::string& value) = 0;
	};

	/**
	 * @brief 型付きコンソール変数
	 */
	template<typename T>
	class TConsoleVariable : public IConsoleVariable
	{
	public:
		using ValueType = T;
		using OnChangedCallback = std::function<void(const T&)>;

		TConsoleVariable(const char* name, const char* help, const T& defaultValue)
			: _name(name)
			, _help(help)
			, _value(defaultValue)
		{
		}

		virtual ~TConsoleVariable() = default;

		const char* GetName() const override { return _name; }
		const char* GetHelp() const override { return _help; }

		/**
		 * @brief 値を取得
		 */
		const T& GetValue() const { return _value; }

		/**
		 * @brief 値を設定
		 */
		void SetValue(const T& value)
		{
			_value = value;
			if (_onChangedCallback)
			{
				_onChangedCallback(_value);
			}
		}

		/**
		 * @brief 変更コールバックを設定
		 */
		void SetOnChangedCallback(OnChangedCallback callback)
		{
			_onChangedCallback = callback;
		}

		std::string GetString() const override;
		void SetFromString(const std::string& value) override;

	private:
		const char* _name;
		const char* _help;
		T _value;
		OnChangedCallback _onChangedCallback;
	};
}
