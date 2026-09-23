namespace ZenManaged;

/// <summary>
/// World 操作(エンティティの生成/破棄/検索)。低頻度 API(毎フレーム大量に呼ぶものではない)。
/// 破棄・コンポーネント削除はネイティブ側の WorldObserver が描画 binding と managed インスタンスを
/// 自動追従させる(後始末の手動プロトコルなし)。
/// </summary>
public static class World
{
    /// <summary>エンティティを生成する(TransformComponent 付き・ルート)。</summary>
    public static unsafe Entity CreateEntity(string name)
        => new(Native.WithUtf8(name, p => Native.Api.CreateEntity((byte*)p)));

    /// <summary>名前で検索する(深さ優先で最初の一致。見つからなければ IsValid=false)。</summary>
    public static unsafe Entity Find(string name)
        => new(Native.WithUtf8(name, p => Native.Api.FindEntityByName((byte*)p)));

    /// <summary>
    /// cooked Prefab を World へ実体化する(ルート entity を返す。失敗は IsValid=false)。
    /// ロード済みなら実質即時。未ロードだと同期ロードでヒッチしうるので、頻繁に撃つ prefab は
    /// 事前に <see cref="ResourceRef.LoadAsync"/> で温めておくこと。
    /// </summary>
    public static unsafe Entity SpawnPrefab(ResourceId<ResPrefab> prefab, Entity parent = default)
        => SpawnPrefab(prefab, parent, System.Numerics.Vector3.Zero, System.Numerics.Quaternion.Identity,
            System.Numerics.Vector3.One);

    /// <summary>ワールド TRS を指定して cooked Prefab を実体化する。</summary>
    public static unsafe Entity SpawnPrefab(
        ResourceId<ResPrefab> prefab, Entity parent, in System.Numerics.Vector3 position,
        in System.Numerics.Quaternion rotation, in System.Numerics.Vector3 scale)
    {
        float* pos = stackalloc float[3] { position.X, position.Y, position.Z };
        float* rot = stackalloc float[4] { rotation.X, rotation.Y, rotation.Z, rotation.W };
        float* scl = stackalloc float[3] { scale.X, scale.Y, scale.Z };
        return new Entity(Native.Api.SpawnPrefab(prefab.Low, prefab.High, parent.Id, pos, rot, scl));
    }

    /// <summary>
    /// プレイヤー開始地点(PlayerStartComponent を持つエンティティ)を引く。見つからなければ
    /// IsValid=false で、position/rotation は既定値。
    ///
    /// engine は地点を**返すだけで何も湧かさない** — そこに pawn を作るのは呼び出し側の責務
    /// (<see cref="SpawnPrefab(ResourceId{ResPrefab}, Entity, in System.Numerics.Vector3, in System.Numerics.Quaternion, in System.Numerics.Vector3)"/>)。
    /// 番号一致の地点が「誰でも可」(-1)の地点より優先される。play 開始/リスポーンで撃つ低頻度 API。
    /// </summary>
    /// <param name="playerIndex">ローカルプレイヤー番号。-1 = 番号を問わない。</param>
    public static unsafe Entity FindPlayerStart(
        int playerIndex, out System.Numerics.Vector3 position, out System.Numerics.Quaternion rotation)
    {
        float* pos = stackalloc float[3];
        float* rot = stackalloc float[4];
        ulong entityId = 0;
        if (Native.Api.FindPlayerStart(playerIndex, &entityId, pos, rot) == 0)
        {
            position = System.Numerics.Vector3.Zero;
            rotation = System.Numerics.Quaternion.Identity;
            return default;
        }
        position = new System.Numerics.Vector3(pos[0], pos[1], pos[2]);
        rotation = new System.Numerics.Quaternion(rot[0], rot[1], rot[2], rot[3]);
        return new Entity(entityId);
    }
}
