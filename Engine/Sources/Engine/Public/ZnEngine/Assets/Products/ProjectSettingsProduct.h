#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <cstdint>

namespace zen
{
	/**
	* プロジェクト設定(ゲーム)product の wire 宣言(Docs/Design/GameFramework.md §3)。エディタのプロジェクト設定
	* (<Project>/Config/Game.toml)を cook 時にこの形へ焼き、固定の AssetId(ResProjectSettings::kAssetId)で
	* cooked ディレクトリへ置く。スタンドアロン起動がこれを読んで起動構成(WorldGameSettings)へ入れる。
	* 参照する Experience は Hard の依存(Imports)なので、cook の閉包に入る。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct ProjectSettingsProduct final
	{
		/** 既定の Experience(ScriptData 資産)。無効 = 指定なし。 */
		ZNPROPERTY(Field = 1)
		Guid defaultExperience{};
		/** 既定の GameRules(C# の型の正典名。空 = エンジン標準)。 */
		ZNPROPERTY(Field = 2)
		ProductStringRef defaultGameRules{};
	};
}
