using ZenEditor.Primitives;

namespace ZenEditor.Core.Assets
{
    // 無印 AssetId は ZenEditor.Primitives へ移動(エディタ全体の語彙型 = 依存ゼロの leaf)。
    // ここには Asset 型に依存する型付きラッパだけが残る。

    /// <summary>
    /// 型付きの <see cref="AssetId"/>。「この id は <typeparamref name="T"/> のアセットを指す」を
    /// コンパイル時に表す永続・型付き参照(ディスク上の同一性)。実行時ハンドルの
    /// <see cref="AssetHandle{T}"/> とは別物で、こちらはシリアライズ可能な参照・
    /// 「このアセットを開く/ロードする」等の型安全な指定に使う。
    /// </summary>
    public readonly record struct AssetId<T>(AssetId Value) where T : Asset
    {
        public bool IsValid => Value.IsValid;

        /// <summary>レジストリ等、型を問わない API へ渡すための無印 <see cref="AssetId"/>。</summary>
        public static implicit operator AssetId(AssetId<T> id) => id.Value;

        /// <summary>無印 id に型を主張して付与する(呼び出し側の保証)。</summary>
        public static explicit operator AssetId<T>(AssetId id) => new(id);

        public override string ToString() => Value.ToString();
    }
}
