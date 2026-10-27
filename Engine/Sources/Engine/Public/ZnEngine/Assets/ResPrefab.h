#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnCore/Containers/Span.h>

#include <cstddef>
#include <vector>

namespace zen
{
	/**
	* Prefab 資産(Resource 層・**純 CPU データ**)。エンティティのテンプレート。
	*
	* 保持するのは **cooked のバイト列**('ZPFB' エンティティ列。値は ZTFS v2)だけで、World への実体化はしない
	* (実体化は <c>PrefabInstantiator</c>)。cooked は **ネストも上書きも解決済みのフラットなエンティティ列**
	* ── ランタイムは「参照 + 疎な差分」というオーサリングの概念を**一切知らない**(エディタに閉じる)。
	*
	* cook はネイティブの cook host(C++ の TypeInfo が形式の真実)。**シッピングで JSON を読むことはない**。
	*/
	class ResPrefab : public Resource
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.Prefab");

		/** cooked product(`PrefabProduct` blob)を開いて保持する(エンティティ列は blob 内 view)。 */
		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		/** cooked エンティティ列(PrefabInstantiator が World へ実体化する。blob 内 view)。 */
		[[nodiscard]] Span<const std::byte> CookedEntities() const noexcept { return _cooked; }

		/** cook 結果を直接与える(cooker/テスト用。合成 blob として所有する)。 */
		ZNENGINE_API void SetCookedEntities(Span<const std::byte> cooked);

	protected:
		/** 派生(ResLevel)が別の product から開いたエンティティ列を指す(blob の保持は呼び出し側が AdoptProduct する)。 */
		void SetCookedView(const Span<const std::byte> cooked) noexcept { _cooked = cooked; }

	private:
		Span<const std::byte> _cooked{}; // product blob 内 view(または SetCookedEntities の合成 blob)
	};
}
