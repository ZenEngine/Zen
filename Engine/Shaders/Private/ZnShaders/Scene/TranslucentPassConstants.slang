// 半透明パス(Translucent)のパス定数(b2)。TranslucentPass が全 packet の前に 1 回だけ設定する
// (packet は b0 = push 定数 / b1 = View 定数だけを運ぶので、b2 は packet をまたいで生きる)。
// ソフトフェード(粒が不透明面に近づくと薄くする)などが、シーン深度を SRV で読むのに使う。
// 深度はパスが読み取り専用 DSV として付けているのと同じテクスチャ(RenderGraph が DsvRead + SrvPixel を合成する)。
module "ZnShaders.Scene.TranslucentPassConstants";
__exported import ZnShaders.Shading.SceneLighting; // LightingPassConstants(粒のライティング。EffectSystem.md §3-2)

public struct TranslucentPassConstants
{
    public uint sceneDepthSrv; // シーン深度(reverse-Z)の SRV。0xFFFFFFFF = 無し
    public uint width;         // レンダー解像度(SV_Position → UV)
    public uint height;
    public uint pad0;
    // 遅延ライティングと同じ照明資源(影 / 雲影 / クラスタ / ライトバッファ / 太陽透過率 / スカイ SH)。
    // ライティングを受ける粒(Renderer.Lit)が読む。水面 / 霧と同じ「b2 のネスト」。
    public LightingPassConstants lighting;
};

public ConstantBuffer<TranslucentPassConstants> gTranslucentPass : register(b2);
