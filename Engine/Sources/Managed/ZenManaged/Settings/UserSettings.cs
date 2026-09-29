using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.Loader;
using System.Text;
using ZenManaged.Settings;

namespace ZenManaged;

/// <summary>
/// ユーザー設定の 1 セクション(Docs/Design/UserSettings.md §3)。これを継承した <c>sealed record</c> を書く。
/// プロパティは <c>init</c> だけで、型は使える型の一覧(§3.2)に限る。セクション名は型名から決まる
/// (<c>AccessibilitySettings</c> → <c>[Game.Accessibility]</c>。ZenManaged の型は <c>Game.</c> を付けない)。
/// </summary>
public abstract record UserSettingsSection;

/// <summary><see cref="UserSettings.Set{T}(T)"/> の結果の種類(§3.2)。</summary>
public enum SetOutcome : byte
{
    /// <summary>受け付けた(メモリの値を更新し、通知と保存を予約した)。</summary>
    Applied,
    /// <summary>今の値と等しい(何もしない。通知も保存もしない)。</summary>
    Unchanged,
    /// <summary>検証に失敗した(全体を拒否。今の値を保つ)。</summary>
    Rejected,
    /// <summary>コマンドラインなどで固定された項目を変えようとした(今の値を保つ)。</summary>
    Locked,
    /// <summary>期待値付きの Set で、今の値が期待値と違った(今の値を保つ)。</summary>
    Conflict,
}

/// <summary><see cref="UserSettings.Set{T}(T)"/> の結果。</summary>
public readonly record struct SetResult(SetOutcome Outcome, string? Reason = null)
{
    public bool IsApplied => Outcome == SetOutcome.Applied;

    /// <summary>今の値が求めた値になっている(Applied か Unchanged)。</summary>
    public bool IsSatisfied => Outcome is SetOutcome.Applied or SetOutcome.Unchanged;
}

/// <summary>
/// ユーザー設定(Docs/Design/UserSettings.md)。端末のローカルの <c>Settings.toml</c>(平文。ユーザーが編集してよい)。
/// ゲームが使うのは <see cref="Get{T}"/> / <see cref="Set{T}(T)"/> / <see cref="OnChange{T}"/> だけ。
/// <para>シミュレーションのスレッド専用。変更の通知はフレームの頭に 1 回(最後の値で)。ファイルへの保存は遅らせてまとめる。</para>
/// </summary>
public static class UserSettings
{
    private sealed class Subscription : IDisposable
    {
        public required Type Type;
        public required Delegate Handler;            // 元の delegate(ホットリロードでの判定用)
        public required Action<UserSettingsSection> Invoke;
        public bool Disposed;

        public void Dispose()
        {
            if (Disposed)
            {
                return;
            }
            Disposed = true;
            _subscriptions.Remove(this);
        }
    }

    private static readonly List<UserSettingsCodec> _codecs = new(); // 登録順(= 通知の順)
    private static readonly Dictionary<Type, UserSettingsCodec> _codecByType = new();
    private static readonly Dictionary<Type, UserSettingsSection> _current = new();
    private static readonly Dictionary<Type, UserSettingsSection> _defaults = new();
    private static readonly Dictionary<Type, List<Action<UserSettingsSection>>> _appliers = new();
    private static readonly Dictionary<Type, Func<UserSettingsSection, UserSettingsSection, string?>> _lockChecks = new();
    private static readonly List<Subscription> _subscriptions = new();
    private static HashSet<Type> _pending = new();
    private static readonly List<string> _lastWarnings = new();

    private static IUserSettingsStorage _storage = new InMemorySettingsStorage(null);
    private static SettingsTable _tree = new();
    private static bool _dirty;
    private static long _saveDueTimestamp;
    private static Task? _writeTask;
    private static long _retryTimestamp;
    private static readonly long SaveDelayTicks = Stopwatch.Frequency; // 最後の変更から 1 秒
    private static readonly long RetryDelayTicks = Stopwatch.Frequency * 5;

    /// <summary>ログの出口(既定はエンジンのログ。テストで差し替える)。</summary>
    internal static Action<string> WarningSink = static message => Native.LogWarning(message);
    internal static Action<string> ErrorSink = static message => Native.LogError(message);

    // ===== 公開 API =====

    /// <summary>今の値(不変のスナップショット)。値が変わるまで同じインスタンスを返す。<see cref="Set{T}(T)"/> の直後から新しい値。</summary>
    public static T Get<T>() where T : UserSettingsSection => (T)GetCore(typeof(T));

