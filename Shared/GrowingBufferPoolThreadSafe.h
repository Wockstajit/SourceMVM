#pragma once

#include "GrowingBuffer.h"
#include "TGrowingBufferPool.h"

#include <stack>
#include <mutex>
#include <vector>

namespace advancedfx {

	template<> class TGrowingBufferPool<true> {
	public:
		~TGrowingBufferPool()
		{
			while (!m_Buffers.empty()) {
				delete m_Buffers.top();
				m_Buffers.pop();
			}
		}

		virtual CGrowingBuffer* AquireBuffer(void) {
			std::unique_lock<std::mutex> lock(m_BuffersMutex);
			if (m_Buffers.empty()) {
				lock.unlock();
				return new CGrowingBuffer();
			}

			CGrowingBuffer* result = m_Buffers.top();
			m_Buffers.pop();
			return result;
		}

		virtual void ReleaseBuffer(CGrowingBuffer* buffer) {
			std::unique_lock<std::mutex> lock(m_BuffersMutex);
			m_Buffers.push(buffer);
		}

		void Trim(size_t maxKeep = 0) {
			std::vector<CGrowingBuffer*> toDelete;
			{
				std::unique_lock<std::mutex> lock(m_BuffersMutex);
				while (m_Buffers.size() > maxKeep) {
					toDelete.push_back(m_Buffers.top());
					m_Buffers.pop();
				}
			}
			for (CGrowingBuffer* buffer : toDelete)
				delete buffer;
		}

		void Clear() {
			Trim(0);
		}

	private:
		std::mutex m_BuffersMutex;
		std::stack<CGrowingBuffer*> m_Buffers;
	};

    typedef TGrowingBufferPool<true> CGrowingBufferPoolThreadSafe;
}

