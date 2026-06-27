#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Math/Matrix44.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;

	/**
	* 1フレームのビュー情報(描画に使う view/projection と寸法)。ViewportClient(Engine)が
	* CameraView + ビューポート寸法(aspect)から合成し、Viewport 経由で各 feature に渡す。
	* これにより Renderer(feature)は CameraView/Engine に依存しない。
	*/
	struct RenderView final
	{
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		Matrix44f viewProj{ Matrix44f::Identity };
	};

	/**
	* フレームのレンダーグラフへパスを寄与するレンダー機能。scene / UI / debug 等は対等な寄与者で、
	* フレームコンポーザが View ごとに列挙して AddPasses を呼ぶ(UI が scene を所有しない)。
	* 依存は ctor 注入で受け取る(サービスロケータは持たない)。
	*/
	class IRenderFeature
	{
	public:
		virtual ~IRenderFeature() = default;

		/**
		* このフレームのパスを追加する。color/depth は既にクリア済みのターゲット。
		* 戻り値は寄与後の最新 color ハンドル(コンポーザが次の寄与者/合成へ連結する)。
		*/
		[[nodiscard]] virtual RGTextureHandle AddPasses(
			RenderGraph& graph, const RenderView& view, RGTextureHandle color, RGTextureHandle depth) = 0;
	};
}
