#pragma once
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Strings/String.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

// 目録('ZNWP')の読み書きの小さな道具(リトルエンディアン・境界検査つき)。
namespace zen::wp
{
	class ByteWriter final
	{
	public:
		void U8(const uint8_t value) { Raw(&value, sizeof(value)); }
		void U32(const uint32_t value) { Raw(&value, sizeof(value)); }
		void I32(const int32_t value) { Raw(&value, sizeof(value)); }
		void U64(const uint64_t value) { Raw(&value, sizeof(value)); }
		void F32(const float value) { Raw(&value, sizeof(value)); }
		void Vec3(const Vector3f& value)
		{
			F32(value.GetX());
			F32(value.GetY());
			F32(value.GetZ());
		}
		void Str(const String& value)
		{
			U32(static_cast<uint32_t>(value.Len()));
			Raw(value.GetData(), value.Len());
		}
		void Bytes(const Span<const std::byte> value)
		{
			U32(static_cast<uint32_t>(value.size()));
			Raw(value.data(), value.size());
		}
		[[nodiscard]] std::vector<std::byte> Take() { return std::move(_bytes); }

	private:
		void Raw(const void* data, const size_t size)
		{
			if (size == 0)
			{
				return;
			}
			const size_t offset{ _bytes.size() };
			_bytes.resize(offset + size);
			std::memcpy(_bytes.data() + offset, data, size);
		}
		std::vector<std::byte> _bytes{};
	};

	class ByteReader final
	{
	public:
		explicit ByteReader(const Span<const std::byte> bytes) noexcept : _bytes{ bytes } {}

		[[nodiscard]] bool U8(uint8_t& value) { return Raw(&value, sizeof(value)); }
		[[nodiscard]] bool U32(uint32_t& value) { return Raw(&value, sizeof(value)); }
		[[nodiscard]] bool I32(int32_t& value) { return Raw(&value, sizeof(value)); }
		[[nodiscard]] bool U64(uint64_t& value) { return Raw(&value, sizeof(value)); }
		[[nodiscard]] bool F32(float& value) { return Raw(&value, sizeof(value)); }
		[[nodiscard]] bool Vec3(Vector3f& value)
		{
			float x{ 0.0f };
			float y{ 0.0f };
			float z{ 0.0f };
			if (!F32(x) || !F32(y) || !F32(z))
			{
				return false;
			}
			value = Vector3f{ x, y, z };
			return true;
		}
		[[nodiscard]] bool Str(String& value)
		{
			uint32_t length{ 0 };
			if (!U32(length) || length > Remaining())
			{
				return false;
			}
			value = StringView{ reinterpret_cast<const char8_t*>(_bytes.data() + _offset), length };
			_offset += length;
			return true;
		}
		[[nodiscard]] bool Bytes(std::vector<std::byte>& value)
		{
			uint32_t length{ 0 };
			if (!U32(length) || length > Remaining())
			{
				return false;
			}
			value.assign(_bytes.data() + _offset, _bytes.data() + _offset + length);
			_offset += length;
			return true;
		}
		/** count 個 × 最低 minBytes が残りに収まるか(壊れた件数で巨大な確保をしない)。 */
		[[nodiscard]] bool CanHold(const uint32_t count, const size_t minBytes) const noexcept
		{
			return static_cast<size_t>(count) * minBytes <= Remaining();
		}
		[[nodiscard]] bool AtEnd() const noexcept { return _offset == _bytes.size(); }

	private:
		[[nodiscard]] size_t Remaining() const noexcept { return _bytes.size() - _offset; }
		[[nodiscard]] bool Raw(void* data, const size_t size)
		{
			if (size > Remaining())
			{
				return false;
			}
			std::memcpy(data, _bytes.data() + _offset, size);
			_offset += size;
			return true;
		}
		Span<const std::byte> _bytes{};
		size_t _offset{ 0 };
	};
}
