using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Mathematics;

namespace ZenEditor.Effect
{
    /// <summary>モジュールのパラメータと Effect の Input が取る値の型(Slang の型名と 1 対 1)。</summary>
    public enum EffectValueType : byte
    {
        Float = 0,
        Float2 = 1,
        Float3 = 2,
        Float4 = 3,
        Int = 4,
        Uint = 5,
        Bool = 6,
        FloatRamp = 7,
        ColorRamp = 8,
    }

    /// <summary>パラメータの値の取り方(スタックの行で切り替える。種類の変更はソースを変える = 再コンパイル)。</summary>
    public enum EffectParamSource : byte
    {
        /// <summary>定数(値はパラメータ領域。値の変更は再コンパイル不要)。</summary>
        Constant = 0,

        /// <summary>乱数範囲 [Value, Max](成分ごとに独立)。粒ごと・モジュールインスタンスごとに再現可能な乱数で選ぶ。</summary>
        RandomRange = 1,

        /// <summary>Effect の Input へ結び付ける。</summary>
        Input = 2,
    }

    /// <summary>
    /// Input の取り込み方(EffectSystem.md §2-3)。Default = Init から参照すると Birth、Update / Evaluate から参照すると Current。
    /// </summary>
    public enum EffectInputCapture : byte
    {
        Default = 0,

        /// <summary>出生時に値を取り込み、Birth 属性として保持する。</summary>
        Birth = 1,

        /// <summary>毎回その時点の値を読む。</summary>
        Current = 2,
    }

    public enum EffectSpawnerKind : byte
    {
        /// <summary>毎秒 <see cref="EffectSpawner.Rate"/> 個。</summary>
        Rate = 1,

        /// <summary>時刻 <see cref="EffectSpawner.Time"/> に <see cref="EffectSpawner.Count"/> 個(<see cref="EffectSpawner.Interval"/> &gt; 0 なら繰り返す)。</summary>
        Burst = 2,

        /// <summary>発生源が <see cref="EffectSpawner.Spacing"/> メートル進むごとに 1 個。</summary>
        PerDistance = 3,
    }

    public enum EffectLookKind : byte
    {
        Sprite = 0,
    }

    public enum EffectSpriteFacing : byte
    {
        /// <summary>カメラ正対。</summary>
        Camera = 0,

        /// <summary>速度方向に伸ばす(火花など)。</summary>
        Velocity = 1,
    }

    /// <summary>ランプ(0..1 → 値)の制御点。FloatRamp は Value.X だけを使う。</summary>
    public sealed class EffectRampStop
    {
        [ZnProperty] public float Time { get; set; }
        [ZnProperty] public Vector4 Value { get; set; }

        public EffectRampStop Clone() => (EffectRampStop)MemberwiseClone();
    }

    /// <summary>モジュールインスタンスの 1 パラメータの値。書かれていないパラメータはモジュールの既定値(定数)になる。</summary>
    public sealed class EffectParamValue
    {
        /// <summary>モジュールの <c>[Param]</c> フィールド名。</summary>
        [ZnProperty] public string Name { get; set; } = string.Empty;
        [ZnProperty] public EffectParamSource Source { get; set; }

        /// <summary>定数値、または乱数範囲の下限。</summary>
        [ZnProperty] public Vector4 Value { get; set; }

        /// <summary>乱数範囲の上限。</summary>
        [ZnProperty] public Vector4 Max { get; set; }

        /// <summary><see cref="EffectParamSource.Input"/> のときの Input 名。</summary>
        [ZnProperty] public string Input { get; set; } = string.Empty;
        [ZnProperty] public EffectInputCapture Capture { get; set; }

        /// <summary>ランプ型パラメータの制御点(Time 昇順でなくてよい。cook が並べる)。空ならモジュールの既定。</summary>
        [ZnProperty] public List<EffectRampStop> Stops { get; set; } = new();

        public EffectParamValue Clone()
        {
            var clone = (EffectParamValue)MemberwiseClone();
            clone.Stops = Stops.ConvertAll(s => s.Clone());
            return clone;
        }
    }

    /// <summary>
    /// スタック上のモジュール 1 つ。<see cref="Id"/> は乱数の salt にも使う(並べ替えても乱数が変わらない)。
    /// 段階(Init / Update / Evaluate)はモジュールが実装するインターフェースで決まり、実行順は段階内でのリスト順。
    /// </summary>
    public sealed class EffectModuleInstance
    {
        [ZnProperty] public Guid Id { get; set; } = Guid.NewGuid();

        /// <summary>モジュールの安定 id(<c>[EffectModule("Zen.Gravity", …)]</c> の第 1 引数)。</summary>
        [ZnProperty] public string Module { get; set; } = string.Empty;
        [ZnProperty] public bool Enabled { get; set; } = true;
        [ZnProperty] public List<EffectParamValue> Params { get; set; } = new();

