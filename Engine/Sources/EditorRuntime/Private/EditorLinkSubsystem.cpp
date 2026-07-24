#include <ZnAsset/ProductBlob.h>
#include <ZnNet/NetTypes.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Containers/StringView.h>
#include <ZnCore/Strings/Format.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorLinkMessages.h>              // 型付き IPC ペイロード宣言(単一真実)
#include <ZnEditorRuntime/EditorRuntime.products.generated.h> // ProductTraits(バージョンハッシュ)

#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/BoundedSpscQueue.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Strings/String.h>
#include <ZnNet/TcpStream.h>
#include <ZnRhi/GpuCapture.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEditorLink, Info, All);

		// エディタ(C# RuntimeChannel)の listen ポート。ランタイムが connect する。
		constexpr uint16_t kEditorLinkPort{ 51234 };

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

			// ハンドシェイクは TCP 接続そのもの(旧 Hello メッセージは削除)。最初の送信=カタログが
			// 送信路の生存確認を兼ねる。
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

		void SendPickResult(uint64_t entityId, uint8_t modifiers)
		{
			if (!_connected.load(std::memory_order::relaxed))
			{
				return; // 未接続はドロップ(ベストエフォート)。
			}

			// PickResultMsg(宣言 = EditorLinkMessages.h)。
			ProductBlobBuilder<PickResultMsg> builder{};
			builder.Root().entityId = entityId;
			builder.Root().modifiers = modifiers;

			EditorRuntimeMessage outgoing{};
			outgoing.typeKey = ProductTraits<PickResultMsg>::kTypeKey;
			outgoing.payload = builder.Finish();
			Enqueue(std::move(outgoing));
		}

		void SendTransformChanged(
			uint64_t entityId,
			GizmoTransformPhase phase,
			const Vector3f& translation,
			const Quaternion& rotation,
			const Vector3f& scale)
		{
			if (!_connected.load(std::memory_order::relaxed))
			{
				return; // 未接続はドロップ(ベストエフォート)。
			}

			// TransformChangedMsg(宣言 = EditorLinkMessages.h)。値は **ローカル TRS**。
			ProductBlobBuilder<TransformChangedMsg> builder{};
			TransformChangedMsg& root{ builder.Root() };
			root.entityId = entityId;
			root.phase = static_cast<uint8_t>(phase);
			root.tx = translation.GetX();
			root.ty = translation.GetY();
			root.tz = translation.GetZ();
			root.qx = rotation.GetX();
			root.qy = rotation.GetY();
			root.qz = rotation.GetZ();
			root.qw = rotation.GetW();
			root.sx = scale.GetX();
			root.sy = scale.GetY();
			root.sz = scale.GetZ();

			EditorRuntimeMessage outgoing{};
			outgoing.typeKey = ProductTraits<TransformChangedMsg>::kTypeKey;
			outgoing.payload = builder.Finish();
			Enqueue(std::move(outgoing));
		}

		void SendMeshPreviewReady(uint64_t sessionId, uint64_t hwnd)
		{
			if (!_connected.load(std::memory_order::relaxed))
			{
				return; // 未接続はドロップ(ベストエフォート)。
			}

			// MeshPreviewReadyMsg(宣言 = EditorLinkMessages.h)。
			ProductBlobBuilder<MeshPreviewReadyMsg> builder{};
			builder.Root().sessionId = sessionId;
			builder.Root().hwnd = hwnd;

			EditorRuntimeMessage outgoing{};
			outgoing.typeKey = ProductTraits<MeshPreviewReadyMsg>::kTypeKey;
			outgoing.payload = builder.Finish();
			Enqueue(std::move(outgoing));
		}

		void SendEditorCommand(StringView commandId)
		{
			if (!_connected.load(std::memory_order::relaxed) || commandId.Len() == 0)
			{
				return; // 未接続はドロップ(ベストエフォート)。
			}

			// EditorCommandMsg(宣言 = EditorLinkMessages.h)。
			ProductBlobBuilder<EditorCommandMsg> builder{};
			builder.Root().commandId = builder.AppendString(AsU8(commandId));

			EditorRuntimeMessage outgoing{};
			outgoing.typeKey = ProductTraits<EditorCommandMsg>::kTypeKey;
			outgoing.payload = builder.Finish();
			Enqueue(std::move(outgoing));
		}

	private:
		// 送信キューへ積む(満杯なら古い順に捨てる)。実送信は WriteLoop。
		void Enqueue(EditorRuntimeMessage&& outgoing)
		{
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
	}

	EditorLinkSubsystem::EditorLinkSubsystem(EditorEngine& editor) noexcept
		: EditorSubsystem{ editor }
	{
	}

	EditorLinkSubsystem::~EditorLinkSubsystem() = default;

	void EditorLinkSubsystem::Initialize([[maybe_unused]] EditorSubsystemCollection& collection)
	{
		_impl = std::make_unique<EditorLinkImpl>();
		(void)_impl->Start(kEditorLinkPort); // 失敗してもランタイムは継続(ベストエフォート)

		// 以降のログをエディタへ転送する(Output Log にランタイムのログが出る)。ファイル出力
		// (FileLogSink = external sink)とは別スロット(structured sink)なので併存する。
		Logger::SetStructuredSink(&ForwardRuntimeLogToEditor, _impl.get());

		// GPUキャプチャ開始をエディタへトースト通知する(gpu.capture 実行時にパス付きで飛ぶ)。
		rhi::SetGpuCaptureNotifier(&ForwardGpuCaptureToEditor, _impl.get());
	}

	void EditorLinkSubsystem::Deinitialize()
	{
		// 実体破棄より先にフックを外す(dangling 参照を残さない)。
		rhi::SetGpuCaptureNotifier(nullptr, nullptr);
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

	bool EditorLinkSubsystem::TryDequeue(EditorRuntimeMessage& outMessage)
	{
		return _impl != nullptr && _impl->TryDequeue(outMessage);
	}

	void EditorLinkSubsystem::SendNotification(uint8_t severity, StringView message, StringView linkLabel, StringView linkPath)
	{
		if (_impl != nullptr)
		{
			_impl->SendNotification(severity, message, linkLabel, linkPath);
		}
	}

	void EditorLinkSubsystem::SendPickResult(uint64_t entityId, uint8_t modifiers)
	{
		if (_impl != nullptr)
		{
			_impl->SendPickResult(entityId, modifiers);
		}
	}

	void EditorLinkSubsystem::SendMeshPreviewReady(const uint64_t sessionId, const uint64_t hwnd)
	{
		if (_impl != nullptr)
		{
			_impl->SendMeshPreviewReady(sessionId, hwnd);
		}
	}

	void EditorLinkSubsystem::SendTransformChanged(
		const uint64_t entityId,
		const GizmoTransformPhase phase,
		const Vector3f& translation,
		const Quaternion& rotation,
		const Vector3f& scale)
	{
		if (_impl != nullptr)
		{
			_impl->SendTransformChanged(entityId, phase, translation, rotation, scale);
		}
	}

	void EditorLinkSubsystem::SendEditorCommand(StringView commandId)
	{
		if (_impl != nullptr)
		{
			_impl->SendEditorCommand(commandId);
		}
	}
}
