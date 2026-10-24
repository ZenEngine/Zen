using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>ソース参照の解決方式。別リポジトリ運用を主軸に据える。</summary>
    public enum SourceRootKind
    {
        /// <summary>論理ルート相対(別リポジトリのソース。実体パスは各マシンのローカル設定で解決)。主軸。</summary>
        NamedRoot,

        /// <summary>
        /// プロジェクトルート相対。プロジェクト外(同一ドライブ)も <c>../RawAssets/x.fbx</c> のように遡って指せる
        /// (リポジトリを Project/ と RawAssets/ の兄弟構成で管理していれば、どこにチェックアウトしても相対関係が保たれる)。
        /// </summary>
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

        /// <summary>
        /// 封筒/台帳に書く可搬な 1 文字列。<see cref="SourceRootKind.NamedRoot"/> = <c>root://&lt;RootId&gt;/&lt;相対&gt;</c>、
        /// <see cref="SourceRootKind.Project"/> = ルート無しの相対パス、<see cref="SourceRootKind.Absolute"/> = 絶対パス。
        /// 旧記録(絶対パスだけ)はそのまま Absolute として読める(<see cref="Parse"/>)。
        /// </summary>
        public string Encode() => Kind switch
        {
            SourceRootKind.NamedRoot => NamedRootScheme + RootId + "/" + Path,
            _ => Path,
        };

        /// <summary><see cref="Encode"/> の逆。空文字/壊れた root:// は null。</summary>
        public static SourceRef? Parse(string? encoded)
        {
            if (string.IsNullOrWhiteSpace(encoded))
            {
                return null;
            }
            if (encoded.StartsWith(NamedRootScheme, System.StringComparison.Ordinal))
            {
                string rest = encoded.Substring(NamedRootScheme.Length);
                int slash = rest.IndexOf('/');
                if (slash <= 0 || slash == rest.Length - 1)
                {
                    return null;
                }
                return Named(rest.Substring(0, slash), rest.Substring(slash + 1));
            }
            return System.IO.Path.IsPathRooted(encoded) ? Absolute(encoded) : ProjectRelative(encoded);
        }

        private const string NamedRootScheme = "root://";

        // 区切りを '/' に正規化(リポジトリ間・OS 間で安定させる)。
        private static string Normalize(string path) => path.Replace('\\', '/');
    }
}
