using System.Collections.Generic;

namespace ZenManaged;

/// <summary>
/// アセット種別(wire 型 ID)。**C++ の Res*::kTypeId のミラー**(ResTexture/ResStaticMesh/ResMaterial)。
/// C++ 側で kTypeId を追加/変更したらここも合わせること(エディタのアセットピッカーの型制約に使われる)。
/// </summary>
public enum AssetKind : uint
{
    Texture = 0x32584554u,    // ResTexture::kTypeId
    StaticMesh = 0x4853544Du, // ResStaticMesh::kTypeId
    Material = 0x4D41544Cu,   // ResMaterial::kTypeId
    Prefab = 0x50524642u,     // ResPrefab::kTypeId('PRFB'。ZWorld.SpawnPrefab に渡す)
}

/// <summary>
/// <see cref="AssetRef"/> フィールドの参照先アセット型を指定する(エディタのピッカーがこの型で絞られる)。
/// 未指定の AssetRef フィールドは schema に出ない(型制約なしのピッカーは未対応)。
/// </summary>
[AttributeUsage(AttributeTargets.Field | AttributeTargets.Property)]
public sealed class AssetTypeAttribute : Attribute
{
    public AssetKind Kind { get; }
    public AssetTypeAttribute(AssetKind kind) => Kind = kind;
}

/// <summary>
/// アセットへの参照(Guid ハンドル)。エディタの詳細パネルではアセットピッカーになる
/// (<see cref="AssetTypeAttribute"/> 必須)。スクリプト内では不透明ハンドルで、
/// 将来のエンジン API(メッシュ差し替え/スポーン等)に渡して使う。
/// </summary>
public readonly struct AssetRef : IEquatable<AssetRef>
{
    public ulong Low { get; init; }
    public ulong High { get; init; }

    public bool IsValid => Low != 0 || High != 0;

    /// <summary>現在のロード状態(C++ ResourceState のミラー。エンジン未接続時は Unknown)。</summary>
    public unsafe AssetState GetState()
        => Native.Api.GetAssetState == null ? AssetState.Unknown : (AssetState)Native.Api.GetAssetState(Low, High);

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

    public bool Equals(AssetRef other) => Low == other.Low && High == other.High;
    public override bool Equals(object? obj) => obj is AssetRef other && Equals(other);
    public override int GetHashCode() => HashCode.Combine(Low, High);
    public override string ToString() => $"AssetRef({High:x16}{Low:x16})";
}

/// <summary>アセット行の状態(C++ zen::ResourceState と値一致)。</summary>
public enum AssetState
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
/// <see cref="AssetRef.LoadAsync"/> の監視ハンドル(C++ ResourceLoadRequest の薄いミラー)。
/// 状態は毎フレーム(Update 冒頭)にポーリングされ、終端で <see cref="OnCompleted"/> が
/// ゲームスレッド上で 1 回発火する。ハンドル破棄はロードを止めない。
/// </summary>
public sealed class ZLoadRequest
{
    private static readonly List<ZLoadRequest> Pending = new();

    private readonly AssetRef _asset;
    private Action? _callback;

    private ZLoadRequest(AssetRef asset) => _asset = asset;

    public AssetRef Asset => _asset;
    public AssetState State => _asset.GetState();
    public bool IsComplete => State is AssetState.Ready or AssetState.FailedSelf or AssetState.FailedDependency;
    public bool HasFailures => State is AssetState.FailedSelf or AssetState.FailedDependency;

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

    internal static ZLoadRequest Track(AssetRef asset)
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
