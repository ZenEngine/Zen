using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using ZenEditor.Settings;

namespace ZenEditor.Operations.Headless
{
    /// <summary>
    /// 外部からの操作(AI・CLI・MCP)の実行方針のプロジェクト設定(Docs/Design/AgentOperations.md §8。保存先 = プロジェクトの
    /// <c>Config/Operations.toml</c> = チームで共有する)。エディタと zen.exe の両方が読み、<see cref="OperationPolicy"/> に組む。
    /// 「一覧から隠す」ではなく**実行の禁止**(どの入口から呼んでも同じ判定)。
    /// </summary>
    [SettingsFile(SettingsFileType.PerProject, FileName = FileName)]
    [SettingsUsage(SettingsUsage.Authoring)] // 制作のための設定(cook の産物にも配布物にも影響しない)
    public sealed class OperationsProjectSettings : ISettingsUIProvider
    {
        public const string FileName = "Operations";
        public const string CategoryName = "実行方針";

        public string SettingsTitle => "外部からの操作(AI・CLI)";

        public int SettingsOrder => 90;

        /// <summary>プロジェクトの Config ディレクトリ(プロジェクト無しは null = 設定なし)。ほかのプロジェクト設定と同じ場所。</summary>
        public static string? ProjectConfigDir =>
            ZenEditor.Core.EditorPaths.HasProject ? ZenEditor.Core.PathHelper.Combine(ZenEditor.Core.EditorPaths.ProjectDir, "Config") : null;

        [Category(CategoryName)]
        [DisplayName("読み取り専用")]
        [Description("オンにすると、状態を変える操作(書き込み・再生の制御・エディタの終了など)を全部拒否する。観察(一覧・ログ・スクリーンショット)は通る")]
        public bool ReadOnly { get; set; }

        [Category(CategoryName)]
        [DisplayName("禁止する操作")]
        [Description("実行を禁止する項目。操作名(例 game.step)/ グループ名(例 game)/ capability:名前(例 capability:eval)。"
            + "CLI・MCP・エディタの制御 API のどこから呼んでも拒否される(応答 = policyDenied)")]
        public List<string> Deny { get; set; } = new();
    }

    /// <summary>
    /// 実行方針の組み立て(Docs/Design/AgentOperations.md §8): プロジェクト設定 + 起動引数。**引数は厳しくする方向にしか効かない**
    /// (禁止を足す・読み取り専用にする。設定の禁止を引数で外すことはできない)。
    /// </summary>
    public static class OperationPolicyBuilder
    {
        public static OperationPolicy Build(OperationsProjectSettings? settings, bool readOnlyArgument, IEnumerable<string>? denyArguments)
        {
            var policy = new OperationPolicy { ReadOnly = readOnlyArgument || settings?.ReadOnly == true };
            foreach (string entry in settings?.Deny ?? new List<string>())
            {
                Add(policy, entry);
            }
            foreach (string entry in denyArguments ?? Array.Empty<string>())
            {
                Add(policy, entry);
            }
            return policy;
        }

        /// <summary>「a,b c」のような引数 1 個を項目へ分ける(区切り = カンマ / 空白)。</summary>
        public static IReadOnlyList<string> SplitArgument(string? text) =>
            string.IsNullOrWhiteSpace(text)
                ? Array.Empty<string>()
                : text.Split(new[] { ',', ' ', ';' }, StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);

        private static void Add(OperationPolicy policy, string? entry)
        {
            if (!string.IsNullOrWhiteSpace(entry))
            {
                policy.Deny(entry.Trim());
            }
        }
    }

    /// <summary>
    /// プロジェクト設定(<c>Config/Operations.toml</c>)に従う実行方針。ファイルが書き換わったら次の判定で読み直す
    /// (常駐するホスト = エディタ・<c>zen mcp</c> が、設定画面や他人のコミットでの変更に再起動なしで追従する)。
    /// 設定が読めない(壊れている)ときは**直前の方針を使い続け**、一度も読めていなければ読み取り専用にする(黙って全部許可しない)。
    /// </summary>
    public sealed class ProjectOperationPolicy : IOperationPolicy, IRemoteOperationPolicy
    {
        private readonly string? _configDir;
        private readonly bool _readOnlyArgument;
        private readonly IReadOnlyList<string> _denyArguments;
        private readonly object _gate = new();
        private OperationPolicy? _current;
        private DateTime _loadedStamp = DateTime.MinValue;
        private bool _loaded;

