#pragma once
#include <ZnCore/Math/Matrix44.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	/**
	* シャドウ深度/距離パスの共有ヘルパ(CSM・スポット・ポイントが使う)。
	*
	* packet は MeshFeature が ShadowDepth リストへ「洗い済み」(pipeline 無効/viewConstants=0)で提出する。
	* パス先頭で depth-only PSO とライト viewProj を **一度だけ** 設定する規約
	* (DrawPacket::Execute は pipeline 無効/viewConstants=0 をスキップするので pass 側設定が生きる)。
	*/

	/**
	* シャドウビュー 1 枚ぶんの per-view 定数(b1 = ライト viewProj)を transient で確保し VA を返す。
	* CSM・スポット・ポイント面で共有する。
	*/
	[[nodiscard]] rhi::GpuVirtualAddress AllocateShadowViewConstants(rhi::Device& device, const Matrix44f& viewProj);
}
