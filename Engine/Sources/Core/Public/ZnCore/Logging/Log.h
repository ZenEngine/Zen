#pragma once

#include <ZnCore/CoreApi.h>

#include <ZnCore/Strings/Format.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace zen
{
	// ログメッセージの重大度。数値が大きいほど重大(C# 側 LogLevel と値・順序を一致させること)。
	enum class LogLevel : uint8_t
	{
		Trace = 0,
		Debug,
		Info,
		Warning,
		Error,
		Fatal,
	};

	// カテゴリの表示閾値(メッセージ重大度ではない)。`level >= filter` のメッセージだけ出す。
	// `All`=全部出す・`NoLogging`=全部抑制。閾値部分は LogLevel と値を揃える(比較を素の数値でできる)。
	enum class LogLevelFilter : uint8_t
	{
		Trace = 0,
		Debug,
		Info,
		Warning,
		Error,
		Fatal,
		NoLogging, // 何も出さない(最上位より上の番兵)
		All = Trace,
	};

	class LogCategoryBase
	{
	public:
		LogCategoryBase(const char8_t* name, const LogLevelFilter defaultFilter)
			: _name{ name }
			, _runtimeFilter{ defaultFilter }
		{
		}

		LogCategoryBase(const LogCategoryBase&) = delete;
		LogCategoryBase& operator=(const LogCategoryBase&) = delete;

		[[nodiscard]] const char8_t* GetName() const noexcept { return _name; }
		[[nodiscard]] bool IsSuppressed(const LogLevel level) const noexcept
		{
			const LogLevelFilter filter{ _runtimeFilter.load(std::memory_order::relaxed) };
			return filter == LogLevelFilter::NoLogging
				|| static_cast<uint8_t>(level) < static_cast<uint8_t>(filter);
		}
		void SetFilter(const LogLevelFilter filter) noexcept
		{
			_runtimeFilter.store(filter, std::memory_order::relaxed);
		}

	private:
		const char8_t* _name;
		std::atomic<LogLevelFilter> _runtimeFilter;
	};

	template<LogLevelFilter DefaultFilter, LogLevelFilter InCompileTimeFilter>
	class TLogCategory : public LogCategoryBase
	{
	public:
		static constexpr LogLevelFilter CompileTimeFilter{ InCompileTimeFilter };

		explicit TLogCategory(const char8_t* name)
			: LogCategoryBase{ name, DefaultFilter }
		{
		}
	};

	class ZNCORE_API Logger final
	{
	public:
		using ExternalSink = void(*)(const char* data, size_t length, void* context) noexcept;
		using StructuredSink = void(*)(
			const LogCategoryBase& category,
			LogLevel level,
			Utf8StringView message,
			const FormatFieldView* fields,
			size_t fieldCount,
			void* context) noexcept;

		template<typename... Args>
		static void LogMessage(
			const LogCategoryBase& category,
			const LogLevel level,
			FormatDetail::FormatString<std::type_identity_t<Args>...> format,
			Args&&... args)
		{
			const FormattedUtf8<> result{
				FormatStructured(format, std::forward<Args>(args)...) };
			LogFormatted(category, level, result);
		}

		// Compatibility path for existing printf-style call sites.
		static void LogMessage(
			const LogCategoryBase& category,
			LogLevel level,
			const char* format,
			...);

		static void Flush();
		static void SetExternalSink(ExternalSink sink, void* context = nullptr);
		static void SetStructuredSink(StructuredSink sink, void* context = nullptr);

	private:
		static void LogFormatted(
			const LogCategoryBase& category,
			LogLevel level,
			const FormattedUtf8<>& message);
	};
}

// カテゴリ名(char8_t リテラル)を作るための u8 ストリンジャイズ補助。
// #x で "Name" を得てから u8 と ## で貼り合わせ u8"Name" にする。
#define ZEN_PRIVATE_LOG_U8_(x) u8 ## x
#define ZEN_PRIVATE_LOG_U8STR(x) ZEN_PRIVATE_LOG_U8_(#x)

// ヘッダで extern 宣言(複数TUから参照するカテゴリ)。対の ZEN_DEFINE_LOG_CATEGORY を1つの.cppに置く。
// DefaultFilter/CompileTimeFilter は LogLevelFilter(表示閾値)。
#define ZEN_DECLARE_LOG_CATEGORY_EXTERN(CategoryName, DefaultFilter, CompileTimeFilter) \
	extern struct ZenLogCategory##CategoryName final \
		: public ::zen::TLogCategory<::zen::LogLevelFilter::DefaultFilter, ::zen::LogLevelFilter::CompileTimeFilter> \
	{ \
		ZenLogCategory##CategoryName() : TLogCategory(ZEN_PRIVATE_LOG_U8STR(CategoryName)) {} \
	} CategoryName

#define ZEN_DEFINE_LOG_CATEGORY(CategoryName) ZenLogCategory##CategoryName CategoryName{}

// 1つの .cpp 内だけで使うローカルカテゴリ(宣言+定義を一括、TUローカルの static 実体)。
// ログカテゴリの定義。ヘッダには置かない(置くとTUごとに別実体になる)。
#define ZEN_DEFINE_LOG_CATEGORY_STATIC(CategoryName, DefaultFilter, CompileTimeFilter) \
	static struct ZenLogCategory##CategoryName final \
		: public ::zen::TLogCategory<::zen::LogLevelFilter::DefaultFilter, ::zen::LogLevelFilter::CompileTimeFilter> \
	{ \
		ZenLogCategory##CategoryName() : TLogCategory(ZEN_PRIVATE_LOG_U8STR(CategoryName)) {} \
	} CategoryName

// メッセージは LogLevel。コンパイル時に「level >= カテゴリの CompileTimeFilter」でなければ消える。
#define ZEN_LOG(CategoryName, Level, Format, ...) \
	do \
	{ \
		if constexpr (static_cast<std::uint8_t>(::zen::LogLevel::Level) \
			>= static_cast<std::uint8_t>(std::remove_reference_t<decltype(CategoryName)>::CompileTimeFilter)) \
		{ \
			if (::zen::LogLevel::Level == ::zen::LogLevel::Fatal || !(CategoryName).IsSuppressed(::zen::LogLevel::Level)) \
			{ \
				::zen::Logger::LogMessage( \
					(CategoryName), \
					::zen::LogLevel::Level, \
					(Format), ##__VA_ARGS__); \
			} \
		} \
	} while (false)