        /// <param name="projectConfigDir">プロジェクトの Config ディレクトリ(null = プロジェクト無し = 設定なし。引数だけが効く)。</param>
        public ProjectOperationPolicy(string? projectConfigDir, bool readOnlyArgument = false, IEnumerable<string>? denyArguments = null)
        {
            _configDir = projectConfigDir;
            _readOnlyArgument = readOnlyArgument;
            _denyArguments = denyArguments != null ? new List<string>(denyArguments) : new List<string>();
        }

        /// <summary>設定が読めなかった理由(空 = 正常)。ホストがログ / 診断に出す。</summary>
        public string LoadError { get; private set; } = string.Empty;

        /// <summary>設定ファイル(プロジェクト無しは null)。</summary>
        public string? SourceFilePath => _configDir != null ? ConfigService.ProjectFileOf(_configDir, typeof(OperationsProjectSettings)) : null;

        public OperationError? Check(OperationDescriptor descriptor) => Current().Check(descriptor);

        public OperationError? Check(string name, bool readOnly, IReadOnlyList<string> capabilities) => Current().Check(name, readOnly, capabilities);

        /// <summary>
        /// 設定の形を厳密に確かめる。設定サービスは型の合わない値を黙って既定値にする(<c>Deny = "terrain.paint"</c> と書くと空の禁止リストになる)ので、
        /// 方針ではそれを「読めなかった」として扱う。違反は <see cref="InvalidDataException"/>。
        /// </summary>
        private static void ValidateShape(string toml)
        {
            Tomlyn.Model.TomlTable root = Tomlyn.Toml.ToModel(toml);
            if (!root.TryGetValue(ConfigService.SectionOf(typeof(OperationsProjectSettings)), out object? section))
            {
                return; // この設定の節が無い = 既定(全部許可)
            }
            if (section is not Tomlyn.Model.TomlTable table)
            {
                throw new InvalidDataException("[OperationsProjectSettings] must be a table");
            }
            foreach (KeyValuePair<string, object> entry in table)
            {
                switch (entry.Key)
                {
                    case nameof(OperationsProjectSettings.ReadOnly) when entry.Value is bool:
                        break;
                    case nameof(OperationsProjectSettings.ReadOnly):
                        throw new InvalidDataException("ReadOnly must be true or false");
                    case nameof(OperationsProjectSettings.Deny):
                        if (entry.Value is not Tomlyn.Model.TomlArray array)
                        {
                            throw new InvalidDataException("Deny must be an array of strings, e.g. Deny = [\"game\", \"terrain.paint\"]");
                        }
                        foreach (object? item in array)
                        {
                            if (item is not string)
                            {
                                throw new InvalidDataException("Deny must contain only strings");
                            }
                        }
                        break;
                    default:
                        throw new InvalidDataException($"unknown key '{entry.Key}' (known: ReadOnly, Deny)");
                }
            }
        }

        /// <summary>いま効いている方針(必要なら読み直す)。</summary>
        public OperationPolicy Current()
        {
            lock (_gate)
            {
                string? file = SourceFilePath;
                DateTime stamp = file != null && File.Exists(file) ? File.GetLastWriteTimeUtc(file) : DateTime.MinValue;
                if (_loaded && stamp == _loadedStamp && _current != null)
                {
                    return _current;
                }
                OperationsProjectSettings? settings = null;
                try
                {
                    if (file != null && _configDir != null && File.Exists(file))
                    {
                        // プロジェクト単位の設定だけを読む設定サービス(ユーザー層は使わない)。
                        ValidateShape(File.ReadAllText(file));
                        settings = new ConfigService(file, projectConfigDir: _configDir).Load<OperationsProjectSettings>();
                    }
                    _current = OperationPolicyBuilder.Build(settings, _readOnlyArgument, _denyArguments);
                    LoadError = string.Empty;
                }
                catch (Exception e) // 壊れた TOML の例外型は設定サービスの実装次第。握りつぶさず LoadError に残し、安全側(直前 / 読み取り専用)へ倒す
                {
                    LoadError = $"{file}: {e.Message}";
                    _current ??= OperationPolicyBuilder.Build(new OperationsProjectSettings { ReadOnly = true }, _readOnlyArgument, _denyArguments);
                }
                _loaded = true;
                _loadedStamp = stamp;
                return _current;
            }
        }
    }
}
