#pragma once
#include <cstdint>
#include <span>

namespace zen
{
	template <typename T>
	concept InputStream = requires(T s, std::span<std::byte> buffer)
	{
		{ s.ReadSome(buffer) } -> std::same_as<void>;
	};

	template <typename T>
	concept OutputStream = requires(T s, std::span<const std::byte> buffer)
	{
		{ s.WriteSome(buffer) } -> std::same_as<void>;
	};

	template <typename T>
	concept InputOutputStream = InputStream<T> && OutputStream<T>;


	template<InputOutputStream Stream>
	class LinkerLoad
	{
	public:

	protected:
		void CreateLoader()
		{

		}
		Stream _stream;
	};
}