using System;
using System.Collections.Generic;

namespace ZenEditor.Controls
{
    /// <summary>ストップ間の補間。</summary>
    public enum GradientInterpolation : byte
    {
        /// <summary>線形 RGB(<see cref="RgbaF"/> の空間)で直線補間。</summary>
        Linear,
        /// <summary>ステップ: 直前のストップの値を保持する。</summary>
        Constant,
    }

    /// <summary>グラデーションの 2 本の軌道。色(RGB)と不透明度(A)はストップを独立に持つ。</summary>
    public enum GradientTrack : byte
    {
        Color,
        Alpha,
    }

    /// <summary>色軌道のストップ。<see cref="Color"/> の A は無視される(不透明度は <see cref="AlphaGradientStop"/> 側)。</summary>
    public readonly record struct ColorGradientStop(uint Id, float Position, RgbaF Color);

    /// <summary>不透明度軌道のストップ。</summary>
    public readonly record struct AlphaGradientStop(uint Id, float Position, float Alpha);

    /// <summary>軌道+ストップ Id の組。編集 UI の選択や、ホストへの「どのストップが変わったか」通知に使う。</summary>
    public readonly record struct GradientStopRef(GradientTrack Track, uint Id);

    /// <summary>
    /// <see cref="ColorGradient"/> の不変スナップショット(Undo の 1 単位・アセットへの保存形)。Id は含めない。
    /// </summary>
    public sealed record ColorGradientData(
        GradientInterpolation Interpolation,
        IReadOnlyList<(float Position, RgbaF Color)> ColorStops,
        IReadOnlyList<(float Position, float Alpha)> AlphaStops);

    /// <summary>
    /// 多ストップのカラーグラデーション(ランプ)の編集モデル。UI 非依存。
    /// <list type="bullet">
    ///   <item>色(RGB)と不透明度(A)は別々のストップ列。位置は 0..1、常に位置昇順に保つ。</item>
    ///   <item>ストップは安定な Id で参照する(位置を動かして並びが変わっても選択が追える)。</item>
    ///   <item>各軌道に最低 1 本は残す(空のグラデーションは定義できない)。</item>
    ///   <item>補間は線形 RGB 空間(<see cref="RgbaF"/> と同じ)。表示用の sRGB 変換は描く側の仕事。</item>
    ///   <item>変更は <see cref="Changed"/> で通知(引数 = 変わったストップ。全体差し替えは null)。</item>
    /// </list>
    /// CurveSet(Color)への写像: R/G/B は色ストップの位置を共有キーに、A は不透明度ストップを別キー列にすれば同形。
    /// </summary>
    public sealed class ColorGradient
    {
        private readonly List<ColorGradientStop> _color = new();
        private readonly List<AlphaGradientStop> _alpha = new();
        private uint _nextId = 1;
        private GradientInterpolation _interpolation;

        /// <summary>白→白・不透明の 1 ストップずつで開始。</summary>
        public ColorGradient()
        {
            _color.Add(new ColorGradientStop(_nextId++, 0f, RgbaF.White));
            _alpha.Add(new AlphaGradientStop(_nextId++, 0f, 1f));
        }

        /// <summary>始点色→終点色の 2 ストップ(不透明度もそれぞれの A)。</summary>
        public ColorGradient(RgbaF start, RgbaF end) : this()
        {
            _color.Clear();
            _alpha.Clear();
            _color.Add(new ColorGradientStop(_nextId++, 0f, start));
            _color.Add(new ColorGradientStop(_nextId++, 1f, end));
            _alpha.Add(new AlphaGradientStop(_nextId++, 0f, start.A));
            _alpha.Add(new AlphaGradientStop(_nextId++, 1f, end.A));
        }

        /// <summary>変更通知。引数 = 変わったストップ(追加/削除/移動/値変更)。補間切替・全体差し替えは null。</summary>
        public event Action<GradientStopRef?>? Changed;

        public IReadOnlyList<ColorGradientStop> ColorStops => _color;

        public IReadOnlyList<AlphaGradientStop> AlphaStops => _alpha;

        public GradientInterpolation Interpolation
        {
            get => _interpolation;
            set
            {
                if (_interpolation != value)
                {
                    _interpolation = value;
                    Changed?.Invoke(null);
                }
            }
        }

        // ---- 参照 ----

        public int IndexOfColorStop(uint id) => _color.FindIndex(s => s.Id == id);

        public int IndexOfAlphaStop(uint id) => _alpha.FindIndex(s => s.Id == id);

        public bool TryGetColorStop(uint id, out ColorGradientStop stop)
        {
            int i = IndexOfColorStop(id);
            stop = i >= 0 ? _color[i] : default;
            return i >= 0;
        }

        public bool TryGetAlphaStop(uint id, out AlphaGradientStop stop)
        {
            int i = IndexOfAlphaStop(id);
            stop = i >= 0 ? _alpha[i] : default;
            return i >= 0;
        }

