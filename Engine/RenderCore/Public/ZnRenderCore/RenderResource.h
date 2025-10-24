#pragma once
#include <nvrhi/nvrhi.h>

namespace zen
{
	class VertexBuffer
	{
	public:
		nvrhi::BufferHandle vertexBufferRhi{};
	};

	class IndexBuffer
	{
	public:
		nvrhi::BufferHandle indexBufferRhi{};
	};
}