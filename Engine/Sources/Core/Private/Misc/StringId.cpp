#include <ZnCore/Strings/String.h>
#include <ZnCore/Misc/StringId.h>

#include <ZnCore/AssertionMacros.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <mutex>
#include <vector>

namespace zen
{
	class StringIdRegistryAccess final
	{
	public:
		[[nodiscard]] static constexpr StringId FromPackedValue(const StringId::ValueType value) noexcept
		{
			return StringId::FromPackedValue(value);
		}
	};

	namespace
	{
		constexpr uint32_t Prime32_1 = 0x9E3779B1u;
		constexpr uint32_t Prime32_2 = 0x85EBCA77u;
		constexpr uint32_t Prime32_3 = 0xC2B2AE3Du;
		constexpr uint32_t Prime32_4 = 0x27D4EB2Fu;
		constexpr uint32_t Prime32_5 = 0x165667B1u;

		[[nodiscard]] uint32_t RotateLeft(const uint32_t value, const int count) noexcept
		{
			return (value << count) | (value >> (32 - count));
		}

		[[nodiscard]] constexpr char8_t ToLowerAscii(const char8_t value) noexcept
		{
			return (value >= u8'A' && value <= u8'Z')
				? static_cast<char8_t>(value + (u8'a' - u8'A'))
				: value;
		}

		[[nodiscard]] uint32_t ReadLowerU32(const char8_t* data) noexcept
		{
			const uint32_t b0{ static_cast<uint8_t>(ToLowerAscii(data[0])) };
			const uint32_t b1{ static_cast<uint8_t>(ToLowerAscii(data[1])) };
			const uint32_t b2{ static_cast<uint8_t>(ToLowerAscii(data[2])) };
			const uint32_t b3{ static_cast<uint8_t>(ToLowerAscii(data[3])) };
			return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
		}

		[[nodiscard]] uint32_t Round(uint32_t accumulator, const uint32_t input) noexcept
		{
			accumulator += input * Prime32_2;
			accumulator = RotateLeft(accumulator, 13);
			accumulator *= Prime32_1;
			return accumulator;
		}

		[[nodiscard]] uint32_t Avalanche(uint32_t hash) noexcept
		{
			hash ^= hash >> 15;
			hash *= Prime32_2;
			hash ^= hash >> 13;
			hash *= Prime32_3;
			hash ^= hash >> 16;
			return hash;
		}

		struct FixedStringIdText final
		{
			std::array<char8_t, StringId::MaxNameLength + 1u> text{};
			uint16_t length{ 0 };

			[[nodiscard]] StringView ToView() const noexcept
			{
				return StringView{ text.data(), length };
			}

			[[nodiscard]] bool Equals(const FixedStringIdText& other) const noexcept
			{
				return ToView() == other.ToView();
			}
		};

		[[nodiscard]] FixedStringIdText MakeDisplayText(const StringView source)
		{
			ZEN_CHECK_MSG(
				source.Len() <= StringId::MaxNameLength,
				u8"StringId name is too long");

			FixedStringIdText result{};
			result.length = static_cast<uint16_t>(source.Len());
			for (size_t index{ 0 }; index < source.Len(); ++index)
			{
				result.text[index] = source[index];
			}
			return result;
		}

		[[nodiscard]] FixedStringIdText MakeComparisonText(const StringView source)
		{
			ZEN_CHECK_MSG(
				source.Len() <= StringId::MaxNameLength,
				u8"StringId name is too long");

			FixedStringIdText result{};
			result.length = static_cast<uint16_t>(source.Len());
			for (size_t index{ 0 }; index < source.Len(); ++index)
			{
				result.text[index] = ToLowerAscii(source[index]);
			}
			return result;
		}

		struct StringIdEntry final
		{
			FixedStringIdText displayText;
			FixedStringIdText comparisonText;
			uint32_t hash;
		};

		struct StringIdBucket final
		{
			mutable std::mutex mutex;
			std::vector<StringIdEntry> entries;
		};

		class StringIdRegistry final
		{
		public:
			[[nodiscard]] StringId FindOrAdd(
				const FixedStringIdText& displayText,
				const FixedStringIdText& comparisonText,
				const uint32_t hash)
			{
				const uint32_t bucketIndex{ BucketIndexFromHash(hash) };
				StringIdBucket& bucket{ _buckets[bucketIndex] };
				std::lock_guard lock{ bucket.mutex };

				for (size_t slotIndex{ 0 }; slotIndex < bucket.entries.size(); ++slotIndex)
				{
					const StringIdEntry& entry{ bucket.entries[slotIndex] };
					if (entry.hash == hash && entry.comparisonText.Equals(comparisonText))
					{
						return MakeId(bucketIndex, static_cast<uint32_t>(slotIndex));
					}
				}

				if (bucket.entries.size() >= StringId::MaxSlotsPerBucket)
				{
					std::terminate();
				}

				const uint32_t slotIndex{ static_cast<uint32_t>(bucket.entries.size()) };
				bucket.entries.push_back(StringIdEntry{
					.displayText = displayText,
					.comparisonText = comparisonText,
					.hash = hash,
				});
				return MakeId(bucketIndex, slotIndex);
			}

