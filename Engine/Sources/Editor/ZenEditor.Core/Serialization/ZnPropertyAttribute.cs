using System;

namespace ZenEditor.Core.Serialization
{
    /// <summary>
    /// 直列化対象マーカー(オプトイン)。付けた public get/set プロパティだけが ZTFS v2 の wire に載る。
    /// wire キーはプロパティ名そのもの(番号採番なし)— リネームは <see cref="ZnPropertyAliasAttribute"/> で
    /// 旧名を読めるようにし、再保存(zen resave-assets)で新名へ焼き直してから属性を外す。
    /// C++ の ZNPROPERTY() と対称の「宣言だけで完結する」注釈。
    /// </summary>
    [AttributeUsage(AttributeTargets.Property)]
    public sealed class ZnPropertyAttribute : Attribute
    {
        /// <summary>
        /// レガシー受けプロパティ(型変更の移行用)。**読みには参加するが書きには出ない**。
        /// 旧型のままデータを受け、<see cref="IPostDeserialize.OnAfterDeserialize"/> で新プロパティへ
        /// 変換する。移行完了(全アセット再保存)後はプロパティごと削除する運用。
        /// </summary>
        public bool LegacyReadOnly { get; init; }
    }

    /// <summary>
    /// デシリアライズ直後フック。record(root・ネスト・配列要素)が読み終わった直後に
    /// シリアライザが呼ぶ。型変更の移行(レガシー受けプロパティ → 新プロパティへの変換)や
    /// 派生キャッシュの再構築に使う。書き込み側では呼ばれない。
    /// <see cref="DeserializeContext"/> からサブシステム版(CustomVersions)を問い合わせて
    /// 版分岐の移行が書ける(記録が無いデータは全システム 0 = 最古)。
    /// </summary>
    public interface IPostDeserialize
    {
        void OnAfterDeserialize(DeserializeContext context);
    }

    /// <summary>
    /// プロパティリネームの読み互換(移行窓)。旧 wire 名を貼ると**読み込みだけ**旧名でも解決される
    /// (書き込みは常に現行名)。全アセット再保存後にこの属性を消す運用。
    /// 旧名が同型内の現行プロパティ名・別の alias と衝突する宣言は初回使用時に fail-loud。
    /// </summary>
    [AttributeUsage(AttributeTargets.Property, AllowMultiple = true)]
    public sealed class ZnPropertyAliasAttribute : Attribute
    {
        public ZnPropertyAliasAttribute(string formerName) => FormerName = formerName;

        /// <summary>wire 上の旧フィールド名。</summary>
        public string FormerName { get; }
    }

    /// <summary>
    /// 多相直列化の実行時型マーカー。抽象宣言型のメンバ/要素に実体として現れる型に付ける。
    /// schema name(wire の "$type" 判別子)は省略時クラス短名、必要なら明示。
    /// 登録コードは不要 — シリアライザが基底型ごとにロード済みアセンブリを走査してキャッシュする。
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, Inherited = false)]
    public sealed class ZnClassAttribute : Attribute
    {
        public ZnClassAttribute(string? schemaName = null) => SchemaName = schemaName;

        /// <summary>wire に書く型名(null = クラス短名)。</summary>
        public string? SchemaName { get; }
    }

    /// <summary>
    /// schema name("$type" 判別子)リネームの読み互換(移行窓)。旧 schema name を貼ると
    /// 読み込みだけ旧名でも型解決される(書き込みは常に現行 schema name)。
    /// クラス名だけ変えたいときはこれではなく <see cref="ZnClassAttribute"/> の schemaName に旧名を
    /// 固定すればよい(wire 不変)— これは wire 上の名前自体を変えたいときの移行窓。
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, Inherited = false, AllowMultiple = true)]
    public sealed class ZnClassAliasAttribute : Attribute
    {
        public ZnClassAliasAttribute(string formerSchemaName) => FormerSchemaName = formerSchemaName;

        /// <summary>wire 上の旧 "$type" 名。</summary>
        public string FormerSchemaName { get; }
    }
}
