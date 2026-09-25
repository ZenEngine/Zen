using System;
using System.Collections.Generic;
using System.Globalization;

namespace ZenEditor.Controls.Timeline
{
    /// <summary>時間軸ラベルの表示形式。内部表現(tick)には影響しない。</summary>
    public enum TimeDisplayMode
    {
        /// <summary>整数 tick(= フレーム番号)。</summary>
        Frames,
        /// <summary>秒(小数)。</summary>
        Seconds,
        /// <summary>HH:MM:SS:FF(フレームはレート基準)。</summary>
        Timecode,
    }

    /// <summary>ドラッグ等で得た実数 tick を確定値へ丸める規則。</summary>
    public enum TimeSnapMode
    {
        /// <summary>丸めない(実数のまま。呼び出し側が最終的に整数化する)。</summary>
        None,
        /// <summary>最近傍の整数 tick。</summary>
        Tick,
        /// <summary><see cref="TimeViewport.SnapStepTicks"/> の倍数へ。</summary>
        Step,
    }

    /// <summary>目盛り 1 本(主目盛りはラベル付き)。位置はビューポート内ピクセル。</summary>
    public readonly record struct RulerTick(double Tick, double X, string? Label);

    /// <summary><see cref="TimeViewport.ComputeRulerTicks"/> の結果。</summary>
    public sealed class RulerTicks
    {
        public RulerTicks(double majorStepTicks, IReadOnlyList<RulerTick> major, IReadOnlyList<RulerTick> minor)
        {
            MajorStepTicks = majorStepTicks;
            Major = major;
            Minor = minor;
        }

        public double MajorStepTicks { get; }
        public IReadOnlyList<RulerTick> Major { get; }
        public IReadOnlyList<RulerTick> Minor { get; }
    }

    /// <summary>
    /// 時間軸の「見えている範囲」の状態(UI 非依存)。カーブ・ドープシート・トラック列など
    /// 横に並ぶ複数のビューが同じインスタンスを共有し、ズーム/スクロールが同時に動く。
    /// <para>
    /// 内部表現は tick(整数レート基準)。可視範囲だけは実数 tick で持つ(1 tick が画面幅より広いズームも許す)。
    /// 秒・フレーム・タイムコードは表示時の変換に過ぎず、<see cref="DisplayMode"/> を変えても状態は変わらない。
    /// </para>
    /// <para>
    /// ピクセル座標は「このビューポートの左端 = 0」の水平座標。各ビューは自分の描画幅を
    /// <see cref="PixelWidth"/> に流し込む(幅が違うビューを混ぜない=同じ幅で横に揃える前提)。
    /// </para>
    /// </summary>
    public sealed class TimeViewport
    {
        // ズームの上限/下限(1px あたりの tick 数)。下限は 1 tick を 1000px に伸ばした状態、上限は事実上無制限。
        public const double MinTicksPerPixel = 0.001;
        public const double MaxTicksPerPixel = 1e9;

        private TimeRate _rate = TimeRate.Fps30;
        private double _viewStart;
        private double _viewEnd = 300;
        private double _pixelWidth = 1;
        private bool _hasPixelWidth;
        private TimeDisplayMode _displayMode = TimeDisplayMode.Frames;
        private TimeSnapMode _snapMode = TimeSnapMode.Tick;
        private long _snapStepTicks = 1;
        private long? _contentStart;
        private long? _contentEnd;
        private long? _scrollMin;
        private long? _scrollMax;
        private int _batchDepth;
        private bool _dirtyInBatch;

        /// <summary>範囲・レート・表示形式のいずれかが変わった。</summary>
        public event Action? Changed;

        /// <summary>1 秒あたりの tick 数(有理)。</summary>
        public TimeRate Rate
        {
            get => _rate;
            set
            {
                if (!value.IsValid || value == _rate) { return; }
                _rate = value;
                RaiseChanged();
            }
        }

        /// <summary>可視範囲の左端(実数 tick)。</summary>
        public double ViewStart => _viewStart;

        /// <summary>可視範囲の右端(実数 tick)。常に <see cref="ViewStart"/> より大きい。</summary>
        public double ViewEnd => _viewEnd;

