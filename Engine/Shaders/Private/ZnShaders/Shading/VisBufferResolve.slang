module "ZnShaders.Shading.VisBufferResolve";

// VisBuffer のマテリアルリゾルブ共通処理。VisBuffer(R32_UINT: visibleSlot<<7 | triangleIndex)を
// デコードして三角形を再フェッチし、透視補正バリセントリックでインターポラントを復元、
// IMaterial.evalSurface を評価して G-Buffer へパックする(MeshMaterialPixelStage の VisBuffer 版)。
//
// 消費者は 2 種(Material.slang と同じ構図):
//  - エンジン組み込み(Passes/VisBufferResolve.slang): DefaultMaterial のエントリを定義
//  - エディタの MaterialCooker(後続): GeneratedMaterial を差し込んだ resolve PS を cook する
//
// テクスチャのミップ選択は **バリセントリックの解析的微分 + SampleGrad**(SurfaceContext の
// uv0Ddx/Ddy 等をこのモジュールが充填し、素の uv0 でサンプルするマテリアルは境界破綻なし)。
// グラフで加工した UV のサンプルは暗黙微分のまま(既知の残課題 = ノード微分か SampleLevel 強制)。
//
// **このモジュールが読むバッファの形式は「凍結された契約」**: MaterialCooker は生成マテリアルごとに
// この関数を差し込んだ resolve PS を **cook 時に DXIL 化して .znasset へ焼き込む**。cook のキャッシュキーは
// マテリアル資産のハッシュ + IAssetCooker.CacheStamp であり、**エンジン側シェーダのソースは含まれない**。
// したがって可視リスト/インスタンスレコードのレイアウトを変えると、cook 済みマテリアルは古い規約のまま
// 読み続け、**形状は正しいのに法線/UV だけ壊れる**(実際に踏んだ。範囲外インスタンスを読んで GPU クラッシュも)。
// 変更する場合は MaterialCooker の CacheStamp を必ず上げて全マテリアルを再 cook させること。
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Core.Normal;
import ZnShaders.Shading.Subsurface; // G-Buffer0 alpha のシェーディングモデル符号化
import ZnShaders.Shading.Foliage;    // 植生モデルの符号化(同じ alpha の別帯)
import ZnShaders.Shading.ClearCoat;  // クリアコートの符号化(alpha の印 + G-Buffer2 b/a)
import ZnShaders.Shading.SpecularAa; // 幾何スペキュラ AA(未解像の法線分散 → 粗さ)
import ZnShaders.Scene.MeshVertex; // 頂点フォーマットの単一デコード(全経路共有)
import ZnShaders.Scene.MeshletGpuScene;
import ZnShaders.Scene.FoliageWind; // 植生の風(エンジン側頂点プログラム。Foliage.md M4)
import ZnShaders.Scene.FoliageImpostor; // 八面体インポスタの頂点フック(位置と UV をラスタと同じ規則で復元) // kMeshletInstanceFlag*(鏡映フラグ)
// 透視補正バリセントリック(near またぎ耐性・CPU 単体テスト済み)は別モジュールへ分離。
import ZnShaders.Shading.VisBufferBarycentric;
__exported import ZnShaders.Shading.MaterialInterpolants;

