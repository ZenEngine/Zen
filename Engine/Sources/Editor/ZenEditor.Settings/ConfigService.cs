using System;
using System.Collections.Generic;
using System.IO;
using Tomlyn;
using Tomlyn.Model;

using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Settings
{
    /// <summary>
    /// PropertyGrid 編集用セッション。<see cref="Target"/> 経由でモデル(<see cref="Instance"/>)を直接
    /// write-through 編集し(snapshot 無し)、<see cref="Save"/> で永続化する。Instance が observable なら
    /// 編集は即 INPC を発火する(live-apply の前提)。
    /// </summary>
    public sealed record ConfigEditSession(ConfigSchema Schema, object Instance, IPropertyTarget Target, Action Save);

    public interface IConfigService
    {
        /// <summary>既定値に各層(下から)を上書きした実効インスタンスを得る。</summary>
        T Load<T>() where T : new();

        /// <summary>既定と異なる差分だけを User 層(書ける最上位)へ保存する。</summary>
        void Save<T>(T instance) where T : new();

        /// <summary>PropertyGrid 表示・編集・保存をまとめたセッションを開く。</summary>
        ConfigEditSession Open<T>() where T : new();

        /// <summary>型指定でセッションを開く(Preferences の発見経路用)。</summary>
        ConfigEditSession Open(Type type);

        /// <summary>設定を保存した直後(引数 = 設定クラスの型)。保存された値を使う側が読み直す合図。</summary>
        event Action<Type>? Saved
        {
            add { }
            remove { }
        }

        /// <summary>この設定クラスの書き込み先ファイル(設定画面の見出しに出す)。分からなければ null。</summary>
        string? FileOf(Type type) => null;
    }

    /// <summary>
    /// 層状 TOML 設定サービス。読み取り専用の下位層(Engine/Project)→ 書き込み可能な User 層の順で
    /// 上書きマージし、編集は User 層(<see cref="_userFilePath"/>)へスパースに書き戻す。
    /// 下位層が未指定でも「C# 既定値 + User 層」で機能する(縦串の最小構成)。
    ///
    /// <para>
    /// <see cref="SettingsFileType.PerProject"/> の設定(プロジェクトの Config ディレクトリが与えられたとき)は User 層を使わず、
    /// プロジェクトのファイル(<c>Config/&lt;FileName&gt;.toml</c>)が書き込み先 = 最上位の層になる(チームで共有する値。
    /// 個人の上書きで cook の結果が変わらないように)。
    /// </para>
    /// </summary>
    public sealed class ConfigService : IConfigService
    {
        private readonly string _userFilePath;
        private readonly IReadOnlyList<string> _baseLayerFiles;
        private readonly string? _projectConfigDir;

        /// <summary>プロジェクト単位の設定の既定のファイル名(拡張子なし)。</summary>
        public const string DefaultProjectFileName = "ProjectEditor";

        /// <summary>
        /// エディタの標準の層構成で作る(エディタ本体とヘッドレスのベンチが同じ構成を使う。構成の真実はここ 1 か所)。
        /// User(書込み可)= <c>Saved/UserEditor.toml</c>、Engine = 同梱の既定 <c>EngineEditor.toml</c>、
        /// Project = <c>Config/ProjectEditor.toml</c>。プロジェクト単位の設定の書き込み先 = <paramref name="configDir"/>。
        /// </summary>
        public static ConfigService ForEditorLayout(string savedDir, string engineDir, string configDir) =>
            new(
                Path.Combine(savedDir, "UserEditor.toml"),
                new[]
                {
                    Path.Combine(engineDir, "EngineEditor.toml"),
                    Path.Combine(configDir, DefaultProjectFileName + ".toml"),
                },
                configDir);

        public ConfigService(string userFilePath, IReadOnlyList<string>? baseLayerFiles = null, string? projectConfigDir = null)
        {
            _userFilePath = userFilePath;
            _baseLayerFiles = baseLayerFiles ?? Array.Empty<string>();
            _projectConfigDir = projectConfigDir;
        }

        public event Action<Type>? Saved;

        public T Load<T>() where T : new() => (T)LoadObject(typeof(T));

        public void Save<T>(T instance) where T : new() => SaveObject(instance!);

        public ConfigEditSession Open<T>() where T : new() => Open(typeof(T));

        public ConfigEditSession Open(Type type)
        {
            object instance = LoadObject(type);
            ConfigSchema schema = ConfigReflector.BuildSchema(type);
            // 詳細パネルは NativeTarget でインスタンスを直接編集(write-through)。Save は永続化のみ。
            return new ConfigEditSession(schema, instance, new NativeTarget(instance), () => SaveObject(instance));
        }

        // 既定インスタンス + 各層(下→書き込み先)の上書きで実効値を組む。
        // 共有の設定(PerProject)は既定層を読まない = C# の既定値 ← Config/<FileName>.toml だけ。cook(CLI)と地形の読み口は
        // 既定層を渡さないので、エディタだけが既定層の値を使うと実効値が食い違う(Docs/Design/EditorSettings.md §2 軸 A)。
        private object LoadObject(Type type)
        {
            object instance = Activator.CreateInstance(type)!;
            string section = SectionOf(type);
            string target = WritableFileOf(type);
            bool shared = _projectConfigDir != null && SettingsFileTypeOf(type) == SettingsFileType.PerProject;
            foreach (string layer in shared ? Array.Empty<string>() : _baseLayerFiles)
            {
                if (!SamePath(layer, target)) // 書き込み先が下位層にも並んでいたら最上位として 1 回だけ読む
                {
                    ApplyLayer(layer, section, instance);
                }
            }
            ApplyLayer(target, section, instance);
            return instance;
        }

        // 既定との差分だけを書き込み先の層へスパースに書き戻す(全リセットなら節ごと消える)。
        private void SaveObject(object instance)
        {
            Type type = instance.GetType();
            string section = SectionOf(type);
            string target = WritableFileOf(type);
            TomlTable root = ReadTable(target);

            RemoveSection(root, section);
            TomlConfig.WriteSection(root, section, instance, Activator.CreateInstance(type)!);

            string? dir = Path.GetDirectoryName(target);
            if (!string.IsNullOrEmpty(dir))
            {
                Directory.CreateDirectory(dir);
            }
            File.WriteAllText(target, Toml.FromModel(root));
            Saved?.Invoke(type);
        }

        /// <summary>
        /// 設定クラスの書き込み先ファイル。プロジェクト単位の設定はプロジェクトの Config ディレクトリ(与えられていれば)、
        /// それ以外は User 層。
        /// </summary>
        public string? FileOf(Type type) => WritableFileOf(type);

        public string WritableFileOf(Type type)
        {
            if (_projectConfigDir != null && SettingsFileTypeOf(type) == SettingsFileType.PerProject)
            {
                return ProjectFileOf(_projectConfigDir, type);
            }
            return _userFilePath;
        }

        /// <summary>プロジェクト単位の設定クラスのファイル(<c>&lt;configDir&gt;/&lt;FileName&gt;.toml</c>)。</summary>
        public static string ProjectFileOf(string projectConfigDir, Type type)
        {
            string name = ((SettingsFileAttribute?)Attribute.GetCustomAttribute(type, typeof(SettingsFileAttribute)))?.FileName
                ?? DefaultProjectFileName;
            return Path.Combine(projectConfigDir, name + ".toml");
        }

        private static bool SamePath(string a, string b) =>
            string.Equals(Path.GetFullPath(a), Path.GetFullPath(b), StringComparison.OrdinalIgnoreCase);

        /// <summary>セクション名はクラス名をそのまま使う。</summary>
        public static string SectionOf(Type type) => type.Name;

        /// <summary>設定クラスの保存先ファイル種別([SettingsFile]。未指定は PerUser)。</summary>
        public static SettingsFileType SettingsFileTypeOf(Type type) =>
            ((SettingsFileAttribute?)Attribute.GetCustomAttribute(type, typeof(SettingsFileAttribute)))?.Type
            ?? SettingsFileType.PerUser;

        private static void ApplyLayer(string file, string section, object instance)
        {
            if (File.Exists(file))
            {
                TomlConfig.ApplySection(ReadTable(file), section, instance);
            }
        }

        private static TomlTable ReadTable(string file)
        {
            if (!File.Exists(file))
            {
                return new TomlTable();
            }
            return Toml.ToModel(File.ReadAllText(file));
        }

        // section("A.B.C")の末端ノードを親テーブルから取り除く。
        private static void RemoveSection(TomlTable root, string section)
        {
            string[] parts = section.Split('.');
            TomlTable cur = root;
            for (int i = 0; i < parts.Length - 1; i++)
            {
                if (cur.TryGetValue(parts[i], out object? next) && next is TomlTable t)
                {
                    cur = t;
                }
                else
                {
                    return;
                }
            }
            cur.Remove(parts[^1]);
        }
    }
}
