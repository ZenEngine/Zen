module "ZnShaders.Scene.PerView";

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
    public float _pad1;
    public float2 jitter;             // 現フレームの TAA ジッタ(クリップ空間で viewToClip へ加算済みの値。unjitter 用)
    public float2 prevJitter;         // 前フレームのジッタ(履歴の unjitter 用)
    public float2 _pad2;
};

// ルートCBV(GlobalRootSignature の [1] = b1)。C++ は SetViewConstants(GpuVA) で供給する。
public ConstantBuffer<PerView> gViewParams : register(b1);
