#pragma once
#include <ZnRenderCore/RenderCoreApi.h>

namespace zen
{
	class RenderView; // ZnRenderCore/RenderView.h(O3DE RPI::View 相当の統合 view)

	/**
	* RenderView へ DrawPacket を提出するレンダー機能(O3DE RPI 流)。scene / debug 等は対等な寄与者で、
	* フレームコンポーザが View ごとに列挙して CollectDrawPackets を呼ぶ。提出された packet は
	* view 単位の forward パスが Sort+Execute する(feature 自身は graph パスを持たない)。
	* 依存は ctor 注入で受け取る(サービスロケータは持たない)。
	* 実装クラスが DLL 公開(dllexport)されるため、基底にも DLL インターフェイスを付ける(C4275 対策)。
	*/
	class ZNRENDERCORE_API IRenderFeature
	{
	public:
		virtual ~IRenderFeature(); // out-of-line(IRenderFeature.cpp)。DLL エクスポートの実体化点を作る

		/** この view の draw list へ DrawPacket を積む(view 変換は view から読む)。 */
		virtual void CollectDrawPackets(RenderView& view) = 0;
	};
}
