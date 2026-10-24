using System;
using System.IO;
using ZenEditor.Core.Assets;
using ZenEditor.Mathematics;

namespace ZenEditor.Effect.Compile
{
    /// <summary>参照先の Effect(保存済みのソース)と名前(生成コードの名前に使う = 同じ参照先なら同じソース)。</summary>
    public sealed record EffectReferenceTarget(EffectAsset Asset, string Name);

    /// <summary>参照先 Effect を AssetId から引く(見つからなければ null)。cook は依存として記録しながら読む。</summary>
    public delegate EffectReferenceTarget? EffectReferenceResolver(AssetId id);

    public static class EffectReferenceResolvers
    {
        /// <summary>AssetId → ソースの実パス → デシリアライズ。</summary>
        public static EffectReferenceResolver FromPaths(Func<AssetId, string?> pathOf, AssetSerializer serializer) => id =>
        {
            string? path = pathOf(id);
            if (string.IsNullOrEmpty(path) || !File.Exists(path) || serializer.Read(path) is not EffectAsset asset)
            {
                return null;
            }
            return new EffectReferenceTarget(asset, Path.GetFileNameWithoutExtension(path));
        };

        /// <summary>アセット索引とマウントから引く(エディタ・CLI)。</summary>
        public static EffectReferenceResolver FromRegistry(IAssetRegistry registry, IContentMount mount, AssetSerializer serializer) =>
            FromPaths(id => registry.TryGetAsset(id, out AssetRecord record)
                && mount.TryResolve(record.Path, out string real) && !string.IsNullOrEmpty(real)
                    ? Path.GetFullPath(real) : null, serializer);
    }

    /// <summary>参照から展開した Part の置き場所(EffectSystem.md §1-1)。直接の Part には無い。</summary>
    public sealed class EffectReferencePlacement
    {
        public required EffectReference Reference { get; init; }

        /// <summary>参照先の名前(生成コード・統計の表示)。</summary>
        public required string EffectName { get; init; }

        /// <summary>インスタンスの seed に混ぜる値(参照の Id から。0 にはしない)。</summary>
        public required uint SeedSalt { get; init; }

        /// <summary>この参照の Input ブロックの先頭(バイト)。カーネルはここからの相対オフセットで読む。</summary>
        public required uint InputBase { get; init; }

        /// <summary>親 Effect ローカルへの変換(列ベクトル規約 = m * v)。Part の変換 = インスタンスの変換 * これ。</summary>
        public required Matrix44f LocalToParent { get; init; }
    }

    /// <summary>親の Input の値を参照の Input ブロックへ写す 1 件(16B スロット。ランタイムが親の Input を書くときに一緒に書く)。</summary>
    public readonly record struct EffectInputCopy(uint Source, uint Destination);
}
