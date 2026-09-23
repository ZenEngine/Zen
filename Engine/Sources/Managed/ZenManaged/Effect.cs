using System.Collections.Generic;
using System.Numerics;
using System.Text;

namespace ZenManaged;

/// <summary>エフェクトの止め方(Docs/Design/EffectSystem.md §7)。</summary>
public enum EffectStopMode
{
    /// <summary>新しい粒を生まない。生きている粒は寿命まで残る(Entity も残る)。</summary>
    CompleteAndFade = 0,

    /// <summary>Entity ごと消す(粒も即座に消える)。</summary>
    Kill = 1,
}

/// <summary>
/// エフェクト(GPU パーティクル)のサービス(EffectSystem.md §7)。ゲームロジックは「どこで何を出すか」と
/// 「Input の値」だけを決め、シミュレーションと描画はエンジン側。Input は Effect 資産の Inputs の名前で指定する
/// (資産に無い名前は描画側で無視される)。呼び出しはゲームスレッド。
/// </summary>
public static class Effect
{
    private static readonly Dictionary<string, uint> _nameHashCache = new();

    /// <summary>
    /// エフェクトを置く(Transform + EffectComponent を持つ Entity を作る)。戻りの Entity を
    /// <see cref="SetInput(Entity, string, float)"/> / <see cref="Stop"/> に渡す。親に付けて動かすなら <see cref="Entity.SetParent"/>。
    /// </summary>
    public static Entity Spawn(ResourceId<ResEffect> effect, in Vector3 position, in Quaternion rotation, int seed = 0)
    {
        Entity entity = World.CreateEntity("effect");
        if (!entity.IsValid)
        {
            return default;
        }
        entity.SetLocalTransform(position, rotation, Vector3.One);
        EffectComponent? component = entity.AddComponent<EffectComponent>();
        if (component == null)
        {
            entity.Destroy();
            return default;
        }
        component.Seed = seed;
        component.Effect = effect.Untyped;
        return entity;
    }

    /// <summary>位置だけを指定して置く(回転なし)。</summary>
    public static Entity Spawn(ResourceId<ResEffect> effect, in Vector3 position)
        => Spawn(effect, position, Quaternion.Identity);

    /// <summary>
    /// float の Input を上書きする。EffectComponent が無ければ false。値は種類とビット列のまま境界を越え、資産の Input の型への
    /// 変換は描画側が 1 か所で行う(同じ種類同士はビットのまま = int は 2^24 を超えても丸まらない)。
    /// </summary>
    public static bool SetInput(Entity entity, string name, float value) => SetFloats(entity, name, value, 0f, 0f, 0f);

    public static bool SetInput(Entity entity, string name, Vector2 value) => SetFloats(entity, name, value.X, value.Y, 0f, 0f);

    public static bool SetInput(Entity entity, string name, Vector3 value) => SetFloats(entity, name, value.X, value.Y, value.Z, 0f);

    public static bool SetInput(Entity entity, string name, Vector4 value) => SetFloats(entity, name, value.X, value.Y, value.Z, value.W);

    /// <summary>int の Input(ビットのまま渡る。資産側が uint / float なら描画側で飽和変換)。</summary>
    public static bool SetInput(Entity entity, string name, int value) => SetBits(entity, name, KindInt, unchecked((uint)value), 0u, 0u, 0u);

    /// <summary>uint の Input(ビットのまま渡る)。</summary>
    public static bool SetInput(Entity entity, string name, uint value) => SetBits(entity, name, KindUint, value, 0u, 0u, 0u);

    public static bool SetInput(Entity entity, string name, bool value) => SetBits(entity, name, KindBool, value ? 1u : 0u, 0u, 0u, 0u);

    /// <summary>止める。<see cref="EffectStopMode.CompleteAndFade"/> は Entity を残す(<see cref="Play"/> で再開できる)。</summary>
    public static void Stop(Entity entity, EffectStopMode mode = EffectStopMode.CompleteAndFade)
    {
        if (mode == EffectStopMode.Kill)
        {
            entity.Destroy();
            return;
        }
        if (entity.GetComponent<EffectComponent>() is { } component)
        {
            component.Playing = false;
        }
    }

    /// <summary><see cref="Stop"/>(CompleteAndFade)したものを再開する。</summary>
    public static void Play(Entity entity)
    {
        if (entity.GetComponent<EffectComponent>() is { } component)
        {
            component.Playing = true;
        }
    }

    /// <summary>Input 名のハッシュ(FNV-1a 32。C++ ResEffect::InputNameHash / C# EffectCooker.NameHash と同じ)。</summary>
    public static uint InputNameHash(string name)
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

    private static bool SetFloats(Entity entity, string name, float x, float y, float z, float w) =>
        SetBits(entity, name, KindFloat,
            BitConverter.SingleToUInt32Bits(x), BitConverter.SingleToUInt32Bits(y),
            BitConverter.SingleToUInt32Bits(z), BitConverter.SingleToUInt32Bits(w));

    private static unsafe bool SetBits(Entity entity, string name, uint kind, uint x, uint y, uint z, uint w)
    {
        if (Native.Api.EffectSetInput == null)
        {
            return false;
        }
        return Native.Api.EffectSetInput(entity.Id, InputNameHash(name), kind, x, y, z, w) != 0;
    }
}
