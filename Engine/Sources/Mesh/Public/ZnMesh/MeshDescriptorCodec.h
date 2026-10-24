#pragma once

#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
    class MeshDescriptor;

    //==================================================================
    // MeshDescriptorCodec — MeshDescriptor 全体の versioned バイナリ保存形。
    //
    // 役割: オーサリング表現(point/faceVertex/polygon/group・固定属性・スキン・モーフ・任意属性)を
    // **情報を落とさずに**ファイルへ置くための codec。cook 産物(ZPRB)でも flatten 済み輸送物(ZMGI)でもない。
    // source .znasset の bulk 行に置けば、cook 側で三角形化/接線/ウェイト方針を変えても再 import が不要になる。
    //
    // 派生データ(edge・point→faceVertex 参照)は書かない。読み込み後は遅延再構築に任せる。
    //
    // レイアウト(little-endian・全 POD。数値は生バイト):
    //   [magic u32 'ZMDS'][version u16 = 1][reserved u16 = 0]
    //   [pointCount u32][faceVertexCount u32][polygonCount u32][polygonGroupCount u32]
    //   [skinJointCount u32][morphTargetCount u32][customAttributeCount u32 × 4(Point/FaceVertex/Polygon/PolygonGroup)]
    //   [texCoordChannels u32 = 8][colorChannels u32 = 4][skinInfluences u32 = 8]  ※自己検証(定数が変わったら昇版)
    //   positions      : f32 × 3 × pointCount
    //   faceVertexPts  : u32 × faceVertexCount
    //   polygons       : {firstFaceVertex u32, faceVertexCount u32, polygonGroup u32, smoothingGroup u32, smoothingMode u8, pad u8×3} × polygonCount
    //   polygonGroups  : {name string, importedMaterialIndex u32} × polygonGroupCount
    //   point channels : sourceIndices(u32), skinWeights(MeshPointSkinWeights 52B)
    //   fv channels    : normals, tangents, bitangents(f32×3), texCoords[8](f32×2), colors[4](f32×4)
    //   skinJoints     : {pathHash u64, inverseBind f32 × 12} × skinJointCount
    //   morphTargets   : {name string, pointDeltas channel(f32×3 × pointCount), faceVertexNormalDeltas channel(f32×3 × faceVertexCount)} × morphTargetCount
    //   customAttrs ×4 : {name string, type u8, pad u8×3, channel(stride × elementCount)} × count
    //   string  = [len u32][utf-8 bytes]
    //   channel = [hasStorage u8] + (hasStorage ? [written u8 × n][values T × n] : 無し)
    // 読みは magic/version/全カウント/サイズ整合を検証し、不正なら false(out は空にする・fail-loud)。
    //==================================================================

    inline constexpr uint32_t kMeshDescriptorBlobMagic{ 0x5344'4D5Au };  // 'ZMDS'(LE で "ZMDS")
    inline constexpr uint16_t kMeshDescriptorBlobVersion{ 1 };

    /** MeshDescriptor → blob。派生接続情報は含まない。 */
    [[nodiscard]] std::vector<std::byte> BuildMeshDescriptorBlob(const MeshDescriptor& mesh);

    /** blob → MeshDescriptor(out は先に Clear される)。不正 blob は false・out は空。 */
    [[nodiscard]] bool ParseMeshDescriptorBlob(zen::Span<const std::byte> blob, MeshDescriptor& outMesh);
}
