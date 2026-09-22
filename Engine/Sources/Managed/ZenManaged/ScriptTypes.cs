using System.Collections.Generic;

namespace ZenManaged;

/// <summary>
/// アセット種別(wire 型 ID)。**C++ の Res*::kTypeId のミラー**(ResTexture/ResStaticMesh/ResMaterial)。
/// C++ 側で kTypeId を追加/変更したらここも合わせること(エディタのアセットピッカーの型制約に使われる)。
/// </summary>
public enum ResourceKind : uint
{
    ResTexture = 0x32584554u,
    ResStaticMesh = 0x4853544Du,
    ResMaterial = 0x4D41544Cu,
    ResPrefab = 0x50524642u,   // 'PRFB'。World.SpawnPrefab に渡す
    ResAnimClip = 0x4D494E41u, // 'ANIM'。Animation.Play に渡す
    ResInputMappingContext = 0x434D4E49u, // 'INMC'。Input.SetContextActive に渡す
}

/// <summary>
/// スクリプト(<see cref="Component"/> 派生)の public フィールド/プロパティを **明示的に**
/// エディタ露出 + シリアライズ対象にする(C++ の <c>ZNPROPERTY()</c> と同じ opt-in)。
/// 付いていない public メンバは純ランタイム(engine から見えない=保存もされない)。
/// 付与できるのは public のインスタンス フィールド、または public get/set プロパティ。
/// (ユーザー struct のフィールドは従来どおり全 public が対象=属性不要。)
/// 将来 specifier(Range/Category/Tooltip/Edit=false 等)をここへ足す余地を残す。
/// </summary>
[AttributeUsage(AttributeTargets.Field | AttributeTargets.Property)]
public sealed class ZnPropertyAttribute : Attribute
{
}

/// <summary>
/// 編集条件(C++ の <c>ZNPROPERTY(EditCondition = 名前)</c>、UE の meta=(EditCondition) と同じ)。
/// 同じ型の <c>[ZnProperty]</c> 付き bool メンバ名を指す。エディタはその bool が false のときこのメンバの編集子を無効にする。
/// 参照先が <see cref="InlineEditConditionToggleAttribute"/> なら、その bool は自分の行を持たず、
/// このメンバの値の左にチェックボックスとして埋め込まれる。<c>[ZnProperty]</c> と併用する(単独では露出されない)。
/// </summary>
[AttributeUsage(AttributeTargets.Field | AttributeTargets.Property)]
public sealed class EditConditionAttribute : Attribute
{
    public EditConditionAttribute(string conditionMember)
    {
        ConditionMember = conditionMember;
    }

    /// <summary>条件となる bool メンバの名前(同じ型の <c>[ZnProperty]</c> 付き bool)。</summary>
    public string ConditionMember { get; }
}

/// <summary>
/// この bool は自分の行を持たず、これを <see cref="EditConditionAttribute"/> で指す値の行の左にチェックボックスとして
/// 埋め込まれる(C++ の <c>ZNPROPERTY(InlineEditConditionToggle)</c>、UE の InlineEditConditionToggle)。bool 以外には付けない。
/// </summary>
[AttributeUsage(AttributeTargets.Field | AttributeTargets.Property)]
public sealed class InlineEditConditionToggleAttribute : Attribute
{
}