        public EffectModuleInstance Clone()
        {
            var clone = (EffectModuleInstance)MemberwiseClone();
            clone.Params = Params.ConvertAll(p => p.Clone());
            return clone;
        }
    }

    public sealed class EffectSpawner
    {
        [ZnProperty] public Guid Id { get; set; } = Guid.NewGuid();
        [ZnProperty] public EffectSpawnerKind Kind { get; set; } = EffectSpawnerKind.Rate;
        [ZnProperty] public bool Enabled { get; set; } = true;
        [ZnProperty] public float Rate { get; set; } = 10f;
        [ZnProperty] public int Count { get; set; } = 10;
        [ZnProperty] public float Time { get; set; }
        [ZnProperty] public float Interval { get; set; }
        [ZnProperty] public float Spacing { get; set; } = 0.1f;

        public EffectSpawner Clone() => (EffectSpawner)MemberwiseClone();
    }

    public sealed class EffectLook
    {
        [ZnProperty] public EffectLookKind Kind { get; set; } = EffectLookKind.Sprite;
        [ZnProperty] public AssetId Material { get; set; }
        [ZnProperty] public EffectSpriteFacing Facing { get; set; }

        public EffectLook Clone() => (EffectLook)MemberwiseClone();
    }

    /// <summary>粒の集団 1 つ(EffectSystem.md §1)。Spawn / Behavior / Look の 3 欄。</summary>
    public sealed class EffectPart
    {
        public const int DefaultCapacity = 1024;
        public const int MaxCapacity = 1 << 20;

        [ZnProperty] public Guid Id { get; set; } = Guid.NewGuid();
        [ZnProperty] public string Name { get; set; } = "Part";
        [ZnProperty] public bool Enabled { get; set; } = true;

        /// <summary>同時に存在できる粒の最大数(cook 時固定)。</summary>
        [ZnProperty] public int Capacity { get; set; } = DefaultCapacity;
        [ZnProperty] public List<EffectSpawner> Spawn { get; set; } = new();
        [ZnProperty] public List<EffectModuleInstance> Behavior { get; set; } = new();
        [ZnProperty] public EffectLook Look { get; set; } = new();

        public EffectPart Clone()
        {
            var clone = (EffectPart)MemberwiseClone();
            clone.Spawn = Spawn.ConvertAll(s => s.Clone());
            clone.Behavior = Behavior.ConvertAll(m => m.Clone());
            clone.Look = Look.Clone();
            return clone;
        }
    }

    /// <summary>ゲームへ公開するパラメータ(型付き)。ランプ型は使えない。</summary>
    public sealed class EffectInput
    {
        [ZnProperty] public string Name { get; set; } = string.Empty;
        [ZnProperty] public EffectValueType Type { get; set; } = EffectValueType.Float;
        [ZnProperty] public Vector4 Default { get; set; }

        public EffectInput Clone() => (EffectInput)MemberwiseClone();
    }

    /// <summary>
    /// エフェクト資産(Docs/Design/EffectSystem.md)。構造(スタック・値)はこのデータ、処理は Slang モジュール。
    /// </summary>
    [AssetType("Zen.Effect")]
    public sealed class EffectAsset : Asset
    {
        [ZnProperty] public List<EffectInput> Inputs { get; set; } = new();

        /// <summary>固定 bounds(Effect ローカル・m)。</summary>
        [ZnProperty] public Vector3 BoundsMin { get; set; } = new(-1f, -1f, -1f);
        [ZnProperty] public Vector3 BoundsMax { get; set; } = new(1f, 1f, 1f);

        [ZnProperty] public List<EffectPart> Parts { get; set; } = new();

        /// <summary>読み込み直後・cook 前に null を空へ直す。</summary>
        public void EnsureShape()
        {
            Inputs ??= new List<EffectInput>();
            Parts ??= new List<EffectPart>();
            foreach (EffectPart part in Parts)
            {
                part.Spawn ??= new List<EffectSpawner>();
                part.Behavior ??= new List<EffectModuleInstance>();
                part.Look ??= new EffectLook();
                foreach (EffectModuleInstance module in part.Behavior)
                {
                    module.Params ??= new List<EffectParamValue>();
                    foreach (EffectParamValue value in module.Params)
                    {
                        value.Stops ??= new List<EffectRampStop>();
                        value.Name ??= string.Empty;
                        value.Input ??= string.Empty;
                    }
                }
            }
        }
    }

    /// <summary>"New > Effect"(火花 1 Part の雛形)。</summary>
    public sealed class EffectFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options) => EffectPresets.Sparks();
    }
}
