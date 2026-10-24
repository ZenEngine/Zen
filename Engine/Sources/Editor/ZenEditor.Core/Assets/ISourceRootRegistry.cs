using System;
using System.Collections.Generic;
using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 論理ソースルート(名前)→ ローカル絶対パスの対応を持つ、マシンローカルな解決器。
    /// 別リポジトリ運用の要: アセットは論理参照だけ焼き、各開発者が自分のチェックアウト先を
    /// ここにマップする(Perforce ワークスペース / USD asset resolver と同型)。
    /// </summary>
    public interface ISourceRootRegistry
    {
        /// <summary>論理ルートをローカル絶対パスへマップする(マシンローカル設定)。</summary>
        void SetRoot(string rootId, string localAbsolutePath);

        bool TryGetRoot(string rootId, out string localAbsolutePath);

        IReadOnlyDictionary<string, string> Roots { get; }

        /// <summary>プロジェクトルート(<see cref="SourceRootKind.Project"/> の解決基点)。</summary>
        string? ProjectRoot { get; set; }

        /// <summary>参照を絶対パスへ解決する。ルート未マップ/未設定なら false。</summary>
        bool TryResolve(SourceRef source, out string absolutePath);

        /// <summary>
        /// 絶対パスから可搬な参照を作る。優先順: (1) プロジェクトルートから相対化できる(同一ドライブ。プロジェクト外は
        /// <c>..</c> で遡る)なら <see cref="SourceRootKind.Project"/>、(2) 登録ルート配下なら <see cref="SourceRootKind.NamedRoot"/>、
        /// (3) どちらも無理(別ドライブ/UNC・プロジェクト未ロード)なら <see cref="SourceRootKind.Absolute"/>。
        /// </summary>
        SourceRef Make(string absolutePath);

        /// <summary><see cref="Make"/> + <see cref="SourceRef.Encode"/>(封筒/台帳に書く 1 文字列)。</summary>
        string MakePortable(string absolutePath) => Make(absolutePath).Encode();

        /// <summary>可搬な 1 文字列(<see cref="SourceRef.Parse"/>)を絶対パスへ。解決不能は false(存在確認はしない)。</summary>
        bool TryResolvePortable(string? encoded, out string absolutePath)
        {
            absolutePath = string.Empty;
            return SourceRef.Parse(encoded) is { } source && TryResolve(source, out absolutePath);
        }
    }

    internal sealed class SourceRootRegistry : ISourceRootRegistry
    {
        private readonly Dictionary<string, string> _roots = new(StringComparer.OrdinalIgnoreCase);

        private string? _projectRoot;

        public IReadOnlyDictionary<string, string> Roots => _roots;

        /// <summary>明示設定が無ければロード中のプロジェクト(<see cref="EditorPaths.ProjectDir"/>)。未ロードは null。</summary>
        public string? ProjectRoot
        {
            get => _projectRoot ?? (EditorPaths.HasProject ? EditorPaths.ProjectDir : null);
            set => _projectRoot = value;
        }

        public void SetRoot(string rootId, string localAbsolutePath) =>
            _roots[rootId] = TrimEnd(System.IO.Path.GetFullPath(localAbsolutePath));

        public bool TryGetRoot(string rootId, out string localAbsolutePath) =>
            _roots.TryGetValue(rootId, out localAbsolutePath!);

        public bool TryResolve(SourceRef source, out string absolutePath)
        {
            switch (source.Kind)
            {
                case SourceRootKind.Absolute:
                    absolutePath = source.Path;
                    return true; // 解決 ≠ 存在確認(欠落は呼び出し側が relink 等で扱う)

                case SourceRootKind.Project:
                    if (ProjectRoot is { } proj)
                    {
                        absolutePath = System.IO.Path.GetFullPath(System.IO.Path.Combine(proj, source.Path));
                        return true;
                    }
                    break;

                case SourceRootKind.NamedRoot:
                    if (source.RootId is { } id && _roots.TryGetValue(id, out string? root))
                    {
                        absolutePath = System.IO.Path.GetFullPath(System.IO.Path.Combine(root, source.Path));
                        return true;
                    }
                    break;
            }
            absolutePath = string.Empty;
            return false;
        }

        public SourceRef Make(string absolutePath)
        {
            string full = System.IO.Path.GetFullPath(absolutePath);

            // (1) プロジェクトルート相対(同一ドライブなら外側も '..' で指せる)。
            if (ProjectRoot is { } proj)
            {
                string rel = System.IO.Path.GetRelativePath(proj, full);
                if (!System.IO.Path.IsPathRooted(rel) && rel != ".")
                {
                    return SourceRef.ProjectRelative(rel);
                }
            }

            // (2) 登録ルート配下(最長一致のルートを採る)。
            string? bestId = null;
            string bestRoot = string.Empty;
            foreach ((string id, string root) in _roots)
            {
                if (IsUnder(full, root) && root.Length > bestRoot.Length)
                {
                    bestId = id;
                    bestRoot = root;
                }
            }
            if (bestId != null)
            {
                return SourceRef.Named(bestId, Relative(bestRoot, full));
            }

            // (3) 別ドライブ/UNC・プロジェクト未ロード = ローカル割り切り。
            return SourceRef.Absolute(full);
        }

        private static bool IsUnder(string path, string root)
        {
            string p = path.Replace('\\', '/');
            string r = TrimEnd(root).Replace('\\', '/') + "/";
            return p.StartsWith(r, StringComparison.OrdinalIgnoreCase);
        }

        private static string Relative(string root, string full) =>
            System.IO.Path.GetRelativePath(root, full).Replace('\\', '/');

        private static string TrimEnd(string path) => path.TrimEnd('/', '\\');
    }
}