        public double ViewLengthTicks => _viewEnd - _viewStart;

        /// <summary>
        /// 描画幅(px)。0 以下は 1 に丸める。初回の設定(レイアウト確定)は可視範囲をそのまま保ち、
        /// 以後の幅変更は左端と拡大率(tick/px)を保つ = 右端が伸び縮みする。
        /// </summary>
        public double PixelWidth
        {
            get => _pixelWidth;
            set
            {
                double w = value > 0 && double.IsFinite(value) ? value : 1;
                if (w == _pixelWidth) { return; }
                if (!_hasPixelWidth)
                {
                    _hasPixelWidth = true;
                    _pixelWidth = w;
                    if (!SetRangeCore(_viewStart, _viewEnd)) // 幅に依存するクランプだけ適用
                    {
                        RaiseChanged(); // 写像(tick/px)は変わったので通知する
                    }
                    return;
                }
                double tpp = TicksPerPixel;
                _pixelWidth = w;
                SetRangeCore(_viewStart, _viewStart + tpp * w);
            }
        }

        public double TicksPerPixel => ViewLengthTicks / _pixelWidth;
        public double PixelsPerTick => _pixelWidth / ViewLengthTicks;

        public TimeDisplayMode DisplayMode
        {
            get => _displayMode;
            set { if (value != _displayMode) { _displayMode = value; RaiseChanged(); } }
        }

        public TimeSnapMode SnapMode
        {
            get => _snapMode;
            set { if (value != _snapMode) { _snapMode = value; RaiseChanged(); } }
        }

        /// <summary><see cref="TimeSnapMode.Step"/> のときの刻み(tick)。1 未満は 1。</summary>
        public long SnapStepTicks
        {
            get => _snapStepTicks;
            set { long v = Math.Max(1, value); if (v != _snapStepTicks) { _snapStepTicks = v; RaiseChanged(); } }
        }

        /// <summary>内容の区間(シーケンス長など)。<see cref="FrameContent"/> と範囲外の網掛け表示に使う。無ければ null。</summary>
        public long? ContentStart => _contentStart;
        public long? ContentEnd => _contentEnd;

        public void SetContentRange(long? start, long? end)
        {
            if (start.HasValue && end.HasValue && end.Value < start.Value)
            {
                (start, end) = (end, start);
            }
            if (start == _contentStart && end == _contentEnd) { return; }
            _contentStart = start;
            _contentEnd = end;
            RaiseChanged();
        }

        /// <summary>
        /// スクロール可能な限界(tick)。設定すると可視範囲がこの外へ出ないよう <see cref="Pan"/>/<see cref="ZoomAt"/> で
        /// クランプする。null = 無制限(既定)。限界の幅より広いズームアウトは限界幅に丸める。
        /// </summary>
        public void SetScrollLimits(long? min, long? max)
        {
            if (min.HasValue && max.HasValue && max.Value <= min.Value)
            {
                max = min.Value + 1;
            }
            _scrollMin = min;
            _scrollMax = max;
            SetRangeCore(_viewStart, _viewEnd);
        }

        /// <summary>複数の変更を 1 回の <see cref="Changed"/> にまとめる。</summary>
        public IDisposable BeginBatch()
        {
            _batchDepth++;
            return new BatchScope(this);
        }

        // ---- 写像 ----

        public double TickToPixel(double tick) => (tick - _viewStart) * PixelsPerTick;

        public double PixelToTick(double x) => _viewStart + x * TicksPerPixel;

        /// <summary>ピクセル → 丸め済み整数 tick(<see cref="SnapMode"/> に従う。None は最近傍整数)。</summary>
        public long PixelToTickSnapped(double x) => SnapToLong(PixelToTick(x));

        /// <summary>実数 tick → <see cref="SnapMode"/> に従った実数(None なら素通し)。</summary>
        public double Snap(double tick)
        {
            switch (_snapMode)
            {
                case TimeSnapMode.Tick:
                    return Math.Round(tick);
                case TimeSnapMode.Step:
                    return Math.Round(tick / _snapStepTicks) * _snapStepTicks;
                default:
                    return tick;
            }
        }

