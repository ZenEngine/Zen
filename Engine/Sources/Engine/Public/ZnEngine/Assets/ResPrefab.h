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
	* Prefab 資産(Resource 層・**純 CPU データ**)。エンティティのテンプレート。
	*
	* 保持するのは **cooked のバイト列**(ID駆動のタグ付きバイナリ)だけで、World への実体化はしない
	* (実体化は <c>PrefabInstantiator</c>)。cooked は **ネストも上書きも解決済みのフラットなエンティティ列**
	* ── ランタイムは「参照 + 疎な差分」というオーサリングの概念を**一切知らない**(エディタに閉じる)。
	*
	* cook はネイティブの cook host(C++ の TypeInfo が形式の真実)。**シッピングで JSON を読むことはない**。
	*/
	class ResPrefab final : public Resource
	{
	public:
		/** wire 型 ID(.znasset ヘッダ assetTypeId)。'PRFB'。C# の [AssetType(0x50524642)] と一致。 */
		static constexpr uint32_t kTypeId{ kPrefabAssetTypeId };

		[[nodiscard]] uint32_t TypeId() const noexcept override { return kTypeId; }

		/** cooked product(`PrefabProduct` blob)を開いて保持する(エンティティ列は blob 内 view)。 */
		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		/** cooked エンティティ列(PrefabInstantiator が World へ実体化する。blob 内 view)。 */
		[[nodiscard]] Span<const std::byte> CookedEntities() const noexcept { return _cooked; }

		/** cook 結果を直接与える(cooker/テスト用。合成 blob として所有する)。 */
		ZNENGINE_API void SetCookedEntities(Span<const std::byte> cooked);

	private:
		Span<const std::byte> _cooked{}; // product blob 内 view(または SetCookedEntities の合成 blob)
	};
}
