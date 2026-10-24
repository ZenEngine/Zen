// @thirdparty Begin - agfx
// レンダーパスのロード/クリア動作・サブリソースへの描画の場面は agfx の src/agfx/agfx_tests/tests/pass_actions_common.cpp /
// subresource_common.cpp と data/tests/golden を基に組み直した(agfx のシェーダ本体は参照していない。頂点はテストの記述と
// golden の画素解析から再構成した)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE

// 32 バイト: float4 color; uint fullscreen; float depth; uint pad0, pad1;(C++ 側 PassActionPush と一致)
cbuffer PassActionPushConstants : register(b0)
{
	float4 passActionColor;
	uint passActionFullscreen;
	float passActionDepth;
	uint passActionPad0;
	uint passActionPad1;
};

// fullscreen = 0: 中央の三角形 NDC (0, 0.7) / (0.6, -0.6) / (-0.6, -0.6)(周囲に元の内容が残る)。
// fullscreen = 1: ビューポート全体を覆う三角形 (-1,-1) / (-1,3) / (3,-1)。
[shader("vertex")]
float4 VsPassAction(uint id : SV_VertexID) : SV_Position
{
	const float2 centered[3] = { float2(0.0, 0.7), float2(0.6, -0.6), float2(-0.6, -0.6) };
	const float2 full[3] = { float2(-1.0, -1.0), float2(-1.0, 3.0), float2(3.0, -1.0) };
	const float2 p = passActionFullscreen != 0 ? full[id] : centered[id];
	return float4(p, passActionDepth, 1.0);
}

[shader("pixel")]
float4 PsPassAction() : SV_Target0
{
	return passActionColor;
}
// @thirdparty End - agfx
