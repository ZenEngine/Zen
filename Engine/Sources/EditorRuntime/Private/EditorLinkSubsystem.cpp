#include <ZnEditorRuntime/EditorLinkSubsystem.h>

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
#include <cstring>
#include <deque>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEditorLink, Info, All);

		// エディタ(C# RuntimeChannel)の listen ポート。ランタイムが connect する。
		constexpr uint16_t kEditorLinkPort{ 51234 };

		// C# RuntimeChannel.MessageType と一致させる。
		constexpr int32_t MessageTypeHello{ static_cast<int32_t>(EditorRuntimeMessageType::Hello) };
		constexpr int32_t MessageTypeLog{ static_cast<int32_t>(EditorRuntimeMessageType::Log) };
		constexpr int32_t MessageTypeConsoleCatalog{ static_cast<int32_t>(EditorRuntimeMessageType::ConsoleCatalog) };
		constexpr int32_t MessageTypeNotification{ static_cast<int32_t>(EditorRuntimeMessageType::Notification) };
		constexpr int32_t MessageTypePickResult{ static_cast<int32_t>(EditorRuntimeMessageType::PickResult) };
		constexpr int32_t MessageTypeTransformChanged{ static_cast<int32_t>(EditorRuntimeMessageType::TransformChanged) };
		constexpr int32_t MessageTypeEditorCommand{ static_cast<int32_t>(EditorRuntimeMessageType::EditorCommand) };
		constexpr int32_t MessageTypeMeshPreviewReady{ static_cast<int32_t>(EditorRuntimeMessageType::MeshPreviewReady) };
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
		[[nodiscard]] bool SendFrame(TcpStream& stream, int32_t type, Span<const std::byte> payload)
		{
			std::byte header[8];
			WriteInt32LE(header, static_cast<int32_t>(payload.size()));
			WriteInt32LE(header + 4, type);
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

		// コンソールカタログ本文を作る。ConsoleRegistry を列挙し、CVar/コマンドを並べる。
		// フレーム: [i32 count] を先頭に、各要素 [u8 kind][u8 type][name][help][value]。
		//   kind: 0=コマンド, 1=CVar / type: CVar は CVarType(0=Int,1=Float,2=Bool,3=String)、コマンドは 0xFF。
		//   value: CVar は現在値文字列、コマンドは空。Hidden な CVar は除外(コンソール UI に出さない規約)。
		[[nodiscard]] std::vector<std::byte> BuildConsoleCatalogPayload()
		{
			const ConsoleRegistry& registry{ ConsoleRegistry::Get() };

			// count は先頭なので、本体を別バッファに積んでから連結する。
			std::vector<std::byte> body{};
			int32_t count{ 0 };

			registry.ForEachCommand([&](const ConsoleCommand& command)
				{
					body.push_back(static_cast<std::byte>(0));    // kind = command
					body.push_back(static_cast<std::byte>(0xFF)); // type = 該当なし
					AppendString(body, AsView(command.GetName()));
					AppendString(body, AsView(command.GetHelp()));
					AppendInt32LE(body, 0); // value(空)
					++count;
				});

			registry.ForEachCVar([&](const ICVar& cvar)
				{
					if (cvar.IsHidden())
					{
						return;
					}
					body.push_back(static_cast<std::byte>(1)); // kind = cvar
					body.push_back(static_cast<std::byte>(cvar.GetType()));
					AppendString(body, AsView(cvar.GetName()));
					AppendString(body, AsView(cvar.GetHelp()));
					const String value{ cvar.GetValueString() };
					AppendString(body, value);
					++count;
				});

			std::vector<std::byte> payload{};
			payload.reserve(sizeof(int32_t) + body.size());
			AppendInt32LE(payload, count);
			payload.insert(payload.end(), body.begin(), body.end());
			return payload;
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

			// ハンドシェイク: ランタイムから Hello を送る(C# 側がエコーで Hello を返す)。
			const char8_t greeting[]{ u8"hello world from runtime" };
			const Span<const std::byte> payload{
				reinterpret_cast<const std::byte*>(greeting), sizeof(greeting) - 1 };
			if (!SendFrame(_stream, MessageTypeHello, payload))
			{
				ZEN_LOG(LogEditorLink, Warning, u8"エディタへ Hello を送信できませんでした。");
				_stream.Close();
				return false;
			}

			// 接続時にサポート中の CVar/コマンド一覧を1回送る(エディタのコンソール補完用)。
			// static 自己登録は起動時に済んでいるので、この時点で全登録が揃っている。
			const std::vector<std::byte> catalog{ BuildConsoleCatalogPayload() };
			if (!SendFrame(_stream, MessageTypeConsoleCatalog,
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

			// Log フレーム本文: [u8 verbosity][i32 catLen][cat utf8][i32 msgLen][msg utf8](C# 側 Dispatch と一致)。
			const std::u8string_view cat{ category != nullptr ? category : u8"" };
			const size_t catLen{ cat.size() };
			std::vector<std::byte> payload(1 + 4 + catLen + 4 + messageLength);
			size_t at{ 0 };
			payload[at++] = static_cast<std::byte>(verbosity);
			WriteInt32LE(payload.data() + at, static_cast<int32_t>(catLen)); at += 4;
			std::memcpy(payload.data() + at, cat.data(), catLen); at += catLen;
			WriteInt32LE(payload.data() + at, static_cast<int32_t>(messageLength)); at += 4;
			if (messageLength > 0)
			{
				std::memcpy(payload.data() + at, message, messageLength);
			}

			EditorRuntimeMessage outgoing{};
			outgoing.type = MessageTypeLog;
			outgoing.payload = std::move(payload);
			Enqueue(std::move(outgoing));
		}

		void SendNotification(uint8_t severity, StringView message, StringView linkLabel, StringView linkPath)
		{
			if (!_connected.load(std::memory_order::relaxed))
			{
				return; // 未接続はドロップ(ベストエフォート)。
			}

			// Notification フレーム本文: [u8 severity][message][linkLabel][linkPath]
			// (文字列は [i32 len][utf8]。C# 側 TryDecodeNotification と一致)。
			std::vector<std::byte> payload{};
			payload.push_back(static_cast<std::byte>(severity));
			AppendString(payload, message);
			AppendString(payload, linkLabel);
			AppendString(payload, linkPath);

			EditorRuntimeMessage outgoing{};
			outgoing.type = MessageTypeNotification;
			outgoing.payload = std::move(payload);
			Enqueue(std::move(outgoing));
		}

		void SendPickResult(uint64_t entityId, uint8_t modifiers)
		{
			if (!_connected.load(std::memory_order::relaxed))
			{
				return; // 未接続はドロップ(ベストエフォート)。
			}

			// PickResult フレーム本文: [u64 entityId][u8 modifiers](C# 側 TryDecodePickResult と一致)。
			std::vector<std::byte> payload{};
			AppendInt32LE(payload, static_cast<int32_t>(entityId & 0xFFFFFFFFull));         // 下位 32bit
			AppendInt32LE(payload, static_cast<int32_t>((entityId >> 32) & 0xFFFFFFFFull)); // 上位 32bit(LE 合成で u64)
			payload.push_back(static_cast<std::byte>(modifiers));

			EditorRuntimeMessage outgoing{};
			outgoing.type = MessageTypePickResult;
			outgoing.payload = std::move(payload);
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

			// TransformChanged フレーム本文(C# 側 TryDecodeTransformChanged と一致):
			//   [u64 entityId(エディタ採番)][u8 phase][f32 tx,ty,tz][f32 qx,qy,qz,qw][f32 sx,sy,sz]
			// 値は **ローカル TRS**(エディタが持つのは local)。
			std::vector<std::byte> payload{};
			AppendUInt64LE(payload, entityId);
			payload.push_back(static_cast<std::byte>(phase));
			AppendFloatLE(payload, translation.GetX());
			AppendFloatLE(payload, translation.GetY());
			AppendFloatLE(payload, translation.GetZ());
			AppendFloatLE(payload, rotation.GetX());
			AppendFloatLE(payload, rotation.GetY());
			AppendFloatLE(payload, rotation.GetZ());
			AppendFloatLE(payload, rotation.GetW());
			AppendFloatLE(payload, scale.GetX());
			AppendFloatLE(payload, scale.GetY());
			AppendFloatLE(payload, scale.GetZ());

			EditorRuntimeMessage outgoing{};
			outgoing.type = MessageTypeTransformChanged;
			outgoing.payload = std::move(payload);
			Enqueue(std::move(outgoing));
		}

		void SendMeshPreviewReady(uint64_t sessionId, uint64_t hwnd)
		{
			if (!_connected.load(std::memory_order::relaxed))
			{
				return; // 未接続はドロップ(ベストエフォート)。
			}

			// MeshPreviewReady フレーム本文: [u64 sessionId][u64 hwnd](C# 側 TryDecodeMeshPreviewReady と一致)。
			std::vector<std::byte> payload{};
			AppendUInt64LE(payload, sessionId);
			AppendUInt64LE(payload, hwnd);

			EditorRuntimeMessage outgoing{};
			outgoing.type = MessageTypeMeshPreviewReady;
			outgoing.payload = std::move(payload);
			Enqueue(std::move(outgoing));
		}

		void SendEditorCommand(StringView commandId)
		{
			if (!_connected.load(std::memory_order::relaxed) || commandId.Len() == 0)
			{
				return; // 未接続はドロップ(ベストエフォート)。
			}

			// EditorCommand フレーム本文: UTF-8 のコマンド id そのまま(ConsoleCommand と同じ素のUTF-8規約。
			// C# 側 RuntimeChannel.MessageType.EditorCommand の decode と一致)。
			std::vector<std::byte> payload{};
			payload.resize(commandId.Len());
			std::memcpy(payload.data(), commandId.GetData(), commandId.Len());

			EditorRuntimeMessage outgoing{};
			outgoing.type = MessageTypeEditorCommand;
			outgoing.payload = std::move(payload);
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
				const int32_t type{ ReadInt32LE(header + 4) };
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

				if (type == MessageTypeHello)
				{
					const StringView text{
						reinterpret_cast<const char8_t*>(payload.data()), payload.size() };
					ZEN_LOG(LogEditorLink, Info, u8"エディタから Hello: {Text}", text);
					continue;
				}

				EditorRuntimeMessage message{};
				message.type = type;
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

				const bool ok{ SendFrame(_stream, outgoing.type,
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
