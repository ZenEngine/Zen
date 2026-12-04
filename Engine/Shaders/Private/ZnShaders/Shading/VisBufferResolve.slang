module "ZnShaders.Shading.VisBufferResolve";

// VisBuffer のマテリアルリゾルブ共通処理(**コンピュート**)。VisBuffer(R32_UINT: visibleSlot<<7 | triangleIndex)を
// デコードして三角形を再フェッチし、透視補正バリセントリックでインターポラントを復元、
// IMaterial.evalSurface を評価して G-Buffer(UAV)へパックする(MeshMaterialPixelStage の VisBuffer 版)。
//
// **画素圧縮 + シェーダ毎 DispatchIndirect**: エンジンの分類 CS(Passes/VisBufferResolveBin.slang)が
// 128×128px タイル単位で「同じバケット(= 同じリゾルブシェーダ)の 2×2 quad」を詰めたリストを作り、
// バケットごとに 1 回の DispatchIndirect でこのステージを走らせる。1 グループ = 64 レーン = 16 quad が
// 同じシェーダの画素で満杯になる(タイルを跨いで詰めるので端数は各バケットの末尾 1 グループだけ)。
// **詰める単位が画素でなく quad** なのは暗黙微分のため: グラフで加工した UV の Sample() は HW の
// quad 微分に頼る(ノードの解析的微分は未実装)。SM 6.6 のコンピュート微分は 1D グループで連続 4 レーン =
// 2×2 quad(0=左上 1=右上 2=左下 3=右下)なので、quad ごと詰めればラスタ PS と同じ規則で微分が取れる。
// quad 内で別バケットの画素のレーンは HW の helper 画素と同じく「同じ quad のメンバーの三角形を自分の画素
// 位置へ外挿して」評価し、書き込まない。
//
// 消費者は 2 種(Material.slang と同じ構図):
//  - エンジン組み込み(Passes/VisBufferResolve.slang ほか): 既定/地形/海/インポスタのエントリを定義
//  - エディタの MaterialCooker: GeneratedMaterial を差し込んだ resolve CS を cook する
//
// テクスチャのミップ選択は **バリセントリックの解析的微分 + SampleGrad**(SurfaceContext の
// uv0Ddx/Ddy 等をこのモジュールが充填し、素の uv0 でサンプルするマテリアルは境界破綻なし)。
// グラフで加工した UV のサンプルは暗黙微分のまま(既知の残課題 = ノード微分か SampleLevel 強制)。
//
// **このモジュールが読むバッファの形式は「凍結された契約」**: MaterialCooker は生成マテリアルごとに
// この関数を差し込んだ resolve PS を **cook 時に DXIL 化して .znasset へ焼き込む**。可視リスト/インスタンス
// レコード/スロットレコード(bucketWord)のレイアウトを変えると、古い cook 済みマテリアルは古い規約のまま
// 読み続け、**形状は正しいのに法線/UV だけ壊れる**(実際に踏んだ。範囲外インスタンスを読んで GPU クラッシュも)。
// MaterialCooker の CacheStamp は ZnShaders/ 配下の内容ハッシュを含む(手動版号は廃止)ので、このモジュールか
// import 先を変えれば全マテリアルが再 cook される。**Passes/ 側だけの変更は stamp に入らない**ので、
// cook 済み DXIL が読む契約は必ず ZnShaders/ のモジュールに置くこと。
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Core.Normal;
import ZnShaders.Core.Color; // LinearToSrgb(ベースカラーの UAV は sRGB へ手で符号化する)
import ZnShaders.Shading.Subsurface; // G-Buffer0 alpha のシェーディングモデル符号化
import ZnShaders.Shading.Foliage;    // 植生モデルの符号化(同じ alpha の別帯)
import ZnShaders.Shading.ClearCoat;  // クリアコートの符号化(alpha の印 + G-Buffer2 b/a)
import ZnShaders.Shading.GBufferEmissive; // G-Buffer3(エミッシブ + マテリアル AO)と Unlit の印
import ZnShaders.Shading.SpecularAa; // 幾何スペキュラ AA(未解像の法線分散 → 粗さ)
import ZnShaders.Scene.MeshVertex; // 頂点フォーマットの単一デコード(全経路共有)
import ZnShaders.Scene.MeshletGpuScene;
import ZnShaders.Scene.FoliageWind; // 植生の風(エンジン側頂点プログラム。Foliage.md M4)
import ZnShaders.PostProcess.ExposureState; // ResolveExposure(Exposure ノード。MaterialObjectContext.md O4)
import ZnShaders.Scene.FoliageImpostor; // 八面体インポスタの頂点フック(位置と UV をラスタと同じ規則で復元) // kMeshletInstanceFlag*(鏡映フラグ)
// 透視補正バリセントリック(near またぎ耐性・CPU 単体テスト済み)は別モジュールへ分離。
import ZnShaders.Shading.VisBufferBarycentric;
// 分類 CS と共有する契約(quad コマンド / グループ寸法 / スロット参照)。cbuffer を持たない別モジュール。
__exported import ZnShaders.Shading.VisBufferResolveQuad;
__exported import ZnShaders.Shading.MaterialInterpolants;

