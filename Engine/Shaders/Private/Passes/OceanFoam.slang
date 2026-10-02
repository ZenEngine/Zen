// **FFT 海洋: foam(白波)の移流付き時間蓄積 CS**(Docs/Design/Ocean.md §2)。
// ドメイン = **ワールド固定のクリップマップ窓**(2048² R16F ping-pong。辺長 coverage(m)、origin はテクセル整列で
// カメラ追従)。テクセル→ワールドの対応はトロイダル: uv = world / coverage(wrap)なので窓が動いても
// 既存テクセルは同じワールド位置を保ち、窓に入ってきたテクセルだけ履歴なし(source から再スタート)。
// 4 カスケードの合成 Jacobian は L0 周期ではない(L1〜L3 が非整数比)ので周期テクスチャには蓄積できない = この設計。
// 毎フレーム(テクセルのワールド位置 w で):
//   1. セミラグランジュ移流: 前フレーム窓の中の w - v·dt を読む(v = 4 カスケード合成の表面水平速度。スペクトル厳密)
//   2. 指数減衰: × exp2(-decayRate·dt)
//   3. 発生 source: J = (1+Σdxx)(1+Σdzz) - (Σdxz)² から pow((thr-J)/soft, sharpen) × crest 重み
// resetFlag = 1(解像度/スペクトル変更)は履歴を捨てて source のみから再スタート。dt = 0(時間停止)は
// 前フレームをそのまま保持する(移流 0・減衰 1・source 0)。
// CsOceanFoamMip: R16F の 2×2 平均(遠景のプリフィルタ。coverage の平均は物理的に正しい縮小)。
import ZnShaders.Shading.OceanFoamModel; // OceanFoamSource(蓄積 CS と表示側の瞬時値で共有)

struct OceanFoamConstants
{
    uint foamPrevSrv;     // Texture2D<float>(前フレーム)
    uint foamUav;         // RWTexture2D<float>(今フレーム)
    uint velocitySrv0;    // Texture2D<float2> 表面水平速度(カスケード 0〜2。3 は下の velocitySrv3)(λ 済み m/s。合成して移流 = 中・細波が作った泡もその波と一緒に動く)
    uint dispSrv0;        // displacement ×3(w = ∂Dx/∂z·λ、y = h·A)
    uint dispSrv1;
    uint dispSrv2;
    uint derivsSrv0;      // derivs カスケード 0〜2(3 は下の derivsSrv3。zw = ∂Dx/∂x·λ, ∂Dz/∂z·λ)
    uint derivsSrv1;
    uint derivsSrv2;
    uint foamResolution;  // 2048
    uint resetFlag;       // 1 = 履歴を捨てて source から再スタート
    uint mipSrv;          // CsOceanFoamMip: 上位 mip
    uint mipUav;          // CsOceanFoamMip: 出力 mip
    uint mipSize;
    float dt;             // 秒(クランプ済み。0 = 保持)
    float coverage;       // 窓の辺長(m)
    float invCoverage;
    float texel;          // coverage / foamResolution
    float originX;        // 今フレームの窓 origin(テクセル整列)
    float originZ;
    float prevOriginX;    // 前フレームの窓 origin(履歴の有効範囲)
    float prevOriginZ;
    float invPatch0;
    float invPatch1;
    float invPatch2;
    float foamThreshold;  // J < thr で発生
    float foamSoftness;
    float sharpen;        // source の非線形化指数(発生域を細くする)
    float decayRate;      // exp2 減衰(1/s)
    float gainRate;       // source の蓄積速度(1/s)
    float crestBias;      // crest 重みの下駄(0.4 = 高さ 0 で 4 割)
    float invHeightBound; // 1 / Hmax(crest 正規化)
    float sourceMip0;     // source 用のカスケード別 mip = log2(foam テクセル / texel_c)(細かいカスケードの点サンプル
    float sourceMip1;     //   エイリアスを避ける。負なら 0)
    float sourceMip2;
    uint velocitySrv1;
    uint velocitySrv2;
    uint velocitySrv3;    // カスケード 3(うねり)
    uint dispSrv3;
    uint derivsSrv3;
    float invPatch3;
    float sourceMip3;
    uint _pad0;
    uint _pad1;
};
ConstantBuffer<OceanFoamConstants> gOceanFoam : register(b2);

