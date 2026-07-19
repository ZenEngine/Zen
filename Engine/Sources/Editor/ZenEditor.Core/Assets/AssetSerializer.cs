using System;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// Asset ⇄ .znasset の橋。編集プロパティは <see cref="FieldTaggedSerializer"/>('ZTFS'・FieldId タグ付き=
    /// rename 耐性・未知フィールド保持)で Payload に、bulk(画像など)は
    /// <see cref="IAssetWithSourceBulk"/> 経由で末尾チャンクに。型分岐は持たない。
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
            uint typeId = AssetTypeKey.Of(asset.GetType());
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

            if (asset is IAssetWithSourceBulk { SourceBulk: { } bulk })
            {
                return AssetFile.ToBytes(header, payload, new[] { bulk.Load() });
            }
            return AssetFile.ToBytes(header, payload, Array.Empty<byte[]>());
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
            if (instance is IAssetWithSourceBulk withBulk && header.BulkChunks.Count > 0)
            {
                withBulk.AttachSourceBulk(new AssetBulkData(realPath, header.BulkChunks[0]));
            }
            if (instance is Asset asset)
            {
                asset.SetAssetId(header.AssetId); // アセットは自身の id を持つ(ヘッダ由来)
            }
            return instance as Asset;
        }
    }
}
