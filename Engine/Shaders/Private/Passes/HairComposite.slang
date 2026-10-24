// 髪(ストランド)の合成(Docs/Design/StrandHair.md §4.4 / §4.5)。エンジン専用。
// ラスタの出力(HairColor: rgb = α 乗算済みの色の合成 / a = 累積透過率、HairDepth: 視点距離)をシーンへ移す。
//   PsHairCompositeColor   : SceneColor = SceneColor × a + rgb(ブレンド: src One / dst SrcAlpha)。髪の無い画素は discard。
//   PsHairCompositeDepth   : HairDepth のある画素だけ、SceneDepth(reverse-Z)へ深度を書く(色は書かない)。
//                            ラスタが不透明より奥の断片を捨てているので、髪の深度は常に元の深度より手前。
//   PsHairCompositeVelocity: HairDepth のある画素だけ、速度(UV 差分)を書く。髪の深度の位置を「インスタンスの剛体の動き +
//                            カメラの動き」で前フレームへ戻す(毛ごとの動き = シミュレーションが入るまでの形)。
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Core.View; // UvToNdc / ScreenVelocityFromReprojection

struct HairCompositeConstants
{
    float4x4 clipToCurClip;  // ジッタ入りの現クリップ → ジッタ無しの現クリップ(速度だけが使う)
    float4x4 clipToPrevClip; // ジッタ入りの現クリップ → 前フレームのクリップ(インスタンスの動き込み)

    uint colorSrv;           // Texture2D<float4>(HairColor)
    uint depthSrv;           // Texture2D<float>(HairDepth。視点距離。0 = 書かない)
    float depthLinearizeMul; // viewZ = mul / (add − depth) の逆: depth = add − mul / viewZ
    float depthLinearizeAdd;

    float invWidth;          // 1 / 画面の大きさ(画素)
    float invHeight;
    float _pad0;
    float _pad1;
};
ConstantBuffer<HairCompositeConstants> gHairComposite : register(b2);

[shader("vertex")]
FullscreenVsOut VsHairComposite(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

[shader("pixel")]
float4 PsHairCompositeColor(FullscreenVsOut input) : SV_Target0
{
    Texture2D<float4> hairColor = (DescriptorHandle<Texture2D<float4>>)gHairComposite.colorSrv;
    const float4 hair = hairColor.Load(int3(int2(input.position.xy), 0));
    if (hair.a >= 1.0)
    {
        discard; // 髪の無い画素
    }
    return hair;
}

// 髪の深度(視点距離)→ reverse-Z の深度。累積被覆がしきい値に届かなかった画素は discard。
float LoadHairDeviceDepth(int2 pixel)
{
    Texture2D<float> hairDepth = (DescriptorHandle<Texture2D<float>>)gHairComposite.depthSrv;
    const float viewDistance = hairDepth.Load(int3(pixel, 0));
    if (viewDistance <= 0.0)
    {
        discard;
    }
    return gHairComposite.depthLinearizeAdd - gHairComposite.depthLinearizeMul / viewDistance;
}

[shader("pixel")]
void PsHairCompositeDepth(FullscreenVsOut input, out float depth : SV_Depth)
{
    depth = LoadHairDeviceDepth(int2(input.position.xy));
}

[shader("pixel")]
float2 PsHairCompositeVelocity(FullscreenVsOut input) : SV_Target0
{
    const float depth = LoadHairDeviceDepth(int2(input.position.xy));
    const float2 ndc = UvToNdc(input.position.xy * float2(gHairComposite.invWidth, gHairComposite.invHeight));
    return ScreenVelocityFromReprojection(ndc, depth, gHairComposite.clipToCurClip, gHairComposite.clipToPrevClip);
}
