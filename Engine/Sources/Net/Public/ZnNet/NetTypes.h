#pragma once

#include <cstdint>

namespace zen
{
	enum class TcpResultCode : uint8_t
	{
		Success,
		NotInitialized,
		InvalidAddress,
		CreateSocketFailed,
		BindFailed,
		ListenFailed,
		AcceptFailed,
		ConnectFailed,
		QueryEndpointFailed,
		ReadFailed,
		WriteFailed,
		Closed,
	};

	struct TcpEndpoint final
	{
		uint32_t addressV4{ 0x7F000001u };
		uint16_t port{ 0 };

		[[nodiscard]] static constexpr TcpEndpoint Loopback(uint16_t port) noexcept
		{
			return TcpEndpoint{ .addressV4 = 0x7F000001u, .port = port };
		}
	};
}
