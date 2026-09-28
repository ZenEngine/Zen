using System.Globalization;
using System.Numerics;
using System.Reflection;
using System.Text;
using System.Text.Json;

namespace ZenManaged;

/// <summary>
/// tick の終わりの一貫した状態のスナップショットと、そのハッシュ(Docs/Design/GameVerificationLoop.md §5)。
/// <list type="bullet">
///   <item>Entity は安定キー(<c>L:&lt;id&gt;</c> / <c>S:&lt;serial&gt;</c>)で識別し、キーの昇順(種別 → 数値)に並べる。</item>
///   <item>ハッシュ対象 = tick・seed・spawnSerial・全 Entity のローカル TRS(float のビット列)・<c>[SimState]</c> の値・
///     ゲームプレイ用乱数の位置。<c>[Inspectable]</c> だけの値と名前は含めない。</item>
///   <item>JSON のキー順と float の表記(最短往復・-0 は 0)を固定する。</item>
/// </list>
/// 反射(System.Reflection)を使うのはツール経路だけ(毎フレームの経路ではない)。
/// </summary>
public static class GameStateSnapshot
{
    private const ulong FnvOffset = 14695981039346656037ul;
    private const ulong FnvPrime = 1099511628211ul;

    public readonly record struct EntityEntry(string Key, byte Kind, ulong Value, ulong Handle);

    /// <summary>active world の Entity を安定キー順に集める。</summary>
    public static unsafe List<EntityEntry> CollectEntities()
    {
        var result = new List<EntityEntry>();
        if (Native.Api.CollectEntities == null)
        {
            return result;
        }
        int count = Native.Api.CollectEntities(null, 0);
        if (count <= 0)
        {
            return result;
        }
        ulong[] handles = new ulong[count];
        fixed (ulong* p = handles)
        {
            count = Math.Min(count, Native.Api.CollectEntities(p, count));
        }
        for (int i = 0; i < count; ++i)
        {
            byte kind = 0;
            ulong value = 0;
            if (Native.Api.GetEntityStableKey(handles[i], &kind, &value) == 0)
            {
                continue;
            }
            result.Add(new EntityEntry(FormatKey(kind, value), kind, value, handles[i]));
        }
        // 並び順: Level(1)が先、次に Spawned(0)。同じ種別は数値の昇順(§5.1)。
        result.Sort(static (a, b) =>
        {
            int byKind = (a.Kind == 1 ? 0 : 1).CompareTo(b.Kind == 1 ? 0 : 1);
            return byKind != 0 ? byKind : a.Value.CompareTo(b.Value);
        });
        return result;
    }

    public static string FormatKey(byte kind, ulong value) => (kind == 1 ? "L:" : "S:") + value.ToString(CultureInfo.InvariantCulture);

    /// <summary>安定キーから Entity を引く(無ければ IsValid = false)。</summary>
    public static Entity FindByKey(string key)
    {
        foreach (EntityEntry entry in CollectEntities())
        {
            if (entry.Key == key)
            {
                return new Entity(entry.Handle);
            }
        }
        return default;
    }

    /// <summary>ハッシュ対象だけから 64bit のハッシュを計算する(FNV-1a 64)。</summary>
    public static ulong ComputeHash()
    {
        ulong hash = FnvOffset;
        void Mix(ulong v)
        {
            for (int i = 0; i < 8; ++i)
            {
                hash ^= (byte)(v >> (i * 8));
                hash *= FnvPrime;
            }
        }
        void MixFloat(float f) => Mix(BitConverter.SingleToUInt32Bits(f == 0.0f ? 0.0f : f)); // -0 を 0 に揃える
        void MixString(string s)
        {
            foreach (byte b in Encoding.UTF8.GetBytes(s))
            {
                hash ^= b;
                hash *= FnvPrime;
            }
            Mix(0xFFFF_FFFF_FFFF_FFFFul);
        }

        Mix(ZTime.Tick);
        Mix(ZnRandom.Gameplay.Seed);
        unsafe
        {
            Mix(Native.Api.GetSpawnSerial != null ? Native.Api.GetSpawnSerial() : 0ul);
        }
        (ulong state, ulong increment, ulong draws) = ZnRandom.Gameplay.Snapshot();
        Mix(state);
        Mix(increment);
        Mix(draws);

        List<(ulong entity, Component instance)> instances = ScriptHost.CollectLiveInstances();
        foreach (EntityEntry entry in CollectEntities())
        {
            MixString(entry.Key);
            var entity = new Entity(entry.Handle);
            if (entity.GetLocalTransform(out Vector3 p, out Quaternion q, out Vector3 s))
            {
                MixFloat(p.X); MixFloat(p.Y); MixFloat(p.Z);
                MixFloat(q.X); MixFloat(q.Y); MixFloat(q.Z); MixFloat(q.W);
                MixFloat(s.X); MixFloat(s.Y); MixFloat(s.Z);
            }
            foreach ((ulong owner, Component instance) in instances)
            {
                if (owner != entry.Handle)
                {
                    continue;
                }
                MixString(instance.GetType().FullName ?? "");
                foreach ((string name, object? value, bool simState) in ReadMembers(instance))
                {
                    if (!simState)
                    {
                        continue;
                    }
                    MixString(name);
                    MixString(FormatForHash(value));
                }
            }
        }
        return hash;
    }

