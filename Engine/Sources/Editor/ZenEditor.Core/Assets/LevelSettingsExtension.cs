using System;
using System.Linq;
using System.Runtime.CompilerServices;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 起動構成の層ごとの Experience の指定(Docs/Design/GameFramework.md §2)。上の層(起動時の指定 &gt; レベル &gt; プロジェクト)から
    /// 見て、最初に <see cref="Inherit"/> でない層で決まる。数値は wire(SceneGameSettingsMsg / LevelProduct)と C++ / C# で共通。
    /// </summary>
    public enum ExperienceChoice : byte
    {
        /// <summary>下の層(プロジェクト設定)に任せる。</summary>
        Inherit = 0,

        /// <summary>この層の Experience を使う。</summary>
        Use = 1,

        /// <summary>構成なし(明示)。プロジェクト既定があっても参加者も GameRules も作らない(描画・物理だけのテストレベル用)。</summary>
        None = 2,
    }

    /// <summary>
    /// レベル全体の設定(Docs/Design/GameFramework.md §3)。レベルの属性なので Entity にしない(置き忘れ・二重配置が構造上起きない)。
    /// </summary>
    public sealed class LevelSettings
    {
        /// <summary>Experience の指定(既定 = 継承)。</summary>
        [ZnProperty] public ExperienceChoice Experience { get; set; }

        /// <summary>
        /// <see cref="Experience"/> が <see cref="ExperienceChoice.Use"/> のときの Experience(ScriptData 資産)。
        /// 型の無い <see cref="AssetId"/> = Hard の参照(Play 開始時に必ず要る。cook は閉包へ入れる)。
        /// </summary>
        [ZnProperty] public AssetId DefaultExperience { get; set; }

        /// <summary>既定値のままか(拡張ブロブを書かない条件)。</summary>
        public bool IsDefault => Experience == ExperienceChoice.Inherit && !DefaultExperience.IsValid;

        /// <summary>この層が参照する Experience(<see cref="ExperienceChoice.Use"/> のときだけ。cook の依存・PIE のパス登録)。</summary>
        public AssetId ReferencedExperience => Experience == ExperienceChoice.Use ? DefaultExperience : AssetId.Empty;
    }

    /// <summary>
    /// レベル(EntityAsset.Extensions)へレベル設定を ZTFS ブロブ(Kind="levelsettings")で往復させる。ZTFS なので中の参照は
    /// 参照索引(<see cref="AssetReferenceScanner"/>)に載り、参照の置換にも追従する。
    /// ドキュメントごとの現在値を持ち、変更は <see cref="SetExperience"/> 経由(document を dirty にする。Undo には載せない)。
    /// cook は <see cref="Read"/> で資産から直接読む。
    /// </summary>
    public sealed class LevelSettingsExtension : IEntityDocumentExtension
    {
        public const string ExtensionKind = "levelsettings";

        private readonly ConditionalWeakTable<EntityDocument, LevelSettings> _settings = new();

        public string Kind => ExtensionKind;

        /// <summary>設定が変わったとき(引数 = 対象ドキュメント)。</summary>
        public event Action<EntityDocument>? Changed;

        public LevelSettings Get(EntityDocument document) => _settings.GetValue(document, _ => new LevelSettings());

        /// <summary>
        /// Experience の指定を差し替えて保存対象にする。同値なら何もしない。<see cref="ExperienceChoice.Use"/> 以外では資産を
        /// 持たない(使わない参照をレベルに残さない = 参照索引・cook に出ない)。
        /// </summary>
        public bool SetExperience(EntityDocument document, ExperienceChoice choice, AssetId experience)
        {
            if (choice != ExperienceChoice.Use)
            {
                experience = AssetId.Empty;
            }
            LevelSettings current = Get(document);
            if (current.Experience == choice && current.DefaultExperience == experience)
            {
                return false;
            }
            current.Experience = choice;
            current.DefaultExperience = experience;
            document.MarkDirty();
            Changed?.Invoke(document);
            return true;
        }

        public void Hydrate(EntityDocument document, byte[]? data) =>
            _settings.AddOrUpdate(document, Decode(data) ?? new LevelSettings());

        public byte[]? Capture(EntityDocument document)
        {
            if (!_settings.TryGetValue(document, out LevelSettings? settings))
            {
                return null;
            }
            return settings.IsDefault ? null : Encode(settings); // 既定のままなら書かない(ブロブを持たないレベルと同じ形)
        }

        /// <summary>資産から直接読む(cook 用。拡張ブロブが無ければ既定)。</summary>
        public static LevelSettings Read(EntityAsset asset)
        {
            DocumentExtensionRecord? record = asset.Extensions
                .FirstOrDefault(static e => string.Equals(e.Kind, ExtensionKind, StringComparison.Ordinal));
            return Decode(record?.Data) ?? new LevelSettings();
        }

        internal static byte[] Encode(LevelSettings settings) => new FieldTaggedSerializer().SerializeRuntime(settings);

        internal static LevelSettings? Decode(byte[]? data)
        {
            if (data is not { Length: > 0 })
            {
                return null;
            }
            try
            {
                var settings = (LevelSettings)new FieldTaggedSerializer().DeserializeRuntime(data, typeof(LevelSettings));
                // 指定の欄を持つ前のブロブ(資産だけ)は「指定」として読む。
                if (settings.Experience == ExperienceChoice.Inherit && settings.DefaultExperience.IsValid)
                {
                    settings.Experience = ExperienceChoice.Use;
                }
                return settings;
            }
            catch
            {
                return null; // 壊れたブロブは既定値で開く(レベル自体は開ける)
            }
        }
    }
}
