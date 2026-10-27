namespace ZenManaged;

/// <summary>
/// ゲームの参加者(Docs/Design/GameFramework.md §3)。識別と「Body が替わっても残る状態」を持つ。
///
/// <para>参加者と「この端末で操作する人」は別の概念:</para>
/// <list type="bullet">
/// <item>参加者は Body が無くても存在する(死亡中・観戦中・ロード中)。</item>
/// <item>ローカル操作者(入力デバイスとビューポート)は native の <c>PlayerInputRegistry</c> が持ち、
///   ここは番号(<see cref="LocalPlayerIndex"/>)で指すだけ。-1 = ローカル操作者を持たない参加者(AI・将来のリモート)。</item>
/// </list>
/// 操作する Body の付け替えは <see cref="GameSession.Possess"/> だけが行う(このクラスは結果を読むだけ)。
/// 寿命は所属する <see cref="GameSession"/> 以下(Play 停止で消える。セーブ・プロフィールはここに置かない)。
/// </summary>
public sealed class Participant
{
    private readonly TypedStateStore _state = new();

    internal Participant(GameSession session, int id, string name, int localPlayerIndex)
    {
        Session = session;
        Id = id;
        Name = name;
        LocalPlayerIndex = localPlayerIndex;
    }

    public GameSession Session { get; }

    /// <summary>セッション内で一意の番号(追加順・再利用しない)。</summary>
    public int Id { get; }

    public string Name { get; }

    /// <summary>ローカル操作者の番号(PlayerInputRegistry / Camera の View と同じ番号空間)。-1 = 持たない。</summary>
    public int LocalPlayerIndex { get; }

    public bool IsLocal => LocalPlayerIndex >= 0;

    /// <summary>今操作している Body(無ければ IsValid=false)。変更は <see cref="GameSession.Possess"/> / <see cref="GameSession.Release"/>。</summary>
    public Entity Body => Possession?.Body ?? default;

    public bool HasBody => Possession != null;

    /// <summary>セッションが続いていて、この参加者がまだ離脱していないか。await の後はこれを確かめてから触る。</summary>
    public bool IsActive => !Removed && Session.IsActive;

    internal bool Removed { get; set; }

    internal PossessionRecord? Possession { get; set; }

    /// <summary>操作権とは別に積んでいる入力(<see cref="GameSession.AttachInput"/>)。解放はそれぞれのスコープが持つ。</summary>
    internal List<InputAttachmentRecord> InputAttachments { get; } = new();

    /// <summary>entity の入力文脈を、操作権とは別にこの参加者へ積んでいるか。</summary>
    public bool HasAttachedInput(Entity entity)
    {
        foreach (InputAttachmentRecord record in InputAttachments)
        {
            if (record.Entity.Equals(entity))
            {
                return true;
            }
        }
        return false;
    }

    /// <summary>
    /// 参加者ごとの状態(スコア・所持品など)。型ごとに 1 個を遅延生成して返す。Body の死亡・乗り換えでは消えない。
    /// ゲームアセンブリの型もここに置けるが、ホットリロードでは破棄される(旧アセンブリを掴まないため)。
    /// </summary>
    public T GetState<T>() where T : class, new() => _state.Get<T>();

    /// <summary>状態を持っているか(生成はしない)。</summary>
    public bool TryGetState<T>(out T? state) where T : class => _state.TryGet(out state);

    /// <summary>ホットリロード前: 回収対象アセンブリの型の状態を捨てる。</summary>
    internal void DropCollectibleState() => _state.DropCollectible();

    public override string ToString() => $"Participant({Id}:{Name}, local={LocalPlayerIndex}, body={Body})";
}

/// <summary>操作権とは別に積んだ入力 1 件(参加者 → Entity の PlayerInputComponent)。解放はスコープが持つ。</summary>
internal sealed class InputAttachmentRecord
{
    public InputAttachmentRecord(Entity entity, LifetimeScope scope)
    {
        Entity = entity;
        Scope = scope;
    }

    public Entity Entity { get; }
    public LifetimeScope Scope { get; }
}

/// <summary>1 件の操作権(参加者 → Body)。解放はスコープが持つ。</summary>
internal sealed class PossessionRecord
{
    public PossessionRecord(Participant participant, Entity body, Entity camera, LifetimeScope scope)
    {
        Participant = participant;
        Body = body;
        Camera = camera;
        Scope = scope;
    }

    public Participant Participant { get; }
    public Entity Body { get; }
    public Entity Camera { get; } // 追従させた CameraComponent の Entity(無ければ default)
    public LifetimeScope Scope { get; }
}
