using System.Numerics;

namespace ZenManaged;

/// <summary>
/// ネイティブ World のエンティティを指す**ハンドル**(versioned な EntityHandle の u64 生値)。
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

    /// <summary>
    /// 永続の可視フラグ(保存・cook に乗る値。Cutscene の VisibilityTrack もこれを書く)。非表示でも
    /// 物理・Tick は動く(描画だけ止まる)。階層合成(親が隠れていれば子も)は <see cref="IsVisibleInHierarchy"/>。
    /// 無効ハンドルは get=true / set=無視。
    /// </summary>
    public unsafe bool Visible
    {
        get
        {
            int visible = 1;
            int inHierarchy = 1;
            Native.Api.GetEntityVisibility(Id, &visible, &inHierarchy);
            return visible != 0;
        }
        set => Native.Api.SetEntityVisible(Id, value ? 1 : 0);
    }

    /// <summary>階層合成済みの可視性(自分と全祖先の Visible の AND。エディタの一時非表示も含む)。</summary>
    public unsafe bool IsVisibleInHierarchy
    {
        get
        {
            int visible = 1;
            int inHierarchy = 1;
            Native.Api.GetEntityVisibility(Id, &visible, &inHierarchy);
            return inHierarchy != 0;
        }
    }

    // 注: struct 内の lambda は this を掴めないため、Id はローカルへコピーしてから使う。

    /// <summary>managed コンポーネントを取り付ける(アンカー追加→observer 経由で同期的にインスタンス生成)。失敗は null。</summary>
    public unsafe T? AddScript<T>() where T : Component
    {
        string typeName = typeof(T).FullName!;
        ulong id = Id;
        if (Native.WithUtf8(typeName, p => Native.Api.AddScriptComponent(id, (byte*)p)) == 0)
        {
            return null;
        }
        return ScriptHost.FindInstance(id, typeName) as T;
    }

    /// <summary>取り付け済み managed コンポーネントを取得する(無ければ null)。</summary>
    public T? GetScript<T>() where T : Component
        => ScriptHost.FindInstance(Id, typeof(T).FullName!) as T;

    /// <summary>managed コンポーネントを外す(アンカー破棄→observer 経由で OnRemovedFromWorld)。</summary>
    public unsafe bool RemoveScript<T>() where T : Component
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

    // ===== 統一コンポーネント API =====
    // native(C++ 実装・生成ラッパー)も managed(C# スクリプト)も同じ Component として扱う。
    // backend の分岐は NativeComponentRegistry への登録有無で行い、公開型には漏らさない。

    /// <summary>コンポーネントを持つか(native は多相一致=派生も真。managed は取り付け済みインスタンスの有無)。</summary>
    public bool HasComponent<T>() where T : Component
        => NativeComponentRegistry.TryGet(typeof(T), out NativeComponentRegistry.Entry entry)
            ? Native.HasComponent(Id, entry.TypeId)
            : ScriptHost.FindInstance(Id, typeof(T).FullName!) is T;

    /// <summary>
    /// コンポーネントを取得する(不在は null)。native は多相一致(基底型で派生コンポーネントにも届く)。
    /// native のラッパーは呼ぶたび新しいインスタンスを返す(同一性は <see cref="Component.Handle"/> の値等価)。
    /// </summary>
    public T? GetComponent<T>() where T : Component
    {
        if (NativeComponentRegistry.TryGet(typeof(T), out NativeComponentRegistry.Entry entry))
        {
            return Native.HasComponent(Id, entry.TypeId) ? (T)entry.Factory(this) : null;
        }
        return ScriptHost.FindInstance(Id, typeof(T).FullName!) as T;
    }

    /// <summary>コンポーネントを取り付けて返す(失敗は null。native は reflection 経由・managed はスクリプトアンカー経由)。</summary>
    public T? AddComponent<T>() where T : Component
    {
        if (NativeComponentRegistry.TryGet(typeof(T), out NativeComponentRegistry.Entry entry))
        {
            return AddComponent(entry.TypeName) ? (T)entry.Factory(this) : null;
        }
        return AddScript<T>();
    }

    /// <summary>
    /// このエンティティの全コンポーネント(native + managed スクリプト)。native はラッパーを都度生成する
    /// (毎フレーム呼ぶものではない——結果は必要ならフィールドへキャッシュ)。
    /// </summary>
    public Component[] GetComponents()
    {
        Span<uint> typeIds = stackalloc uint[64];
        int count = Native.GetComponentTypeIds(Id, typeIds);
        int written = count < typeIds.Length ? count : typeIds.Length;
        List<Component> result = new(count);
        for (int i = 0; i < written; ++i)
        {
            // 生成ラッパーが無い型(ScriptComponent アンカー等)は native 列挙からは出さない
            // (スクリプト実体は下の ScriptHost 側から入る)。
            if (NativeComponentRegistry.TryGetByTypeId(typeIds[i], out NativeComponentRegistry.Entry entry))
            {
                result.Add(entry.Factory(this));
            }
        }
        ScriptHost.CollectInstances(Id, result);
        return result.ToArray();
    }

    public bool Equals(Entity other) => Id == other.Id;
    public override bool Equals(object? obj) => obj is Entity other && Equals(other);
    public override int GetHashCode() => Id.GetHashCode();
    public override string ToString() => $"Entity({Id:x})";
}