// パス定数(b2)。C++ は生成ミラー(Passes/VisBufferResolve.*.g.h)を充填する。
cbuffer VisBufferResolveConstants : register(b2)
{
    float4x4 gResolveViewProj;   // VisBuffer ラスタと同じ view-proj(クリップ位置の再構成に使う)
    float3 gResolveCameraPos;
    uint gVisBufferSrv;          // Texture2D<uint>
    uint gVisibleListSrv;        // raw: uint2 {instanceIndex, meshletIndex}
    uint gResolveInstancesSrv;   // MeshletInstanceGpu 配列(128B。MeshletCull.slang と同レイアウト)
    uint gSlotsSrv;              // raw: uint2 = {パラメータブロック offset(bytes), バケット index}
    uint gMaterialBufferSrv;     // 共有マテリアルパラメータバッファ(raw SRV)
    uint gOutputWidth;
    uint gOutputHeight;
    uint gResolveBucketIndex;    // この draw が担当するバケット(他バケットの画素は discard)
    // タイル分類マスク(uint/8x8pxタイル。bit b = バケット b の画素がタイル内に存在。bit31 = バケット31以上)。
    // 分類 CS が UAV で書き、タイルクアッド VS が SRV で読んで不要タイルを NaN で殺す。PS は読まない
    // (画素単位の担当判定は FetchResolveSlotRecord の早期棄却が担う)= cook 済み PS 互換。
    uint gTileMaskIndex;
    float gResolveTime;          // 経過時間 秒(SurfaceContext.time)
    uint gResolveTwoSided;       // 1 = このバケットは TwoSided(裏面画素で法線を視線側へ反転。バケット毎 draw の定数)
    uint gResolveWindSrv;        // 植生の風(FoliageWindGpu raw SRV。0xFFFFFFFF = 無し)。位置復元にラスタと同じ変位を掛ける
    uint gResolveImpostorViewsPerAxis; // インポスタのアトラス分割(0 = 無し)
    float gResolveSpecularAaStrength;  // 幾何スペキュラ AA の強度(0 = 無効)。ラスタ経路の
                                       // MeshPushConstants.gSpecularAaStrength と同じ値を入れる
    // cbuffer の総サイズは 16B の倍数に保つ(生成ミラーの sizeof と Slang レイアウトの
    // static_assert が一致しなくなる)。float3 は 16B 境界へ寄るのでスカラ 3 本で埋める。
    float _pad0;
    float _pad1;
    float _pad2;
};

public struct VisBufferResolveVsOut
{
    public float4 position : SV_Position;
};

/** フルスクリーン三角形(3 頂点・バッファ無し)。 */
public VisBufferResolveVsOut VisBufferResolveVertexStage(uint vertexId)
{
    VisBufferResolveVsOut output;
    const float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    output.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return output;
}

// タイル = 8x8 ピクセル。分類 CS のグループ(8x8 スレッド)と 1:1。
public static const uint kResolveTileSizePixels = 8;

/**
* **タイルクアッド VS**: 1 インスタンス = 1 タイル(8x8px)のクアッド(6 頂点 = 2 三角形)。
* タイルマスク(分類 CS が生成)に自バケットのビットが無ければ **NaN 位置でラスタライザに棄却させる**。
* ビットがあるタイルだけ PS が走る = マテリアル数スケーリングの本体。出力署名は旧フルスクリーン VS と
* 同一(SV_Position のみ)= cook 済み resolve PS と互換。
* 出典: REAC 2025 Capcom p34-35(分類マスク+NaN quad kill)/ Nanite の material tiles と同思想。
*/
public VisBufferResolveVsOut VisBufferResolveTileVertexStage(uint vertexId, uint instanceId)
{
    const uint tilesX = (gOutputWidth + kResolveTileSizePixels - 1) / kResolveTileSizePixels;
    const uint2 tile = uint2(instanceId % tilesX, instanceId / tilesX);

    ByteAddressBuffer tileMask = (DescriptorHandle<ByteAddressBuffer>)gTileMaskIndex;
    const uint bits = tileMask.Load(instanceId * 4);
    const uint bucketBit = 1u << min(gResolveBucketIndex, 31u);

    VisBufferResolveVsOut output;
    if ((bits & bucketBit) == 0)
    {
        const float nan = asfloat(0x7FC00000u); // quiet NaN(0.0/0.0 はコンパイル時定数畳み込みで弾かれ得る)
        output.position = float4(nan, nan, 0.0, 1.0); // NaN 位置の三角形はラスタライザが棄却する
        return output;
    }

    // クアッドの角(0..5 = 2 三角形)。ピクセル矩形 → NDC(Y 反転)。端タイルの画面外はみ出しはクリップ任せ。
    const float2 unit = float2(
        (vertexId == 1 || vertexId == 3 || vertexId == 4) ? 1.0 : 0.0,
        (vertexId == 2 || vertexId == 4 || vertexId == 5) ? 1.0 : 0.0);
    const float2 pixel = (float2(tile) + unit) * float(kResolveTileSizePixels);
    const float2 uv = pixel / float2(gOutputWidth, gOutputHeight);
    output.position = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return output;
}

