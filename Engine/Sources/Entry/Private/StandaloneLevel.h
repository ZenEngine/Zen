#pragma once
#include <ZnCore/Containers/StringView.h>
#include <ZnCore/Strings/String.h> // StringView(= Utf8StringView)

namespace zen
{
	class ResourceManager;
	class World;

	/**
	* スタンドアロン起動(エディタ未接続)のアセット供給。エディタ経路では SceneSync の RegisterAssetPath push が
	* Guid → パスを供給するが、スタンドアロンでは自前で張る:
	*   1. <Project>/Assets 配下の source(.znasset)を全登録(cooker の無い型はこれで読める)
	*   2. <Project>/Intermediate/Cooked 配下の product(<guid>.znasset)を後から登録(後着優先 = cooked が勝つ)
	* 配布ビルドでは 2 を cook manifest に置き換える(供給の差し替え点は ResourceManager::RegisterAssetPath)。
	*/
	void RegisterProjectAssets(ResourceManager& resources);

	/**
	* `--level=<identity>` のレベルを World へ実体化する。identity は
	*   - 仮想パス: "/Game/Sponza/PL_Sponza"(先頭の /Game は省略可・拡張子 .znasset は省略可)
	*   - Guid: "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx"(Guid::ToString と同じレイアウト)
	* のどちらか。cooked(Intermediate/Cooked/<guid>.znasset)が無ければエラーログを出して何も置かない
	* (ランタイムは cook しない。エディタか `zen cook --runtime` で先に焼く)。
	* @return 実体化したエンティティがあれば true。
	*/
	bool SpawnStartupLevel(World& world, ResourceManager& resources, StringView levelIdentity);
}
