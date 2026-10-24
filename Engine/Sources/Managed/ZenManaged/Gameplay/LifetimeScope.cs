namespace ZenManaged;

/// <summary>
/// 取り消しスコープ(Docs/Design/GameFramework.md §5)。「取得したものを、終了時に逆順で必ず解放する」入れ物。
/// GameSession・Possession がそれぞれ 1 つ持ち、途中終了(Play 停止・参加者の離脱・Body の消失)で
/// 何を取り消すかをここに集める。汎用の初期化状態機械(InitState)の代わりに置く最小の契約。
///
/// <para>契約:</para>
/// <list type="bullet">
/// <item>解放は登録の逆順(LIFO)。子スコープも登録順の 1 項目として扱う。</item>
/// <item>解放中の例外はログして続行する(1 つの失敗で残りの後始末を止めない)。</item>
/// <item><b>終了済みのスコープへの登録は即座に解放する</b>(戻り値 false)。await の後で取得したものを
///   「もう終わっていた」スコープへ積んでも漏れない=ロード途中で終了したときの取りこぼしを構造的に防ぐ。</item>
/// <item>子を先に Dispose した場合は親の一覧から外れる(Possess の付け替えで一覧が伸び続けない)。</item>
/// </list>
/// ゲームスレッド専用(ZnTask と同じ)。
/// </summary>
public sealed class LifetimeScope : IDisposable
{
    private readonly List<Entry> _entries = new();
    private LifetimeScope? _parent;
    private bool _disposing;

    private readonly struct Entry
    {
        public readonly string Label;
        public readonly Action? Release;
        public readonly LifetimeScope? Child;

        public Entry(string label, Action? release, LifetimeScope? child)
        {
            Label = label;
            Release = release;
            Child = child;
        }
    }

    public LifetimeScope(string name) => Name = name;

    /// <summary>診断用の名前(ログに出る)。</summary>
    public string Name { get; }

    /// <summary>Dispose が始まった(以後の登録は即時解放)。</summary>
    public bool IsDisposed { get; private set; }

    /// <summary>登録済みの項目数(テスト/診断用)。</summary>
    public int Count => _entries.Count;

    /// <summary>
    /// 終了時に呼ぶ解放処理を積む。スコープが既に終了していれば**その場で解放して false**
    /// (呼び出し側は「取得は無効になった」と扱う)。
    /// </summary>
    public bool Defer(string label, Action release)
    {
        ArgumentNullException.ThrowIfNull(release);
        if (IsDisposed)
        {
            RunRelease(label, release);
            return false;
        }
        _entries.Add(new Entry(label, release, null));
        return true;
    }

    /// <summary>
    /// 子スコープを作る(親の終了で一緒に終了する)。親が既に終了していれば、終了済みの子を返す
    /// (子への登録は即時解放される=呼び出し側に分岐を書かせない)。
    /// </summary>
    public LifetimeScope CreateChild(string name)
    {
        var child = new LifetimeScope(name);
        if (IsDisposed)
        {
            child.IsDisposed = true;
            return child;
        }
        child._parent = this;
        _entries.Add(new Entry(name, null, child));
        return child;
    }

    /// <summary>登録の逆順で全部解放する(冪等)。</summary>
    public void Dispose()
    {
        if (IsDisposed)
        {
            return;
        }
        IsDisposed = true;
        _disposing = true;
        // 解放中に同じスコープへ積まれたものは IsDisposed=true なので即時解放され、一覧は伸びない。
        for (int i = _entries.Count - 1; i >= 0; --i)
        {
            Entry entry = _entries[i];
            if (entry.Child != null)
            {
                entry.Child.Dispose();
            }
            else if (entry.Release != null)
            {
                RunRelease(entry.Label, entry.Release);
            }
        }
        _entries.Clear();
        _disposing = false;
        LifetimeScope? parent = _parent;
        _parent = null;
        parent?.RemoveChild(this);
    }

    private void RemoveChild(LifetimeScope child)
    {
        if (_disposing)
        {
            return; // 親の Dispose ループ中(最後に一覧ごと捨てる)
        }
        for (int i = _entries.Count - 1; i >= 0; --i)
        {
            if (ReferenceEquals(_entries[i].Child, child))
            {
                _entries.RemoveAt(i);
                return;
            }
        }
    }

    private void RunRelease(string label, Action release)
    {
        try
        {
            release();
        }
        catch (Exception e)
        {
            Native.LogError($"LifetimeScope '{Name}': 解放 '{label}' が例外を投げました: {e}");
        }
    }

    public override string ToString() => $"LifetimeScope({Name}, {_entries.Count} items{(IsDisposed ? ", disposed" : "")})";
}