        /// <summary>軌道のストップ数(削除可否 = 2 本以上、の判定用)。</summary>
        public int StopCount(GradientTrack track) => track == GradientTrack.Color ? _color.Count : _alpha.Count;

        /// <summary>ストップの位置(Id 不明なら null)。</summary>
        public float? PositionOf(GradientStopRef stop) => stop.Track == GradientTrack.Color
            ? (TryGetColorStop(stop.Id, out var c) ? c.Position : null)
            : (TryGetAlphaStop(stop.Id, out var a) ? a.Position : null);

        // ---- 追加 / 削除 ----

        /// <summary>色ストップを追加(位置は 0..1 にクランプ)。戻り値 = Id。</summary>
        public uint AddColorStop(float position, RgbaF color)
        {
            uint id = _nextId++;
            var stop = new ColorGradientStop(id, Clamp01(position), new RgbaF(color.R, color.G, color.B, 1f));
            _color.Insert(InsertIndex(_color, stop.Position, s => s.Position), stop);
            Changed?.Invoke(new GradientStopRef(GradientTrack.Color, id));
            return id;
        }

        /// <summary>不透明度ストップを追加(位置・値とも 0..1 にクランプ)。戻り値 = Id。</summary>
        public uint AddAlphaStop(float position, float alpha)
        {
            uint id = _nextId++;
            var stop = new AlphaGradientStop(id, Clamp01(position), Clamp01(alpha));
            _alpha.Insert(InsertIndex(_alpha, stop.Position, s => s.Position), stop);
            Changed?.Invoke(new GradientStopRef(GradientTrack.Alpha, id));
            return id;
        }

        /// <summary>その位置の評価値でストップを追加(見た目を変えずに分割点を増やす、の既定ジェスチャ)。</summary>
        public uint AddStopAt(GradientTrack track, float position) => track == GradientTrack.Color
            ? AddColorStop(position, EvaluateRgb(position))
            : AddAlphaStop(position, EvaluateAlpha(position));

        /// <summary>ストップを削除。最後の 1 本、または Id 不明なら false。</summary>
        public bool RemoveStop(GradientStopRef stop)
        {
            if (stop.Track == GradientTrack.Color)
            {
                int i = IndexOfColorStop(stop.Id);
                if (i < 0 || _color.Count <= 1)
                {
                    return false;
                }
                _color.RemoveAt(i);
            }
            else
            {
                int i = IndexOfAlphaStop(stop.Id);
                if (i < 0 || _alpha.Count <= 1)
                {
                    return false;
                }
                _alpha.RemoveAt(i);
            }
            Changed?.Invoke(stop);
            return true;
        }

        // ---- 編集 ----

        /// <summary>ストップの位置を変える(0..1 クランプ・並び直し)。Id 不明なら false。</summary>
        public bool MoveStop(GradientStopRef stop, float position)
        {
            position = Clamp01(position);
            if (stop.Track == GradientTrack.Color)
            {
                int i = IndexOfColorStop(stop.Id);
                if (i < 0)
                {
                    return false;
                }
                if (_color[i].Position == position)
                {
                    return true;
                }
                ColorGradientStop s = _color[i] with { Position = position };
                _color.RemoveAt(i);
                _color.Insert(InsertIndex(_color, position, x => x.Position), s);
            }
            else
            {
                int i = IndexOfAlphaStop(stop.Id);
                if (i < 0)
                {
                    return false;
                }
                if (_alpha[i].Position == position)
                {
                    return true;
                }
                AlphaGradientStop s = _alpha[i] with { Position = position };
                _alpha.RemoveAt(i);
                _alpha.Insert(InsertIndex(_alpha, position, x => x.Position), s);
            }
            Changed?.Invoke(stop);
            return true;
        }

        /// <summary>色ストップの色(RGB。A は 1 に正規化)。</summary>
        public bool SetColor(uint id, RgbaF color)
        {
            int i = IndexOfColorStop(id);
            if (i < 0)
            {
                return false;
            }
            var rgb = new RgbaF(color.R, color.G, color.B, 1f);
            if (_color[i].Color == rgb)
            {
                return true;
            }
            _color[i] = _color[i] with { Color = rgb };
            Changed?.Invoke(new GradientStopRef(GradientTrack.Color, id));
            return true;
        }

        /// <summary>不透明度ストップの値(0..1 クランプ)。</summary>
        public bool SetAlpha(uint id, float alpha)
        {
            int i = IndexOfAlphaStop(id);
            if (i < 0)
            {
                return false;
            }
            alpha = Clamp01(alpha);
            if (_alpha[i].Alpha == alpha)
            {
                return true;
            }
            _alpha[i] = _alpha[i] with { Alpha = alpha };
            Changed?.Invoke(new GradientStopRef(GradientTrack.Alpha, id));
            return true;
        }

        // ---- 評価 ----

