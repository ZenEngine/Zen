#include <ZnCore/Windows/WindowsMisc.h>
#include <ZnCore/Logging/Log.h>

#include <ZnCore/DateTime.h>
#include <ZnCore/Containers/MpscQueue.h>
#include <ZnCore/Strings/Format.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>
#include <cstdint>

namespace zen
{
	namespace
	{
		[[nodiscard]] const char* LogToString(const LogLevel level) noexcept
		{
			switch (level)
			{
			case LogLevel::Trace: return "Trace";
			case LogLevel::Debug: return "Debug";
			case LogLevel::Info: return "Info";
			case LogLevel::Warning: return "Warning";
			case LogLevel::Error: return "Error";
			case LogLevel::Fatal: return "Fatal";
			default: return "Unknown";
			}
		}

		/**
		* ログレコード(MPSC キューの 1 要素)。呼び出しスレッドは「時刻/スレッド ID の採取 + メッセージの
		* コピー + push」だけを行い、行フォーマット(snprintf)と全 sink ディスパッチ(stderr/ファイル/
		* デバッガ/structured=エディタ転送)は**ワーカースレッドが実行**する。
		* - FormattedUtf8 は offset ベース(コピー後も GetField が自身のバッファを指す)+ field 名は
		*   フォーマット文字列リテラル(静的寿命)参照 = レコードへの値コピーが安全。
		* - category は ZEN_DEFINE_LOG_CATEGORY の静的オブジェクト = ポインタ保持が安全。
		*/
		struct LogRecord final
		{
			const LogCategoryBase* category{ nullptr };
			LogLevel level{ LogLevel::Info };
			DateTime timestamp{};
			uint64_t threadId{ 0 };
			FormattedUtf8<> message{};
		};

		void FormatLine(char (&line)[2304], size_t& outLength, const LogRecord& record)
		{
			const DateTime& now{ record.timestamp };
			const int lineLength{ std::snprintf(
				line,
				sizeof(line),
				"[%04d.%02u.%02u-%02u:%02u:%02u.%03u][%5llu][%s][%s] %s\n",
				now.year,
				now.month,
				now.day,
				now.hour,
				now.minute,
				now.second,
				now.millisecond,
				static_cast<unsigned long long>(record.threadId),
				reinterpret_cast<const char*>(record.category->GetName()),
				LogToString(record.level),
				reinterpret_cast<const char*>(record.message.ToView().GetData())) };
			outLength = lineLength > 0
				? (std::min)(static_cast<size_t>(lineLength), sizeof(line) - 1)
				: 0;
		}

		/** MPSC キューのノード(レコード内包=intrusive)。生産者が new し、ワーカーが delete する。 */
		struct LogNode final : MpscQueueNode
		{
			LogRecord record{};
		};

		class LoggerState final
		{
		public:
			LoggerState()
			{
				_worker = std::thread([this] { WorkerMain(); });
				s_alive.store(true, std::memory_order::release);
			}

			~LoggerState()
			{
				s_alive.store(false, std::memory_order::release);
				_shutdownRequested.store(true, std::memory_order::release);
				WakeWorker();
				_worker.join(); // ワーカーは退出前にキューをドレインする(残レコードは出し切る)
			}

			void Enqueue(LogNode* node)
			{
				// wait-free push(Vyukov MPSC)。呼び出しスレッドにロックは無い。
				_enqueuedRecords.fetch_add(1, std::memory_order::release);
				_queue.Push(node);
				// ワーカーが寝ているときだけ起こす(通常はフラグ読み 1 回で終わる)。
				// push(release store)→ フラグ読みの順序を消費者側の「フラグ書き → 再ポーリング」と
				// 突き合わせるため seq_cst フェンスを挟む(Dekker 型。取りこぼしはワーカーの
				// タイムアウト待ちが保険で吸収する)。
				std::atomic_thread_fence(std::memory_order::seq_cst);
				if (_workerSleeping.load(std::memory_order::relaxed))
				{
					WakeWorker();
				}
			}

			void Flush()
			{
				const uint64_t target{ _enqueuedRecords.load(std::memory_order::acquire) };
				if (_processedRecords.load(std::memory_order::acquire) >= target)
				{
					return;
				}
				std::unique_lock lock{ _wakeMutex };
				_wakeCondition.notify_one();
				_flushedCondition.wait(lock, [this, target]
					{ return _processedRecords.load(std::memory_order::acquire) >= target; });
			}

