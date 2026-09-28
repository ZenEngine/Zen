using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Tomlyn;
using Tomlyn.Model;

namespace ZenEditor.Core
{
    /// <summary>
    /// プロジェクトファイル(<c>*.znproj</c>, TOML)の<b>シリアライズ DTO</b>。中身は版数
    /// (<see cref="FileVersion"/> / <see cref="EngineVersion"/>)とプラグインの選択(<see cref="Plugins"/>)。
    /// ディレクトリ・レイアウト(Content/Plugins/Saved/Config)は派生情報なのでここには持たず、
    /// <see cref="EditorPaths"/> が .znproj の場所を起点に決める。
    /// </summary>
    public sealed class ZenProject
    {
        /// <summary>.znproj フォーマット版(TOML <c>FileVersion</c>)。</summary>
        public int FileVersion { get; init; }

        /// <summary>対象エンジン版(TOML <c>EngineVersion</c>)。</summary>
        public string EngineVersion { get; init; } = string.Empty;

        /// <summary>
        /// プラグインの選択(TOML の <c>[Plugins]</c> 表: <c>XeSS = true</c> / <c>DLSS = false</c>)。書かれていないプラグインは
        /// その .zplugin の defaultEnabled。解決の正本はビルドが書く ResolvedPlugins.json(Docs/Design/Plugins.md §3)で、
        /// エディタはこの選択と解決結果を比べて食い違いを知らせる。値が bool でない行は無視する。
        /// </summary>
        public IReadOnlyDictionary<string, bool> Plugins { get; init; } = new Dictionary<string, bool>();

        /// <summary>表示名 = .znproj のファイル名(拡張子なし)。ファイルが無い/読めないときは <see cref="UntitledName"/>。</summary>
        public string Name { get; init; } = UntitledName;

        /// <summary>.znproj のパス(与えられたまま。無ければ空)。About / ツールチップ表示用。</summary>
        public string FilePath { get; init; } = string.Empty;

        public const string UntitledName = "Untitled";

        /// <summary>.znproj(TOML)を読み、DTO へパースする。失敗時 false(out は名前/パスだけ埋めた既定モデル)。</summary>
        public static bool TryLoad(string projectFilePath, out ZenProject project)
        {
            string path = projectFilePath ?? string.Empty;
            project = new ZenProject { FilePath = path };
            if (string.IsNullOrEmpty(path) || !File.Exists(path))
            {
                return false;
            }

            TomlTable model;
            try
            {
                model = Toml.ToModel(File.ReadAllText(path));
            }
            catch
            {
                return false; // パース失敗。
            }

            project = new ZenProject
            {
                FileVersion = GetInt(model, "FileVersion"),
                EngineVersion = GetString(model, "EngineVersion") ?? string.Empty,
                Plugins = GetBoolTable(model, "Plugins"),
                Name = NameOf(path),
                FilePath = path,
            };
            return true;
        }

        private static string NameOf(string path)
        {
            string stem = Path.GetFileNameWithoutExtension(path);
            return string.IsNullOrEmpty(stem) ? UntitledName : stem;
        }

        private static int GetInt(TomlTable model, string key) =>
            model.TryGetValue(key, out object? v) && v is long l ? (int)l : 0; // TOML 整数は long

        private static string? GetString(TomlTable model, string key) =>
            model.TryGetValue(key, out object? v) && v is string s ? s : null;

        private static IReadOnlyDictionary<string, bool> GetBoolTable(TomlTable model, string key)
        {
            var result = new Dictionary<string, bool>(StringComparer.Ordinal);
            if (model.TryGetValue(key, out object? v) && v is TomlTable table)
            {
                foreach (KeyValuePair<string, object> pair in table)
                {
                    if (pair.Value is bool enabled)
                    {
                        result[pair.Key] = enabled;
                    }
                }
            }
            return result;
        }
    }
}
