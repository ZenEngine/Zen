using ZenEditor.Primitives;

namespace ZenEditor.Core.Assets
{
    // 無印 AssetId は ZenEditor.Primitives へ移動(エディタ全体の語彙型 = 依存ゼロの leaf)。
    // ここには Asset 型に依存する型付きラッパだけが残る。


    /// <summary>
    /// **Hard 参照**の型付き id(ImportMap kind=Hard)。ロード時に閉包へ含まれ、親の Ready はこれを待つ。
    /// 中身は <see cref="AssetId"/> だけ —— **実体は保持しない**(エディタは実体を生かす責任を持たないため。
    /// 生かしているのは <see cref="AssetManager"/> のキャッシュ)。wire も id 16B で <see cref="AssetId{T}"/> と同一。
    /// RefKind は**型が決める**(アノテーションで別指定しない。AssetSystemV2.md §2)。
    /// </summary>
    public readonly record struct HardAssetId<T>(AssetId Value) where T : Asset
    {
        public bool IsValid => Value.IsValid;

        public static implicit operator AssetId(HardAssetId<T> id) => id.Value;
        public static explicit operator HardAssetId<T>(AssetId id) => new(id);

        public override string ToString() => Value.ToString();
    }

    /// <summary>
    /// **Soft 参照**の型付き id(ImportMap kind=Soft)。閉包に入らず、親の Ready を妨げない
    /// (使う側が明示的にロードする)。cook の依存には載るので、指した先は同梱され参照索引にも出る。
    /// C++ の <c>TResourceId&lt;T&gt;</c> に対応する。
    /// </summary>
    public readonly record struct SoftAssetId<T>(AssetId Value) where T : Asset
    {
        public bool IsValid => Value.IsValid;

        public static implicit operator AssetId(SoftAssetId<T> id) => id.Value;
        public static explicit operator SoftAssetId<T>(AssetId id) => new(id);

        public override string ToString() => Value.ToString();
    }
}
