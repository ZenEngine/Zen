using System.Collections.Generic;

namespace ZenManaged;

/// <summary>
/// アセット種別(wire 型 ID)。**C++ の Res*::kTypeId のミラー**(ResTexture/ResStaticMesh/ResMaterial)。
/// C++ 側で kTypeId を追加/変更したらここも合わせること(エディタのアセットピッカーの型制約に使われる)。
/// </summary>
public enum ResourceKind : uint
{
    Texture = 0x32584554u,    // ResTexture::kTypeId
    StaticMesh = 0x4853544Du, // ResStaticMesh::kTypeId
    Material = 0x4D41544Cu,   // ResMaterial::kTypeId
    Prefab = 0x50524642u,     // ResPrefab::kTypeId('PRFB'。ZWorld.SpawnPrefab に渡す)
    AnimClip = 0x4D494E41u,   // ResAnimClip::kTypeId('ANIM'。Animation.Play に渡す)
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
/// アセットへの参照(Guid ハンドル・**型なし低レベル版**)。オーサリングのフィールドは型付きの
/// <see cref="SoftResourceRef{T}"/> を使う(ピッカー型制約が型で決まる)。この型なし版は Native / ネイティブ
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
/// アセット種別マーカー(型パラメータ専用)。<see cref="SoftResourceRef{T}"/> の T に使い、エディタのピッカー
/// 型制約(<see cref="ResourceKind"/>)を型レベルで運ぶ。<c>static abstract</c> は <c>INativeComponent&lt;T&gt;</c>
/// と同じ手法。実装マーカーの名前は <see cref="ResourceKind"/> のメンバと一致させること(生成器がその名前で
/// ResourceKind を引く。reflection 版は <see cref="Kind"/> を直接読む)。
/// </summary>
public interface IResourceType
{
    static abstract ResourceKind Kind { get; }
}

public readonly struct Prefab : IResourceType { public static ResourceKind Kind => ResourceKind.Prefab; }
public readonly struct Texture : IResourceType { public static ResourceKind Kind => ResourceKind.Texture; }
public readonly struct StaticMesh : IResourceType { public static ResourceKind Kind => ResourceKind.StaticMesh; }
public readonly struct Material : IResourceType { public static ResourceKind Kind => ResourceKind.Material; }
public readonly struct AnimClip : IResourceType { public static ResourceKind Kind => ResourceKind.AnimClip; }

/// <summary>
/// 型付き **soft** アセット参照(遅延ハンドル)。owner の依存閉包に**入らず**、<see cref="LoadAsync"/> で
/// 明示ロードする(ストリーミング可)。UE の <c>TSoftObjectPtr</c> / Unity Addressables 相当。オーサリングの
/// フィールドは基本これ(<c>[ZnProperty] public SoftResourceRef&lt;Prefab&gt; Boss;</c>)= ピッカー型が型パラメータで
/// 決まり、<see cref="World.SpawnPrefab"/> 等が型で守れる。wire(ZTBS の {low,high})は型なし版と同一。
/// (常駐前提の hard 参照 <c>HardResourceRef&lt;T&gt;</c> は将来: cook 時に依存閉包へ取り込む経路とセットで追加。)
/// </summary>
public readonly struct SoftResourceRef<T> : IEquatable<SoftResourceRef<T>> where T : IResourceType
{
    public ulong Low { get; init; }
    public ulong High { get; init; }

    public SoftResourceRef(ulong low, ulong high)
    {
        Low = low;
        High = high;
    }

    public bool IsValid => Low != 0 || High != 0;

    /// <summary>型を落とした低レベルハンドル(Native / <see cref="LoadAsync"/> が使う)。</summary>
    public ResourceRef Untyped => new() { Low = Low, High = High };

    public ResourceState GetState() => Untyped.GetState();
    public ZLoadRequest LoadAsync() => Untyped.LoadAsync();

    public bool Equals(SoftResourceRef<T> other) => Low == other.Low && High == other.High;
    public override bool Equals(object? obj) => obj is SoftResourceRef<T> other && Equals(other);
    public override int GetHashCode() => HashCode.Combine(Low, High);
    public override string ToString() => $"SoftResourceRef<{typeof(T).Name}>({High:x16}{Low:x16})";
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
