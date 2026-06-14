#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

/**
* UE_LOGスタイルのロギング。
*
* 使い方:
*   // ヘッダ(他の翻訳単位からも使う場合)
*   ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogMyGame, Log, All);
*   // cpp(1か所)
*   ZEN_DEFINE_LOG_CATEGORY(LogMyGame);
*
*   ZEN_LOG(LogMyGame, Warning, "Player %d died at (%f, %f)", playerId, x, y);
*
* 特性:
* - 第3引数(CompileTimeVerbosity)を超えるログはコンパイル時に除去される(if constexpr)。
* - 実行時Verbosityはカテゴリごとにatomicで、SetVerbosityでいつでも変更できる。
* - スレッドセーフ。呼び出しスレッドはフォーマットとキュー投入のみ行い、
*   ファイル/コンソールへの書き出しは専用スレッドが行う(大量ログでも呼び出し側がIOでブロックしない)。
* - Fatalは全ログをフラッシュしてからプロセスを終了する。
*
* 出力先: stderr / OutputDebugString / Saved/Zen.log
* 行形式: [2026.06.13-12:34:56.789][スレッドID][カテゴリ][Verbosity] メッセージ
*/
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

	/** ログカテゴリの実行時状態。グローバル変数として定義される(マクロ経由)。 */
	class LogCategoryBase
	{
	public:
		LogCategoryBase(const char* name, LogVerbosity defaultVerbosity)
			: _name{ name }
			, _runtimeVerbosity{ defaultVerbosity }
		{
		}

		LogCategoryBase(const LogCategoryBase&) = delete;
		LogCategoryBase& operator=(const LogCategoryBase&) = delete;

		[[nodiscard]] const char* GetName() const noexcept { return _name; }

		[[nodiscard]] bool IsSuppressed(LogVerbosity verbosity) const noexcept
		{
			return verbosity > _runtimeVerbosity.load(std::memory_order::relaxed);
		}

		void SetVerbosity(LogVerbosity verbosity) noexcept
		{
			_runtimeVerbosity.store(verbosity, std::memory_order::relaxed);
		}

	private:
		const char* _name;
		std::atomic<LogVerbosity> _runtimeVerbosity;
	};

	template<LogVerbosity DefaultVerbosity, LogVerbosity InCompileTimeVerbosity>
	class TLogCategory : public LogCategoryBase
	{
	public:
		static constexpr LogVerbosity CompileTimeVerbosity{ InCompileTimeVerbosity };

		explicit TLogCategory(const char* name)
			: LogCategoryBase(name, DefaultVerbosity)
		{
		}
	};

	class Logger final
	{
	public:
		using ExternalSink = void(*)(const char* data, size_t length, void* context) noexcept;

		/**
		* フォーマットしてログキューへ投入する(printfスタイル)。通常はZEN_LOGマクロ経由で呼ぶ。
		* 任意のスレッドから呼べる。verbosityがFatalの場合、フラッシュ後にプロセスを終了する(戻らない)。
		*/
		static void LogMessage(const LogCategoryBase& category, LogVerbosity verbosity, const char* format, ...);

		/** キューに積まれたログがすべて出力されるまで待つ。 */
		static void Flush();
		static void SetExternalSink(ExternalSink sink, void* context = nullptr);
	};
}

/** カテゴリを宣言する(ヘッダ用)。DefaultVerbosity = 実行時の初期値、CompileTimeVerbosity = これを超えるログはコンパイル時に除去。 */
#define ZEN_DECLARE_LOG_CATEGORY_EXTERN(CategoryName, DefaultVerbosity, CompileTimeVerbosity) \
	extern struct ZenLogCategory##CategoryName final \
		: public ::zen::TLogCategory<::zen::LogVerbosity::DefaultVerbosity, ::zen::LogVerbosity::CompileTimeVerbosity> \
	{ \
		ZenLogCategory##CategoryName() : TLogCategory(#CategoryName) {} \
	} CategoryName

/** カテゴリを定義する(cpp用、1か所)。 */
#define ZEN_DEFINE_LOG_CATEGORY(CategoryName) ZenLogCategory##CategoryName CategoryName{}

#define ZEN_LOG(CategoryName, Verbosity, Format, ...) \
	do \
	{ \
		if constexpr (::zen::LogVerbosity::Verbosity <= std::remove_reference_t<decltype(CategoryName)>::CompileTimeVerbosity) \
		{ \
			/* Fatalは実行時Verbosityに関わらず必ず出す。 */ \
			if (::zen::LogVerbosity::Verbosity == ::zen::LogVerbosity::Fatal || !(CategoryName).IsSuppressed(::zen::LogVerbosity::Verbosity)) \
			{ \
				::zen::Logger::LogMessage((CategoryName), ::zen::LogVerbosity::Verbosity, (Format), ##__VA_ARGS__); \
			} \
		} \
	} while (false)
