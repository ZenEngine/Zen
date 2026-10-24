using System;
using System.Collections.Generic;
using System.ComponentModel;
using ZenEditor.Core.Sync;
using ZenEditor.Settings;

namespace ZenEditor.ScriptData
{
    /// <summary>衝突応答(C++ PhysicsCollisionResponse と値一致。2bit)。</summary>
    public enum CollisionResponse : byte
    {
        Ignore = 0,
        Overlap = 1,
        Block = 2,
    }

    /// <summary>衝突チャネル 1 本(bit 0..31 + 名前 + 新しい形状がこのチャネルへ持つ既定応答)。</summary>
    public sealed record class CollisionChannelSetting
    {
        [DisplayName("Name")]
        public string Name { get; set; } = string.Empty;

        /// <summary>チャネル番号(0..31)。0..7 はエンジン既定(WorldStatic..Destructible)。</summary>
        [DisplayName("Bit")]
        public int Bit { get; set; }

        [DisplayName("Default response")]
        public CollisionResponse DefaultResponse { get; set; } = CollisionResponse.Block;
    }

    /// <summary>プリセット内の「あるチャネルへの応答」1 本。</summary>
    public sealed record class CollisionResponseSetting
    {
        [DisplayName("Channel")]
        public string Channel { get; set; } = string.Empty;

        [DisplayName("Response")]
        public CollisionResponse Response { get; set; } = CollisionResponse.Block;
    }

    /// <summary>衝突プリセット(名前 → 種別チャネル + チャネルごとの応答。書かれていないチャネルは <see cref="DefaultResponse"/>)。</summary>
    public sealed record class CollisionPresetSetting
    {
        [DisplayName("Name")]
        public string Name { get; set; } = string.Empty;

        /// <summary>このプリセットを持つ形状の種別チャネル(名前)。</summary>
        [DisplayName("Object type")]
        public string ObjectType { get; set; } = "WorldStatic";

        /// <summary>個別に書かれていないチャネルへの応答。</summary>
        [DisplayName("Default response")]
        public CollisionResponse DefaultResponse { get; set; } = CollisionResponse.Block;

        [DisplayName("Responses")]
        public List<CollisionResponseSetting> Responses { get; set; } = new();

        public CollisionPresetSetting With(string channel, CollisionResponse response)
        {
            Responses.Add(new CollisionResponseSetting { Channel = channel, Response = response });
            return this;
        }
    }

    /// <summary>
    /// 衝突チャネルのプロジェクト設定(Docs/Design/CollisionChannels.md)。保存先はプロジェクトの <c>Config/Collision.toml</c>。
    /// UE の Project Settings &gt; Collision と同形: チャネル(bit 定義)と、名前で参照するプリセット(種別 + 応答表)。
    /// cook が ProjectSettingsProduct へ焼き、PIE は SceneGameSettingsMsg で送る。コンポーネント側は
    /// プリセット名(空 = カスタム)+ 種別チャネル + 応答表(32 × 2bit)を持つ。
    /// </summary>
    [SettingsFile(SettingsFileType.PerProject, FileName = FileName)]
    [SettingsUsage(SettingsUsage.Game)] // 配布するゲームの設定 = ProjectSettingsCook が焼く
    public sealed class CollisionProjectSettings : ISettingsUIProvider
    {
        public const string FileName = "Collision";

        /// <summary>チャネル本数(C++ kPhysicsCollisionChannelCount)。</summary>
        public const int ChannelCount = 32;

        public string SettingsTitle => "Collision";


        public int SettingsOrder => 31;

        [DisplayName("Channels")]
        [Category("Collision")]
        [Description("衝突チャネル(最大 32 本)。0..7 はエンジン既定。番号を変えると保存済みのカスタム応答表がずれる")]
        public List<CollisionChannelSetting> Channels { get; set; } = DefaultChannels();

        [DisplayName("Presets")]
        [Category("Collision")]
        [Description("名前で参照する衝突設定(種別チャネル + チャネルごとの応答)。コンポーネントの Collision Preset がこれを指す")]
        public List<CollisionPresetSetting> Presets { get; set; } = DefaultPresets();

        /// <summary>エンジン既定のチャネル(bit 0..7)。ゲーム固有のチャネルは 8 以降に足す。</summary>
        public static List<CollisionChannelSetting> DefaultChannels() => new()
        {
            new() { Name = "WorldStatic", Bit = 0 },
            new() { Name = "WorldDynamic", Bit = 1 },
            new() { Name = "Pawn", Bit = 2 },
            new() { Name = "Visibility", Bit = 3 },
            new() { Name = "Camera", Bit = 4 },
            new() { Name = "PhysicsBody", Bit = 5 },
            new() { Name = "Vehicle", Bit = 6 },
            new() { Name = "Destructible", Bit = 7 },
        };