			[[nodiscard]] uint32_t GetHash(const StringId id) const noexcept
			{
				if (!id.IsValid())
				{
					return 0;
				}

				const uint32_t bucketIndex{ id.GetBucketIndex() };
				const uint32_t slotIndex{ id.GetSlotIndex() };
				if (bucketIndex >= StringId::BucketCount)
				{
					return 0;
				}

				const StringIdBucket& bucket{ _buckets[bucketIndex] };
				std::lock_guard lock{ bucket.mutex };
				if (slotIndex >= bucket.entries.size())
				{
					return 0;
				}
				return bucket.entries[slotIndex].hash;
			}

			[[nodiscard]] StringView ToString(const StringId id) const noexcept
			{
				if (!id.IsValid())
				{
					return {};
				}

				const uint32_t bucketIndex{ id.GetBucketIndex() };
				const uint32_t slotIndex{ id.GetSlotIndex() };
				if (bucketIndex >= StringId::BucketCount)
				{
					return {};
				}

				const StringIdBucket& bucket{ _buckets[bucketIndex] };
				std::lock_guard lock{ bucket.mutex };
				if (slotIndex >= bucket.entries.size())
				{
					return {};
				}
				return bucket.entries[slotIndex].displayText.ToView();
			}

			[[nodiscard]] StringView ToComparisonString(const StringId id) const noexcept
			{
				if (!id.IsValid())
				{
					return {};
				}

				const uint32_t bucketIndex{ id.GetBucketIndex() };
				const uint32_t slotIndex{ id.GetSlotIndex() };
				if (bucketIndex >= StringId::BucketCount)
				{
					return {};
				}

				const StringIdBucket& bucket{ _buckets[bucketIndex] };
				std::lock_guard lock{ bucket.mutex };
				if (slotIndex >= bucket.entries.size())
				{
					return {};
				}
				return bucket.entries[slotIndex].comparisonText.ToView();
			}

		private:
			[[nodiscard]] static uint32_t BucketIndexFromHash(const uint32_t hash) noexcept
			{
				return hash >> StringId::SlotBits;
			}

			[[nodiscard]] static StringId MakeId(const uint32_t bucketIndex, const uint32_t slotIndex) noexcept
			{
				ZEN_ASSERT(bucketIndex < StringId::BucketCount);
				ZEN_ASSERT(slotIndex < StringId::MaxSlotsPerBucket);
				const uint32_t encodedSlot{ slotIndex + 1u };
				return StringIdRegistryAccess::FromPackedValue(
					(bucketIndex << StringId::SlotBits) | encodedSlot);
			}

			std::array<StringIdBucket, StringId::BucketCount> _buckets{};
		};

		[[nodiscard]] StringIdRegistry& Registry()
		{
			static StringIdRegistry registry{};
			return registry;
		}
	}

	StringId::StringId(const StringView text)
		: StringId{ FindOrAdd(text) }
	{
	}

	StringId::StringId(const char8_t* text)
		: StringId{ FindOrAdd(StringView{ text }) }
	{
	}

	StringId StringId::FindOrAdd(const StringView text)
	{
		const FixedStringIdText displayText{ MakeDisplayText(text) };
		const FixedStringIdText comparisonText{ MakeComparisonText(text) };
		const uint32_t hash{ CalculateHash32(comparisonText.ToView()) };
		return Registry().FindOrAdd(displayText, comparisonText, hash);
	}

	uint32_t StringId::CalculateHash32(const StringView text) noexcept
	{
		const char8_t* data{ text.GetData() };
		size_t remaining{ text.Len() };
		uint32_t hash{ 0 };

		if (remaining >= 16)
		{
			const char8_t* const limit{ data + remaining - 16 };
			uint32_t v1{ Prime32_1 + Prime32_2 };
			uint32_t v2{ Prime32_2 };
			uint32_t v3{ 0 };
			uint32_t v4{ 0u - Prime32_1 };

			do
			{
				v1 = Round(v1, ReadLowerU32(data));
				data += 4;
				v2 = Round(v2, ReadLowerU32(data));
				data += 4;
				v3 = Round(v3, ReadLowerU32(data));
				data += 4;
				v4 = Round(v4, ReadLowerU32(data));
				data += 4;
			} while (data <= limit);

			hash = RotateLeft(v1, 1)
				+ RotateLeft(v2, 7)
				+ RotateLeft(v3, 12)
				+ RotateLeft(v4, 18);
			remaining = static_cast<size_t>(text.GetData() + text.Len() - data);
		}
		else
		{
			hash = Prime32_5;
		}

		hash += static_cast<uint32_t>(text.Len());

		while (remaining >= 4)
		{
			hash += ReadLowerU32(data) * Prime32_3;
			hash = RotateLeft(hash, 17) * Prime32_4;
			data += 4;
			remaining -= 4;
		}

		while (remaining > 0)
		{
			hash += static_cast<uint8_t>(ToLowerAscii(*data)) * Prime32_5;
			hash = RotateLeft(hash, 11) * Prime32_1;
			++data;
			--remaining;
		}

		return Avalanche(hash);
	}

	uint32_t StringId::GetHash() const noexcept
	{
		return Registry().GetHash(*this);
	}

	StringView StringId::ToString() const noexcept
	{
		return Registry().ToString(*this);
	}

	StringView StringId::ToComparisonString() const noexcept
	{
		return Registry().ToComparisonString(*this);
	}

#if ZEN_BUILD_DEBUG
	StringId StringId::FindOrAddForTesting(const StringView text, const uint32_t hash)
	{
		return Registry().FindOrAdd(MakeDisplayText(text), MakeComparisonText(text), hash);
	}
#endif
}
