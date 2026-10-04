using System;
using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>依存の種類(AssetSystemV2 §6)。パス = cooker が直接開いたファイル、Asset = AssetId 経由で解決した他アセット。</summary>
    public enum CookDependencyKind
    {
        Path,
        Asset,
    }

    /// <summary>
    /// 記録する依存の状態。**不在も入力**(Missing を記録しないと「無かったものが現れた」を検知できず、
    /// 参照先を後から追加しても永久に stale のまま = InputMappingContext で実際に起きる形)。
    /// </summary>
    public enum CookDependencyState
    {
        Present,
        Missing,
    }

    /// <summary>
    /// 照合時の観測結果。<see cref="Unknown"/>(アクセス拒否・一時 I/O 障害で観測できず)は
    /// 「再利用不可」であって「不在」ではない — 記録としては保存しない(Missing と混同すると、
    /// 拒否が解消した瞬間に「現れた」扱いで無駄に再 cook する上、Missing の記録が嘘になる)。
    /// </summary>
    public enum CookDependencyObservation
    {
        Present,
        Missing,
        Unknown,
    }

    /// <summary>
    /// cook 中に記録した依存 1 件。<see cref="Key"/> は機械横断で安定な識別子
    /// (パス依存 = <see cref="CookDependencyLocator.ToPortableKey"/> の仮想パス、Asset 依存 = AssetId 文字列)。
    /// <see cref="Path"/> は cook 時に解決した絶対パス(診断用。鍵にも照合にも使わない)。
    /// </summary>
    public readonly record struct CookSourceDependency(
        CookDependencyKind Kind, string Key, CookDependencyState State, string Hash, string Path);

    /// <summary>
    /// 依存の鍵 ⇔ 現在の機械上の絶対パスの往復(AssetSystemV2 §6「鍵の機械横断性」)。
    /// BuildKey に絶対パスを入れない = ワークスペースを別ドライブ/別マシンへ置いても同じ鍵になる
    /// (共有キャッシュ段の前提)。優先順: コンテンツマウント(/Game/…)→ project:/ → engine:/ → abs:(最後の手段)。
    /// </summary>
    public sealed class CookDependencyLocator
    {
        private const string EnginePrefix = "engine:/";
        private const string ProjectPrefix = "project:/";
        private const string AbsolutePrefix = "abs:";

        private readonly IContentMount? _mount;
        private readonly IAssetRegistry? _registry;
        private readonly string _engineDir;
        private readonly string _projectDir;

        public CookDependencyLocator(
            IContentMount? mount, IAssetRegistry? registry, string? engineDir = null, string? projectDir = null)
        {
            _mount = mount;
            _registry = registry;
            _engineDir = engineDir ?? string.Empty;
            _projectDir = projectDir ?? string.Empty;
        }

        /// <summary>現在の EditorPaths 構成から作る(App/CLI 共通。EditorPaths は起動後に変わり得るので呼ぶたびに作る)。</summary>
        public static CookDependencyLocator FromEditorPaths(IContentMount? mount, IAssetRegistry? registry) =>
            new(mount, registry, EditorPaths.EngineDir, EditorPaths.HasProject ? EditorPaths.ProjectDir : null);

        /// <summary>マウントもルートも知らない locator(単体テスト/ヘッドレス用。鍵は abs: に落ちる)。</summary>
        public static CookDependencyLocator Unrooted { get; } = new(null, null);

        /// <summary>絶対パス → 機械横断で安定な鍵。区切りは常に '/'。</summary>
        public string ToPortableKey(string absolutePath)
        {
            string full = System.IO.Path.GetFullPath(absolutePath);
            if (_mount != null)
            {
                foreach (PathPair root in _mount.Roots)
                {
                    if (!string.IsNullOrEmpty(root.ContentPath)
                        && TryRelative(root.ContentPath, full, out string relative))
                    {
                        return root.RootPath.TrimEnd('/') + "/" + relative;
                    }
                }
            }
            if (!string.IsNullOrEmpty(_projectDir) && TryRelative(_projectDir, full, out string projectRelative))
            {
                return ProjectPrefix + projectRelative;
            }
            if (!string.IsNullOrEmpty(_engineDir) && TryRelative(_engineDir, full, out string engineRelative))
            {
                return EnginePrefix + engineRelative;
            }
            return AbsolutePrefix + full.Replace('\\', '/');
        }

        /// <summary>鍵 → この機械上の絶対パス。解決できない(ルート未構成・マウント外)は null。</summary>
        public string? ToAbsolutePath(string key)
        {
            if (key.StartsWith(AbsolutePrefix, StringComparison.Ordinal))
            {
                return System.IO.Path.GetFullPath(key.Substring(AbsolutePrefix.Length));
            }
            if (key.StartsWith(ProjectPrefix, StringComparison.Ordinal))
            {
                return string.IsNullOrEmpty(_projectDir)
                    ? null : System.IO.Path.GetFullPath(System.IO.Path.Combine(_projectDir, key.Substring(ProjectPrefix.Length)));
            }
            if (key.StartsWith(EnginePrefix, StringComparison.Ordinal))
            {
                return string.IsNullOrEmpty(_engineDir)
                    ? null : System.IO.Path.GetFullPath(System.IO.Path.Combine(_engineDir, key.Substring(EnginePrefix.Length)));
            }
            return _mount != null && _mount.TryResolve(key, out string real) && !string.IsNullOrEmpty(real)
                ? System.IO.Path.GetFullPath(real) : null;
        }

        /// <summary>AssetId → ソース .znasset の絶対パス(索引+マウント)。未登録/マウント外は null(= 不在)。</summary>
        public string? ResolveAsset(AssetId id)
        {
            if (_registry == null || _mount == null
                || !_registry.TryGetAsset(id, out AssetRecord record)
                || !_mount.TryResolve(record.Path, out string real) || string.IsNullOrEmpty(real))
            {
                return null;
            }
            return System.IO.Path.GetFullPath(real);
        }

        /// <summary>
        /// 依存の現在状態を観測する。Missing は「ファイル/ディレクトリが無い」(FileNotFound/DirectoryNotFound)
        /// だけ。アクセス拒否やその他の I/O 失敗は <see cref="CookDependencyObservation.Unknown"/> —
        /// File.Exists は権限エラーを false に潰すので存在判定に使わない。
        /// </summary>
        public static CookDependencyObservation Observe(string? absolutePath, out string hash)
        {
            hash = string.Empty;
            if (string.IsNullOrEmpty(absolutePath))
            {
                return CookDependencyObservation.Missing;
            }
            try
            {
                // 主ソース・TryOpenSource と同じ識別値(.znasset は封筒の値 + SourceContentHash)。AssetSystemV2.md §6。
                hash = SourceIdentity.OfFile(absolutePath, "dep");
                return CookDependencyObservation.Present;
            }
            catch (Exception e) when (e is FileNotFoundException or DirectoryNotFoundException)
            {
                return CookDependencyObservation.Missing;
            }
            catch (Exception e) when (e is UnauthorizedAccessException or IOException or InvalidDataException)
            {
                return CookDependencyObservation.Unknown;
            }
        }

        private static bool TryRelative(string root, string full, out string relative)
        {
            relative = string.Empty;
            if (!PathHelper.IsUnderContentRoot(root, full))
            {
                return false;
            }
            string rootFull = System.IO.Path.GetFullPath(root);
            relative = System.IO.Path.GetRelativePath(rootFull, full).Replace('\\', '/');
            return relative != ".";
        }
    }
}
