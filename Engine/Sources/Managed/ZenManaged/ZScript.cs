using System.Numerics;

namespace ZenManaged;

/// <summary>
/// ネイティブ World のエンティティを指す**ハンドル**(versioned な EntityId の u64 生値)。
/// 寿命は常に C++ 側が持ち、破棄済みハンドルへの操作は各 API が false を返すだけ(fake null なし)。
/// </summary>
public readonly struct Entity : IEquatable<Entity>
{
    public ulong Id { get; }

    public Entity(ulong id) => Id = id;

    /// <summary>ローカル transform を読む(エンティティ消滅/Transform 無しは false)。</summary>
    public unsafe bool GetLocalTransform(out Vector3 position, out Quaternion rotation, out Vector3 scale)
    {
        float* pos = stackalloc float[3];
        float* rot = stackalloc float[4];
        float* scl = stackalloc float[3];
        if (Native.Api.GetLocalTransform(Id, pos, rot, scl) == 0)
        {
            position = default; rotation = Quaternion.Identity; scale = Vector3.One;
            return false;
        }
        position = new Vector3(pos[0], pos[1], pos[2]);
        rotation = new Quaternion(rot[0], rot[1], rot[2], rot[3]);
        scale = new Vector3(scl[0], scl[1], scl[2]);
        return true;
    }

    /// <summary>ローカル transform を書く(描画への反映はネイティブ側が push する)。</summary>
    public unsafe bool SetLocalTransform(in Vector3 position, in Quaternion rotation, in Vector3 scale)
    {
        float* pos = stackalloc float[3] { position.X, position.Y, position.Z };
        float* rot = stackalloc float[4] { rotation.X, rotation.Y, rotation.Z, rotation.W };
        float* scl = stackalloc float[3] { scale.X, scale.Y, scale.Z };
        return Native.Api.SetLocalTransform(Id, pos, rot, scl) != 0;
    }

    /// <summary>ハンドルが生きたエンティティを指しうるか(0 = 無効。破棄検出は各 API の false)。</summary>
    public bool IsValid => Id != 0;

    /// <summary>エンティティを破棄する(子孫ごと。binding/スクリプトは WorldObserver が自動追従)。</summary>
    public unsafe void Destroy() => Native.Api.DestroyEntity(Id);

    /// <summary>親を付け替える(default(Entity) でルートへ)。</summary>
    public unsafe bool SetParent(Entity parent) => Native.Api.SetParent(Id, parent.Id) != 0;

    // 注: struct 内の lambda は this を掴めないため、Id はローカルへコピーしてから使う。

    /// <summary>スクリプトを取り付ける(アンカー追加→observer 経由で同期的にインスタンス生成)。失敗は null。</summary>
    public unsafe T? AddScript<T>() where T : ZScript
    {
        string typeName = typeof(T).FullName!;
        ulong id = Id;
        if (Native.WithUtf8(typeName, p => Native.Api.AddScriptComponent(id, (byte*)p)) == 0)
        {
            return null;
        }
        return ScriptHost.FindInstance(id, typeName) as T;
    }

    /// <summary>取り付け済みスクリプトを取得する(無ければ null)。</summary>
    public T? GetScript<T>() where T : ZScript
        => ScriptHost.FindInstance(Id, typeof(T).FullName!) as T;

    /// <summary>スクリプトを外す(アンカー破棄→observer 経由で OnDetach)。</summary>
    public unsafe bool RemoveScript<T>() where T : ZScript
    {
        ulong id = Id;
        return Native.WithUtf8(typeof(T).FullName!, p => Native.Api.RemoveScriptComponent(id, (byte*)p)) != 0;
    }

    /// <summary>native コンポーネントを型名で取り付ける(フィールドは既定値。例: "PointLightComponent")。</summary>
    public unsafe bool AddComponent(string componentTypeName)
    {
        ulong id = Id;
        return Native.WithUtf8(componentTypeName, p => Native.Api.AddComponentByTypeName(id, (byte*)p)) != 0;
    }

    /// <summary>native コンポーネントを持つか(型は多相一致=派生コンポーネントも真)。</summary>
    public bool HasComponent<T>() where T : struct, INativeComponent<T>
        => Native.HasComponent(Id, T.TypeId);

    /// <summary>
    /// native コンポーネントの型付きハンドルを取得する。存在チェックはしない(ハンドルは常に構築でき、
    /// コンポーネント不在時は各プロパティの get が既定値/set が false になるだけ)。
    /// 事前確認したいときは <see cref="HasComponent{T}"/>。
    /// </summary>
    public T GetComponent<T>() where T : struct, INativeComponent<T>
        => T.Create(this);

    /// <summary>native コンポーネントを取り付けて型付きハンドルを返す(既に持っていてもハンドルは有効)。</summary>
    public T AddComponent<T>() where T : struct, INativeComponent<T>
    {
        AddComponent(T.TypeName);
        return T.Create(this);
    }

    public bool Equals(Entity other) => Id == other.Id;
    public override bool Equals(object? obj) => obj is Entity other && Equals(other);
    public override int GetHashCode() => Id.GetHashCode();
    public override string ToString() => $"Entity({Id:x})";
}

/// <summary>
/// スクリプトコンポーネントの基底。エンティティにハンドル(<see cref="Entity"/>)で紐づき、
/// ライフサイクルは World イベント直結の 3 つだけ(OnAttach / OnUpdate / OnDetach)。
/// ディスパッチは managed 内の仮想呼び出し(境界横断はフレームで Update 1 回)。
/// 派生クラスの <see cref="ZnPropertyAttribute"/> を付けた public フィールド/プロパティが
/// エディタの詳細パネルに出る(strict opt-in・C++ の ZNPROPERTY 同等。schema 出力=
/// <see cref="SchemaExport"/>、値適用=ZTBS blob)。付けない public メンバは純ランタイム。
/// </summary>
public abstract class ZScript
{
    public Entity Entity { get; internal set; }

    // ライフサイクルは public virtual(別アセンブリのスクリプトが素直に public override できる。
    // protected internal は他アセンブリから override 時に修飾子を変えねばならず罠になる)。

    /// <summary>エンティティへ取り付けられた直後(プロパティ適用後)に 1 回(edit/play 問わず)。</summary>
    public virtual void OnAttach() { }

    /// <summary>play 開始時、または play 中に取り付けられた直後(OnAttach の後)。</summary>
    public virtual void OnEnable() { }

    /// <summary>毎フレーム(TickGroup::Update 位相)。**play 中のみ**。</summary>
    public virtual void OnUpdate(float deltaSeconds) { }

    /// <summary>固定ステップ(既定 1/60 秒。managed 側アキュムレータ)。**play 中のみ**、OnUpdate より先。</summary>
    public virtual void OnFixedUpdate(float fixedDeltaSeconds) { }

    /// <summary>描画発行直前(TickGroup::PreRender 位相)。**play 中のみ**、カメラ追従等の最終調整用。</summary>
    public virtual void OnLateUpdate(float deltaSeconds) { }

    /// <summary>play 停止時、または play 中の取り外し直前(OnDetach の前)。</summary>
    public virtual void OnDisable() { }

    /// <summary>取り外し/エンティティ破棄/リロード時(edit/play 問わず)。</summary>
    public virtual void OnDetach() { }

    protected static void Log(string message) => Native.LogInfo(message);
    protected static void LogWarning(string message) => Native.LogWarning(message);
    protected static void LogError(string message) => Native.LogError(message);
}