// パス定数(b2)。C++ は生成ミラー(Passes/VisBufferResolve.*.g.h)を充填する。
cbuffer VisBufferResolveConstants : register(b2)
{
    float4x4 gResolveViewProj;   // VisBuffer ラスタと同じ view-proj(クリップ位置の再構成に使う)
    float3 gResolveCameraPos;
    uint gVisBufferSrv;          // Texture2D<uint>
    uint gVisibleListSrv;        // raw: uint2 {instanceIndex, meshletIndex}
    uint gResolveInstancesSrv;   // MeshletInstanceGpu 配列(80B。MeshletCull.slang と同レイアウト)
    uint gSlotsSrv;              // raw: uint2 = {パラメータブロック offset(bytes), バケット index}
    uint gMaterialBufferSrv;     // 共有マテリアルパラメータバッファ(raw SRV)
    uint gOutputWidth;
    uint gOutputHeight;
    uint gResolveBucketIndex;    // この dispatch が担当するバケット(= このシェーダ。バケット毎 DispatchIndirect の定数)
    uint gResolveQuadListSrv;    // raw: uint/quad コマンド(VisBufferResolveQuadCommand。バケット順・タイル順に詰めたもの)
    float gResolveTime;          // 経過時間 秒(SurfaceContext.time)
    uint gResolveTwoSided;       // 1 = このバケットは TwoSided(裏面画素で法線を視線側へ反転。バケット毎の定数)
    uint gResolveWindSrv;        // 植生の風(FoliageWindGpu raw SRV。0xFFFFFFFF = 無し)。位置復元にラスタと同じ変位を掛ける
    uint gResolveImpostorViewsPerAxis; // インポスタのアトラス分割(0 = 無し)
    float gResolveSpecularAaStrength;  // 幾何スペキュラ AA の強度(0 = 無効)。ラスタ経路の
                                       // MeshPushConstants.gSpecularAaStrength と同じ値を入れる
    uint gResolveBucketInfoSrv;  // raw: uint2/バケット {quad リスト内の先頭, quad 数}(分類 CS が書く)
    uint gGBufferBaseColorUav;   // RWTexture2D<float4>(GBufferOut.baseColor)
    uint gGBufferNormalUav;      // RWTexture2D<float2>(GBufferOut.normal)
    uint gGBufferRmUav;          // RWTexture2D<float4>(GBufferOut.rm)
    uint gGBufferEmissiveUav;    // RWTexture2D<float4>(GBufferOut.emissive = G-Buffer3。GBufferEmissiveAoUnlit.md)
    // cbuffer の総サイズは 16B の倍数に保つ(生成ミラーの sizeof と Slang レイアウトの
    // static_assert が一致しなくなる)。
    uint gResolveMeshesSrv;      // メッシュレコードの表(MeshletMeshGpu 80B)raw SRV。インスタンスの meshIndex で引く
    // 自動露出の状態バッファ SRV + 1(0 = 無し)と Manual の露出(Exposure ノード。PerView と同じ規約。MaterialObjectContext.md O4)。
    uint gResolveExposureStateSrvPlusOne;
    float gResolveManualExposure;
    uint gResolveDebugVertexNormal; // デバッグ(r.Debug.GBufferVertexNormal。既定 0): 1 = G-Buffer の法線に法線マップを当てる前の法線(頂点法線の補間)を書く。2 = 三角形の面法線(§116.18)
    float _pad4;
    float _pad5;
};