        /// <summary>実数 tick → 整数 tick(スナップ後に最近傍整数。tick は整数なので None でも整数化する)。</summary>
        public long SnapToLong(double tick) => (long)Math.Round(Snap(tick));

        public double TicksToSeconds(double ticks) => _rate.TicksToSeconds(ticks);
        public double SecondsToTicks(double seconds) => _rate.SecondsToTicks(seconds);

        // ---- 範囲操作 ----

        /// <summary>可視範囲を直接指定(start &lt; end。逆なら入れ替え、同値なら 1 tick 幅)。</summary>
        public void SetRange(double start, double end)
        {
            if (end < start) { (start, end) = (end, start); }
            if (end - start <= 0) { end = start + 1; }
            SetRangeCore(start, end);
        }

        /// <summary>横スクロール(ピクセル。正 = 範囲が未来側へ動く)。</summary>
        public void Pan(double deltaPixels)
        {
            if (deltaPixels == 0 || !double.IsFinite(deltaPixels)) { return; }
            double dt = deltaPixels * TicksPerPixel;
            SetRangeCore(_viewStart + dt, _viewEnd + dt);
        }

        public void PanTicks(double deltaTicks)
        {
            if (deltaTicks == 0 || !double.IsFinite(deltaTicks)) { return; }
            SetRangeCore(_viewStart + deltaTicks, _viewEnd + deltaTicks);
        }

        /// <summary>
        /// ピクセル位置 <paramref name="pivotX"/> の下にある時刻を固定して拡大率を変える。
        /// factor &gt; 1 = 拡大(範囲が狭くなる)、&lt; 1 = 縮小。
        /// </summary>
        public void ZoomAt(double pivotX, double factor)
        {
            if (factor <= 0 || !double.IsFinite(factor) || factor == 1) { return; }
            double pivotTick = PixelToTick(pivotX);
            double newTpp = Math.Clamp(TicksPerPixel / factor, MinTicksPerPixel, MaxTicksPerPixel);
            double start = pivotTick - pivotX * newTpp;
            SetRangeCore(start, start + newTpp * _pixelWidth);
        }

        /// <summary>
        /// <see cref="ZoomAt"/> に <paramref name="factor"/> を渡したとき実際に掛かる倍率(拡大・縮小の上下限と
        /// スクロール範囲で頭打ちになる分を除いたもの)。両軸を同じ倍率でズームする側が、軸ごとの頭打ちで縦横比が
        /// 崩れないよう、制限のきつい方へ揃えるのに使う。
        /// </summary>
        public double AchievableZoomFactor(double factor)
        {
            if (factor <= 0 || !double.IsFinite(factor) || TicksPerPixel <= 0) { return 1; }
            double newTpp = Math.Clamp(TicksPerPixel / factor, MinTicksPerPixel, MaxTicksPerPixel);
            if (_scrollMin.HasValue && _scrollMax.HasValue && _pixelWidth > 0)
            {
                newTpp = Math.Min(newTpp, (_scrollMax.Value - _scrollMin.Value) / _pixelWidth);
            }
            return TicksPerPixel / newTpp;
        }

        /// <summary>指定区間を余白付きで画面に収める。</summary>
        public void FrameRange(double start, double end, double paddingFraction = 0.05)
        {
            if (end < start) { (start, end) = (end, start); }
            double len = end - start;
            if (len <= 0) { len = 1; }
            double pad = len * Math.Max(0, paddingFraction);
            SetRange(start - pad, end + pad);
        }

        /// <summary><see cref="SetContentRange"/> の区間を画面に収める。未設定なら何もしない。</summary>
        public bool FrameContent(double paddingFraction = 0.05)
        {
            if (!_contentStart.HasValue || !_contentEnd.HasValue) { return false; }
            FrameRange(_contentStart.Value, _contentEnd.Value, paddingFraction);
            return true;
        }

        /// <summary>時刻が見えていなければ、最小限だけスクロールして見せる(端に <paramref name="marginPixels"/> の余白)。</summary>
        public void EnsureVisible(double tick, double marginPixels = 0)
        {
            double margin = Math.Max(0, marginPixels) * TicksPerPixel;
            if (tick - margin < _viewStart)
            {
                PanTicks(tick - margin - _viewStart);
            }
            else if (tick + margin > _viewEnd)
            {
                PanTicks(tick + margin - _viewEnd);
            }
        }

