#pragma once
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* RenderGraph のコンパイル結果の実機可視化用スナップショット(RenderGraphDebugWindow が表示する)。
	* グラフはフレーム寿命(名前はフレームメモリ上のポインタ)なので、ここへ **String コピー**で退避し、
	* グラフ破棄後=次フレームの ImGui 構築時に安全に読めるようにする。取得は RenderGraph::
	* BuildDebugSnapshot(Compile 後に呼ぶ)。毎フレーム clear→再充填(容量は再利用される)。
	*/
	struct RenderGraphDebugSnapshot final
	{
		/** パス 1 つのリソースアクセス(表示用に平坦化。アクセスは文字列化済み = UI に enum 知識不要)。 */
		struct Access final
		{
			String resourceName{};
			String accessName{};          // 例 "SrvCompute|SrvPixel"
			bool write{ false };
			bool isBuffer{ false };
		};

		struct Pass final
		{
			String name{};
			String typeName{};            // "Raster"/"Compute"/"Copy"
			bool asyncCompute{ false };
			bool culled{ false };
			bool hasSideEffect{ false };
			uint16_t batchIndex{ 0xFFFF };
			uint32_t barrierCount{ 0 };   // compile 済みテクスチャバリア数 + グローバルバリア(0/1)
			// パスの前に出すグローバルバリア(無ければ両方 0)。rhi::PipelineAccess のビット(同期の検査用)。
			uint32_t globalBarrierBefore{ 0 };
			uint32_t globalBarrierAfter{ 0 };
			std::vector<Access> accesses{};
		};

		/** 実行バッチ(キューごとの連続パス)と、提出前に GPU で待つバッチ(キュー間の待ち = 同期の検査用)。 */
		struct Batch final
		{
			bool asyncCompute{ false };
			std::vector<uint16_t> passIndices{};
			std::vector<uint16_t> waitBatches{};
		};

		struct Texture final
		{
			String name{};
			String formatName{};
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			uint16_t mips{ 1 };
			bool imported{ false };
			bool placed{ false };         // トランジェントヒープへ placed 配置された
			uint16_t heapIndex{ 0 };
			uint64_t offsetInBytes{ 0 };
			uint64_t sizeInBytes{ 0 };
			uint16_t firstUsePass{ 0xFFFF };
			uint16_t lastUsePass{ 0xFFFF };
		};

		struct Buffer final
		{
			String name{};
			uint64_t sizeInBytes{ 0 };
			bool imported{ false };
			uint16_t firstUsePass{ 0xFFFF };
			uint16_t lastUsePass{ 0xFFFF };
		};

		struct Heap final
		{
			uint64_t sizeInBytes{ 0 };
			uint64_t peakUsedBytes{ 0 };  // このフレームの placed の max(offset+size)
		};

		std::vector<Pass> passes{};
		std::vector<Batch> batches{};
		std::vector<Texture> textures{};
		std::vector<Buffer> buffers{};
		std::vector<Heap> heaps{};
		uint32_t culledPassCount{ 0 };
		uint32_t batchCount{ 0 };
		uint32_t validationErrors{ 0 };
		bool valid{ false }; // 一度でも充填されたか(初回フレームのプレースホルダ表示用)
	};
}
