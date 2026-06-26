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
    }

    /// <summary>
    /// 層状 TOML 設定サービス。読み取り専用の下位層(Engine/Project)→ 書き込み可能な User 層の順で
    /// 上書きマージし、編集は User 層(<see cref="_userFilePath"/>)へスパースに書き戻す。
    /// 下位層が未指定でも「C# 既定値 + User 層」で機能する(縦串の最小構成)。
    /// </summary>
    public sealed class ConfigService : IConfigService
    {
        private readonly string _userFilePath;
        private readonly IReadOnlyList<string> _baseLayerFiles;

        public ConfigService(string userFilePath, IReadOnlyList<string>? baseLayerFiles = null)
        {
            _userFilePath = userFilePath;
            _baseLayerFiles = baseLayerFiles ?? Array.Empty<string>();
        }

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

        // 既定インスタンス + 各層(下→User)の上書きで実効値を組む。
        private object LoadObject(Type type)
        {
            object instance = Activator.CreateInstance(type)!;
            string section = SectionOf(type);
            foreach (string layer in _baseLayerFiles)
            {
                ApplyLayer(layer, section, instance);
            }
            ApplyLayer(_userFilePath, section, instance);
            return instance;
        }

        // 既定との差分だけを User 層へスパースに書き戻す(全リセットなら節ごと消える)。
        private void SaveObject(object instance)
        {
            Type type = instance.GetType();
            string section = SectionOf(type);
            TomlTable root = ReadTable(_userFilePath);

            RemoveSection(root, section);
            TomlConfig.WriteSection(root, section, instance, Activator.CreateInstance(type)!);

            string? dir = Path.GetDirectoryName(_userFilePath);
            if (!string.IsNullOrEmpty(dir))
            {
                Directory.CreateDirectory(dir);
            }
            File.WriteAllText(_userFilePath, Toml.FromModel(root));
        }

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