        // ---- 目盛り ----

        /// <summary>
        /// 現在の範囲・幅・表示形式に対する目盛り列。主目盛りはラベル間隔が <paramref name="minLabelSpacingPixels"/>
        /// 以上になる最小の刻み、副目盛りは主刻みを 5(足りなければ 2)分割し、間隔が <paramref name="minMinorSpacingPixels"/>
        /// 未満なら出さない。
        /// </summary>
        public RulerTicks ComputeRulerTicks(double minLabelSpacingPixels = 64, double minMinorSpacingPixels = 6)
        {
            double majorStep = ChooseMajorStepTicks(minLabelSpacingPixels);
            var major = new List<RulerTick>();
            var minor = new List<RulerTick>();

            double ppt = PixelsPerTick;
            int minorDiv = 0;
            if (majorStep * ppt / 5 >= minMinorSpacingPixels) { minorDiv = 5; }
            else if (majorStep * ppt / 2 >= minMinorSpacingPixels) { minorDiv = 2; }
            // Frames 表示で主刻みが 1 tick のときは副目盛りは意味を持たない(整数以外の tick が無い)。
            if (_displayMode == TimeDisplayMode.Frames && majorStep <= 1) { minorDiv = 0; }

            // 浮動小数の蓄積誤差を避けるため、インデックス × 刻みで位置を出す。
            long i0 = (long)Math.Floor(_viewStart / majorStep);
            long count = (long)Math.Ceiling(ViewLengthTicks / majorStep) + 1;
            for (long i = 0; i <= count; i++)
            {
                double t = (i0 + i) * majorStep;
                double x = TickToPixel(t);
                if (x >= -1 && x <= _pixelWidth + 1)
                {
                    major.Add(new RulerTick(t, x, FormatTick(t)));
                }
                for (int k = 1; k < minorDiv; k++)
                {
                    double mt = t + majorStep * k / minorDiv;
                    double mx = TickToPixel(mt);
                    if (mx >= -1 && mx <= _pixelWidth + 1)
                    {
                        minor.Add(new RulerTick(mt, mx, null));
                    }
                }
            }
            return new RulerTicks(majorStep, major, minor);
        }

        /// <summary>ラベル間隔の条件を満たす最小の主刻み(tick)。</summary>
        public double ChooseMajorStepTicks(double minLabelSpacingPixels)
        {
            double minTicks = Math.Max(0, minLabelSpacingPixels) * TicksPerPixel;
            foreach (double step in CandidateStepsTicks())
            {
                if (step >= minTicks) { return step; }
            }
            return minTicks; // 到達しない(候補列は無限)
        }

        // 主刻みの候補(昇順・無限列)。Frames は 1-2-5 系列(フレーム番号は 10 進で読む)。
        // Seconds は 1-2-5 ms … 1s, 2s, 5s, 10s, 30s, 1min, 2min, 5min, 10min, 30min, 1h, 2h, 5h…。
        // Timecode は 1 秒未満をフレーム数の 1-2-5 系列(1 秒を跨がない)、以降は秒系。
        private IEnumerable<double> CandidateStepsTicks()
        {
            if (_displayMode == TimeDisplayMode.Frames)
            {
                double b = 1;
                while (true)
                {
                    yield return b;
                    yield return b * 2;
                    yield return b * 5;
                    b *= 10;
                }
            }
            double tps = _rate.TicksPerSecond;
            if (_displayMode == TimeDisplayMode.Timecode)
            {
                double f = 1;
                while (f * 5 < tps)
                {
                    yield return f;
                    yield return f * 2;
                    yield return f * 5;
                    f *= 10;
                }
                while (f < tps)
                {
                    yield return f;
                    f *= 2;
                }
            }
            else
            {
                double ms = 0.001;
                while (ms < 1)
                {
                    yield return SecondsToTicks(ms);
                    yield return SecondsToTicks(ms * 2);
                    yield return SecondsToTicks(ms * 5);
                    ms *= 10;
                }
            }
            double[] seconds = { 1, 2, 5, 10, 30, 60, 120, 300, 600, 1800, 3600 };
            foreach (double s in seconds)
            {
                yield return SecondsToTicks(s);
            }
            double h = 3600;
            while (true)
            {
                h *= 2;
                yield return SecondsToTicks(h);
                h *= 2.5;
                yield return SecondsToTicks(h);
                h *= 2;
                yield return SecondsToTicks(h);
            }
        }

