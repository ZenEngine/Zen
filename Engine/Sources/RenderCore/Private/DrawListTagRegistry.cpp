#include <ZnRenderCore/DrawListTagRegistry.h>

namespace zen
{
	DrawListTag DrawListTagRegistry::AcquireTag(StringId name)
	{
		ZEN_EXPECTS(name.IsValid());
		if (!name.IsValid())
		{
			return {};
		}
		if (const DrawListTag existing{ FindTag(name) }; existing.IsValid())
		{
			return existing;
		}
		ZEN_EXPECTS(_count < kDrawListTagCapacity);
		if (_count >= kDrawListTagCapacity)
		{
			return {}; // release では無効タグ(Bit/ListIndex 側のアサートで検出される)
		}
		_names[_count] = name;
		return DrawListTag{ static_cast<uint8_t>(_count++) };
	}

	DrawListTag DrawListTagRegistry::FindTag(StringId name) const noexcept
	{
		for (size_t i{ 0 }; i < _count; ++i)
		{
			if (_names[i] == name)
			{
				return DrawListTag{ static_cast<uint8_t>(i) };
			}
		}
		return {};
	}

	StringId DrawListTagRegistry::GetTagName(DrawListTag tag) const noexcept
	{
		if (!tag.IsValid() || tag.Index() >= _count)
		{
			return StringId::None();
		}
		return _names[tag.Index()];
	}

	DrawListTagRegistry& GetDrawListTagRegistry()
	{
		// Meyers singleton: エンジン標準タグ(下)の static init から呼ばれても構築順が保証される。
		static DrawListTagRegistry registry{};
		return registry;
	}

	namespace DrawListTags
	{
		const DrawListTag GBuffer{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"gbuffer" }) };
		const DrawListTag ShadowDepth{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"shadowdepth" }) };
		const DrawListTag Velocity{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"velocity" }) };
		const DrawListTag Picking{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"picking" }) };
		const DrawListTag SelectionMask{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"selectionmask" }) };
		const DrawListTag ShadowDistance{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"shadowdistance" }) };
		const DrawListTag EditorIcon{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"editoricon" }) };
		const DrawListTag Wireframe{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"wireframe" }) };
	}
}
