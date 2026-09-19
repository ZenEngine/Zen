using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// <see cref="ISceneMeshComposer"/> の実装。StaticMeshAsset/SkinnedMeshAsset(オーサリング型)を構築し、
    /// geometry blob を bulk[0] に載せて AssetSerializer で最終 .znasset を書く。
    /// ImportMap は Visitor が Materials/Skeleton から機械生成する(手動申告なし)。
    /// </summary>
    public sealed class MeshSourceComposer : ISceneMeshComposer
    {
        private readonly AssetSerializer _serializer;
        private readonly IContentStore _content;

        public MeshSourceComposer(IAssetTypeRegistry types, IContentStore content)
        {
            _serializer = new AssetSerializer(types);
            _content = content;
        }

        public AssetId? ComposeInto(string targetFolderVirtual, string assetFileName, string nodeName,
            byte[] geometryBytes, bool skinned, AssetId skeleton,
            IReadOnlyList<(string ImportedName, AssetId Material)> slots,
            IReadOnlyList<byte[]>? geometryLods = null)
        {
            slots = PadSlots(slots, RequiredSlotCount(geometryBytes));
            var materials = slots
                .Select(slot => new StaticMaterialSlot
                {
                    ImportedName = slot.ImportedName,
                    Material = new HardAssetId<Material.MaterialAsset>(slot.Material),
                })
                .ToList();
            // 新規 import: 永続順 = imported 順なので map は identity。
            var slotMap = new List<uint>(Enumerable.Range(0, slots.Count).Select(i => (uint)i));

            Asset asset;
            if (skinned)
            {
                if (!skeleton.IsValid)
                {
                    return null; // skinned は骨格必須(fail-loud)
                }
                var skinnedAsset = new SkinnedMeshAsset
                {
                    Name = nodeName,
                    Skeleton = new HardAssetId<SkeletonAsset>(skeleton),
                    Materials = materials,
                    ImportedMaterialSlotMap = slotMap,
                    Geometry = new AssetBulkData(geometryBytes),
                };
                skinnedAsset.SetGeometryLods(ToBulks(geometryLods)); // 離散 LOD(LOD1..)
                asset = skinnedAsset;
            }
            else
            {
                asset = new StaticMeshAsset
                {
                    Name = nodeName,
                    Materials = materials,
                    ImportedMaterialSlotMap = slotMap,
                    Geometry = new AssetBulkData(geometryBytes),
                };
            }

            MeshSourceData.Refresh(asset); // 要約+ハッシュ(壊れた ZMGI は InvalidDataException = import 失敗)
            AssetId id = AssetId.New(); // GUID 採番は C#(最終アセットの所有者)
            byte[] bytes = _serializer.Write(asset, id, editorMetadata: null);
            return _content.TryWriteAsset(targetFolderVirtual, assetFileName, bytes, out _) ? id : null;
        }

        /// <summary>byte[] 列 → bulk 列(個数任意。LOD1.. の順)。</summary>
        private static List<AssetBulkData>? ToBulks(IReadOnlyList<byte[]>? geometryLods)
        {
            if (geometryLods == null || geometryLods.Count == 0)
            {
                return null;
            }
            var bulks = new List<AssetBulkData>(geometryLods.Count);
            foreach (byte[] lod in geometryLods)
            {
                bulks.Add(new AssetBulkData(lod));
            }
            return bulks;
        }

        public bool MergeReimport(string existingRealPath, byte[] geometryBytes, IReadOnlyList<string> importedNames,
            IReadOnlyList<byte[]>? geometryLods = null)
        {
            importedNames = PadNames(importedNames, RequiredSlotCount(geometryBytes));
            Asset? loaded = null;
            try
            {
                loaded = _serializer.Read(existingRealPath);
            }
            catch (Exception e) when (e is IOException or InvalidDataException)
            {
                // 旧形式(native ZPRB source)= ZTFS として読めない → 下の migration フォールバックへ。
            }

            Asset existing;
            AssetId identity = loaded?.AssetId ?? AssetId.Empty;
            switch (loaded)
            {
                case StaticMeshAsset staticMesh:
                {
                    (staticMesh.Materials, staticMesh.ImportedMaterialSlotMap) =
                        MergeSlots(staticMesh.Materials, importedNames);
                    staticMesh.Geometry = new AssetBulkData(geometryBytes);
                    existing = staticMesh;
                    break;
                }
                case SkinnedMeshAsset skinnedMesh:
                {
                    (skinnedMesh.Materials, skinnedMesh.ImportedMaterialSlotMap) =
                        MergeSlots(skinnedMesh.Materials, importedNames);
                    skinnedMesh.Geometry = new AssetBulkData(geometryBytes);
                    // LOD は全量差し替え(ソースの LOD 構成が真実。減った LOD スロットは null に戻る)。
                    skinnedMesh.SetGeometryLods(ToBulks(geometryLods));
                    existing = skinnedMesh;
                    break;
                }
                default:
                {
                    // 旧形式(native product が source を兼ねていた時代)からの migration:
                    // **AssetId は維持**(レベル/エンティティの参照を壊さない)して新形式で作り直す。
                    // マテリアル割当は名前のみ(旧形式に割当情報は無い)— Import Into Level か手動で再割当。
                    if (!AssetFile.TryReadHeader(existingRealPath, out AssetFileHeader header)
                        || (header.AssetTypeId != AssetTypeId.Hash("Zen.StaticMesh")
                            && header.AssetTypeId != AssetTypeId.Hash("Zen.SkinnedMesh")))
                    {
                        return false;
                    }
                    (List<StaticMaterialSlot> slots, List<uint> map) =
                        MergeSlots(new List<StaticMaterialSlot>(), importedNames);
                    if (header.AssetTypeId == AssetTypeId.Hash("Zen.SkinnedMesh"))
                    {
                        var migrated = new SkinnedMeshAsset
                        {
                            Name = Path.GetFileNameWithoutExtension(existingRealPath),
                            Materials = slots,
                            ImportedMaterialSlotMap = map,
                            Geometry = new AssetBulkData(geometryBytes),
                            // Skeleton は旧 payload(native)から取れない。cook が fail-loud で教える。
                        };
                        migrated.SetGeometryLods(ToBulks(geometryLods));
                        existing = migrated;
                    }
                    else
                    {
                        existing = new StaticMeshAsset
                        {
                            Name = Path.GetFileNameWithoutExtension(existingRealPath),
                            Materials = slots,
                            ImportedMaterialSlotMap = map,
                            Geometry = new AssetBulkData(geometryBytes),
                        };
                    }
                    identity = header.AssetId;
                    break;
                }
            }
            MeshSourceData.Refresh(existing); // 要約+ハッシュ
            // 同一 AssetId で焼き直す(identity 維持=参照は壊れない)。
            byte[] bytes = _serializer.Write(existing, identity, editorMetadata: null);
            File.WriteAllBytes(existingRealPath, bytes);
            return true;
        }

        /// <summary>
        /// ジオメトリが参照する slot 数(max MaterialSlot + 1)。FBX にマテリアルが無いノード(scene.json の
        /// materials=[])でもサブメッシュは slot 0 を参照するので、スロット表は最低その数だけ要る。
        /// 足りないと cook が「slot map 範囲外(code 6)」で失敗し、配置しても何も描かれない。
        /// </summary>
        public static int RequiredSlotCount(byte[] geometryBytes)
        {
            if (!MeshGeometryView.TryParse(geometryBytes, out MeshGeometryView view, out _))
            {
                return 0; // 壊れた ZMGI は後段の Refresh が fail-loud で報告する
            }
            int maxSlot = -1;
            foreach (StaticMeshSubMesh subMesh in view.SubMeshes)
            {
                maxSlot = Math.Max(maxSlot, (int)subMesh.MaterialSlot);
            }
            return maxSlot + 1;
        }

        /// <summary>slot 表を required 個まで既定マテリアル("Material_N"、未割当)で埋める(足りていれば不変)。</summary>
        public static IReadOnlyList<(string ImportedName, AssetId Material)> PadSlots(
            IReadOnlyList<(string ImportedName, AssetId Material)> slots, int required)
        {
            if (slots.Count >= required)
            {
                return slots;
            }
            var padded = new List<(string ImportedName, AssetId Material)>(slots);
            for (int i = padded.Count; i < required; i++)
            {
                padded.Add(($"Material_{i}", AssetId.Empty));
            }
            return padded;
        }

        /// <summary><see cref="PadSlots"/> の名前だけ版(再 import の imported 名リスト用)。</summary>
        public static IReadOnlyList<string> PadNames(IReadOnlyList<string> names, int required)
        {
            if (names.Count >= required)
            {
                return names;
            }
            var padded = new List<string>(names);
            for (int i = padded.Count; i < required; i++)
            {
                padded.Add($"Material_{i}");
            }
            return padded;
        }

        /// <summary>
        /// slot マージ(純関数)。規則:
        ///  - ImportedName 一致 → 既存 slot(ユーザーの Material 割当)を保持
        ///  - 新名 → 末尾に追加(Material 未割当)
        ///  - FBX から消えた名前 → **保持**(削除はユーザーの決定。孤立 slot は product 上の穴=無害)
        /// slotMap[i] = importedNames[i] に対応する永続 index(cook が submesh.materialSlot を変換する)。
        /// </summary>
        public static (List<StaticMaterialSlot> Merged, List<uint> SlotMap) MergeSlots(
            IReadOnlyList<StaticMaterialSlot> existing, IReadOnlyList<string> importedNames)
        {
            var merged = existing.Select(slot => new StaticMaterialSlot
            {
                ImportedName = slot.ImportedName,
                Material = slot.Material,
            }).ToList();

            var slotMap = new List<uint>(importedNames.Count);
            foreach (string importedName in importedNames)
            {
                int index = merged.FindIndex(slot =>
                    string.Equals(slot.ImportedName, importedName, StringComparison.Ordinal));
                if (index < 0)
                {
                    index = merged.Count;
                    merged.Add(new StaticMaterialSlot { ImportedName = importedName });
                }
                slotMap.Add((uint)index);
            }
            return (merged, slotMap);
        }
    }
}
