using System.Collections.Generic;

namespace ZenEditor.Core
{
    public struct PathPair
    {
        /// <summary>仮想ルート（例: "/Assets"）。</summary>
        public string RootPath;
        /// <summary>実フォルダ（例: "E:/Zen/Engine/Assets"）。</summary>
        public string ContentPath;
    }

    /// <summary>
    /// 仮想アセットパスと実ファイルパスの対応を保持するレジストリ。
    /// 既定では何も登録されていないため、ホスト側 (ZenEditor.App) が起動時に
    /// <see cref="Configure"/> でコンテンツルートを登録する。
    /// </summary>
    public sealed class LongPackagePathsSingleton
    {
        private static readonly LongPackagePathsSingleton _instance = new();

        public static LongPackagePathsSingleton Instance => _instance;

        public List<PathPair> ContentRootToPath { get; } = new();

        private LongPackagePathsSingleton() { }

        /// <summary>コンテンツルートを設定し直す（既存はクリアされる）。</summary>
        public static void Configure(IEnumerable<PathPair> roots)
        {
            Instance.ContentRootToPath.Clear();
            Instance.ContentRootToPath.AddRange(roots);
        }
    }
}
