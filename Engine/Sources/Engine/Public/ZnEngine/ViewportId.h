#pragma once
#include <ZnCore/Containers/SlotMap.h>

namespace zen
{
	class ViewportContext;

	// ViewportContext を指す安定ハンドル(index+version)。dod::slot_map のキー。
	// ViewportContext は型タグとしてのみ使うので前方宣言で足りる。
	using ViewportId = dod::slot_map_key64<ViewportContext>;

	// ViewportContext のレジストリ(注入・非シングルトン)。EngineLoop 等が所有する。
	using ViewportContextRegistry = dod::slot_map<ViewportContext>;
}
