// @thirdparty Begin - agfx
// 場面の形状は agfx の src/agfx/agfx_tests/tests と data/tests/golden を基に組み直した(agfx のシェーダ本体は参照していない)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
// golden 照合テストのシェーダが共有する場面の部品。

// 6 頂点の四角形(2 三角形)の角。(0,0)=左下、(1,1)=右上。
static const float2 kQuad[6] = { float2(0, 0), float2(1, 0), float2(0, 1), float2(0, 1), float2(1, 0), float2(1, 1) };

// 柱 i の基本色(赤 / 緑 / 青)。
static const float3 kPrimary[3] = { float3(1, 0, 0), float3(0, 1, 0), float3(0, 0, 1) };

// 128x128 ターゲット上の柱 i の角(NDC)。x = [-0.84375 + 0.59375i, -0.34375 + 0.59375i]、y = [-0.5, 0.5]
// = 画素 x [10 + 38i, 42 + 38i) × y [32, 96)。辺が画素境界に乗るので被覆は塗りつぶし規則に依存しない。
float2 ColumnCorner(uint column, uint corner)
{
	const float2 q = kQuad[corner];
	return float2(-0.84375 + 0.59375 * column + 0.5 * q.x, -0.5 + q.y);
}

// 画面全体を覆う四角形(6 頂点)。
float2 FullscreenCorner(uint corner)
{
	return kQuad[corner] * 2.0 - 1.0;
}
// @thirdparty End - agfx
