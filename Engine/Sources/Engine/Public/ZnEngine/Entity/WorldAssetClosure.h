#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/ResourceId.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h>

#include <cstdint>
#include <vector>

namespace zen
{
	class ResourceManager;
	class World;

	/**
	* World が参照する資産の閉包(Play 前に揃える。Docs/Design/PlayPathUnificationPlan.md D2)。
	*
	* UE / Unity の保証「Hard 参照はロード済みで BeginPlay」に合わせるための部品。エディタ接続(PIE)では資産は
	* cook-on-resolve で後から届くので、Play の開始(PlaySessionSubsystem)はここで「閉包が揃った」を確かめてから
	* GameWorld を作る。スタンドアロンはレベルの閉包を同期ロード済みなので、待たずに通る。
	*/

	/**
	* World の全コンポーネントが参照する資産(ルート)を集める。native はリフレクションの ResourceRef(単独・配列の要素・
	* 入れ子の struct の中)、スクリプトはアンカー(ScriptComponent)の値(ZTFS v2)の中の AssetRef。重複なし・見つけた順。
	* 閉包(mesh → material → texture)はルートの要求から ResourceManager の fan-out が辿る。
	*/
	ZNENGINE_API void CollectWorldAssetRoots(World& world, std::vector<ResourceId>& out);

	/** 資産の揃い具合。 */
	struct WorldAssetReadiness final
	{
		uint32_t total{ 0 };                // 調べたルートの数
		uint32_t ready{ 0 };                // Hard 閉包まで揃った(ReadyWithHardDeps)
		std::vector<ResourceId> pending{};  // まだ着いていない(読み込み中 / 場所の未着で待てば来る)
		std::vector<ResourceId> failed{};   // 読めなかった(待っても来ない。Play は止めずに Warning で残す)

		/** 待つものが無い(failed は待たない)。 */
		[[nodiscard]] bool IsSettled() const noexcept { return pending.empty(); }
	};

	/**
	* roots の状態を数える。`requestRoots` = 先にルート要求を出す(fire-and-forget・冪等。閉包は fan-out が辿る)。
	* `waitForRegistration` = 場所が未登録で失敗している行を「まだ着いていない」に数える(エディタ接続中 = cook-on-resolve の
	* RegisterAssetPath が後から届き、ResourceManager が自動で再キューする)。false(スタンドアロン)なら読めなかったに数える。
	* 失敗の行は、自分または Hard 閉包の失敗者の場所が未登録なら「場所の未着」とみなす。
	*/
	[[nodiscard]] ZNENGINE_API WorldAssetReadiness EvaluateAssetReadiness(
		ResourceManager& resources, Span<const ResourceId> roots, bool requestRoots, bool waitForRegistration);

	/** 理由の文(先頭 maxNames 件の資産名 = 登録済みならパス、無ければ Guid。残りは件数)。 */
	[[nodiscard]] ZNENGINE_API String DescribeAssets(const ResourceManager& resources, Span<const ResourceId> ids, uint32_t maxNames = 8);
}
