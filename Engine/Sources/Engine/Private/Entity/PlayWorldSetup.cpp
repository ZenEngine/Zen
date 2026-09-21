#include <ZnEngine/Entity/PlayWorldSetup.h>
#include <ZnEngine/Entity/World.h>

namespace zen
{
	std::vector<EntityHandleRemap> PopulatePlayWorld(
		World& gameWorld, const World& editorWorld, const InplaceFunction<void(World&)>& registerAndInitialize,
		std::vector<ComponentHandleRemap>* outComponents)
	{
		// 複製先は空の World を渡す契約(サブシステムが立つ前に存在したエンティティは OnEntityReady を取り逃す)。
		if (registerAndInitialize)
		{
			registerAndInitialize(gameWorld); // 1. サブシステム(登録+初期化)
		}
		return CloneWorld(editorWorld, gameWorld, outComponents); // 2. 複製(NotifyEntityReady が全サブシステムへ届く)
	}
}
