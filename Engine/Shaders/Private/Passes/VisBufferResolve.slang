// VisBuffer マテリアルリゾルブのエントリ(既定マテリアル)。共通処理は VisBufferResolve モジュール(テンプレート)にあり、
// ここでは「既定マテリアル」のコンピュートエントリを定義する。画素の分類(バケット毎の quad リスト + DispatchIndirect
// 引数)はエンジン側の Passes/VisBufferResolveBin.slang。グラフ由来のマテリアルは、エディタの MaterialCooker が
// 同じテンプレートに GeneratedMaterial を差し込んだ resolve CS を cook 時にコンパイルする(CsVisBufferResolveDefault と同型)。
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Shading.VisBufferResolve;
import ZnShaders.Scene.DefaultMaterial; // 既定マテリアル(両パス共有の単一定義)
import ZnShaders.Scene.GBufferTestMaterials; // テスト専用(RendererTests)の G-Buffer3 / Unlit 検証材

[numthreads(64, 1, 1)] // = kVisBufferResolveGroupSize(16 quad)
[shader("compute")]
void CsVisBufferResolveDefault(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    VisBufferResolveComputeStage<DefaultMaterial>(groupId.x, groupThreadId.x);
}

// ---- テスト専用(RendererTests)。G-Buffer3(エミッシブ + マテリアル AO)と Unlit の印のリゾルブ側の書き込み検証 ----
[numthreads(64, 1, 1)]
[shader("compute")]
void CsVisBufferResolveEmissiveAoTest(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    VisBufferResolveComputeStage<GBufferTestEmissiveAoMaterial>(groupId.x, groupThreadId.x);
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsVisBufferResolveUnlitTest(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    VisBufferResolveComputeStage<GBufferTestUnlitMaterial>(groupId.x, groupThreadId.x);
}

// 頂点カラー / UV1 の結線(VertexColorUv1.md)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsVisBufferResolveVertexAttributesTest(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    VisBufferResolveComputeStage<GBufferTestVertexAttributesMaterial>(groupId.x, groupThreadId.x);
}

// 範囲・乱数・露出(MaterialObjectContext.md O2〜O4)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsVisBufferResolveObjectBoundsRandomTest(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    VisBufferResolveComputeStage<GBufferTestObjectBoundsRandomMaterial>(groupId.x, groupThreadId.x);
}

// オブジェクトの行列(MaterialObjectContext.md O1)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsVisBufferResolveObjectContextTest(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    VisBufferResolveComputeStage<GBufferTestObjectContextMaterial>(groupId.x, groupThreadId.x);
}
