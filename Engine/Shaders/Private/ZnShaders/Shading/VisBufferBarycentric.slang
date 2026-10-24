// VisBuffer リゾルブの **透視補正バリセントリック**(リソース非依存の純関数)。
// VisBufferResolve から分離した理由 = **CPU 単体テスト可能にするため**(Slang CPU ターゲットで検証)、
// かつ near 平面をまたぐ三角形でも破綻しないロバスト実装に置き換えるため。
//
// **near またぎのバグ**: 旧実装は各頂点を自分の w で割って(`clip.xy / clip.w`)スクリーン座標を作っていた。
// near より手前の頂点は w<=0 なので投影が発散し、その三角形を覆う画素のバリセントリックが破綻していた
// (法線/UV/深度が壊れる)。これは SW ラスタで入れた near クリップの **リゾルブ側の対**。
//
// **ロバスト実装**: 頂点を w で割らず、clip 空間の同次座標(x,y,w)で直接解く。三角形上の任意点は
// world = Σλ_i P_i、その clip = Σλ_i C_i(射影は同次で線形)。画素の clip = W_pixel·(ndc.x, ndc.y, 1) なので
//   [C0.x C1.x C2.x]           [ndc.x]
//   [C0.y C1.y C2.y] · λ = W · [ndc.y]
//   [C0.w C1.w C2.w]           [ 1   ]
// を Cramer で解けば λ が **object 空間アフィンバリセントリック = 透視補正済みの重み**として直接出る
// (W と det は正規化で消える)。w<=0 の頂点があっても個別除算しないので発散しない。
// w>0 の通常三角形では従来の「スクリーンアフィン×1/w 補正」と数学的に一致する。
// 出典: [Schied & Dachsbacher 2015] 系の V-Buffer バリセントリック復元 / [Hable 2021] V-Buffer + material graphs。
module "ZnShaders.Shading.VisBufferBarycentric";

// 列ベクトル (a|b|c) の行列式 = スカラー三重積。
float Det3(float3 a, float3 b, float3 c)
{
    return dot(a, cross(b, c));
}

// 透視補正バリセントリック。clip0..2 は頂点の clip 座標(w で割る前)、ndc は画素の NDC[-1,1]。
// 戻り値は Σ=1 の重み(位置/法線/UV を Σ bary_i·attr_i で透視補正補間できる)。near またぎ耐性あり。
public float3 PerspectiveBarycentrics(float4 clip0, float4 clip1, float4 clip2, float2 ndc)
{
    // 行列の列 = 各頂点の (x, y, w)。RHS = 画素の同次スクリーン座標(スケール W は正規化で消える)。
    const float3 a = float3(clip0.x, clip0.y, clip0.w);
    const float3 b = float3(clip1.x, clip1.y, clip1.w);
    const float3 c = float3(clip2.x, clip2.y, clip2.w);
    const float3 r = float3(ndc.x, ndc.y, 1.0);

    // Cramer: λ_i = det(列 i を r で置換) / det(a,b,c)。det は正規化で消えるので分子だけ取る。
    const float3 numerator = float3(Det3(r, b, c), Det3(a, r, c), Det3(a, b, r));
    const float sum = numerator.x + numerator.y + numerator.z;
    return numerator / ((abs(sum) > 1e-20) ? sum : 1e-20);
}
