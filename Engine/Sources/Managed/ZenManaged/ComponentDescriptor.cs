using System.Text.Json;

namespace ZenManaged;

/// <summary>[Update] メソッド 1 個の登録記述(位相 + 静的呼び出しデリゲート)。</summary>
public readonly struct ComponentUpdate
{
    public required UpdatePhase Phase { get; init; }

    /// <summary>型ごとの静的デリゲート(生成コード=downcast 直呼び。インスタンスごとに作らない)。</summary>
    public required Action<Component, TickContext> Invoke { get; init; }
}

/// <summary>
/// managed コンポーネント型 1 個の実行時記述(生成コードが正、reflection はフォールバック)。
///
/// ランタイムパス(生成/適用/schema 出力/Update 登録)を .NET reflection から切り離すための単一の継ぎ目:
/// 通常は source generator(ZenManaged.SourceGen)が型ごとの静的コードを
/// <c>ZenManaged.Generated.ComponentRegistration.CreateDescriptors()</c> として焼き、ScriptHost はそれを
/// 辞書に載せるだけになる(NativeAOT/トリミング互換)。generator 未適用のアセンブリだけ
/// <see cref="ReflectionScriptSupport.CreateDescriptor"/> が同じ形へ包む(警告付き)。
/// </summary>
public sealed class ComponentDescriptor
{
    /// <summary>型の完全名(attach の identity。エディタ schema の型名と一致)。</summary>
    public required string TypeName { get; init; }

    /// <summary>既定構築(new T())。</summary>
    public required Func<Component> Create { get; init; }

    /// <summary>
    /// ZTBS bag(TaggedBinary.Parse の結果)を public フィールド/プロパティへ適用する。
    /// 変換不能な値は無視(既定のまま)= reflection 版 Convert と同一意味論。
    /// </summary>
    public required Action<Component, Dictionary<string, object?>> Apply { get; init; }

    /// <summary>
    /// **参照だけの結び直し**: bag の中で <c>target</c>(Entity ハンドル)を指しているコンポーネント参照のうち、インスタンス側の
    /// 対応するスロットが今「生きた相手を持っていない」(null / 消えた相手)ものだけを引き直す。参照以外の値・別の Entity を指す
    /// 参照・生きた相手を持つスロットは触らない(実行中にスクリプトが書き換えた値を blob の値へ戻さない)。
    /// 構造体の中・配列/List の要素まで降りる。配列/List は要素数が blob と同じときだけ、同じ位置のスロットを対象にする
    /// (実行中に組み替えられた並びには対応が取れないので触らない)。
    /// null = 旧い生成コード(ScriptHost が reflection 版で代替する)。
    /// </summary>
    public Action<Component, Dictionary<string, object?>, ulong>? Rebind { get; init; }

    /// <summary>
    /// hard 参照(無印のアセット型 <c>ResCurveFloat</c> 等のフィールド。構造体の中・配列/List の要素を含む)の guid を集める。
    /// ScriptHost が値の適用ごとに呼び、native のアンカーへ渡して自動ロード + ピンする。null = この型は hard 参照を持たない。
    /// </summary>
    public Action<Component, List<ResourceRef>>? CollectHardRefs { get; init; }

    /// <summary>この型の schema record(JSON v1 の 1 オブジェクト)を書く。既定値は new T() から読む。</summary>
    public required Action<Utf8JsonWriter> WriteSchemaRecord { get; init; }

    /// <summary>
    /// この型が参照する enum / ユーザー struct の schema record(完全名, writer)。
    /// SchemaWriter が完全名で重複排除して後置出力する。
    /// </summary>
    public required IReadOnlyList<KeyValuePair<string, Action<Utf8JsonWriter>>> SchemaReferencedTypes { get; init; }

    /// <summary>
    /// [Update] 登録(位相ごとに最大 1 つ・空=毎フレーム処理なし)。ScriptHost がインスタンス生成時に
    /// tick リストへ登録し、detach で外す(登録制=Update を持たない型のディスパッチコストはゼロ)。
    /// </summary>
    public IReadOnlyList<ComponentUpdate> Updates { get; init; } = [];

