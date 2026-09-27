using System.Collections.Generic;
using ZenEditor.Mathematics;

namespace ZenEditor.Effect
{
    /// <summary>
    /// 最初の到達点の 3 種類(EffectSystem.md §9)の雛形。New Asset の既定・テスト・ヘッドレス検証が使う。
    /// 値の単位はメートル・秒。
    /// </summary>
    public static class EffectPresets
    {
        /// <summary>火花: Burst + 円錐の初速 + 重力 + 年齢で色とサイズ。速度方向に伸ばして描く。</summary>
        public static EffectAsset Sparks()
        {
            var part = new EffectPart { Name = "Sparks", Capacity = 512 };
            part.Spawn.Add(new EffectSpawner { Kind = EffectSpawnerKind.Burst, Count = 60, Time = 0f, Interval = 0.5f });
            part.Behavior.AddRange(new[]
            {
                Module("Zen.Lifetime", Range("lifetime", 0.4f, 0.9f)),
                Module("Zen.SphereLocation", Const("radius", 0.05f)),
                Module("Zen.ConeVelocity", Range("speed", 4f, 8f), Const("angle", 35f)),
                Module("Zen.InitialColor", Const("color", new Vector4(4f, 2.4f, 0.8f, 1f))),
                Module("Zen.InitialSize", Const("size", new Vector4(0.06f, 0.06f, 0f, 0f))), // 細すぎると TAA で背景に溶ける
                Module("Zen.Gravity"),
                Module("Zen.Drag", Const("drag", 0.5f)),
                Module("Zen.Integrate"),
                Module("Zen.ColorOverLife", Ramp("color", (0f, new Vector4(1f, 1f, 1f, 1f)), (1f, new Vector4(1f, 0.3f, 0.1f, 0f)))),
                Module("Zen.SizeOverLife", Ramp("scale", (0f, new Vector4(1f)), (1f, new Vector4(0.5f)))),
            });
            part.Renderers[0].Facing = EffectSpriteFacing.Velocity;
            EffectAsset effect = Effect(part);
            // effect.simulate の実測(4 秒・原点)に余白を足した値。
            effect.BoundsMin = new Vector3(-3f, -1.5f, -3f);
            effect.BoundsMax = new Vector3(3.2f, 3f, 3f);
            return effect;
        }

        /// <summary>
        /// 移動する物体の煙: 移動距離あたりの spawn(出生位置を保持)+ 発生源の速度の引き継ぎ + 揺らぎ。
        /// Input "Strength" を表示値の不透明度へ Current で結ぶ(ゲーム側が毎フレーム濃さを変えられる)。
        /// </summary>
        public static EffectAsset MovingSmoke()
        {
            var part = new EffectPart { Name = "Smoke", Capacity = 1024 };
            part.Spawn.Add(new EffectSpawner { Kind = EffectSpawnerKind.PerDistance, Spacing = 0.05f });
            part.Spawn.Add(new EffectSpawner { Kind = EffectSpawnerKind.Rate, Rate = 5f });
            part.Behavior.AddRange(new[]
            {
                Module("Zen.Lifetime", Range("lifetime", 2f, 3.5f)),
                Module("Zen.SphereLocation", Const("radius", 0.1f)),
                Module("Zen.ConeVelocity", Range("speed", 0.3f, 0.6f), Const("angle", 25f)),
                Module("Zen.InheritVelocity", Const("scale", 0.3f)),
                Module("Zen.InitialColor", Const("color", new Vector4(0.5f, 0.5f, 0.5f, 0.6f))),
                Module("Zen.InitialSize", Range("size", new Vector4(0.3f, 0.3f, 0f, 0f), new Vector4(0.5f, 0.5f, 0f, 0f))),
                Module("Zen.InitialRotation", Range("degrees", 0f, 360f)),
                Module("Zen.Turbulence", Const("strength", 0.8f)),
                Module("Zen.Drag", Const("drag", 1.5f)),
                Module("Zen.Integrate"),
                Module("Zen.ColorOverLife", Ramp("color",
                    (0f, new Vector4(1f, 1f, 1f, 0f)), (0.1f, new Vector4(1f, 1f, 1f, 1f)), (1f, new Vector4(1f, 1f, 1f, 0f)))),
                Module("Zen.SizeOverLife", Ramp("scale", (0f, new Vector4(0.5f)), (1f, new Vector4(2.5f)))),
                Module("Zen.RotationRate", Const("degreesPerSecond", 20f)),
                Module("Zen.ScaleAlpha", Input("alpha", "Strength", EffectInputCapture.Current)),
            });
            EffectAsset effect = Effect(part);
            effect.Inputs.Add(new EffectInput { Name = "Strength", Type = EffectValueType.Float, Default = new Vector4(1f, 0f, 0f, 0f) });
            effect.BoundsMin = new Vector3(-3f, -1f, -3f);
            effect.BoundsMax = new Vector3(3f, 4f, 3f);
            return effect;
        }

