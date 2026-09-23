; Unshipped analyzer release
; https://github.com/dotnet/roslyn-analyzers/blob/main/src/Microsoft.CodeAnalysis.Analyzers/ReleaseTrackingAnalyzers.Help.md

### New Rules

Rule ID | Category | Severity | Notes
--------|----------|----------|-------
ZENSG001 | ZenSchema | Warning | schema.json not found (build the engine first)
ZENSG002 | ZenSchema | Warning | schema.json could not be parsed
ZENSG003 | ZenSchema | Warning | duplicate C++ enum name across modules
