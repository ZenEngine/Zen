// VisBuffer マテリアルリゾルブのエントリ群。共通処理は VisBufferResolve モジュール(テンプレート)にあり、
// ここでは**タイルクアッド VS**・分類 CS・「既定マテリアル」のピクセルエントリを定義する。
// グラフ由来のマテリアルは、エディタの MaterialCooker が同じテンプレートに GeneratedMaterial を
// 差し込んだ resolve PS を cook 時にコンパイルする(PsVisBufferResolveDefault と同型)。
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Shading.VisBufferResolve;
import ZnShaders.Scene.DefaultMaterial; // 既定マテリアル(両パス共有の単一定義)

// **タイル分類 CS**: 1 グループ = 1 タイル(8x8px)。本体はモジュール(cbuffer と同居)。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsVisBufferClassify(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint3 dtid : SV_DispatchThreadID)
{
    VisBufferClassifyStage(groupId, gtid, dtid);
}

// **タイルクアッド VS**(1 インスタンス = 1 タイル。マスクに自バケットが無ければ NaN で棄却)。
// 本体はモジュール。出力署名は旧フルスクリーン VS と同一 = cook 済み resolve PS と互換。
[shader("vertex")]
VisBufferResolveVsOut VsVisBufferResolve(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    return VisBufferResolveTileVertexStage(vertexId, instanceId);
}


[shader("pixel")]
GBufferOut PsVisBufferResolveDefault(VisBufferResolveVsOut input)
{
    return VisBufferResolvePixelStage<DefaultMaterial>(input);
}
