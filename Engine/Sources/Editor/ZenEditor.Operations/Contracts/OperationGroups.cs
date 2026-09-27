using ZenEditor.Operations;

// group の説明(AgentOperations.md §9)。`$/listOperations` の groupDescription と MCP のツール説明の先頭に載る。
// 新しい group を作ったらここへ 1 行足す(op の Description と同じく、AI が読む前提で書く)。
[assembly: OperationGroup("game", "Control the running game for verification: reset to a seeded start, step exact simulation ticks, pause/resume, read a consistent state snapshot and its hash")]
[assembly: OperationGroup("input", "Inject input action states into the running game at exact ticks (record/replay later)")]
[assembly: OperationGroup("playtest", "Run [PlayTest] scenarios inside the running game and get measures with tolerances")]
[assembly: OperationGroup("assets", "Find, create, import, describe and edit assets in the project (ScriptData values via describe/get/set)")]
[assembly: OperationGroup("scene", "Inspect the scene open in the editor (entity hierarchy and component values)")]
[assembly: OperationGroup("selection", "Read the current editor selection")]
[assembly: OperationGroup("viewport", "Editor viewports: list, split and take screenshots for visual checks")]
[assembly: OperationGroup("effect", "Effect (particle) assets: compile, presets, simulate, dump/apply TOML, live edit and preview")]
[assembly: OperationGroup("editor", "Editor process lifetime and status (start, stop, status, eval)")]
[assembly: OperationGroup("command", "Invoke editor commands that are marked externally invocable")]
[assembly: OperationGroup("console", "Execute runtime console commands and cvars")]
[assembly: OperationGroup("log", "Read the editor/runtime log")]
[assembly: OperationGroup("terrain", "Terrain import tools")]
[assembly: OperationGroup("placement", "Procedural placement: bake, override and heatmaps")]
