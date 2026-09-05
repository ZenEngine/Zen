using System;
using System.Collections.Generic;

namespace ZenEditor.Controls.Tracks
{
    /// <summary>値欄の入力の形。</summary>
    public enum ChannelValueKind
    {
        /// <summary>数値(ホットテキスト: クリックで入力、ドラッグでスクラブ)。</summary>
        Number,
        /// <summary>bool(クリックで On/Off)。値は 0 / 1。</summary>
        Toggle,
        /// <summary>列挙(クリックで項目を選ぶ)。値は <see cref="ChannelValueInfo.ChoiceValues"/> のいずれか。</summary>
        Choice,
    }

    /// <summary>見出し列の値欄 1 つぶんの情報(行の 1 チャンネル)。</summary>
    public readonly record struct ChannelValueInfo(
        string Name,
        double Value,
        ChannelKeyState State,
        int ColorIndex = -1,
        string FormatString = "0.###",
        double Increment = 0.01,
        ChannelValueKind Kind = ChannelValueKind.Number,
        IReadOnlyList<string>? ChoiceNames = null,
        IReadOnlyList<double>? ChoiceValues = null);

    /// <summary>
    /// <see cref="TrackValueColumn"/> が値欄を組むための契約。行 → チャンネル列(再生ヘッド位置での値とキー状態)と、
    /// 値欄からの書き込み(その時刻のキーを打つ / 更新する)。ホスト(シーケンサーのドキュメント)が実装する。
    /// </summary>
    public interface IChannelValueSource
    {
        /// <summary>この行に並べるチャンネル(空 = 値欄なし)。再生ヘッド位置で評価した値を返す。</summary>
        IReadOnlyList<ChannelValueInfo> ChannelsOf(TrackRow row, long playhead);

        /// <summary>1 回の編集の開始(スクラブ / 入力)。ホストは Undo の括りを開く。</summary>
        void BeginChannelEdit(TrackRow row, int channel);

        /// <summary>値の書き込み(スクラブ中は連続して呼ばれる)。ホストは再生ヘッド位置のキーを打つ / 更新する。</summary>
        void SetChannelValue(TrackRow row, int channel, long playhead, double value);

        /// <summary>1 回の編集の終了。ホストは Undo の括りを閉じる。</summary>
        void EndChannelEdit(TrackRow row, int channel);

        /// <summary>キーマークのクリック: この時刻にキーがあれば消し、無ければ現在値で打つ。</summary>
        void ToggleChannelKey(TrackRow row, int channel, long playhead);

        /// <summary>値やキー状態が変わった(列が表示を更新する)。</summary>
        event Action? ValuesChanged;
    }
}
