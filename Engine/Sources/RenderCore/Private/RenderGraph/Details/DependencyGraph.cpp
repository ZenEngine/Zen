#include <ZnRenderCore/RenderGraph/Details/DependencyGraph.h>
#include <algorithm>
#include <iterator>

namespace zen
{
    DependencyGraph::EdgeContainer DependencyGraph::GetIncomingEdges(const DependencyGraph::Node* node) const noexcept
    {
        EdgeContainer result;
        result.reserve(_edges.size());

        const NodeId nodeId{ node->GetId() };

        std::copy_if(_edges.begin(), _edges.end(), std::back_insert_iterator<EdgeContainer>(result),
            [nodeId](auto edge) { return edge->toNodeId == nodeId; });

        return result;
    }

    DependencyGraph::EdgeContainer DependencyGraph::GetOutgoingEdges(
        Node const* node) const noexcept {
        EdgeContainer result;
        result.reserve(_edges.size());
        const NodeId nodeId = node->GetId();
        std::copy_if(_edges.begin(), _edges.end(),
            std::back_insert_iterator<EdgeContainer>(result),
            [nodeId](auto edge) { return edge->fromNodeId == nodeId; });
        return result;
    }

    DependencyGraph::DependencyGraph() noexcept
    {
        _nodes.reserve(8);
		_edges.reserve(8);
    }

    void DependencyGraph::Clear() noexcept
    {
        _edges.clear();
        _nodes.clear();
    }

    uint32_t DependencyGraph::GenerateId() const noexcept
    {
        return static_cast<uint32_t>(_nodes.size());
    }

    void DependencyGraph::RegisterNode(Node* node, NodeId id) noexcept
    {
        ZEN_EXPECTS(id == _nodes.size());
        _nodes.emplace_back(node);
    }

    void DependencyGraph::Link(Edge* edge) noexcept
    {
        _edges.emplace_back(edge);
    }

    bool DependencyGraph::IsAcyclicInternal(DependencyGraph& graph) noexcept
    {
#if ZEN_BUILD_DEBUG
        while (!graph._nodes.empty() && !graph._edges.empty())
        {
            auto pos{ std::find_if(graph._nodes.begin(), graph._nodes.end(), [&graph](const Node* const node)
                {
                    auto pos{ std::find_if(graph._edges.begin(), graph._edges.end(), [node](const Edge* const edge)
                        {
                            return edge->fromNodeId == node->GetId();
                        }) };
                    return pos == graph._edges.end();
                }) };

            if (pos == graph._nodes.end())
            {
                return false;
            }

            auto last{ std::remove_if(graph._edges.begin(), graph._edges.end(), [&pos](const Edge* const edge)
                {
                    return edge->toNodeId == (*pos)->GetId() || edge->fromNodeId == (*pos)->GetId();
                }) };
            graph._edges.erase(last, graph._edges.end());

            graph._nodes.erase(pos);
        }
#endif
        return true;
    }

    void DependencyGraph::Cull() noexcept
    {
        for (const Edge* const edge : _edges)
        {
            Node* const node{ _nodes[edge->fromNodeId] };
            node->_refCount++;
        }

        NodeContainer stack{};
        for (Node* const node : _nodes)
        {
            if (node->GetRefCount() == 0)
            {
                stack.emplace_back(node);
            }
        }

        while (!stack.empty())
        {
            const Node* const node{ stack.back() };
            stack.pop_back();
            const EdgeContainer& incoming{ GetIncomingEdges(node) };
            for (const Edge* const edge : incoming)
            {
                Node* const linkedNode{ GetNode(edge->fromNodeId) };
                if (--linkedNode->_refCount == 0)
                {
                    stack.emplace_back(linkedNode);
                }
            }
        }
    }

    bool DependencyGraph::IsEdgeValid(Edge* const edge) const noexcept
    {
        Node const* from{ _nodes[edge->fromNodeId] };
        Node const* to{ _nodes[edge->toNodeId] };

        return !from->IsCulled() && !to->IsCulled();
    }

    bool DependencyGraph::IsAcyclic() const noexcept
    {
#if ZEN_BUILD_DEBUG
        DependencyGraph graph{};
        graph._edges = _edges;
        graph._nodes = _nodes;
        return DependencyGraph::IsAcyclicInternal(graph);
#else
        return true;
#endif
    }

    DependencyGraph::Node::Node(DependencyGraph& graph) noexcept
        : _id{ graph.GenerateId() }
    {
        graph.RegisterNode(this, _id);
    }

    void DependencyGraph::Node::MakeTarget() noexcept
    {
        ZEN_EXPECTS(_refCount == 0 || _refCount == target);
        _refCount = target;
    }

    uint32_t DependencyGraph::Node::GetRefCount() const noexcept
    {
        return (_refCount & target) ? 1u : _refCount;
    }

    const char8_t* DependencyGraph::Node::GetName() const noexcept
    {
        return u8"unknown";
    }
}