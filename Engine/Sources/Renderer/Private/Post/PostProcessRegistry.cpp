#include <ZnRenderer/PostProcess/PostProcessRegistry.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderer/PostProcess/BloomParams.h>
#include <ZnRenderer/PostProcess/ChromaticAberrationParams.h>
#include <ZnRenderer/PostProcess/ColorGradingParams.h>
#include <ZnRenderer/PostProcess/DepthOfFieldParams.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/LocalExposureParams.h>
#include <ZnRenderer/PostProcess/MotionBlurParams.h>
#include <ZnRenderer/PostProcess/TonemapParams.h>
#include <ZnRenderer/PostProcess/VignetteParams.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/AssertionMacros.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>
#include <cstdint>
#include <atomic>
#include <cstddef>
#include <utility>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPostProcess, Info, All);

	namespace
	{
		constexpr uint32_t kSnapshotAlignment{ 16 };

		[[nodiscard]] constexpr uint32_t PostProcessRegistryAlignUp(const uint32_t value, const uint32_t alignment) noexcept
		{
			return (value + alignment - 1) / alignment * alignment;
		}
	}

	namespace
	{
		/** 組み込みの Params(登録順 = slot 順)。登録簿の構築時と RegisterDefaultPostProcessEffects が使う。 */
		void AddBuiltInEffects(PostProcessRegistry& registry)
		{
			registry.Register<ExposureParams>(); // 露出は 1 グループ(モード・Manual 値・補正・自動の適応 knob)。トーンマッパーは露出を持たない
			registry.Register<DepthOfFieldParams>();
			registry.Register<MotionBlurParams>();
			registry.Register<BloomParams>();
			registry.Register<LocalExposureParams>();
			registry.Register<ColorGradingParams>(); // カラーグレーディング・ビネット・色収差(Docs/Design/ColorGrading.md)
			registry.Register<VignetteParams>();
			registry.Register<ChromaticAberrationParams>();
			registry.Register<TonemapParams>(); // 演算子の選択(場面の見た目。CVar r.Tonemap は開発用の強制)
		}
	}

	PostProcessRegistry::PostProcessRegistry()
	{
		// 組み込みは最初から入れておく = Snapshot を作る前に「誰かが登録を済ませておく」順序の約束を無くす。
		AddBuiltInEffects(*this);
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
			return; // 同型の再登録(組み込みは構築時に入っているので RegisterDefaultPostProcessEffects は no-op になる)
		}
		if (_inUse)
		{
			// 既に作られた Snapshot は Reset するまでこの型を持たない(slot は追加だけなので既存の slot は壊れない)。
			// 受け付けて知らせる: 拒否すると、Snapshot を早く作る経路があるだけでプラグインの型が使えなくなる。
			ZEN_LOG(LogPostProcess, Warning, u8"PostProcess Effect '{Name}' の登録が Snapshot の作成より後に来た"
				u8"(作成済みの Snapshot は Reset するまでこの型を持たない。モジュールの起動時に登録すること)", desc.type->GetName());
		}
		const uint32_t count{ _count.load(std::memory_order_relaxed) };
		if (count >= kMaxEffects)
		{
			ZEN_LOG(LogPostProcess, Error, u8"PostProcess Effect '{Name}' を登録できない(上限 {Max} 型)", desc.type->GetName(), kMaxEffects);
			return;
		}
		desc.offset = PostProcessRegistryAlignUp(_totalBytes.load(std::memory_order_relaxed), kSnapshotAlignment);
		_effects[count] = desc;
		_totalBytes.store(desc.offset + desc.type->GetSize(), std::memory_order_release);
		_count.store(count + 1, std::memory_order_release); // 要素を書き終えてから公開する
	}

	int32_t PostProcessRegistry::SlotOf(const TypeInfo& type) const noexcept
	{
		const Span<const PostProcessEffectDesc> effects{ Effects() };
		for (int32_t i{ 0 }; i < static_cast<int32_t>(effects.size()); ++i)
		{
			if (effects[static_cast<size_t>(i)].type == &type)
			{
				return i;
			}
		}
		return -1;
	}

	void PostProcessRegistry::ResetForTests()
	{
		_count.store(0, std::memory_order_release);
		_totalBytes.store(0, std::memory_order_release);
		_inUse = false;
	}

	void RegisterDefaultPostProcessEffects()
	{
		AddBuiltInEffects(PostProcessRegistry::Get());
	}

	// ---------------------------------------------------------------------------------------------
	// PostProcessSnapshot
	// ---------------------------------------------------------------------------------------------

	PostProcessSnapshot::PostProcessSnapshot()
	{
		Reset(); // 作った時点で全 slot が既定値 = Reset を忘れて Get が止まる半構築の状態を作らない
	}

	PostProcessSnapshot::~PostProcessSnapshot()
	{
		Destroy();
	}

	PostProcessSnapshot::PostProcessSnapshot(PostProcessSnapshot&& other) noexcept
		: _storage{ std::move(other._storage) }
		, _base{ other._base }
		, _slotCount{ other._slotCount }
		, _constructed{ other._constructed }
	{
		other._base = nullptr;
		other._slotCount = 0;
		other._constructed = false;
	}

	PostProcessSnapshot& PostProcessSnapshot::operator=(PostProcessSnapshot&& other) noexcept
	{
		if (this != &other)
		{
			Destroy();
			_storage = std::move(other._storage);
			_base = other._base;
			_slotCount = other._slotCount;
			_constructed = other._constructed;
			other._base = nullptr;
			other._slotCount = 0;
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
		const Span<const PostProcessEffectDesc> effects{ registry.Effects() };
		for (const PostProcessEffectDesc& desc : effects)
		{
			desc.type->ConstructAt(_base + desc.offset);
		}
		_slotCount = static_cast<uint32_t>(effects.size());
		_constructed = true;
	}

	void PostProcessSnapshot::CopyFrom(const PostProcessSnapshot& src)
	{
		if (this == &src)
		{
			return;
		}
		Reset(); // 今の登録に合わせて既定値で作り直す(バッファは再利用)
		if (!src._constructed)
		{
			return;
		}
		const Span<const PostProcessEffectDesc> effects{ PostProcessRegistry::Get().Effects() };
		const size_t common{ (std::min)(static_cast<size_t>((std::min)(_slotCount, src._slotCount)), effects.size()) };
		for (size_t slot{ 0 }; slot < common; ++slot)
		{
			ZEN_CHECK(effects[slot].copy != nullptr);
			effects[slot].copy(_base + effects[slot].offset, src._base + effects[slot].offset);
		}
	}

	void PostProcessSnapshot::ResetSlot(const int32_t slot)
	{
		const Span<const PostProcessEffectDesc> effects{ PostProcessRegistry::Get().Effects() };
		ZEN_CHECK(Holds(slot));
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
		// 構築した slot だけ破棄する(構築後に登録が増えていても、増えた分は構築していない)。
		const Span<const PostProcessEffectDesc> effects{ PostProcessRegistry::Get().Effects() };
		for (uint32_t slot{ 0 }; slot < _slotCount && slot < effects.size(); ++slot)
		{
			effects[slot].type->DestructAt(_base + effects[slot].offset);
		}
		_slotCount = 0;
		_constructed = false;
	}

	void PostProcessSnapshot::Blend(const int32_t slot, const void* params, const float alpha)
	{
		const Span<const PostProcessEffectDesc> effects{ PostProcessRegistry::Get().Effects() };
		ZEN_CHECK(Holds(slot));
		effects[static_cast<size_t>(slot)].blend(Data(slot), params, alpha);
	}

	void PostProcessSnapshot::BlendAll(const PostProcessSnapshot& layer, const float alpha)
	{
		ZEN_CHECK(_constructed && layer._constructed);
		const Span<const PostProcessEffectDesc> effects{ PostProcessRegistry::Get().Effects() };
		// 両方が持つ slot だけ重ねる(どちらかが後からの登録より前に作られていれば、その型は持たない)。
		const size_t common{ (std::min)(static_cast<size_t>((std::min)(_slotCount, layer._slotCount)), effects.size()) };
		for (size_t slot{ 0 }; slot < common; ++slot)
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
		// 既定値だけの Snapshot(組み込みは登録簿の構築時に入っている = RenderSystem を通らない描画でも読める)。
		// 後から型が登録されたら(プラグイン)、その時点の登録で組み直した新しい既定を返す。古い既定は破棄しない
		// (呼び手が参照を持っていても壊れない。後からの登録は起動時に数回なので増えるのはその数だけ)。
		static std::mutex s_mutex{};
		static std::vector<std::unique_ptr<PostProcessSnapshot>> s_generations{};
		const size_t registered{ PostProcessRegistry::Get().Effects().size() };
		const std::scoped_lock lock{ s_mutex };
		if (s_generations.empty() || s_generations.back()->_slotCount != registered)
		{
			s_generations.push_back(std::make_unique<PostProcessSnapshot>());
		}
		return *s_generations.back();
	}
}
