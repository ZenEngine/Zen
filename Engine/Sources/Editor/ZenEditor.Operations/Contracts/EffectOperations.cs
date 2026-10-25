using System.Linq;

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen effect compile &lt;assetPath&gt; [--source-dir &lt;dir&gt;] [--no-shader] [--modules &lt;dir&gt;…]</c> —
    /// Effect 資産を検査する: モジュールの解決・属性の分類とレイアウト・カーネル生成・シェーダの実コンパイルと機械検査
    /// (Docs/Design/EffectSystem.md §2-4 / §5)。診断はモジュールファイルの行とスタック上の位置で返す。
    /// エラーがあっても応答は返す(<c>succeeded = false</c>)。AI と CI は <c>--json</c> で読む。
    /// </summary>
    [Operation("effect.compile", Description = "Check an Effect asset: resolve modules, classify attributes, generate and compile kernels, report diagnostics",
        Target = OperationTarget.Headless, ReadOnly = true, TimeoutSeconds = 300)]
    public sealed record EffectCompileRequest : IOperationRequest<EffectCompileResponse>
    {
        [Argument(Description = "Virtual path of the Effect asset")]
        public string AssetPath { get; init; } = string.Empty;

        [Option("source-dir", Description = "Write the generated Slang (one file per Part) into this directory")]
        public string? SourceDir { get; init; }

        [Option("no-shader", Description = "Skip shader compilation (analysis and code generation only)")]
        public bool NoShader { get; init; }

        [Option("modules", Description = "Additional module directories (besides Engine/Content/Effects/Modules)")]
        public string[]? Modules { get; init; }
    }

    public sealed record EffectAttributeInfo(string Name, string Type, string Class, bool Stored, bool Displayed);

    public sealed record EffectPartSummary(
        string Name,
        int Capacity,
        int StoredBytesPerParticle,
        int ParticleBufferBytes,
        int DisplayBufferBytes,
        int ParamBytes,
        string[] Modules,
        EffectAttributeInfo[] Attributes,
        string[] Kernels,
        string? SourceFile);

    public sealed record EffectDiagnosticInfo(
        string Severity, string Message, string? Code, string? File, int Line, int Column, string? Part, string? Module, string? Hint);

    public sealed record EffectCompileResponse(
        string AssetPath, bool Succeeded, int Errors, int Warnings, EffectPartSummary[] Parts, EffectDiagnosticInfo[] Diagnostics)
        : IHasSummary
    {
        public string Summary =>
            $"{(Succeeded ? "OK" : "FAILED")}: {AssetPath} — {Parts.Length} part(s), {Errors} error(s), {Warnings} warning(s)";
    }
}

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen effect preset &lt;folder&gt; &lt;name&gt; &lt;preset&gt;</c> — 最初の到達点の 3 種類(sparks / smoke / debris)の
    /// Effect 資産を作る(EffectSystem.md §9)。中身は EffectPresets と同じ。
    /// </summary>
    [Operation("effect.preset", Description = "Create an Effect asset from a built-in preset (sparks, smoke, debris)",
        Target = OperationTarget.Headless, TimeoutSeconds = 60)]
    public sealed record EffectPresetRequest : IOperationRequest<EffectPresetResponse>
    {
        [Argument(Description = "Target virtual folder (e.g. /Game)")]
        public string Folder { get; init; } = string.Empty;

        [Argument(Description = "File base name without extension")]
        public string Name { get; init; } = string.Empty;

        [Argument(Description = "Preset: sparks | smoke | debris")]
        public string Preset { get; init; } = string.Empty;
    }

    public sealed record EffectPresetResponse(string AssetPath, string Preset) : IHasSummary
    {
        public string Summary => $"Created {Preset} effect: {AssetPath}";
    }
}

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen effect simulate &lt;assetPath&gt; [--frames N] [--dt s] [--level /Game/…] [--out json]</c> —
    /// Effect を cook し、ランタイム(Zen-Entry)を画面外のウィンドウで起動して固定 dt で N フレーム回し、GPU から読み戻した統計を返す
    /// (EffectSystem.md §6)。Effect はワールド原点に置く(bounds は Effect ローカルと比べられる)。
    /// 見るもの: Part ごとの生存数(最大・最後)・生まれた総数・NaN / Inf の粒・実測 bounds、Channel の書き込み・容量超過・世代打ち切り。
    /// レベル無しなら深度が無い = 深度衝突は起きない(衝突やイベントを見るときは --level)。
    /// </summary>
    [Operation("effect.simulate", Description = "Cook an Effect, run it on the GPU for N frames (fixed dt) and report alive counts, bounds, NaNs and channel overflow",
        Target = OperationTarget.Headless, ReadOnly = true, TimeoutSeconds = 600)]
    public sealed record EffectSimulateRequest : IOperationRequest<EffectSimulateResponse>
    {
        [Argument(Description = "Virtual path of the Effect asset")]
        public string AssetPath { get; init; } = string.Empty;

        [Option("frames", Description = "Frames to simulate (default 180)")]
        public int Frames { get; init; } = 180;

        [Option("dt", Description = "Fixed delta time in seconds (default 1/60)")]
        public double Dt { get; init; } = 1.0 / 60.0;

        [Option("level", Description = "Optional level to run in (virtual path). Without it there is no scene depth (no depth collision)")]
        public string? Level { get; init; }

        [Option("out", Description = "Write every per-frame sample (raw JSON from the runtime) to this file")]
        public string? Out { get; init; }
    }

    public sealed record EffectSimulatePartSummary(
        int Index, int Capacity, int MaxAlive, int FinalAlive, long TotalSpawned, long NanParticles, int FramesAtCapacity,
        double[]? BoundsMin, double[]? BoundsMax);

    public sealed record EffectSimulateChannelSummary(int Index, long Written, long Overflow, long DroppedByGeneration);

    public sealed record EffectSimulateResponse(
        string AssetPath, bool Succeeded, int Samples, double SimulatedSeconds,
        EffectSimulatePartSummary[] Parts, EffectSimulateChannelSummary[] Channels, EffectDiagnosticInfo[] Diagnostics, string? RawFile)
        : IHasSummary
    {
        public string Summary =>
            $"{(Succeeded ? "OK" : "FAILED")}: {AssetPath} — {Samples} samples / {SimulatedSeconds:0.##}s, " +
            string.Join(", ", Parts.Select(p => $"part{p.Index} alive max {p.MaxAlive}/{p.Capacity} nan {p.NanParticles}"));
    }
}

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen effect dump &lt;assetPath&gt; [--out file]</c> — Effect 資産を TOML テキストにする(EffectSystem.md §6)。
    /// 資産本体はバイナリ + ロックのまま、AI と人間はこのテキストで読み、<c>effect.apply</c> で書き戻す。
    /// </summary>
    [Operation("effect.dump", Description = "Print an Effect asset as TOML text (round-trips through effect.apply)",
        Target = OperationTarget.Headless, ReadOnly = true, TimeoutSeconds = 60)]
    public sealed record EffectDumpRequest : IOperationRequest<EffectDumpResponse>
    {
        [Argument(Description = "Virtual path of the Effect asset")]
        public string AssetPath { get; init; } = string.Empty;

        [Option("out", Description = "Write the TOML to this file instead of the response")]
        public string? Out { get; init; }
    }

    public sealed record EffectDumpResponse(string AssetPath, string? Toml, string? OutFile) : IHasSummary
    {
        public string Summary => OutFile != null ? $"Wrote {AssetPath} to {OutFile}" : Toml ?? string.Empty;
    }

    /// <summary>
    /// <c>zen effect apply &lt;assetPath&gt; &lt;tomlFile&gt; [--no-shader] [--force]</c> — TOML の内容で Effect 資産の中身を置き換える
    /// (全置換。資産の AssetId は保つ)。書く前に effect.compile と同じ検査をし、エラーがあれば書かない(<c>--force</c> で書く)。
    /// id を省いた Part / 行 / spawner には新しい Guid を振る(乱数の salt が変わる)ので、dump の id は残すこと。
    /// </summary>
    [Operation("effect.apply", Description = "Replace an Effect asset's contents from TOML (validated by compile before writing)",
        Target = OperationTarget.Headless, TimeoutSeconds = 300)]
    public sealed record EffectApplyRequest : IOperationRequest<EffectApplyResponse>
    {
        [Argument(Description = "Virtual path of the Effect asset")]
        public string AssetPath { get; init; } = string.Empty;

        [Argument(Description = "TOML file (as written by effect.dump)")]
        [LocalFile]
        public string TomlFile { get; init; } = string.Empty;

        [Option("no-shader", Description = "Validate without compiling shaders")]
        public bool NoShader { get; init; }

        [Option("force", Description = "Write even if validation reports errors")]
        public bool Force { get; init; }
    }

    public sealed record EffectApplyResponse(string AssetPath, bool Written, int Errors, int Warnings, EffectDiagnosticInfo[] Diagnostics) : IHasSummary
    {
        public string Summary => $"{(Written ? "Applied" : "NOT written")}: {AssetPath} — {Errors} error(s), {Warnings} warning(s)";
    }
}

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen effect edit &lt;assetPath&gt; &lt;tomlFile&gt;</c> — 動いているエディタで<b>開いている</b> Effect のドキュメントへ TOML を適用する
    /// (エディタの Text タブの Apply と同じ = Undo 1 件・dirty になる・保存はしない。Live プレビューが有効ならそのまま映る)。
    /// 開いていなければエラー(<c>zen assets open</c> で開く)。ファイルへ直接書くのは <c>effect.apply</c>。
    /// </summary>
    [Operation("effect.edit", Description = "Apply TOML to the Effect document open in the running editor (one undo step, not saved; Live preview picks it up)",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Main, TimeoutSeconds = 60)]
    public sealed record EffectEditRequest : IOperationRequest<EffectEditResponse>
    {
        [Argument(Description = "Virtual path of the Effect asset (must be open in the editor)")]
        public string AssetPath { get; init; } = string.Empty;

        [Argument(Description = "TOML file (as written by effect.dump)")]
        [LocalFile]
        public string TomlFile { get; init; } = string.Empty;
    }

    public sealed record EffectEditResponse(string AssetPath, bool Applied, int Errors, int Warnings, EffectDiagnosticInfo[] Diagnostics) : IHasSummary
    {
        public string Summary => $"{(Applied ? "Applied to the open document" : "NOT applied")}: {AssetPath} — {Errors} error(s), {Warnings} warning(s)";
    }

    /// <summary>
    /// <c>zen effect preview-status &lt;assetPath&gt;</c> — 開いている Effect エディタのプレビューの状態: セッション番号
    /// (<c>zen viewport screenshot --preview &lt;id&gt;</c> で撮れる)・Live の状態(一時 cook を登録した回数・最後の結果)・
    /// ランタイムから届いた最新の指標。
    /// </summary>
    [Operation("effect.preview-status", Description = "Report the preview of an Effect open in the running editor (session id, Live cook state, latest runtime stats)",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Main, TimeoutSeconds = 10)]
    public sealed record EffectPreviewStatusRequest : IOperationRequest<EffectPreviewStatusResponse>
    {
        [Argument(Description = "Virtual path of the Effect asset (must be open in the editor)")]
        public string AssetPath { get; init; } = string.Empty;
    }

    /// <summary>
    /// <c>zen effect particles &lt;assetPath&gt; [--part N] [--rows N] [--pause|--resume]</c> — 開いている Effect エディタのプレビューの粒を
    /// 読み戻して表で返す(属性スプレッドシートと同じ中身。列 = 属性の成分、行 = 生きている粒)。<c>--pause</c> で止めてから読む
    /// (止めた瞬間の粒)、<c>--resume</c> で再開してから読む。どちらも無ければ今の状態のまま、その瞬間の粒。
    /// </summary>
    [Operation("effect.particles", Description = "Capture the live particles of an Effect open in the running editor and return their attributes as a table",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Main, TimeoutSeconds = 20)]
    public sealed record EffectParticlesRequest : IOperationRequest<EffectParticlesResponse>
    {
        [Argument(Description = "Virtual path of the Effect asset (must be open in the editor)")]
        public string AssetPath { get; init; } = string.Empty;

        [Option("part", Description = "Part index (as listed by effect.preview-status; referenced parts come after the effect's own)")]
        public int Part { get; init; }

        [Option("rows", Description = "Maximum rows to return (default 20)")]
        public int Rows { get; init; } = 20;

        [Option("pause", Description = "Pause the preview simulation, then capture")]
        public bool Pause { get; init; }

        [Option("resume", Description = "Resume the preview simulation, then capture")]
        public bool Resume { get; init; }
    }

    public sealed record EffectParticlesResponse(
        string AssetPath, string PartName, uint Step, float Time, uint Alive, uint Capacity, int NanRows, bool Paused, string? Problem,
        string[] Columns, string[][] Rows) : IHasSummary
    {
        public string Summary
        {
            get
            {
                var text = new System.Text.StringBuilder();
                text.Append($"{AssetPath} [{PartName}] t={Time:0.000}s step {Step}: {Alive}/{Capacity} alive, {NanRows} with NaN{(Paused ? " (paused)" : string.Empty)}");
                if (Problem != null)
                {
                    text.Append(" — ").Append(Problem);
                    return text.ToString();
                }
                text.AppendLine();
                text.AppendLine(string.Join("\t", Columns));
                foreach (string[] row in Rows)
                {
                    text.AppendLine(string.Join("\t", row));
                }
                return text.ToString().TrimEnd();
            }
        }
    }

    public sealed record EffectPreviewPartInfo(uint Capacity, uint Alive, uint SpawnedPerSecond, uint MaxAlive, uint NanCount, bool OutOfBounds);

    public sealed record EffectPreviewChannelInfo(uint Written, uint Overflow, uint DroppedByGeneration);

    public sealed record EffectPreviewStatusResponse(
        string AssetPath, long SessionId, bool Live, int LiveRegistrations, string? LiveStatus, bool DocumentDirty,
        int StatsReceived, float Time, uint Restarts, EffectPreviewPartInfo[] Parts, EffectPreviewChannelInfo[] Channels) : IHasSummary
    {
        public string Summary =>
            $"{AssetPath}: session {SessionId}, live {(Live ? "on" : "off")} ({LiveRegistrations} registration(s){(LiveStatus != null ? ", " + LiveStatus : string.Empty)}), " +
            $"stats {StatsReceived} @ {Time:0.00}s — " + string.Join(", ", Parts.Select((p, i) => $"part{i} {p.Alive}/{p.Capacity}"));
    }
}