    /// <summary>
    /// 値を変える(唯一の書き込み口)。検証 → 固定の確認 → 同値の確認 → メモリへ反映 → 通知と保存の予約。
    /// 失敗(Rejected / Locked)は今の値を保ち、エラーログにも出す。例外は投げない。
    /// </summary>
    public static SetResult Set<T>(T value) where T : UserSettingsSection => SetCore(typeof(T), value, null);

    /// <summary>
    /// 期待値付きの Set(楽観的な比較)。今の値が <paramref name="expected"/> と等しいときだけ当て、違えば <see cref="SetOutcome.Conflict"/>。
    /// 設定画面のキャンセルで、他の画面・Operations の変更を黙って戻さないために使う。
    /// </summary>
    public static SetResult Set<T>(T value, T expected) where T : UserSettingsSection => SetCore(typeof(T), value, expected);

    /// <summary>
    /// 変更の購読。フレームの頭に、変わったセクションごとに 1 回、最後の値で呼ばれる(エンジンの反映の後・購読した順)。
    /// 戻り値で購読を外す。スクリプトのスコープの中で購読したものは、そのスコープの終わり(取り外し・ホットリロード)で自動的に外れる。
    /// </summary>
    public static IDisposable OnChange<T>(Action<T> handler) where T : UserSettingsSection
    {
        CheckThread();
        ArgumentNullException.ThrowIfNull(handler);
        _ = CodecOf(typeof(T));
        var subscription = new Subscription { Type = typeof(T), Handler = handler, Invoke = value => handler((T)value) };
        _subscriptions.Add(subscription);
        if (TaskScope.CurrentRaw is { } scope && !ReferenceEquals(scope, TaskScope.Root))
        {
            scope.WhenStopped(subscription.Dispose);
        }
        return subscription;
    }

    /// <summary>保留中の保存をすぐ書き、書き終わるまで待つ(エンジンが中断・終了で使う。ゲームは通常呼ばない)。</summary>
    public static async ZnTask FlushAsync()
    {
        CheckThread();
        _saveDueTimestamp = 0;
        _retryTimestamp = 0;
        await ZnTask.WaitUntil(static () => !_dirty && _writeTask == null);
    }

    // ===== 登録(SourceGen の生成コード・エンジン) =====

    /// <summary>設定の型の変換を登録する(SourceGen が生成するモジュール初期化子から呼ばれる。手で呼ばない)。</summary>
    [EditorBrowsable(EditorBrowsableState.Never)]
    public static void RegisterCodec(UserSettingsCodec codec)
    {
        if (_codecByType.TryGetValue(codec.SectionType, out UserSettingsCodec? existing))
        {
            _codecs.Remove(existing);
        }
        _codecByType[codec.SectionType] = codec;
        _codecs.Add(codec);
        _current.Remove(codec.SectionType);
        _defaults.Remove(codec.SectionType);
    }

    /// <summary>エンジンの反映役を登録する(ゲームの購読者より先に呼ばれる)。</summary>
    internal static void RegisterApplier<T>(Action<T> applier) where T : UserSettingsSection
    {
        if (!_appliers.TryGetValue(typeof(T), out List<Action<UserSettingsSection>>? list))
        {
            list = new List<Action<UserSettingsSection>>();
            _appliers[typeof(T)] = list;
        }
        list.Add(value => applier((T)value));
    }

    /// <summary>固定された項目の確認を登録する(変えようとした項目が固定なら、その名前を返す)。</summary>
    internal static void RegisterLockCheck<T>(Func<T, T, string?> check) where T : UserSettingsSection
        => _lockChecks[typeof(T)] = (current, proposed) => check((T)current, (T)proposed);

    // ===== ホスト(ScriptHost・テスト) =====

