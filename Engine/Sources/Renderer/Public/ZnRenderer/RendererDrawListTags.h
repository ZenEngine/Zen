#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/DrawList.h>

namespace zen
{
	/**
	* Renderer モジュールが registry から払い出す draw list タグ(定義は TranslucentPass.cpp)。
	* RenderCore の標準タグ(DrawListTags 名前空間の GBuffer 等)と同じ名前空間で公開する =
	* 呼び出し側の表記を揃えつつ、タグの追加はこのモジュール内で完結する(registry の設計意図)。
	*/
	namespace DrawListTags
	{
		/**
		* 半透明 forward(TranslucencyPass.md)。提出 = MeshFeature(将来 EffectFeature)、
		* 消費 = TranslucentPass(スカイ/雲の後・TAA 前の HDR 段)。
		* sortKey = MakeTranslucentSortKey(遠→手前+安定 ID)。PSO(premultiplied・depth read-only)は
		* packet が運ぶ(MeshMaterialBinding::forwardPipeline)。
		*/
		extern ZNRENDERER_API const DrawListTag Translucent;
		/**
		* 水面 forward(Ocean.md)。提出 = MeshFeature(MeshMaterialBinding::water)、消費 = WaterPass
		* (スカイ/雲の後・半透明の前)。深度 + velocity を書く準不透明で、CSM/雲影/クラスタライトを b2 で受ける。
		*/
		extern ZNRENDERER_API const DrawListTag Water;
	}
}
