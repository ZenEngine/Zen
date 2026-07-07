#pragma once
#include <ZnRenderCore/DrawPacket.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;

	/**
	* シャドウ深度/距離パスの共有ヘルパ(CSM・スポット・ポイントが使う)。
	*
	* 単一 DrawItem の DrawPacket ではビューごとに PSO/b1 を差し替えるため G-Buffer packet の複製が
	* 不可避。ここに複製 + パス側 set-once の規約を集約する(旧: 各シャドウ経路で個別に手書きしていた)。
	*/

	/**
	* G-Buffer 用に収集済みの packet を graph フレームメモリへ複製し、pipeline と viewConstants を
	* 無効化して返す。パス先頭で depth-only PSO とライト viewProj を **一度だけ** 設定する規約
	* (DrawPacket::Execute は pipeline 無効/viewConstants=0 をスキップするので pass 側設定が生きる)。
	*/
	[[nodiscard]] Span<DrawPacket> CloneShadowPackets(RenderGraph& graph, Span<const DrawPacket> source);

	/**
	* シャドウビュー 1 枚ぶんの per-view 定数(b1 = ライト viewProj)を transient で確保し VA を返す。
	* CSM・スポット・ポイント面で共有する。
	*/
	[[nodiscard]] rhi::GpuVirtualAddress AllocateShadowViewConstants(rhi::Device& device, const Matrix44f& viewProj);
}
