// SSAO(XeGTAO)のエントリポイント群。コアは XeGtao モジュール(XeGTAO 1.30 の移植)。
// パス構成: 深度プリフィルタ(view 空間深度 MIP 5 段)→ メイン GTAO(品質 4 段階)→ エッジ考慮デノイズ。
// C++ 側は Renderer/Private/SSAOPass.cpp(SSAOPass::AddPasses)。
//
// オリジナルの vaGTAO.hlsl に相当するエンジン依存層:
//  - 法線は G-Buffer(RG16F oct・ワールド空間)から読み、view 空間へ回して XeGTAO 規約(+Z 前方)に z 反転する。
//  - ノイズは Hilbert 曲線 + R2 シーケンスを in-place 生成(LUT 不使用)。
import ZnShaders.PostProcess.XeGTAO;
import ZnShaders.Core.Normal;

// パス定数(b2)。C++ は生成ミラー(Ssao.*.g.h の gSsaoConstantsCB)を充填し SetPassConstants で供給する。
// 入出力インデックスの割り当てはパスごとに異なる:
//                Prefilter                Main                    Denoise
//  input0Index   NDC 深度 SRV(D32)       作業深度 MIP SRV(R16F)  AO term SRV(R8_Uint)
//  input1Index   (未使用)                 G-Buffer 法線 SRV       エッジ SRV(R8_Unorm)
//  output0Index  作業深度 MIP0 UAV        AO term UAV             AO term 出力 UAV
//  output1Index  作業深度 MIP1 UAV        エッジ UAV              (未使用)
//  output2..4    作業深度 MIP2..4 UAV     (未使用)                (未使用)
struct SsaoPassConstants
{
    // WorldToView の回転 3x3(列優先の列 0..2、w は 0)。ワールド空間法線 → view 空間用。
    float4 viewRotCol0;
    float4 viewRotCol1;
    float4 viewRotCol2;
    GtaoConstants gtao;
    uint input0Index;
    uint input1Index;
    uint output0Index;
    uint output1Index;
    uint output2Index;
    uint output3Index;
    uint output4Index;
    uint pad0; // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
};
ConstantBuffer<SsaoPassConstants> gSsaoConstants : register(b2);

// GlobalRootSignature の静的サンプラ s0 = PointClamp(XeGTAO は point-clamp 必須)。
SamplerState gSsaoPointClampSampler : register(s0);

//----------------------------------------------------------------------------------------------------------------
// ノイズ(XeGTAO.h の HilbertIndex + vaGTAO.hlsl の SpatioTemporalNoise を移植。LUT でなく in-place 生成)

static const uint XE_HILBERT_LEVEL = 6;
static const uint XE_HILBERT_WIDTH = 1u << XE_HILBERT_LEVEL;

uint HilbertIndex(uint posX, uint posY)
{
    uint index = 0;
    for (uint curLevel = XE_HILBERT_WIDTH / 2u; curLevel > 0u; curLevel /= 2u)
    {
        const uint regionX = (posX & curLevel) > 0u ? 1u : 0u;
        const uint regionY = (posY & curLevel) > 0u ? 1u : 0u;
        index += curLevel * curLevel * ((3u * regionX) ^ regionY);
        if (regionY == 0u)
        {
            if (regionX == 1u)
            {
                posX = (XE_HILBERT_WIDTH - 1u) - posX;
                posY = (XE_HILBERT_WIDTH - 1u) - posY;
            }
            const uint temp = posX;
            posX = posY;
            posY = temp;
        }
    }
    return index;
}

// Hilbert 曲線で R2 シーケンスを駆動する(https://www.shadertoy.com/view/3tB3z3)。TAA 無しなら temporalIndex は常に 0。
float2 SpatioTemporalNoise(uint2 pixCoord, uint temporalIndex)
{
    uint index = HilbertIndex(pixCoord.x, pixCoord.y);
    index += 288u * (temporalIndex % 64u); // XE_HILBERT_LEVEL 6 での経験的な良値
    // R2 シーケンス(http://extremelearning.com.au/unreasonable-effectiveness-of-quasirandom-sequences/)
    return frac(0.5 + float(index) * float2(0.75487766624669276005, 0.5698402909980532659114));
}