/// <summary>
/// アセットへの参照(Guid ハンドル・**型なし低レベル版**)。オーサリングのフィールドは型付きの
/// <see cref="ResourceId{T}"/> を使う(ピッカー型制約が型で決まる)。この型なし版は Native / ネイティブ
/// コンポーネント(生成コード)/ <see cref="ZLoadRequest"/> 等の低レベル経路で使う。
/// </summary>
public readonly struct ResourceRef : IEquatable<ResourceRef>
{
    public ulong Low { get; init; }
    public ulong High { get; init; }

    public bool IsValid => Low != 0 || High != 0;

    /// <summary>現在のロード状態(C++ ResourceState のミラー。エンジン未接続時は Unknown)。</summary>
    public unsafe ResourceState GetState()
        => Native.Api.GetResourceState == null ? ResourceState.Unknown : (ResourceState)Native.Api.GetResourceState(Low, High);

    /// <summary>
    /// 非同期ロードを依頼し、監視ハンドルを返す(冪等=既にロード済み/依頼済みなら即完了に近い)。
    /// 完了 = Hard 閉包込みの Ready(「使える」の意味論)。キャンセルは無い(プリロードの形)。
    /// </summary>
    public unsafe ZLoadRequest LoadAsync()
    {
        if (Native.Api.LoadAsset != null && IsValid)
        {
            Native.Api.LoadAsset(Low, High);
        }
        return ZLoadRequest.Track(this);
    }

    public bool Equals(ResourceRef other) => Low == other.Low && High == other.High;
    public override bool Equals(object? obj) => obj is ResourceRef other && Equals(other);
    public override int GetHashCode() => HashCode.Combine(Low, High);
    public override string ToString() => $"ResourceRef({High:x16}{Low:x16})";
}

/// <summary>
/// アセット種別マーカー(型パラメータ専用)。<see cref="ResourceId{T}"/> の T に使い、エディタのピッカー
/// 型制約(<see cref="ResourceKind"/>)を型レベルで運ぶ。<c>static abstract</c> は <c>INativeComponent&lt;T&gt;</c>
/// と同じ手法。実装マーカーの名前は <see cref="ResourceKind"/> のメンバと一致させること(生成器がその名前で
/// ResourceKind を引く。reflection 版は <see cref="Kind"/> を直接読む)。
/// </summary>
public interface IResourceType
{
    static abstract ResourceKind Kind { get; }
}

public readonly struct ResPrefab : IResourceType { public static ResourceKind Kind => ResourceKind.ResPrefab; }
public readonly struct ResTexture : IResourceType { public static ResourceKind Kind => ResourceKind.ResTexture; }
public readonly struct ResStaticMesh : IResourceType { public static ResourceKind Kind => ResourceKind.ResStaticMesh; }
public readonly struct ResInputMappingContext : IResourceType { public static ResourceKind Kind => ResourceKind.ResInputMappingContext; }
public readonly struct ResMaterial : IResourceType { public static ResourceKind Kind => ResourceKind.ResMaterial; }
public readonly struct ResAnimClip : IResourceType { public static ResourceKind Kind => ResourceKind.ResAnimClip; }

/// <summary>
/// 型付き **soft** アセット参照。owner の依存閉包に**入らず**、<see cref="LoadAsync"/> で明示ロードする
/// (ストリーミング可)。C++ の <c>TResourceId&lt;T&gt;</c> に対応する。オーサリングのフィールドは
/// 当面これ(<c>[ZnProperty] public ResourceId&lt;ResPrefab&gt; Boss;</c>)= ピッカー型が型パラメータで決まり、
/// <see cref="World.SpawnPrefab"/> 等が型で守れる。wire(ZTBS の {low,high})は型なし版と同一。
///
/// hard / soft が決めるのは**自動ロードするかどうかだけ**で、どちらもピンする(設計。真実 =
/// Docs/Design/AssetSystemV2_RuntimeAPI.md §1)。hard 側は無印の <c>ResPrefab</c> をフィールド型にする
/// 形で将来追加する — optional なのは soft だけなので、印を付けるのも soft だけでよい。
/// 本型は値をコピーしても何もピンしない。ピンを持つのは <c>[ZnProperty]</c> フィールドのスロット
/// (実体は native 側)で、取得も解放もエンジンが行う。
/// </summary>
public readonly struct ResourceId<T> : IEquatable<ResourceId<T>> where T : IResourceType
{
    public ulong Low { get; init; }
    public ulong High { get; init; }

    public ResourceId(ulong low, ulong high)
    {
        Low = low;
        High = high;
    }

    public bool IsValid => Low != 0 || High != 0;

    /// <summary>型を落とした低レベルハンドル(Native / <see cref="LoadAsync"/> が使う)。</summary>
    public ResourceRef Untyped => new() { Low = Low, High = High };

    public ResourceState GetState() => Untyped.GetState();
    public ZLoadRequest LoadAsync() => Untyped.LoadAsync();

    public bool Equals(ResourceId<T> other) => Low == other.Low && High == other.High;
    public override bool Equals(object? obj) => obj is ResourceId<T> other && Equals(other);
    public override int GetHashCode() => HashCode.Combine(Low, High);
    public override string ToString() => $"ResourceId<{typeof(T).Name}>({High:x16}{Low:x16})";
}

