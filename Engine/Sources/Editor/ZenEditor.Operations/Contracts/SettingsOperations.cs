using System.Text.Json.Nodes;

namespace ZenEditor.Operations.Contracts
{
    // ユーザー設定(Docs/Design/UserSettings.md §3.4 の 5)。実行中のランタイム(操作対象)へ委譲する。Play していなくても使える。
    // AI・ツールは Settings.toml を直接編集せず、ここで型・範囲・既定値・今の値を読み、Set と同じ検証で書く。

    /// <summary><c>zen settings describe</c> — 全セクションの項目(型・範囲・説明・既定値・今の値・値の出どころ)。</summary>
    [Operation("settings.describe", Description = "Describe all user settings of the running runtime: sections, keys, types, ranges, descriptions, defaults, current values and whether each value comes from the user file",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Any, TimeoutSeconds = 30)]
    public sealed record SettingsDescribeRequest : IOperationRequest<SettingsJsonResponse>;

    /// <summary><c>zen settings get [--section Graphics]</c> — 今の値。</summary>
    [Operation("settings.get", Description = "Return the current user settings (all sections, or one section)",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Any, TimeoutSeconds = 30)]
    public sealed record SettingsGetRequest : IOperationRequest<SettingsJsonResponse>
    {
        [Option("section", Description = "Section name (e.g. \"Graphics\" or \"Game.Accessibility\"). Omit for all sections")]
        public string? Section { get; init; }
    }

    /// <summary><c>zen settings set Graphics.RenderScale 0.75</c> — 1 項目を変える(UserSettings.Set と同じ厳格な検証)。</summary>
    [Operation("settings.set", Description = "Change one user setting with the same strict validation as UserSettings.Set (out-of-range values are rejected, not clamped). The value is JSON (number, true/false, \"string\", [array])",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Any, TimeoutSeconds = 30)]
    public sealed record SettingsSetRequest : IOperationRequest<SettingsJsonResponse>
    {
        [Argument(Description = "Setting key \"Section.Key\" (see settings.describe)")]
        public string Key { get; init; } = "";

        [Argument(Description = "JSON value (e.g. 0.75, true, \"Borderless\", [1, 2])")]
        public string Value { get; init; } = "";
    }

    /// <summary><c>zen settings reset [--section Graphics]</c> — 既定値へ戻す。</summary>
    [Operation("settings.reset", Description = "Reset user settings to their defaults (all sections, or one section)",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Any, TimeoutSeconds = 30)]
    public sealed record SettingsResetRequest : IOperationRequest<SettingsJsonResponse>
    {
        [Option("section", Description = "Section name. Omit for all sections")]
        public string? Section { get; init; }
    }

    public sealed record SettingsJsonResponse(JsonNode? Result) : IHasSummary
    {
        public string Summary => Result?.ToJsonString(OperationSchema.JsonIndented) ?? "(no result)";
    }
}
