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

        /// <summary>Channel への参照(EffectChannel)。値はスタックで Channel 名に結び付ける。</summary>
        Channel = 9,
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

        /// <summary>Channel <see cref="EffectSpawner.Channel"/> の前フレームのイベント 1 件につき <see cref="EffectSpawner.Count"/> 個。</summary>
        FromChannel = 4,
    }

    /// <summary>
    /// 値の見せ方(エディタの部品だけが変わる。値・生成コードは同じ)。モジュールのパラメータは <c>[LinearColor]</c> で、
    /// Effect の Input は <see cref="EffectInput.Display"/> で選ぶ。色は float3 / float4 だけ。
    /// </summary>
    public enum EffectValueDisplay : byte
    {
        /// <summary>数値の欄。</summary>
        Value = 0,

        /// <summary>リニア色(エンジンの LinearColor と同じ意味。1 を超えてよい)。色見本 + 強さ(値 = 色 × 強さ)。</summary>
        LinearColor = 1,
    }

    /// <summary>粒の描き方(EffectSystem.md §3-2)。Ribbon は後続。</summary>
    public enum EffectRendererKind : byte
    {
        Sprite = 0,

        /// <summary>粒ごとにメッシュを 1 つ置く(破片・弾など)。1 Part あたり有効なもの 4 つまで。</summary>
        Mesh = 1,

        /// <summary>帯(トレイル・ビーム)。粒を RibbonId ごとに出生順で結ぶ。Part の粒は 2048 まで。</summary>
        Ribbon = 2,

        /// <summary>
        /// 水面変位(River.md §11。GDC 2023 Photon Water の displacement particles)。粒を画面ではなく水面変位バッファ(カメラ中心の
        /// 世界 XZ の窓)へ描き、水面の高さと法線を動かす = 波紋・航跡。半径 = Size.x × SizeScale の半分、振幅 = Color.a × WaterAmplitude(m)。
        /// </summary>
        WaterDisplacement = 3,
    }

    /// <summary>水面変位 Renderer の粒 1 つの形(River.md §11)。</summary>
    public enum EffectWaterProfile : byte
    {
        /// <summary>盛り上がり(中心が高い滑らかな丘。航跡・押しのけた水)。振幅を負にすると窪み。</summary>
        Bump = 0,

        /// <summary>輪(縁に波頭・内側に谷。Size を時間で大きくすると広がる波紋)。</summary>
        Ring = 1,
    }

    /// <summary>粒のライティング(EffectSystem.md §3-2)。</summary>
    public enum EffectLightingMode : byte
    {
        Unlit = 0,

        /// <summary>粒ごと: 粒の中心 1 点の照明を表示属性 LitColor に焼く(粒数分のコスト。重なりの多い煙向け)。</summary>
        PerParticle = 1,

        /// <summary>画素ごと: 面の法線(Sprite は球の法線)で照らす(Mesh・大きな粒向け。重なると重い)。</summary>
        PerPixel = 2,
    }

    /// <summary>Mesh Renderer の向き。回転(SpriteRotation)は前方向まわりのロール。</summary>
    public enum EffectMeshOrientation : byte
    {
        /// <summary>メッシュの +Y を速度方向へ(弾・破片)。速度が無ければワールド +Y。</summary>
        Velocity = 0,

        /// <summary>ワールド軸のまま(+Y まわりに回転)。</summary>
        World = 1,

        /// <summary>メッシュの +Z をカメラへ(板状のメッシュをビルボードに)。</summary>
        Camera = 2,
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

        /// <summary>Channel 型パラメータが結び付く Channel 名(空 = 何もしない)。</summary>
        [ZnProperty] public string Channel { get; set; } = string.Empty;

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

        /// <summary><see cref="EffectSpawnerKind.FromChannel"/> が読む Channel 名。</summary>
        [ZnProperty] public string Channel { get; set; } = string.Empty;

        public EffectSpawner Clone() => (EffectSpawner)MemberwiseClone();
    }

    /// <summary>
    /// Part の粒を描く方法 1 つ(EffectSystem.md §3-2)。Part が粒の生成とシミュレーションを持ち、Renderer はその粒(表示 SoA)を
    /// 読んで描くだけ = 同じ Part に何個付けても粒の数・更新処理は増えない。Part の並び順 = 描画順(半透明の前後)。
    /// </summary>
    public sealed class EffectRenderer
    {
        [ZnProperty] public Guid Id { get; set; } = Guid.NewGuid();
        [ZnProperty] public EffectRendererKind Kind { get; set; } = EffectRendererKind.Sprite;

        /// <summary>無効 = 描かない(シミュレーションと Channel への出力は続く)。</summary>
        [ZnProperty] public bool Enabled { get; set; } = true;

        /// <summary>
        /// 粒を描くマテリアル(Translucent / Additive。EffectSystem.md §3-2)。無効 = 組み込みの丸いスプライト。
        /// 粒の色はマテリアルグラフの Particle Color ノードで読む。Hard 参照(Effect と一緒にロードされる)。
        /// </summary>
        [ZnProperty] public HardAssetId<ZenEditor.Material.MaterialAsset> Material { get; set; }
        [ZnProperty] public EffectSpriteFacing Facing { get; set; }

        /// <summary>ソフトフェードの距離(m)。背後の不透明面との奥行き差がこれ以下で薄くする。0 = しない。</summary>
        [ZnProperty] public float SoftFade { get; set; } = 0.25f;

        /// <summary>SubUV フリップブックの列数・行数(1×1 = しない)。コマ番号は表示属性 SubUVIndex(Zen.SubUVAnimation など)。</summary>
        [ZnProperty] public int SubUVColumns { get; set; } = 1;
        [ZnProperty] public int SubUVRows { get; set; } = 1;

        /// <summary>粒のサイズに掛ける倍率(表示属性 Size × これ。同じ粒を小さな芯と大きな光芒で描くなど。Mesh は Size.x × これ = 一様スケール)。</summary>
        [ZnProperty] public float SizeScale { get; set; } = 1f;

        /// <summary>Mesh Renderer が置くメッシュ(Hard 参照 = Effect と一緒にロード)。無効 = 描かない。マテリアルは Material(全サブメッシュ共通)。</summary>
        [ZnProperty] public HardAssetId<ZenEditor.Core.Assets.StaticMeshAsset> Mesh { get; set; }

        /// <summary>Mesh Renderer の向き。</summary>
        [ZnProperty] public EffectMeshOrientation Orientation { get; set; }

        /// <summary>
        /// ライティング(EffectSystem.md §3-2)。Unlit = 色は表示基準(露出で割り戻す = 光源に依らず見たままの明るさ)。
        /// PerParticle = 粒の中心 1 点で照らして色に焼く(軽い。煙の既定)。PerPixel = 画素ごとに照らす(Mesh や大きな粒)。
        /// どちらも粒の色を反射率(0..1)として太陽(影・雲影)+ スカイ + ローカルライトの拡散で照らす。
        /// </summary>
        [ZnProperty] public EffectLightingMode Lighting { get; set; }

        /// <summary>Ribbon Renderer: 帯 1 本あたりのテクスチャの繰り返し数(u)。</summary>
        [ZnProperty] public float RibbonUvTiles { get; set; } = 1f;

        /// <summary>WaterDisplacement Renderer: 粒の形。</summary>
        [ZnProperty] public EffectWaterProfile WaterProfile { get; set; }

        /// <summary>WaterDisplacement Renderer: 振幅(m)。粒の高さ = Color.a × これ(負 = 窪み)。</summary>
        [ZnProperty] public float WaterAmplitude { get; set; } = 0.05f;

        /// <summary>WaterDisplacement Renderer: 泡の濃度(粒の泡 = Color.a × これ。航跡・波頭の白。負 = 泡を押しのける。0 = 泡なし)。</summary>
        [ZnProperty] public float WaterFoam { get; set; }

        /// <summary>
        /// 粒を奥行きで遠い順に描く(アルファブレンドの前後を正す。Sprite / Mesh)。加算合成だけの Renderer は順序が見た目に
        /// 効かないので切ってよい(ソートの GPU 時間が浮く)。Ribbon は帯の順で描くので使わない。
        /// </summary>
        [ZnProperty] public bool SortByDepth { get; set; } = true;

        public EffectRenderer Clone() => (EffectRenderer)MemberwiseClone();
    }

    /// <summary>粒の集団 1 つ(EffectSystem.md §1)。Spawn / Behavior / Renderers(Look 欄)の 3 欄。</summary>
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

        /// <summary>描き方(1 つ以上。並び = 描画順)。最後の 1 つは消せない(描かないなら無効にする)。</summary>
        [ZnProperty] public List<EffectRenderer> Renderers { get; set; } = new() { new EffectRenderer() };

        /// <summary>旧形式(Renderer が 1 つだった時代の Look)。読むだけ = <see cref="EffectAsset.EnsureShape"/> が Renderers へ移す。</summary>
        [ZnProperty(LegacyReadOnly = true)] public EffectRenderer? Look { get; set; }

        public EffectPart Clone()
        {
            var clone = (EffectPart)MemberwiseClone();
            clone.Spawn = Spawn.ConvertAll(s => s.Clone());
            clone.Behavior = Behavior.ConvertAll(m => m.Clone());
            clone.Renderers = Renderers.ConvertAll(r => r.Clone());
            clone.Look = null;
            return clone;
        }
    }

    /// <summary>
    /// Effect 内の Channel(EffectSystem.md §4)。v0 の payload は固定の EffectEvent(位置・速度・法線・色・値)。
    /// 容量と連鎖の深さの上限は Effect で共通(<see cref="EffectAsset.ChannelCapacity"/> / <see cref="EffectAsset.MaxGeneration"/>)。
    /// </summary>
    public sealed class EffectChannelDef
    {
        [ZnProperty] public string Name { get; set; } = string.Empty;

        public EffectChannelDef Clone() => (EffectChannelDef)MemberwiseClone();
    }

    /// <summary>ゲームへ公開するパラメータ(型付き)。ランプ型は使えない。</summary>
    public sealed class EffectInput
    {
        [ZnProperty] public string Name { get; set; } = string.Empty;
        [ZnProperty] public EffectValueType Type { get; set; } = EffectValueType.Float;
        [ZnProperty] public Vector4 Default { get; set; }

        /// <summary>エディタでの見せ方(float3 / float4 のときだけ色にできる)。</summary>
        [ZnProperty] public EffectValueDisplay Display { get; set; }

        public EffectInput Clone() => (EffectInput)MemberwiseClone();
    }

    /// <summary>参照先の Input 1 つへ渡す値の出どころ(EffectSystem.md §1-1)。</summary>
    public enum EffectReferenceInputSource : byte
    {
        /// <summary>定数(<see cref="EffectReferenceInput.Value"/>)。</summary>
        Constant = 0,

        /// <summary>親の Input(<see cref="EffectReferenceInput.Input"/>。型が同じものだけ)。</summary>
        Input = 1,
    }

    /// <summary>参照先の Input 1 つの結び付け。書かれていない Input は参照先の既定値。</summary>
    public sealed class EffectReferenceInput
    {
        /// <summary>参照先の Input 名。</summary>
        [ZnProperty] public string Name { get; set; } = string.Empty;
        [ZnProperty] public EffectReferenceInputSource Source { get; set; }
        [ZnProperty] public Vector4 Value { get; set; }

        /// <summary><see cref="EffectReferenceInputSource.Input"/> のときの親の Input 名。</summary>
        [ZnProperty] public string Input { get; set; } = string.Empty;

        public EffectReferenceInput Clone() => (EffectReferenceInput)MemberwiseClone();
    }

    /// <summary>
    /// 別 Effect の参照(EffectSystem.md §1-1)。cook で参照先の Part を親の Part の並びへ展開する。
    /// 変えられるのは配置と参照先の公開 Input だけ(中身を変えるなら参照先を直すか切り離す)。
    /// <see cref="Id"/> は乱数の salt と Channel の分離に使う(並び順は使わない)。
    /// </summary>
    public sealed class EffectReference
    {
        [ZnProperty] public Guid Id { get; set; } = Guid.NewGuid();
        [ZnProperty] public string Name { get; set; } = "Reference";
        [ZnProperty] public bool Enabled { get; set; } = true;

        /// <summary>参照先(内容を cook 時に焼き込む。ランタイムは参照先を別にロードしない)。</summary>
        [ZnProperty] public AssetId Effect { get; set; }

        /// <summary>親 Effect ローカルでの位置(m)・回転(度。ZXY 外部回転 = Transform と同じ)・一様スケール。</summary>
        [ZnProperty] public Vector3 Position { get; set; }
        [ZnProperty] public Vector3 Rotation { get; set; }
        [ZnProperty] public float Scale { get; set; } = 1f;

        [ZnProperty] public List<EffectReferenceInput> Inputs { get; set; } = new();

        /// <summary>親 Effect ローカルへの変換(列ベクトル規約 = m * v。列 0..2 = 軸、列 3 = 位置)。</summary>
        public Matrix44f LocalToParent() =>
            Matrix44f.FromScaleRotationTranslation(new Vector3(Scale, Scale, Scale), RotationQuaternion(), Position);

        /// <summary>回転(<see cref="Rotation"/> の度 → ZXY 外部回転のクォータニオン)。</summary>
        public Quaternion RotationQuaternion()
        {
            const float toRadians = MathF.PI / 180f;
            return Quaternion.FromEulerZXYEx(Rotation.X * toRadians, Rotation.Y * toRadians, Rotation.Z * toRadians);
        }

        public EffectReference Clone()
        {
            var clone = (EffectReference)MemberwiseClone();
            clone.Inputs = Inputs.ConvertAll(i => i.Clone());
            return clone;
        }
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

        [ZnProperty] public List<EffectChannelDef> Channels { get; set; } = new();

        /// <summary>別 Effect の参照(§1-1。1 段だけ = 参照先はさらに参照を持てない)。</summary>
        [ZnProperty] public List<EffectReference> References { get; set; } = new();

        /// <summary>Channel 1 本・1 フレームあたりのイベント数の上限(超えた分は捨てて数える)。</summary>
        [ZnProperty] public int ChannelCapacity { get; set; } = 256;

        /// <summary>イベントの連鎖の深さの上限(ゲームから書いたもの = 0、そこから生まれた粒が書くもの = 1 …)。</summary>
        [ZnProperty] public int MaxGeneration { get; set; } = 4;

        /// <summary>読み込み直後・cook 前に null を空へ直す。</summary>
        public void EnsureShape()
        {
            Inputs ??= new List<EffectInput>();
            Parts ??= new List<EffectPart>();
            Channels ??= new List<EffectChannelDef>();
            References ??= new List<EffectReference>();
            foreach (EffectReference reference in References)
            {
                reference.Name ??= string.Empty;
                reference.Inputs ??= new List<EffectReferenceInput>();
                foreach (EffectReferenceInput input in reference.Inputs)
                {
                    input.Name ??= string.Empty;
                    input.Input ??= string.Empty;
                }
            }
            foreach (EffectPart part in Parts)
            {
                part.Spawn ??= new List<EffectSpawner>();
                part.Behavior ??= new List<EffectModuleInstance>();
                part.Renderers ??= new List<EffectRenderer>();
                if (part.Look != null)
                {
                    // 旧形式: Look 1 つ → Renderer 1 つ(既定の Sprite を置き換える)。
                    part.Renderers.Clear();
                    part.Renderers.Add(part.Look);
                    part.Look = null;
                }
                if (part.Renderers.Count == 0)
                {
                    part.Renderers.Add(new EffectRenderer());
                }
                foreach (EffectSpawner spawner in part.Spawn)
                {
                    spawner.Channel ??= string.Empty;
                }
                foreach (EffectModuleInstance module in part.Behavior)
                {
                    module.Params ??= new List<EffectParamValue>();
                    foreach (EffectParamValue value in module.Params)
                    {
                        value.Stops ??= new List<EffectRampStop>();
                        value.Name ??= string.Empty;
                        value.Input ??= string.Empty;
                        value.Channel ??= string.Empty;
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
