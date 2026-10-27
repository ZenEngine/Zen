using System.Collections.Generic;
using System.Numerics;
using System.Text;

namespace ZenManaged;

/// <summary>
/// エフェクトを置くサービス(EffectSystem.md §7)。置いた後の操作は <see cref="EffectComponent"/> のメソッドとプロパティ
/// (GameplayScriptingModel.md §7.1): 止める・再開する = <see cref="EffectComponent.Playing"/>、Input = <see cref="EffectComponent.SetInput(string, float)"/>、
/// Entity ごと消す = <see cref="Entity.Destroy"/>。呼び出しはゲームスレッド。
/// </summary>
public static class Effect
{
    /// <summary>
    /// エフェクトを置く(Transform + EffectComponent を持つ Entity を作る)。置いた部品を返す。親に付けて動かすなら
    /// <c>component.Entity.SetParent(...)</c>。World が無い・部品を付けられないのは例外。
    /// </summary>
    public static EffectComponent Spawn(ResourceId<ResEffect> effect, in Vector3 position, in Quaternion rotation, int seed = 0)
    {
        Entity entity = World.CreateEntity("effect");
        if (!entity.IsValid)
        {
            throw new InvalidOperationException("Effect.Spawn: Entity を作れない(World が無い)。");
        }
        entity.SetLocalTransform(position, rotation, Vector3.One);
        EffectComponent? component = entity.AddComponent<EffectComponent>();
        if (component == null)
        {
            entity.Destroy();
            throw new InvalidOperationException("Effect.Spawn: EffectComponent を付けられない。");
        }
        component.Seed = seed;
        component.Effect = effect.Untyped;
        return component;
    }

    /// <summary>位置だけを指定して置く(回転なし)。</summary>
    public static EffectComponent Spawn(ResourceId<ResEffect> effect, in Vector3 position)
        => Spawn(effect, position, Quaternion.Identity);
}

/// <summary>
/// エフェクト(GPU パーティクル)の部品の操作(EffectSystem.md §7。生成ラッパーに足す)。ゲームロジックは「どこで何を出すか」と
/// 「Input の値」だけを決め、シミュレーションと描画はエンジン側。Input は Effect 資産の Inputs の名前で指定する
/// (資産に無い名前は描画側で無視される)。止める・再開するのは保存される値 <see cref="Playing"/>(false = 新しい粒を生まない。
/// 生きている粒は寿命まで残る)。個体が外れた後の操作は例外。
/// </summary>
public sealed partial class EffectComponent
{
    private static readonly Dictionary<string, uint> _nameHashCache = new();

    /// <summary>
    /// float の Input を上書きする。値は種類とビット列のまま境界を越え、資産の Input の型への変換は描画側が 1 か所で行う
    /// (同じ種類同士はビットのまま = int は 2^24 を超えても丸まらない)。
    /// </summary>
    public void SetInput(string name, float value) => SetFloats(name, value, 0f, 0f, 0f);

    public void SetInput(string name, Vector2 value) => SetFloats(name, value.X, value.Y, 0f, 0f);

    public void SetInput(string name, Vector3 value) => SetFloats(name, value.X, value.Y, value.Z, 0f);

    public void SetInput(string name, Vector4 value) => SetFloats(name, value.X, value.Y, value.Z, value.W);

    /// <summary>int の Input(ビットのまま渡る。資産側が uint / float なら描画側で飽和変換)。</summary>
    public void SetInput(string name, int value) => SetBits(name, KindInt, unchecked((uint)value), 0u, 0u, 0u);

    /// <summary>uint の Input(ビットのまま渡る)。</summary>
    public void SetInput(string name, uint value) => SetBits(name, KindUint, value, 0u, 0u, 0u);

    public void SetInput(string name, bool value) => SetBits(name, KindBool, value ? 1u : 0u, 0u, 0u, 0u);

    /// <summary>Input 名のハッシュ(FNV-1a 32。C++ ResEffect::InputNameHash / C# EffectCooker.NameHash と同じ)。</summary>
    internal static uint InputNameHash(string name)
    {
        if (_nameHashCache.TryGetValue(name, out uint cached))
        {
            return cached;
        }
        uint hash = 2166136261u;
        foreach (byte b in Encoding.UTF8.GetBytes(name))
        {
            hash ^= b;
            hash *= 16777619u;
        }
        _nameHashCache[name] = hash;
        return hash;
    }

    // EffectInputKind(C++ EffectComponent.h)と同じ値。
    private const uint KindFloat = 0;
    private const uint KindInt = 1;
    private const uint KindUint = 2;
    private const uint KindBool = 3;

    private void SetFloats(string name, float x, float y, float z, float w) =>
        SetBits(name, KindFloat,
            BitConverter.SingleToUInt32Bits(x), BitConverter.SingleToUInt32Bits(y),
            BitConverter.SingleToUInt32Bits(z), BitConverter.SingleToUInt32Bits(w));

    private unsafe void SetBits(string name, uint kind, uint x, uint y, uint z, uint w)
    {
        Native.Require(Native.Api.EffectSetInput != null, "EffectSetInput");
        if (!IsValid || Native.Api.EffectSetInput(Entity.Id, InputNameHash(name), kind, x, y, z, w) == 0)
        {
            throw new InvalidOperationException($"EffectComponent.SetInput: {Entity} の EffectComponent が外れている。");
        }
    }
}
