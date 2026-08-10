// メッシュ統計オーバーレイ(アセットプレビュー窓)。ポリゴン数/頂点数/UV チャネル数を
// S2H ミニフォントで左上へ印字し、tonemap 後の LDR シーンカラーへプリマルチプライド
// アルファで合成する(Grid と同じブレンド式)。値はパス定数で受ける(バッファ読みなし)。
// プレビュー窓は第 2 OS ウィンドウで ImGui が使えない(プロセスに 1 コンテキスト)ため、
// ビューポート内の統計表示はこの GPU 印字が正道。
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Debug.S2h;

// パス定数(b2)。C++ は生成ミラー(.g.h の gMeshStatsConstantsCB)を充填し SetPassConstants で供給する。
struct MeshStatsPassConstants
{
    uint triangleCount;  // ポリゴン数(三角形)
    uint vertexCount;    // 頂点数(cooked レンダー頂点)
    uint uvChannelCount; // UV チャネル数
    uint pad0;           // 16B 境界合わせ(生成ミラーの sizeof 一致条件)
};
ConstantBuffer<MeshStatsPassConstants> gMeshStatsConstants : register(b2);

[shader("vertex")]
FullscreenVsOut VsMeshStats(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

[shader("pixel")]
float4 PsMeshStats(FullscreenVsOut input) : SV_Target0
{
    ContextGather s2h;
    s2h_init(s2h, input.position.xy);
    s2h_setScale(s2h, 2.0);
    s2h_setCursor(s2h, float2(8, 8));
    s2h.textColor = float4(0.95, 0.95, 0.95, 0.9);

    // TRI <ポリゴン数>
    s2h_printTxt(s2h, _T, _R, _I, _SPACE);
    s2h_printInt(s2h, int(gMeshStatsConstants.triangleCount));

    // VTX <頂点数>
    s2h_printLF(s2h);
    s2h_printTxt(s2h, _V, _T, _X, _SPACE);
    s2h_printInt(s2h, int(gMeshStatsConstants.vertexCount));

    // UV <チャネル数>
    s2h_printLF(s2h);
    s2h_printTxt(s2h, _U, _V, _SPACE, _SPACE);
    s2h_printInt(s2h, int(gMeshStatsConstants.uvChannelCount));

    // グリフ外の画素は合成に寄与しない(8bit 出力で量子化 0)。ブレンドさせず棄てる。
    if (s2h.dstColor.a < 1.0 / 255.0)
    {
        discard;
    }
    return s2h.dstColor; // premultiplied(One / InvSrcAlpha 合成)
}
