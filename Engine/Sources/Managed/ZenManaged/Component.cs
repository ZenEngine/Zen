using System.Numerics;

namespace ZenManaged;

/// <summary>
/// ネイティブ World のエンティティを指す**ハンドル**(versioned な EntityHandle の u64 生値)。
/// 寿命は常に C++ 側が持つ(fake null なし)。破棄済みハンドルへの Transform の読み書きは false を返す。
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

    /// <summary>
    /// 親チェーンを合成した**ワールド**の位置・回転を読む(エンティティ消滅は false)。物理(剛体・キャラクター)で動くエンティティでは
    /// 固定ステップの間を補間した「画面に出ている位置」(最大 1 歩遅れ。Docs/Design/PhysicsDisplayInterpolation.md)。
    /// 物理の判定に使う位置は <see cref="CharacterControllerComponent.TryGetState"/> / <see cref="RigidBodyComponent.TryGetPose"/>(固定ステップの結果)から取る。
    /// </summary>
    public unsafe bool GetWorldTransform(out Vector3 position, out Quaternion rotation)
    {
        float* pos = stackalloc float[3];
        float* rot = stackalloc float[4];
        if (Native.Api.EntityGetWorldTransform == null || Native.Api.EntityGetWorldTransform(Id, pos, rot) == 0)
        {
            position = default; rotation = Quaternion.Identity;
            return false;
        }
        position = new Vector3(pos[0], pos[1], pos[2]);
        rotation = new Quaternion(rot[0], rot[1], rot[2], rot[3]);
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

    /// <summary>ハンドルが空でないか(0 = 無効)。破棄されたかどうかは <see cref="IsAlive"/>。</summary>
    public bool IsValid => Id != 0;

    /// <summary>今も World に居るか(破棄済み・無効なら false)。消えているかもしれない相手へ操作する前に確かめる口。</summary>
    public unsafe bool IsAlive
    {
        get
        {
            Native.Require(Native.Api.EntityGetParent != null, "EntityGetParent");
            ulong parent = 0;
            return Id != 0 && Native.Api.EntityGetParent(Id, &parent) != 0; // 戻り 1 = Entity が有効(v45)
        }
    }

    /// <summary>エンティティを破棄する(子孫ごと。binding/スクリプトは WorldObserver が自動追従)。</summary>
    public unsafe void Destroy() => Native.Api.DestroyEntity(Id);

    /// <summary>親を付け替える(default(Entity) でルートへ)。</summary>
    public unsafe bool SetParent(Entity parent) => Native.Api.SetParent(Id, parent.Id) != 0;

    /// <summary>親の Entity(ルート・消滅は無効 = default)。</summary>
    public unsafe Entity Parent
    {
        get
        {
            ulong parent = 0;
            return Native.Api.EntityGetParent != null && Native.Api.EntityGetParent(Id, &parent) != 0 ? new Entity(parent) : default;
        }
    }

    /// <summary>
    /// 永続の可視フラグ(保存・cook に乗る値。Cutscene の VisibilityTrack もこれを書く)。非表示でも
    /// 物理・Tick は動く(描画だけ止まる)。階層合成(親が隠れていれば子も)は <see cref="IsVisibleInHierarchy"/>。
    /// 無効・破棄済みの Entity は例外(GameplayScriptingModel.md §7.3)。
    /// </summary>
    public unsafe bool Visible
    {
        get => ReadVisibility(nameof(Visible)).Visible;
        set
        {
            Native.Require(Native.Api.SetEntityVisible != null, "SetEntityVisible");
            if (Native.Api.SetEntityVisible(Id, value ? 1 : 0) == 0)
            {
                throw Gone(nameof(Visible));
            }
        }
    }

    /// <summary>階層合成済みの可視性(自分と全祖先の Visible の AND。エディタの一時非表示も含む)。無効・破棄済みの Entity は例外。</summary>
    public bool IsVisibleInHierarchy => ReadVisibility(nameof(IsVisibleInHierarchy)).InHierarchy;

    private unsafe (bool Visible, bool InHierarchy) ReadVisibility(string operation)
    {
        Native.Require(Native.Api.GetEntityVisibility != null, "GetEntityVisibility");
        int visible = 1;
        int inHierarchy = 1;
        if (Native.Api.GetEntityVisibility(Id, &visible, &inHierarchy) == 0)
        {
            throw Gone(operation);
        }
        return (visible != 0, inHierarchy != 0);
    }

    private InvalidOperationException Gone(string operation) =>
        new($"Entity.{operation}: {this} は無効か破棄済み。");

    // 注: struct 内の lambda は this を掴めないため、Id はローカルへコピーしてから使う。

    /// <summary>native コンポーネントを型名で取り付ける(戻り = serial。0 = 失敗)。エンジン内部用(公開の口は AddComponent&lt;T&gt;)。</summary>
    internal unsafe ulong AddComponentSerial(string componentTypeName)
    {
        Native.Require(Native.Api.AddComponentByTypeName != null, "AddComponentByTypeName");
        ulong id = Id;
        return Native.WithUtf8(componentTypeName, p => Native.Api.AddComponentByTypeName(id, (byte*)p));
    }

    // ===== 統一コンポーネント API =====
    // native(C++ 実装・生成ラッパー)も managed(C# スクリプト)も同じ Component として扱う。
    // backend の分岐は NativeComponentRegistry への登録有無で行い、公開型には漏らさない。
    // 個体は serial で指す(型ではない): 同じ Entity に同じ型が複数あっても、ラッパー / インスタンスは個体ごとに別。

    /// <summary>コンポーネントを持つか(native は多相一致=派生も真。managed は取り付け済みインスタンスの有無)。</summary>
    public bool HasComponent<T>() where T : Component
        => NativeComponentRegistry.TryGet(typeof(T), out NativeComponentRegistry.Entry entry)
            ? Native.HasComponent(Id, entry.TypeId)
            : ScriptHost.FindInstance(Id, typeof(T).FullName!) is T;

    /// <summary>
    /// コンポーネントを取得する(**その型の最初の 1 個**。不在は null)。native は多相一致(基底型で派生コンポーネントにも届く)。
    /// 同じ型が複数あるときに全部欲しければ <see cref="EnumerateComponents"/> を型で絞る。
    /// native のラッパーは呼ぶたび新しいインスタンスを返す(同一性は <see cref="Component.Handle"/> の値等価)。
    /// </summary>
    public T? GetComponent<T>() where T : Component
    {
        if (NativeComponentRegistry.TryGet(typeof(T), out NativeComponentRegistry.Entry entry))
        {
            ulong serial = Native.FindComponent(Id, entry.TypeId);
            return serial != 0 ? (T)Wrap(entry, serial) : null;
        }
        return ScriptHost.FindInstance(Id, typeof(T).FullName!) as T;
    }

    /// <summary>
    /// **個体を指定して**コンポーネントを取得する(オブジェクト参照の解決用)。その個体がもう付いていない / T として読めない
    /// (型が合わない)なら null。native は個体の実型のラッパーを作ってから T へ合わせる(基底型の T でも派生の個体に届く)。
    /// </summary>
    public T? GetComponent<T>(ulong serial) where T : Component
    {
        if (serial == 0)
        {
            return null;
        }
        if (ScriptHost.FindInstance(Id, serial) is { } script)
        {
            return script as T;
        }
        uint typeId = Native.GetComponentTypeId(Id, serial);
        return typeId != 0 && NativeComponentRegistry.TryGetByTypeId(typeId, out NativeComponentRegistry.Entry entry)
            ? Wrap(entry, serial) as T
            : null;
    }

    /// <summary>
    /// コンポーネントを取り付けて返す(native は reflection 経由・managed はスクリプトアンカー経由で同期的にインスタンスを作る)。
    /// 同じ型が既に付いていても**新しい個体**として足す(同じ Entity に同型を複数持てる。DisallowMultiple の型は既存の個体を返す)。
    /// 付けられない(Entity が無効・破棄済み、managed の型が [Component] で登録されていない)のは例外。
    /// </summary>
    public unsafe T AddComponent<T>() where T : Component
    {
        if (NativeComponentRegistry.TryGet(typeof(T), out NativeComponentRegistry.Entry entry))
        {
            ulong serial = AddComponentSerial(entry.TypeName);
            return serial != 0 ? (T)Wrap(entry, serial) : throw CannotAdd(typeof(T));
        }
        Native.Require(Native.Api.AddScriptComponent != null, "AddScriptComponent");
        string typeName = typeof(T).FullName!;
        ulong id = Id;
        ulong scriptSerial = Native.WithUtf8(typeName, p => Native.Api.AddScriptComponent(id, (byte*)p));
        return scriptSerial != 0 && ScriptHost.FindInstance(id, scriptSerial) is T added ? added : throw CannotAdd(typeof(T));
    }

    private InvalidOperationException CannotAdd(Type type) =>
        new($"Entity.AddComponent<{type.Name}>: {this} に付けられない(Entity が無効・破棄済み、または managed の型が [Component] で登録されていない)。");

    /// <summary>その個体を外す(native も managed スクリプトも。遅延破棄)。このエンティティに付いていなければ false。</summary>
    public unsafe bool RemoveComponent(Component component)
        => component != null && component.Entity.Id == Id && component.Serial != 0
            && Native.Api.RemoveComponent(Id, component.Serial) != 0;

    /// <summary>
    /// このエンティティの全コンポーネント(native + managed スクリプト)を 1 個ずつ返す(取り付け順。同型が複数あれば個体ごと)。
    /// 型で絞るのは呼び手(<c>OfType&lt;T&gt;()</c> など。1 個だけなら <see cref="GetComponent{T}()"/>)。
    /// 始めた時点の一覧を回す(途中の取り付け・取り外しは反映しない)。native はラッパーを都度生成する(毎フレーム呼ぶものではない)。
    /// </summary>
    public IEnumerable<Component> EnumerateComponents() => CollectComponents();

    private List<Component> CollectComponents()
    {
        Span<uint> typeIds = stackalloc uint[64];
        Span<ulong> serials = stackalloc ulong[64];
        int count = Native.GetComponentTypeIds(Id, typeIds, serials); // 戻り = 全部で何個あるか
        if (count > typeIds.Length)
        {
            // 入りきらなかった = 全部入る大きさで取り直す(黙って切り捨てない。GameplayScriptingModel.md §7.3)。
            typeIds = new uint[count];
            serials = new ulong[count];
            count = Math.Min(Native.GetComponentTypeIds(Id, typeIds, serials), typeIds.Length);
        }
        List<Component> result = new(count);
        for (int i = 0; i < count; ++i)
        {
            // 生成ラッパーが無い型(ScriptComponent アンカー等)は native 列挙からは出さない
            // (スクリプト実体は下の ScriptHost 側から入る)。
            if (NativeComponentRegistry.TryGetByTypeId(typeIds[i], out NativeComponentRegistry.Entry entry))
            {
                result.Add(Wrap(entry, serials[i]));
            }
        }
        ScriptHost.CollectInstances(Id, result);
        return result;
    }

    private Component Wrap(NativeComponentRegistry.Entry entry, ulong serial)
    {
        Component wrapper = entry.Factory(this);
        wrapper.Serial = serial;
        return wrapper;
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
    /// 個体の serial(native = C++ の ComponentHandle::serial / managed スクリプト = アンカーの serial)。
    /// 0 = 個体を特定していない(アンカーを持たない経路で作られたスクリプト。native では「その型の最初の 1 個」として振る舞う)。
    /// </summary>
    internal ulong Serial { get; set; }

    /// <summary>
    /// このコンポーネント個体を指す実行時ハンドル(エンティティ + 個体の serial)。**保存してはならない**。
    /// native ラッパーの同一性はこの値等価(参照ではない——GetComponent は都度新インスタンスを返す)。
    /// </summary>
    public ComponentHandle Handle => new(Entity, Serial);

    /// <summary>
    /// 今もエンティティに付いているか(native は多相一致の存在確認・managed は detach 検出)。
    /// 参照が null かもしれない場面(参照プロパティ / GetComponent の結果)では <see cref="ComponentExtensions.IsAlive"/> を使う
    /// (null と消えた相手を 1 回で確かめる)。
    /// </summary>
    public bool IsValid => IsNativeBacked
        ? (Serial != 0 ? Native.GetComponentTypeId(Entity.Id, Serial) != 0 : Native.HasComponent(Entity.Id, NativeTypeId))
        : !Detached && Entity.IsValid;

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
        // serial を持たないラッパー(個体未特定)は値等価にしない(別の個体かもしれない)。
        return IsNativeBacked && Serial != 0 && obj is Component other && other.IsNativeBacked && Handle == other.Handle;
    }

    public override int GetHashCode()
        => IsNativeBacked && Serial != 0 ? Handle.GetHashCode() : System.Runtime.CompilerServices.RuntimeHelpers.GetHashCode(this);

    // ライフサイクルは public virtual(別アセンブリのスクリプトが素直に public override できる。
    // protected internal は他アセンブリから override 時に修飾子を変えねばならず罠になる)。

    // 順序(GameplayScriptingModel.md §6): OnAddedToWorld → OnBeginSimulation → OnSimulate → OnEndSimulation → OnRemovingFromWorld。
    // シミュレーション(Begin / Simulate / End)は Play でゲームの準備ができてから(GameSession の準備完了 = GameRules がある)。

    /// <summary>エンティティへ取り付けられた直後(プロパティ適用後)に 1 回(edit/play 問わず)。</summary>
    public virtual void OnAddedToWorld() { }

    /// <summary>
    /// シミュレーションの始まり(同期)。Play でゲームの準備ができたとき(GameSession の準備完了。GameRules がある)、または
    /// その後に取り付けられた直後に 1 回。すぐ終わる準備(出来事の購読・参照の取得)をここに書く。
    /// 同じ時機に始まる個体(Play の開始・同じ attach バッチ)は、全員の OnBeginSimulation が終わってから各自の
    /// <see cref="OnSimulate"/> が始まる(待てる処理が動き出す時点で、全員の購読が済んでいる)。
    /// </summary>
    public virtual void OnBeginSimulation() { }

    /// <summary>
    /// シミュレーションの本体(待てる。逐次ロジックの第一級入口)。<see cref="OnBeginSimulation"/> の直後に 1 回起動され、
    /// 時間軸のロジックをコードの上下として書ける:
    /// <code>
    /// public override async ZnTask OnSimulate(CancellationToken cancellationToken)
    /// {
    ///     while (!cancellationToken.IsCancellationRequested)
    ///     {
    ///         await ZnTask.Delay(1.0f, cancellationToken);
    ///         Fire();
    ///     }
    /// }
    /// </code>
    /// 引数はこのコンポーネントの ZnTask スコープ(Docs/Design/ZnTask.md §2 の ComponentScope)の Token。シミュレーションの終わり
    /// (play 停止/取り外し/エンティティ破棄)では <see cref="OnEndSimulation"/> の**前に**スコープが Cancel され、待機中の await には
    /// OperationCanceledException が入って本体は終わる(「破棄後 await」のフットガンを構造的に封じる)。本体の ZnTask は起動時の
    /// スコープに属するので、トークンを渡し忘れても止まる。戻り値は呼び出し側が待たない(寿命はスコープが持つ)。
    /// 確実な後始末は <see cref="OnEndSimulation"/> で行う(ここの末尾が実行される保証は無い)。
    /// override しない型は起動コストもディスパッチコストもゼロ。毎フレーム処理は従来どおり [Update]。
    /// </summary>
    public virtual ZnTask OnSimulate(CancellationToken cancellationToken) => ZnTask.Completed;

    /// <summary>
    /// シミュレーションの終わり(同期)。play 停止、または play 中の取り外し・エンティティ破棄で、<see cref="OnSimulate"/>
    /// を取り消した後に呼ばれる。<see cref="OnBeginSimulation"/> が呼ばれた個体にだけ呼ばれる(始まりと必ず対)。
    /// 確実な後始末(購読の解除など)はここ。
    /// </summary>
    public virtual void OnEndSimulation() { }

    /// <summary>取り外される直前(エンティティ破棄・リロードも。edit/play 問わず。シミュレーション中なら <see cref="OnEndSimulation"/> の後)。</summary>
    public virtual void OnRemovingFromWorld() { }

    /// <summary>
    /// 重なりの始まり(Docs/Design/OverlapEvents.md)。受け手(<see cref="ColliderComponent.NotifyOverlaps"/> の Collider)の Entity のコンポーネントと、
    /// 相手の Entity のコンポーネントの両方に届く。届くのは**次の固定ステップの最初**(スクリプトの FixedStep の前)で、物理の更新の途中では呼ばれない =
    /// ここで相手を消す・動かすは安全(効くのは次のステップ)。相手のハンドルは失効していることがある(先に消えた相手の Begin も届く)。
    /// override しない型はディスパッチコストゼロ。
    /// </summary>
    public virtual void OnOverlapBegin(in OverlapEvent e) { }

    /// <summary>重なりの終わり(理由は <see cref="OverlapEvent.EndReason"/>)。届いた Begin には必ず End が続く(play の停止を除く)。</summary>
    public virtual void OnOverlapEnd(in OverlapEvent e) { }

}
