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
	enum class LogVerbosity : uint8_t
	{
		NoLogging = 0,
		Fatal,
		Error,
		Warning,
		Display,
		Log,
		Verbose,
		VeryVerbose,
		All = VeryVerbose,
	};

	class LogCategoryBase
	{
	public:
		LogCategoryBase(const char8_t* name, const LogVerbosity defaultVerbosity)
			: _name{ name }
			, _runtimeVerbosity{ defaultVerbosity }
		{
		}

		LogCategoryBase(const LogCategoryBase&) = delete;
		LogCategoryBase& operator=(const LogCategoryBase&) = delete;

		[[nodiscard]] const char8_t* GetName() const noexcept { return _name; }
		[[nodiscard]] bool IsSuppressed(const LogVerbosity verbosity) const noexcept
		{
			return verbosity > _runtimeVerbosity.load(std::memory_order::relaxed);
		}
		void SetVerbosity(const LogVerbosity verbosity) noexcept
		{
			_runtimeVerbosity.store(verbosity, std::memory_order::relaxed);
		}

	private:
		const char8_t* _name;
		std::atomic<LogVerbosity> _runtimeVerbosity;
	};

	template<LogVerbosity DefaultVerbosity, LogVerbosity InCompileTimeVerbosity>
	class TLogCategory : public LogCategoryBase
	{
	public:
		static constexpr LogVerbosity CompileTimeVerbosity{ InCompileTimeVerbosity };

		explicit TLogCategory(const char8_t* name)
			: LogCategoryBase{ name, DefaultVerbosity }
		{
		}
	};

	class ZNCORE_API Logger final
	{
	public:
		using ExternalSink = void(*)(const char* data, size_t length, void* context) noexcept;
		using StructuredSink = void(*)(
			const LogCategoryBase& category,
			LogVerbosity verbosity,
			Utf8StringView message,
			const FormatFieldView* fields,
			size_t fieldCount,
			void* context) noexcept;

		template<typename... Args>
		static void LogMessage(
			const LogCategoryBase& category,
			const LogVerbosity verbosity,
			FormatDetail::FormatString<std::type_identity_t<Args>...> format,
			Args&&... args)
		{
			const FormattedUtf8<> result{
				FormatStructured(format, std::forward<Args>(args)...) };
			LogFormatted(category, verbosity, result);
		}

		// Compatibility path for existing printf-style call sites.
		static void LogMessage(
			const LogCategoryBase& category,
			LogVerbosity verbosity,
			const char* format,
			...);

		static void Flush();
		static void SetExternalSink(ExternalSink sink, void* context = nullptr);
		static void SetStructuredSink(StructuredSink sink, void* context = nullptr);

	private:
		static void LogFormatted(
			const LogCategoryBase& category,
			LogVerbosity verbosity,
			const FormattedUtf8<>& message);
	};
}

// カテゴリ名(char8_t リテラル)を作るための u8 ストリンジャイズ補助。
// #x で "Name" を得てから u8 と ## で貼り合わせ u8"Name" にする。
#define ZEN_PRIVATE_LOG_U8_(x) u8 ## x
#define ZEN_PRIVATE_LOG_U8STR(x) ZEN_PRIVATE_LOG_U8_(#x)

// ヘッダで extern 宣言(複数TUから参照するカテゴリ)。対の ZEN_DEFINE_LOG_CATEGORY を1つの.cppに置く。
#define ZEN_DECLARE_LOG_CATEGORY_EXTERN(CategoryName, DefaultVerbosity, CompileTimeVerbosity) \
	extern struct ZenLogCategory##CategoryName final \
		: public ::zen::TLogCategory<::zen::LogVerbosity::DefaultVerbosity, ::zen::LogVerbosity::CompileTimeVerbosity> \
	{ \
		ZenLogCategory##CategoryName() : TLogCategory(ZEN_PRIVATE_LOG_U8STR(CategoryName)) {} \
	} CategoryName

#define ZEN_DEFINE_LOG_CATEGORY(CategoryName) ZenLogCategory##CategoryName CategoryName{}

// 1つの .cpp 内だけで使うローカルカテゴリ(宣言+定義を一括、TUローカルの static 実体)。
// UE の DEFINE_LOG_CATEGORY_STATIC 相当。ヘッダには置かない(置くとTUごとに別実体になる)。
#define ZEN_DEFINE_LOG_CATEGORY_STATIC(CategoryName, DefaultVerbosity, CompileTimeVerbosity) \
	static struct ZenLogCategory##CategoryName final \
		: public ::zen::TLogCategory<::zen::LogVerbosity::DefaultVerbosity, ::zen::LogVerbosity::CompileTimeVerbosity> \
	{ \
		ZenLogCategory##CategoryName() : TLogCategory(ZEN_PRIVATE_LOG_U8STR(CategoryName)) {} \
	} CategoryName

#define ZEN_LOG(CategoryName, Verbosity, Format, ...) \
	do \
	{ \
		if constexpr (::zen::LogVerbosity::Verbosity <= std::remove_reference_t<decltype(CategoryName)>::CompileTimeVerbosity) \
		{ \
			if (::zen::LogVerbosity::Verbosity == ::zen::LogVerbosity::Fatal || !(CategoryName).IsSuppressed(::zen::LogVerbosity::Verbosity)) \
			{ \
				::zen::Logger::LogMessage( \
					(CategoryName), \
					::zen::LogVerbosity::Verbosity, \
					(Format), ##__VA_ARGS__); \
			} \
		} \
	} while (false)
