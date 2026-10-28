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

    /// <summary>
    /// World の Entity を全部、1 個ずつ返す。型で絞るのは呼び手(<see cref="Entity.GetComponent{T}()"/> /
    /// <see cref="Entity.EnumerateComponents"/>)。型で引く口は置かない(GameplayScriptingModel.md §7.2)。
    /// 始めた時点の一覧を回し、途中で破棄された Entity は飛ばす(途中で作った Entity は出ない)。順は決定的(格納順。作った順とは限らない)。
    /// 全部を回すので、毎フレーム呼ぶなら数を見て決める(見つけた物を覚えておく)。
    /// </summary>
    public static IEnumerable<Entity> EnumerateEntities()
    {
        ulong[] ids = CollectEntityIds(); // 結線の確認は呼んだ時点で(列挙の始まりまで遅らせない)
        return EnumerateAlive(ids);
    }

    private static IEnumerable<Entity> EnumerateAlive(ulong[] ids)
    {
        foreach (ulong id in ids)
        {
            var entity = new Entity(id);
            if (entity.IsAlive)
            {
                yield return entity;
            }
        }
    }

    private static unsafe ulong[] CollectEntityIds()
    {
        Native.Require(Native.Api.CollectEntities != null, "CollectEntities");
        int count = Native.Api.CollectEntities(null, 0); // 戻り = 全部で何個あるか
        while (true)
        {
            ulong[] ids = new ulong[Math.Max(count, 0)];
            int total;
            fixed (ulong* p = ids)
            {
                total = Native.Api.CollectEntities(p, ids.Length);
            }
            if (total <= ids.Length)
            {
                return total == ids.Length ? ids : ids[..total];
            }
            count = total; // 間に増えた = 全部入る大きさで取り直す(黙って切り捨てない。§7.3)
        }
    }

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
