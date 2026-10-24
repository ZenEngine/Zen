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
[assembly: OperationGroup("runtime", "Game runtimes: list/select the operation target, launch a standalone game from the editor, or run one headless (no editor) and get a screenshot + log tail")]
[assembly: OperationGroup("log", "Read the editor/runtime log")]
[assembly: OperationGroup("mcp", "MCP server (`zen mcp`, stdio) and the client configuration entry for it")]
[assembly: OperationGroup("terrain", "Terrain: import heightmaps, named/typed attribute layers (paint from images or constants), edit layers, create road/river splines in the open level, and sample composed heights + attributes to verify results")]
[assembly: OperationGroup("material", "Materials: build a material graph from JSON (nodes, links, pin defaults, blend mode) and create/update material instances by parameter name")]
[assembly: OperationGroup("texture", "Textures: change import-decided settings such as compression (sRGB color vs linear packed mask / normal map)")]
[assembly: OperationGroup("mesh", "Static meshes: list material slots and assign materials or material instances to them")]
[assembly: OperationGroup("placement", "Procedural placement: bake, override and heatmaps")]
[assembly: OperationGroup("bench", "Repeatable performance measurements of editor work (e.g. opening a level cold/warm) with a JSON breakdown per phase")]
