#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* 共有マテリアルレコードバッファ(bindless `StructuredBuffer<GpuMaterial>` 相当)の所有者。
	* 各レコードに **materialId(= バッファ index)** を割り当て、まとめて GPU バッファへ upload する。
	* 「共有リソースは system/cache が所有」の Material 版(将来 PSO cache と並ぶ)。シェーダは
	* materialId でこのバッファを bindless 引きする([[runtime-material-system]])。
	* device を ctor 注入し dtor でバッファ破棄(**device 破棄より前に破棄すること**)。
	* (骨格: Register→Upload の二段。再 Upload は作り直し。差分更新/容量管理は次段。)
	*/
	class MaterialSystem final
	{
	public:
		explicit MaterialSystem(rhi::Device& device) : _device{ device } {}
		ZNENGINE_API ~MaterialSystem();

		MaterialSystem(const MaterialSystem&) = delete;
		MaterialSystem& operator=(const MaterialSystem&) = delete;

		/** レコードを登録し materialId(index)を返す(CPU 蓄積。GPU 反映は Upload)。 */
		[[nodiscard]] ZNENGINE_API uint32_t Register(const GpuMaterial& record);

		/** 蓄積レコードを GPU バッファへ作成/更新する(Register 後に呼ぶ)。 */
		ZNENGINE_API void Upload();

		/** bindless SRV index(シェーダが materialId で引くバッファ)。未 Upload は InvalidBindlessIndex。 */
		[[nodiscard]] ZNENGINE_API uint32_t BufferSrvIndex() const;

	private:
		rhi::Device& _device;
		std::vector<GpuMaterial> _records{};
		rhi::BufferHandle _buffer{};
	};
}
