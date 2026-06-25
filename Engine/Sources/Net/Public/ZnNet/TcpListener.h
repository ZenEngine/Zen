#pragma once

#include <ZnNet/NetApi.h>
#include <ZnNet/NetTypes.h>
#include <ZnNet/TcpStream.h>

#include <cstdint>

namespace zen
{
	class ZNNET_API TcpListener final
	{
	public:
		TcpListener() noexcept = default;
		~TcpListener();

		TcpListener(TcpListener&& other) noexcept;
		TcpListener& operator=(TcpListener&& other) noexcept;

		TcpListener(const TcpListener&) = delete;
		TcpListener& operator=(const TcpListener&) = delete;

		[[nodiscard]] bool IsValid() const noexcept;
		void Close() noexcept;

		[[nodiscard]] TcpEndpoint GetLocalEndpoint() const noexcept;

		[[nodiscard]] TcpResultCode Accept(TcpStream& outStream);

		[[nodiscard]] static TcpResultCode Bind(
			const TcpEndpoint& endpoint,
			TcpListener& outListener,
			int backlog = 16);

	private:
		static constexpr uintptr_t InvalidHandle{ ~uintptr_t{ 0 } };

		explicit TcpListener(uintptr_t nativeHandle) noexcept;

		uintptr_t _nativeHandle{ InvalidHandle };
	};
}