    /// <summary>
    /// [RequireComponent&lt;T&gt;] の T 一覧(基底クラスの宣言を含む集約済み)。ScriptHost が
    /// OnAddedToWorld の**前**に不足分を自動追加する(native 型は registry 経由・managed 型はアンカー経由。
    /// C++ 側の ZNCLASS(RequireComponent) と同じ意味論)。
    /// </summary>
    public IReadOnlyList<Type> RequiredComponents { get; init; } = [];

    /// <summary>[FormerName] の旧名(保存済みの旧名をこの型へ読み替える)。</summary>
    public IReadOnlyList<string> FormerNames { get; init; } = [];
}

/// <summary>
/// ZTBS bag の値 → C# 値の変換ヘルパ(生成コードと reflection フォールバックの共通実装)。
/// 意味論: 型不一致は「失敗」(呼び出し側が既定値を保つ)。数値の許容は
/// float←float/double/long、double←double/float/long、int/long←long、enum←long。
/// </summary>
public static class TaggedConvert
{
    public static bool TryGetFloat(object? value, out float result)
    {
        switch (value)
        {
            case float f: result = f; return true;
            case double d: result = (float)d; return true;
            case long l: result = l; return true;
            default: result = 0.0f; return false;
        }
    }

    public static bool TryGetDouble(object? value, out double result)
    {
        switch (value)
        {
            case double d: result = d; return true;
            case float f: result = f; return true;
            case long l: result = l; return true;
            default: result = 0.0; return false;
        }
    }

    public static bool TryGetInt(object? value, out int result)
    {
        if (value is long l) { result = (int)l; return true; }
        result = 0;
        return false;
    }

    public static bool TryGetLong(object? value, out long result)
    {
        if (value is long l) { result = l; return true; }
        result = 0;
        return false;
    }

    public static bool TryGetBool(object? value, out bool result)
    {
        if (value is bool b) { result = b; return true; }
        result = false;
        return false;
    }

    public static bool TryGetString(object? value, out string result)
    {
        if (value is string s) { result = s; return true; }
        result = string.Empty;
        return false;
    }

    public static bool TryGetVector3(object? value, out System.Numerics.Vector3 result)
    {
        if (value is Dictionary<string, object?> bag)
        {
            result = new System.Numerics.Vector3(GetBagFloat(bag, "_x"), GetBagFloat(bag, "_y"), GetBagFloat(bag, "_z"));
            return true;
        }
        result = default;
        return false;
    }

    public static bool TryGetQuaternion(object? value, out System.Numerics.Quaternion result)
    {
        if (value is Dictionary<string, object?> bag)
        {
            result = new System.Numerics.Quaternion(
                GetBagFloat(bag, "_x"), GetBagFloat(bag, "_y"), GetBagFloat(bag, "_z"), GetBagFloat(bag, "_w"));
            return true;
        }
        result = System.Numerics.Quaternion.Identity;
        return false;
    }

    public static bool TryGetColor(object? value, out Color result)
    {
        if (value is Dictionary<string, object?> bag)
        {
            result = new Color(GetBagFloat(bag, "_r"), GetBagFloat(bag, "_g"), GetBagFloat(bag, "_b"), GetBagFloat(bag, "_a"));
            return true;
        }
        result = default;
        return false;
    }

    /// <summary>
    /// コンポーネント参照(C++ の <c>TComponentHandle&lt;T&gt;</c> に対応する、<c>LightComponent</c> のような型のフィールド)。
    /// 値が参照として届いていれば true(= フィールドへ代入する)。相手が居ない / 型が合わない場合は <c>null</c> を代入する
    /// (前の値を引きずらない)。native は <see cref="Entity.GetComponent{T}"/> と同じ多相一致、managed スクリプトは
    /// 取り付け済みインスタンス(相手のスクリプトがまだ取り付いていなければ null = 後から届く再適用で入る)。
    /// </summary>
    public static bool TryGetComponent<T>(object? value, out T? result) where T : Component
    {
        if (value is TaggedObjectRef reference)
        {
            result = Resolve<T>(reference);
            return true;
        }
        result = null;
        return false;
    }

