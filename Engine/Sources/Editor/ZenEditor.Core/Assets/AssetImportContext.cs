using System;
using System.Collections.Generic;
using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// インポート1回分の入力。UI を含まず、ヘッドレス/バッチでそのまま回る(無状態インポータの引数)。
    /// </summary>
    public sealed class AssetImportContext
    {
        /// <summary>解決済みの絶対パス(表示・ログ用)。</summary>
        public required string SourcePath { get; init; }

        /// <summary>ソースを開くストリーム工場(遅延。バイナリ/巨大ファイル両対応)。</summary>
        public required Func<Stream> OpenRead { get; init; }

        /// <summary>インポート設定(reflected)。null は既定。</summary>
        public object? Options { get; init; }

        public IServiceProvider? Services { get; init; }
    }

    /// <summary>インポート結果。生成アセットとエラーを返す(例外でなく値で伝える)。</summary>
    public sealed class AssetImportResult
    {
        public IReadOnlyList<IAsset> Assets { get; init; } = Array.Empty<IAsset>();
        public IReadOnlyList<string> Errors { get; init; } = Array.Empty<string>();
        public bool Success => Errors.Count == 0;

        public static AssetImportResult Ok(params IAsset[] assets) => new() { Assets = assets };
        public static AssetImportResult Fail(params string[] errors) => new() { Errors = errors };
    }
}
