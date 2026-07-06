#pragma once
#include <ZnEngine/Entity/EntityComponent.h>

namespace zen
{
	/**
	* ローカル反射プローブ(IBL)コンポーネント。エンティティ位置(sibling TransformComponent の translation)から
	* シーンを 6 面キャプチャし、SH9 + GGX プリフィルタへ焼いてライティングのスカイ IBL を**置換**する
	* (MVP: 1 ワールドに 1 個・ブレンド無し。複数あれば最後に同期されたものが勝つ)。
	*
	* 配置/移動(= binder の再同期)でその位置に one-shot キャプチャが要求される(高コストなので毎フレームは焼かない)。
	* 描画側は Renderer の ReflectionProbeFeature、結線は RenderSceneBinder::SyncReflectionProbe。
	* デバッグ球(映り込みの可視化)は CVar r.ReflectionProbe.DebugSphere。
	*/
	ZNCLASS()
	class ZNENGINE_API ReflectionProbeComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	};
}
