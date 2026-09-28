using System.Globalization;
using System.Numerics;
using System.Reflection;
using System.Text;
using System.Text.Json;

namespace ZenManaged;

/// <summary>
/// プレイテスト・シナリオ(Docs/Design/GameVerificationLoop.md §9)。<c>static async ZnTask Run(PlayTestContext ctx)</c> に付ける。
/// ランタイム内で tick を待ちながら進み、計測値を JSON で返す。<c>playtest.run &lt;name&gt;</c> / <c>playtest.list</c> から呼ばれる。
/// </summary>
[AttributeUsage(AttributeTargets.Method)]
public sealed class PlayTestAttribute : Attribute
{
    public PlayTestAttribute(string name)
    {
        Name = name;
    }

    /// <summary>シナリオ名(`move.accel90` のように `group.name`)。基準値ファイル名にもなる。</summary>
    public string Name { get; }

    /// <summary>説明(playtest.list に出る)。</summary>
    public string? Description { get; init; }
}

/// <summary>シナリオに渡す文脈(注入・tick 待ち・読み取り・計測)。</summary>
public sealed class PlayTestContext
{
    private readonly List<Measurement> _measures = new();
    private readonly List<string> _failures = new();

    public readonly record struct Measurement(string Name, double Value, double Tolerance);

    internal PlayTestContext(string name)
    {
        Name = name;
        StartTick = ZTime.Tick;
        StartFaultCount = SimulationFaults.Count;
    }

    /// <summary>開始時点のシミュレーション異常の報告数(実行中の報告は失敗として結果に載る)。</summary>
    internal long StartFaultCount { get; }

    public string Name { get; }
    public ulong StartTick { get; }
    public IReadOnlyList<Measurement> Measures => _measures;
    public IReadOnlyList<string> Failures => _failures;

    /// <summary>安定キー(<c>L:17</c> / <c>S:3</c>)または名前で Entity を引く。無ければ Fail して IsValid=false。</summary>
    public Entity RequireEntity(string keyOrName)
    {
        Entity entity = keyOrName.Length > 2 && keyOrName[1] == ':' ? GameStateSnapshot.FindByKey(keyOrName) : World.Find(keyOrName);
        if (!entity.IsValid)
        {
            Fail($"entity not found: {keyOrName}");
        }
        return entity;
    }

    /// <summary>アクション入力を注入する(§4.1)。適用は次の tick から。holdTicks 個の tick の間保つ。</summary>
    public unsafe bool Inject(int player, string action, Vector3 value, uint holdTicks = 1, uint delayTicks = 0, bool pressed = false)
    {
        if (Native.Api.InputInject == null)
        {
            return false;
        }
        return Native.WithUtf8(action, p => Native.Api.InputInject(player, (byte*)p, value.X, value.Y, value.Z, delayTicks, holdTicks, pressed ? 1 : 0)) != 0;
    }

    public bool Inject(int player, string action, Vector2 value, uint holdTicks = 1, uint delayTicks = 0)
        => Inject(player, action, new Vector3(value.X, value.Y, 0.0f), holdTicks, delayTicks);

    public bool Inject(int player, string action, bool value, uint holdTicks = 1, uint delayTicks = 0, bool pressed = true)
        => Inject(player, action, new Vector3(value ? 1.0f : 0.0f, 0.0f, 0.0f), holdTicks, delayTicks, pressed);

    /// <summary>n tick 進むのを待つ(自分は tick の中にいるので NextFrame を n 回)。戻り値 = 完了した tick。</summary>
    public async ZnTask<ulong> Ticks(int n)
    {
        for (int i = 0; i < n; ++i)
        {
            await ZnTask.NextFrame();
        }
        return ZTime.Tick;
    }

    /// <summary>述語が真になるまで tick を進める(上限あり)。戻り値 = 真になった tick(上限で -1)。</summary>
    public async ZnTask<long> StepUntil(Func<bool> predicate, int maxTicks)
    {
        for (int i = 0; i < maxTicks; ++i)
        {
            if (predicate())
            {
                return (long)ZTime.Tick;
            }
            await ZnTask.NextFrame();
        }
        return predicate() ? (long)ZTime.Tick : -1;
    }

    /// <summary>Entity のローカル位置(無効なら 0)。</summary>
    public static Vector3 Position(Entity entity)
        => entity.IsValid && entity.GetLocalTransform(out Vector3 p, out _, out _) ? p : Vector3.Zero;

    /// <summary>計測値(基準値との比較は tolerance で)。</summary>
    public void Measure(string name, double value, double tolerance = 0.0) => _measures.Add(new Measurement(name, value, tolerance));

    /// <summary>不合格の理由を積む(シナリオは続く)。</summary>
    public void Fail(string reason) => _failures.Add(reason);
}

/// <summary>[PlayTest] の探索と実行(playtest.list / playtest.run)。</summary>
internal static class PlayTestRunner
{
    private sealed record Entry(string Name, string? Description, MethodInfo Method);

    private static TaskScope? _scope; // 実行中のシナリオの ZnTask の寿命
    private static string? _running; // 実行中のシナリオ名(同時に 1 本。§9.1)

    /// <summary>実行中のシナリオ名(無ければ null)。</summary>
    internal static string? Running => _running;

    /// <summary>実行中のシナリオを取り消す(await 地点へ OperationCanceledException が入り、完了通知は ok=false・cancelled で出る)。</summary>
    internal static bool Cancel()
    {
        if (_running == null)
        {
            return false;
        }
        _scope?.Cancel();
        return true;
    }

