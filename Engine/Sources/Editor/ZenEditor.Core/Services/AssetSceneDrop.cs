using System.Collections.Generic;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// アセットのアプリ内ドラッグのペイロード規約(コンテンツブラウザ → アウトライナー/ビューポート等)。
    ///
    /// <para>
    /// 形式名と中身(文字列)を Core に置くのは、ドラッグ源(ContentBrowser)と受け手(SceneOutliner /
    /// Viewport)が互いを参照しないため。中身は「Guid|型ID(10進)」を改行で連結した素の文字列 ——
    /// 受け手はこれをデコードし、扱える型かどうかを <see cref="ISceneAssetSpawner"/> に聞く。
    /// </para>
    /// </summary>
    public static class AssetDragPayload
    {
        /// <summary>IDataObject の形式名(アプリ内ドラッグ専用)。</summary>
        public const string Format = "ZenEditorAssetIds";

        /// <summary>
        /// アプリ内アセットドラッグの開始/終了通知(UI スレッド前提)。ネイティブ埋め込み窓
        /// (ビューポート)は Avalonia の DragOver/Drop を受け取れない(OLE が子 HWND に吸われる)ため、
        /// ドラッグ源がこれを鳴らし、受け手側がドラッグ中だけ透明ドロップオーバーレイ窓を重ねる。
        /// 引数は <see cref="Encode"/> 済みペイロード。
        /// </summary>
        public static event Action<string>? DragStarted;

        /// <summary>ドラッグ終了(ドロップ成立/キャンセル問わず)。</summary>
        public static event Action? DragEnded;

        public static void NotifyDragStarted(string payload) => DragStarted?.Invoke(payload);

        public static void NotifyDragEnded() => DragEnded?.Invoke();

        public static string Encode(IEnumerable<(AssetId Id, AssetTypeId TypeId)> assets)
        {
            var sb = new System.Text.StringBuilder();
            foreach ((AssetId id, AssetTypeId typeId) in assets)
            {
                if (sb.Length > 0)
                {
                    sb.Append('\n');
                }
                sb.Append(id.ToString()).Append('|').Append(typeId.Value);
            }
            return sb.ToString();
        }

        public static IReadOnlyList<(AssetId Id, AssetTypeId TypeId)> Decode(string? payload)
        {
            var result = new List<(AssetId, AssetTypeId)>();
            if (string.IsNullOrEmpty(payload))
            {
                return result;
            }
            foreach (string line in payload.Split('\n'))
            {
                int sep = line.IndexOf('|');
                if (sep > 0
                    && AssetId.TryParse(line[..sep], out AssetId id)
                    && uint.TryParse(line[(sep + 1)..], out uint rawTypeId))
                {
                    result.Add((id, new AssetTypeId(rawTypeId)));
                }
            }
            return result;
        }
    }

    /// <summary>
    /// 「アセットをアクティブなシーンへ実体化する」継ぎ目。アセット型を所有するモジュールが実装して
    /// DI へ登録する(例: Prefab モジュール → Prefab のインスタンス化)。受け手(アウトライナー/
    /// ビューポート)はアセットの中身を知らず、型 ID で扱えるかを聞いて委譲するだけ。
    /// </summary>
    public interface ISceneAssetSpawner
    {
        /// <summary>このアセット型を実体化できるか(ドラッグ中の可否表示にも使う。副作用を持たないこと)。</summary>
        bool CanSpawn(AssetTypeId assetTypeId);

        /// <summary>
        /// アクティブなシーンドキュメントへ実体化する。<paramref name="parent"/> は親エンティティ
        /// (None = ルート)、<paramref name="index"/> は兄弟内の挿入位置(負 = 末尾)。
        /// <paramref name="placement"/> はドロップ位置から解決した配置(ビューポートドロップのみ。
        /// null = 既定位置)。対応しない実装は無視してよい。
        /// 戻り値 = 生成したルートエンティティ(呼び出し側が「生成 → 選択」を共通処理する)。
        /// 失敗(ドキュメント無し/アセット未解決)は null。
        /// </summary>
        Assets.Entity? Spawn(AssetId asset, AssetTypeId assetTypeId, EntityId parent, int index, SpawnPlacement? placement = null);
    }

    /// <summary>
    /// ドロップ位置から解決した配置。現状はランタイムの配置プレビュー(レイ交点)由来の translation のみ
    /// (回転/スケールはスキーマ既定)。
    /// </summary>
    public readonly record struct SpawnPlacement(
        ZenEditor.Mathematics.Vector3 Translation);
}
