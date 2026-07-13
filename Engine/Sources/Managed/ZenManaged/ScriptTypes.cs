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

    public bool Equals(AssetRef other) => Low == other.Low && High == other.High;
    public override bool Equals(object? obj) => obj is AssetRef other && Equals(other);
    public override int GetHashCode() => HashCode.Combine(Low, High);
    public override string ToString() => $"AssetRef({High:x16}{Low:x16})";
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