/** 3 頂点ぶんの復元済みアトリビュート(幾何のみ。マテリアル参照は FetchResolveSlotRecord が別途引く)。 */
struct ResolvedTriangle
{
    float3 positionWS[3];
    float3 normalWS[3];
    float2 uv[3];
    float4 clip[3];
    // MikkTSpace 接線(ワールド)。w = handedness(三角形内で一定 = 溶接が handedness 込みで分割する)。
    // w == 0 = 接線なし(スキンド/UV 無し)。
    float4 tangentWS[3];
    // 頂点カラー / UV1(持たないメッシュは白 / UV0。インポスタは UV0 = アトラスのセル)。
    float4 color0[3];
    float2 uv1[3];
    // 鏡映(det<0)インスタンスなら -1。ワールド座標の巻き順(面法線の向き)が反転しているので、表裏の判定に掛ける。
    float handednessSign;
    // オブジェクト → ワールド(インスタンス記録の列を行の形へ組み直したもの。Object Position / Transform)。
    float3x4 localToWorld;
    float3 objectBoundsCenter; // メッシュ記録の AABB(Object Bounds)
    float3 objectBoundsExtent;
    float instanceRandom;      // インスタンスの種から(Per-Instance Random)
};

/** リゾルブ cbuffer の SRV で引く版。 */
public uint2 FetchResolveSlotRecord(uint payload)
{
    return FetchResolveSlotRecordFrom(gVisibleListSrv, gResolveInstancesSrv, gResolveMeshesSrv, gSlotsSrv, payload);
}

