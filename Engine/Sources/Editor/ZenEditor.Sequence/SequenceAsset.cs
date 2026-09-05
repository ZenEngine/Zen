using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Sequence
{
    /// <summary>バインディングの種類(CutsceneModel.md §2-3。自動名前解決は無い)。</summary>
    public enum SequenceBindingKind : byte
    {
        /// <summary>レベル側エンティティ(SequenceBindingComponent の Guid で結ぶ)。</summary>
        Possessable = 0,
        /// <summary>Prefab を再生時に生成し、寿命をシーケンスが所有する。</summary>
        Spawnable = 1,
    }

    /// <summary>キーから次のキーまでの補間(product の interp と同値)。</summary>
    public enum SequenceInterpolation : byte
    {
        Constant = 0,
        Linear = 1,
        Cubic = 2,
    }

    /// <summary>傾きの決め方(編集表現だけの概念。cook 後は傾きの数値だけが残る)。</summary>
    public enum SequenceTangentMode : byte
    {
        Auto = 0,
        AutoSmooth = 1,
        Flat = 2,
        User = 3,
        Broken = 4,
    }

    /// <summary>最初のキーより前 / 最後のキーより後の振る舞い(product と同値)。</summary>
    public enum SequenceExtrapolation : byte
    {
        Constant = 0,
        Linear = 1,
        Cycle = 2,
        CycleWithOffset = 3,
        Oscillate = 4,
    }

    /// <summary>Property トラックが書く値の型(ComponentFieldAccess の blittable 制約に従う)。チャンネル数を決める。</summary>
    public enum SequenceValueKind : byte
    {
        Float = 0,
        Vector3 = 1,
        Bool = 2,
        Enum = 3,
        Color = 4,
    }

    /// <summary>カーブのキー。時刻は int64 tick、傾きは「値 / 秒」(レート変更に耐える)。</summary>
    public sealed class SequenceKey
    {
        [ZnProperty] public long Tick { get; set; }
        [ZnProperty] public float Value { get; set; }
        [ZnProperty] public float InSlope { get; set; }
        [ZnProperty] public float OutSlope { get; set; }
        [ZnProperty] public SequenceInterpolation Interpolation { get; set; } = SequenceInterpolation.Cubic;
        [ZnProperty] public SequenceTangentMode TangentMode { get; set; } = SequenceTangentMode.Auto;
    }

    /// <summary>スカラカーブ 1 本(tick 昇順・同時刻なし。cook が保証し直す)。</summary>
    public sealed class SequenceCurve
    {
        [ZnProperty] public List<SequenceKey> Keys { get; set; } = new();
        [ZnProperty] public SequenceExtrapolation PreExtrapolation { get; set; }
        [ZnProperty] public SequenceExtrapolation PostExtrapolation { get; set; }
    }

    /// <summary>
    /// バインディングスロット。トラックは <see cref="Id"/>(シーケンス内で安定)で参照する。
    /// Possessable の解決キーは <see cref="BindingGuid"/>(レベル側コンポーネントに同じ Guid を持たせる)。
    /// <see cref="EntityHint"/> はエディタが名前表示や Property ピッカーのために使う非権威なヒント(レベル内 EntityId)。
    /// </summary>
    public sealed class SequenceBinding
    {
        [ZnProperty] public Guid Id { get; set; }
        [ZnProperty] public SequenceBindingKind Kind { get; set; }
        [ZnProperty] public Guid BindingGuid { get; set; }
        [ZnProperty] public ulong EntityHint { get; set; }
        [ZnProperty] public string Name { get; set; } = string.Empty;
        /// <summary>Spawnable の Prefab(Possessable は未使用)。</summary>
        [ZnProperty] public AssetId Prefab { get; set; }
    }

    /// <summary>カメラカット区間 [Start, End)。<see cref="Binding"/> はカメラを持つスロット。</summary>
    public sealed class SequenceCameraCut
    {
        [ZnProperty] public long Start { get; set; }
        [ZnProperty] public long End { get; set; }
        [ZnProperty] public Guid Binding { get; set; }
    }

    /// <summary>TRS トラック。チャンネルは 9 本固定(位置 xyz / 回転オイラー角 xyz(度) / スケール xyz)。</summary>
    public sealed class SequenceTransformTrack
    {
        public const int ChannelCount = 9;
        public static readonly string[] ChannelNames =
        {
            "Location.X", "Location.Y", "Location.Z",
            "Rotation.X", "Rotation.Y", "Rotation.Z",
            "Scale.X", "Scale.Y", "Scale.Z",
        };

        [ZnProperty] public Guid Binding { get; set; }
        [ZnProperty] public List<SequenceCurve> Channels { get; set; } = new();

        /// <summary>チャンネルを 9 本に揃える(不足を補い・余りは落とす)。</summary>
        public void EnsureChannels()
        {
            while (Channels.Count < ChannelCount) { Channels.Add(new SequenceCurve()); }
            if (Channels.Count > ChannelCount) { Channels.RemoveRange(ChannelCount, Channels.Count - ChannelCount); }
        }
    }

    /// <summary>
    /// コンポーネントのフィールドを書くトラック。名前は編集表現の真実で、cook が FNV-1a(HashReflectedName と同値)へ解決する。
    /// チャンネル数は <see cref="Kind"/> が決める(<see cref="ChannelCountOf"/>)。
    /// </summary>
    public sealed class SequencePropertyTrack
    {
        [ZnProperty] public Guid Binding { get; set; }
        [ZnProperty] public string ComponentType { get; set; } = string.Empty;
        [ZnProperty] public string Field { get; set; } = string.Empty;
        [ZnProperty] public SequenceValueKind Kind { get; set; }
        [ZnProperty] public List<SequenceCurve> Channels { get; set; } = new();

        public string Path => $"{ComponentType}.{Field}";

        public static int ChannelCountOf(SequenceValueKind kind) => kind switch
        {
            SequenceValueKind.Vector3 => 3,
            SequenceValueKind.Color => 4,
            _ => 1,
        };

        public static bool IsStepOnly(SequenceValueKind kind) => kind is SequenceValueKind.Bool or SequenceValueKind.Enum;

        public static string ChannelName(SequenceValueKind kind, int channel) => kind switch
        {
            SequenceValueKind.Vector3 => channel switch { 0 => "X", 1 => "Y", _ => "Z" },
            SequenceValueKind.Color => channel switch { 0 => "R", 1 => "G", 2 => "B", _ => "A" },
            _ => "Value",
        };

        public void EnsureChannels()
        {
            int n = ChannelCountOf(Kind);
            while (Channels.Count < n) { Channels.Add(new SequenceCurve()); }
            if (Channels.Count > n) { Channels.RemoveRange(n, Channels.Count - n); }
        }
    }

    /// <summary>アニメクリップ区間。シーケンスの tick がクリップ時刻を駆動する(自走しない)。</summary>
    public sealed class SequenceAnimClipSection
    {
        [ZnProperty] public long Start { get; set; }
        [ZnProperty] public long End { get; set; }
        [ZnProperty] public AssetId Clip { get; set; }
        /// <summary>区間開始時のクリップ側 tick(頭出し)。</summary>
        [ZnProperty] public long ClipStartTick { get; set; }
        [ZnProperty] public float Rate { get; set; } = 1;
        [ZnProperty] public bool Loop { get; set; }
    }

    public sealed class SequenceAnimClipTrack
    {
        [ZnProperty] public Guid Binding { get; set; }
        [ZnProperty] public List<SequenceAnimClipSection> Sections { get; set; } = new();
    }

    public sealed class SequenceEventKey
    {
        [ZnProperty] public long Tick { get; set; }
        [ZnProperty] public string Name { get; set; } = string.Empty;
    }

    /// <summary>イベント列。<see cref="Binding"/> = Guid.Empty はシーケンス全体のイベント。</summary>
    public sealed class SequenceEventTrack
    {
        [ZnProperty] public Guid Binding { get; set; }
        [ZnProperty] public List<SequenceEventKey> Keys { get; set; } = new();
    }

    public sealed class SequenceVisibilitySection
    {
        [ZnProperty] public long Start { get; set; }
        [ZnProperty] public long End { get; set; }
    }

    /// <summary>可視区間列。区間内 = active。</summary>
    public sealed class SequenceVisibilityTrack
    {
        [ZnProperty] public Guid Binding { get; set; }
        [ZnProperty] public List<SequenceVisibilitySection> Sections { get; set; } = new();
    }

    /// <summary>ルーラに置く目印(マーク)。評価には関係しない編集用の印。</summary>
    public sealed class SequenceMarkedFrame
    {
        [ZnProperty] public long Tick { get; set; }
        [ZnProperty] public string Label { get; set; } = string.Empty;
    }

    /// <summary>
    /// シーケンス(カットシーン)の編集表現(CutsceneModel.md §2-1 の第 1 層)。
    /// <list type="bullet">
    ///   <item>時間は int64 tick + 有理レート(<see cref="RateNumerator"/>/<see cref="RateDenominator"/>)。秒は API 境界で 1 回だけ変換。</item>
    ///   <item>トラック語彙は固定 6 種。バインディング参照は <see cref="SequenceBinding.Id"/>(Guid)。</item>
    ///   <item>cook 産物は同じ型 ID の ZPRB(SequenceProduct)。ランタイムはソースを読まない。</item>
    /// </list>
    /// </summary>
    [AssetType(0x4E514553u)] // 'SEQN'。C++ kSequenceAssetTypeId と一致
    public sealed class SequenceAsset : Asset
    {
        [ZnProperty] public uint RateNumerator { get; set; } = 30;
        [ZnProperty] public uint RateDenominator { get; set; } = 1;
        /// <summary>シーケンス長(tick)。</summary>
        [ZnProperty] public long Duration { get; set; } = 150;

        /// <summary>エディタの再生範囲(ワークエリア)の開始。ループと先頭/末尾ジャンプの範囲。</summary>
        [ZnProperty] public long PlaybackStart { get; set; }

        /// <summary>再生範囲の終了(-1 = <see cref="Duration"/> に追従)。</summary>
        [ZnProperty] public long PlaybackEnd { get; set; } = -1;

        /// <summary>ルーラの目印(編集用)。</summary>
        [ZnProperty] public List<SequenceMarkedFrame> MarkedFrames { get; set; } = new();

        /// <summary>実効の再生範囲(終了は Duration にクランプ)。</summary>
        public (long Start, long End) EffectivePlaybackRange
        {
            get
            {
                long end = PlaybackEnd < 0 ? Duration : Math.Min(PlaybackEnd, Duration);
                long start = Math.Clamp(PlaybackStart, 0, Math.Max(0, end - 1));
                return (start, Math.Max(end, start + 1));
            }
        }

        [ZnProperty] public List<SequenceBinding> Bindings { get; set; } = new();
        [ZnProperty] public List<SequenceCameraCut> CameraCuts { get; set; } = new();
        [ZnProperty] public List<SequenceTransformTrack> TransformTracks { get; set; } = new();
        [ZnProperty] public List<SequencePropertyTrack> PropertyTracks { get; set; } = new();
        [ZnProperty] public List<SequenceAnimClipTrack> AnimClipTracks { get; set; } = new();
        [ZnProperty] public List<SequenceEventTrack> EventTracks { get; set; } = new();
        [ZnProperty] public List<SequenceVisibilityTrack> VisibilityTracks { get; set; } = new();

        public SequenceBinding? FindBinding(Guid id)
        {
            foreach (SequenceBinding b in Bindings)
            {
                if (b.Id == id) { return b; }
            }
            return null;
        }

        /// <summary>バインディングとそれを参照する全トラックを外す。</summary>
        public void RemoveBinding(Guid id)
        {
            Bindings.RemoveAll(b => b.Id == id);
            CameraCuts.RemoveAll(c => c.Binding == id);
            TransformTracks.RemoveAll(t => t.Binding == id);
            PropertyTracks.RemoveAll(t => t.Binding == id);
            AnimClipTracks.RemoveAll(t => t.Binding == id);
            EventTracks.RemoveAll(t => t.Binding == id);
            VisibilityTracks.RemoveAll(t => t.Binding == id);
        }
    }

    /// <summary>空のシーケンス(30fps・5 秒)を新規作成する("New > Sequence")。</summary>
    public sealed class SequenceFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options) => new SequenceAsset();
    }
}
