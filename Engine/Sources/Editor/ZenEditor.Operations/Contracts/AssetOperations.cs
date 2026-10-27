using System.Collections.Generic;

namespace ZenEditor.Operations.Contracts
{
    //--- headless(zen.exe 内で完結)のアセット操作。ハンドラは ZenEditor.CLI/Handlers。---

    /// <summary><c>zen cook &lt;assetPath&gt; [--out &lt;dir&gt;]</c> — アセットをランタイム形式へ cook。</summary>
    [Operation("cook", Description = "Cook an asset to its runtime form",
        Target = OperationTarget.Headless, TimeoutSeconds = 600, WritesAssets = false)]
    public sealed record CookRequest : IOperationRequest<CookResponse>
    {
        [Argument(Description = "Virtual path of the asset to cook")]
        public string AssetPath { get; init; } = string.Empty;

        [Option("out", Description = "Cook output directory (default: <Saved>/Cooked)")]
        public string? Out { get; init; }

        [Option("runtime", Description = "Write to the runtime layout <Project>/Intermediate/Cooked/<guid>.znasset (what Zen-Entry --level reads); implies the editor's cooked naming")]
        public bool Runtime { get; init; }

        [Option("closure", Description = "Also cook the Hard-import closure (referenced assets whose type reads cooked output). Skips outputs whose cook record still matches (source content, cooker stamp, product layout version, recorded dependencies) — file times are not used")]
        public bool Closure { get; init; }
    }

    public sealed record CookResponse(string AssetPath, string OutputFile, long Bytes, int ClosureCooked = 0, int ClosureSkipped = 0) : IHasSummary
    {
        public string Summary => ClosureCooked + ClosureSkipped > 0
            ? $"Cooked: {AssetPath} -> {OutputFile} ({Bytes} bytes); closure: {ClosureCooked} cooked, {ClosureSkipped} up to date"
            : $"Cooked: {AssetPath} -> {OutputFile} ({Bytes} bytes)";
    }

    /// <summary>
    /// <c>zen reimport-scene &lt;source.fbx&gt; --into &lt;virtualFolder&gt;</c> —
    /// 対象フォルダの native-opaque アセットをソースの再インポートで<b>同一 AssetId のまま</b>焼き直す(フォーマット移行用)。
    /// </summary>
    [Operation("reimport-scene", Description = "Reimport a scene source in place, preserving asset ids",
        Target = OperationTarget.Headless, TimeoutSeconds = 600, RunsInCallerProcess = true)]
    public sealed record ReimportSceneRequest : IOperationRequest<ReimportSceneResponse>
    {
        [Argument(Description = "Absolute path of the scene source (e.g. .fbx)")]
        public string SourcePath { get; init; } = string.Empty;

        [Option("into", Description = "Virtual folder holding the previously imported assets (e.g. /Game/Sponza)", Required = true)]
        public string? Into { get; init; }
    }

    public sealed record ReimportSceneResponse(
        string Into, int Overwritten, int SkippedMigrated, int AdoptedNew, IReadOnlyList<string> Unmatched) : IHasSummary
    {
        public string Summary =>
            $"Reimported in place: {Overwritten} overwritten (ids preserved), {SkippedMigrated} already-migrated skipped, "
            + $"{AdoptedNew} new adopted, {Unmatched.Count} unmatched under {Into}";
    }

    /// <summary><c>zen resave-assets [--folder &lt;virtualFolder&gt;]</c> — 現行フォーマットで再保存(UE の ResavePackages 相当)。</summary>
    [Operation("resave-assets", Description = "Re-serialize assets to the current on-disk format",
        Target = OperationTarget.Headless, TimeoutSeconds = 0, RunsInCallerProcess = true)]
    public sealed record ResaveAssetsRequest : IOperationRequest<ResaveAssetsResponse>
    {
        [Option("folder", Description = "Virtual folder to resave (default: /)")]
        public string? Folder { get; init; }
    }

    public sealed record ResaveAssetsResponse(
        string Folder, int Saved, int SkippedNative, int Failed, IReadOnlyList<string> Failures) : IHasSummary
    {
        public string Summary => $"Resaved {Saved} asset(s)"
            + (SkippedNative > 0 ? $", {SkippedNative} native-opaque skipped (reimport to migrate)" : string.Empty)
            + (Failed > 0 ? $", {Failed} failed" : string.Empty)
            + $" under {Folder}";
    }

