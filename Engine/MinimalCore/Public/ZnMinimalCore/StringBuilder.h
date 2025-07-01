#pragma once
#include "StringView.h"
#include <cstdint>

namespace zen
{


	template<typename charT>
	class TBasicStringBuilder
	{
	public:
		TBasicStringBuilder(charT* begin, int32_t capacity)
			: _begin(begin)
		{
		}

		template<typename R>
		void Append(R&& rg)
		{
			auto sv = BasicStringView(rg);
			Append(sv.data(), sv.size());
		}

		void Append(const charT* begin, std::size_t size)
		{

		}

		charT* ToString()
		{
			return _begin;
		}

	private:
		charT* _begin;
	};

	template<typename charT, std::int32_t Capacity>
	class TFixedCapacityBasicStringBuilder : public TBasicStringBuilder<charT>
	{
	public:
		TFixedCapacityBasicStringBuilder()
			: TBasicStringBuilder<charT>(_storage, Capacity)
		{
		}

	private:
		charT _storage[Capacity];
	};

	using StringBuilderBase = TBasicStringBuilder<char8_t>;

	template<int32_t Capacity>
	using Utf8InplaceStringBuilder = TFixedCapacityBasicStringBuilder<char8_t, Capacity>;

	template<int32_t Capacity>
	using StringBuilder = Utf8InplaceStringBuilder<Capacity>;
}