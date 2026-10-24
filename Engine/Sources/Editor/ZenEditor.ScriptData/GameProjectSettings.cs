using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.CompilerServices;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Sync;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;

namespace ZenEditor.ScriptData
{
    /// <summary>
    /// プロジェクト設定(ゲーム)。Docs/Design/GameFramework.md §2・§3。保存先はプロジェクトの <c>Config/Game.toml</c>
    /// (チームで共有する値。cook が読んで ProjectSettingsProduct を焼く)。PIE ではエディタが起動構成としてランタイムへ送る。
    /// 構成の決め方: 起動時の指定 &gt; レベル設定 &gt; ここ(<see cref="DefaultExperience"/>)。GameRules は Experience が
    /// 指定しなければ <see cref="DefaultGameRules"/>、それも空ならエンジン標準。
    /// </summary>
    [SettingsFile(SettingsFileType.PerProject, FileName = FileName)]
    [SettingsUsage(SettingsUsage.Game)] // 配布するゲームの設定 = ProjectSettingsCook が焼く
    public sealed class GameProjectSettings : ISettingsUIProvider, INotifyPropertyChanged
    {
        /// <summary>保存先のファイル名(拡張子なし。Config/Game.toml)。</summary>
        public const string FileName = "Game";

        /// <summary>GameRules の型制約(C# の基底の正典名)。</summary>
        public const string GameRulesBaseTypeName = "ZenManaged.GameRules";

        private HardAssetId<ScriptDataAsset> _defaultExperience;
        private string _defaultGameRules = string.Empty;

        public string SettingsTitle => "Game";


        public int SettingsOrder => 30;

        [DisplayName("Default experience")]
        [Category("Game")]
        [Description("Play したときの既定の Experience(ScriptData 資産。ExperienceDefinition)。レベル設定や起動時の指定があればそちらが優先")]
        public HardAssetId<ScriptDataAsset> DefaultExperience
        {
            get => _defaultExperience;
            set => Set(ref _defaultExperience, value);
        }

        [DisplayName("Default game rules")]
        [Category("Game")]
        [TypeReference(GameRulesBaseTypeName)]
        [Description("Experience が GameRules を指定しないときに使う型。空ならエンジン標準の GameRules")]
        public string DefaultGameRules
        {
            get => _defaultGameRules;
            set => Set(ref _defaultGameRules, value ?? string.Empty);
        }

        public event PropertyChangedEventHandler? PropertyChanged;

        private void Set<T>(ref T field, T value, [CallerMemberName] string? name = null)
        {
            if (EqualityComparer<T>.Default.Equals(field, value))
            {
                return;
            }
            field = value;
            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
        }
    }

    /// <summary>
    /// <see cref="GameProjectSettings"/> を起動構成の読み口(<see cref="IGameSettingsSource"/>)として出す。設定が保存されたら
    /// 読み直して <see cref="Changed"/> を出す(SceneSyncService がランタイムへ送り直す)。
    /// </summary>
    public sealed class GameSettingsSource : IGameSettingsSource, IDisposable
    {
        private readonly IConfigService _config;
        private GameProjectSettings _current;
        private CollisionProjectSettings _collision;
        private IReadOnlyList<CollisionChannelInfo> _channels;
        private IReadOnlyList<CollisionPresetInfo> _presets;

        public GameSettingsSource(IConfigService config)
        {
            _config = config;
            _current = config.Load<GameProjectSettings>();
            _collision = config.Load<CollisionProjectSettings>();
            _channels = _collision.ToChannelInfos();
            _presets = _collision.ToPresetInfos();
            _config.Saved += OnSaved;
        }

        public AssetId ProjectExperience => _current.DefaultExperience.Value;

        public string ProjectDefaultRules => _current.DefaultGameRules;

        public IReadOnlyList<CollisionChannelInfo> CollisionChannels => _channels;

        public IReadOnlyList<CollisionPresetInfo> CollisionPresets => _presets;

        /// <summary>衝突設定そのもの(詳細パネルの customization がチャネル名/プリセットの候補に使う)。</summary>
        public CollisionProjectSettings Collision => _collision;

        public event Action? Changed;

        private void OnSaved(Type type)
        {
            if (type == typeof(GameProjectSettings))
            {
                _current = _config.Load<GameProjectSettings>();
            }
            else if (type == typeof(CollisionProjectSettings))
            {
                _collision = _config.Load<CollisionProjectSettings>();
                _channels = _collision.ToChannelInfos();
                _presets = _collision.ToPresetInfos();
            }
            else
            {
                return;
            }
            Changed?.Invoke();
        }

        public void Dispose() => _config.Saved -= OnSaved;
    }
}
