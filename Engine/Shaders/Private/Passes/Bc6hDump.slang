// テスト/検証用のダンプ。Texture2DArray の 1 面を float4 のまま raw バッファへ書き出す
// (BC6H SRV の Load はハードウェアデコード済みの値を返す = 圧縮往復の CPU 比較に使う。
//  RGBA16F ソースにも同じ entry を使う)。
//
// **Bc6hCompress.slang とはファイルを分けてある**: パス定数のスロットはルートシグネチャに
// b2 の 1 本しかなく、1 ファイルに 2 パスを同居させると両方が b2 を名乗って重複警告になる。
// エントリポイント単位のコンパイルなので実害は出ないが、両方を参照するエントリを足した瞬間に
// 静かに壊れる。パスごとにファイルを分けるのが規約。

struct Bc6hDumpConstants
{
    uint sourceSrv;   // Texture2DArray<float4>(BC6H でも RGBA16F でもよい)
    uint outputUav;   // raw: float4 × sizePerSide²
    uint sizePerSide;
    uint face;
};
ConstantBuffer<Bc6hDumpConstants> gBc6hDump : register(b2);

[numthreads(8, 8, 1)]
[shader("compute")]
void CsBc6hDump(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 coord = dispatchThreadId.xy;
    if (any(coord >= gBc6hDump.sizePerSide))
    {
        return;
    }
    Texture2DArray<float4> source = (DescriptorHandle<Texture2DArray<float4>>)gBc6hDump.sourceSrv;
    RWByteAddressBuffer output = (DescriptorHandle<RWByteAddressBuffer>)gBc6hDump.outputUav;
    const float4 value = source.Load(int4(int2(coord), int(gBc6hDump.face), 0));
    const uint offset = (coord.y * gBc6hDump.sizePerSide + coord.x) * 16;
    output.Store4(offset, uint4(asuint(value.x), asuint(value.y), asuint(value.z), asuint(value.w)));
}
