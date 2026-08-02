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

		/** cooked product(`UiLayoutProduct` blob)を開いて保持する(マークアップは blob 内 view)。 */
		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		/** cooked マークアップ(Ui 統合層がツリーへ実体化する。blob 内 view)。 */
		[[nodiscard]] Span<const std::byte> CookedMarkup() const noexcept { return _cooked; }

		/** cook 結果を直接与える(cooker/エディタのライブ編集用。合成 blob として所有する)。 */
		ZNENGINE_API void SetCookedMarkup(Span<const std::byte> cooked);

	private:
		Span<const std::byte> _cooked{}; // product blob 内 view(または SetCookedMarkup の合成 blob)
	};
}
