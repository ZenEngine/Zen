#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/Products/SequenceProduct.h>
#include <ZnEngine/Curves/CurveEvaluation.h>
#include <ZnCore/Containers/Span.h>

#include <cstdint>

namespace zen
{
	/**
	* シーケンス(カットシーン)資産(Resource 層・純 CPU データ。Docs/Design/CutsceneModel.md)。
	* cooked product(SequenceProduct)の blob をそのまま保持し、評価(ZnEngine/Sequence/SequenceEvaluation.h)は
	* blob 内の view を読む(コピーしない)。ロード時に評価器の前提を全部検証する = 以後の評価は無検査で安全:
	* - curve → key の索引範囲、キーの tick 昇順・同時刻なし、補間・外挿の値域
	* - トラックの curveStart / curveCount(Transform = 9 本、Property = valueKind のチャンネル数)
	* - slot < バインディング数(イベントの 0xFFFF = シーケンス全体は可)
	* - カメラカット: start < end・start 昇順・重なりなし / 区間系: start < end / イベント: tick 昇順
	* 不正ならロード失敗(= 再 cook 対象)。
	*/
	class ResSequence final : public Resource
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.Sequence");

		/** シーケンス全体を指すイベントの slot。 */
		static constexpr uint16_t kNoSlot{ 0xFFFFu };

		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		/** product blob から立ち上げる(LoadProduct の本体。テスト/手組みの合成 blob もここを通す)。 */
		ZNENGINE_API bool LoadFromBlob(ProductStorage&& blob);

		[[nodiscard]] bool IsLoaded() const noexcept { return _root != nullptr; }
		[[nodiscard]] curves::Rate TimeRate() const noexcept
		{
			return _root != nullptr ? curves::Rate{ .numerator = _root->rateNumerator, .denominator = _root->rateDenominator } : curves::Rate{};
		}
		/** シーケンス長(tick)。 */
		[[nodiscard]] int64_t Duration() const noexcept { return _root != nullptr ? _root->duration : 0; }

		[[nodiscard]] Span<const SequenceProductBinding> Bindings() const noexcept { return _bindings; }
		[[nodiscard]] Span<const SequenceProductCameraCut> CameraCuts() const noexcept { return _cameraCuts; }
		[[nodiscard]] Span<const SequenceProductTransformTrack> TransformTracks() const noexcept { return _transformTracks; }
		[[nodiscard]] Span<const SequenceProductPropertyTrack> PropertyTracks() const noexcept { return _propertyTracks; }
		[[nodiscard]] Span<const SequenceProductAnimClipSection> AnimClipSections() const noexcept { return _animClipSections; }
		[[nodiscard]] Span<const SequenceProductEvent> Events() const noexcept { return _events; }
		[[nodiscard]] Span<const SequenceProductVisibilitySection> VisibilitySections() const noexcept { return _visibilitySections; }
		[[nodiscard]] Span<const SequenceProductCurve> Curves() const noexcept { return _curves; }
		[[nodiscard]] Span<const SequenceProductKey> Keys() const noexcept { return _keys; }
		[[nodiscard]] Span<const SequenceProductWriteTarget> WriteTargets() const noexcept { return _writeTargets; }

		/** カーブ 1 本を tick で評価する(共有評価器 curves::Evaluate。範囲外の番号は 0)。 */
		[[nodiscard]] ZNENGINE_API float EvaluateCurve(uint32_t curveIndex, double tick) const noexcept;

		/** Property トラックの valueKind が持つチャンネル数(0 Float=1 / 1 Vector3=3 / 2 Bool=1 / 3 Enum=1 / 4 Color=4。未知 = 0)。 */
		[[nodiscard]] static constexpr uint32_t ChannelCountOf(uint8_t valueKind) noexcept
		{
			switch (valueKind)
			{
			case 0: case 2: case 3: return 1;
			case 1: return 3;
			case 4: return 4;
			default: return 0;
			}
		}

		/** Transform トラックのカーブ本数(位置 xyz / 回転 xyz(度)/ スケール xyz)。 */
		static constexpr uint32_t kTransformCurveCount{ 9 };

	private:
		const SequenceProduct* _root{ nullptr };
		Span<const SequenceProductBinding> _bindings{};
		Span<const SequenceProductCameraCut> _cameraCuts{};
		Span<const SequenceProductTransformTrack> _transformTracks{};
		Span<const SequenceProductPropertyTrack> _propertyTracks{};
		Span<const SequenceProductAnimClipSection> _animClipSections{};
		Span<const SequenceProductEvent> _events{};
		Span<const SequenceProductVisibilitySection> _visibilitySections{};
		Span<const SequenceProductCurve> _curves{};
		Span<const SequenceProductKey> _keys{};
		Span<const SequenceProductWriteTarget> _writeTargets{};
	};
}
