#pragma once
#include <ZnAsset/AssetTypeIds.h> // kTypeId の単一真実
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnCore/Containers/Span.h>

#include <cstddef>
#include <vector>

namespace zen
{
	/**
	* UI レイアウト資産(Resource 層・**純 CPU データ**)。
	*
	* 保持するのは **cooked マークアップのバイト列**(ID駆動のタグ付きバイナリ。xaml に対する baml 相当)
	* だけで、ウィジェットの生成は行わない ── Engine は UiCore を知らない(描画資産と同じレイヤリング:
	* 実体化は上位=Ui 統合層の責務)。Ui 側が `UiLayoutSerializer::LoadFromBinary(res->CookedMarkup())`
	* でツリーを組む。**シッピングで JSON をパースすることはない**(JSON はオーサリング形式)。
	*
	* ホットリロードは Resource の規約どおり「新インスタンスをロード → 消費側が再構築 → 旧世代は自然死」。
	* UI の場合の「再構築」はレイヤーの **再 SetLayer**(diff/reconcile はしない=フレームワークの規約)。
	*/
	class ResUiLayout final : public Resource
	{
	public:
		/** wire 型 ID(.znasset ヘッダ assetTypeId)。'UILY'。 */
		static constexpr uint32_t kTypeId{ kUiLayoutAssetTypeId };

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		/** cooked payload(タグ付きバイナリのウィジェットツリー)を取り込む。 */
		ZNENGINE_API bool Serialize(const ResourceLoadContext& ctx) override;

		/** cooked マークアップ(Ui 統合層がツリーへ実体化する)。 */
		[[nodiscard]] Span<const std::byte> CookedMarkup() const noexcept
		{
			return Span<const std::byte>{ _cooked.data(), _cooked.size() };
		}

		/** cook 結果を直接与える(cooker/エディタのライブ編集用)。 */
		void SetCookedMarkup(const Span<const std::byte> cooked)
		{
			_cooked.assign(cooked.begin(), cooked.end());
		}

	private:
		std::vector<std::byte> _cooked{};
	};
}
