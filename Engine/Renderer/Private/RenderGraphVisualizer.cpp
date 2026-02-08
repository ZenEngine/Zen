#include "ZnRenderer/RenderGraph/RenderGraphVisualizer.h"
#include "ZnRenderer/RenderGraph/RenderGraph.h"
#include "ZnRenderer/RenderGraph/RenderPass.h"
#include "ZnRenderer/RenderGraph/RenderGraphResource.h"
#include <fstream>
#include <sstream>
#include <cstdlib>

namespace Zen
{
    std::string RenderGraphVisualizer::ExportToDot(const RenderGraph* graph)
    {
        if (!graph)
            return "";

        std::stringstream dot;
        
        // DOT header
        dot << "digraph RenderGraph {\n";
        dot << "  rankdir=TB;\n";  // Top to bottom layout
        dot << "  node [shape=box, style=filled];\n";
        dot << "  \n";
        
        // Define pass nodes
        dot << "  // Render Passes\n";
        for (uint32_t i = 0; i < graph->_passes.size(); ++i)
        {
            const RenderPass* pass = graph->_passes[i].get();
            
            std::string color = "lightblue";
            std::string queueLabel = "";
            
            switch (pass->GetQueueType())
            {
                case QueueType::Graphics:
                    color = "lightblue";
                    queueLabel = "Graphics";
                    break;
                case QueueType::Compute:
                    color = "lightgreen";
                    queueLabel = "Compute";
                    break;
                case QueueType::Copy:
                    color = "lightyellow";
                    queueLabel = "Copy";
                    break;
            }
            
            dot << "  pass" << i << " [label=\"" << pass->GetName() 
                << "\\n[" << queueLabel << "]\", fillcolor=" << color << "];\n";
        }
        dot << "  \n";
        
        // Define resource nodes
        dot << "  // Resources\n";
        for (uint32_t i = 0; i < graph->_resources.size(); ++i)
        {
            const RenderGraphResource* resource = graph->_resources[i].get();
            std::string color = "lightgreen";
            
            switch (resource->lifetime)
            {
                case ResourceLifetime::Transient:
                    color = "lightgreen";
                    break;
                case ResourceLifetime::Imported:
                    color = "lightyellow";
                    break;
                case ResourceLifetime::Exported:
                    color = "lightcoral";
                    break;
            }
            
            std::string shape = (resource->desc.type == ResourceType::Texture) ? "ellipse" : "box";
            std::string typeStr = (resource->desc.type == ResourceType::Texture) ? "Texture" : "Buffer";
            
            dot << "  resource" << i << " [label=\"" << resource->name << "\\n(" << typeStr << ")\", "
                << "fillcolor=" << color << ", shape=" << shape << "];\n";
        }
        dot << "  \n";
        
        // Define edges (pass -> resource writes, resource -> pass reads)
        dot << "  // Dependencies\n";
        for (uint32_t passIdx = 0; passIdx < graph->_passes.size(); ++passIdx)
        {
            const RenderPass* pass = graph->_passes[passIdx].get();
            
            // Writes: pass -> resource
            for (const ResourceUsage& write : pass->GetResourceWrites())
            {
                if (write.resource.IsValid())
                {
                    dot << "  pass" << passIdx << " -> resource" << write.resource.index 
                        << " [color=red, label=\"Write\"];\n";
                }
            }
            
            // Reads: resource -> pass
            for (const ResourceUsage& read : pass->GetResourceReads())
            {
                if (read.resource.IsValid())
                {
                    dot << "  resource" << read.resource.index << " -> pass" << passIdx 
                        << " [color=blue, label=\"Read\"];\n";
                }
            }
        }
        
        // Legend
        dot << "  \n";
        dot << "  // Legend\n";
        dot << "  subgraph cluster_legend {\n";
        dot << "    label=\"Legend\";\n";
        dot << "    style=dashed;\n";
        dot << "    legend_graphics [label=\"Graphics Pass\", fillcolor=lightblue];\n";
        dot << "    legend_compute [label=\"Compute Pass\", fillcolor=lightgreen];\n";
        dot << "    legend_copy [label=\"Copy Pass\", fillcolor=lightyellow];\n";
        dot << "    legend_transient [label=\"Transient Resource\", fillcolor=lightgreen, shape=ellipse];\n";
        dot << "    legend_imported [label=\"Imported Resource\", fillcolor=lightyellow, shape=ellipse];\n";
        dot << "    legend_exported [label=\"Exported Resource\", fillcolor=lightcoral, shape=ellipse];\n";
        dot << "  }\n";
        
        dot << "}\n";
        
        return dot.str();
    }

    bool RenderGraphVisualizer::SaveToDotFile(const RenderGraph* graph, const std::string& filename)
    {
        if (!graph)
            return false;

        std::string dotContent = ExportToDot(graph);
        if (dotContent.empty())
            return false;

        std::ofstream file(filename);
        if (!file.is_open())
            return false;

        file << dotContent;
        file.close();
        
        return true;
    }

    bool RenderGraphVisualizer::GeneratePNG(const std::string& dotFile, const std::string& outputPng)
    {
        // Construct the command to call GraphViz dot
        std::string command = "dot -Tpng \"" + dotFile + "\" -o \"" + outputPng + "\"";
        
        // Execute the command
        int32_t result = std::system(command.c_str());
        
        return result == 0;
    }

} // namespace Zen
