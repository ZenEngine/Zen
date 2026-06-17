#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/Strings/String.h>

#include <compare>
#include <cstdint>
#include <functional>

namespace zen
{
	// FName相当の軽量な名前ID。
	// 登録と比較はASCII範囲のcase-insensitiveで行い、表示用には最初に登録された表記を保持する。
	class ZNCORE_API StringId final
	{
	public:
		using ValueType = uint32_t;

		static constexpr ValueType InvalidValue = 0;
		static constexpr uint32_t BucketBits = 10;
		static constexpr uint32_t SlotBits = 32 - BucketBits;
		static constexpr uint32_t BucketCount = 1u << BucketBits;
		static constexpr uint32_t MaxSlotsPerBucket = (1u << SlotBits) - 1u;
		static constexpr uint32_t MaxNameLength = 1023;

		constexpr StringId() noexcept = default;
		explicit StringId(StringView text);
		explicit StringId(const char8_t* text);

		[[nodiscard]] static constexpr StringId None() noexcept { return {}; }
		[[nodiscard]] static StringId FindOrAdd(StringView text);
		[[nodiscard]] static uint32_t CalculateHash32(StringView text) noexcept;

		[[nodiscard]] constexpr bool IsValid() const noexcept { return _value != InvalidValue; }
		[[nodiscard]] constexpr bool IsNone() const noexcept { return !IsValid(); }
		[[nodiscard]] constexpr ValueType GetValue() const noexcept { return _value; }
		[[nodiscard]] constexpr uint32_t GetBucketIndex() const noexcept { return _value >> SlotBits; }
		[[nodiscard]] constexpr uint32_t GetSlotIndex() const noexcept
		{
			const uint32_t encodedSlot{ _value & SlotMask };
			return encodedSlot == 0 ? MaxSlotsPerBucket : encodedSlot - 1u;
		}
		[[nodiscard]] uint32_t GetHash() const noexcept;
		[[nodiscard]] StringView ToString() const noexcept;
		[[nodiscard]] StringView ToComparisonString() const noexcept;

		[[nodiscard]] friend constexpr bool operator==(StringId lhs, StringId rhs) noexcept
		{
			return lhs._value == rhs._value;
		}

		[[nodiscard]] friend constexpr auto operator<=>(StringId lhs, StringId rhs) noexcept = default;

#if ZEN_BUILD_DEBUG
		[[nodiscard]] static StringId FindOrAddForTesting(StringView text, uint32_t hash);
#endif

	private:
		static constexpr uint32_t SlotMask = (1u << SlotBits) - 1u;

		[[nodiscard]] static constexpr StringId FromPackedValue(ValueType value) noexcept
		{
			return StringId{ value };
		}

		explicit constexpr StringId(ValueType value) noexcept
			: _value{ value }
		{
		}

		friend class StringIdRegistryAccess;

		ValueType _value{ InvalidValue };
	};
}

template<>
struct std::hash<zen::StringId>
{
	[[nodiscard]] size_t operator()(const zen::StringId id) const noexcept
	{
		return id.GetValue();
	}
};
