using System;
using System.Collections.Generic;

namespace ZenEditor.Reflection
{
    /// <summary>名前付き型定義の基底(ZnEnum/ZnStruct/ZnClass)。カタログに Id で登録される。
    /// C++ エンジン側の反射型(ZnClass/ZnStruct/ZnEnum)と語彙を揃えた C# ミラー。</summary>
    public abstract class ZnType
    {
        /// <summary>安定 Id(ZnTypeRef から参照される)。</summary>
        public required TypeId Id { get; init; }

        /// <summary>型名(表示・デバッグ用。例: "Vector3", "ComponentMobility")。</summary>
        public required string Name { get; init; }
    }

    /// <summary>Enum の 1 項目。</summary>
    public sealed class ZnEnumEntry
    {
        public required string Name { get; init; }
        public long Value { get; init; }
        public string? DisplayName { get; init; }
        public string? Tooltip { get; init; }

        public string EffectiveDisplayName => DisplayName ?? Name;
    }

    /// <summary>
    /// 列挙型定義。C# 側に対応する enum が無くても、項目をデータとして持つのでコンボを描ける。
    /// </summary>
    public sealed class ZnEnum : ZnType
    {
        /// <summary>ビットフラグ enum か(true なら複数選択トグル)。</summary>
        public bool IsFlags { get; init; }

        public IReadOnlyList<ZnEnumEntry> Entries { get; init; } = Array.Empty<ZnEnumEntry>();

        public ZnEnumEntry? FindByValue(long value)
        {
            foreach (ZnEnumEntry e in Entries)
            {
                if (e.Value == value)
                {
                    return e;
                }
            }
            return null;
        }
    }

    /// <summary>構造体(値型)定義。同一性を持たず、インラインで展開される(例: Vector3)。</summary>
    public sealed class ZnStruct : ZnType
    {
        public IReadOnlyList<Property> Fields { get; init; } = Array.Empty<Property>();
    }

    /// <summary>クラス(オブジェクト的)定義。継承を持ち、同一性(参照)を持つ。</summary>
    public sealed class ZnClass : ZnType
    {
        /// <summary>基底クラスの Id(継承チェーン。null=なし)。</summary>
        public TypeId? BaseId { get; init; }

        /// <summary>このクラスで直接宣言されたフィールド(継承分は含まない)。</summary>
        public IReadOnlyList<Property> Fields { get; init; } = Array.Empty<Property>();

        /// <summary>
        /// 必須コンポーネントの型名(schema "requires"=C++ ZNCLASS(RequireComponent) の直接宣言分。
        /// 継承分は含まない——読み手が基底チェーンで集約する)。追加時に不足していれば自動追加する。
        /// </summary>
        public IReadOnlyList<string> Requires { get; init; } = Array.Empty<string>();

        /// <summary>
        /// 「コンポーネントを追加」メニューのパス("カテゴリ/…/表示名")。C++ の ZNCLASS(AddComponentMenu = "…") /
        /// C# の [AddComponentMenu("…")]。null = メニューに出さない(基底・内部用)。opt-in。
        /// </summary>
        public string? AddComponentMenu { get; init; }

        /// <summary>この型を追加メニューに出すか(AddComponentMenu を持ち、構築できる)。</summary>
        public bool IsAddable => AddComponentMenu != null && Constructible;

        /// <summary>
        /// ZNCLASS(DisallowMultiple) を**直接**宣言したか。宣言した型 T について「同じ Entity に、T とその派生は 1 個まで」。
        /// 既定は複数可(同じ Entity に同型のコンポーネントを複数持てる)。
        /// </summary>
        public bool DisallowMultiple { get; init; }

        /// <summary>既定構築できるか(SchemaDump "constructible" = TypeInfo::CanConstruct。純粋仮想の基底は false)。未指定は true。</summary>
        public bool Constructible { get; init; } = true;

        /// <summary>
        /// 継承フィールドの既定値上書き(SchemaDump "inheritedDefaults")。派生クラスのコンストラクタが基底の
        /// 初期化子を書き換える場合(DirectionalLightComponent の _intensity=100000 等)に、新規作成値を
        /// 基底の "default" ではなく派生の既定構築値にするための情報。<see cref="DefaultValues.ForClass"/> が最派生優先で適用する。
        /// </summary>
        public IReadOnlyList<Property> InheritedDefaults { get; init; } = Array.Empty<Property>();

        /// <summary>
        /// 型の旧名(C# [FormerName] / C++ ZNCLASS(FormerName)。schema "formerNames")。<see cref="TypeRegistry"/> の名前引きは
        /// 旧名もこの型へ解決する(保存は正典名で書くので、開いて保存すれば新名に置き換わる)。<c>Docs/Design/ScriptData.md</c> §3。
        /// </summary>
        public IReadOnlyList<string> FormerNames { get; init; } = Array.Empty<string>();

        /// <summary>
        /// ScriptData のクラスをエディタの作成メニューに出すときのパス(C# [CreateMenu("…")]。schema "createMenu")。
        /// null = メニューに直接は出さない(型を選ぶ作成画面では選べる)。<c>Docs/Design/ScriptData.md</c> §4。
        /// </summary>
        public string? CreateMenu { get; init; }
    }
}
