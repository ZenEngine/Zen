using System;
using System.Collections.Generic;
using System.Text;

namespace ZenEditor.Reflection
{
    /// <summary>プロパティ1個の編集挙動フラグ(UE の UPROPERTY フラグ相当)。</summary>
    [Flags]
    public enum PropertyFlags
    {
        None = 0,
        ReadOnly = 1 << 0,   // 表示のみ
        Advanced = 1 << 1,   // 既定は「Advanced」折りたたみ内
        Instanced = 1 << 2,  // 参照先をインライン展開(サブオブジェクト)
        Transient = 1 << 3,  // 保存しない(派生/計算値など)
        EditConst = 1 << 4,  // 実行時は編集不可
        MultiLine = 1 << 5,  // 複数行テキスト
    }

    /// <summary>
    /// 1フィールド(プロパティ)の静的記述。エンジン reflection 由来の「定義」(UE の FProperty 相当)。
    /// 値そのものは持たない(値は <see cref="PropertyValue"/> 側)。
    /// </summary>
    public sealed class Property
    {
        /// <summary>安定 ID(エンジン側の実プロパティ名)。</summary>
        public required string Name { get; init; }

        /// <summary>表示ラベル。未指定なら <see cref="Name"/> を整形して使う。</summary>
        public string? DisplayName { get; init; }

        /// <summary>カテゴリ。"Rendering|Lighting" のように '|' で階層も表せる。</summary>
        public string Category { get; init; } = string.Empty;

        /// <summary>このプロパティの型(再帰記述子)。</summary>
        public required ZnTypeRef Type { get; init; }

        public PropertyFlags Flags { get; init; }

        /// <summary>自由メタデータ(ClampMin/ClampMax/UIMin/UIMax/Units/ToolTip/EditCondition…)。</summary>
        public IReadOnlyDictionary<string, string> Meta { get; init; } = EmptyMeta;

        private static readonly IReadOnlyDictionary<string, string> EmptyMeta =
            new Dictionary<string, string>();

        public bool HasFlag(PropertyFlags flag) => (Flags & flag) != 0;

        /// <summary>表示名(無ければ Name を人間可読化)。</summary>
        public string EffectiveDisplayName => DisplayName ?? Humanize(Name);

        public string? GetMeta(string key) => Meta.TryGetValue(key, out string? v) ? v : null;

        public bool TryGetMetaFloat(string key, out double value)
        {
            value = 0;
            return GetMeta(key) is { } s &&
                   double.TryParse(s, System.Globalization.CultureInfo.InvariantCulture, out value);
        }

        /// <summary>"bUseGravity" → "Use Gravity"、"RelativeLocation" → "Relative Location" 程度の簡易整形。</summary>
        public static string Humanize(string name)
        {
            if (string.IsNullOrEmpty(name))
            {
                return name;
            }

            int start = 0;
            // UE 流: bool の "b" 接頭は落とす(bFoo → Foo)。
            if (name.Length >= 2 && name[0] == 'b' && char.IsUpper(name[1]))
            {
                start = 1;
            }

            var sb = new StringBuilder(name.Length + 4);
            for (int i = start; i < name.Length; i++)
            {
                char c = name[i];
                if (i > start && char.IsUpper(c) && !char.IsUpper(name[i - 1]))
                {
                    sb.Append(' ');
                }
                sb.Append(c);
            }
            return sb.ToString();
        }
    }
}
