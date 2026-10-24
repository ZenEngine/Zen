namespace ZenManaged;

/// <summary>
/// C# のクラスで形(<see cref="ZnPropertyAttribute"/> フィールドと既定値)を決めるデータの基底(Docs/Design/ScriptData.md §4)。
/// 値はアセット(型 <c>Zen.ScriptData</c>)に入り、エディタで作って編集し、cook を通ってランタイムで読まれる。
///
/// <para>
/// **登録は継承で決まる**: public・非抽象・非ネストの派生は全部登録される(属性は要らない)。作れない基底は abstract にする。
/// エディタの作成メニューに出すかは <see cref="CreateMenuAttribute"/>(opt-in)。フィールドは [ZnProperty] のものだけで、
/// Entity / コンポーネント参照はアセットに入らないので使えない(生成器のエラー)。
/// </para>
///
/// <para>
/// 読み込んだインスタンスは**アセットごとに 1 個を共有し、読み取り専用として扱う**(実行中に書き換えない。可変の状態は
/// ランタイムの側に持つ)。クラスはランタイムだけが読み込み、エディタはスクリプト型 schema から形を知る。
/// </para>
/// </summary>
[SubclassRoot]
public abstract class ScriptData
{
}

/// <summary>
/// ScriptData のクラスをエディタの作成メニューに出す(opt-in。<see cref="AddComponentMenuAttribute"/> と同じ流儀)。
/// パスは "カテゴリ/…/表示名"。無印の ScriptData 派生は登録はされるがメニューには出ない(型を選ぶ作成画面では選べる)。
/// </summary>
[AttributeUsage(AttributeTargets.Class, Inherited = false)]
public sealed class CreateMenuAttribute : Attribute
{
    public CreateMenuAttribute(string menuPath)
    {
        MenuPath = menuPath;
    }

    public string MenuPath { get; }
}

/// <summary>
/// ScriptData アセットへの参照(<typeparamref name="T"/> の派生の ScriptData だけを指す)。<c>[ZnProperty]</c> で保存でき、
/// 値はアセットの Guid(エディタではアセットピッカー)。
/// </summary>
public readonly struct ScriptDataRef<T> : IEquatable<ScriptDataRef<T>> where T : ScriptData
{
    public ScriptDataRef(ulong low, ulong high)
    {
        Low = low;
        High = high;
    }

    public ulong Low { get; }
    public ulong High { get; }
    public bool IsValid => Low != 0 || High != 0;

    /// <summary>型を落とした低レベルハンドル。</summary>
    public ResourceRef Untyped => new() { Low = Low, High = High };

    public ResourceState GetState() => Untyped.GetState();

    /// <summary>
    /// 読み込み済みのインスタンスを返す(未ロード・型が合わない・型が見つからない = null)。アセットごとに共有するので
    /// 書き換えないこと。ロードを待つなら <see cref="LoadAsync"/>。
    /// </summary>
    public T? Load() => ScriptDataLoader.Load(Untyped) as T;

    /// <summary>ロードを待ってから <see cref="Load"/> する(呼び出し元スクリプトの寿命キャンセルに従う)。</summary>
    public async ZnTask<T?> LoadAsync()
    {
        if (!IsValid)
        {
            return null;
        }
        if (GetState() != ResourceState.Ready)
        {
            await Untyped.LoadAsync();
        }
        return Load();
    }

    public bool Equals(ScriptDataRef<T> other) => Low == other.Low && High == other.High;
    public override bool Equals(object? obj) => obj is ScriptDataRef<T> other && Equals(other);
    public override int GetHashCode() => HashCode.Combine(Low, High);
    public override string ToString() => $"ScriptDataRef<{typeof(T).Name}>({High:x16}{Low:x16})";
}

/// <summary>
/// ScriptData アセットのインスタンス化(native の ResScriptData から型名と値を受け取り、型の解決表で作って値を適用する)。
/// アセットごとに 1 インスタンスをキャッシュする(Play 開始のたびに捨てる=編集した値は次の Play から効く)。ゲームスレッド専用。
/// </summary>
internal static class ScriptDataLoader
{
    private static readonly Dictionary<(ulong Low, ulong High), ScriptData> _cache = new();

    internal static unsafe ScriptData? Load(ResourceRef asset)
    {
        if (!asset.IsValid)
        {
            return null;
        }
        if (_cache.TryGetValue((asset.Low, asset.High), out ScriptData? cached))
        {
            return cached;
        }
        if (Native.Api.ScriptDataGetInfo == null || Native.Api.ScriptDataCopy == null)
        {
            return null;
        }
        int typeNameLength = 0;
        int valuesLength = 0;
        if (Native.Api.ScriptDataGetInfo(asset.Low, asset.High, &typeNameLength, &valuesLength) == 0)
        {
            return null; // 未ロード / ScriptData ではない
        }
        byte[] typeName = new byte[typeNameLength];
        byte[] values = new byte[valuesLength];
        fixed (byte* name = typeName)
        fixed (byte* bytes = values)
        {
            if (Native.Api.ScriptDataCopy(asset.Low, asset.High, name, typeNameLength, bytes, valuesLength) == 0)
            {
                return null;
            }
        }
        string typeNameText = System.Text.Encoding.UTF8.GetString(typeName);
        if (ScriptTypes.Resolve(typeNameText) is not { Create: { } create, Apply: { } apply } entry
            || !typeof(ScriptData).IsAssignableFrom(entry.Type))
        {
            Native.LogWarning($"ScriptData {asset}: 型 {typeNameText} を作れません(型が無い・ScriptData の派生ではない・抽象)");
            return null;
        }
        var instance = (ScriptData)create();
        if (values.Length > 0)
        {
            if (TaggedBinary.Parse(values) is not { } bag)
            {
                Native.LogWarning($"ScriptData {asset}: 値(ZTFS)を読めません。既定値のまま使います");
            }
            else
            {
                apply(instance, bag);
            }
        }
        _cache[(asset.Low, asset.High)] = instance;
        return instance;
    }

    /// <summary>ゲームアセンブリのアンロード前: ゲーム側の型のインスタンスを捨てる(次の Load で作り直す)。</summary>
    internal static void DropCollectible()
    {
        List<(ulong, ulong)>? drop = null;
        foreach ((var key, ScriptData value) in _cache)
        {
            if (value.GetType().Assembly.IsCollectible)
            {
                (drop ??= new()).Add(key);
            }
        }
        if (drop != null)
        {
            foreach ((ulong, ulong) key in drop)
            {
                _cache.Remove(key);
            }
        }
    }

    /// <summary>全部捨てる(shutdown)。</summary>
    internal static void Clear() => _cache.Clear();
}
