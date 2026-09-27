using System.Numerics;
using System.Text;

namespace ZenManaged;

/// <summary>
/// Material Parameter Collection 資産(Docs/Design/MaterialParameterCollection.md)。フィールドにそのまま置くと hard 参照になり、
/// スクリプト個体が付いた時点でエンジンが自動ロードしてピンする(<c>ResCurveFloat</c> と同じ):
/// <code>
/// [ZnProperty] public ResMaterialParameterCollection Weather;
/// ...
/// Weather.SetScalar("Wetness", 0.8f);
/// Weather.SetVector("TeamColor", new Vector4(1, 0, 0, 1));
/// </code>
/// 値は名前で書き、そのコレクションを参照する**全マテリアル**に次フレームの描画から効く(UE の Material Parameter Collection と同形)。
/// 未ロードの間は false(エンジンが読み込みを要求するので、後のフレームで再試行すれば通る)。
/// </summary>
public readonly struct ResMaterialParameterCollection(ulong low, ulong high) : IResourceRef<ResMaterialParameterCollection>
{
    public static ResourceKind Kind => ResourceKind.ResMaterialParameterCollection;
    public static ResMaterialParameterCollection FromIds(ulong l, ulong h) => new(l, h);
    public ulong Low { get; } = low;
    public ulong High { get; } = high;
    public bool IsValid => Low != 0 || High != 0;
    public ResourceId<ResMaterialParameterCollection> Id => new(Low, High);

    /// <summary>スカラパラメータを書く。未ロード・未知の名前は false。</summary>
    public unsafe bool SetScalar(string name, float value)
    {
        if (!IsValid || Native.Api.MaterialCollectionSetScalar == null)
        {
            return false;
        }
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(name))
        {
            return Native.Api.MaterialCollectionSetScalar(Low, High, utf8, value) == 1;
        }
    }

    /// <summary>ベクトルパラメータを書く。未ロード・未知の名前は false。</summary>
    public unsafe bool SetVector(string name, in Vector4 value)
    {
        if (!IsValid || Native.Api.MaterialCollectionSetVector == null)
        {
            return false;
        }
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(name))
        {
            return Native.Api.MaterialCollectionSetVector(Low, High, utf8, value.X, value.Y, value.Z, value.W) == 1;
        }
    }

    /// <summary>現在値を読む(スカラは X 成分)。未ロード・未知の名前は false。</summary>
    public unsafe bool TryGet(string name, out Vector4 value)
    {
        value = Vector4.Zero;
        if (!IsValid || Native.Api.MaterialCollectionGet == null)
        {
            return false;
        }
        float* v = stackalloc float[4];
        fixed (byte* utf8 = MaterialCollectionInterop.Utf8(name))
        {
            if (Native.Api.MaterialCollectionGet(Low, High, utf8, v) != 1)
            {
                return false;
            }
        }
        value = new Vector4(v[0], v[1], v[2], v[3]);
        return true;
    }

    /// <summary>スカラの現在値(未ロード・未知は 0)。</summary>
    public float GetScalar(string name) => TryGet(name, out Vector4 value) ? value.X : 0.0f;
}

internal static class MaterialCollectionInterop
{
    /// <summary>UTF-8 null 終端(native は const char*)。</summary>
    internal static byte[] Utf8(string name)
    {
        byte[] bytes = new byte[Encoding.UTF8.GetByteCount(name) + 1];
        Encoding.UTF8.GetBytes(name, 0, name.Length, bytes, 0);
        return bytes;
    }
}
