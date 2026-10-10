#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Gameplay/WorldGameSettings.h> // ExperienceChoice
#include <ZnCore/Misc/Guid.h>

namespace zen
{
	/**
	* レベル資産(Resource 層・**純 CPU データ**)。エディタの LevelAsset は PrefabAsset と同じ EntityAsset で、エンティティ列の
	* 復号・実体化は ResPrefab と共通(SpawnLevel)。レベル専用の cook 結果 `LevelProduct` はレベル全体の設定
	* (既定の Experience。Docs/Design/GameFramework.md §3)も運ぶ。
	*
	* 互換: 設定を持つ前に cook されたレベル(`PrefabProduct`)も読める(設定は空)。
	*
	* スタンドアロン起動(`Zen-Entry --level=<identity>`)の入口。エディタ経路のレベルは SceneSync で
	* エンティティ単位に流れてくるのでこの型を通らない(設定も SceneSync のメッセージで届く)。
	*/
	class ResLevel final : public ResPrefab
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.Level");

		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		/** レベル設定: Experience の指定(継承 / 指定 / 構成なし)。 */
		[[nodiscard]] ExperienceChoice DefaultExperienceChoice() const noexcept { return _defaultExperienceChoice; }
		/** レベル設定: 既定の Experience(<see cref="DefaultExperienceChoice"/> が Use のとき)。 */
		[[nodiscard]] const Guid& DefaultExperience() const noexcept { return _defaultExperience; }
		/** World Partition の目録('ZNWP' のバイト列。空 = 分割しないレベル)。読むのは WorldPartitionSubsystem。 */
		[[nodiscard]] Span<const std::byte> PartitionManifest() const noexcept { return _partition; }

	private:
		ExperienceChoice _defaultExperienceChoice{ ExperienceChoice::Inherit };
		Guid _defaultExperience{};
		Span<const std::byte> _partition{}; // AdoptProduct した blob の中を指す
	};
}
