#include <ZnEditorRuntime/EditorLink.h>

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Strings/String.h>
#include <ZnNet/TcpStream.h>

#include <atomic>
#include <cstddef>
#include <cstring>
#include <thread>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEditorLink, Log, All);

		// C# RuntimeChannel.MessageType と一致させる。
		constexpr int32_t MessageTypeHello{ 1 };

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

		class EditorLinkImpl final : public IEditorLink
		{
		public:
			~EditorLinkImpl() override { Stop(); }

			bool Start(uint16_t port) override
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

				_connected.store(true, std::memory_order::relaxed);
				_stopping.store(false, std::memory_order::relaxed);
				_readThread = std::thread{ [this] { ReadLoop(); } };
				ZEN_LOG(LogEditorLink, Display, u8"エディタへ接続しました(port={Port})。", port);
				return true;
			}

			void Stop() override
			{
				_stopping.store(true, std::memory_order::relaxed);
				_stream.Close(); // ブロック中の recv を解除する。
				if (_readThread.joinable())
				{
					_readThread.join();
				}
				_connected.store(false, std::memory_order::relaxed);
			}

			[[nodiscard]] bool IsConnected() const override
			{
				return _connected.load(std::memory_order::relaxed);
			}

		private:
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

					std::vector<std::byte> payload(length > 0 ? static_cast<size_t>(length) : 0);
					if (length > 0 && !_stream.ReadExactly(Span<std::byte>{ payload.data(), payload.size() }))
					{
						break;
					}

					if (type == MessageTypeHello)
					{
						const StringView text{
							reinterpret_cast<const char8_t*>(payload.data()), payload.size() };
						ZEN_LOG(LogEditorLink, Display, u8"エディタから Hello: {Text}", text);
					}
				}
				_connected.store(false, std::memory_order::relaxed);
			}

			TcpStream _stream{};
			std::thread _readThread{};
			std::atomic<bool> _connected{ false };
			std::atomic<bool> _stopping{ false };
		};
	}

	std::unique_ptr<IEditorLink> CreateEditorLink()
	{
		return std::make_unique<EditorLinkImpl>();
	}
}