			void SetExternalSink(Logger::ExternalSink sink, void* context)
			{
				Flush(); // 旧 sink で処理中のレコードを出し切ってから差し替える
				std::lock_guard lock{ _sinkMutex };
				_externalSink = sink;
				_externalSinkContext = context;
			}

			void SetStructuredSink(Logger::StructuredSink sink, void* context)
			{
				Flush(); // external と同じ規約(旧 sink で出し切ってから差し替え)
				std::lock_guard lock{ _sinkMutex };
				_structuredSink = sink;
				_structuredSinkContext = context;
			}

			static std::atomic<bool> s_alive;

		private:
			void WakeWorker()
			{
				std::lock_guard lock{ _wakeMutex };
				_wakeCondition.notify_one();
			}

			void WorkerMain()
			{
				std::vector<char> block{};
				while (true)
				{
					// ---- ドレイン: 取れるだけ処理(Pop の nullptr は中間状態もあり得るが、
					//      その要素は生産者の link 完了後の次周回で必ず取れる)。 ----
					uint64_t processed{ 0 };
					Logger::ExternalSink externalSink{ nullptr };
					void* externalContext{ nullptr };
					Logger::StructuredSink structuredSink{ nullptr };
					void* structuredContext{ nullptr };
					{
						std::lock_guard lock{ _sinkMutex };
						externalSink = _externalSink;
						externalContext = _externalSinkContext;
						structuredSink = _structuredSink;
						structuredContext = _structuredSinkContext;
					}

					block.clear();
					while (MpscQueueNode* node{ _queue.Pop() })
					{
						LogNode* logNode{ static_cast<LogNode*>(node) };
						const LogRecord& record{ logNode->record };
						if (structuredSink != nullptr)
						{
							std::array<FormatFieldView, 16> fields{};
							for (size_t index{ 0 }; index < record.message.FieldCount(); ++index)
							{
								fields[index] = record.message.GetField(index);
							}
							structuredSink(*record.category, record.level, record.message.ToView(),
								fields.data(), record.message.FieldCount(), structuredContext);
						}
						char line[2304]{};
						size_t length{ 0 };
						FormatLine(line, length, record);
						block.insert(block.end(), line, line + length);
						delete logNode;
						++processed;
					}
					WriteToSinks(block, externalSink, externalContext);

					if (processed > 0)
					{
						// Flush 待ちの起床は sink 書き出し完了後(=Fatal の Flush はファイル/エディタ
						// まで届いてから返る)。notify は mutex 保持下(取りこぼし防止の定石)。
						_processedRecords.fetch_add(processed, std::memory_order::release);
						std::lock_guard lock{ _wakeMutex };
						_flushedCondition.notify_all();
					}

					// ---- スリープ: フラグを立ててから再ポーリング(eventcount 型)。 ----
					if (_shutdownRequested.load(std::memory_order::acquire))
					{
						// 退出条件はカウンタで判定(enqueued は Push 前に増える)。未処理が残っていれば
						// ドレインし直す(中間状態=link 直前の要素も短いスピンで収束する)。
						if (_processedRecords.load(std::memory_order::relaxed)
							>= _enqueuedRecords.load(std::memory_order::acquire))
						{
							break;
						}
						continue;
					}
					_workerSleeping.store(true, std::memory_order::relaxed);
					std::atomic_thread_fence(std::memory_order::seq_cst);
					if (_enqueuedRecords.load(std::memory_order::relaxed)
						> _processedRecords.load(std::memory_order::relaxed))
					{
						_workerSleeping.store(false, std::memory_order::relaxed);
						continue; // スリープ直前に積まれた(または中間状態だった)= 即続行
					}
					{
						std::unique_lock lock{ _wakeMutex };
						// タイムアウト付き: Dekker 型の稀な取りこぼし・spurious への保険(10ms で自己回復)。
						_wakeCondition.wait_for(lock, std::chrono::milliseconds{ 10 });
					}
					_workerSleeping.store(false, std::memory_order::relaxed);
				}
			}

