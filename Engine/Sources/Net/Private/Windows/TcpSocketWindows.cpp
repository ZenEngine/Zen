#include <ZnNet/NetTypes.h>
#include <ZnNet/TcpStream.h>
#include <ZnCore/Containers/Span.h>
#include <ZnNet/TcpListener.h>

#include <cstdint>
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cstddef>
#include <limits>

namespace zen
{
	namespace
	{
		class WinsockRuntime final
		{
		public:
			WinsockRuntime()
			{
				WSADATA data{};
				_initialized = ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
			}

			~WinsockRuntime()
			{
				if (_initialized)
				{
					::WSACleanup();
				}
			}

			[[nodiscard]] bool IsInitialized() const noexcept
			{
				return _initialized;
			}

		private:
			bool _initialized{ false };
		};

		[[nodiscard]] bool EnsureWinsock() noexcept
		{
			static WinsockRuntime runtime{};
			return runtime.IsInitialized();
		}

		[[nodiscard]] SOCKET ToSocket(uintptr_t handle) noexcept
		{
			return static_cast<SOCKET>(handle);
		}

		[[nodiscard]] uintptr_t FromSocket(SOCKET socket) noexcept
		{
			return static_cast<uintptr_t>(socket);
		}

		[[nodiscard]] sockaddr_in ToSockaddr(const TcpEndpoint& endpoint) noexcept
		{
			sockaddr_in address{};
			address.sin_family = AF_INET;
			address.sin_port = ::htons(endpoint.port);
			address.sin_addr.s_addr = ::htonl(endpoint.addressV4);
			return address;
		}

		[[nodiscard]] TcpEndpoint FromSockaddr(const sockaddr_in& address) noexcept
		{
			return TcpEndpoint{
				.addressV4 = ::ntohl(address.sin_addr.s_addr),
				.port = ::ntohs(address.sin_port),
			};
		}

		[[nodiscard]] TcpEndpoint GetLocalEndpoint(SOCKET socket) noexcept
		{
			sockaddr_in address{};
			int addressLength{ sizeof(address) };
			if (::getsockname(socket, reinterpret_cast<sockaddr*>(&address), &addressLength) != 0)
			{
				return {};
			}
			return FromSockaddr(address);
		}
	}

	TcpStream::TcpStream(uintptr_t nativeHandle) noexcept
		: _nativeHandle{ nativeHandle }
	{
	}

	TcpStream::~TcpStream()
	{
		Close();
	}

	TcpStream::TcpStream(TcpStream&& other) noexcept
		: _nativeHandle{ other._nativeHandle }
	{
		other._nativeHandle = InvalidHandle;
	}

	TcpStream& TcpStream::operator=(TcpStream&& other) noexcept
	{
		if (this != &other)
		{
			Close();
			_nativeHandle = other._nativeHandle;
			other._nativeHandle = InvalidHandle;
		}
		return *this;
	}

	bool TcpStream::IsValid() const noexcept
	{
		return _nativeHandle != InvalidHandle;
	}

	void TcpStream::Close() noexcept
	{
		if (IsValid())
		{
			::closesocket(ToSocket(_nativeHandle));
			_nativeHandle = InvalidHandle;
		}
	}

	bool TcpStream::ReadExactly(Span<std::byte> buffer)
	{
		if (!IsValid())
		{
			return false;
		}

		size_t totalRead{ 0 };
		while (totalRead < buffer.size())
		{
			const size_t remaining{ buffer.size() - totalRead };
			const int bytesToRead{ static_cast<int>((std::min)(remaining, static_cast<size_t>((std::numeric_limits<int>::max)()))) };
			const int read{ ::recv(ToSocket(_nativeHandle), reinterpret_cast<char*>(buffer.data() + totalRead), bytesToRead, 0) };
			if (read <= 0)
			{
				return false;
			}
			totalRead += static_cast<size_t>(read);
		}
		return true;
	}

