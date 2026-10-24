using System;
using System.Collections.Generic;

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
        Keyable = 1 << 6,    // シーケンサーでキーを打てる(ZNPROPERTY(Keyable))
        /// <summary>
        /// この bool は自分の行を持たず、これを <c>Meta["EditCondition"]</c> に指す値の行の左にチェックボックスとして
        /// 埋め込まれる(ZNPROPERTY(InlineEditConditionToggle)。UE の InlineEditConditionToggle)。
        /// </summary>
        InlineEditConditionToggle = 1 << 7,
        /// <summary>
        /// 参照先テクスチャの全 mip を GPU で読む(ZNPROPERTY(FullMipResidency))。cook が ImportMap 行の使われ方
        /// (<c>AssetRefUsage.FullMipResidency</c>)として書き、ランタイムは依存解決の時点で全 mip の常駐要求を出す。
        /// </summary>
        FullMipResidency = 1 << 8,
        /// <summary>
        /// 要素数と順序を持ち主が決める配列(ZNPROPERTY(FixedSlots)。マテリアルのスロット)。Prefab の上書きは要素の位置で記録する。
        /// 付いていない配列の上書きは丸ごと 1 つ。
        /// </summary>
        FixedSlots = 1 << 9,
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

        /// <summary>
        /// スキーマ由来の既定値(C++ の初期化子。例 <c>LinearColor _color{1,1,1,1}</c>)。無ければ null で、
        /// その場合は型の 0/空/null を既定とする(<see cref="DefaultValues"/>)。struct はサブフィールド既定を持つ。
        /// </summary>
        public PropertyValue? Default { get; init; }

        /// <summary>自由メタデータ(ClampMin/ClampMax/UIMin/UIMax/Units/ToolTip/EditCondition…)。</summary>
        public IReadOnlyDictionary<string, string> Meta { get; init; } = EmptyMeta;

        /// <summary><see cref="Meta"/> のキー: 編集条件(同じ型の bool プロパティ名)。C++ の ZNPROPERTY(EditCondition = 名前)。</summary>
        public const string EditConditionMeta = "EditCondition";

        /// <summary>編集条件の bool プロパティ名(無ければ null)。</summary>
        public string? EditCondition => Meta.TryGetValue(EditConditionMeta, out string? condition) ? condition : null;

        /// <summary>
        /// リネームの読み互換 alias(C++ の ZNPROPERTY(Alias = 旧名) → schema.json)。移行窓:
        /// 保存データの旧フィールド名をこのプロパティへ解決する(書きは常に <see cref="Name"/>)。
        /// 全アセット再保存(zen resave-assets)後に C++ 側で外す運用。
        /// </summary>
        public IReadOnlyList<string> Aliases { get; init; } = Array.Empty<string>();

        /// <summary>名前が現行名 or alias に一致するか(保存データ読み・上書きパス解決の共通判定)。</summary>
        public bool MatchesName(string name)
        {
            if (Name == name)
            {
                return true;
            }
            for (int i = 0; i < Aliases.Count; i++)
            {
                if (Aliases[i] == name)
                {
                    return true;
                }
            }
            return false;
        }

        private static readonly IReadOnlyDictionary<string, string> EmptyMeta =
            new Dictionary<string, string>();

        public bool HasFlag(PropertyFlags flag) => (Flags & flag) != 0;

        /// <summary>表示名(無ければ Name を整形)。</summary>
        public string EffectiveDisplayName => DisplayName ?? Humanize(Name);

        public string? GetMeta(string key) => Meta.TryGetValue(key, out string? v) ? v : null;

        public bool TryGetMetaFloat(string key, out double value)
        {
            value = 0;
            return GetMeta(key) is { } s &&
                   double.TryParse(s, System.Globalization.CultureInfo.InvariantCulture, out value);
        }

        /// <summary>
        /// reflection の実フィールド名を表示名へ整形する。生の <see cref="Name"/> は変えず表示時にだけ使う。
        /// やることは「先頭の '_'(エンジンの private メンバ規約 "_foo")を除去して先頭を大文字化し UpperCamel にする」だけ。
        /// 途中の '_' やスペース分割・bool の "b" 除去はしない。例: <c>_location</c> → "Location"、<c>_x</c> → "X"、
        /// <c>_fieldOfView</c> → "FieldOfView"、<c>RelativeLocation</c> → "RelativeLocation"(変化なし)。
        /// </summary>
        public static string Humanize(string name)
        {
            if (string.IsNullOrEmpty(name))
            {
                return name;
            }

            // 先頭の '_' を落とす。
            int start = 0;
            while (start < name.Length && name[start] == '_')
            {
                start++;
            }

            if (start >= name.Length)
            {
                return name; // 装飾だけだった(例: "_")。元の名前を返す。
            }

            // 先頭を大文字化(camel → UpperCamel)。残りはそのまま。
            return char.ToUpperInvariant(name[start]) + name[(start + 1)..];
        }
    }
}
