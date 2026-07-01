#include <ZnEngine/Commandlet/Commandlet.h>

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnNet/TcpListener.h>

#include "SceneSync/SceneSyncEcsApplier.h"
#include "SceneSync/SceneSyncProtocol.h"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// シーン同期の「Runtime 側」TCP サーバ(自前プロトコル)。Editor(C# SceneSyncService / TcpSceneSyncBridge)から
//   フレーム = [int32 LE length][payload] / payload = [byte type][stamp 25B][fields]
// を受け、SceneSyncReplica へ適用する。wire 仕様は C# SceneSyncCodec と一致(全 little-endian)。
//   Zen-Entry --run=SceneSyncServer [--port <n>]   (既定 7777)
namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSceneSync, Display, All);

		uint16_t ResolvePort(const CommandLine& args)
		{
			uint16_t port{ 7777 };
			if (const std::optional<StringView> value{ args.GetOptionValue(u8"port") })
			{
				const char* data{ reinterpret_cast<const char*>(value->GetData()) };
				int parsed{ 0 };
				const std::from_chars_result result{ std::from_chars(data, data + value->Len(), parsed) };
				if (result.ec == std::errc{} && parsed > 0 && parsed <= 65535)
				{
					port = static_cast<uint16_t>(parsed);
				}
			}
			return port;
		}

		class SceneSyncServerCommandlet final : public Commandlet
		{
			ZEN_REFLECT_BODY();
		public:
			[[nodiscard]] const char8_t* Description() const override
			{
				return u8"シーン同期の Runtime 側 TCP サーバ (--port <n>, 既定 7777)";
			}

			[[nodiscard]] int Run(const CommandLine& args) override
			{
				const uint16_t port{ ResolvePort(args) };

				TcpListener listener{};
				if (TcpListener::Bind(TcpEndpoint::Loopback(port), listener) != TcpResultCode::Success)
				{
					ZEN_LOG(LogSceneSync, Error, u8"ポート {Port} で listen 開始に失敗しました", static_cast<int64_t>(port));
					return 1;
				}
				const uint16_t actualPort{ listener.GetLocalEndpoint().port };
				ZEN_LOG(LogSceneSync, Display, u8"SceneSync server: 127.0.0.1:{Port} で待受開始", static_cast<int64_t>(actualPort));

				TcpStream stream{};
				if (listener.Accept(stream) != TcpResultCode::Success)
				{
					ZEN_LOG(LogSceneSync, Error, u8"接続の受理に失敗しました");
					return 1;
				}
				ZEN_LOG(LogSceneSync, Display, u8"editor が接続しました");

				// 受信したシーン同期を実 ECS(EntityWorld)へ適用する。
				EntityWorld world{};
				scenesync::SceneSyncEcsApplier applier{ world };
				std::byte lengthBuffer[4];
				std::vector<std::byte> payload;

				while (true)
				{
					if (!stream.ReadExactly(Span<std::byte>{ lengthBuffer, sizeof(lengthBuffer) }))
					{
						break; // 相手が切断
					}
					scenesync::Reader lengthReader{ lengthBuffer, lengthBuffer + sizeof(lengthBuffer) };
					const int32_t length{ lengthReader.I32() };
					if (length <= 0 || length > (16 * 1024 * 1024))
					{
						ZEN_LOG(LogSceneSync, Error, u8"不正なフレーム長 {Length}", static_cast<int64_t>(length));
						break;
					}
					payload.resize(static_cast<size_t>(length));
					if (!stream.ReadExactly(Span<std::byte>{ payload.data(), payload.size() }))
					{
						break;
					}
					scenesync::ApplyMessage(payload.data(), payload.size(), applier);
				}

				ZEN_LOG(LogSceneSync, Display, u8"editor 切断。ECS entities = {Count}",
					static_cast<int64_t>(applier.Count()));
				return 0;
			}
		};

		ZEN_BEGIN_REFLECT(SceneSyncServerCommandlet)
			ZEN_REFLECT_SUPER(Commandlet)
		ZEN_END_REFLECT(SceneSyncServerCommandlet)
	}
}
