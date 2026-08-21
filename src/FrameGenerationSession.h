#pragma once

#include "Common.h"

class FrameGenerationSession
{
public:
	virtual ~FrameGenerationSession() = default;
	virtual void BeginFrame(uint32_t) {}
	virtual bool SubmitFrame(const sl::Constants& constants, ID3D11Resource* depth,
		ID3D11Resource* motionVectors, uint32_t width, uint32_t height, uint32_t frameId) = 0;
	virtual void SetEnabled(bool value) = 0;
	[[nodiscard]] virtual std::string StatusText() const = 0;
	[[nodiscard]] virtual bool IsSupported() const = 0;
	[[nodiscard]] virtual uint32_t FramesPresented() const = 0;
	[[nodiscard]] virtual uint32_t MaxGeneratedFrames() const = 0;
};