    /// <summary>
    /// <c>zen migrate-input &lt;Input.json&gt; &lt;Folder&gt;</c> — 旧 Config/Input.json(アセット化前の入力定義)を
    /// InputAction / InputMappingContext アセットへ変換する(一度きり。Docs/Design/Input.md)。
    /// </summary>
    [Operation("migrate-input", Description = "Convert a legacy Config/Input.json into InputAction / InputMappingContext assets",
        Target = OperationTarget.Headless, TimeoutSeconds = 0, RunsInCallerProcess = true)]
    public sealed record MigrateInputRequest : IOperationRequest<MigrateInputResponse>
    {
        [Argument(Description = "Path to the legacy Input.json")]
        public string JsonPath { get; init; } = string.Empty;

        [Argument(Description = "Target virtual folder for the new assets (e.g. /Game/Input)")]
        public string Folder { get; init; } = string.Empty;
    }

    public sealed record MigrateInputResponse(IReadOnlyList<string> Created, IReadOnlyList<string> Warnings) : IHasSummary
    {
        public string Summary => $"Created {Created.Count} input asset(s), {Warnings.Count} warning(s)";
    }

    /// <summary>
    /// <c>zen assets create &lt;Type&gt; &lt;Folder&gt; [--name &lt;baseName&gt;] [--class &lt;C# の完全名&gt;]</c> — 登録ファクトリで空アセットを新規作成
    /// (Content Browser「New Asset」の headless 版)。作るときにクラスを決めるアセット(Script Data)は <c>--class</c> が必須
    /// (GUI の型の選択画面と同じ。値はクラスの既定値)。
    /// </summary>
    [Operation("assets.create", Description = "Create a new empty asset of a creatable type (headless New Asset)",
        Target = OperationTarget.Headless, TimeoutSeconds = 60)]
    public sealed record AssetsCreateRequest : IOperationRequest<AssetsCreateResponse>
    {
        [Argument(Description = "Asset type: display name (e.g. Terrain, Level) or CLR type name (e.g. TerrainAsset)")]
        public string Type { get; init; } = string.Empty;

        [Argument(Description = "Target virtual folder (e.g. /Game/Test)")]
        public string Folder { get; init; } = string.Empty;

        [Option("name", Description = "File base name without extension (default: New<Type>)")]
        public string? Name { get; init; }

        [Option("class", Description = "Class of a Script Data asset: full C# name in the script schema (e.g. Game.ItemDefinition). Required for Script Data")]
        public string? Class { get; init; }
    }

    public sealed record AssetsCreateResponse(string AssetPath, string Type) : IHasSummary
    {
        public string Summary => $"Created {Type}: {AssetPath}";
    }

    /// <summary>
    /// <c>zen assets import &lt;Folder&gt; &lt;File&gt; [--replace]</c> — ソースファイルを対象フォルダへインポートする(前回設定 or インポータ既定・無対話)。
    /// 同じ名前のアセットがあると、既定は別名(<c>名前 2</c>)で新しく作る。<c>--replace</c> はそのアセットを同じ AssetId のまま
    /// 中身と取り込み元だけ差し替える(参照は切れない。アセットに設定した値は残す。型が違う・シーンになるソースは失敗)。
    /// 無ければ普通に作る。
    /// </summary>
    [Operation("assets.import", Description = "Import a source file (.fbx/.gltf/.png/...) into a virtual folder with default or last-used options",
        Target = OperationTarget.Headless, TimeoutSeconds = 600, RunsInCallerProcess = true)]
    public sealed record AssetsImportRequest : IOperationRequest<AssetsImportResponse>
    {
        [Argument(Description = "Target virtual folder (e.g. /Game/Test)")]
        public string Folder { get; init; } = string.Empty;

        [Argument(Description = "Absolute path of the source file")]
        public string File { get; init; } = string.Empty;

        [Option("replace", Description = "If an asset with the same name exists in the folder, replace its contents from this file "
            + "(its asset id and the settings edited on it are kept, so references stay valid; the type must match). "
            + "Without it, a new asset with a numbered name is created")]
        public bool Replace { get; init; }
    }

