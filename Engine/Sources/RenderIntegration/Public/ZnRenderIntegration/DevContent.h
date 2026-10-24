#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>

namespace zen
{
	class RenderResourceBridge;
	class RenderSystem;
	class ResourceManager;

	/**
	* dev 用の既定(fallback)マテリアル/テクスチャを合成する(**一時的**: 将来レベル/ワールドのロードに置き換える)。
	* Engine(ResourceManager への所有登録)と Renderer(MaterialSystem の fallback 宣言)を跨ぐため、
	* 結線層(本モジュール)に置く。EngineLoop(合成ルート)は PreInit で bridge 生成後に1回呼ぶだけ。
	* - テクスチャ: 手続きチェッカー柄を CPU 生成(ResourceManager 所有)。GPU 化と SRV は
	*   RenderResourceBridge 経由(Engine は Renderer を知らない規約に従う)
	* - マテリアル: 中立グレー+チェッカーを合成して所有登録(fallback 宣言/Upload は RenderSystem 側)
	* 本物のテクスチャ/マテリアルはここを通らない: cook-on-resolve(エディタが Intermediate/Cooked へ焼き、
	* SceneSync の RegisterAssetPath で guid→パスが届く)経路のみが正規のマテリアルパス。
	*/
	ZNRENDERINTEGRATION_API void CreateDevMaterialContent(
		ResourceManager& resources, RenderSystem& renderSystem, RenderResourceBridge& bridge);
}
