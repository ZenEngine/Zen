#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnRenderCore/DisplayOutput.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>

namespace zen
{
	class RenderGraph;
	class RenderSystem;
	class FramePacketSet;
	struct ViewFramePacket;

	/**
	* view 1 つ(視点 + 出力サイズ + scene = ViewFramePacket)を 1 枚のオフスクリーン color へ描き、color を返す。
	* 「どう描くか」(ライティング PSO 等の技術)は `RenderSystem` から取り、input は「何をどこから描くか」
	* (scene/camera/size)だけを運ぶ。その view に付く他の入力(ピックの要求・デバッグ線・ギズモ)は packets から型で引く。ここでローカル RenderView を組み(per-view CBV を device で upload=ViewSrg)、
	* feature から DrawPacket を集約 → packet を graph フレームメモリへコピー → パス群が Span を Execute。
	* **ゲーム側の ViewportContext は読まない・書かない**: 前フレームの視点行列は描画側の ViewState が持ち、
	* ピックの要求は input から ViewState へ写す。input.scene は生存と世代を確かめてから使う(破棄済みなら空シーン)。
	*/
	[[nodiscard]] ZNRENDERINTEGRATION_API RGTextureHandle RenderViewport(
		RenderGraph& graph, RenderSystem& system, const FramePacketSet& packets, const ViewFramePacket& input);

	/** RenderViewport の出力(表示先つき)。 */
	struct ViewportRenderOutput final
	{
		RGTextureHandle color{};    // FinalColor(LDR・B8G8R8A8)。HDR 表示ではシーンの上に重ねる SDR の層(premultiplied α)
		RGTextureHandle hdrColor{}; // HDR 表示のシーン(表示リニア・1.0 = 100 nits)。SDR 表示・置き換え表示では無効
	};

	/**
	* 表示先(`display`)を指定して描く。HDR 表示ではトーンマップがピークまでの表示リニアを `hdrColor` に書き、`color` は
	* その上に重ねる層になる(合成と符号化は表示側 = DisplayCompositor)。表示先は view の永続設定ではなく窓の性質なので
	* 引数で受ける(Docs/Design/HdrOutput.md §3)。
	*/
	[[nodiscard]] ZNRENDERINTEGRATION_API ViewportRenderOutput RenderViewport(
		RenderGraph& graph, RenderSystem& system, const FramePacketSet& packets, const ViewFramePacket& input,
		const DisplayOutput& display);
}