    public sealed record AssetsImportResponse(string AssetPath, string Source, bool Replaced = false) : IHasSummary
    {
        public string Summary => $"{(Replaced ? "Replaced" : "Imported")} {Source} -> {AssetPath}";
    }

    /// <summary>
    /// <c>zen migrate-animation-sources</c> — 旧形式(ツール product が source を兼ねていた)の Skeleton/AnimClip を
    /// authoring 形式の C# source へその場で移行する(AssetId/封筒記録維持)。エディタ起動時にも同じ移行が走る。
    /// </summary>
    [Operation("migrate-animation-sources", Description = "Migrate legacy Skeleton/AnimClip assets to authoring sources in place, preserving asset ids",
        Target = OperationTarget.Headless, TimeoutSeconds = 0, RunsInCallerProcess = true)]
    public sealed record MigrateAnimationSourcesRequest : IOperationRequest<MigrateAnimationSourcesResponse>
    {
    }

    public sealed record MigrateAnimationSourcesResponse(
        int Migrated, IReadOnlyList<string> Failed,
        int ClipsLinked = 0, int PreviewMeshesLinked = 0, int LinksUnresolved = 0) : IHasSummary
    {
        public string Summary =>
            $"Migrated {Migrated} Skeleton/AnimClip asset(s) to authoring sources, {Failed.Count} failed; "
            + $"linked {ClipsLinked} clip(s) to skeletons, {PreviewMeshesLinked} skeleton(s) to preview meshes, {LinksUnresolved} unresolved";
    }
}

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen assets open &lt;assetPath&gt;</c> — 動いているエディタでアセットのエディタを開く(コンテンツブラウザでダブルクリック
    /// したのと同じ経路 = IAssetEditorService。同じアセットが開いていれば前面化)。
    /// </summary>
    [Operation("assets.open", Description = "Open the editor for an asset in the running editor (same path as double-clicking it in the Content Browser)",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Main, TimeoutSeconds = 60)]
    public sealed record AssetsOpenRequest : IOperationRequest<AssetsOpenResponse>
    {
        [Argument(Description = "Virtual path of the asset (e.g. /Game/FX_Sparks.znasset)")]
        public string AssetPath { get; init; } = string.Empty;
    }

    public sealed record AssetsOpenResponse(string AssetPath, string AssetId, string? AssetType) : IHasSummary
    {
        public string Summary => $"Opened {AssetPath} ({AssetType ?? "unknown type"}, {AssetId}).";
    }

    /// <summary>
    /// <c>zen cas.gc [--dir &lt;productDir&gt;] [--grace-minutes N] [--dry-run]</c> — CAS の参照されなくなった blob を回収する
    /// (参照 = 同じディレクトリのアセット・記録が指す実体・生きているプロセスのピン・猶予より新しい blob。AssetCasGarbageCollector)。
    /// </summary>
    [Operation("cas.gc", Description = "Delete CAS blobs no longer referenced by assets, cook records or live runtime pins",
        Target = OperationTarget.Headless, TimeoutSeconds = 0, WritesAssets = false)]
    public sealed record CasGcRequest : IOperationRequest<CasGcResponse>
    {
        [Option("dir", Description = "Product directory whose cas/ is collected (default: the project's Intermediate/Cooked)")]
        public string? Directory { get; init; }

        [Option("grace-minutes", Description = "Keep unreferenced blobs newer than this (default 10)")]
        public int GraceMinutes { get; init; } = 10;

        [Option("dry-run", Description = "Count only; delete nothing")]
        public bool DryRun { get; init; }
    }

    public sealed record CasGcResponse(
        string Directory, bool DryRun, int Blobs, int Referenced, int Pinned, int KeptRecent, int Deleted, long DeletedBytes,
        int LivePinJournals, int StalePinsRemoved, int PinsRead) : IHasSummary
    {
        public string Summary => $"{(DryRun ? "Would delete" : "Deleted")} {Deleted}/{Blobs} blob(s) ({DeletedBytes / (1024.0 * 1024.0):F1} MB) in {Directory}: "
            + $"kept {Referenced} referenced, {Pinned} pinned-only by {LivePinJournals} live process journal(s) ({PinsRead} pins read), {KeptRecent} within grace; "
            + $"{StalePinsRemoved} stale pin journal(s)";
    }
}
