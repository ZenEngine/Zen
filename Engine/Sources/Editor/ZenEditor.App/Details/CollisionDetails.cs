using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using ZenEditor.Core.Sync;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.Reflection;

namespace ZenEditor.App.Details
{
    /// <summary>
    /// 衝突チャネル(Docs/Design/CollisionChannels.md)の詳細パネル customization。対象 = ColliderComponent 派生 /
    /// CharacterControllerComponent / TerrainComponent(いずれも `_collisionPreset` / `_objectChannel` / `_collisionResponses` を持つ)。
    ///
    /// <para>生のプロパティ(プリセット名の文字列・チャネル番号・64bit の応答表)は人が読めないので隠し、UE の Collision 節と同じ
    /// 見せ方にする: Collision Preset(コンボ。Custom + プロジェクト設定のプリセット)/ Object Type(チャネル名のコンボ)/
    /// チャネルごとの応答(Ignore / Overlap / Block のコンボ)。プリセットを選ぶと Object Type と応答表は読み取り専用になり、
    /// プリセットの値を映す(ランタイムは名前で解決し直すので、プロジェクト設定側の変更が全配置に効く)。</para>
    ///
    /// <para>チャネル名/プリセットは <see cref="IGameSettingsSource"/>(Config/Collision.toml の読み口)から取る。読み口が無い/空なら
    /// エンジン既定の 8 チャネル名だけで組む。複数選択は触らない(生の行が出る)。</para>
    /// </summary>
    internal sealed class CollisionDetails : IDetailCustomization
    {
        private const string PresetProperty = "_collisionPreset";
        private const string ChannelProperty = "_objectChannel";
        private const string ResponsesProperty = "_collisionResponses";
        private const string Category = "Collision";
        private const string CustomPreset = "Custom";
        private const string EditorClass = "detail-editor";
        private const int ChannelCount = 32;
        private static readonly string[] ResponseNames = { "Ignore", "Overlap", "Block" };
        private static readonly string[] EngineChannels =
            { "WorldStatic", "WorldDynamic", "Pawn", "Visibility", "Camera", "PhysicsBody", "Vehicle", "Destructible" };

        private readonly IGameSettingsSource? _settings;

        public CollisionDetails(IGameSettingsSource? settings)
        {
            _settings = settings;
        }

        public void CustomizeDetails(IDetailLayoutBuilder builder)
        {
            PropertyHandle? preset = builder.GetProperty(PresetProperty);
            PropertyHandle? channel = builder.GetProperty(ChannelProperty);
            PropertyHandle? responses = builder.GetProperty(ResponsesProperty);
            if (preset == null || channel == null || responses == null || builder.SelectedTargets.Count != 1)
            {
                return; // スキーマが違う(将来のリネーム)/複数選択 = 生の行のまま
            }
            builder.HideProperty(PresetProperty);
            builder.HideProperty(ChannelProperty);
            builder.HideProperty(ResponsesProperty);
            IDetailCategoryBuilder category = builder.EditCategory(Category, displayName: "Collision", sortOrder: 50);

            IReadOnlyList<CollisionChannelInfo> channels = ChannelsOrDefaults();
            IReadOnlyList<CollisionPresetInfo> presets = _settings?.CollisionPresets ?? Array.Empty<CollisionPresetInfo>();
            string presetName = preset.GetString();
            CollisionPresetInfo? active = presets.FirstOrDefault(p => p.Name == presetName);
            bool custom = string.IsNullOrEmpty(presetName) || active == null;
            // 表示する値: プリセットが有効ならその値(コンポーネントの生値は無視される)、無ければ生値。
            byte objectChannel = active?.ObjectChannel ?? (byte)Math.Clamp(channel.GetInt(), 0, ChannelCount - 1);
            ulong packed = active?.Responses ?? unchecked((ulong)responses.GetInt());

            // ---- Collision Preset ----
            var presetCombo = new ComboBox { Classes = { EditorClass } };
            var presetItems = new List<string> { CustomPreset };
            presetItems.AddRange(presets.Select(p => p.Name));
            if (!string.IsNullOrEmpty(presetName) && !presetItems.Contains(presetName))
            {
                presetItems.Add(presetName); // 未知の名前(設定から消えた)は見えるままにして選び直せるように
            }
            presetCombo.ItemsSource = presetItems;
            presetCombo.SelectedIndex = string.IsNullOrEmpty(presetName) ? 0 : Math.Max(0, presetItems.IndexOf(presetName));
            presetCombo.SelectionChanged += (_, _) =>
            {
                if (presetCombo.SelectedItem is not string chosen)
                {
                    return;
                }
                if (chosen == CustomPreset)
                {
                    preset.SetString(string.Empty);
                }
                else
                {
                    preset.SetString(chosen);
                    // 生値もプリセットの値へ揃える(設定が届かないランタイム/古い名前でも同じ当たりになる)。
                    if (presets.FirstOrDefault(p => p.Name == chosen) is { } info)
                    {
                        channel.SetInt(info.ObjectChannel);
                        responses.SetInt(unchecked((long)info.Responses));
                    }
                }
                builder.RequestRebuild();
            };
            category.AddCustomRow("CollisionPreset")
                .NameText("Collision Preset")
                .FilterString("collision preset")
                .SortOrder(0)
                .ValueContent(presetCombo)
                .BoundTo(preset);

            // ---- Object Type ----
            var channelCombo = new ComboBox { Classes = { EditorClass }, IsEnabled = custom };
            var channelItems = channels.Select(c => $"{c.Name} ({c.Bit})").ToList();
            channelCombo.ItemsSource = channelItems;
            int channelIndex = IndexOfBit(channels, objectChannel);
            if (channelIndex < 0)
            {
                channelItems.Add($"Channel {objectChannel}");
                channelCombo.ItemsSource = channelItems;
                channelIndex = channelItems.Count - 1;
            }
            channelCombo.SelectedIndex = channelIndex;
            channelCombo.SelectionChanged += (_, _) =>
            {
                int index = channelCombo.SelectedIndex;
                if (index >= 0 && index < channels.Count)
                {
                    channel.SetInt(channels[index].Bit);
                }
            };
            category.AddCustomRow("CollisionObjectType")
                .NameText("Object Type")
                .FilterString("collision object type channel")
                .SortOrder(1)
                .ValueContent(channelCombo)
                .BoundTo(channel);

            // ---- Collision Responses(チャネルごと)----
            int order = 2;
            foreach (CollisionChannelInfo info in channels)
            {
                int bit = info.Bit;
                var responseCombo = new ComboBox { Classes = { EditorClass }, IsEnabled = custom, ItemsSource = ResponseNames };
                responseCombo.SelectedIndex = (int)GetResponse(packed, bit);
                responseCombo.SelectionChanged += (_, _) =>
                {
                    int index = responseCombo.SelectedIndex;
                    if (index < 0 || index > 2)
                    {
                        return;
                    }
                    ulong current = unchecked((ulong)responses.GetInt());
                    responses.SetInt(unchecked((long)SetResponse(current, bit, (byte)index)));
                };
                category.AddCustomRow("CollisionResponse_" + bit)
                    .NameText(info.Name)
                    .FilterString("collision response " + info.Name)
                    .SortOrder(order++)
                    .ValueContent(responseCombo);
            }
        }