// 分類 CS のグループ集約(1 グループ = 1 タイル)。
groupshared uint gTileBucketBits;

/**
* **タイル分類**: 各画素の payload からバケットを引き、「このタイルに存在するバケットの集合」を
* 1 uint のビットマスクで書く(bit b = バケット b、bit31 = バケット 31 以上の代表 = 保守的に共有)。
* タイルの書き手は自グループのみ = グローバルアトミック不要・決定的。
*/
public void VisBufferClassifyStage(uint3 groupId, uint3 gtid, uint3 dtid)
{
    if (gtid.x == 0 && gtid.y == 0)
    {
        gTileBucketBits = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    if (dtid.x < gOutputWidth && dtid.y < gOutputHeight)
    {
        Texture2D<uint> visBuffer = (DescriptorHandle<Texture2D<uint>>)gVisBufferSrv;
        const uint payload = visBuffer.Load(int3(int2(dtid.xy), 0));
        if (payload != 0)
        {
            const uint bucket = FetchResolveSlotRecord(payload - 1).y;
            InterlockedOr(gTileBucketBits, 1u << min(bucket, 31u));
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (gtid.x == 0 && gtid.y == 0)
    {
        const uint tilesX = (gOutputWidth + kResolveTileSizePixels - 1) / kResolveTileSizePixels;
        RWByteAddressBuffer tileMask = (DescriptorHandle<RWByteAddressBuffer>)gTileMaskIndex;
        tileMask.Store((groupId.y * tilesX + groupId.x) * 4, gTileBucketBits);
    }
}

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
};

/**
* payload → スロットレコード {パラメータブロック offset, バケット index} の**最小ロード**(~5 ロード)。
* バケット早期棄却用: 頂点フェッチ(32B×3)+ワールド/クリップ変換(×3)より先にこれだけで担当判定し、
* 他バケットの画素は即 discard する。バケット数ぶんフルスクリーン draw が走るため、ここの軽さが
* マテリアル数スケーリングの要(出典: REAC 2025 Capcom p33-35 = 分類で PS 実行範囲を絞る同思想)。
*/
public uint2 FetchResolveSlotRecord(uint payload)
{
    const uint slot = payload >> 7;

    ByteAddressBuffer visibleList = (DescriptorHandle<ByteAddressBuffer>)gVisibleListSrv;
    const uint2 visible = visibleList.Load2(slot * 8); // {instanceIndex, meshletIndex}

    ByteAddressBuffer instances = (DescriptorHandle<ByteAddressBuffer>)gResolveInstancesSrv;
    const uint instanceBase = visible.x * 128;
    const uint meshletBufferSrv = instances.Load(instanceBase + 100); // misc0.y
    const uint slotTableOffset = instances.Load(instanceBase + 124);  // misc1.w

    ByteAddressBuffer meshletData = (DescriptorHandle<ByteAddressBuffer>)meshletBufferSrv;
    const uint counts = meshletData.Load(visible.y * 32 + 28); // header.w = vertexCount | triCount<<8 | slot<<16
    const uint materialSlot = counts >> 16;

    ByteAddressBuffer slots = (DescriptorHandle<ByteAddressBuffer>)gSlotsSrv;
    return slots.Load2((slotTableOffset + materialSlot) * 8); // {paramOffset, bucketIndex}
}

ResolvedTriangle FetchTriangle(uint payload)
{
    const uint slot = payload >> 7;
    const uint triangleIndex = payload & 0x7F;

    ByteAddressBuffer visibleList = (DescriptorHandle<ByteAddressBuffer>)gVisibleListSrv;
    const uint2 visible = visibleList.Load2(slot * 8); // {instanceIndex, meshletIndex}

    ByteAddressBuffer instances = (DescriptorHandle<ByteAddressBuffer>)gResolveInstancesSrv;
    const uint instanceBase = visible.x * 128;
    const float4 column0 = asfloat(instances.Load4(instanceBase + 0));
    const float4 column1 = asfloat(instances.Load4(instanceBase + 16));
    const float4 column2 = asfloat(instances.Load4(instanceBase + 32));
    const float4 column3 = asfloat(instances.Load4(instanceBase + 48));
    const uint4 misc0 = instances.Load4(instanceBase + 96);  // {vertexSrv, meshletSrv, lodCount, flags}
    const uint4 misc1 = instances.Load4(instanceBase + 112); // {lodsOff, verticesOff, trianglesOff, slotTableOffset}
    const float4 boundsCenterRadius = asfloat(instances.Load4(instanceBase + 64)); // 植生の風(高さ比・位相)用

    ByteAddressBuffer meshletData = (DescriptorHandle<ByteAddressBuffer>)misc0.y;
    const uint4 header = meshletData.Load4(visible.y * 32 + 16); // {cone, vertexOffset, triangleOffset, counts}
    const uint packedTriangle = meshletData.Load(misc1.z + (header.z + triangleIndex) * 4);

    ResolvedTriangle result;
    ByteAddressBuffer vertices = (DescriptorHandle<ByteAddressBuffer>)misc0.x;
    // 法線変換用の余因子行列(= det·M^-T の 3x3。normalize で det の大きさは消える)。
    // 位置と同じ 3x3 を法線に使うと非一様スケールで法線が歪む(法線は反変)。列のクロス積 3 本で
    // 逆行列なしに作れ、せん断を含む合成変換でも正しい。
    const float3 adjugate0 = cross(column1.xyz, column2.xyz);
    const float3 adjugate1 = cross(column2.xyz, column0.xyz);
    const float3 adjugate2 = cross(column0.xyz, column1.xyz);
    // 鏡映(det<0)インスタンスは bitangent 復元(w·cross(N,T))の向きが行列式の符号ぶん反転する。
    // handedness へ det 符号を掛けて補正する(ラスタ側の巻き順反転 i1↔i2 と対)。
    const float handednessSign =
        ((misc0.w & kMeshletInstanceFlagMirrored) != 0) ? -1.0 : 1.0;
    [unroll]
    for (uint corner = 0; corner < 3; ++corner)
    {
        const uint localVertex = (packedTriangle >> (corner * 8)) & 0xFF;
        const uint globalVertex = meshletData.Load(misc1.y + (header.y + localVertex) * 4);
        const MeshVertex vertex = LoadMeshVertex(vertices, globalVertex * kMeshVertexStrideBytes);
        // 植生の風: ラスタ(MS/SW)と**同じ関数・同じ時刻**で変位させる(位置復元がずれると UV/法線の補間が狂う)。
        // インポスタ: ラスタと同じ規則で quad をカメラ正対させ、UV をアトラスセルへ写す。
        float2 uv = vertex.uv;
        const float3 positionLocal = ApplyImpostorVertex(column0.xyz, column1.xyz, column2.xyz, column3.xyz,
            boundsCenterRadius, misc0.w, gResolveCameraPos, gResolveImpostorViewsPerAxis,
            ApplyFoliageWindRaw(column0.xyz, column1.xyz, column2.xyz, boundsCenterRadius,
                column3.xyz, misc0.w, vertices, globalVertex, vertex.position, gResolveWindSrv, true),
            uv);
        const float3 normalLocal = vertex.normal;
        result.uv[corner] = uv;
        result.positionWS[corner] = column0.xyz * positionLocal.x + column1.xyz * positionLocal.y
            + column2.xyz * positionLocal.z + column3.xyz;
        // 法線は反変 = 余因子行列(det·M^-T)で変換する(正規化はバリセントリック補間後)。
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

/** ピクセルステージ共通処理(VisBuffer デコード → evalSurface → G-Buffer パック)。無効画素は discard。 */
public GBufferOut VisBufferResolvePixelStage<M : IMaterial>(VisBufferResolveVsOut input)
{
    const uint2 pixel = uint2(input.position.xy);
    Texture2D<uint> visBuffer = (DescriptorHandle<Texture2D<uint>>)gVisBufferSrv;
    uint payload = visBuffer.Load(int3(pixel, 0));
    if (payload == 0)
    {
        discard; // クリア値 = 無効画素
    }
    payload -= 1;

    // **バケット早期棄却**: 頂点フェッチ(32B×3+変換×6)より先に、最小ロードで担当判定する。
    // バケット数ぶん draw が走るため、他バケット画素のコストはここで頭打ちになる。
    const uint2 slotRecord = FetchResolveSlotRecord(payload); // {paramOffset, bucketIndex}
    if (slotRecord.y != gResolveBucketIndex)
    {
        discard; // 他バケット(別マテリアル PSO)の画素。担当 draw が書く
    }

    const ResolvedTriangle triangle = FetchTriangle(payload);
    const float2 ndc = float2(
        input.position.x / float(gOutputWidth) * 2.0 - 1.0,
        1.0 - input.position.y / float(gOutputHeight) * 2.0);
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
    ctx.uv0 = triangle.uv[0] * bary.x + triangle.uv[1] * bary.y + triangle.uv[2] * bary.z;
    ctx.viewDirWS = normalize(gResolveCameraPos - ctx.positionWS);
    // TwoSided: 可視性は両面で確定済み(ラスタが cull None)。裏面画素は幾何法線(三角形の面法線)が視線と逆を
    // 向くので、頂点法線を反転して視線側へ向ける(SV_IsFrontFace 相当をワールド空間で再現)。
    if (gResolveTwoSided != 0)
    {
        const float3 faceNormal = cross(triangle.positionWS[1] - triangle.positionWS[0],
            triangle.positionWS[2] - triangle.positionWS[0]);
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

    ByteAddressBuffer paramsBuffer = (DescriptorHandle<ByteAddressBuffer>)gMaterialBufferSrv;
    M.ParameterType params = paramsBuffer.Load<M.ParameterType>(slotRecord.x);

    M material;
    const MaterialSurface surface = material.evalSurface(ctx, params);

    GBufferOut output;
    // alpha = シェーディングモデル(1.0 = 既定 / <0.5 = サブサーフェス+厚み / [0.5,0.75] = 植生+透過量 / 192/255 = クリアコート)。
    const float2 clearCoat = material.evalClearCoat(ctx, params);
    output.baseColor = float4(surface.baseColor, EncodeShadingModelGBufferAlpha(
        material.evalSubsurfaceThickness(ctx, params), material.evalFoliageTranslucency(ctx, params), clearCoat.x));
    output.normal = OctEncode(normalize(surface.normalWS));
    // 幾何スペキュラ AA(ラスタ経路の MeshMaterialPixelStage と同一の量・同一の式)。
    // b/a = クリアコートの量/粗さ(非コートは 0/0。ラスタ経路の MeshMaterialPixelStage と同一)。
    output.rm = EncodeGBufferRoughnessMetallic(FilterRoughnessGeometric(surface.roughness, normalDdxWS, normalDdyWS,
        gResolveSpecularAaStrength), surface.metallic, clearCoat);
    return output;
}