    /// <summary>保存先を決めて読み込む(寛容な読み込み。構文が壊れていれば退避して既定値で始める)。</summary>
    internal static void Initialize(IUserSettingsStorage storage)
    {
        _storage = storage;
        _tree = new SettingsTable();
        _current.Clear();
        _pending = new HashSet<Type>();
        _dirty = false;
        _writeTask = null;
        _lastWarnings.Clear();
        string? text;
        try
        {
            text = storage.ReadText();
        }
        catch (Exception e)
        {
            Warn($"設定ファイルを読めません({storage.Description}): {e.Message}。既定値で始めます");
            text = null;
        }
        if (!string.IsNullOrWhiteSpace(text))
        {
            SettingsTable? parsed = SettingsTable.Parse(text, out string? error);
            if (parsed == null)
            {
                string? backup = null;
                try
                {
                    backup = storage.Backup(text);
                }
                catch (Exception e)
                {
                    Warn($"壊れた設定ファイルを退避できません: {e.Message}");
                }
                Warn($"設定ファイルの書式が正しくありません({error})。既定値で始めます" + (backup != null ? $"(元のファイルは {backup} に退避)" : ""));
            }
            else
            {
                _tree = parsed;
            }
        }
        foreach (UserSettingsCodec codec in _codecs.ToArray())
        {
            _ = GetCore(codec.SectionType); // 読み込みの警告を起動時に出す
        }
    }

    /// <summary>フレームの頭(スクリプトの Update より前)に呼ぶ: 変更の通知と、遅らせた保存。</summary>
    internal static void PumpFrame()
    {
        CheckWriteCompletion();
        if (_pending.Count > 0)
        {
            HashSet<Type> pending = _pending;
            _pending = new HashSet<Type>(); // 通知の中の Set は次のフレームへ
            foreach (UserSettingsCodec codec in _codecs.ToArray())
            {
                if (pending.Contains(codec.SectionType))
                {
                    Notify(codec.SectionType, GetCore(codec.SectionType));
                }
            }
        }
        long now = Stopwatch.GetTimestamp();
        if (_dirty && _writeTask == null && now >= _saveDueTimestamp && now >= _retryTimestamp)
        {
            StartWrite();
        }
    }

    /// <summary>エンジンの設定を反映役へ 1 回流す(起動時。窓とデバイスを作った後の CVar など)。</summary>
    internal static void ApplyEngineSettings()
    {
        foreach (UserSettingsCodec codec in _codecs.ToArray())
        {
            if (codec.IsEngine)
            {
                Notify(codec.SectionType, GetCore(codec.SectionType), appliersOnly: true);
            }
        }
    }

    /// <summary>終了時: 保留中の保存を同期で書く。</summary>
    internal static void FlushNow()
    {
        _writeTask?.Wait();
        CheckWriteCompletion();
        if (_dirty)
        {
            try
            {
                _storage.WriteText(Serialize());
                _dirty = false;
            }
            catch (Exception e)
            {
                Error($"設定を保存できません({_storage.Description}): {e.Message}");
            }
        }
    }

    /// <summary>ゲームのアセンブリを捨てる前に、その型の変換・値の複製・購読・反映役を外す(値は木に残る)。</summary>
    internal static void OnAssemblyUnloading(AssemblyLoadContext context)
    {
        bool FromContext(Type? type) => type != null && AssemblyLoadContext.GetLoadContext(type.Assembly) == context;
        foreach (UserSettingsCodec codec in _codecs.ToArray())
        {
            if (FromContext(codec.SectionType))
            {
                _codecs.Remove(codec);
                _codecByType.Remove(codec.SectionType);
                _current.Remove(codec.SectionType);
                _defaults.Remove(codec.SectionType);
                _pending.Remove(codec.SectionType);
            }
        }
        foreach (Subscription subscription in _subscriptions.ToArray())
        {
            if (FromContext(subscription.Type) || FromContext(subscription.Handler.Method.DeclaringType)
                || FromContext(subscription.Handler.Target?.GetType()))
            {
                subscription.Dispose();
            }
        }
        foreach (Type type in _appliers.Keys.Where(FromContext).ToArray())
        {
            _appliers.Remove(type);
        }
    }

    /// <summary>テスト用: 購読と保存の状態を空にする(登録された型・反映役は残す)。</summary>
    internal static void ResetForTests()
    {
        _writeTask?.Wait();
        _writeTask = null;
        foreach (Subscription subscription in _subscriptions.ToArray())
        {
            subscription.Dispose();
        }
        _pending = new HashSet<Type>();
        _dirty = false;
        _saveDueTimestamp = 0;
        _retryTimestamp = 0;
    }

    /// <summary>直近の読み込みの警告(テスト・Operations 用)。</summary>
    internal static IReadOnlyList<string> LastWarnings => _lastWarnings;

    internal static IReadOnlyList<UserSettingsCodec> Codecs => _codecs;

    internal static string Serialize() => SettingsWriter.Write(_tree, _codecs, DefaultOf);

    internal static bool IsDirty => _dirty;

