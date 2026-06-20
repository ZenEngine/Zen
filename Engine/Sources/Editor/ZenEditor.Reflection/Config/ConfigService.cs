using System;
using System.Collections.Generic;
using System.IO;
using Tomlyn;
using Tomlyn.Model;

namespace ZenEditor.Reflection.Config
{
    /// <summary>PropertyGrid 編集用セッション。<see cref="Values"/> を編集後 <see cref="Save"/> で永続化する。</summary>
    public sealed record ConfigEditSession(ConfigSchema Schema, StructValue Values, Action Save);

    public interface IConfigService
    {
        /// <summary>既定値に各層(下から)を上書きした実効インスタンスを得る。</summary>
        T Load<T>() where T : new();

        /// <summary>既定と異なる差分だけを User 層(書ける最上位)へ保存する。</summary>
        void Save<T>(T instance) where T : new();

        /// <summary>PropertyGrid 表示・編集・保存をまとめたセッションを開く。</summary>
        ConfigEditSession Open<T>() where T : new();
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

        public T Load<T>() where T : new()
        {
            var instance = new T();
            string section = SectionOf(typeof(T));

            // 下位層 → User の順で上書き(後勝ち)。
            foreach (string layer in _baseLayerFiles)
            {
                ApplyLayer(layer, section, instance);
            }
            ApplyLayer(_userFilePath, section, instance);
            return instance;
        }

        public void Save<T>(T instance) where T : new()
        {
            string section = SectionOf(typeof(T));
            TomlTable root = ReadTable(_userFilePath);

            // 既存の節を一旦消し、既定との差分だけを書き直す(全リセットなら節ごと消える)。
            RemoveSection(root, section);
            TomlConfig.WriteSection(root, section, instance!, new T());

            string? dir = Path.GetDirectoryName(_userFilePath);
            if (!string.IsNullOrEmpty(dir))
            {
                Directory.CreateDirectory(dir);
            }
            File.WriteAllText(_userFilePath, Toml.FromModel(root));
        }

        public ConfigEditSession Open<T>() where T : new()
        {
            T instance = Load<T>();
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(T));
            StructValue values = ConfigReflector.ReadValues(instance);
            return new ConfigEditSession(schema, values, () =>
            {
                ConfigReflector.WriteValues(instance, values);
                Save(instance);
            });
        }

        public static string SectionOf(Type type)
        {
            var attr = (ConfigSectionAttribute?)Attribute.GetCustomAttribute(type, typeof(ConfigSectionAttribute));
            return attr?.Path ?? type.Name;
        }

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