        /// <summary>位置 t(0..1 外はクランプ)の RGBA。</summary>
        public RgbaF Evaluate(float t)
        {
            RgbaF rgb = EvaluateRgb(t);
            return new RgbaF(rgb.R, rgb.G, rgb.B, EvaluateAlpha(t));
        }

        /// <summary>色軌道の評価(A = 1)。</summary>
        public RgbaF EvaluateRgb(float t)
        {
            t = Clamp01(t);
            int n = _color.Count;
            if (t <= _color[0].Position)
            {
                return _color[0].Color;
            }
            if (t >= _color[n - 1].Position)
            {
                return _color[n - 1].Color;
            }
            int i = UpperIndex(_color, t, s => s.Position); // 最初に Position > t となる添字(1..n-1)
            ColorGradientStop a = _color[i - 1];
            ColorGradientStop b = _color[i];
            if (_interpolation == GradientInterpolation.Constant)
            {
                return a.Color;
            }
            float u = Fraction(a.Position, b.Position, t);
            return new RgbaF(
                a.Color.R + (b.Color.R - a.Color.R) * u,
                a.Color.G + (b.Color.G - a.Color.G) * u,
                a.Color.B + (b.Color.B - a.Color.B) * u,
                1f);
        }

        /// <summary>不透明度軌道の評価。</summary>
        public float EvaluateAlpha(float t)
        {
            t = Clamp01(t);
            int n = _alpha.Count;
            if (t <= _alpha[0].Position)
            {
                return _alpha[0].Alpha;
            }
            if (t >= _alpha[n - 1].Position)
            {
                return _alpha[n - 1].Alpha;
            }
            int i = UpperIndex(_alpha, t, s => s.Position);
            AlphaGradientStop a = _alpha[i - 1];
            AlphaGradientStop b = _alpha[i];
            if (_interpolation == GradientInterpolation.Constant)
            {
                return a.Alpha;
            }
            return a.Alpha + (b.Alpha - a.Alpha) * Fraction(a.Position, b.Position, t);
        }

        // ---- スナップショット ----

        /// <summary>Undo / 保存用の不変コピー。</summary>
        public ColorGradientData Snapshot()
        {
            var c = new (float, RgbaF)[_color.Count];
            for (int i = 0; i < c.Length; i++)
            {
                c[i] = (_color[i].Position, _color[i].Color);
            }
            var a = new (float, float)[_alpha.Count];
            for (int i = 0; i < a.Length; i++)
            {
                a[i] = (_alpha[i].Position, _alpha[i].Alpha);
            }
            return new ColorGradientData(_interpolation, c, a);
        }

        /// <summary>
        /// スナップショットから全体を差し替える。Id は振り直す(選択はホストが位置で引き直す)。
        /// 空の軌道は白/不透明 1 本で補う。<see cref="Changed"/>(null)を 1 回だけ発火。
        /// </summary>
        public void Restore(ColorGradientData data)
        {
            ArgumentNullException.ThrowIfNull(data);
            _interpolation = data.Interpolation;
            _color.Clear();
            foreach ((float p, RgbaF c) in data.ColorStops)
            {
                var stop = new ColorGradientStop(_nextId++, Clamp01(p), new RgbaF(c.R, c.G, c.B, 1f));
                _color.Insert(InsertIndex(_color, stop.Position, s => s.Position), stop);
            }
            if (_color.Count == 0)
            {
                _color.Add(new ColorGradientStop(_nextId++, 0f, RgbaF.White));
            }
            _alpha.Clear();
            foreach ((float p, float a) in data.AlphaStops)
            {
                var stop = new AlphaGradientStop(_nextId++, Clamp01(p), Clamp01(a));
                _alpha.Insert(InsertIndex(_alpha, stop.Position, s => s.Position), stop);
            }
            if (_alpha.Count == 0)
            {
                _alpha.Add(new AlphaGradientStop(_nextId++, 0f, 1f));
            }
            Changed?.Invoke(null);
        }

        // ---- 内部 ----

        private static float Clamp01(float v) => float.IsNaN(v) ? 0f : Math.Clamp(v, 0f, 1f);

        private static float Fraction(float a, float b, float t) => b > a ? (t - a) / (b - a) : 0f;

        /// <summary>同位置は末尾に入れる(追加したものが後ろ = 右側に来る)。</summary>
        private static int InsertIndex<T>(List<T> list, float position, Func<T, float> pos)
        {
            int i = 0;
            while (i < list.Count && pos(list[i]) <= position)
            {
                i++;
            }
            return i;
        }

        /// <summary>最初に pos > t となる添字。呼び出し側が端は除外済み(1..Count-1 が返る)。</summary>
        private static int UpperIndex<T>(List<T> list, float t, Func<T, float> pos)
        {
            int i = 1;
            while (i < list.Count - 1 && pos(list[i]) <= t)
            {
                i++;
            }
            return i;
        }
    }
}