ResolvedTriangle FetchTriangle(uint payload)
{
    const uint slot = payload >> 7;
    const uint triangleIndex = payload & 0x7F;

    // レコードの読み方は MeshletGpuScene の正典ローダ(オフセットを手書きしない。使わない欄の Load はコンパイラが消す)。
    const uint2 visible = LoadVisibleListEntry(gVisibleListSrv, slot); // {instanceIndex, meshletIndex}
    const MeshletInstanceRecord instance = LoadMeshletInstance(gResolveInstancesSrv, gResolveMeshesSrv, visible.x);
    const float4 column0 = instance.column0;
    const float4 column1 = instance.column1;
    const float4 column2 = instance.column2;
    const float4 column3 = instance.column3;
    const float4 boundsCenterRadius = instance.boundsCenterRadius; // 植生の風(高さ比・位相)用

    ByteAddressBuffer meshletData = instance.MeshletData();
    const uint4 header = LoadMeshletHeader(meshletData, visible.y); // {cone, vertexOffset, triangleOffset, counts}
    // 3 頂点のメッシュレット内 index(巻き順はそのまま。鏡映は handednessSign で面の向きにだけ反映する)。
    const uint3 localTriangle = LoadMeshletTriangle(meshletData, instance.trianglesOffsetBytes, header, triangleIndex, false);

    ResolvedTriangle result;
    ByteAddressBuffer vertices = instance.Vertices();
    // 鏡映(det<0)インスタンスの符号(インスタンスフラグ。ラスタ側の巻き順反転 i1↔i2 と対)。
    const float handednessSign =
        ((instance.flags & kMeshletInstanceFlagMirrored) != 0) ? -1.0 : 1.0;
    result.handednessSign = handednessSign;
    result.localToWorld = float3x4(
        column0.x, column1.x, column2.x, column3.x,
        column0.y, column1.y, column2.y, column3.y,
        column0.z, column1.z, column2.z, column3.z);
    result.objectBoundsCenter = instance.aabbCenter;
    result.objectBoundsExtent = instance.aabbExtent;
    result.instanceRandom = InstanceRandomFromSeed(instance.instanceSeed);
    // 法線変換は M^-T(反変。位置と同じ 3x3 だと非一様スケールで歪む)。列のクロス積 3 本で余因子行列(det·M^-T)を
    // 逆行列なしに作り(せん断を含む合成変換でも正しい)、**鏡映では余因子が法線を内側へ向けるので det の符号を掛けて**
    // M^-T の向きに戻す(大きさは normalize で消える。Material.slang の頂点ステージと同じ。GltfFeatureTests.md)。
    const float3 adjugate0 = cross(column1.xyz, column2.xyz) * handednessSign;
    const float3 adjugate1 = cross(column2.xyz, column0.xyz) * handednessSign;
    const float3 adjugate2 = cross(column0.xyz, column1.xyz) * handednessSign;
    // 鏡映インスタンスは bitangent 復元(w·cross(N,T))の向きも行列式の符号ぶん反転するので、handedness にも同じ符号を掛ける。
    [unroll]
    for (uint corner = 0; corner < 3; ++corner)
    {
        const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, localTriangle[corner]);
        const MeshVertex vertex = LoadMeshVertex(vertices, globalVertex * kMeshVertexStrideBytes);
        // 植生の風: ラスタ(MS/SW)と**同じ関数・同じ時刻**で変位させる(位置復元がずれると UV/法線の補間が狂う)。
        // インポスタ: ラスタと同じ規則で quad をカメラ正対させ、UV をアトラスセルへ写す。
        float2 uv = vertex.uv;
        const float3 positionLocal = ApplyImpostorVertex(column0.xyz, column1.xyz, column2.xyz, column3.xyz,
            boundsCenterRadius, instance.flags, gResolveCameraPos, gResolveImpostorViewsPerAxis,
            ApplyFoliageWindRaw(column0.xyz, column1.xyz, column2.xyz, boundsCenterRadius,
                column3.xyz, instance.flags, vertices, globalVertex, vertex.position, gResolveWindSrv, true),
            uv);
        const float3 normalLocal = vertex.normal;
        result.uv[corner] = uv;
        const MeshVertexAttributes attributes = LoadMeshVertexAttributes(vertices, globalVertex * kMeshVertexStrideBytes, uv);
        result.color0[corner] = attributes.color0;
        result.uv1[corner] = attributes.uv1;
        result.positionWS[corner] = column0.xyz * positionLocal.x + column1.xyz * positionLocal.y
            + column2.xyz * positionLocal.z + column3.xyz;
        // 法線は反変 = 符号付きの余因子行列(|det|·M^-T)で変換する(正規化はバリセントリック補間後)。
        result.normalWS[corner] = adjugate0 * normalLocal.x + adjugate1 * normalLocal.y
            + adjugate2 * normalLocal.z;
        // 接線は共変 = 位置と同じ 3x3。w(handedness)は鏡映補正の符号だけ掛ける。
        result.tangentWS[corner] = float4(
            column0.xyz * vertex.tangent.x + column1.xyz * vertex.tangent.y + column2.xyz * vertex.tangent.z,
            vertex.tangent.w * handednessSign);
        result.clip[corner] = mul(gResolveViewProj, float4(result.positionWS[corner], 1.0));
    }
    return result;
}