        /// <summary>エンジン既定のプリセット(UE の既定プロファイルと同名・同意味)。</summary>
        public static List<CollisionPresetSetting> DefaultPresets() => new()
        {
            new() { Name = "NoCollision", ObjectType = "WorldStatic", DefaultResponse = CollisionResponse.Ignore },
            new() { Name = "BlockAll", ObjectType = "WorldStatic" },
            new() { Name = "OverlapAll", ObjectType = "WorldStatic", DefaultResponse = CollisionResponse.Overlap },
            new() { Name = "BlockAllDynamic", ObjectType = "WorldDynamic" },
            new() { Name = "OverlapAllDynamic", ObjectType = "WorldDynamic", DefaultResponse = CollisionResponse.Overlap },
            new CollisionPresetSetting { Name = "IgnoreOnlyPawn", ObjectType = "WorldDynamic" }
                .With("Pawn", CollisionResponse.Ignore).With("Vehicle", CollisionResponse.Ignore),
            new CollisionPresetSetting { Name = "OverlapOnlyPawn", ObjectType = "WorldDynamic", DefaultResponse = CollisionResponse.Ignore }
                .With("Pawn", CollisionResponse.Overlap).With("Vehicle", CollisionResponse.Overlap),
            new CollisionPresetSetting { Name = "Pawn", ObjectType = "Pawn" }
                .With("Visibility", CollisionResponse.Ignore),
            new CollisionPresetSetting { Name = "Spectator", ObjectType = "Pawn", DefaultResponse = CollisionResponse.Ignore }
                .With("WorldStatic", CollisionResponse.Block),
            new CollisionPresetSetting { Name = "CharacterMesh", ObjectType = "Pawn" }
                .With("Pawn", CollisionResponse.Ignore).With("Vehicle", CollisionResponse.Ignore)
                .With("Visibility", CollisionResponse.Ignore),
            new CollisionPresetSetting { Name = "PhysicsActor", ObjectType = "PhysicsBody" },
            new CollisionPresetSetting { Name = "Destructible", ObjectType = "Destructible" },
            new CollisionPresetSetting { Name = "InvisibleWall", ObjectType = "WorldStatic" }
                .With("Visibility", CollisionResponse.Ignore),
            new CollisionPresetSetting { Name = "InvisibleWallDynamic", ObjectType = "WorldDynamic" }
                .With("Visibility", CollisionResponse.Ignore),
            new CollisionPresetSetting { Name = "Trigger", ObjectType = "WorldDynamic", DefaultResponse = CollisionResponse.Overlap }
                .With("Visibility", CollisionResponse.Ignore),
            new CollisionPresetSetting { Name = "Ragdoll", ObjectType = "PhysicsBody" }
                .With("Pawn", CollisionResponse.Ignore).With("Visibility", CollisionResponse.Ignore),
            new CollisionPresetSetting { Name = "Vehicle", ObjectType = "Vehicle" },
            new CollisionPresetSetting { Name = "UI", ObjectType = "WorldDynamic", DefaultResponse = CollisionResponse.Overlap }
                .With("Visibility", CollisionResponse.Block),
        };

        /// <summary>チャネル名 → bit(未知の名前は null)。</summary>
        public int? FindChannelBit(string name)
        {
            foreach (CollisionChannelSetting channel in Channels)
            {
                if (string.Equals(channel.Name, name, StringComparison.Ordinal) && channel.Bit is >= 0 and < ChannelCount)
                {
                    return channel.Bit;
                }
            }
            return null;
        }

        /// <summary>
        /// 応答表を 2bit × 32 に詰める(C++ PhysicsCollisionProfile::responses と同じ並び)。書かれていないチャネルは
        /// preset の DefaultResponse、定義に無いチャネル(bit)も同じ。未知のチャネル名の行は無視する。
        /// </summary>
        public ulong PackResponses(CollisionPresetSetting preset)
        {
            ulong packed = Fill(preset.DefaultResponse);
            foreach (CollisionResponseSetting entry in preset.Responses)
            {
                if (FindChannelBit(entry.Channel) is { } bit)
                {
                    packed = SetResponse(packed, bit, entry.Response);
                }
            }
            return packed;
        }

        /// <summary>全チャネルを同じ応答で埋めた表。</summary>
        public static ulong Fill(CollisionResponse response)
        {
            ulong packed = 0;
            for (int bit = 0; bit < ChannelCount; bit++)
            {
                packed |= (ulong)response << (bit * 2);
            }
            return packed;
        }

        public static CollisionResponse GetResponse(ulong packed, int bit)
        {
            if (bit is < 0 or >= ChannelCount)
            {
                return CollisionResponse.Block;
            }
            ulong value = (packed >> (bit * 2)) & 3ul;
            return value >= 2 ? CollisionResponse.Block : (CollisionResponse)value;
        }

        public static ulong SetResponse(ulong packed, int bit, CollisionResponse response)
        {
            if (bit is < 0 or >= ChannelCount)
            {
                return packed;
            }
            int shift = bit * 2;
            return (packed & ~(3ul << shift)) | ((ulong)response << shift);
        }

        /// <summary>wire/ランタイムへ渡す形(チャネル = bit + 名前 + 既定応答、プリセット = 名前 + 種別 bit + 応答表)。</summary>
        public IReadOnlyList<CollisionChannelInfo> ToChannelInfos()
        {
            var result = new List<CollisionChannelInfo>();
            foreach (CollisionChannelSetting channel in Channels)
            {
                if (channel.Bit is >= 0 and < ChannelCount && !string.IsNullOrEmpty(channel.Name))
                {
                    result.Add(new CollisionChannelInfo(channel.Name, (byte)channel.Bit, (byte)channel.DefaultResponse));
                }
            }
            return result;
        }

        public IReadOnlyList<CollisionPresetInfo> ToPresetInfos()
        {
            var result = new List<CollisionPresetInfo>();
            foreach (CollisionPresetSetting preset in Presets)
            {
                if (string.IsNullOrEmpty(preset.Name))
                {
                    continue;
                }
                byte objectChannel = (byte)(FindChannelBit(preset.ObjectType) ?? 0);
                result.Add(new CollisionPresetInfo(preset.Name, objectChannel, PackResponses(preset)));
            }
            return result;
        }
    }
}
