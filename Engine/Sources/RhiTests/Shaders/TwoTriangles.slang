// @thirdparty Begin - agfx
// 2 三角形の場面は agfx の src/agfx/agfx_tests/tests/mesh_common.cpp / pipeline_cache_common.cpp と data/tests/golden を基に
// 組み直した(agfx のシェーダ本体は参照していない。位置と頂点色は golden の画素解析から再構成した)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
// MeshDraw.slang / Pipeline.slang が共有する場面の部品(import TwoTriangles;)。

// 三角形 g の頂点(NDC)。左 = (-0.5,0.8) (-0.9,-0.8) (-0.1,-0.8)、右 = 左 + (1,0)。
static const float2 kTwoTriangles[2][3] = {
	{ float2(-0.5, 0.8), float2(-0.9, -0.8), float2(-0.1, -0.8) },
	{ float2( 0.5, 0.8), float2( 0.1, -0.8), float2( 0.9, -0.8) },
};

// 色セット s の頂点色: 0 = 上 青 / 左下 赤 / 右下 緑、1 = 上 シアン / 左下 黄 / 右下 マゼンタ。
static const float3 kTwoTrianglePalette[2][3] = {
	{ float3(0, 0, 1), float3(1, 0, 0), float3(0, 1, 0) },
	{ float3(0, 1, 1), float3(1, 1, 0), float3(1, 0, 1) },
};
// @thirdparty End - agfx
