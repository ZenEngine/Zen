#pragma once
#include <ZnEngine/EngineApi.h>

namespace zen
{
	class ResourceManager;

	/**
	* Engine 組み込みの Resource 型(Material/Texture/StaticMesh)を登録する。
	* 合成ルート(EngineLoop 等)が ResourceManager 生成直後に呼ぶ。static 自己登録は使わない
	* (初期化順・DLL 境界の罠回避)。ResourceManager 本体は具象型を知らない(型追加はここだけ)。
	*/
	ZNENGINE_API void RegisterEngineResourceTypes(ResourceManager& resources);
}