        /// <summary>表示形式に従ったラベル。</summary>
        public string FormatTick(double tick)
        {
            switch (_displayMode)
            {
                case TimeDisplayMode.Seconds:
                    return TicksToSeconds(tick).ToString("0.###", CultureInfo.InvariantCulture) + "s";
                case TimeDisplayMode.Timecode:
                    return FormatTimecode(tick);
                default:
                    return Math.Round(tick).ToString(CultureInfo.InvariantCulture);
            }
        }

        /// <summary>HH:MM:SS:FF。1 時間未満なら MM:SS:FF。負は '-' 前置。</summary>
        public string FormatTimecode(double tick)
        {
            bool neg = tick < 0;
            double t = Math.Abs(Math.Round(tick));
            double tps = _rate.TicksPerSecond;
            long totalSeconds = (long)Math.Floor(t / tps);
            long frames = (long)Math.Round(t - totalSeconds * tps);
            long framesPerSecond = (long)Math.Ceiling(tps);
            if (frames >= framesPerSecond) { frames = framesPerSecond - 1; }
            long hours = totalSeconds / 3600;
            long minutes = totalSeconds / 60 % 60;
            long seconds = totalSeconds % 60;
            string body = hours > 0
                ? string.Format(CultureInfo.InvariantCulture, "{0:00}:{1:00}:{2:00}:{3:00}", hours, minutes, seconds, frames)
                : string.Format(CultureInfo.InvariantCulture, "{0:00}:{1:00}:{2:00}", minutes, seconds, frames);
            return neg ? "-" + body : body;
        }

        // ---- 内部 ----

        /// <summary>クランプ込みで範囲を設定。実際に変わったら true。</summary>
        private bool SetRangeCore(double start, double end)
        {
            if (!double.IsFinite(start) || !double.IsFinite(end)) { return false; }
            double len = end - start;
            double minLen = MinTicksPerPixel * _pixelWidth;
            double maxLen = MaxTicksPerPixel * _pixelWidth;
            if (len < minLen) { len = minLen; end = start + len; }
            if (len > maxLen) { len = maxLen; end = start + len; }

            if (_scrollMin.HasValue && _scrollMax.HasValue)
            {
                double limitLen = _scrollMax.Value - _scrollMin.Value;
                if (len > limitLen) { len = limitLen; }
                if (start < _scrollMin.Value) { start = _scrollMin.Value; }
                if (start + len > _scrollMax.Value) { start = _scrollMax.Value - len; }
                end = start + len;
            }
            else if (_scrollMin.HasValue)
            {
                if (start < _scrollMin.Value) { start = _scrollMin.Value; end = start + len; }
            }
            else if (_scrollMax.HasValue)
            {
                if (end > _scrollMax.Value) { end = _scrollMax.Value; start = end - len; }
            }

            if (start == _viewStart && end == _viewEnd) { return false; }
            _viewStart = start;
            _viewEnd = end;
            RaiseChanged();
            return true;
        }

        private void RaiseChanged()
        {
            if (_batchDepth > 0)
            {
                _dirtyInBatch = true;
                return;
            }
            Changed?.Invoke();
        }

        private sealed class BatchScope : IDisposable
        {
            private TimeViewport? _owner;
            public BatchScope(TimeViewport owner) => _owner = owner;
            public void Dispose()
            {
                TimeViewport? o = _owner;
                if (o == null) { return; }
                _owner = null;
                if (--o._batchDepth == 0 && o._dirtyInBatch)
                {
                    o._dirtyInBatch = false;
                    o.Changed?.Invoke();
                }
            }
        }
    }
}