/**
* 1 画素の評価(VisBuffer デコード → evalSurface → G-Buffer パック)。pixelCenter = 画素中心(x+0.5, y+0.5)。
* payload は 0 始まり(クリア値 0 を除いた後)。helper レーンは別画素の payload(同じ quad のメンバーの三角形)を渡す。
*/
GBufferOut VisBufferResolveEvaluate<M : IMaterial>(float2 pixelCenter, uint payload, uint2 slotRecord)
{
    const ResolvedTriangle triangle = FetchTriangle(payload);
    const float2 ndc = float2(
        pixelCenter.x / float(gOutputWidth) * 2.0 - 1.0,
        1.0 - pixelCenter.y / float(gOutputHeight) * 2.0);
    const float3 bary = PerspectiveBarycentrics(triangle.clip[0], triangle.clip[1], triangle.clip[2], ndc);

    // **解析的スクリーン微分**: 同一三角形のバリセントリックを ±1px の ndc で再評価した差分。
    // 暗黙の ddx/ddy(HW quad 微分)は「隣接ピクセルの復元値の差」なので、三角形境界の quad では
    // 隣の別三角形の値が混ざり、ミップ選択(シマー/ボケ)と cotangent frame が壊れる。同一三角形の
    // 補間式を隣接ピクセル位置で評価すれば境界でも汚染されない(quad 内が全部この三角形だった場合の
    // HW 微分と一致する)。ピクセル +y は ndc では -y。
    // 出典: [Hable 2021] "Visibility Buffer Rendering with Material Graphs" / REAC 2025 Capcom
    // スライド 35(V-Buffer では HW ミップ選択が使えず解析的微分 + SampleGrad が必須。比較画像あり)。
    const float2 ndcDx = float2(2.0 / float(gOutputWidth), 0.0);
    const float2 ndcDy = float2(0.0, -2.0 / float(gOutputHeight));
    const float3 baryDx = PerspectiveBarycentrics(
        triangle.clip[0], triangle.clip[1], triangle.clip[2], ndc + ndcDx) - bary;
    const float3 baryDy = PerspectiveBarycentrics(
        triangle.clip[0], triangle.clip[1], triangle.clip[2], ndc + ndcDy) - bary;

    SurfaceContext ctx;
    ctx.positionWS = triangle.positionWS[0] * bary.x + triangle.positionWS[1] * bary.y + triangle.positionWS[2] * bary.z;
    const float3 normalInterpolated = normalize(
        triangle.normalWS[0] * bary.x + triangle.normalWS[1] * bary.y + triangle.normalWS[2] * bary.z);
    ctx.normalWS = normalInterpolated;
    if (gResolveDebugVertexNormal == 2)
    {
        // デバッグ 2(MeshletCookQuality.md §116.18): 三角形の面法線(幾何)。鏡映インスタンスは巻き順が逆なので符号を戻す。
        // 頂点法線と同じ側(表)を向ける = 下の両面の反転と同じ規約で扱える。
        float3 geometricNormal = normalize(cross(triangle.positionWS[1] - triangle.positionWS[0],
            triangle.positionWS[2] - triangle.positionWS[0]) * triangle.handednessSign);
        ctx.normalWS = dot(geometricNormal, normalInterpolated) < 0.0 ? -geometricNormal : geometricNormal;
    }
    ctx.uv0 = triangle.uv[0] * bary.x + triangle.uv[1] * bary.y + triangle.uv[2] * bary.z;
    ctx.viewDirWS = normalize(gResolveCameraPos - ctx.positionWS);
    // TwoSided: 可視性は両面で確定済み(ラスタが cull None)。裏面画素は幾何法線(三角形の面法線)が視線と逆を
    // 向くので、頂点法線を反転して視線側へ向ける(SV_IsFrontFace 相当をワールド空間で再現)。
    // 鏡映インスタンスはワールドでの巻き順が逆 = 面法線が裏返るので、行列式の符号を掛けて元の表の向きに戻す
    // (ラスタ側の mirroredPipeline の巻き順反転と対)。
    if (gResolveTwoSided != 0)
    {
        const float3 faceNormal = cross(triangle.positionWS[1] - triangle.positionWS[0],
            triangle.positionWS[2] - triangle.positionWS[0]) * triangle.handednessSign;
        if (dot(faceNormal, ctx.viewDirWS) < 0.0)
        {
            ctx.normalWS = -ctx.normalWS;
        }
    }
    ctx.uv0Ddx = triangle.uv[0] * baryDx.x + triangle.uv[1] * baryDx.y + triangle.uv[2] * baryDx.z;
    ctx.uv0Ddy = triangle.uv[0] * baryDy.x + triangle.uv[1] * baryDy.y + triangle.uv[2] * baryDy.z;
    ctx.positionDdxWS = triangle.positionWS[0] * baryDx.x + triangle.positionWS[1] * baryDx.y
        + triangle.positionWS[2] * baryDx.z;
    ctx.positionDdyWS = triangle.positionWS[0] * baryDy.x + triangle.positionWS[1] * baryDy.y
        + triangle.positionWS[2] * baryDy.z;
    // 幾何スペキュラ AA 用の法線微分。uv/位置と同じく **解析的**に出す(HW quad 微分は三角形境界で
    // 隣の三角形の法線が混ざり、シルエット 1px が過剰に粗くなる)。TwoSided の反転は 3 本すべてに
    // 同じ符号が掛かるだけなので、差分の内積 = 分散には影響しない(反転前の値で計算してよい)。
    const float3 normalDdxWS = normalize(
        triangle.normalWS[0] * (bary.x + baryDx.x) + triangle.normalWS[1] * (bary.y + baryDx.y)
            + triangle.normalWS[2] * (bary.z + baryDx.z)) - normalInterpolated;
    const float3 normalDdyWS = normalize(
        triangle.normalWS[0] * (bary.x + baryDy.x) + triangle.normalWS[1] * (bary.y + baryDy.y)
            + triangle.normalWS[2] * (bary.z + baryDy.z)) - normalInterpolated;
    ctx.time = gResolveTime;
    // 接線 xyz はバリセントリック補間(直交化は PerturbNormalFromMap 側)。w(handedness)は三角形内で
    // 一定なので corner 0 の値を使う(補間すると w==0 契約が量子化誤差で壊れるため補間しない)。
    ctx.tangentWS = float4(
        triangle.tangentWS[0].xyz * bary.x + triangle.tangentWS[1].xyz * bary.y
            + triangle.tangentWS[2].xyz * bary.z,
        triangle.tangentWS[0].w);
    // 頂点カラー / UV1(重心補間。UV1 の微分は uv0 と同じ解析的微分)。
    ctx.color0 = triangle.color0[0] * bary.x + triangle.color0[1] * bary.y + triangle.color0[2] * bary.z;
    ctx.uv1 = triangle.uv1[0] * bary.x + triangle.uv1[1] * bary.y + triangle.uv1[2] * bary.z;
    ctx.uv1Ddx = triangle.uv1[0] * baryDx.x + triangle.uv1[1] * baryDx.y + triangle.uv1[2] * baryDx.z;
    ctx.uv1Ddy = triangle.uv1[0] * baryDy.x + triangle.uv1[1] * baryDy.y + triangle.uv1[2] * baryDy.z;
    ctx.localToWorld = triangle.localToWorld;
    ctx.objectBoundsCenter = triangle.objectBoundsCenter;
    ctx.objectBoundsExtent = triangle.objectBoundsExtent;
    ctx.instanceRandom = triangle.instanceRandom;
    {
        const float manual = gResolveManualExposure > 0.0 ? gResolveManualExposure : 1.0;
        ctx.exposure = gResolveExposureStateSrvPlusOne != 0
            ? ResolveExposure(gResolveExposureStateSrvPlusOne - 1, manual) : manual;
    }

    ByteAddressBuffer paramsBuffer = (DescriptorHandle<ByteAddressBuffer>)gMaterialBufferSrv;
    M.ParameterType params = paramsBuffer.Load<M.ParameterType>(slotRecord.x);

    M material;
    const MaterialSurface surface = material.evalSurface(ctx, params);

    GBufferOut output;
    // alpha = シェーディングモデル(1.0 = 既定 / <0.5 = サブサーフェス+厚み / [0.5,0.75] = 植生+透過量 / 192/255 = クリアコート /
    // 224/255 = Unlit)。ラスタ経路の MeshMaterialPixelStage と同一。
    const float2 clearCoat = material.evalClearCoat(ctx, params);
    const bool unlit = material.isUnlit();
    const float subsurfaceThickness = material.evalSubsurfaceThickness(ctx, params);
    output.baseColor = float4(surface.baseColor, EncodeShadingModelGBufferAlpha(
        subsurfaceThickness, material.evalFoliageTranslucency(ctx, params), clearCoat.x, unlit));
    output.emissive = EncodeGBufferEmissive(surface.emissive, material.evalAmbientOcclusion(ctx, params), unlit);
    // 既定 = マテリアルが返す法線(法線マップを当てた後)。デバッグの切り替えでは頂点法線(両面の反転は済み)を書く(MeshletCookQuality.md §84.1)。
    output.normal = OctEncode(normalize(gResolveDebugVertexNormal != 0 ? ctx.normalWS : surface.normalWS));
    // 幾何スペキュラ AA(ラスタ経路の MeshMaterialPixelStage と同一の量・同一の式)。マテリアルが opt-in したときだけ。
    // b/a = クリアコートの量/粗さ(非コートは 0/0)。コートの粗さにも同じ AA(ラスタ経路の MeshMaterialPixelStage と同一)。
    const float specularAaStrength = material.usesSpecularAntiAliasing() ? gResolveSpecularAaStrength : 0.0;
    output.rm = EncodeGBufferRoughnessMetallic(FilterRoughnessGeometric(surface.roughness, normalDdxWS, normalDdyWS,
        specularAaStrength), surface.metallic,
        FilterClearCoatGeometric(clearCoat, normalDdxWS, normalDdyWS, specularAaStrength),
        // 肌は b/a = プロファイルの枠番号 / 1 − Subsurface Scale(ラスタ経路の MeshMaterialPixelStage と同一)。
        subsurfaceThickness, material.evalSubsurfaceProfile(ctx, params), material.evalSubsurfaceScale(ctx, params));
    return output;
}

