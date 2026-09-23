using System;
using System.Linq;
using System.Runtime.CompilerServices;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// レベル全体の設定(Docs/Design/GameFramework.md §3)。レベルの属性なので Entity にしない(置き忘れ・二重配置が構造上起きない)。
    /// </summary>
    public sealed class LevelSettings
    {
        /// <summary>
        /// このレベルを Play したときの既定の Experience(ScriptData 資産)。無効 = 指定なし(プロジェクト設定へ)。
        /// 型の無い <see cref="AssetId"/> = Hard の参照(Play 開始時に必ず要る。cook は閉包へ入れる)。
        /// </summary>
        [ZnProperty] public AssetId DefaultExperience { get; set; }

        /// <summary>既定値のままか(拡張ブロブを書かない条件)。</summary>
        public bool IsDefault => !DefaultExperience.IsValid;
    }

    /// <summary>
    /// レベル(EntityAsset.Extensions)へレベル設定を ZTFS ブロブ(Kind="levelsettings")で往復させる。ZTFS なので中の参照は
    /// 参照索引(<see cref="AssetReferenceScanner"/>)に載り、参照の置換にも追従する。
    /// ドキュメントごとの現在値を持ち、変更は <see cref="SetDefaultExperience"/> 経由(document を dirty にする。Undo には載せない)。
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

        /// <summary>既定の Experience を差し替えて保存対象にする。同値なら何もしない。</summary>
        public bool SetDefaultExperience(EntityDocument document, AssetId experience)
        {
            LevelSettings current = Get(document);
            if (current.DefaultExperience == experience)
            {
                return false;
            }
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
                return (LevelSettings)new FieldTaggedSerializer().DeserializeRuntime(data, typeof(LevelSettings));
            }
            catch
            {
                return null; // 壊れたブロブは既定値で開く(レベル自体は開ける)
            }
        }
    }
}
