using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// クック1回分の入力(path-first・ヘッドレス)。焼く対象は <see cref="AssetFilePath"/>(.znasset の絶対パス)。
    /// ロード済みオブジェクトは持たない: インプロセス派はジョブ実行時にここから読み、外部ツール派はパスを渡すだけ。
    /// 識別子(AssetId)は必要なら header から読む。<see cref="AssetImportContext"/> と対の最小コンテキスト。
    /// </summary>
    public sealed class AssetCookContext
    {
        /// <summary>焼く対象アセット(.znasset)の解決済み絶対パス。</summary>
        public required string AssetFilePath { get; init; }

        /// <summary>クック設定(reflected)。null は既定。</summary>
        public object? Options { get; init; }
    }

    /// <summary>クック結果。ランタイム payload とエラーを値で返す(例外でなく値)。</summary>
    public sealed class AssetCookResult
    {
        public byte[] Payload { get; init; } = Array.Empty<byte>();

        public IReadOnlyList<string> Errors { get; init; } = Array.Empty<string>();

        public IReadOnlyList<string> Warnings { get; init; } = Array.Empty<string>();

        public bool Success => Errors.Count == 0;

        public static AssetCookResult Ok(byte[] payload) => new() { Payload = payload };

        public static AssetCookResult Ok(byte[] payload, params string[] warnings) =>
            new() { Payload = payload, Warnings = warnings };

        public static AssetCookResult Fail(params string[] errors) => new() { Errors = errors };

        public AssetCookResult WithWarnings(params string[] warnings) =>
            new() { Payload = Payload, Errors = Errors, Warnings = warnings };
    }

    /// <summary>
    /// クックの実行計画。インプロセス(C# デリゲート)か外部プロセス(ツール起動: slangc / テクスチャ圧縮器等)。
    /// クッカーは「どう焼くか」を宣言するだけで、実行・依存追跡・キャッシュ・並列はドライバが持つ
    /// (Go/Rust コンパイラ流)。<see cref="AssetImportJob"/> と対。
    /// </summary>
    public abstract record AssetCookJob
    {
        public static AssetCookJob InProcess(
            AssetCookContext context,
            Func<AssetCookContext, AssetCookResult> execute) =>
            new InProcessAssetCookJob(context, execute);

        public static AssetCookJob External(
            string executablePath,
            IReadOnlyList<string> arguments,
            string workingDirectory,
            string outputPath,
            TimeSpan? timeout = null) =>
            new ExternalAssetCookJob(executablePath, arguments, workingDirectory, outputPath, timeout);
    }

    public sealed record InProcessAssetCookJob(
        AssetCookContext Context,
        Func<AssetCookContext, AssetCookResult> Execute) : AssetCookJob;

    public sealed record ExternalAssetCookJob(
        string ExecutablePath,
        IReadOnlyList<string> Arguments,
        string WorkingDirectory,
        string OutputPath,
        TimeSpan? Timeout) : AssetCookJob;

    public interface IAssetCooker
    {
        Type AssetType { get; }

        object? CreateDefaultOptions();

        /// <summary>このアセットを焼くジョブを宣言する(既定インプロセス、外部ツール派は override)。</summary>
        AssetCookJob CreateJob(AssetCookContext context);
    }

    public interface IAssetCooker<TAsset> : IAssetCooker
        where TAsset : IAsset
    {
        AssetCookResult Cook(TAsset asset, AssetCookContext context);
    }

    public abstract class AssetCooker<TAsset> : IAssetCooker<TAsset>
        where TAsset : IAsset
    {
        private readonly AssetSerializer _serializer;

        protected AssetCooker(IAssetTypeRegistry types) => _serializer = new AssetSerializer(types);

        public Type AssetType => typeof(TAsset);

        public virtual object? CreateDefaultOptions() => null;

        // 既定はインプロセス。外部ツール派は CreateJob を override して AssetCookJob.External(...) を返す。
        public virtual AssetCookJob CreateJob(AssetCookContext context) =>
            AssetCookJob.InProcess(context, RunInProcess);

        private AssetCookResult RunInProcess(AssetCookContext context)
        {
            // ジョブ実行時に初めて .znasset をロードする(未ロード前提)。
            if (_serializer.Read(context.AssetFilePath) is not TAsset asset)
            {
                return AssetCookResult.Fail(
                    $"Cooker for {typeof(TAsset).Name} could not load '{context.AssetFilePath}' as {typeof(TAsset).Name}.");
            }
            return Cook(asset, context);
        }

        public abstract AssetCookResult Cook(TAsset asset, AssetCookContext context);
    }
}
