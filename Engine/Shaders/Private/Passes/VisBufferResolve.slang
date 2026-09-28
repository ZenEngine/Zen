// VisBuffer マテリアルリゾルブのエントリ(既定マテリアル)。共通処理は VisBufferResolve モジュール(テンプレート)にあり、
// ここでは「既定マテリアル」のコンピュートエントリを定義する。画素の分類(バケット毎の quad リスト + DispatchIndirect
// 引数)はエンジン側の Passes/VisBufferResolveBin.slang。グラフ由来のマテリアルは、エディタの MaterialCooker が
// 同じテンプレートに GeneratedMaterial を差し込んだ resolve CS を cook 時にコンパイルする(CsVisBufferResolveDefault と同型)。
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Shading.VisBufferResolve;
import ZnShaders.Scene.DefaultMaterial; // 既定マテリアル(両パス共有の単一定義)

[numthreads(64, 1, 1)] // = kVisBufferResolveGroupSize(16 quad)
[shader("compute")]
void CsVisBufferResolveDefault(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    VisBufferResolveComputeStage<DefaultMaterial>(groupId.x, groupThreadId.x);
}
