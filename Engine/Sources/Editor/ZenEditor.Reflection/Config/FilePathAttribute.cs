using System;

namespace ZenEditor.Reflection.Config
{
    /// <summary>
    /// 文字列プロパティを「パス」として編集する(テキスト + ファイル/フォルダ選択ボタン)。
    /// 値はそのまま string(絶対/相対パス)で、属性は UI の出し方だけを変える。
    /// ConfigReflector がメタ <c>FilePath</c>(File/Folder)/<c>FilePathFilter</c>/<c>FilePathTitle</c> に写し、
    /// DetailPanel の組み込み編集子がそれを見る。
    /// </summary>
    [AttributeUsage(AttributeTargets.Property | AttributeTargets.Field, AllowMultiple = false)]
    public sealed class FilePathAttribute : Attribute
    {
        /// <summary>ファイル選択(既定)。拡張子は <see cref="Extensions"/>。</summary>
        public FilePathAttribute() { }

        /// <summary>選ぶ対象。</summary>
        public FilePathKind Kind { get; init; } = FilePathKind.File;

        /// <summary>ファイル選択のフィルタ(拡張子をカンマ区切り。例 "exe" / "png,jpg"。空=すべて)。</summary>
        public string? Extensions { get; init; }

        /// <summary>ダイアログのタイトル(空なら表示名)。</summary>
        public string? Title { get; init; }
    }

    public enum FilePathKind
    {
        File,
        Folder,
    }
}
