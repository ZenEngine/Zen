using System;
using System.Collections.Generic;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Controls.Curves
{
    /// <summary>
    /// カーブ編集 UI が見る唯一の面。具象(シーケンスのチャンネル、パラメータカーブ資産…)はこれを実装し、
    /// UI はキー配列を直接触らない。時刻は tick(<see cref="Rate"/> 基準)、傾きは 値/秒。
    /// <list type="bullet">
    ///   <item>キーは tick 昇順・tick ユニーク。同時刻への追加/移動は既存キーを置き換える(DCC の慣習)。</item>
    ///   <item>変更は <see cref="Changed"/> で通知する(Undo はこの通知の Before/After から組み立てられる)。</item>
    /// </list>
    /// </summary>
    public interface ICurveModel
    {
        TimeRate Rate { get; }

        /// <summary>tick 昇順のキー列(スナップショットではなく現在の並び。列挙中に変更しない)。</summary>
        IReadOnlyList<CurveKey> Keys { get; }

        CurveExtrapolation PreExtrapolation { get; set; }
        CurveExtrapolation PostExtrapolation { get; set; }

        /// <summary>ステップ専用(bool/enum)。true なら補間は常に Constant。</summary>
        bool IsStepOnly { get; }

        /// <summary>重み付きタンジェントを編集できるか(保存先が重みを持てるモデルだけ true。UI はこれで操作を出し分ける)。</summary>
        bool SupportsWeightedTangents => false;

        /// <summary>Id → 現在のインデックス。無ければ -1。</summary>
        int IndexOf(uint keyId);

        bool TryGetKey(uint keyId, out CurveKey key);

        /// <summary>キー追加。同 tick のキーがあれば置き換える(Id は新規)。戻り値 = 新しい Id。</summary>
        uint AddKey(long tick, float value, CurveInterpolation interpolation = CurveInterpolation.Cubic, TangentMode tangentMode = TangentMode.Auto);

        bool RemoveKey(uint keyId);

        /// <summary>
        /// キーの内容を差し替える(tick の移動含む。Id は保つ)。移動先に別キーがあればそれを削除する。
        /// Auto 系モードの傾きは無視され再計算される。無い Id なら false。
        /// </summary>
        bool SetKey(CurveKey key);

        /// <summary>任意時刻(実数 tick)の値。範囲外は外挿規則に従う。キーが無ければ 0。</summary>
        float Evaluate(double tick);

        event Action<CurveChange>? Changed;
    }
}
