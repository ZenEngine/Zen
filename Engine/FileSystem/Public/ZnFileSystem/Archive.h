#pragma once
#include <cstdint>
#include <span>

namespace zen
{
	class Archive
	{
	public:
		virtual void Serialize([[maybe_unused]] std::span<std::byte> bytes)
		{
		}

		friend Archive& operator<< (Archive& ar, uint32_t& value)
		{
			ar.Serialize(std::span(reinterpret_cast<std::byte*>(&value), sizeof(value)));
			return ar;
		}

		friend Archive& operator<< (Archive& ar, int32_t& value)
		{
			ar.Serialize(std::span(reinterpret_cast<std::byte*>(&value), sizeof(value)));
			return ar;
		}

		friend Archive& operator<< (Archive& ar, float& value)
		{
			ar.Serialize(std::span(reinterpret_cast<std::byte*>(&value), sizeof(value)));
			return ar;
		}
	};
}