//----------------------------------------------------------------------------------------------------------------
// 法線ロード(エンジン固有: G-Buffer の oct 符号化ワールド法線 → XeGTAO 規約の view 空間法線)。
// oct デコードは Core.Normal.OctDecode(G-Buffer 書き込みの OctEncode と対)。

float3 LoadViewspaceNormal(int2 pos)
{
    DescriptorHandle<Texture2D<float4>> normalHandle = (DescriptorHandle<Texture2D<float4>>)gSsaoConstants.input1Index;
    Texture2D<float4> normalTex = normalHandle;
    const float3 worldNormal = OctDecode(normalTex.Load(int3(pos, 0)).xy);

    // ワールド → Zen view 空間(回転のみ: n_view = R * n_world = col0*x + col1*y + col2*z)。
    float3 viewNormal = gSsaoConstants.viewRotCol0.xyz * worldNormal.x
                      + gSsaoConstants.viewRotCol1.xyz * worldNormal.y
                      + gSsaoConstants.viewRotCol2.xyz * worldNormal.z;

    // Zen の view 空間は右手系(-Z 前方)、XeGTAO は +Z 前方を仮定するため z を反転する。
    viewNormal.z = -viewNormal.z;
    return viewNormal;
}

//----------------------------------------------------------------------------------------------------------------
// パス 1: 深度プリフィルタ。1 スレッドが 2x2 を処理し 16x16 ブロックを担う。
// Dispatch: ((width + 15) / 16, (height + 15) / 16, 1)

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsaoPrefilterDepths(uint2 dispatchThreadId : SV_DispatchThreadID, uint2 groupThreadId : SV_GroupThreadID)
{
    DescriptorHandle<Texture2D<float>> srcDepthHandle = (DescriptorHandle<Texture2D<float>>)gSsaoConstants.input0Index;
    Texture2D<float> srcDepth = srcDepthHandle;
    DescriptorHandle<RWTexture2D<float>> outMip0Handle = (DescriptorHandle<RWTexture2D<float>>)gSsaoConstants.output0Index;
    RWTexture2D<float> outMip0 = outMip0Handle;
    DescriptorHandle<RWTexture2D<float>> outMip1Handle = (DescriptorHandle<RWTexture2D<float>>)gSsaoConstants.output1Index;
    RWTexture2D<float> outMip1 = outMip1Handle;
    DescriptorHandle<RWTexture2D<float>> outMip2Handle = (DescriptorHandle<RWTexture2D<float>>)gSsaoConstants.output2Index;
    RWTexture2D<float> outMip2 = outMip2Handle;
    DescriptorHandle<RWTexture2D<float>> outMip3Handle = (DescriptorHandle<RWTexture2D<float>>)gSsaoConstants.output3Index;
    RWTexture2D<float> outMip3 = outMip3Handle;
    DescriptorHandle<RWTexture2D<float>> outMip4Handle = (DescriptorHandle<RWTexture2D<float>>)gSsaoConstants.output4Index;
    RWTexture2D<float> outMip4 = outMip4Handle;

    XeGTAO_PrefilterDepths16x16(dispatchThreadId, groupThreadId, gSsaoConstants.gtao,
        srcDepth, gSsaoPointClampSampler, outMip0, outMip1, outMip2, outMip3, outMip4);
}

//----------------------------------------------------------------------------------------------------------------
// パス 2: メイン GTAO。品質(スライス数, スライスあたりステップ数)ごとにエントリを分ける。
// Dispatch: ((width + 7) / 8, (height + 7) / 8, 1)

