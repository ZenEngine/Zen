using System.Text.Json;

namespace ZenManaged;

/// <summary>
/// 自分でスナップショットとハッシュへ書き出す <c>[SimState]</c> の値(Docs/Design/GameVerificationLoop.md §5・StateMachine.md §8)。
/// 値型の制約(number / bool / string / enum / Vector / Quaternion)に収まらない構造(状態機械の構成・キューなど)を、
/// 正準な形で出すための汎用の受け口。どのモジュールも使える。
/// </summary>
public interface ISimStateValue
{
    /// <summary>スナップショットの JSON(<c>game.state</c>)へ <paramref name="name"/> の値として書く。キー順は固定すること。</summary>
    void WriteSimStateJson(Utf8JsonWriter writer, string name);

    /// <summary>ハッシュへ入れる正準な文字列(float はビット列で。<see cref="SimStateFormat.ForHash"/> を使う)。</summary>
    string FormatSimStateForHash();
}

/// <summary><see cref="ISimStateValue"/> の実装が使う、スナップショットと同じ値の書き方。</summary>
public static class SimStateFormat
{
    /// <summary>ハッシュ用の正準な文字列(GameStateSnapshot と同じ規則)。</summary>
    public static string ForHash(object? value) => GameStateSnapshot.FormatValueForHash(value);

    /// <summary>JSON へ値を書く(GameStateSnapshot と同じ規則)。</summary>
    public static void WriteJson(Utf8JsonWriter writer, string name, object? value) => GameStateSnapshot.WriteMemberValue(writer, name, value);
}
