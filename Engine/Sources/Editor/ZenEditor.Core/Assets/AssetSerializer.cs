using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// Asset ⇄ .znasset の橋。編集プロパティは <see cref="FieldTaggedSerializer"/>('ZTFS'・名前キー・
    /// リネームは alias 移行窓・未知フィールドは警告付き破棄)で Payload に、bulk(画像など)は宣言的スロット
    /// (<see cref="AssetBulkMap"/> — [ZnProperty] 付き AssetBulkData プロパティ)を BulkNames で
    /// パス束縛して末尾チャンクに。型分岐は持たない。
    /// トップレベルの payload は常に ZTFS(旧 'ZTBS' の読み互換は撤去済み=AssetSystemV2 で全アセット移行完了)。
    /// </summary>
    public sealed class AssetSerializer
    {
        private static readonly FieldTaggedSerializer FieldTagged = new();
        private readonly IAssetTypeRegistry _types;

        public AssetSerializer(IAssetTypeRegistry types) => _types = types;

        /// <summary>アセット → .znasset バイト列(プロパティ payload + 任意 bulk)。</summary>
        public byte[] Write(Asset asset, AssetId id, string? editorMetadata)
        {
            AssetTypeId typeId = AssetTypeId.Of(asset.GetType());
            var header = new AssetFileHeader
            {
                AssetId = id,
                AssetTypeId = typeId,
                SchemaVersion = (uint)asset.Version,
                EditorMetadata = editorMetadata,
                Thumbnail = (asset as IAssetWithThumbnail)?.BuildThumbnail(),
                RegistryMeta = AssetRegistryMeta.Build(asset),
            };

            // ImportMap は Dependency Visitor が機械生成する(手動申告 API は存在しない)。
            foreach (AssetDependency dependency in AssetDependencyVisitor.Visit(asset))
            {
                header.Imports.Add(new AssetImport(dependency.Id, dependency.Kind));
            }

            byte[] payload = FieldTagged.SerializeRuntime(asset); // 実型でプロパティを直列化

            // 単一オブジェクト型 = ExportMap 1 行(subId=0)。dataOffset/Size は Payload セクション内相対。
            header.Exports.Add(new AssetExport(0, typeId, 0, 0, 0, (ulong)payload.Length));

            // 宣言的 bulk スロット(パス ordinal 順)。BulkNames が行番号でなくパスで束縛する。
            IReadOnlyList<(string Path, AssetBulkData Bulk)> bulks = AssetBulkMap.Collect(asset);
            if (bulks.Count == 0)
            {
                return AssetFile.ToBytes(header, payload, Array.Empty<byte[]>());
            }
            foreach ((string path, _) in bulks)
            {
                header.BulkNames.Add(path);
            }
            return AssetFile.ToBytes(header, payload, bulks.Select(b => b.Bulk.Load()).ToArray());
        }

        /// <summary>.znasset(実パス)→ アセット(プロパティ復元)。型はヘッダの型 ID から逆引き。</summary>
        public Asset? Read(string realPath)
        {
            if (!AssetFile.TryReadHeader(realPath, out AssetFileHeader header)
                || !_types.TryGetTypeByWireId(header.AssetTypeId, out Type? type) || type == null)
            {
                return null;
            }

            byte[] payload = AssetFile.ReadPayload(realPath, header);
            object instance = payload.Length > 0
                ? FieldTagged.DeserializeRuntime(payload, type) // 'ZTFS'(magic 不一致は InvalidDataException=fail-loud)
                : Activator.CreateInstance(type)!;

            // bulk(ピクセル等)を遅延で差し戻す。寸法/形式は payload から復元済み。
            if (header.BulkChunks.Count > 0)
            {
                if (header.BulkNames.Count == header.BulkChunks.Count)
                {
                    for (int i = 0; i < header.BulkChunks.Count; i++)
                    {
                        // 未知パス(スロット削除後の旧ファイル)は skip = 再保存で消える(未知フィールドと同方針)。
                        AssetBulkMap.TryAttach(instance, header.BulkNames[i],
                            new AssetBulkData(realPath, header.BulkChunks[i]));
                    }
                }
                else
                {
                    // 旧形式(無名)。宣言スロットが 1 個の型だけ行 0 を束縛(再保存で名前付きへ移行)。
                    AssetBulkMap.TryAttachLegacySingle(instance, new AssetBulkData(realPath, header.BulkChunks[0]));
                }
            }
            if (instance is Asset asset)
            {
                asset.SetAssetId(header.AssetId); // アセットは自身の id を持つ(ヘッダ由来)
            }
            return instance as Asset;
        }
    }
}
