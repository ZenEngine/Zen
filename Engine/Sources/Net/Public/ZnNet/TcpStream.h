#pragma once

#include <ZnCore/Containers/Span.h>
#include <ZnNet/NetApi.h>
#include <ZnNet/NetTypes.h>

#include <cstddef>
#include <cstdint>

namespace zen
{
	class TcpListener;

	class ZNNET_API TcpStream final
	{
	public:
		TcpStream() noexcept = default;
		~TcpStream();

		TcpStream(TcpStream&& other) noexcept;
		TcpStream& operator=(TcpStream&& other) noexcept;

		TcpStream(const TcpStream&) = delete;
		TcpStream& operator=(const TcpStream&) = delete;

		[[nodiscard]] bool IsValid() const noexcept;
		void Close() noexcept;

		[[nodiscard]] bool ReadExactly(Span<std::byte> buffer);
		[[nodiscard]] bool WriteExactly(Span<const std::byte> buffer);

		[[nodiscard]] TcpEndpoint GetLocalEndpoint() const noexcept;

		[[nodiscard]] static TcpResultCode Connect(const TcpEndpoint& endpoint, TcpStream& outStream);

	private:
		friend class TcpListener;

		static constexpr uintptr_t InvalidHandle{ ~uintptr_t{ 0 } };

		explicit TcpStream(uintptr_t nativeHandle) noexcept;

		uintptr_t _nativeHandle{ InvalidHandle };
	};
}