    /// <summary>
    /// 参照値 → コンポーネント。**個体(serial)が届いていればその個体**(同じ Entity に同型が複数あっても取り違えない。
    /// もう付いていない / 型が合わないなら null)。serial が無い値(旧い送り手)だけ「その型の最初の 1 個」。
    /// </summary>
    internal static T? Resolve<T>(TaggedObjectRef reference) where T : Component
    {
        if (reference.Entity == 0)
        {
            return null;
        }
        var entity = new Entity(reference.Entity);
        return reference.Component != 0 ? entity.GetComponent<T>(reference.Component) : entity.GetComponent<T>();
    }

    /// <summary>
    /// 参照スロット 1 個の結び直し(<see cref="ComponentDescriptor.Rebind"/> の最小単位)。値が <paramref name="target"/> を指す参照で、
    /// スロットが生きた相手を持っておらず、相手が今は引けるときだけ代入して true。
    /// </summary>
    public static bool RebindComponent<T>(object? value, ulong target, ref T? slot) where T : Component
    {
        if (slot.IsAlive() || value is not TaggedObjectRef reference || reference.Entity != target || target == 0)
        {
            return false;
        }
        if (Resolve<T>(reference) is not { } resolved)
        {
            return false;
        }
        slot = resolved;
        return true;
    }

    /// <summary>Entity 参照(C++ の <c>EntityHandle</c> に対応する <see cref="Entity"/> 型のフィールド)。</summary>
    public static bool TryGetEntity(object? value, out Entity result)
    {
        if (value is TaggedObjectRef reference)
        {
            result = new Entity(reference.Entity);
            return true;
        }
        result = default;
        return false;
    }

    public static bool TryGetResourceRef(object? value, out ResourceRef result)
    {
        // ZTFS v2: 参照は専用 wire 種別で届き、bag には型付き ResourceRef が載る。
        if (value is ResourceRef reference)
        {
            result = reference;
            return true;
        }
        result = default;
        return false;
    }

    /// <summary>型付き <see cref="ResourceId{T}"/> 版(wire は型なし版と同一の ResourceRef 16B)。</summary>
    /// <summary>hard 参照の値(無印のアセット型)を wire の ResourceRef から組み立てる。</summary>
    public static bool TryGetResource<T>(object? value, out T result) where T : struct, IResourceRef<T>
    {
        if (value is ResourceRef reference)
        {
            result = T.FromIds(reference.Low, reference.High);
            return true;
        }
        result = default;
        return false;
    }

    /// <summary>hard 参照の収集(生成コード用。未設定は数えない)。</summary>
    public static void AddHardRef<T>(List<ResourceRef> output, T value) where T : struct, IResourceRef<T>
    {
        if (value.Low != 0 || value.High != 0)
        {
            output.Add(new ResourceRef { Low = value.Low, High = value.High });
        }
    }

    public static bool TryGetResourceId<T>(object? value, out ResourceId<T> result) where T : IResourceType
    {
        if (value is ResourceRef reference)
        {
            result = new ResourceId<T>(reference.Low, reference.High);
            return true;
        }
        result = default;
        return false;
    }

    /// <summary>ネスト値(struct)の bag 取り出し(生成コードの struct 読みで使う)。</summary>
    public static Dictionary<string, object?>? AsBag(object? value) => value as Dictionary<string, object?>;

    /// <summary>配列/List 値の取り出し(生成コードの要素ループで使う)。</summary>
    public static List<object?>? AsList(object? value) => value as List<object?>;

    public static float GetBagFloat(Dictionary<string, object?> bag, string name)
        => bag.TryGetValue(name, out object? value)
            ? value switch { float f => f, double d => (float)d, long l => l, _ => 0.0f }
            : 0.0f;

    public static ulong GetBagULong(Dictionary<string, object?> bag, string name)
        => bag.TryGetValue(name, out object? value) && value is ulong u ? u : 0UL;
}
