using System;

namespace ZenEditor.Controls.Curves
{
    /// <summary>キーから次のキーまでの区間の補間。キーの「出側」の属性。</summary>
    public enum CurveInterpolation : byte
    {
        /// <summary>次のキーまで値を保持(ステップ)。</summary>
        Constant,
        Linear,
        /// <summary>3 次エルミート(傾き=<see cref="CurveKey.OutSlope"/>/<see cref="CurveKey.InSlope"/>)。</summary>
        Cubic,
    }

    /// <summary>
    /// 傾きの決め方(編集モデルだけの概念。cook 後は傾きの数値だけが残る)。
    /// </summary>
    public enum TangentMode : byte
    {
        /// <summary>近傍キーから自動計算(単調 3 次: 値を飛び越えない)。編集で近傍が変わると再計算される。</summary>
        Auto,
        /// <summary>近傍から自動計算(非単調・滑らか優先。飛び越えが出る)。</summary>
        AutoSmooth,
        /// <summary>傾き 0。</summary>
        Flat,
        /// <summary>手で置いた傾き。入と出は連動(同じ値)。</summary>
        User,
        /// <summary>手で置いた傾き。入と出が独立。</summary>
        Broken,
    }

    /// <summary>最初のキーより前 / 最後のキーより後の振る舞い。</summary>
    public enum CurveExtrapolation : byte
    {
        /// <summary>端の値を保持。</summary>
        Constant,
        /// <summary>端の傾きで直線的に延長。</summary>
        Linear,
        /// <summary>キー範囲を繰り返す。</summary>
        Cycle,
        /// <summary>繰り返しつつ、周回ごとに(終値-始値)を積む。</summary>
        CycleWithOffset,
        /// <summary>往復(ピンポン)。</summary>
        Oscillate,
    }

    /// <summary>
    /// 重み付きタンジェントの側(フラグ)。重み付きの側はハンドルの長さ(<see cref="CurveKey.InWeight"/>/<see cref="CurveKey.OutWeight"/>)
    /// が曲線の張りを決める。重み無しの側は区間長の 1/3 の長さとして扱う(= 3 次エルミートと同じ形)。
    /// </summary>
    [Flags]
    public enum TangentWeight : byte
    {
        None = 0,
        In = 1,
        Out = 2,
        Both = In | Out,
    }

    /// <summary>
    /// 1 キー。<see cref="Id"/> はカーブ内で安定(ソートで並びが変わっても選択・Undo が追える)。
    /// 傾きの単位は「値 / 秒」(tick ではない = レート変更に耐え、交換フォーマットと直接対応する)。
    /// 重み(<see cref="InWeight"/>/<see cref="OutWeight"/>)はハンドルの**水平方向の長さ(秒)**。<see cref="Weights"/> で
    /// 立っている側だけが評価に効く(区間長を超える分はその区間長で頭打ち)。
    /// </summary>
    public readonly record struct CurveKey(
        uint Id,
        long Tick,
        float Value,
        CurveInterpolation Interpolation,
        TangentMode TangentMode,
        float InSlope,
        float OutSlope,
        TangentWeight Weights = TangentWeight.None,
        float InWeight = 0,
        float OutWeight = 0)
    {
        public CurveKey WithTick(long tick) => this with { Tick = tick };
        public CurveKey WithValue(float value) => this with { Value = value };
        public CurveKey WithSlopes(float inSlope, float outSlope) => this with { InSlope = inSlope, OutSlope = outSlope };

        public bool IsInWeighted => (Weights & TangentWeight.In) != 0;
        public bool IsOutWeighted => (Weights & TangentWeight.Out) != 0;

        /// <summary>傾きが自動計算されるモードか。</summary>
        public bool HasAutoTangents => TangentMode is TangentMode.Auto or TangentMode.AutoSmooth or TangentMode.Flat;
    }

    public enum CurveChangeKind : byte
    {
        KeyAdded,
        KeyRemoved,
        KeyChanged,
        /// <summary>複数キーの一括変更・外挿/レート変更など。全体を読み直す。</summary>
        Reset,
    }

    /// <summary>
    /// モデルの変更通知。<see cref="Before"/>/<see cref="After"/> はそのキーの変更前後(Undo の材料)。
    /// Auto タンジェントの再計算で連鎖して変わったキーは <see cref="CurveChangeKind.KeyChanged"/> で個別に通知する。
    /// </summary>
    public readonly record struct CurveChange(CurveChangeKind Kind, CurveKey? Before, CurveKey? After)
    {
        public uint? KeyId => (After ?? Before)?.Id;
    }
}
