#include <ZnNet/NetTypes.h>
#include <ZnCore/Strings/Format.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorLinkMessages.h>              // 型付き IPC ペイロード宣言(単一真実)
#include <ZnEditorRuntime/EditorRuntime.products.generated.h> // ProductTraits(バージョンハッシュ)

#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/BoundedSpscQueue.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Strings/StringParse.h>
#include <ZnNet/TcpStream.h>
#include <ZnRhi/GpuCapture.h>
#include <ZnUi/UiRenderer.h> // スクリーンショット完了フック(SetScreenshotNotifier)

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <string_view>
#include <thread>

#if defined(_WIN32)
#include <process.h> // _getpid
#else
#include <unistd.h> // getpid
#endif
#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEditorLink, Info, All);

		// エディタ(C# RuntimeChannel)の listen ポートは固定しない。エディタが OS 任せで bind した番号を
		// 起動引数 --editorlink=<port> で渡す(Docs/Design/RuntimeTargets.md §4)。固定ポートだと
		// エディタを 2 つ起動したとき、2 つ目のランタイムが 1 つ目のエディタへ繋がって混線する。
		constexpr StringView kEditorLinkOption{ u8"editorlink" };

		// type スロット = typeKey(ProductTraits<T>::kTypeKey。中央 enum は廃止=EditorLinkMessages.h 参照)。
		constexpr int32_t MaxFrameBytes{ 16 * 1024 * 1024 };
		// 送信待ちログの上限。溢れたら古い順に捨てる(バックプレッシャ・接続断や遅延で無制限に溜めない)。
		constexpr size_t MaxOutboundMessages{ 4096 };

		void WriteInt32LE(std::byte* dst, int32_t value) noexcept
		{
			const auto u{ static_cast<uint32_t>(value) };
			dst[0] = static_cast<std::byte>(u & 0xFFu);
			dst[1] = static_cast<std::byte>((u >> 8) & 0xFFu);
			dst[2] = static_cast<std::byte>((u >> 16) & 0xFFu);
			dst[3] = static_cast<std::byte>((u >> 24) & 0xFFu);
		}

		[[nodiscard]] int32_t ReadInt32LE(const std::byte* src) noexcept
		{
			const auto u{ static_cast<uint32_t>(src[0])
				| (static_cast<uint32_t>(src[1]) << 8)
				| (static_cast<uint32_t>(src[2]) << 16)
				| (static_cast<uint32_t>(src[3]) << 24) };
			return static_cast<int32_t>(u);
		}

		// 1 フレーム([len][type][payload])を送る。
		[[nodiscard]] bool SendFrame(TcpStream& stream, uint32_t typeKey, Span<const std::byte> payload)
		{
			std::byte header[8];
			WriteInt32LE(header, static_cast<int32_t>(payload.size()));
			WriteInt32LE(header + 4, static_cast<int32_t>(typeKey));
			if (!stream.WriteExactly(Span<const std::byte>{ header, sizeof(header) }))
			{
				return false;
			}
			return payload.empty() || stream.WriteExactly(payload);
		}

		void AppendInt32LE(std::vector<std::byte>& buffer, int32_t value)
		{
			std::byte tmp[4];
			WriteInt32LE(tmp, value);
			buffer.insert(buffer.end(), tmp, tmp + sizeof(tmp));
		}

		// float を IEEE754 の 32bit として little-endian で積む(C# 側 BinaryPrimitives.ReadSingleLittleEndian と対)。
		void AppendFloatLE(std::vector<std::byte>& buffer, float value)
		{
			int32_t bits{ 0 };
			std::memcpy(&bits, &value, sizeof(bits));
			AppendInt32LE(buffer, bits);
		}

		// u64 は下位 32bit → 上位 32bit の順(C# 側 ReadUInt64LittleEndian と対)。
		void AppendUInt64LE(std::vector<std::byte>& buffer, uint64_t value)
		{
			AppendInt32LE(buffer, static_cast<int32_t>(value & 0xFFFFFFFFull));
			AppendInt32LE(buffer, static_cast<int32_t>((value >> 32) & 0xFFFFFFFFull));
		}

		// 長さ前置き UTF-8 文字列を積む([i32 len][utf8])。C# 側 TryReadString と一致。
		void AppendString(std::vector<std::byte>& buffer, StringView text)
		{
			AppendInt32LE(buffer, static_cast<int32_t>(text.Len()));
			const auto* bytes{ reinterpret_cast<const std::byte*>(text.GetData()) };
			buffer.insert(buffer.end(), bytes, bytes + text.Len());
		}

		[[nodiscard]] StringView AsView(const char8_t* str) noexcept
		{
			return str != nullptr ? StringView{ str } : StringView{};
		}

		[[nodiscard]] std::u8string_view AsU8(const StringView view) noexcept
		{
			return std::u8string_view{ view.GetData(), view.Len() };
		}

		// コンソールカタログ本文を作る(ConsoleCatalogMsg。宣言は EditorLinkMessages.h が単一真実)。
		// Hidden な CVar は除外(コンソール UI に出さない規約)。
		// 文字列は要素配列より先に tail へ積む(AppendString が返す ref は blob 先頭基準なので、
		// 後から要素配列を追記しても値は不変)。
		[[nodiscard]] std::vector<std::byte> BuildConsoleCatalogPayload()
		{
			const ConsoleRegistry& registry{ ConsoleRegistry::Get() };

			ProductBlobBuilder<ConsoleCatalogMsg> builder{};
			std::vector<ConsoleCatalogEntry> entries{};

			registry.ForEachCommand([&](const ConsoleCommand& command)
				{
					ConsoleCatalogEntry entry{};
					entry.kind = 0;
					entry.valueType = 0xFF; // 該当なし
					entry.name = builder.AppendString(AsU8(AsView(command.GetName())));
					entry.help = builder.AppendString(AsU8(AsView(command.GetHelp())));
					entry.value = ProductStringRef{}; // 空
					entries.push_back(entry);
				});

			registry.ForEachCVar([&](const ICVar& cvar)
				{
					if (cvar.IsHidden())
					{
						return;
					}
					ConsoleCatalogEntry entry{};
					entry.kind = 1;
					entry.valueType = static_cast<uint8_t>(cvar.GetType());
					entry.name = builder.AppendString(AsU8(AsView(cvar.GetName())));
					entry.help = builder.AppendString(AsU8(AsView(cvar.GetHelp())));
					const String value{ cvar.GetValueString() };
					entry.value = builder.AppendString(AsU8(value));
					entries.push_back(entry);
				});

			builder.Root().entries = builder.Append(
				Span<const ConsoleCatalogEntry>{ entries.data(), entries.size() });
			return builder.Finish();
		}

		// 受信キューの容量(単一プロデューサ=受信スレッド / 単一コンシューマ=main の TryDequeue)。
		// 満杯時は受信スレッドが空きを待つ(ReadLoop の背圧)ので上限はレイテンシ調整の意味しかないが、
		// レベルスナップショットのバースト(数千メッセージ)を 1〜2 フレームで捌ける程度に取る。
		constexpr size_t IncomingQueueCapacity{ 4096 };
	}

	namespace
	{
		[[nodiscard]] uint32_t CurrentProcessId() noexcept
		{
#if defined(_WIN32)
			return static_cast<uint32_t>(_getpid());
#else
			return static_cast<uint32_t>(getpid());
#endif
		}

		// 用途(TargetHelloMsg::purpose): 0=不明 1=編集ビューポート 2=ゲーム実行。--purpose= が無ければ
		// --embedded → 編集ビューポート、--level → ゲーム実行と推定する。
		[[nodiscard]] uint8_t ResolvePurpose()
		{
			const CommandLine& commandLine{ CommandLine::Get() };
			const StringView purposeText{ commandLine.GetOptionValue(u8"purpose").value_or(StringView{}) };
			if (purposeText.Equals(StringView{ u8"editor" }) || (purposeText.IsEmpty() && commandLine.HasOption(u8"embedded")))
			{
				return 1;
			}
			if (purposeText.Equals(StringView{ u8"game" }) || (purposeText.IsEmpty() && commandLine.HasOption(u8"level")))
			{
				return 2;
			}
			return 0;
		}

		// 接続直後に送る身元。値は起動引数の写し(起動元のエディタが付ける。手動起動なら空)。
		[[nodiscard]] std::vector<std::byte> BuildTargetHelloPayload()
		{
			const CommandLine& commandLine{ CommandLine::Get() };
			const auto option{ [&commandLine](StringView name) -> StringView
				{
					return commandLine.GetOptionValue(name).value_or(StringView{});
				} };
			// プロセスごとの識別子(起動のたびに新しい)。
			static const String instanceId{ Guid::Generate().ToString() };

			ProductBlobBuilder<TargetHelloMsg> builder{};
			builder.Root().runtimeInstanceId = builder.AppendString(AsU8(instanceId.ToView()));
			builder.Root().launchId = builder.AppendString(AsU8(option(u8"launch")));
			builder.Root().purpose = ResolvePurpose();
			builder.Root().instanceName = builder.AppendString(AsU8(option(u8"instance-name")));
			builder.Root().processId = CurrentProcessId();
			builder.Root().projectDir = builder.AppendString(AsU8(option(u8"project")));
			return builder.Finish();
		}
	}

	// 接続の実体(TCP ストリーム・受信/送信スレッド・キュー)。EditorLinkSubsystem の pimpl で、
	// 公開ヘッダへ Net/スレッド系の依存を漏らさないためだけに分かれている(外部 API は subsystem)。
	class EditorLinkImpl final
	{
	public:
		~EditorLinkImpl() { Stop(); }

		bool Start(uint16_t port)
		{
			Stop();

			const TcpResultCode result{ TcpStream::Connect(TcpEndpoint::Loopback(port), _stream) };
			if (result != TcpResultCode::Success)
			{
				ZEN_LOG(LogEditorLink, Warning,
					u8"エディタへ接続できませんでした(port={Port})。エディタ未起動なら正常。", port);
				return false;
			}

			// 最初の 1 通 = 身元(TargetHello)。エディタはこれで「自分が起動した編集ビューポート用か、
			// 操作対象の候補か」を見分ける(Docs/Design/RuntimeTargets.md §5)。
			const std::vector<std::byte> hello{ BuildTargetHelloPayload() };
			if (!SendFrame(_stream, ProductTraits<TargetHelloMsg>::kTypeKey,
				Span<const std::byte>{ hello.data(), hello.size() }))
			{
				ZEN_LOG(LogEditorLink, Warning, u8"エディタへ身元(TargetHello)を送信できませんでした。");
				_stream.Close();
				return false;
			}

			// 接続時にサポート中の CVar/コマンド一覧を1回送る(エディタのコンソール補完用)。
			// static 自己登録は起動時に済んでいるので、この時点で全登録が揃っている。
			const std::vector<std::byte> catalog{ BuildConsoleCatalogPayload() };
			if (!SendFrame(_stream, ProductTraits<ConsoleCatalogMsg>::kTypeKey,
				Span<const std::byte>{ catalog.data(), catalog.size() }))
			{
				ZEN_LOG(LogEditorLink, Warning, u8"エディタへコンソールカタログを送信できませんでした。");
				_stream.Close();
				return false;
			}

			_connected.store(true, std::memory_order::relaxed);
			_stopping.store(false, std::memory_order::relaxed);
			_readThread = std::thread{ [this] { ReadLoop(); } };
			_writeThread = std::thread{ [this] { WriteLoop(); } };
			ZEN_LOG(LogEditorLink, Info, u8"エディタへ接続しました(port={Port})。", port);
			return true;
		}

		void Stop()
		{
			_stopping.store(true, std::memory_order::relaxed);
			_outCondition.notify_all(); // 送信スレッドを起こして終了させる。
			_stream.Close();            // ブロック中の recv/send を解除する。
			if (_readThread.joinable())
			{
				_readThread.join();
			}
			if (_writeThread.joinable())
			{
				_writeThread.join();
			}
			_stream.Close();
			_connected.store(false, std::memory_order::relaxed);

			// 未送信ログを捨てる(次の接続へ古いログを持ち越さない)。
			std::lock_guard lock{ _outMutex };
			_outbound.clear();
		}

		[[nodiscard]] bool IsConnected() const
		{
			return _connected.load(std::memory_order::relaxed);
		}

		[[nodiscard]] bool TryDequeue(EditorRuntimeMessage& outMessage)
		{
			if (EditorRuntimeMessage* front{ _incoming.front() })
			{
				outMessage = std::move(*front);
				_incoming.pop();
				return true;
			}
			return false;
		}

		// ログ1件をエディタへ転送する(Log フレーム)。**任意スレッドから呼べる**(ログは各スレッドが出す)。
		// 実送信は送信スレッドが行い、呼び出し側は待たない。未接続/キュー溢れ時はドロップ(ベストエフォート)。
		void SendLog(uint8_t verbosity, const char8_t* category, const char8_t* message, size_t messageLength)
		{
			if (!_connected.load(std::memory_order::relaxed))
			{
				return; // 未接続はドロップ(ベストエフォート)。
			}

			// LogMsg(宣言 = EditorLinkMessages.h)。
			ProductBlobBuilder<LogMsg> builder{};
			builder.Root().level = verbosity;
			builder.Root().category = builder.AppendString(
				std::u8string_view{ category != nullptr ? category : u8"" });
			builder.Root().message = builder.AppendString(
				std::u8string_view{ message != nullptr ? message : u8"", messageLength });

			EditorRuntimeMessage outgoing{};
			outgoing.typeKey = ProductTraits<LogMsg>::kTypeKey;
			outgoing.payload = builder.Finish();
			Enqueue(std::move(outgoing));
		}

		void SendNotification(uint8_t severity, StringView message, StringView linkLabel, StringView linkPath)
		{
			if (!_connected.load(std::memory_order::relaxed))
			{
				return; // 未接続はドロップ(ベストエフォート)。
			}

			// NotificationMsg(宣言 = EditorLinkMessages.h)。
			ProductBlobBuilder<NotificationMsg> builder{};
			builder.Root().severity = severity;
			builder.Root().message = builder.AppendString(AsU8(message));
			builder.Root().linkLabel = builder.AppendString(AsU8(linkLabel));
			builder.Root().linkPath = builder.AppendString(AsU8(linkPath));

			EditorRuntimeMessage outgoing{};
			outgoing.typeKey = ProductTraits<NotificationMsg>::kTypeKey;
			outgoing.payload = builder.Finish();
			Enqueue(std::move(outgoing));
		}

		void EnqueueOutgoing(const uint32_t typeKey, std::vector<std::byte> payload)
		{
			if (!_connected.load(std::memory_order::relaxed))
			{
				return; // 未接続はドロップ(ベストエフォート)。
			}
			EditorRuntimeMessage outgoing{};
			outgoing.typeKey = typeKey;
			outgoing.payload = std::move(payload);
			Enqueue(std::move(outgoing));
		}


	private:
		// 送信キューへ積む(満杯なら古い順に捨てる)。実送信は WriteLoop。
		// フレーム上限は**両方向**で強制する(Docs/Design/Operations.md §5)。
		void Enqueue(EditorRuntimeMessage&& outgoing)
		{
			if (outgoing.payload.size() > static_cast<size_t>(MaxFrameBytes))
			{
				ZEN_LOG(LogEditorLink, Error, u8"送信フレームが上限超過のため破棄: type=0x{Type:X} size={Size}",
					outgoing.typeKey, static_cast<int64_t>(outgoing.payload.size()));
				return;
			}
			{
				std::lock_guard lock{ _outMutex };
				if (_outbound.size() >= MaxOutboundMessages)
				{
					_outbound.pop_front();
				}
				_outbound.push_back(std::move(outgoing));
			}
			_outCondition.notify_one();
		}

		void ReadLoop()
		{
			std::byte header[8];
			while (!_stopping.load(std::memory_order::relaxed))
			{
				if (!_stream.ReadExactly(Span<std::byte>{ header, sizeof(header) }))
				{
					break; // 切断 / Close。
				}
				const int32_t length{ ReadInt32LE(header) };
				const uint32_t typeKey{ static_cast<uint32_t>(ReadInt32LE(header + 4)) };
				if (length < 0 || length > MaxFrameBytes)
				{
					ZEN_LOG(LogEditorLink, Error, u8"不正な RuntimeChannel frame length: {Length}",
						static_cast<int64_t>(length));
					break;
				}

				std::vector<std::byte> payload(length > 0 ? static_cast<size_t>(length) : 0);
				if (length > 0 && !_stream.ReadExactly(Span<std::byte>{ payload.data(), payload.size() }))
				{
					break;
				}

				EditorRuntimeMessage message{};
				message.typeKey = typeKey;
				message.payload = std::move(payload);
				if (!_incoming.try_push(std::move(message)))
				{
					// レベルスナップショット(数千メッセージのバースト)ではゲームスレッドの消化
					// (フレームに 1 回の drain)より受信が速く、一時的に満杯になる。切断はせず、
					// 空くまで待って背圧を掛ける(受信専用スレッドなのでブロックしてよい。読み取りが
					// 止まれば TCP フロー制御でエディタ側の送信が自然に減速する)。
					// rigtorp::SPSCQueue の try_push は失敗時に引数を消費しない=リトライ安全。
					bool pushed{ false };
					while (!_stopping.load(std::memory_order::relaxed))
					{
						std::this_thread::sleep_for(std::chrono::milliseconds(1));
						if (_incoming.try_push(std::move(message)))
						{
							pushed = true;
							break;
						}
					}
					if (!pushed)
					{
						break; // 停止要求(シャットダウン)。
					}
				}
			}
			_connected.store(false, std::memory_order::relaxed);
		}

		// 送信専用スレッド。任意スレッドが SendLog 等で積んだフレームを1本のストリームへ直列に書き出す
		// (書き込みは単一スレッドに集約し、ゲームスレッドは待たせない)。
		void WriteLoop()
		{
			std::unique_lock lock{ _outMutex };
			while (true)
			{
				_outCondition.wait(lock, [this]
					{ return !_outbound.empty() || _stopping.load(std::memory_order::relaxed); });

				if (_outbound.empty())
				{
					if (_stopping.load(std::memory_order::relaxed))
					{
						break;
					}
					continue;
				}

				EditorRuntimeMessage outgoing{ std::move(_outbound.front()) };
				_outbound.pop_front();
				lock.unlock();

				const bool ok{ SendFrame(_stream, outgoing.typeKey,
					Span<const std::byte>{ outgoing.payload.data(), outgoing.payload.size() }) };
				if (!ok)
				{
					// 送信失敗=切断。以後の SendLog は未接続でドロップし、フィードバックループを断つ。
					_connected.store(false, std::memory_order::relaxed);
					lock.lock();
					break;
				}
				lock.lock();
			}
		}

		TcpStream _stream{};
		std::thread _readThread{};
		std::thread _writeThread{};
		rigtorp::SPSCQueue<EditorRuntimeMessage> _incoming{ IncomingQueueCapacity };
		std::mutex _outMutex{};
		std::condition_variable _outCondition{};
		std::deque<EditorRuntimeMessage> _outbound{};
		std::atomic<bool> _connected{ false };
		std::atomic<bool> _stopping{ false };
	};

	namespace
	{
		// ランタイムのログ1件をエディタへ転送する structured sink。ログを出した各スレッド上で同期に呼ばれるため、
		// ここでは送信キューへ積むだけ(実送信は送信スレッド)。
		void ForwardRuntimeLogToEditor(
			const LogCategoryBase& category,
			const LogLevel level,
			const Utf8StringView message,
			const FormatFieldView* /*fields*/,
			const size_t /*fieldCount*/,
			void* context) noexcept
		{
			EditorLinkImpl* link{ static_cast<EditorLinkImpl*>(context) };
			if (link == nullptr)
			{
				return;
			}
			// 自分自身(EditorLink)のログは転送しない。送信失敗ログ→再転送のフィードバックループを断つ。
			const std::u8string_view name{ category.GetName() != nullptr ? category.GetName() : u8"" };
			if (name == u8"EditorLink")
			{
				return;
			}
			link->SendLog(static_cast<uint8_t>(level), category.GetName(), message.GetData(), message.Len());
		}

		// GPUキャプチャ開始を RHI から受けてエディタへトースト通知する(rhi::SetGpuCaptureNotifier のフック)。
		// severity=1(Success)、リンク文言は保存先パスそのもの(どこに保存されたかが一目で分かる)。
		// クリックすると .wpix が OS 関連付けアプリ(PIX)で開く。
		void ForwardGpuCaptureToEditor(void* context, StringView filePath, uint32_t /*numFrames*/) noexcept
		{
			EditorLinkImpl* link{ static_cast<EditorLinkImpl*>(context) };
			if (link == nullptr)
			{
				return;
			}
			link->SendNotification(1, u8"GPUキャプチャを保存しました", filePath, filePath);
		}

		void ForwardScreenshotToEditor(void* context, StringView filePath, uint32_t /*width*/, uint32_t /*height*/,
			const bool succeeded) noexcept
		{
			EditorLinkImpl* link{ static_cast<EditorLinkImpl*>(context) };
			if (link == nullptr)
			{
				return;
			}
			// severity: 1=Success / 3=Error(NotificationMsg)。リンク(開く)は成功時だけ。
			if (succeeded)
			{
				link->SendNotification(1, u8"スクリーンショットを保存しました", filePath, filePath);
			}
			else
			{
				link->SendNotification(3, u8"スクリーンショットを保存できませんでした", StringView{}, StringView{});
			}
		}
	}

	EditorLinkSubsystem::EditorLinkSubsystem(EditorEngine& editor) noexcept
		: EditorSubsystem{ editor }
	{
	}

	EditorLinkSubsystem::~EditorLinkSubsystem() = default;

	void EditorLinkSubsystem::Initialize([[maybe_unused]] EditorSubsystemCollection& collection)
	{
		_impl = std::make_unique<EditorLinkImpl>();
		// 接続先は起動元のエディタが --editorlink=<port> で指定したときだけ。指定なし(手動起動の
		// スタンドアロン等)は繋がない —— 「たまたま同じポートで待っていたエディタ」へ繋ぐと混線する。
		// --noeditorlink は指定があっても切る明示の口(スタンドアロン検証・計測用)。
		const CommandLine& commandLine{ CommandLine::Get() };
		const std::optional<StringView> linkPort{ commandLine.GetOptionValue(kEditorLinkOption) };
		if (commandLine.HasOption(u8"noeditorlink") || !linkPort.has_value())
		{
			ZEN_LOG(LogEditorLink, Info, u8"エディタへは接続しません(--editorlink 未指定、または --noeditorlink)。");
		}
		else
		{
			uint16_t port{ 0 };
			if (!TryParse(*linkPort, port) || port == 0)
			{
				ZEN_LOG(LogEditorLink, Error, u8"--editorlink の値が不正です: {Value}", *linkPort);
			}
			else
			{
				(void)_impl->Start(port); // 失敗してもランタイムは継続(ベストエフォート)
			}
		}

		// 以降のログをエディタへ転送する(Output Log にランタイムのログが出る)。ファイル出力
		// (FileLogSink = external sink)とは別スロット(structured sink)なので併存する。
		Logger::SetStructuredSink(&ForwardRuntimeLogToEditor, _impl.get());

		// GPUキャプチャ開始をエディタへトースト通知する(gpu.capture 実行時にパス付きで飛ぶ)。
		rhi::SetGpuCaptureNotifier(&ForwardGpuCaptureToEditor, _impl.get());
		// スクリーンショット(TakeScreenShot / F9)の保存完了も同じくトースト通知する。
		UiRenderer::SetScreenshotNotifier(&ForwardScreenshotToEditor, _impl.get());
	}

	void EditorLinkSubsystem::Deinitialize()
	{
		// 実体破棄より先にフックを外す(dangling 参照を残さない)。
		rhi::SetGpuCaptureNotifier(nullptr, nullptr);
		UiRenderer::SetScreenshotNotifier(nullptr, nullptr);
		Logger::SetStructuredSink(nullptr);

		if (_impl != nullptr)
		{
			_impl->Stop();
			_impl.reset();
		}
	}

	bool EditorLinkSubsystem::IsConnected() const noexcept
	{
		return _impl != nullptr && _impl->IsConnected();
	}

	bool EditorLinkSubsystem::ReceivesSceneFromEditor() const noexcept
	{
		return ResolvePurpose() == 1;
	}

	bool EditorLinkSubsystem::TryDequeue(EditorRuntimeMessage& outMessage)
	{
		return _impl != nullptr && _impl->TryDequeue(outMessage);
	}

	void EditorLinkSubsystem::EnqueueOutgoing(const uint32_t typeKey, std::vector<std::byte> payload)
	{
		if (_impl != nullptr)
		{
			_impl->EnqueueOutgoing(typeKey, std::move(payload));
		}
	}
}
