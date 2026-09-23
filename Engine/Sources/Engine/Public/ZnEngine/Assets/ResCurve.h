#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/Products/CurveProduct.h>
#include <ZnEngine/Curves/CurveEvaluation.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Math/Vector3.h>

#include <cstdint>

namespace zen
{
	/**
	* カーブ資産の共通部(Resource 層・**純 CPU データ**。Docs/Design/CurveAsset.md)。
	* cooked product(CurveProduct)の blob をそのまま保持し、チャンネル/キーは blob 内の view で評価する
	* (コピーしない)。評価は const・状態なし = 複数スレッドから同時に呼んでよい。
	*
	* 具象(ResCurveFloat / ResCurveVector / ResCurveLinearColor)はチャンネル数と戻り値の型だけが違う。
	* チャンネル数が型と合わない product はロード失敗(= 再 cook 対象)。
	*/
	class ResCurveBase : public Resource
	{
	public:
		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		/**
		* product blob から立ち上げる(LoadProduct の本体。テスト/手組みの合成 blob もここを通す)。
		* 検証: version / 参照範囲 / チャンネル数 / レート / キーの tick 昇順・補間と外挿の値域。
		*/
		ZNENGINE_API bool LoadFromBlob(ProductStorage&& blob);

		[[nodiscard]] bool IsLoaded() const noexcept { return _root != nullptr; }
		[[nodiscard]] uint32_t ChannelCount() const noexcept { return static_cast<uint32_t>(_channels.size()); }
		[[nodiscard]] curves::Rate TimeRate() const noexcept;

		/** チャンネル 1 本を秒で評価する(範囲外チャンネル/未ロード = 0)。 */
		[[nodiscard]] ZNENGINE_API float EvaluateChannel(uint32_t channel, float seconds) const noexcept;

		/** 全チャンネルのキーが占める時間範囲(秒)。キーが 1 つも無ければ false。 */
		[[nodiscard]] ZNENGINE_API bool GetTimeRange(float& outMinSeconds, float& outMaxSeconds) const noexcept;

		[[nodiscard]] Span<const CurveProductChannel> Channels() const noexcept { return _channels; }
		[[nodiscard]] Span<const CurveProductKey> Keys() const noexcept { return _keys; }

	protected:
		/** 具象の期待チャンネル数(1 / 3 / 4)。 */
		[[nodiscard]] virtual uint32_t ExpectedChannelCount() const noexcept = 0;

	private:
		const CurveProduct* _root{ nullptr };
		Span<const CurveProductChannel> _channels{};
		Span<const CurveProductKey> _keys{};
	};

	/** スカラカーブ(UE の CurveFloat 相当)。 */
	class ResCurveFloat final : public ResCurveBase
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.CurveFloat");

		[[nodiscard]] float Evaluate(float seconds) const noexcept { return EvaluateChannel(0, seconds); }

	protected:
		[[nodiscard]] uint32_t ExpectedChannelCount() const noexcept override { return 1; }
	};

	/** 3 成分カーブ(X/Y/Z は独立したキー列。UE の CurveVector 相当)。 */
	class ResCurveVector final : public ResCurveBase
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.CurveVector");

		[[nodiscard]] Vector3f Evaluate(float seconds) const noexcept
		{
			return Vector3f{ EvaluateChannel(0, seconds), EvaluateChannel(1, seconds), EvaluateChannel(2, seconds) };
		}

	protected:
		[[nodiscard]] uint32_t ExpectedChannelCount() const noexcept override { return 3; }
	};

	/** リニア RGBA カーブ(R/G/B/A は独立したキー列。UE の CurveLinearColor 相当)。 */
	class ResCurveLinearColor final : public ResCurveBase
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.CurveLinearColor");

		[[nodiscard]] LinearColor Evaluate(float seconds) const noexcept
		{
			return LinearColor{ EvaluateChannel(0, seconds), EvaluateChannel(1, seconds),
				EvaluateChannel(2, seconds), EvaluateChannel(3, seconds) };
		}

	protected:
		[[nodiscard]] uint32_t ExpectedChannelCount() const noexcept override { return 4; }
	};
}