			static void WriteToSinks(std::vector<char>& block, const Logger::ExternalSink externalSink,
				void* const externalContext)
			{
				if (block.empty())
				{
					return;
				}
				PlatformMisc::WriteToStdErr(
					std::u8string_view{ reinterpret_cast<const char8_t*>(block.data()), block.size() });
				if (externalSink != nullptr)
				{
					externalSink(block.data(), block.size(), externalContext);
				}
				PlatformMisc::LogToDebugger(
					std::u8string_view{
						reinterpret_cast<const char8_t*>(block.data()),
						block.size() });
			}

			MpscQueue _queue{};
			std::atomic<uint64_t> _enqueuedRecords{ 0 };
			std::atomic<uint64_t> _processedRecords{ 0 };
			std::atomic<bool> _shutdownRequested{ false };
			std::atomic<bool> _workerSleeping{ false };
			std::mutex _wakeMutex{};              // スリープ/Flush 待ちの CV 用(ログの hot path は通らない)
			std::condition_variable _wakeCondition{};
			std::condition_variable _flushedCondition{};
			std::mutex _sinkMutex{};              // sink ポインタ 4 つの差し替え/スナップショット用
			Logger::ExternalSink _externalSink{ nullptr };
			void* _externalSinkContext{ nullptr };
			Logger::StructuredSink _structuredSink{ nullptr };
			void* _structuredSinkContext{ nullptr };
			std::thread _worker{};
		};

		std::atomic<bool> LoggerState::s_alive{ false };

		LoggerState& GetLoggerState()
		{
			static LoggerState state{};
			return state;
		}
	}

	void Logger::LogFormatted(
		const LogCategoryBase& category,
		const LogLevel level,
		const FormattedUtf8<>& message)
	{
		// 呼び出しスレッドの仕事は「時刻/スレッド ID の採取 + メッセージのコピー + wait-free push」のみ
		// (Vyukov MPSC。ロック無し)。行フォーマットと sink ディスパッチ(stderr/ファイル/デバッガ/
		// エディタ転送)はワーカーが行う(ログバースト時にゲームスレッドを I/O・TCP 送出で止めない)。
		if (!LoggerState::s_alive.load(std::memory_order::acquire))
		{
			// ロガー停止後(静的破棄順)や起動前のフォールバック: 同期で stderr のみ。
			LogRecord record{};
			record.category = &category;
			record.level = level;
			record.timestamp = DateTime::Now();
			record.threadId = PlatformMisc::CurrentThreadId();
			record.message = message;
			char line[2304]{};
			size_t length{ 0 };
			FormatLine(line, length, record);
			if (length > 0)
			{
				PlatformMisc::WriteToStdErr(std::u8string_view{ reinterpret_cast<const char8_t*>(line), length });
			}
			return;
		}

		LogNode* node{ new LogNode{} };
		node->record.category = &category;
		node->record.level = level;
		node->record.timestamp = DateTime::Now();
		node->record.threadId = PlatformMisc::CurrentThreadId();
		node->record.message = message;

		LoggerState& state{ GetLoggerState() };
		state.Enqueue(node);
		if (level == LogLevel::Fatal)
		{
			state.Flush(); // クラッシュ経路は同期: structured 含む全 sink へ出し切ってから落ちる
			if (PlatformMisc::IsDebuggerPresent())
			{
				PlatformMisc::DebugBreak();
			}
			std::abort();
		}
	}

	void Logger::LogMessage(
		const LogCategoryBase& category,
		const LogLevel level,
		const char* format,
		...)
	{
		char buffer[2049]{};
		va_list arguments;
		va_start(arguments, format);
		const int length{ std::vsnprintf(buffer, sizeof(buffer), format, arguments) };
		va_end(arguments);
		if (length <= 0)
		{
			return;
		}

		FormattedUtf8<> message{};
		message.Append(
			reinterpret_cast<const char8_t*>(buffer),
			(std::min)(static_cast<size_t>(length), sizeof(buffer) - 1));
		LogFormatted(category, level, message);
	}

	void Logger::Flush()
	{
		if (LoggerState::s_alive.load(std::memory_order::acquire))
		{
			GetLoggerState().Flush();
		}
	}

	void Logger::SetExternalSink(const ExternalSink sink, void* context)
	{
		GetLoggerState().SetExternalSink(sink, context);
	}

	void Logger::SetStructuredSink(const StructuredSink sink, void* context)
	{
		GetLoggerState().SetStructuredSink(sink, context);
	}
}
