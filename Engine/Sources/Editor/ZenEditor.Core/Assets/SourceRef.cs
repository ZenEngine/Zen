using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>ソース参照の解決方式。別リポジトリ運用を主軸に据える。</summary>
    public enum SourceRootKind
    {
        /// <summary>論理ルート相対(別リポジトリのソース。実体パスは各マシンのローカル設定で解決)。主軸。</summary>
        NamedRoot,

        /// <summary>プロジェクト相対(プロジェクトに取り込んだソース)。</summary>
        Project,

        /// <summary>絶対パス(ローカルのスクラッチ。マシンローカル割り切り)。</summary>
        Absolute,
    }

    /// <summary>
    /// インポート元ファイルへの可搬な参照。物理の絶対パスは焼かず、論理ルート + ルート相対で持つ。
    /// 実体は <see cref="ISourceRootRegistry"/> がマシンローカルに解決する。解決に失敗しても
    /// <see cref="FileName"/> + ハッシュ(<see cref="AssetImportRecord"/> 側)で再リンクできる。
    /// </summary>
    public sealed record SourceRef
    {
        public required SourceRootKind Kind { get; init; }

        /// <summary><see cref="SourceRootKind.NamedRoot"/> のときの論理ルート名("ArtDepot" 等)。</summary>
        public string? RootId { get; init; }

        /// <summary>ルート相対パス、または <see cref="SourceRootKind.Absolute"/> のときは絶対パス。</summary>
        public required string Path { get; init; }

        /// <summary>再リンク検索用のファイル名(パスが切れてもハッシュと併せて辿れる)。</summary>
        public required string FileName { get; init; }

        public static SourceRef Named(string rootId, string relativePath) => new()
        {
            Kind = SourceRootKind.NamedRoot,
            RootId = rootId,
            Path = Normalize(relativePath),
            FileName = System.IO.Path.GetFileName(relativePath),
        };

        public static SourceRef ProjectRelative(string relativePath) => new()
        {
            Kind = SourceRootKind.Project,
            Path = Normalize(relativePath),
            FileName = System.IO.Path.GetFileName(relativePath),
        };

        public static SourceRef Absolute(string absolutePath) => new()
        {
            Kind = SourceRootKind.Absolute,
            Path = absolutePath,
            FileName = System.IO.Path.GetFileName(absolutePath),
        };

        // 区切りを '/' に正規化(リポジトリ間・OS 間で安定させる)。
        private static string Normalize(string path) => path.Replace('\\', '/');
    }
}
