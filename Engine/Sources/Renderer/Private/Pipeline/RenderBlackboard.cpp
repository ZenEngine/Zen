#include <ZnRenderer/Pipeline/RenderBlackboard.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderBlackboard, Info, All);

	void* RenderBlackboard::Find(const uint64_t key, const size_t size) const noexcept
	{
		for (uint32_t i{ 0 }; i < _count; ++i)
		{
			if (_entries[i].key == key)
			{
				// 同じ名前を別の大きさの型で引いている(型名の重複 / DLL 間の定義のずれ)。
				ZEN_CHECK_MSG(_entries[i].size == size, u8"RenderBlackboard: 同じ名前の型の大きさが一致しません");
				return _entries[i].value;
			}
		}
		return nullptr;
	}

	void* RenderBlackboard::Require(const uint64_t key, const char8_t* const name, const size_t size) const
	{
		void* const value{ Find(key, size) };
		if (value == nullptr)
		{
			ZEN_LOG(LogRenderBlackboard, Error, u8"[RenderBlackboard] {Type} がまだ作られていません(作る段より前に読んでいる)", StringView{ name });
		}
		ZEN_CHECK_MSG(value != nullptr, u8"RenderBlackboard: 値がまだ作られていません");
		return value;
	}

	void* RenderBlackboard::Emplace(const uint64_t key, const char8_t* const name, const size_t size)
	{
		if (Find(key, size) != nullptr)
		{
			ZEN_LOG(LogRenderBlackboard, Error, u8"[RenderBlackboard] {Type} を 2 回作っています", StringView{ name });
		}
		ZEN_CHECK_MSG(Find(key, size) == nullptr, u8"RenderBlackboard: 同じ型を 2 回作っています");
		ZEN_CHECK_MSG(_count < kMaxEntries, u8"RenderBlackboard: 型の数が上限を超えました(kMaxEntries)");
		// 16 バイト整列の単位で取る = どの登録型の整列(kMaxAlign まで)も満たす。
		struct alignas(kMaxAlign) Unit final
		{
			std::byte bytes[kMaxAlign];
		};
		const size_t units{ (size + sizeof(Unit) - 1) / sizeof(Unit) };
		void* const memory{ _graph.AllocateFrameArray<Unit>(units).data() };
		_entries[_count] = Entry{ key, memory, static_cast<uint32_t>(size) };
		++_count;
		return memory;
	}
}
