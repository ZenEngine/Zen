#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/ResSequence.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<SequenceProduct>
#include <ZnCore/Logging/Log.h>

#include <limits>
#include <optional>
#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSequenceAsset, Info, All);

		[[nodiscard]] bool ValidCurves(Span<const SequenceProductCurve> curves, Span<const SequenceProductKey> keys) noexcept
		{
			for (const SequenceProductCurve& curve : curves)
			{
				if (static_cast<uint64_t>(curve.keyStart) + curve.keyCount > keys.size()
					|| curve.preExtrapolation >= curves::kExtrapolationCount
					|| curve.postExtrapolation >= curves::kExtrapolationCount)
				{
					return false;
				}
				for (uint32_t i = 0; i < curve.keyCount; ++i)
				{
					const SequenceProductKey& key{ keys[curve.keyStart + i] };
					if (key.interp >= curves::kInterpolationCount || (i > 0 && key.tick <= keys[curve.keyStart + i - 1].tick))
					{
						return false;
					}
				}
			}
			return true;
		}

		[[nodiscard]] bool ValidRange(uint64_t start, uint64_t count, size_t size) noexcept
		{
			return start + count <= size;
		}
	}

	bool ResSequence::LoadProduct(ResourceLoadContext& ctx)
	{
		return LoadFromBlob(std::move(ctx.payload));
	}

	bool ResSequence::LoadFromBlob(ProductStorage&& blob)
	{
		const std::optional<ProductView<SequenceProduct>> view{ ProductView<SequenceProduct>::Open(blob.Bytes()) };
		if (!view)
		{
			return false;
		}
		const SequenceProduct& root{ view->Root() };
		Span<const SequenceProductBinding> bindings{};
		Span<const SequenceProductCameraCut> cameraCuts{};
		Span<const SequenceProductTransformTrack> transformTracks{};
		Span<const SequenceProductPropertyTrack> propertyTracks{};
		Span<const SequenceProductAnimClipSection> animClipSections{};
		Span<const SequenceProductEvent> events{};
		Span<const SequenceProductVisibilitySection> visibilitySections{};
		Span<const SequenceProductCurve> curves{};
		Span<const SequenceProductKey> keys{};
		Span<const SequenceProductWriteTarget> writeTargets{};
		if (!ResolveInto(*view, root.bindings, bindings) || !ResolveInto(*view, root.cameraCuts, cameraCuts)
			|| !ResolveInto(*view, root.transformTracks, transformTracks) || !ResolveInto(*view, root.propertyTracks, propertyTracks)
			|| !ResolveInto(*view, root.animClipSections, animClipSections) || !ResolveInto(*view, root.events, events)
			|| !ResolveInto(*view, root.visibilitySections, visibilitySections) || !ResolveInto(*view, root.curves, curves)
			|| !ResolveInto(*view, root.keys, keys) || !ResolveInto(*view, root.writeTargets, writeTargets))
		{
			return false;
		}

		const auto fail{ [](const char8_t* what)
		{
			ZEN_LOG(LogSequenceAsset, Error, u8"Sequence: {What}(再 cook が必要)", StringView{ what });
			return false;
		} };
		if (root.rateNumerator == 0 || root.rateDenominator == 0)
		{
			return fail(u8"レートが 0 です");
		}
		if (bindings.size() > kNoSlot)
		{
			return fail(u8"バインディングが多すぎます");
		}
		const size_t slots{ bindings.size() };
		if (!ValidCurves(curves, keys))
		{
			return fail(u8"カーブのキー範囲・並び・補間/外挿の値が不正です");
		}
		for (const SequenceProductTransformTrack& track : transformTracks)
		{
			if (track.slot >= slots || !ValidRange(track.curveStart, kTransformCurveCount, curves.size()))
			{
				return fail(u8"Transform トラックの slot / カーブ範囲が不正です");
			}
		}
		for (const SequenceProductPropertyTrack& track : propertyTracks)
		{
			if (track.slot >= slots || ChannelCountOf(track.valueKind) == 0 || track.curveCount != ChannelCountOf(track.valueKind)
				|| !ValidRange(track.curveStart, track.curveCount, curves.size()))
			{
				return fail(u8"Property トラックの slot / 値の種類 / カーブ範囲が不正です");
			}
		}
		int64_t previousCutEnd{ std::numeric_limits<int64_t>::min() };
		for (const SequenceProductCameraCut& cut : cameraCuts)
		{
			if (cut.slot >= slots || cut.start >= cut.end || cut.start < previousCutEnd)
			{
				return fail(u8"カメラカットの slot / 区間 / 並び(重なり)が不正です");
			}
			previousCutEnd = cut.end;
		}
		for (const SequenceProductAnimClipSection& section : animClipSections)
		{
			if (section.slot >= slots || section.start >= section.end)
			{
				return fail(u8"AnimClip 区間の slot / 区間が不正です");
			}
		}
		for (const SequenceProductVisibilitySection& section : visibilitySections)
		{
			if (section.slot >= slots || section.start >= section.end)
			{
				return fail(u8"可視区間の slot / 区間が不正です");
			}
		}
		for (size_t i = 0; i < events.size(); ++i)
		{
			if ((events[i].slot != kNoSlot && events[i].slot >= slots) || (i > 0 && events[i].tick < events[i - 1].tick))
			{
				return fail(u8"イベントの slot / 並びが不正です");
			}
		}

		AdoptProduct(std::move(blob)); // move しても buffer のアドレスは動かない = view/Span は有効なまま
		_root = &root;
		_bindings = bindings;
		_cameraCuts = cameraCuts;
		_transformTracks = transformTracks;
		_propertyTracks = propertyTracks;
		_animClipSections = animClipSections;
		_events = events;
		_visibilitySections = visibilitySections;
		_curves = curves;
		_keys = keys;
		_writeTargets = writeTargets;
		return true;
	}

	float ResSequence::EvaluateCurve(uint32_t curveIndex, double tick) const noexcept
	{
		if (curveIndex >= _curves.size())
		{
			return 0.0f;
		}
		const SequenceProductCurve& curve{ _curves[curveIndex] };
		return curves::Evaluate(_keys.subspan(curve.keyStart, curve.keyCount),
			static_cast<curves::Extrapolation>(curve.preExtrapolation),
			static_cast<curves::Extrapolation>(curve.postExtrapolation),
			TimeRate(), tick);
	}
}