    /// <summary><c>game.state</c> の JSON(§5.1 の形)。</summary>
    public static string WriteJson(ulong sessionId, bool includeDesignValues, string? selectPrefix, int maxEntities)
    {
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream, new JsonWriterOptions { Indented = false, SkipValidation = false }))
        {
            writer.WriteStartObject();
            writer.WriteNumber("sessionId", sessionId);
            writer.WriteNumber("tick", ZTime.Tick);
            writer.WriteNumber("seed", ZnRandom.Gameplay.Seed);
            writer.WriteString("hash", ComputeHash().ToString("x16", CultureInfo.InvariantCulture));
            writer.WriteNumber("rngDraws", ZnRandom.Gameplay.DrawCount);
            unsafe
            {
                writer.WriteNumber("spawnSerial", Native.Api.GetSpawnSerial != null ? Native.Api.GetSpawnSerial() : 0ul);
            }
            List<EntityEntry> entities = CollectEntities();
            List<(ulong entity, Component instance)> instances = ScriptHost.CollectLiveInstances();
            int written = 0;
            bool truncated = false;
            writer.WriteStartArray("entities");
            foreach (EntityEntry entry in entities)
            {
                if (selectPrefix != null && !entry.Key.StartsWith(selectPrefix, StringComparison.Ordinal))
                {
                    continue;
                }
                if (written >= maxEntities)
                {
                    truncated = true;
                    break;
                }
                ++written;
                var entity = new Entity(entry.Handle);
                writer.WriteStartObject();
                writer.WriteString("key", entry.Key);
                writer.WriteString("name", ReadEntityName(entry.Handle));
                if (entity.GetLocalTransform(out Vector3 p, out Quaternion q, out Vector3 s))
                {
                    writer.WriteStartObject("transform");
                    WriteVector(writer, "p", p.X, p.Y, p.Z);
                    WriteVector(writer, "q", q.X, q.Y, q.Z, q.W);
                    WriteVector(writer, "s", s.X, s.Y, s.Z);
                    writer.WriteEndObject();
                }
                bool anyComponent = false;
                foreach ((ulong owner, Component instance) in instances)
                {
                    if (owner != entry.Handle)
                    {
                        continue;
                    }
                    var members = ReadMembers(instance, includeDesignValues);
                    if (members.Count == 0)
                    {
                        continue;
                    }
                    if (!anyComponent)
                    {
                        writer.WriteStartObject("components");
                        anyComponent = true;
                    }
                    writer.WriteStartObject("#" + instance.Serial.ToString(CultureInfo.InvariantCulture) + ":" + (instance.GetType().FullName ?? "?"));
                    foreach ((string name, object? value, bool _) in members)
                    {
                        WriteValue(writer, name, value);
                    }
                    writer.WriteEndObject();
                }
                if (anyComponent)
                {
                    writer.WriteEndObject();
                }
                writer.WriteEndObject();
            }
            writer.WriteEndArray();
            writer.WriteNumber("entityCount", entities.Count);
            writer.WriteBoolean("truncated", truncated);
            writer.WriteEndObject();
        }
        return Encoding.UTF8.GetString(stream.ToArray());
    }

    private static unsafe string ReadEntityName(ulong handle)
    {
        if (Native.Api.GetEntityName == null)
        {
            return "";
        }
        byte* buffer = stackalloc byte[256];
        int length = Native.Api.GetEntityName(handle, buffer, 256);
        return length > 0 ? Encoding.UTF8.GetString(buffer, Math.Min(length, 256)) : "";
    }

    /// <summary>[Inspectable] / [SimState](と includeDesign なら [ZnProperty])のメンバを名前順に読む。</summary>
    public static List<(string name, object? value, bool simState)> ReadMembers(object instance, bool includeDesign = false)
    {
        var result = new List<(string, object?, bool)>();
        Type type = instance.GetType();
        const BindingFlags flags = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance;
        foreach (FieldInfo field in type.GetFields(flags))
        {
            bool sim = field.IsDefined(typeof(SimStateAttribute), true);
            bool inspect = sim || field.IsDefined(typeof(InspectableAttribute), true)
                || (includeDesign && field.IsDefined(typeof(ZnPropertyAttribute), true));
            if (inspect)
            {
                result.Add((field.Name, SafeGet(() => field.GetValue(instance)), sim));
            }
        }
        foreach (PropertyInfo property in type.GetProperties(flags))
        {
            if (property.GetIndexParameters().Length != 0 || !property.CanRead)
            {
                continue;
            }
            bool sim = property.IsDefined(typeof(SimStateAttribute), true);
            bool inspect = sim || property.IsDefined(typeof(InspectableAttribute), true)
                || (includeDesign && property.IsDefined(typeof(ZnPropertyAttribute), true));
            if (inspect)
            {
                result.Add((property.Name, SafeGet(() => property.GetValue(instance)), sim));
            }
        }
        result.Sort(static (a, b) => string.CompareOrdinal(a.Item1, b.Item1));
        return result;
    }

    private static object? SafeGet(Func<object?> getter)
    {
        try
        {
            return getter();
        }
        catch (Exception e)
        {
            return "<error: " + e.GetType().Name + ">";
        }
    }

    private static void WriteVector(Utf8JsonWriter writer, string name, params float[] values)
    {
        writer.WriteStartArray(name);
        foreach (float v in values)
        {
            writer.WriteNumberValue(Canonical(v));
        }
        writer.WriteEndArray();
    }

    private static float Canonical(float v) => v == 0.0f ? 0.0f : v; // -0 → 0

    internal static void WriteMemberValue(Utf8JsonWriter writer, string name, object? value) => WriteValue(writer, name, value);

    internal static string FormatValueForHash(object? value) => FormatForHash(value);

    private static void WriteValue(Utf8JsonWriter writer, string name, object? value)
    {
        switch (value)
        {
            case null: writer.WriteNull(name); break;
            case ISimStateValue custom: custom.WriteSimStateJson(writer, name); break;
            case bool b: writer.WriteBoolean(name, b); break;
            case float f: writer.WriteNumber(name, Canonical(f)); break;
            case double d: writer.WriteNumber(name, d == 0.0 ? 0.0 : d); break;
            case int i: writer.WriteNumber(name, i); break;
            case uint u: writer.WriteNumber(name, u); break;
            case long l: writer.WriteNumber(name, l); break;
            case ulong ul: writer.WriteNumber(name, ul); break;
            case short s: writer.WriteNumber(name, s); break;
            case byte by: writer.WriteNumber(name, by); break;
            case string str: writer.WriteString(name, str); break;
            case Enum e: writer.WriteString(name, e.ToString()); break;
            case Vector2 v2: WriteVector(writer, name, v2.X, v2.Y); break;
            case Vector3 v3: WriteVector(writer, name, v3.X, v3.Y, v3.Z); break;
            case Vector4 v4: WriteVector(writer, name, v4.X, v4.Y, v4.Z, v4.W); break;
            case Quaternion q: WriteVector(writer, name, q.X, q.Y, q.Z, q.W); break;
            case Entity entity: writer.WriteString(name, entity.IsValid ? KeyOf(entity) : ""); break;
            default: writer.WriteString(name, Convert.ToString(value, CultureInfo.InvariantCulture) ?? ""); break;
        }
    }

    private static unsafe string KeyOf(Entity entity)
    {
        byte kind = 0;
        ulong value = 0;
        return Native.Api.GetEntityStableKey != null && Native.Api.GetEntityStableKey(entity.Id, &kind, &value) != 0
            ? FormatKey(kind, value)
            : "";
    }

    private static string FormatForHash(object? value) => value switch
    {
        null => "null",
        ISimStateValue custom => custom.FormatSimStateForHash(),
        float f => BitConverter.SingleToUInt32Bits(Canonical(f)).ToString("x8", CultureInfo.InvariantCulture),
        double d => BitConverter.DoubleToUInt64Bits(d == 0.0 ? 0.0 : d).ToString("x16", CultureInfo.InvariantCulture),
        Vector2 v => FormatForHash(v.X) + FormatForHash(v.Y),
        Vector3 v => FormatForHash(v.X) + FormatForHash(v.Y) + FormatForHash(v.Z),
        Vector4 v => FormatForHash(v.X) + FormatForHash(v.Y) + FormatForHash(v.Z) + FormatForHash(v.W),
        Quaternion q => FormatForHash(q.X) + FormatForHash(q.Y) + FormatForHash(q.Z) + FormatForHash(q.W),
        Entity e => e.IsValid ? KeyOf(e) : "",
        _ => Convert.ToString(value, CultureInfo.InvariantCulture) ?? "",
    };
}
