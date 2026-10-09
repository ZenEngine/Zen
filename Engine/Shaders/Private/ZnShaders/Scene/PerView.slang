module "ZnShaders.Scene.PerView";
import ZnShaders.PostProcess.ExposureState; // ResolveExposure(Tonemap と同じ露出の解決)

public struct PerView
{
    public float4x4 viewProj;         // world→clip(VS が使う)
    public float4x4 invViewProj;      // clip→world(deferred のワールド座標再構成用)
    public float3 cameraWorldPos;     // カメラのワールド座標(視線ベクトル用)
    public float _pad0;
    public float4x4 prevViewProj;     // 前フレーム world→clip(テンポラルリプロジェクション用。初回は現在値)
    public float4x4 prevInvViewProj;  // 前フレーム clip→world
    public float4x4 invViewProjUnjittered; // 現フレーム unjittered clip→world。prevViewProj(unjittered 規約)
                                           // への再投影はこちらを使う(ジッタ入り invViewProj と混ぜると
                                           // 再投影誤差がジッタ位相で毎フレーム振動して履歴がぼける)
    public uint frameIndex;           // Engine フレーム番号の下位 32bit(ノイズ index / テンポラルジッタ用)
    // 自動露出の状態バッファの SRV + 1(0 = 無し = manualExposure。既定のゼロ初期化を「無し」にするため +1)。
    // マテリアルの Exposure ノード(MaterialObjectContext.md O4)が読む = 描画時点では前フレームの確定値。
    public uint exposureStateSrvPlusOne;
    public float2 jitter;             // 現フレームの TAA ジッタ(クリップ空間で viewToClip へ加算済みの値。unjitter 用)
    public float2 prevJitter;         // 前フレームのジッタ(履歴の unjitter 用)
    public float manualExposure;      // 自動露出が無い / Manual のときの線形露出(0 = 未設定 = 1)
    public float _pad2;
};

// ルートCBV(GlobalRootSignature の [1] = b1)。C++ は SetViewConstants(GpuVA) で供給する。
public ConstantBuffer<PerView> gViewParams : register(b1);

/** 露出の解決(状態バッファが有効なら自動露出の値、無ければ manualExposure、未設定なら 1)。シャドウ段では読まない。 */
public float ResolveViewExposure(PerView view)
{
    const float manual = view.manualExposure > 0.0 ? view.manualExposure : 1.0;
    return view.exposureStateSrvPlusOne != 0 ? ResolveExposure(view.exposureStateSrvPlusOne - 1, manual) : manual;
}