    private static List<Entry> Discover()
    {
        var result = new List<Entry>();
        var assemblies = new List<Assembly> { typeof(PlayTestRunner).Assembly };
        assemblies.AddRange(ScriptHost.GameAssemblies);
        foreach (Assembly assembly in assemblies)
        {
            Type[] types;
            try
            {
                types = assembly.GetTypes();
            }
            catch (ReflectionTypeLoadException e)
            {
                types = e.Types.Where(static t => t != null).ToArray()!;
            }
            foreach (Type type in types)
            {
                foreach (MethodInfo method in type.GetMethods(BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static))
                {
                    if (method.GetCustomAttribute<PlayTestAttribute>() is { } attribute)
                    {
                        result.Add(new Entry(attribute.Name, attribute.Description, method));
                    }
                }
            }
        }
        result.Sort(static (a, b) => string.CompareOrdinal(a.Name, b.Name));
        return result;
    }

    public static string ListJson()
    {
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream))
        {
            writer.WriteStartObject();
            writer.WriteStartArray("tests");
            foreach (Entry entry in Discover())
            {
                writer.WriteStartObject();
                writer.WriteString("name", entry.Name);
                writer.WriteString("description", entry.Description ?? "");
                writer.WriteString("method", (entry.Method.DeclaringType?.FullName ?? "?") + "." + entry.Method.Name);
                writer.WriteEndObject();
            }
            writer.WriteEndArray();
            writer.WriteEndObject();
        }
        return Encoding.UTF8.GetString(stream.ToArray());
    }

    /// <summary>
    /// シナリオを ZnTask として始める(Update 位相で tick ごとに進む)。完了時に onDone(ok, json)。
    /// 見つからなければ false(呼び出し側が失敗を返す)。実行中に別のシナリオは始められない。
    /// </summary>
    public static bool Start(string name, Action<bool, string> onDone, out string error)
    {
        error = "";
        Entry? entry = Discover().Find(e => e.Name == name);
        if (entry == null)
        {
            error = $"play test not found: {name} (see playtest.list)";
            return false;
        }
        if (!ScriptHost.IsPlaying)
        {
            error = "not playing: call game.reset first";
            return false;
        }
        if (_running != null)
        {
            error = $"play test already running: {_running} (wait for it or call playtest.cancel)";
            return false;
        }
        var context = new PlayTestContext(name);
        _running = name;
        _scope = TaskScope.Root.CreateChild("PlayTest:" + name);
        TaskScope? previousScope = TaskScope.CurrentRaw;
        TaskScope.CurrentRaw = _scope;
        try
        {
            RunAsync(entry, context, onDone).Forget();
        }
        catch (Exception e)
        {
            _running = null;
            error = $"play test failed to start: {e.Message}";
            return false;
        }
        finally
        {
            TaskScope.CurrentRaw = previousScope;
        }
        return true;
    }

    private static async ZnTask RunAsync(Entry entry, PlayTestContext context, Action<bool, string> onDone)
    {
        string? exception = null;
        bool cancelled = false;
        try
        {
            object? result = entry.Method.Invoke(null, [context]);
            if (result is ZnTask task)
            {
                await task;
            }
        }
        catch (OperationCanceledException)
        {
            cancelled = true;
            exception = "cancelled (playtest.cancel / play stopped / game.reset)";
        }
        catch (Exception e)
        {
            exception = (e is TargetInvocationException { InnerException: { } inner } ? inner : e).ToString();
        }
        finally
        {
            _running = null;
            _scope = null;
        }
        // 実行中に報告されたシミュレーションの異常(状態機械の Faulted など)は失敗にする(回復していても取り消さない)。
        foreach (SimulationFaults.Fault fault in SimulationFaults.Since(context.StartFaultCount))
        {
            context.Fail($"simulation fault at tick {fault.Tick}: {fault.Subject}: {fault.Detail}");
        }
        onDone(exception == null && context.Failures.Count == 0, ResultJson(context, exception, cancelled));
    }

    // hash / endTick / ticks / sessionId は書かない: 完了通知は tick の途中で出るので、ここで取るハッシュは game.hash(同期点)と
    // 一致しない。native(GameControlOperations)が実効 Pause の同期点で game.hash を取り、結果に足して返す(§9.2)。
    private static string ResultJson(PlayTestContext context, string? exception, bool cancelled)
    {
        using var stream = new MemoryStream();
        using (var writer = new Utf8JsonWriter(stream))
        {
            writer.WriteStartObject();
            writer.WriteString("name", context.Name);
            writer.WriteBoolean("ok", exception == null && context.Failures.Count == 0);
            writer.WriteBoolean("cancelled", cancelled);
            writer.WriteNumber("seed", ZnRandom.Gameplay.Seed);
            writer.WriteNumber("scenarioStartTick", context.StartTick);
            writer.WriteStartObject("measures");
            foreach (PlayTestContext.Measurement measure in context.Measures)
            {
                writer.WriteStartObject(measure.Name);
                writer.WriteNumber("value", measure.Value);
                writer.WriteNumber("tolerance", measure.Tolerance);
                writer.WriteEndObject();
            }
            writer.WriteEndObject();
            writer.WriteStartArray("failures");
            foreach (string failure in context.Failures)
            {
                writer.WriteStartObject();
                writer.WriteString("kind", "fail");
                writer.WriteString("reason", failure);
                writer.WriteEndObject();
            }
            if (exception != null)
            {
                writer.WriteStartObject();
                writer.WriteString("kind", "exception");
                writer.WriteString("reason", exception);
                writer.WriteEndObject();
            }
            writer.WriteEndArray();
            writer.WriteEndObject();
        }
        return Encoding.UTF8.GetString(stream.ToArray());
    }
}