/// <summary>アセット行の状態(C++ zen::ResourceState と値一致)。</summary>
public enum ResourceState
{
    Unknown = 0,
    Queued = 1,
    Loading = 2,
    PayloadReady = 3,        // 自分の decode は完了(依存はまだ)
    Ready = 4,               // ReadyWithHardDeps(Hard 閉包込みで使える)
    FailedSelf = 5,
    FailedDependency = 6,
}

/// <summary>
/// <see cref="ResourceRef.LoadAsync"/> の監視ハンドル(C++ ResourceLoadRequest の薄いミラー)。
/// 状態は毎フレーム(Update 冒頭)にポーリングされ、終端で <see cref="OnCompleted"/> が
/// ゲームスレッド上で 1 回発火する。ハンドル破棄はロードを止めない。
/// </summary>
public sealed class ZLoadRequest
{
    private static readonly List<ZLoadRequest> Pending = new();

    private readonly ResourceRef _asset;
    private Action? _callback;

    private ZLoadRequest(ResourceRef asset) => _asset = asset;

    public ResourceRef Asset => _asset;
    public ResourceState State => _asset.GetState();
    public bool IsComplete => State is ResourceState.Ready or ResourceState.FailedSelf or ResourceState.FailedDependency;
    public bool HasFailures => State is ResourceState.FailedSelf or ResourceState.FailedDependency;

    /// <summary>
    /// await 対応(`await assetRef.LoadAsync();`)。ZnTask の WaitUntil として登録されるため、
    /// 発行元スクリプトの寿命キャンセル・play 中のみ再開・ゲームスレッド再開の契約をそのまま受ける。
    /// 完了はロード成功/失敗の終端(失敗も再開する — 成否は <see cref="HasFailures"/> で判定)。
    /// </summary>
    public WaitUntilAwaitable.Awaiter GetAwaiter()
    {
        ZLoadRequest request = this;
        return ZnTask.WaitUntil(() => request.IsComplete).GetAwaiter();
    }

    /// <summary>完了時に 1 回呼ばれる(ゲームスレッド)。既に完了していれば即時呼ぶ。設定は 1 つ(上書き)。</summary>
    public void OnCompleted(Action callback)
    {
        if (IsComplete)
        {
            callback();
            return;
        }
        _callback = callback;
    }

    internal static ZLoadRequest Track(ResourceRef asset)
    {
        var request = new ZLoadRequest(asset);
        if (!request.IsComplete)
        {
            Pending.Add(request);
        }
        return request;
    }

    /// <summary>毎フレームのポーリング(ScriptHost.Update 冒頭が呼ぶ)。終端に達したものを発火して外す。</summary>
    internal static void PumpPending()
    {
        for (int i = Pending.Count - 1; i >= 0; --i)
        {
            ZLoadRequest request = Pending[i];
            if (!request.IsComplete)
            {
                continue;
            }
            Pending.RemoveAt(i);
            Action? callback = request._callback;
            request._callback = null;
            callback?.Invoke();
        }
    }
}

/// <summary>
/// 色(linear RGBA)。エディタでは C++ の LinearColor(_r/_g/_b/_a)として出る。
/// (System.Numerics.Vector4 は「ベクトル」と曖昧になるため色は専用型にする。)
/// </summary>
public struct Color
{
    public float R, G, B, A;

    public Color(float r, float g, float b, float a = 1.0f)
    {
        R = r; G = g; B = b; A = a;
    }

    public static readonly Color White = new(1.0f, 1.0f, 1.0f);
}
