#include <ZnRenderer/RenderCommandList.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderCommands, Info, All);

	namespace
	{
		[[nodiscard]] constexpr size_t AlignUp(const size_t value, const size_t alignment) noexcept
		{
			return (value + alignment - 1) & ~(alignment - 1);
		}
	}

	void* FindRenderCommandFeature(RenderScene& scene, const uint32_t featureKey) noexcept
	{
		return scene.FindFeatureByKey(featureKey);
	}

	RenderCommandList::~RenderCommandList()
	{
		DestroyAll(); // 適用されなかったコマンドの引数を放す(適用はしない)
	}

	RenderCommandList::RenderCommandList(RenderCommandList&& other) noexcept
		: _blocks{ std::move(other._blocks) }
		, _count{ other._count }
		, _lastDropped{ other._lastDropped }
	{
		other._blocks.clear();
		other._count = 0;
		other._lastDropped = 0;
	}

	RenderCommandList& RenderCommandList::operator=(RenderCommandList&& other) noexcept
	{
		if (this != &other)
		{
			DestroyAll();
			_blocks = std::move(other._blocks);
			_count = other._count;
			_lastDropped = other._lastDropped;
			other._blocks.clear();
			other._count = 0;
			other._lastDropped = 0;
		}
		return *this;
	}

	void* RenderCommandList::Allocate(const size_t bytes)
	{
		// コマンドは置いた場所から動かさない(引数の型は再配置できるとは限らない)= ブロックを足していく。
		const size_t aligned{ AlignUp(bytes, kEntryAlignment) };
		if (_blocks.empty() || _blocks.back().used + aligned > _blocks.back().capacity)
		{
			Block block{};
			block.capacity = (std::max)(kBlockBytes, aligned);
			// new std::byte[] の整列は既定の new の整列(16 以上)。コマンドの整列の上限と同じ。
			static_assert(__STDCPP_DEFAULT_NEW_ALIGNMENT__ >= kEntryAlignment);
			block.data = std::make_unique_for_overwrite<std::byte[]>(block.capacity);
			_blocks.push_back(std::move(block));
		}
		Block& block{ _blocks.back() };
		return block.data.get() + block.used;
	}

	void RenderCommandList::Commit(EntryBase& entry, const size_t bytes) noexcept
	{
		const size_t aligned{ AlignUp(bytes, kEntryAlignment) };
		entry.size = static_cast<uint32_t>(aligned);
		_blocks.back().used += aligned;
		++_count;
	}

	size_t RenderCommandList::Apply(const RenderCommandContext& context)
	{
		size_t applied{ 0 };
		size_t dropped{ 0 };
		// 適用の途中で、同じ列へ積まれることは無い(積むのはゲームスレッド、適用するのは列を受け取った側)。
		for (Block& block : _blocks)
		{
			for (size_t offset{ 0 }; offset < block.used;)
			{
				EntryBase& entry{ *reinterpret_cast<EntryBase*>(block.data.get() + offset) };
				const size_t size{ entry.size };
				// 宛先の scene が破棄済み / 同じアドレスに作られた別の scene なら、触らずに捨てる。
				if (entry.scene != nullptr && context.system.IsLiveScene(entry.scene, entry.sceneEpoch))
				{
					if (void* const target{ entry.resolve(*entry.scene) })
					{
						entry.apply(entry, target);
						++applied;
					}
					else
					{
						ZEN_LOG(LogRenderCommands, Error, u8"コマンド {Name} の宛先の Feature が、scene に登録されていません(捨てます)", entry.name);
						ZEN_ASSERT_MSG(false, u8"RenderCommandList::Apply: 宛先の Feature が RenderScene に登録されていない");
						++dropped;
					}
				}
				else
				{
					++dropped;
				}
				entry.destroy(entry);
				offset += size;
			}
			block.used = 0;
		}
		_count = 0;
		_lastDropped = dropped;
		if (_blocks.size() > 1)
		{
			_blocks.resize(1); // 先頭のブロックだけ使い回す
		}
		return applied;
	}

	void RenderCommandList::Discard() noexcept
	{
		DestroyAll();
	}

	void RenderCommandList::DestroyAll() noexcept
	{
		for (Block& block : _blocks)
		{
			for (size_t offset{ 0 }; offset < block.used;)
			{
				EntryBase& entry{ *reinterpret_cast<EntryBase*>(block.data.get() + offset) };
				const size_t size{ entry.size };
				entry.destroy(entry);
				offset += size;
			}
			block.used = 0;
		}
		_count = 0;
		if (_blocks.size() > 1)
		{
			_blocks.resize(1);
		}
	}

	size_t RenderCommandList::CountNamed(const std::u8string_view name) const
	{
		size_t count{ 0 };
		ForEach([&count, name](const std::u8string_view entryName, const RenderScene*)
		{
			if (entryName == name)
			{
				++count;
			}
		});
		return count;
	}
}