/// <summary>
/// managed コンポーネントの基底。エンティティにハンドル(<see cref="Entity"/>)で紐づく。
/// 登録は <see cref="ComponentAttribute"/> の明示 opt-in(<c>[Component] class Door : Component</c>)。
/// ライフサイクルは低頻度なので仮想呼び出し、毎フレーム処理だけ <see cref="UpdateAttribute"/> を付けた
/// メソッドの Scheduler 登録(descriptor 経由・Update を持たない型はディスパッチコスト完全ゼロ)。
/// ディスパッチは managed 内で完結する(境界横断はフレームで Update 1 回)。
/// 派生クラスの <see cref="ZnPropertyAttribute"/> を付けた public フィールド/プロパティが
/// エディタの詳細パネルに出る(strict opt-in・C++ の ZNPROPERTY 同等。schema 出力=
/// <see cref="SchemaExport"/>、値適用=ZTBS blob)。付けない public メンバは純ランタイム。
/// </summary>
public abstract class Component
{
    public Entity Entity { get; internal set; }

    // native 生成ラッパー(NativeComponents.g.cs)だけが設定する実型 TypeId(0 = managed スクリプト)。
    // 同一アセンブリ内の生成コード専用——外部からは backend は見えない(統一 Component 契約)。
    internal uint NativeTypeId { get; private protected set; }

    internal bool IsNativeBacked => NativeTypeId != 0;

    // managed スクリプトの取り外し検出(ScriptHost が detach 時に立てる)。native ラッパーは使わない。
    internal bool Detached { get; set; }

    /// <summary>
    /// このコンポーネント個体を指す実行時ハンドル(エンティティ + 型 ID)。**保存してはならない**。
    /// native ラッパーの同一性はこの値等価(参照ではない——GetComponent は都度新インスタンスを返す)。
    /// </summary>
    public ComponentHandle Handle => new(Entity, IsNativeBacked ? NativeTypeId : ManagedTypeId());

    /// <summary>今もエンティティに付いているか(native は多相一致の存在確認・managed は detach 検出)。</summary>
    public bool IsValid => IsNativeBacked
        ? Native.HasComponent(Entity.Id, NativeTypeId)
        : !Detached && Entity.IsValid;

    // managed の型 ID = 型名(FullName)の FNV-1a32。native の TypeInfo::GetTypeId と同じハッシュ規則。
    private uint _managedTypeId;