        private IReadOnlyList<CollisionChannelInfo> ChannelsOrDefaults()
        {
            IReadOnlyList<CollisionChannelInfo>? configured = _settings?.CollisionChannels;
            if (configured is { Count: > 0 })
            {
                return configured.Where(c => c.Bit < ChannelCount).OrderBy(c => c.Bit).ToList();
            }
            return EngineChannels.Select((name, bit) => new CollisionChannelInfo(name, (byte)bit, 2)).ToList();
        }

        private static int IndexOfBit(IReadOnlyList<CollisionChannelInfo> channels, byte bit)
        {
            for (int i = 0; i < channels.Count; i++)
            {
                if (channels[i].Bit == bit)
                {
                    return i;
                }
            }
            return -1;
        }

        /// <summary>2bit × 32 の応答表(C++ PhysicsCollisionProfile と同じ詰め方。3 は Block として読む)。</summary>
        internal static byte GetResponse(ulong packed, int bit)
        {
            ulong value = (packed >> (bit * 2)) & 3ul;
            return value >= 2 ? (byte)2 : (byte)value;
        }

        internal static ulong SetResponse(ulong packed, int bit, byte response)
        {
            int shift = bit * 2;
            return (packed & ~(3ul << shift)) | ((ulong)response << shift);
        }
    }

    /// <summary>ColliderComponent 派生(Box/Sphere/Capsule/Mesh)。</summary>
    internal sealed class ColliderCollisionDetailsRegistration : IDetailCustomizationRegistration
    {
        private readonly IGameSettingsSource? _settings;
        public ColliderCollisionDetailsRegistration(IGameSettingsSource? settings = null) => _settings = settings;
        public TypeId ClassId => "ColliderComponent";
        public IDetailCustomization Create() => new CollisionDetails(_settings);
    }

    internal sealed class CharacterCollisionDetailsRegistration : IDetailCustomizationRegistration
    {
        private readonly IGameSettingsSource? _settings;
        public CharacterCollisionDetailsRegistration(IGameSettingsSource? settings = null) => _settings = settings;
        public TypeId ClassId => "CharacterControllerComponent";
        public IDetailCustomization Create() => new CollisionDetails(_settings);
    }

    internal sealed class TerrainCollisionDetailsRegistration : IDetailCustomizationRegistration
    {
        private readonly IGameSettingsSource? _settings;
        public TerrainCollisionDetailsRegistration(IGameSettingsSource? settings = null) => _settings = settings;
        public TypeId ClassId => "TerrainComponent";
        public IDetailCustomization Create() => new CollisionDetails(_settings);
    }
}
