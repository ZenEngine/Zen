namespace ZenEngineSelection
{
    /// <summary>どの段でエンジンが決まったか(表示・テスト用)。</summary>
    public enum EngineSource
    {
        /// <summary>個人の上書き(Saved/EngineSelection.json)。</summary>
        Override,
        /// <summary>親フォルダのエンジンが projects にこのプロジェクトを入れている。</summary>
        Ancestor,
        /// <summary>Engines.json の登録から版の完全一致。</summary>
        Registry,
    }

    /// <summary>決め方の結果。Ambiguous なら <see cref="Candidates"/> から人が選ぶ(選んだら個人の上書きへ保存)。</summary>
    public sealed class EngineResolution
    {
        public EngineDescriptor? Engine { get; init; }

        public EngineSource Source { get; init; }

        /// <summary>同じ版が複数登録されていて決められないときの候補(2 件以上)。決まったときは空。</summary>
        public IReadOnlyList<EngineDescriptor> Candidates { get; init; } = Array.Empty<EngineDescriptor>();

        public bool IsAmbiguous => Engine is null;
    }

    /// <summary>
    /// プロジェクトを開くエンジンを決める(Docs/Design/ProjectLauncher.md §3)。
    /// 1. 個人の上書き → 2. 親フォルダのエンジン(projects に入っていれば)→ 3. Engines.json から版の完全一致。
    /// 見つからなければ理由付きで投げる(別のエンジンへ黙って進まない)。
    /// </summary>
    public static class EngineResolver
    {
        public static EngineResolution Resolve(ProjectFile project, EngineRegistry registry)
        {
            // 1. 個人の上書き。指す先が無いなら止まる(黙って別のエンジンにしない)。
            string? overridden = EngineSelectionOverride.Read(project);
            if (overridden is not null)
            {
                if (!EngineDescriptor.Exists(overridden))
                {
                    throw new EngineSelectionException(
                        $"個人の上書き({EngineSelectionOverride.FilePathFor(project)})が指すエンジンが見つかりません: {overridden}"
                        + $"{Environment.NewLine}「エンジンを切り替える」で選び直すか、このファイルを消してください。");
                }
                return new EngineResolution { Engine = EngineDescriptor.Load(overridden), Source = EngineSource.Override };
            }

            // 2. 親フォルダのエンジン。projects に入っていなければ使わない(置いただけの別プロジェクトを勝手に開かない)。
            for (DirectoryInfo? dir = new DirectoryInfo(project.Directory); dir is not null; dir = dir.Parent)
            {
                if (!EngineDescriptor.Exists(dir.FullName))
                {
                    continue;
                }
                EngineDescriptor ancestor = EngineDescriptor.Load(dir.FullName);
                if (ancestor.ListsProject(project.Path))
                {
                    return new EngineResolution { Engine = ancestor, Source = EngineSource.Ancestor };
                }
                break; // 一番近いエンジンだけを見る(その外側のエンジンは別のリポジトリ)
            }

            // 3. 登録済みから版の完全一致。
            IReadOnlyList<RegisteredEngine> registered = registry.ReadEngines();
            EngineDescriptor[] matches = registered
                .Where(e => e.Descriptor is not null && e.Descriptor.Version == project.EngineVersion)
                .Select(e => e.Descriptor!)
                .ToArray();
            if (matches.Length == 1)
            {
                return new EngineResolution { Engine = matches[0], Source = EngineSource.Registry };
            }
            if (matches.Length > 1)
            {
                return new EngineResolution { Source = EngineSource.Registry, Candidates = matches };
            }
            string list = registered.Count == 0
                ? "  (登録なし。エンジンのリポジトリで Setup.bat を実行すると登録されます)"
                : string.Join(Environment.NewLine, registered.Select(e => "  " + e.Describe()));
            throw new EngineSelectionException(
                $"{project.Path} はエンジン {project.EngineVersion} 用ですが、その版のエンジンが登録されていません。"
                + $"{Environment.NewLine}登録済み({registry.FilePath}):{Environment.NewLine}{list}");
        }
    }
}
