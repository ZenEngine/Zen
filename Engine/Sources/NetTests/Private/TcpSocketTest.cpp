#include <ZnNet/NetTypes.h>
#include <ZnNet/TcpStream.h>
#include <ZnNet/TcpListener.h>

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <thread>

namespace
{
	template<size_t N>
	std::array<std::byte, N - 1> ToBytes(const char (&text)[N])
	{
		std::array<std::byte, N - 1> bytes{};
		for (size_t i{ 0 }; i < N - 1; ++i)
		{
			bytes[i] = static_cast<std::byte>(text[i]);
		}
		return bytes;
	}
}

TEST(TcpSocketTest, LoopbackRoundTrip)
{
	zen::TcpListener listener{};
	ASSERT_EQ(
		zen::TcpListener::Bind(zen::TcpEndpoint::Loopback(0), listener),
		zen::TcpResultCode::Success);
	ASSERT_TRUE(listener.IsValid());

	const zen::TcpEndpoint endpoint{ listener.GetLocalEndpoint() };
	ASSERT_NE(endpoint.port, 0u);

	std::array<std::byte, 4> receivedByServer{};
	std::array<std::byte, 4> receivedByClient{};
	bool serverAccepted{ false };
	bool serverRead{ false };
	bool serverWrote{ false };

	std::thread serverThread{ [&]
	{
		zen::TcpStream serverStream{};
		serverAccepted = listener.Accept(serverStream) == zen::TcpResultCode::Success;
		if (!serverAccepted)
		{
			return;
		}

		serverRead = serverStream.ReadExactly(receivedByServer);
		if (!serverRead)
		{
			return;
		}

		const auto pong{ ToBytes("pong") };
		serverWrote = serverStream.WriteExactly(pong);
	} };

	zen::TcpStream clientStream{};
	ASSERT_EQ(zen::TcpStream::Connect(endpoint, clientStream), zen::TcpResultCode::Success);

	const auto ping{ ToBytes("ping") };
	ASSERT_TRUE(clientStream.WriteExactly(ping));
	ASSERT_TRUE(clientStream.ReadExactly(receivedByClient));

	serverThread.join();

	EXPECT_TRUE(serverAccepted);
	EXPECT_TRUE(serverRead);
	EXPECT_TRUE(serverWrote);
	EXPECT_EQ(receivedByServer, ToBytes("ping"));
	EXPECT_EQ(receivedByClient, ToBytes("pong"));
}
