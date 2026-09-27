#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/Products/EffectProduct.h>
#include <ZnCore/Containers/Span.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* エフェクト資産(Resource 層・**純 CPU データ**。Docs/Design/EffectSystem.md §5)。
	* cooked product(EffectProduct)の blob を保持し、Part / Input は blob 内の view で見せる。
	* カーネル(DXIL)は bulk chunk から読んで保持する(GPU 実体は Renderer の EffectFeature が作る)。
	*/
	class ResEffect final : public Resource
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.Effect");

		/** Part ごとのカーネル。 */
		enum class PartKernel : uint32_t
		{
			Update = 0,
			Init = 1,
			Evaluate = 2,
			Count = 3,
		};

		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		[[nodiscard]] bool IsLoaded() const noexcept { return _root != nullptr; }
		[[nodiscard]] Span<const EffectProductPart> Parts() const noexcept { return _parts; }
		[[nodiscard]] Span<const EffectProductInput> Inputs() const noexcept { return _inputs; }

		/** 描き方(並び = 描画順。part は Parts() の番号 = ロード時に範囲を確認済み)。 */
		[[nodiscard]] Span<const EffectProductRenderer> Renderers() const noexcept { return _renderers; }
		[[nodiscard]] uint32_t InputBlockBytes() const noexcept { return _root != nullptr ? _root->inputBlockBytes : 0; }
		[[nodiscard]] Vector3f BoundsMin() const noexcept { return _root != nullptr ? _root->boundsMin : Vector3f{}; }
		[[nodiscard]] Vector3f BoundsMax() const noexcept { return _root != nullptr ? _root->boundsMax : Vector3f{}; }
		[[nodiscard]] uint32_t ChannelCount() const noexcept { return _root != nullptr ? _root->channelCount : 0; }
		[[nodiscard]] uint32_t ChannelCapacity() const noexcept { return _root != nullptr ? _root->channelCapacity : 0; }
		[[nodiscard]] uint32_t MaxGeneration() const noexcept { return _root != nullptr ? _root->maxGeneration : 0; }

		/** Input 領域全体の初期内容(参照の Input ブロックを含む。空 = 旧 cooked で Inputs の既定値から作る)。 */
		[[nodiscard]] Span<const std::byte> InputInitial() const noexcept
		{
			return Span<const std::byte>{ reinterpret_cast<const std::byte*>(_inputInitial.data()), _inputInitial.size() };
		}

		/** 親の Input を書いたら一緒に書く参照の Input スロット(EffectSystem.md §1-1)。 */
		[[nodiscard]] Span<const EffectProductInputCopy> InputCopies() const noexcept { return _inputCopies; }

		/** Part のパラメータ領域の初期内容。 */
		[[nodiscard]] ZNENGINE_API Span<const std::byte> PartParams(uint32_t part) const noexcept;

		[[nodiscard]] ZNENGINE_API Span<const std::byte> PartKernelBytes(uint32_t part, PartKernel kernel) const noexcept;

		/** Input 名のハッシュ(FNV-1a 32。C# EffectCooker.NameHash と同じ)。 */
		[[nodiscard]] ZNENGINE_API static uint32_t InputNameHash(const char8_t* name) noexcept;

		/** 名前のハッシュで Input を探す(無ければ nullptr)。 */
		[[nodiscard]] ZNENGINE_API const EffectProductInput* FindInput(uint32_t nameHash) const noexcept;

	private:
		const EffectProduct* _root{ nullptr };
		Span<const EffectProductPart> _parts{};
		Span<const EffectProductInput> _inputs{};
		Span<const uint8_t> _bytes{};
		Span<const uint8_t> _inputInitial{};
		Span<const EffectProductInputCopy> _inputCopies{};
		Span<const EffectProductRenderer> _renderers{};
		std::vector<std::array<std::vector<std::byte>, static_cast<size_t>(PartKernel::Count)>> _partKernels{};
	};
}
