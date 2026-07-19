namespace ZenManaged;

/// <summary>
/// native(C++)コンポーネントへの型付きハンドルの契約。実装は schema(C++ リフレクション)から
/// コード生成される(Generated/NativeComponents.g.cs)——手書きしない。
///
/// ハンドル方針(fake null 禁止): 実装は Entity ハンドルと定数 ID だけを持つ readonly struct で、
/// native オブジェクトとペアの managed ラッパーを作らない。コンポーネント/エンティティが消えていても
/// ハンドル自体は有効なままで、各プロパティアクセスが false/既定値に落ちるだけ。
/// </summary>
public interface INativeComponent<TSelf> where TSelf : struct, INativeComponent<TSelf>
{
    /// <summary>C++ TypeInfo::GetTypeId()(型名の FNV-1a32)。</summary>
    static abstract uint TypeId { get; }

    /// <summary>C++ の型名(AddComponent が使う)。</summary>
    static abstract string TypeName { get; }

    /// <summary>エンティティハンドルからの構築(Entity.GetComponent&lt;T&gt; が呼ぶ)。</summary>
    static abstract TSelf Create(Entity entity);
}
