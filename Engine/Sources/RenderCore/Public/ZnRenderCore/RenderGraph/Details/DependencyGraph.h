// Based on filament
// https://github.com/google/filament/tree/main

#pragma once
#include <ZnCore/CoreTypes.h>
#include <ZnCore/AssertionMacros.h>
#include <vector>

namespace zen
{
    /*
     * 有向非巡回グラフ。参照がないNodeをカリングするためのクラス。
    */
    class DependencyGraph final
    {
    public:
        DependencyGraph() noexcept;
        ~DependencyGraph() noexcept = default;

        DependencyGraph(const DependencyGraph&) noexcept = delete;
        DependencyGraph& operator=(const DependencyGraph&) noexcept = delete;

        using NodeId = uint32_t;

        class Node;
        struct Edge
        {
            Edge(DependencyGraph& graph, Node* from, Node* to);

            const NodeId fromNodeId;
            const NodeId toNodeId;

            Edge(Edge const& rhs) noexcept = delete;
            Edge& operator=(Edge const& rhs) noexcept = delete;
        };

        class Node
        {
        public:
            explicit Node(DependencyGraph& graph) noexcept;

            Node(const Node&) noexcept = delete;
            Node& operator=(const Node&) noexcept = delete;
            Node(Node&&) noexcept = default;
            virtual ~Node() noexcept = default;

            /*
             * このノードがカリングされないようにします。カリングの前に呼び出す必要があります。
             */
            void MakeTarget() noexcept;

            [[nodiscard]] bool IsTarget() const noexcept
            {
                return _refCount >= target;
            }

            [[nodiscard]] NodeId GetId() const noexcept  // GetNodeId → GetId に統一
            {
                return _id;
            }

            /*
             * このノードがカリングされたどうかを取得します。
             * Cull()が呼び出された後のみ、有効です。
             */
            [[nodiscard]] bool IsCulled() const noexcept
            {
                return _refCount == 0;
            }

            /*
             * このノードの参照カウント数を取得します。
             */
            [[nodiscard]] uint32_t GetRefCount() const noexcept;

            [[nodiscard]] virtual const char8_t* GetName() const noexcept;

        private:
            friend class DependencyGraph;
            static constexpr uint32_t target{ 0x80000000u };
            uint32_t _refCount{ 0 };
            NodeId _id{};
        };

        using EdgeContainer = std::vector<Edge*>;
        using NodeContainer = std::vector<Node*>;

        void Clear() noexcept;

        const EdgeContainer& GetEdges() const noexcept
        {
            return _edges;
        }

        const NodeContainer& GetNodes() const noexcept
        {
            return _nodes;
        }

        /*
         * ノードの入力エッジのリストを取得します。
         */
        [[nodiscard]] EdgeContainer GetIncomingEdges(const Node* node) const noexcept;

        /*
         * ノードの出力エッジのリストを取得します。
         */
        [[nodiscard]] EdgeContainer GetOutgoingEdges(const Node* node) const noexcept;  // 追加

        [[nodiscard]] const Node* GetNode(NodeId id) const noexcept
        {
            return _nodes[id];
        }

        [[nodiscard]] Node* GetNode(NodeId id) noexcept
        {
            return _nodes[id];
        }

        /*
         * 参照されていないノードをカリングします。リンクは削除されず、参照カウントのみが更新されます。
         */
        void Cull() noexcept;

        /*
         * エッジが有効かどうか。つまり、両端がノードに接続されているかどうかを返します。
         * Cull()が呼び出された後でのみ有効です。
         */
        bool IsEdgeValid(Edge* const edge) const noexcept;

        [[nodiscard]] bool IsAcyclic() const noexcept;

    private:
        [[nodiscard]] uint32_t GenerateId() const noexcept;
        void RegisterNode(Node* node, NodeId id) noexcept;
        void Link(Edge* edge) noexcept;
        static bool IsAcyclicInternal(DependencyGraph& graph) noexcept;
        EdgeContainer _edges{};
        NodeContainer _nodes{};
    };

    inline DependencyGraph::Edge::Edge(DependencyGraph& graph, Node* from, Node* to)
        : fromNodeId{ from->GetId() }
        , toNodeId(to->GetId())
    {
        ZEN_EXPECTS(graph._nodes[fromNodeId] == from);
        ZEN_EXPECTS(graph._nodes[toNodeId] == to);

        graph.Link(this);
    }
}