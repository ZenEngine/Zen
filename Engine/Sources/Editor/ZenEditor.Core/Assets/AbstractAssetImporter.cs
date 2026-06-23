using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 拡張子集合から <see cref="CanImport"/> を実装する基底。具象は <see cref="SupportedExtensions"/>
    /// (カンマ区切り、例 ".png,.tga")と <see cref="Import"/> を与えるだけでよい。
    /// </summary>
    public abstract class AbstractAssetImporter : IAssetImporter
    {
        private HashSet<string>? _extensions;

        /// <summary>解決優先度(既定 0)。大きいほど優先。プラグインで上書きする時に上げる。</summary>
        public virtual int Priority => 0;

        /// <summary>対応拡張子。ドットは任意・大小無視("png" / ".PNG" どちらでも可)。例: <c>[".png", ".tga"]</c>。</summary>
        protected abstract IReadOnlyList<string> SupportedExtensions { get; }

        public bool CanImport(string fileExtension)
        {
            if (string.IsNullOrEmpty(fileExtension))
            {
                return false;
            }
            _extensions ??= BuildSet(SupportedExtensions);
            return _extensions.Contains(fileExtension);
        }

        public virtual object? CreateDefaultOptions() => null;

        public virtual AssetImportJob CreateJob(AssetImportContext context) =>
            AssetImportJob.InProcess(context, Import);

        protected abstract AssetImportResult Import(AssetImportContext context);

        // 先頭ドット補完 + 大小無視で 1 回だけ集合化する。
        private static HashSet<string> BuildSet(IReadOnlyList<string> extensions)
        {
            var set = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (string raw in extensions)
            {
                if (string.IsNullOrWhiteSpace(raw))
                {
                    continue;
                }
                string ext = raw.Trim();
                set.Add(ext.StartsWith('.') ? ext : "." + ext);
            }
            return set;
        }
    }
}