    internal static UserSettingsSection GetBoxed(Type type) => GetCore(type);

    internal static SetResult SetBoxed(Type type, UserSettingsSection value) => SetCore(type, value, null);

    internal static UserSettingsSection DefaultOf(Type type)
    {
        if (!_defaults.TryGetValue(type, out UserSettingsSection? value))
        {
            value = CodecOf(type).CreateDefault();
            _defaults[type] = value;
        }
        return value;
    }

    // ===== 中身 =====

    private static UserSettingsCodec CodecOf(Type type)
        => _codecByType.TryGetValue(type, out UserSettingsCodec? codec)
            ? codec
            : throw new InvalidOperationException(
                $"{type.Name} は設定の型として登録されていません。UserSettingsSection を継承した sealed record にし、"
                + "ZenManaged.SourceGen を Analyzer として参照してください(Docs/Design/UserSettings.md §3.1)");

    private static UserSettingsSection GetCore(Type type)
    {
        if (_current.TryGetValue(type, out UserSettingsSection? value))
        {
            return value;
        }
        UserSettingsCodec codec = CodecOf(type);
        SettingsTable? table = _tree.FindTable(codec.Section);
        if (table == null)
        {
            // 旧いセクション名で探す(見つかれば新しい名前へ移す)。
            foreach (string former in codec.FormerSections)
            {
                if (_tree.FindTable(former) is { } old)
                {
                    table = _tree.GetOrAddTable(codec.Section);
                    foreach ((string key, object? raw) in old.Entries)
                    {
                        table.Set(key, raw);
                    }
                    _tree.RemoveTable(former);
                    _dirty = true;
                    break;
                }
            }
        }
        var context = new SettingsReadContext(codec.Section);
        value = codec.Read(table, context);
        if (context.Warnings.Count > 0)
        {
            foreach (string warning in context.Warnings)
            {
                _lastWarnings.Add(warning);
                Warn("設定: " + warning);
            }
            // 丸めた値・既定値に戻した値で木を正規化し、次の保存で書き直す。
            codec.Write(_tree.GetOrAddTable(codec.Section), value, includeDefaults: false);
            _dirty = true;
            _saveDueTimestamp = Stopwatch.GetTimestamp() + SaveDelayTicks;
        }
        _current[type] = value;
        return value;
    }

    private static SetResult SetCore(Type type, UserSettingsSection value, UserSettingsSection? expected)
    {
        CheckThread();
        ArgumentNullException.ThrowIfNull(value);
        UserSettingsCodec codec = CodecOf(type);
        UserSettingsSection current = GetCore(type);
        if (expected != null && !ContentEquals(codec, current, expected))
        {
            return Fail(SetOutcome.Conflict, $"{codec.Section}: 期待した値から変わっています(他の画面・Operations が変更した)");
        }
        if (codec.Validate(value) is { } error)
        {
            return Fail(SetOutcome.Rejected, $"{codec.Section}: {error}");
        }
        if (ContentEquals(codec, current, value))
        {
            return new SetResult(SetOutcome.Unchanged);
        }
        if (_lockChecks.TryGetValue(type, out Func<UserSettingsSection, UserSettingsSection, string?>? lockCheck) && lockCheck(current, value) is { } locked)
        {
            return Fail(SetOutcome.Locked, $"{codec.Section}.{locked} はコマンドラインなどで固定されています");
        }
        _current[type] = value;
        codec.Write(_tree.GetOrAddTable(codec.Section), value, includeDefaults: false);
        _pending.Add(type);
        _dirty = true;
        _saveDueTimestamp = Stopwatch.GetTimestamp() + SaveDelayTicks;
        return new SetResult(SetOutcome.Applied);
    }

    /// <summary>
    /// 値の等しさ(中身で比べる)。record の既定の等価は ImmutableArray を参照で比べるので、同じ中身を別に作った配列でも
    /// 「違う」になる。書き出した表を比べて中身で決める(Set は頻繁ではないので費用は問題にならない)。
    /// </summary>
    private static bool ContentEquals(UserSettingsCodec codec, UserSettingsSection a, UserSettingsSection b)
    {
        if (ReferenceEquals(a, b) || a.Equals(b))
        {
            return true;
        }
        var left = new SettingsTable();
        var right = new SettingsTable();
        codec.Write(left, a, includeDefaults: true);
        codec.Write(right, b, includeDefaults: true);
        return SettingsTable.FormatValue(left) == SettingsTable.FormatValue(right);
    }