    private uint ManagedTypeId()
    {
        if (_managedTypeId == 0)
        {
            uint hash = 2166136261u;
            foreach (byte b in System.Text.Encoding.UTF8.GetBytes(GetType().FullName!))
            {
                hash = (hash ^ b) * 16777619u;
            }
            _managedTypeId = hash;
        }
        return _managedTypeId;
    }

    /// <summary>
    /// 同一性: native ラッパーは <see cref="Id"/> の値等価(使い捨てハンドルのため参照比較は意味を持たない)。
    /// managed スクリプトは参照等価(インスタンスは ScriptHost が 1 個を保持)。
    /// </summary>
    public override bool Equals(object? obj)
    {
        if (ReferenceEquals(this, obj))
        {
            return true;
        }
        return IsNativeBacked && obj is Component other && other.IsNativeBacked && Handle == other.Handle;
    }

    public override int GetHashCode()
        => IsNativeBacked ? Handle.GetHashCode() : System.Runtime.CompilerServices.RuntimeHelpers.GetHashCode(this);

    // ライフサイクルは public virtual(別アセンブリのスクリプトが素直に public override できる。
    // protected internal は他アセンブリから override 時に修飾子を変えねばならず罠になる)。

    /// <summary>エンティティへ取り付けられた直後(プロパティ適用後)に 1 回(edit/play 問わず)。</summary>
    public virtual void OnAddedToWorld() { }

    /// <summary>play 開始時、または play 中に取り付けられた直後(OnAddedToWorld の後)。</summary>
    public virtual void OnEnable() { }

    /// <summary>play 停止時、または play 中の取り外し直前(OnRemovedFromWorld の前)。</summary>
    public virtual void OnDisable() { }

    /// <summary>取り外し/エンティティ破棄/リロード時(edit/play 問わず)。</summary>
    public virtual void OnRemovedFromWorld() { }

    /// <summary>
    /// play スコープの async ライフサイクル(逐次ロジックの第一級入口)。play 開始
    /// (または play 中の取り付け)で 1 回起動され、時間軸のロジックをコードの上下として書ける:
    /// <code>
    /// public override async ZnTask OnSimulate(ComponentLifetime life)
    /// {
    ///     while (life.IsActive)
    ///     {
    ///         await ZnTask.Delay(1.0f);
    ///         Fire();
    ///     }
    /// }
    /// </code>
    /// play 停止/取り外し/エンティティ破棄で待機中の継続はキャンセルされ**再開されない**
    /// (「破棄後 await」のフットガンを構造的に封じる)。確実な後始末は <see cref="OnDisable"/> で行う。
    /// override しない型は起動コストもディスパッチコストもゼロ。毎フレーム処理は従来どおり [Update]。
    /// </summary>
    public virtual ZnTask OnSimulate(ComponentLifetime lifetime) => ZnTask.Completed;

    protected static void Log(string message) => Native.LogInfo(message);
    protected static void LogWarning(string message) => Native.LogWarning(message);
    protected static void LogError(string message) => Native.LogError(message);
}

/// <summary>
/// <see cref="Component.OnSimulate"/> に渡される play スコープの寿命トークン。
/// ループ条件(<c>while (life.IsActive)</c>)で「この play セッションがまだ生きていて、
/// 自分がまだ world に付いているか」を読む。キャンセルの実体は ZnTask スケジューラ
/// (play 停止=全キャンセル / detach=owner キャンセル)で、これは観測用の窓。
/// </summary>
public readonly struct ComponentLifetime
{
    private readonly Component? _component;
    private readonly int _session;

    internal ComponentLifetime(Component component, int session)
    {
        _component = component;
        _session = session;
    }

    /// <summary>この play セッションが実行中で、コンポーネントがまだ world に付いているか。</summary>
    public bool IsActive =>
        _component != null && !_component.Detached && ScriptHost.IsPlaySessionActive(_session);
}