        /// <summary>
        /// 衝突する破片: 深度衝突で跳ね、速くぶつかったら Channel "Impacts" にイベントを出す。
        /// 2 つ目の Part(HitSparks)が前フレームのイベント 1 件につき 5 個の火花を当たった面から出す(EffectSystem.md §4)。
        /// </summary>
        public static EffectAsset Debris()
        {
            var part = new EffectPart { Name = "Debris", Capacity = 256 };
            part.Spawn.Add(new EffectSpawner { Kind = EffectSpawnerKind.Burst, Count = 20, Time = 0f, Interval = 2f });
            part.Behavior.AddRange(new[]
            {
                Module("Zen.Lifetime", Range("lifetime", 3f, 4f)),
                Module("Zen.SphereLocation", Const("radius", 0.2f)),
                Module("Zen.ConeVelocity", Range("speed", 3f, 6f), Const("angle", 50f)),
                Module("Zen.InitialColor", Const("color", new Vector4(0.3f, 0.25f, 0.2f, 1f))),
                Module("Zen.InitialSize", Range("size", new Vector4(0.05f, 0.05f, 0f, 0f), new Vector4(0.1f, 0.1f, 0f, 0f))),
                Module("Zen.InitialRotation", Range("degrees", 0f, 360f)),
                Module("Zen.Gravity"),
                Module("Zen.Drag", Const("drag", 0.1f)),
                Module("Zen.Integrate"),
                Module("Zen.CollideDepth", Const("bounce", 0.4f), ChannelRef("hitChannel", "Impacts"), Const("hitMinSpeed", 1.5f)),
                Module("Zen.RotationRate", Const("degreesPerSecond", 180f)),
            });

            var sparks = new EffectPart { Name = "HitSparks", Capacity = 512 };
            sparks.Spawn.Add(new EffectSpawner { Kind = EffectSpawnerKind.FromChannel, Channel = "Impacts", Count = 5 });
            sparks.Behavior.AddRange(new[]
            {
                Module("Zen.Lifetime", Range("lifetime", 0.2f, 0.45f)),
                Module("Zen.EventLocation", Const("offset", 0.02f)),
                Module("Zen.EventVelocity", Range("speed", 1.5f, 3.5f), Const("angle", 70f)),
                Module("Zen.InitialColor", Const("color", new Vector4(4f, 2.2f, 0.7f, 1f))),
                Module("Zen.InitialSize", Const("size", new Vector4(0.04f, 0.04f, 0f, 0f))),
                Module("Zen.Gravity"),
                Module("Zen.Integrate"),
                Module("Zen.ColorOverLife", Ramp("color", (0f, new Vector4(1f, 1f, 1f, 1f)), (1f, new Vector4(1f, 0.3f, 0.1f, 0f)))),
            });
            sparks.Renderers[0].Facing = EffectSpriteFacing.Velocity;

            EffectAsset effect = Effect(part);
            effect.Parts.Add(sparks);
            effect.Channels.Add(new EffectChannelDef { Name = "Impacts" });
            effect.BoundsMin = new Vector3(-5f, -2f, -5f);
            effect.BoundsMax = new Vector3(5f, 5f, 5f);
            return effect;
        }

        // -----------------------------------------------------------------------------------------

        private static EffectAsset Effect(EffectPart part)
        {
            var effect = new EffectAsset();
            effect.Parts.Add(part);
            return effect;
        }

        public static EffectModuleInstance Module(string id, params EffectParamValue[] values) =>
            new() { Module = id, Params = new List<EffectParamValue>(values) };

        public static EffectParamValue Const(string name, float value) =>
            new() { Name = name, Source = EffectParamSource.Constant, Value = new Vector4(value, 0f, 0f, 0f) };

        public static EffectParamValue Const(string name, Vector4 value) =>
            new() { Name = name, Source = EffectParamSource.Constant, Value = value };

        public static EffectParamValue Range(string name, float min, float max) =>
            new() { Name = name, Source = EffectParamSource.RandomRange, Value = new Vector4(min, 0f, 0f, 0f), Max = new Vector4(max, 0f, 0f, 0f) };

        public static EffectParamValue Range(string name, Vector4 min, Vector4 max) =>
            new() { Name = name, Source = EffectParamSource.RandomRange, Value = min, Max = max };

        public static EffectParamValue ChannelRef(string name, string channel) =>
            new() { Name = name, Source = EffectParamSource.Constant, Channel = channel };

        public static EffectParamValue Input(string name, string input, EffectInputCapture capture = EffectInputCapture.Default) =>
            new() { Name = name, Source = EffectParamSource.Input, Input = input, Capture = capture };

        public static EffectParamValue Ramp(string name, params (float Time, Vector4 Value)[] stops)
        {
            var value = new EffectParamValue { Name = name, Source = EffectParamSource.Constant };
            foreach ((float t, Vector4 v) in stops)
            {
                value.Stops.Add(new EffectRampStop { Time = t, Value = v });
            }
            return value;
        }
    }
}