    private static SetResult Fail(SetOutcome outcome, string reason)
    {
        Error($"UserSettings.Set: {outcome}: {reason}");
        return new SetResult(outcome, reason);
    }

    private static void Notify(Type type, UserSettingsSection value, bool appliersOnly = false)
    {
        if (_appliers.TryGetValue(type, out List<Action<UserSettingsSection>>? appliers))
        {
            foreach (Action<UserSettingsSection> applier in appliers.ToArray())
            {
                Invoke(applier, value, "反映役");
            }
        }
        if (appliersOnly)
        {
            return;
        }
        foreach (Subscription subscription in _subscriptions.ToArray())
        {
            if (!subscription.Disposed && subscription.Type == type)
            {
                Invoke(subscription.Invoke, value, "購読者");
            }
        }
    }

    private static void Invoke(Action<UserSettingsSection> handler, UserSettingsSection value, string what)
    {
        try
        {
            handler(value);
        }
        catch (Exception e)
        {
            Error($"設定の{what}が例外を投げました({value.GetType().Name}): {e}");
        }
    }

    private static void StartWrite()
    {
        string text = Serialize(); // 木はシミュレーションのスレッドで文字列にする(ワーカーは書くだけ)
        _dirty = false;
        IUserSettingsStorage storage = _storage;
        _writeTask = Task.Run(() => storage.WriteText(text));
    }

    private static void CheckWriteCompletion()
    {
        if (_writeTask is not { IsCompleted: true } task)
        {
            return;
        }
        _writeTask = null;
        if (task.IsFaulted)
        {
            _dirty = true; // 次の機会に再試行する(メモリの値は保つ)
            _retryTimestamp = Stopwatch.GetTimestamp() + RetryDelayTicks;
            Error($"設定を保存できません({_storage.Description}): {task.Exception?.GetBaseException().Message}");
        }
    }

    private static void CheckThread()
    {
        int expected = ZnTaskScheduler.SimulationThreadId;
        if (expected != 0 && Environment.CurrentManagedThreadId != expected)
        {
            throw new InvalidOperationException("UserSettings はシミュレーションのスレッドからだけ使えます");
        }
    }

    private static void Warn(string message) => WarningSink(message);

    private static void Error(string message) => ErrorSink(message);
}

// ===== 保存先 =====

/// <summary>設定ファイルの保存先。</summary>
internal interface IUserSettingsStorage
{
    string Description { get; }

    string? ReadText();

    /// <summary>原子的に書く(書きかけのファイルを残さない)。</summary>
    void WriteText(string text);

    /// <summary>壊れたファイルを退避する(退避先の名前を返す)。</summary>
    string? Backup(string text);
}

/// <summary>ファイル(端末のローカル)。一時ファイルへ書いてから名前を差し替える。</summary>
internal sealed class FileSettingsStorage : IUserSettingsStorage
{
    private readonly string _path;

    public FileSettingsStorage(string path) => _path = path;

    public string Description => _path;

    public string? ReadText() => File.Exists(_path) ? File.ReadAllText(_path, Encoding.UTF8) : null;

    public void WriteText(string text)
    {
        string? directory = Path.GetDirectoryName(_path);
        if (!string.IsNullOrEmpty(directory))
        {
            Directory.CreateDirectory(directory);
        }
        string temp = _path + ".tmp";
        File.WriteAllText(temp, text, new UTF8Encoding(encoderShouldEmitUTF8Identifier: false));
        File.Move(temp, _path, overwrite: true);
    }

    public string? Backup(string text)
    {
        string backup = _path + ".broken";
        File.WriteAllText(backup, text, new UTF8Encoding(false));
        return backup;
    }
}

/// <summary>メモリ(検証ループ・ヘッドレス・テスト)。</summary>
internal sealed class InMemorySettingsStorage : IUserSettingsStorage
{
    public InMemorySettingsStorage(string? initialText) => Text = initialText;

    public string? Text { get; private set; }

    public string? BackupText { get; private set; }

    public int WriteCount { get; private set; }

    public bool FailWrites { get; set; }

    public string Description => "(memory)";

    public string? ReadText() => Text;

    public void WriteText(string text)
    {
        if (FailWrites)
        {
            throw new IOException("書き込みの失敗(テスト)");
        }
        Text = text;
        WriteCount++;
    }

    public string? Backup(string text)
    {
        BackupText = text;
        return "(memory).broken";
    }
}
