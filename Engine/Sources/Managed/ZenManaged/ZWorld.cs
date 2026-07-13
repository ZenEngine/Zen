namespace ZenManaged;

/// <summary>
/// World 操作(エンティティの生成/破棄/検索)。低頻度 API(毎フレーム大量に呼ぶものではない)。
/// 破棄・コンポーネント削除はネイティブ側の WorldObserver が描画 binding と managed インスタンスを
/// 自動追従させる(後始末の手動プロトコルなし)。
/// </summary>
public static class ZWorld
{
    /// <summary>エンティティを生成する(TransformComponent 付き・ルート)。</summary>
    public static unsafe Entity CreateEntity(string name)
        => new(Native.WithUtf8(name, p => Native.Api.CreateEntity((byte*)p)));

    /// <summary>名前で検索する(深さ優先で最初の一致。見つからなければ IsValid=false)。</summary>
    public static unsafe Entity Find(string name)
        => new(Native.WithUtf8(name, p => Native.Api.FindEntityByName((byte*)p)));
}
