#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>

namespace zen
{
	class ShaderLibrary;

	/**
	* マテリアルシェーダ(=グラフから生成された PS)の PSO キャッシュ。
	*
	* キーは概念的には (生成ソースのハッシュ, パス種別, 頂点ファクトリ, レンダーステート, permutation フラグ)。
	* 現状はパス=GBuffer / 頂点ファクトリ=静的メッシュ / ステート=不透明の 1 通りに固定しているため、
	* 実キーは sourceHash のみ(次元を足すときにキー構造体へ拡張する)。
	* **同じグラフ構造(=同じ生成ソース)のマテリアルは PSO を共有し、パラメータ値だけ違うものは
	* 新しい PSO を作らない**(値はソースに焼かれずパラメータバッファ側にあるため hash が一致する)。
	*
	* VS は共有(MeshGBufferMaterial.slang の VsMeshGBufferMaterial)。PS は cook 済みマテリアル
	* (.znasset の bulk)の DXIL を受け取る。bytecode を持たないマテリアルは DefaultPipeline
	* (PsMeshGBufferDefault = 固定 PBR)で描く。
	*
	* エントリはセッション中保持する(ホットリロードで hash が変わると新エントリが増える。
	* 旧 PSO は再利用に備えて破棄しない=エディタ用途では許容。上限管理は将来の仕事)。
	* device を ctor 注入し dtor で全 PSO 破棄(**device 破棄より前に破棄すること**)。
	*/
	class ZNRENDERER_API MaterialShaderCache final
	{
	public:
		MaterialShaderCache(rhi::Device& device, ShaderLibrary& shaders);
		~MaterialShaderCache();

		MaterialShaderCache(const MaterialShaderCache&) = delete;
		MaterialShaderCache& operator=(const MaterialShaderCache&) = delete;

		/** 既定マテリアル(固定 PBR)の PSO。グラフ未割当/palette/バイトコード欠落の slot はこれで描く。 */
		[[nodiscard]] rhi::PipelineHandle DefaultPipeline() const noexcept { return _defaultPipeline; }

		/**
		* 生成ソースハッシュに対応する PSO を返す(未作成なら psBytecode から作成してキャッシュ)。
		* psBytecode が空、または PSO 生成に失敗した場合は DefaultPipeline を返す(描画は止めない)。
		*/
		[[nodiscard]] rhi::PipelineHandle GetOrCreate(std::string_view sourceHash, Span<const std::byte> psBytecode);

	private:
		[[nodiscard]] rhi::PipelineHandle CreateGBufferPipeline(
			Span<const std::byte> psBytecode, const char8_t* debugName) const;

		rhi::Device& _device;
		ShaderLibrary& _shaders;
		rhi::PipelineHandle _defaultPipeline{};
		std::unordered_map<std::string, rhi::PipelineHandle> _pipelines{};
	};
}
