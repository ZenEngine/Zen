#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnCore/Misc/Guid.h>

#include <string_view>

namespace zen
{
	/**
	* プロジェクト設定(ゲーム)の cook 結果(Docs/Design/GameFramework.md §3)。プロジェクトに 1 つだけで、固定の
	* AssetId(<see cref="kAssetId"/>)を持つ(エディタの cook が同じ id で書く)。スタンドアロン起動が読む。
	* PIE ではエディタが設定を直接送るので、この資産は通らない。
	*/
	class ResProjectSettings final : public Resource
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.ProjectSettings");

		/** 固定の AssetId("ZENPROJ1" / "SETTINGS" の ASCII。C# の ProjectSettingsCook と一致させる)。 */
		static constexpr Guid kAssetId{ 0x314A4F52504E455Aull, 0x53474E4954544553ull };

		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		[[nodiscard]] const Guid& DefaultExperience() const noexcept { return _defaultExperience; }
		[[nodiscard]] std::u8string_view DefaultGameRules() const noexcept { return _defaultGameRules; }

	private:
		Guid _defaultExperience{};
		std::u8string_view _defaultGameRules{};
	};
}