	bool TcpStream::WriteExactly(Span<const std::byte> buffer)
	{
		if (!IsValid())
		{
			return false;
		}

		size_t totalWritten{ 0 };
		while (totalWritten < buffer.size())
		{
			const size_t remaining{ buffer.size() - totalWritten };
			const int bytesToWrite{ static_cast<int>((std::min)(remaining, static_cast<size_t>((std::numeric_limits<int>::max)()))) };
			const int written{ ::send(ToSocket(_nativeHandle), reinterpret_cast<const char*>(buffer.data() + totalWritten), bytesToWrite, 0) };
			if (written <= 0)
			{
				return false;
			}
			totalWritten += static_cast<size_t>(written);
		}
		return true;
	}

	TcpEndpoint TcpStream::GetLocalEndpoint() const noexcept
	{
		if (!IsValid())
		{
			return {};
		}
		return zen::GetLocalEndpoint(ToSocket(_nativeHandle));
	}

	TcpResultCode TcpStream::Connect(const TcpEndpoint& endpoint, TcpStream& outStream)
	{
		outStream.Close();
		if (!EnsureWinsock())
		{
			return TcpResultCode::NotInitialized;
		}

		const SOCKET socket{ ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP) };
		if (socket == INVALID_SOCKET)
		{
			return TcpResultCode::CreateSocketFailed;
		}

		const sockaddr_in address{ ToSockaddr(endpoint) };
		if (::connect(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0)
		{
			::closesocket(socket);
			return TcpResultCode::ConnectFailed;
		}

		outStream = TcpStream{ FromSocket(socket) };
		return TcpResultCode::Success;
	}

	TcpListener::TcpListener(uintptr_t nativeHandle) noexcept
		: _nativeHandle{ nativeHandle }
	{
	}

	TcpListener::~TcpListener()
	{
		Close();
	}

	TcpListener::TcpListener(TcpListener&& other) noexcept
		: _nativeHandle{ other._nativeHandle }
	{
		other._nativeHandle = InvalidHandle;
	}

	TcpListener& TcpListener::operator=(TcpListener&& other) noexcept
	{
		if (this != &other)
		{
			Close();
			_nativeHandle = other._nativeHandle;
			other._nativeHandle = InvalidHandle;
		}
		return *this;
	}

	bool TcpListener::IsValid() const noexcept
	{
		return _nativeHandle != InvalidHandle;
	}

	void TcpListener::Close() noexcept
	{
		if (IsValid())
		{
			::closesocket(ToSocket(_nativeHandle));
			_nativeHandle = InvalidHandle;
		}
	}

	TcpEndpoint TcpListener::GetLocalEndpoint() const noexcept
	{
		if (!IsValid())
		{
			return {};
		}
		return zen::GetLocalEndpoint(ToSocket(_nativeHandle));
	}

	TcpResultCode TcpListener::Accept(TcpStream& outStream)
	{
		outStream.Close();
		if (!IsValid())
		{
			return TcpResultCode::AcceptFailed;
		}

		const SOCKET socket{ ::accept(ToSocket(_nativeHandle), nullptr, nullptr) };
		if (socket == INVALID_SOCKET)
		{
			return TcpResultCode::AcceptFailed;
		}

		outStream = TcpStream{ FromSocket(socket) };
		return TcpResultCode::Success;
	}

	TcpResultCode TcpListener::Bind(const TcpEndpoint& endpoint, TcpListener& outListener, int backlog)
	{
		outListener.Close();
		if (!EnsureWinsock())
		{
			return TcpResultCode::NotInitialized;
		}

		const SOCKET socket{ ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP) };
		if (socket == INVALID_SOCKET)
		{
			return TcpResultCode::CreateSocketFailed;
		}

		const sockaddr_in address{ ToSockaddr(endpoint) };
		if (::bind(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0)
		{
			::closesocket(socket);
			return TcpResultCode::BindFailed;
		}

		if (::listen(socket, backlog) != 0)
		{
			::closesocket(socket);
			return TcpResultCode::ListenFailed;
		}

		outListener = TcpListener{ FromSocket(socket) };
		return TcpResultCode::Success;
	}
}
