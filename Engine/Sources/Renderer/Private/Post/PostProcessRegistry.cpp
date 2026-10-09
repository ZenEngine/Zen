#include <ZnRenderer/PostProcess/PostProcessRegistry.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderer/PostProcess/BloomParams.h>
#include <ZnRenderer/PostProcess/ChromaticAberrationParams.h>
#include <ZnRenderer/PostProcess/ColorGradingParams.h>
#include <ZnRenderer/PostProcess/DepthOfFieldParams.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/LocalExposureParams.h>
#include <ZnRenderer/PostProcess/MotionBlurParams.h>
#include <ZnRenderer/PostProcess/VignetteParams.h>
#include <ZnCore/Logging/Log.h>
#include <cstring>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPostProcess, Info, All);

	namespace
	{
		constexpr uint32_t kSnapshotAlignment{ 16 };

		[[nodiscard]] constexpr uint32_t AlignUp(const uint32_t value, const uint32_t alignment) noexcept
		{
			return (value + alignment - 1) / alignment * alignment;
		}
	}

	PostProcessRegistry& PostProcessRegistry::Get() noexcept
	{
		static PostProcessRegistry s_registry{};
		return s_registry;
	}

	void PostProcessRegistry::Add(PostProcessEffectDesc desc)
	{
		if (SlotOf(*desc.type) >= 0)
		{
			return; // 同型の再登録(RegisterDefaultPostProcessEffects は複数回呼ばれる)
		}
		if (_inUse)
		{
			// Snapshot は登録時点のバッファ配置で組まれている。後から足しても既存の Snapshot には無い。
			ZEN_LOG(LogPostProcess, Error, u8"PostProcess Effect '{Name}' の登録が描画開始より後に来た(モジュールの起動時に登録すること)",
				desc.type->GetName());
			return;
		}
		desc.offset = AlignUp(_totalBytes, kSnapshotAlignment);
		_totalBytes = desc.offset + desc.type->GetSize();
		_effects.Add(desc);
	}

	int32_t PostProcessRegistry::SlotOf(const TypeInfo& type) const noexcept
	{
		for (int32_t i{ 0 }; i < static_cast<int32_t>(_effects.Num()); ++i)
		{
			if (_effects[i].type == &type)
			{
				return i;
			}
		}
		return -1;
	}

	void PostProcessRegistry::ResetForTests()
	{
		_effects.Reset();
		_totalBytes = 0;
		_inUse = false;
	}

	void RegisterDefaultPostProcessEffects()
	{
		PostProcessRegistry& registry{ PostProcessRegistry::Get() };
		registry.Register<ExposureParams>(); // 露出は 1 グループ(モード・Manual 値・補正・自動の適応 knob)。トーンマッパーは露出を持たない
		registry.Register<DepthOfFieldParams>();
		registry.Register<MotionBlurParams>();
		registry.Register<BloomParams>();
		registry.Register<LocalExposureParams>();
		registry.Register<ColorGradingParams>(); // カラーグレーディング・ビネット・色収差(Docs/Design/ColorGrading.md)
		registry.Register<VignetteParams>();
		registry.Register<ChromaticAberrationParams>();
	}

	// ---------------------------------------------------------------------------------------------
	// PostProcessSnapshot
	// ---------------------------------------------------------------------------------------------

	PostProcessSnapshot::~PostProcessSnapshot()
	{
		Destroy();
	}

	PostProcessSnapshot::PostProcessSnapshot(PostProcessSnapshot&& other) noexcept
		: _storage{ std::move(other._storage) }
		, _base{ other._base }
		, _constructed{ other._constructed }
	{
		other._base = nullptr;
		other._constructed = false;
	}

	PostProcessSnapshot& PostProcessSnapshot::operator=(PostProcessSnapshot&& other) noexcept
	{
		if (this != &other)
		{
			Destroy();
			_storage = std::move(other._storage);
			_base = other._base;
			_constructed = other._constructed;
			other._base = nullptr;
			other._constructed = false;
		}
		return *this;
	}

	void PostProcessSnapshot::Reset()
	{
		PostProcessRegistry& registry{ PostProcessRegistry::Get() };
		registry.MarkInUse();
		const uint32_t bytes{ registry.TotalBytes() };
		if (_constructed)
		{
			// 既に同じ配置で構築済み: 破棄して同じ場所へ構築し直す(バッファは再利用)。
			Destroy();
		}
		if (_storage.size() < static_cast<size_t>(bytes) + kSnapshotAlignment)
		{
			_storage.resize(static_cast<size_t>(bytes) + kSnapshotAlignment);
		}
		const uintptr_t raw{ reinterpret_cast<uintptr_t>(_storage.data()) };
		_base = reinterpret_cast<std::byte*>((raw + kSnapshotAlignment - 1) / kSnapshotAlignment * kSnapshotAlignment);
		for (const PostProcessEffectDesc& desc : registry.Effects())
		{
			desc.type->ConstructAt(_base + desc.offset);
		}
		_constructed = true;
	}

	void PostProcessSnapshot::ResetSlot(const int32_t slot)
	{
		const Span<const PostProcessEffectDesc> effects{ PostProcessRegistry::Get().Effects() };
		ZEN_CHECK(_constructed && slot >= 0 && static_cast<size_t>(slot) < effects.size());
		const PostProcessEffectDesc& desc{ effects[static_cast<size_t>(slot)] };
		desc.type->DestructAt(_base + desc.offset);
		desc.type->ConstructAt(_base + desc.offset);
	}

	void PostProcessSnapshot::Destroy() noexcept
	{
		if (!_constructed)
		{
			return;
		}
		for (const PostProcessEffectDesc& desc : PostProcessRegistry::Get().Effects())
		{
			desc.type->DestructAt(_base + desc.offset);
		}
		_constructed = false;
	}

	void PostProcessSnapshot::Blend(const int32_t slot, const void* params, const float alpha)
	{
		const Span<const PostProcessEffectDesc> effects{ PostProcessRegistry::Get().Effects() };
		ZEN_CHECK(_constructed && slot >= 0 && static_cast<size_t>(slot) < effects.size());
		effects[static_cast<size_t>(slot)].blend(Data(slot), params, alpha);
	}

	void PostProcessSnapshot::BlendAll(const PostProcessSnapshot& layer, const float alpha)
	{
		ZEN_CHECK(_constructed && layer._constructed);
		const Span<const PostProcessEffectDesc> effects{ PostProcessRegistry::Get().Effects() };
		for (size_t slot{ 0 }; slot < effects.size(); ++slot)
		{
			effects[slot].blend(_base + effects[slot].offset, layer._base + effects[slot].offset, alpha);
		}
	}

	void* PostProcessSnapshot::Data(const int32_t slot) noexcept
	{
		return _base + PostProcessRegistry::Get().Effects()[static_cast<size_t>(slot)].offset;
	}

	const void* PostProcessSnapshot::Data(const int32_t slot) const noexcept
	{
		return _base + PostProcessRegistry::Get().Effects()[static_cast<size_t>(slot)].offset;
	}

	const PostProcessSnapshot& PostProcessSnapshot::Defaults()
	{
		// 初回に組み込みを登録して既定値を構築する(RenderSystem を通らない描画 = テスト / ミニ view でも読める)。
		static const PostProcessSnapshot s_defaults{ []()
		{
			RegisterDefaultPostProcessEffects();
			PostProcessSnapshot snapshot{};
			snapshot.Reset();
			return snapshot;
		}() };
		return s_defaults;
	}
}
