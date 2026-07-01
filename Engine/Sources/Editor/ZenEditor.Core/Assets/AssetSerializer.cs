using System;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// Asset ⇄ .znasset の橋。編集プロパティは <see cref="TaggedBinarySerializer"/> で Payload に、
    /// bulk(画像など)は <see cref="IAssetWithSourceBulk"/> 経由で末尾チャンクに。型分岐は持たない。
    /// </summary>
    public sealed class AssetSerializer
    {
        private static readonly TaggedBinarySerializer Tagged = new();
        private readonly IAssetTypeRegistry _types;

        public AssetSerializer(IAssetTypeRegistry types) => _types = types;

        /// <summary>アセット → .znasset バイト列(プロパティ payload + 任意 bulk)。</summary>
        public byte[] Write(Asset asset, AssetId id, string? editorMetadata)
        {
            var header = new AssetFileHeader
            {
                AssetId = id,
                AssetTypeId = AssetTypeKey.Of(asset.GetType()),
                SchemaVersion = (uint)asset.Version,
                EditorMetadata = editorMetadata,
                Thumbnail = (asset as IAssetWithThumbnail)?.BuildThumbnail(),
            };

            byte[] payload = Tagged.SerializeRuntime(asset); // 実型でプロパティを直列化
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
                ? Tagged.DeserializeRuntime(payload, type)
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