SamplerState gOceanFoamLinearWrap : register(s3); // GlobalRootSignature 静的サンプラ(LinearWrap)

[numthreads(8, 8, 1)]
[shader("compute")]
void CsOceanFoamSim(uint3 dtid : SV_DispatchThreadID)
{
    const uint res = gOceanFoam.foamResolution;
    if (dtid.x >= res || dtid.y >= res)
    {
        return;
    }
    // テクセル → ワールド(トロイダル)。texel 中心 c = (i+0.5)·texel は世界座標 mod coverage の代表で、
    // 今の窓 [origin, origin+coverage) の中の同値点が w。
    const float2 center = (float2(dtid.xy) + 0.5) * gOceanFoam.texel;
    const float2 origin = float2(gOceanFoam.originX, gOceanFoam.originZ);
    const float2 world = origin + (center - origin) - floor((center - origin) * gOceanFoam.invCoverage) * gOceanFoam.coverage;

    Texture2D<float2> velocity0 = (DescriptorHandle<Texture2D<float2>>)gOceanFoam.velocitySrv0;
    Texture2D<float2> velocity1 = (DescriptorHandle<Texture2D<float2>>)gOceanFoam.velocitySrv1;
    Texture2D<float2> velocity2 = (DescriptorHandle<Texture2D<float2>>)gOceanFoam.velocitySrv2;
    Texture2D<float2> velocity3 = (DescriptorHandle<Texture2D<float2>>)gOceanFoam.velocitySrv3;
    Texture2D<float> foamPrev = (DescriptorHandle<Texture2D<float>>)gOceanFoam.foamPrevSrv;
    RWTexture2D<float> foamNext = (DescriptorHandle<RWTexture2D<float>>)gOceanFoam.foamUav;

    // ---- 1. 移流 + 2. 減衰(前フレーム窓の内側だけ履歴あり。境界 1 テクセルは bilinear の反対側混入を避けて除外)----
    float foam = 0.0;
    if (gOceanFoam.resetFlag == 0)
    {
        const float2 vel = velocity0.SampleLevel(gOceanFoamLinearWrap, world * gOceanFoam.invPatch0, 0.0)
            + velocity1.SampleLevel(gOceanFoamLinearWrap, world * gOceanFoam.invPatch1, 0.0)
            + velocity2.SampleLevel(gOceanFoamLinearWrap, world * gOceanFoam.invPatch2, 0.0)
            + velocity3.SampleLevel(gOceanFoamLinearWrap, world * gOceanFoam.invPatch3, 0.0);
        const float2 prevWorld = world - vel * gOceanFoam.dt;
        const float2 prevRel = prevWorld - float2(gOceanFoam.prevOriginX, gOceanFoam.prevOriginZ);
        const float margin = gOceanFoam.texel;
        if (all(prevRel >= margin) && all(prevRel <= gOceanFoam.coverage - margin))
        {
            foam = foamPrev.SampleLevel(gOceanFoamLinearWrap, prevWorld * gOceanFoam.invCoverage, 0.0);
            foam *= exp2(-gOceanFoam.decayRate * gOceanFoam.dt);
        }
    }

    // ---- 3. source(4 カスケード合成場の Jacobian)----
    Texture2D<float4> disp0 = (DescriptorHandle<Texture2D<float4>>)gOceanFoam.dispSrv0;
    Texture2D<float4> disp1 = (DescriptorHandle<Texture2D<float4>>)gOceanFoam.dispSrv1;
    Texture2D<float4> disp2 = (DescriptorHandle<Texture2D<float4>>)gOceanFoam.dispSrv2;
    Texture2D<float4> disp3 = (DescriptorHandle<Texture2D<float4>>)gOceanFoam.dispSrv3;
    Texture2D<float4> derivs0 = (DescriptorHandle<Texture2D<float4>>)gOceanFoam.derivsSrv0;
    Texture2D<float4> derivs1 = (DescriptorHandle<Texture2D<float4>>)gOceanFoam.derivsSrv1;
    Texture2D<float4> derivs2 = (DescriptorHandle<Texture2D<float4>>)gOceanFoam.derivsSrv2;
    Texture2D<float4> derivs3 = (DescriptorHandle<Texture2D<float4>>)gOceanFoam.derivsSrv3;
    const float4 dp0 = disp0.SampleLevel(gOceanFoamLinearWrap, world * gOceanFoam.invPatch0, gOceanFoam.sourceMip0);
    const float4 dp1 = disp1.SampleLevel(gOceanFoamLinearWrap, world * gOceanFoam.invPatch1, gOceanFoam.sourceMip1);
    const float4 dp2 = disp2.SampleLevel(gOceanFoamLinearWrap, world * gOceanFoam.invPatch2, gOceanFoam.sourceMip2);
    const float4 dp3 = disp3.SampleLevel(gOceanFoamLinearWrap, world * gOceanFoam.invPatch3, gOceanFoam.sourceMip3);
    const float4 dv0 = derivs0.SampleLevel(gOceanFoamLinearWrap, world * gOceanFoam.invPatch0, gOceanFoam.sourceMip0);
    const float4 dv1 = derivs1.SampleLevel(gOceanFoamLinearWrap, world * gOceanFoam.invPatch1, gOceanFoam.sourceMip1);
    const float4 dv2 = derivs2.SampleLevel(gOceanFoamLinearWrap, world * gOceanFoam.invPatch2, gOceanFoam.sourceMip2);
    const float4 dv3 = derivs3.SampleLevel(gOceanFoamLinearWrap, world * gOceanFoam.invPatch3, gOceanFoam.sourceMip3);
    const float dxx = dv0.z + dv1.z + dv2.z + dv3.z;
    const float dzz = dv0.w + dv1.w + dv2.w + dv3.w;
    const float dxz = dp0.w + dp1.w + dp2.w + dp3.w;
    const float height = dp0.y + dp1.y + dp2.y; // 波頭判定は風波のみ(うねり = カスケード 3 は砕けない)
    const float jacobian = (1.0 + dxx) * (1.0 + dzz) - dxz * dxz;
    // 波頭優先(高い水面ほど砕けやすい)込みの発生式。表示側の瞬時値と同じ関数を通す。
    const float source = OceanFoamSource(jacobian, height, gOceanFoam.foamThreshold, gOceanFoam.foamSoftness,
        gOceanFoam.sharpen, gOceanFoam.crestBias, gOceanFoam.invHeightBound);

    foam = min(foam + source * gOceanFoam.gainRate * gOceanFoam.dt, 1.0);
    foamNext[dtid.xy] = foam;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsOceanFoamMip(uint3 dtid : SV_DispatchThreadID)
{
    const uint size = gOceanFoam.mipSize;
    if (dtid.x >= size || dtid.y >= size)
    {
        return;
    }
    Texture2D<float> src = (DescriptorHandle<Texture2D<float>>)gOceanFoam.mipSrv;
    RWTexture2D<float> dst = (DescriptorHandle<RWTexture2D<float>>)gOceanFoam.mipUav;
    const int2 s = int2(dtid.xy) * 2;
    dst[dtid.xy] = 0.25 * (src.Load(int3(s, 0)) + src.Load(int3(s + int2(1, 0), 0))
        + src.Load(int3(s + int2(0, 1), 0)) + src.Load(int3(s + int2(1, 1), 0)));
}
