module "ZnShaders.Shading.VisBufferResolveQuad";

import ZnShaders.Scene.MeshletGpuScene; // 可視リスト / インスタンス / メッシュレットヘッダ / スロット表の正典ローダ

// VisBuffer コンピュートリゾルブの**分類(エンジン)とリゾルブ(cook 済みマテリアル)が共有する契約**。
// cbuffer を持たない(分類 CS は自分のパス定数を b2 に置く = リゾルブモジュールの cbuffer を引き込まない)。
// cook 済み DXIL が読む形式なので ZnShaders/ に置く(MaterialCooker の CacheStamp に入る)。

/** 1 グループのレーン数 = 16 quad。cook 側(MaterialBake)の numthreads と C++ の dispatch 引数の計算と一致させる。 */
public static const uint kVisBufferResolveGroupSize = 64;
public static const uint kVisBufferResolveQuadsPerGroup = kVisBufferResolveGroupSize / 4;

/**
* quad コマンド(32bit): bit 0..13 = quad x / bit 14..27 = quad y(= 画素 / 2)/ bit 28..31 = カバレッジ
* (bit i = quad 内の画素 i がこのバケット。0=左上 1=右上 2=左下 3=右下 = コンピュート微分の 1D quad 配置と同じ)。
*/
public uint2 VisBufferResolveQuadPosition(uint command)
{
    return uint2(command & 0x3FFFu, (command >> 14) & 0x3FFFu);
}
public uint VisBufferResolveQuadCoverage(uint command)
{
    return command >> 28;
}
public uint VisBufferResolvePackQuadCommand(uint2 quad, uint coverage)
{
    return (quad.x & 0x3FFFu) | ((quad.y & 0x3FFFu) << 14) | (coverage << 28);
}
/** quad 内の画素 i(0..3)の画面上のずれ(= コンピュート微分の 1D quad 配置)。 */
public uint2 VisBufferResolveQuadPixelOffset(uint index)
{
    return uint2(index & 1u, index >> 1);
}

/**
* payload(0 始まり)→ スロットレコード {パラメータブロック offset, バケット語} の**最小ロード**(~5 ロード)。
* 分類 CS(画素 → バケット)とリゾルブ(パラメータブロック offset)が使う。slot は画素の**三角形**の材質(payload の下位 7 bit。
* 多材質クラスタは範囲表から引く = +1 + ⌈範囲 / 4⌉ ロード、単一材質は追加ロード 0。Docs/Design/MeshletMultiMaterialClusters.md R9)。
*/
public uint2 FetchResolveSlotRecordFrom(uint visibleListSrv, uint instancesSrv, uint meshesSrv, uint slotsSrv, uint payload)
{
    const uint slot = payload >> 7;

    // レコードの読み方は MeshletGpuScene の正典ローダ(オフセットを手書きしない。使わない欄の Load はコンパイラが消す)。
    const uint2 visible = LoadVisibleListEntry(visibleListSrv, slot); // {instanceIndex, meshletIndex}
    const MeshletInstanceRecord instance = LoadMeshletInstance(instancesSrv, meshesSrv, visible.x);

    ByteAddressBuffer meshletData = instance.MeshletData();
    const uint4 header = LoadMeshletHeader(meshletData, visible.y);
    return LoadMeshletSlotRecordOfTriangle(slotsSrv, meshletData, instance, header, payload & 0x7Fu); // {paramOffset, bucketWord}
}