/**
* **コンピュートリゾルブのステージ**(numthreads(kVisBufferResolveGroupSize, 1, 1)。1 グループ = 16 quad)。
* groupIndex = バケット内のグループ番号(DispatchIndirect の SV_GroupID.x)/ laneIndex = SV_GroupThreadID.x。
* 担当バケットの quad リスト(分類 CS が詰めたもの)を読み、quad 内のメンバー画素だけ G-Buffer へ書く。
*/
public void VisBufferResolveComputeStage<M : IMaterial>(uint groupIndex, uint laneIndex)
{
    ByteAddressBuffer bucketInfo = (DescriptorHandle<ByteAddressBuffer>)gResolveBucketInfoSrv;
    const uint2 info = bucketInfo.Load2(gResolveBucketIndex * 8); // {先頭, quad 数}
    const uint quadIndex = groupIndex * kVisBufferResolveQuadsPerGroup + (laneIndex >> 2);
    if (quadIndex >= info.y)
    {
        return; // quad 単位で一様(4 レーンそろって抜ける = 残る quad の微分は壊れない)
    }
    ByteAddressBuffer quadList = (DescriptorHandle<ByteAddressBuffer>)gResolveQuadListSrv;
    const uint command = quadList.Load((info.x + quadIndex) * 4);
    const uint2 quad = VisBufferResolveQuadPosition(command);
    const uint coverage = VisBufferResolveQuadCoverage(command);
    const uint index = laneIndex & 3u;
    const uint2 pixel = quad * 2 + VisBufferResolveQuadPixelOffset(index);
    const bool member = ((coverage >> index) & 1u) != 0;

    // helper レーン(quad 内の別バケット/背景/画面外の画素)は、同じ quad の最初のメンバーの三角形を自分の
    // 画素位置へ外挿して評価する(HW の helper 画素と同じ = 微分が同じ三角形の値から取れる)。書き込みはしない。
    const uint2 sourcePixel = member ? pixel : quad * 2 + VisBufferResolveQuadPixelOffset(firstbitlow(coverage));
    Texture2D<uint> visBuffer = (DescriptorHandle<Texture2D<uint>>)gVisBufferSrv;
    const uint payload = visBuffer.Load(int3(int2(sourcePixel), 0)) - 1; // メンバーは非 0(分類 CS の契約)
    const uint2 slotRecord = FetchResolveSlotRecord(payload);
    const GBufferOut output = VisBufferResolveEvaluate<M>(float2(pixel) + 0.5, payload, slotRecord);
    if (member)
    {
        RWTexture2D<float4> baseColor = (DescriptorHandle<RWTexture2D<float4>>)gGBufferBaseColorUav;
        RWTexture2D<float2> normal = (DescriptorHandle<RWTexture2D<float2>>)gGBufferNormalUav;
        RWTexture2D<float4> rm = (DescriptorHandle<RWTexture2D<float4>>)gGBufferRmUav;
        RWTexture2D<float4> emissive = (DescriptorHandle<RWTexture2D<float4>>)gGBufferEmissiveUav;
        // ベースカラーの G-Buffer は 8 bit の sRGB(kGBufferBaseColorSrgb)。sRGB の形式は UAV にできないので、UAV は線形のビュー =
        // RGB をここで sRGB へ符号化して書く(RTV の経路は GPU が符号化する)。A はシェーディングモデルの印 = 線形のまま。
        baseColor[pixel] = float4(LinearToSrgb(saturate(output.baseColor.rgb)), output.baseColor.a);
        normal[pixel] = output.normal;
        rm[pixel] = output.rm;
        emissive[pixel] = output.emissive;
    }
}
