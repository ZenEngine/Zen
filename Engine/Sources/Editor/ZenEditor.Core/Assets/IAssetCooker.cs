using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// クック1回分の入力(path-first・ヘッドレス)。入力は <see cref="AssetFilePath"/>(.znasset)、出力は
    /// <see cref="OutputPath"/>(ドライバが命名/配置を決めて渡す 1 ファイル)。in-proc/外部とも OutputPath へ書く。
    /// 識別子(AssetId)は必要なら header から読む。<see cref="AssetImportContext"/> と対の最小コンテキスト。
    ///
    /// <para>
    /// **依存の自動記録**(AssetSystemV2 §6): 出力へ内容が焼き込まれる他ソースは、cooker が直接
    /// 開かず <see cref="OpenSource"/> / <see cref="OpenDependencySource"/> を通す。開いた瞬間に
    /// SourceDependency として記録され、cook マニフェスト(鮮度判定)と BuildKey(派生キャッシュ)へ
    /// 自動で入る — 手動申告(旧 BakedSources)は存在しない=申告忘れによる silent stale が構造的に起きない。
    /// 参照(Guid を焼くだけの mesh/material)は記録**しない**(参照先が変わっても cooked は正しいまま)。
    /// </para>
    /// </summary>
    public sealed class AssetCookContext
    {
        /// <summary>焼く対象アセット(.znasset)の解決済み絶対パス。</summary>
        public required string AssetFilePath { get; init; }

        /// <summary>クック成果物の出力先(ドライバが決める)。in-proc は自分で書き、外部ツールはここへ書く。</summary>
        public required string OutputPath { get; init; }

        /// <summary>クック設定(reflected)。null は既定。</summary>
        public object? Options { get; init; }

        /// <summary>AssetId → ソース .znasset 実パスの解決(ドライバ注入。<see cref="OpenDependencySource"/> 用)。</summary>
        public Func<AssetId, string?>? DependencyPathResolver { get; init; }

        /// <summary>
        /// 依存パス → 機械横断の鍵(仮想パス)。未指定は <see cref="CookDependencyLocator.Unrooted"/>(abs: 鍵。
        /// 単体テスト/ヘッドレス用)。マニフェストを書く経路(App/CLI)は必ず与える — 絶対パスが BuildKey に
        /// 混ざると別ドライブ/別マシンで別鍵になり、共有キャッシュ段が成立しない。
        /// </summary>
        public CookDependencyLocator? Locator { get; init; }

        private readonly List<CookSourceDependency> _sourceDependencies = new();
        private readonly HashSet<AssetId> _consumedSourceIds = new();

        /// <summary>
        /// cook 中に開かれた/開こうとした(=内容または不在が出力へ影響する)ソース依存。ドライバがマニフェストへ書く。
        /// **不在(Missing)も記録される** — 「無かったものが現れた」を次回の鮮度判定で検知するため。
        /// </summary>
        public IReadOnlyList<CookSourceDependency> SourceDependencies => _sourceDependencies;

        /// <summary>
        /// <see cref="OpenDependencySource"/> で内容を消費したアセット Id。焼き込まれた依存(Include)は
        /// 定義上ランタイム参照(Reference)ではないので、ドライバは source ImportMap の合流時に
        /// この集合を product から除外する。ランタイム参照でもある場合は cooker が product の
        /// ImportMap へ明示的に書く(cooker の行は合流より常に優先される)。
        /// </summary>
        public IReadOnlyCollection<AssetId> ConsumedSourceIds => _consumedSourceIds;

        /// <summary>
        /// 焼き込みソースを読む(読み+SourceDependency 記録)。ネストデータや include 等、
        /// **中身が出力へ入る**ファイルは必ずここを通すこと。無ければ Missing を記録して FileNotFoundException。
        /// 任意ファイル(あれば使う)は <see cref="TryOpenSource"/>。
        /// </summary>
        public byte[] OpenSource(string absolutePath)
        {
            return TryOpenSource(absolutePath, out byte[] bytes)
                ? bytes
                : throw new FileNotFoundException("焼き込みソースが見つかりません(不在として記録済み)", absolutePath);
        }

        /// <summary>
        /// 焼き込みソースを読む(任意ファイル版)。存在しなければ **Missing を記録**して false —
        /// 後からファイルが現れたとき再 cook される。アクセス拒否/一時 I/O 障害は観測失敗なので
        /// 記録せず例外のまま通す(cook が失敗し、嘘の記録は残らない)。
        /// </summary>
        public bool TryOpenSource(string absolutePath, out byte[] bytes)
        {
            string full = Path.GetFullPath(absolutePath);
            string key = EffectiveLocator.ToPortableKey(full);
            try
            {
                bytes = File.ReadAllBytes(full);
            }
            catch (Exception e) when (e is FileNotFoundException or DirectoryNotFoundException)
            {
                bytes = Array.Empty<byte>();
                RecordDependency(new CookSourceDependency(
                    CookDependencyKind.Path, key, CookDependencyState.Missing, string.Empty, full));
                return false;
            }
            RecordDependency(new CookSourceDependency(
                CookDependencyKind.Path, key, CookDependencyState.Present, SourceIdentity.OfBytes(bytes), full));
            return true;
        }

        /// <summary>
        /// 焼き込み対象の他アセットのソースパスを解決する(解決+SourceDependency 記録)。
        /// 読み自体は呼び手のチャネル(serializer/専用 loader)でよい — 記録が目的。
        /// 未解決(未登録 id / マウント外 / ファイル無し)は **Missing として記録**して null
        /// (cooker がエラーにするか既定で続行するかを決める。後から登録されれば再 cook される)。
        /// 観測できない(アクセス拒否等)は記録せず IOException。
        /// </summary>
        public string? OpenDependencySource(AssetId id)
        {
            string? path = DependencyPathResolver?.Invoke(id);
            string? full = string.IsNullOrEmpty(path) ? null : Path.GetFullPath(path);
            switch (CookDependencyLocator.Observe(full, out string hash))
            {
                case CookDependencyObservation.Present:
                    RecordDependency(new CookSourceDependency(
                        CookDependencyKind.Asset, id.ToString(), CookDependencyState.Present, hash, full!));
                    _consumedSourceIds.Add(id);
                    return full;
                case CookDependencyObservation.Missing:
                    RecordDependency(new CookSourceDependency(
                        CookDependencyKind.Asset, id.ToString(), CookDependencyState.Missing, string.Empty, full ?? string.Empty));
                    return null;
                default:
                    throw new IOException($"依存アセット {id} ({full}) を観測できません(アクセス拒否/一時 I/O 障害)。記録せず cook を失敗させます。");
            }
        }

        private CookDependencyLocator EffectiveLocator => Locator ?? CookDependencyLocator.Unrooted;

        private void RecordDependency(CookSourceDependency dependency)
        {
            // 同じ (種類, 鍵) は最初の観測を採る(同一 cook 内で状態が揺れる = レースだが、鮮度判定は次回に必ず拾う)。
            if (_sourceDependencies.Any(d => d.Kind == dependency.Kind
                && string.Equals(d.Key, dependency.Key, StringComparison.OrdinalIgnoreCase)))
            {
                return;
            }
            _sourceDependencies.Add(dependency);
        }
    }

    /// <summary>クック結果は状態のみ(成果物は <see cref="AssetCookContext.OutputPath"/> のファイル)。</summary>
    public sealed class AssetCookResult
    {
        public IReadOnlyList<string> Errors { get; init; } = Array.Empty<string>();

        public IReadOnlyList<string> Warnings { get; init; } = Array.Empty<string>();

        /// <summary>
        /// cooked 成果物が参照する他アセット(例: material → albedo テクスチャ)。**cooker が宣言する**。
        /// SceneSync の cook-on-resolve はこれを辿って依存の RegisterAssetPath も送る(型特判をしない)。
        /// </summary>
        public IReadOnlyList<AssetId> Dependencies { get; init; } = Array.Empty<AssetId>();

        public bool Success => Errors.Count == 0;

        public static AssetCookResult Ok(params string[] warnings) => new() { Warnings = warnings };

        /// <summary>依存つきの成功(cooked が参照する他アセットを宣言する)。</summary>
        public static AssetCookResult Ok(IReadOnlyList<AssetId> dependencies, params string[] warnings) =>
            new() { Warnings = warnings, Dependencies = dependencies };

        public static AssetCookResult Fail(params string[] errors) => new() { Errors = errors };

        public AssetCookResult WithWarnings(params string[] warnings) =>
            new() { Errors = Errors, Warnings = warnings, Dependencies = Dependencies };
    }

    /// <summary>外部ツール起動仕様。実行はドライバ(成否は exit code + OutputPath の存在/manifest で判定)。</summary>
    public sealed record ExternalCookCommand(
        string ExecutablePath,
        IReadOnlyList<string> Arguments,
        string WorkingDirectory,
        TimeSpan? Timeout = null);

    /// <summary>クッカー共通(登録・既定設定)。具象は in-proc / external のいずれか一方を実装する。</summary>
    public interface IAssetCooker
    {
        Type AssetType { get; }

        /// <summary>
        /// cook 結果に影響する実装のスタンプ。cook-on-resolve のキャッシュキーに混ざり、変わると
        /// 既存の cooked が全て無効化されて再 cook される。統一公式は「変換を構成する成果物の版」で:
        /// - ネイティブツール委譲型 = <see cref="EngineTools.ToolStamp"/>(バイナリに全項が閉じる縮退形。
        ///   実装変更で自動無効化され、手動バージョンの上げ忘れが構造的に起きない)
        /// - 純 C# = <see cref="ToolManifest.Compute"/>(変換閉包=宣言アセンブリ群+外部ツール+内容の
        ///   ハッシュ。手動版号なし — 唯一の注意点は閉包の宣言漏れ)
        /// </summary>
        string CacheStamp => "1";

        object? CreateDefaultOptions();
    }

    /// <summary>インプロセスで焼くクッカー。<see cref="AssetCookContext.OutputPath"/> へ成果物を書く。</summary>
    public interface IInProcessAssetCooker : IAssetCooker
    {
        AssetCookResult Cook(AssetCookContext context);
    }

    /// <summary>外部ツールで焼くクッカー。起動仕様を返すだけ(実行・依存追跡・並列はドライバ)。</summary>
    public interface IExternalAssetCooker : IAssetCooker
    {
        ExternalCookCommand BuildCommand(AssetCookContext context);
    }

    /// <summary>
    /// 型付きインプロセスクッカーの基底。ジョブ実行時に .znasset をロード→キャストして <see cref="Cook(TAsset, AssetCookContext)"/>
    /// を呼ぶ(未ロード前提)。具象は型付き Cook 一つを実装するだけでよい。
    /// </summary>
    public abstract class AssetCooker<TAsset> : IInProcessAssetCooker
        where TAsset : Asset
    {
        private readonly AssetSerializer _serializer;

        protected AssetCooker(IAssetTypeRegistry types) => _serializer = new AssetSerializer(types);

        public Type AssetType => typeof(TAsset);

        /// <summary>
        /// <see cref="IAssetCooker.CacheStamp"/> の既定(固定値)。ネイティブツールへ委譲する具象は
        /// <see cref="EngineTools.ToolStamp"/> を返して override すること。基底で virtual にしているのは、
        /// インターフェースの既定実装のままだと派生の宣言が interface dispatch に乗らないため。
        /// </summary>
        public virtual string CacheStamp => "1";

        public virtual object? CreateDefaultOptions() => null;

        public AssetCookResult Cook(AssetCookContext context)
        {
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
