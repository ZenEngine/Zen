using System.Collections.Generic;
using ZenEditor.Sequence;

namespace ZenEditor.SequenceEditor.Document
{
    /// <summary>列挙の項目(表示名と値)。</summary>
    public readonly record struct SequenceEnumEntry(string Name, long Value);

    /// <summary>バインディング先のエンティティがアクティブなレベルで引けるか。</summary>
    public enum SequenceBindingState
    {
        /// <summary>レベルが開いていない等で判定できない。</summary>
        Unknown,
        Found,
        /// <summary>レベルは開いているが、ヒントのエンティティが無い(削除 / 別レベル)。</summary>
        NotFound,
    }

    /// <summary>
    /// ドキュメントが「今のレベル」と「スキーマ」を見るための窓口(VM が実装)。
    /// <list type="bullet">
    ///   <item><see cref="TryReadCurrent"/>: バインディング先エンティティがレベル上で今持っている値(キーが無いチャンネルの表示と、
    ///   キーを打つときの初期値)。Transform の回転はオイラー角(度・ZXY)へ変換して返す。</item>
    ///   <item><see cref="EnumEntries"/>: Property トラックのフィールドが列挙なら項目一覧(値欄のドロップダウン)。</item>
    /// </list>
    /// </summary>
    public interface ISequenceValueContext
    {
        /// <summary>Possessable の解決状態(Spawnable は常に Found)。</summary>
        SequenceBindingState ResolveBinding(SequenceBinding binding);

        /// <summary>Transform トラックの現在値(9 成分: 位置 xyz / 回転オイラー角 xyz(度) / スケール xyz)。取れなければ false。</summary>
        bool TryReadCurrentTransform(SequenceBinding binding, out double[] values);

        /// <summary>Property トラックの現在値(チャンネル数ぶん)。取れなければ false。</summary>
        bool TryReadCurrent(SequenceBinding binding, SequencePropertyTrack track, out double[] values);

        /// <summary>フィールドが列挙なら項目一覧、そうでなければ null。</summary>
        IReadOnlyList<SequenceEnumEntry>? EnumEntries(SequencePropertyTrack track);
    }
}
