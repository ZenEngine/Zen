using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 「このアセット群が、どのソースから・どのインポータ設定で作られたか」の記録。
    /// リインポート・ソース変更検知・ソース再リンクの土台。アセットファイル内の
    /// エディタ専用セクション(cook 時に剥がす)に格納する想定で、ランタイム表現とは切り離す。
    /// </summary>
    public sealed record AssetImportRecord
    {
        // --- ソース ---
        public required SourceRef Source { get; init; }
        public long SourceSize { get; init; }

        /// <summary>内容ハッシュ(再リンクの耐久同一性 + 変更検知)。</summary>
        public string SourceHash { get; init; } = string.Empty;
        public DateTime SourceModifiedUtc { get; init; }

        // --- どう作ったか ---
        public required string ImporterName { get; init; }

        /// <summary>インポータのロジック版。上がったら焼き直し対象を特定できる。</summary>
        public int ImporterVersion { get; init; }

        /// <summary>使用したインポート設定(reflected)。同条件で再生成するため保存。</summary>
        public object? Options { get; init; }
        public int OptionsVersion { get; init; }

        // --- 何を生んだか(1 ソース → 複数アセット)---
        public IReadOnlyList<AssetId> ProducedAssets { get; init; } = Array.Empty<AssetId>();
        public AssetId Primary { get; init; }

        public DateTime ImportedAtUtc { get; init; }

        /// <summary>ソースが記録時から変わっているか(size/mtime の安価な足切り + ハッシュ)。</summary>
        public bool IsSourceOutOfDate(long currentSize, DateTime currentModifiedUtc, string? currentHash = null)
        {
            if (currentSize != SourceSize)
            {
                return true;
            }
            if (currentHash != null)
            {
                return !string.Equals(currentHash, SourceHash, StringComparison.Ordinal);
            }
            return currentModifiedUtc > SourceModifiedUtc;
        }
    }
}
