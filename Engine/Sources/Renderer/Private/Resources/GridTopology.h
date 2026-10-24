#pragma once
#include <ZnRenderer/TerrainRenderResource.h> // kTerrainRender*(固定格子の寸法定数)
#include <ZnMeshCook/RenderMesh.h>

namespace zen
{
	/**
	* 固定格子の共有トポロジ(32×32 パッチ × 9×9 頂点 = 1024 meshlet × 81v/128t、lodCount=1、cullInfo なし、
	* cone=127 で無効)。頂点は**ダミー**(実頂点は Terrain/Ocean の頂点生成 CS が per-node バッファへ書き、
	* MeshInstance の頂点 SRV 差し替えで読ませる)。meshlet 球は xz が正確(パッチ矩形 + xzPad)・y は
	* [minY, maxY](共有のため per-node にできない)。
	* @param spacing        頂点間隔(m)。ノード辺長 = spacing × patchesPerSide × 8
	* @param xzPad          xz 方向の膨張(海洋の横変位 Dmax。地形は 0)
	* @param patchesPerSide 1 辺のパッチ数(既定 32 = 256 quad/辺)。海洋の水平線スカートのように
	*                       平坦な板は小さくしてよい(三角形数は 2 乗で効く)
	*/
	RenderMeshData BuildGridTopology(float spacing, float minY, float maxY, float xzPad,
		uint32_t patchesPerSide = kTerrainRenderPatchesPerSide);
}
