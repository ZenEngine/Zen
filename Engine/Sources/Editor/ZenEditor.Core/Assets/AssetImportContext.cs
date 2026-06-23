using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// インポート1回分の入力。UI を含まず、ヘッドレス/バッチでそのまま回る(無状態インポータの引数)。
    ///
    /// path-first: 入力は解決済みの絶対パス <see cref="SourcePath"/> のみ。ネイティブ(FBX SDK / Assimp)や
    /// 別 exe のインポータは path をそのまま渡せる。マネージドインポータは自分でパスを開く
    /// (<c>new StreamReader(context.SourcePath)</c> 等)。import のソースは常に実ファイルなので Stream 抽象は不要。
    /// pak/仮想ソースのような実ファイルが無い経路が将来必要になったら、その時に seam を足す。
    /// </summary>
    public sealed class AssetImportContext
    {
        /// <summary>解決済みの絶対パス。インポータの入力(native/別exe はこれを使う)。</summary>
        public required string SourcePath { get; init; }

        /// <summary>インポート設定(reflected)。null は既定。</summary>
        public object? Options { get; init; }
    }

    /// <summary>インポート結果。生成アセットとエラーを返す(例外でなく値で伝える)。</summary>
    public sealed class AssetImportResult
    {
        public IReadOnlyList<IAsset> Assets { get; init; } = Array.Empty<IAsset>();
        public IReadOnlyList<string> Errors { get; init; } = Array.Empty<string>();
        public IReadOnlyList<string> Warnings { get; init; } = Array.Empty<string>();
        public bool Success => Errors.Count == 0;

        public static AssetImportResult Ok(params IAsset[] assets) => new() { Assets = assets };
        public static AssetImportResult Ok(IReadOnlyList<IAsset> assets, IReadOnlyList<string> warnings) =>
            new() { Assets = assets, Warnings = warnings };
        public static AssetImportResult Fail(params string[] errors) => new() { Errors = errors };
        public AssetImportResult WithWarnings(params string[] warnings) =>
            new() { Assets = Assets, Errors = Errors, Warnings = warnings };
    }
}
