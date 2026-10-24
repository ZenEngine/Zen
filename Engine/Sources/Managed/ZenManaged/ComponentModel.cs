namespace ZenManaged;

/// <summary>
/// managed コンポーネントの登録マーカー(明示 opt-in)。<see cref="Component"/> 派生の
/// public・非抽象・非ネストクラスに付けると、source generator が descriptor
/// (生成/プロパティ適用/schema/Update 登録)を焼き、エディタから attach 可能になる。
/// 属性なしの Component 派生は登録されない(generator が警告を出す)。
/// </summary>
[AttributeUsage(AttributeTargets.Class, Inherited = false)]
public sealed class ComponentAttribute : Attribute
{
}

/// <summary>
/// エディタの「コンポーネントを追加」に出す(opt-in。C++ の <c>ZNCLASS(AddComponentMenu = "…")</c>、Unity の同名属性と同じ)。
/// パスは "カテゴリ/…/表示名"('/' 区切り。末尾が表示名)。<see cref="ComponentAttribute"/> と併用する。
/// 付いていない <c>[Component]</c> は登録はされるがメニューには出ない(基底・内部用・RequireComponent の自動追加専用)。
/// </summary>
/// <summary>
/// 旧名(Docs/Design/ScriptData.md §3・UserSettings.md §3.1)。改名したスクリプト型に付けると、保存済みの旧名(スクリプトのアンカー・
/// 型参照・ScriptData アセットの型名)が新しい型へ読み替えられる。ユーザー設定の型(旧い完全名 → 旧いセクション名)と、
/// ユーザー設定のプロパティ(旧いキー名)にも付けられる。改名と同じ変更で付けること(書き忘れると参照・値が切れる)。
/// 複数可。旧名で見つかったものは再保存で新名に置き換わる。
/// </summary>
[AttributeUsage(AttributeTargets.Class | AttributeTargets.Property, Inherited = false, AllowMultiple = true)]
public sealed class FormerNameAttribute : Attribute
{
    public FormerNameAttribute(string name)
    {
        Name = name;
    }

    /// <summary>旧名(改名前の完全名)。</summary>
    public string Name { get; }
}

[AttributeUsage(AttributeTargets.Class, Inherited = false)]
public sealed class AddComponentMenuAttribute : Attribute
{
    public AddComponentMenuAttribute(string menuPath)
    {
        MenuPath = menuPath;
    }

    public string MenuPath { get; }
}

/// <summary>
/// このコンポーネントが必要とするコンポーネントの宣言(C++ の <c>ZNCLASS(RequireComponent = X)</c> と
/// 同じ意味論)。attach 時、エンティティに T が不足していれば**先に**自動追加される。
/// T は統一 Component 契約でどちらの backend でもよい——生成 native ラッパー型
/// (例: <c>[RequireComponent&lt;TransformComponent&gt;]</c>)も、別の managed スクリプト型も指せる。
/// 基底クラスの宣言は派生へ継承される(source generator が基底チェーンを集約)。
/// </summary>
[AttributeUsage(AttributeTargets.Class, AllowMultiple = true, Inherited = false)]
public sealed class RequireComponentAttribute<T> : Attribute where T : Component
{
}

/// <summary>
/// native(C++)コンポーネントの生成ラッパー(NativeComponents.g.cs)のマーカー。
/// ZenComponentGen が付与し、source generator はこの属性を持つ Component 派生を
/// スクリプト登録の対象外にする(ZENSG002 を出さない)。手書きコードには付けない。
/// </summary>
[AttributeUsage(AttributeTargets.Class, Inherited = false)]
public sealed class GeneratedNativeComponentAttribute : Attribute
{
}

/// <summary>
/// 毎フレーム呼び出しの位相(managed pump の 3 位相。<see cref="ZnTaskPhase"/> と同じ意味論)。
/// C++ 側 TickGroup へは Update/FixedStep=TickGroup::Update 内、PreRender=TickGroup::PreRender で対応する。
/// </summary>
public enum UpdatePhase : byte
{
    /// <summary>毎フレーム(可変 dt)。</summary>
    Update = 0,

    /// <summary>固定ステップ(既定 1/60 秒。managed 側アキュムレータ・Update より先)。</summary>
    FixedStep = 1,

    /// <summary>描画発行直前(カメラ追従等の最終調整用)。</summary>
    PreRender = 2,
}

/// <summary>
/// 毎フレーム処理の Scheduler 登録(<c>[Update(UpdatePhase.FixedStep)] void Step(in TickContext ctx)</c>)。
/// 仮想 OnUpdate は存在しない: Update を持たない型はディスパッチコストが完全にゼロになる。
/// シグネチャは <c>void メソッド名(in TickContext)</c>(名前は自由)。位相ごとに最大 1 つ。
/// **play 中のみ**呼ばれる。private メソッドに付ける場合はクラスを partial にする
/// (generator が同クラスへ呼び出しサンクを生成する)。
/// </summary>
[AttributeUsage(AttributeTargets.Method)]
public sealed class UpdateAttribute : Attribute
{
    public UpdatePhase Phase { get; }

    public UpdateAttribute(UpdatePhase phase = UpdatePhase.Update) => Phase = phase;
}

/// <summary>
/// [Update] メソッドに渡るフレーム文脈。時刻の残り(TotalSeconds 等)は <see cref="ZTime"/> から読む。
/// </summary>
public readonly struct TickContext
{
    /// <summary>この呼び出しの経過秒(FixedStep 位相では固定 dt)。</summary>
    public required float DeltaSeconds { get; init; }

    /// <summary>フレーム番号(<see cref="ZTime.FrameNumber"/> と同値)。</summary>
    public required ulong FrameNumber { get; init; }
}
