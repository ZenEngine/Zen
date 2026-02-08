#pragma once

#include <string>

namespace Zen
{
    class RenderGraph;

    // GraphViz exporter for render graph visualization
    class RenderGraphVisualizer
    {
    public:
        // Export the render graph to DOT format for GraphViz
        static std::string ExportToDot(const RenderGraph* graph);
        
        // Save the graph to a .dot file
        static bool SaveToDotFile(const RenderGraph* graph, const std::string& filename);
        
        // Generate a visual representation (requires GraphViz installed)
        static bool GeneratePNG(const std::string& dotFile, const std::string& outputPng);
    };

} // namespace Zen
