using System;
using System.Collections.Generic;

namespace ZenEditor.Controls.Tracks
{
    /// <summary>
    /// ドープシート上の 1 キー(時刻だけを持つ印)。値はここにはない — 値の編集はカーブエディタの領分で、
    /// トラック領域は「いつ」だけを扱う。<see cref="Id"/> はチャンネル内で安定(並び替えで追える)。
    /// </summary>
    public readonly record struct TrackKey(uint Id, long Tick, string? Label = null)
    {
        public TrackKey WithTick(long tick) => this with { Tick = tick };
    }

    /// <summary>
    /// 区間(セクション)。半開区間 [<see cref="Start"/>, <see cref="End"/>)、長さは 1 tick 以上。
    /// カメラカット・アニメクリップ・可視区間のように「範囲 + 中身(<see cref="Payload"/>)」で表せるものの共通形。
    /// </summary>
    public readonly record struct TrackSection(uint Id, long Start, long End, string? Label = null, object? Payload = null)
    {
        public long Length => End - Start;
        public bool Contains(long tick) => tick >= Start && tick < End;
        public TrackSection WithRange(long start, long end) => this with { Start = start, End = end };
    }

    public enum TrackChangeKind : byte
    {
        KeyAdded,
        KeyRemoved,
        KeyChanged,
        SectionAdded,
        SectionRemoved,
        SectionChanged,
        /// <summary>一括変更。全体を読み直す。</summary>
        Reset,
    }

    /// <summary>チャンネルの変更通知(Before/After は Undo の材料)。</summary>
    public readonly record struct TrackChange(
        TrackChangeKind Kind,
        TrackKey? KeyBefore = null,
        TrackKey? KeyAfter = null,
        TrackSection? SectionBefore = null,
        TrackSection? SectionAfter = null)
    {
        public static readonly TrackChange Reset = new(TrackChangeKind.Reset);
    }

    /// <summary>
    /// トラック領域が見る「キー列」の契約。tick 昇順(同時刻は挿入順)。
    /// 実装はイベント列(<see cref="EventKeyChannel"/>)や、カーブ束の tick 集合(<see cref="CurveKeyChannel"/>)。
    /// </summary>
    public interface ITrackKeyChannel
    {
        IReadOnlyList<TrackKey> Keys { get; }
        bool TryGetKey(uint id, out TrackKey key);
        /// <summary>追加して Id を返す(0 = 追加できなかった)。</summary>
        uint AddKey(long tick, string? label = null);
        bool RemoveKey(uint id);
        /// <summary>時刻を移す。同時刻の扱い(置換 / 共存)は実装が決める。</summary>
        bool MoveKey(uint id, long tick);
        event Action<TrackChange>? Changed;
    }

    /// <summary>
    /// トラック領域が見る「区間列」の契約。開始 tick 昇順。重なりの可否は実装が決め、
    /// <see cref="MoveSection"/>/<see cref="SetSectionRange"/> は許されない範囲を黙って詰める(呼び出し側は結果を読み直す)。
    /// </summary>
    public interface ITrackSectionChannel
    {
        IReadOnlyList<TrackSection> Sections { get; }
        bool AllowOverlap { get; }
        bool TryGetSection(uint id, out TrackSection section);
        /// <summary>追加して Id を返す(0 = 置き場がない)。</summary>
        uint AddSection(long start, long end, string? label = null, object? payload = null);
        bool RemoveSection(uint id);
        /// <summary>長さを保ったまま開始位置を移す。</summary>
        bool MoveSection(uint id, long start);
        /// <summary>両端を置き直す(リサイズ)。</summary>
        bool SetSectionRange(uint id, long start, long end);
        /// <summary>ラベル/中身を置き換える(範囲は <see cref="SetSectionRange"/> の規則で詰める)。</summary>
        bool SetSection(TrackSection section);
        event Action<TrackChange>? Changed;
    }
}