void SsaoMain(uint2 pixCoord, float sliceCount, float stepsPerSlice)
{
    DescriptorHandle<Texture2D<float>> depthHandle = (DescriptorHandle<Texture2D<float>>)gSsaoConstants.input0Index;
    Texture2D<float> workingDepth = depthHandle;
    DescriptorHandle<RWTexture2D<uint>> aoHandle = (DescriptorHandle<RWTexture2D<uint>>)gSsaoConstants.output0Index;
    RWTexture2D<uint> outWorkingAOTerm = aoHandle;
    DescriptorHandle<RWTexture2D<float>> edgesHandle = (DescriptorHandle<RWTexture2D<float>>)gSsaoConstants.output1Index;
    RWTexture2D<float> outWorkingEdges = edgesHandle;


    // 近接クランプ: 実効半径(ワールド)が視距離に対して大きいと、スクリーン空間の探索半径が
    // 視野の大半を覆って XeGTAO が全遮蔽(AO≈0)へ崩壊する(近接した壁/パネルが真っ黒になる)。
    // 実効半径を「視距離の 50%」までに制限する — 遠方(viewZ ≥ 2×radius)は従来と完全一致し、
    // 近接だけ半径が距離に追従して縮む(AO はスケール相対なので見た目も自然)。
    GtaoConstants consts = gSsaoConstants.gtao;
    const float pixelViewZ = workingDepth.Load(int3(pixCoord, 0)); // mip0 = view 空間深度(プリフィルタ済み)
    consts.EffectRadius = min(consts.EffectRadius, pixelViewZ * 0.5);
    XeGTAO_MainPass(pixCoord, sliceCount, stepsPerSlice,
        SpatioTemporalNoise(pixCoord, uint(gSsaoConstants.gtao.NoiseIndex)),
        LoadViewspaceNormal(int2(pixCoord)),
        consts, workingDepth, gSsaoPointClampSampler, outWorkingAOTerm, outWorkingEdges);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsaoMainLow(uint2 pixCoord : SV_DispatchThreadID)
{
    SsaoMain(pixCoord, 1, 2);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsaoMainMedium(uint2 pixCoord : SV_DispatchThreadID)
{
    SsaoMain(pixCoord, 2, 2);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsaoMainHigh(uint2 pixCoord : SV_DispatchThreadID)
{
    SsaoMain(pixCoord, 3, 3);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsaoMainUltra(uint2 pixCoord : SV_DispatchThreadID)
{
    SsaoMain(pixCoord, 9, 3);
}

//----------------------------------------------------------------------------------------------------------------
// パス 3: デノイズ。1 スレッドが水平 2 ピクセルを処理する。
// Dispatch: ((width + 15) / 16, (height + 7) / 8, 1)

void SsaoDenoise(uint2 dispatchThreadId, bool finalApply)
{
    DescriptorHandle<Texture2D<uint>> aoHandle = (DescriptorHandle<Texture2D<uint>>)gSsaoConstants.input0Index;
    Texture2D<uint> sourceAOTerm = aoHandle;
    DescriptorHandle<Texture2D<float>> edgesHandle = (DescriptorHandle<Texture2D<float>>)gSsaoConstants.input1Index;
    Texture2D<float> sourceEdges = edgesHandle;
    DescriptorHandle<RWTexture2D<uint>> outputHandle = (DescriptorHandle<RWTexture2D<uint>>)gSsaoConstants.output0Index;
    RWTexture2D<uint> output = outputHandle;

    const uint2 pixCoordBase = dispatchThreadId * uint2(2, 1);
    XeGTAO_Denoise(pixCoordBase, gSsaoConstants.gtao, sourceAOTerm, sourceEdges, gSsaoPointClampSampler, output, finalApply);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsaoDenoise(uint2 dispatchThreadId : SV_DispatchThreadID)
{
    SsaoDenoise(dispatchThreadId, false);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsSsaoDenoiseLast(uint2 dispatchThreadId : SV_DispatchThreadID)
{
    SsaoDenoise(dispatchThreadId, true);
}
