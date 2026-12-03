#pragma once

#include <array>
#include <optional>
#include <span>

#include "common/common_types.h"
#include "shader_recompiler/environment.h"

namespace Tests {

constexpr u32 LoweredAddress(u32 index) {
    return 0x50 + index * 8 + ((index + 1) / 3) * 8;
}

inline std::optional<u64> LoweredInstruction(std::span<const u64> code, u32 address) {
    for (u32 i = 0; i < code.size(); ++i) {
        if (address == LoweredAddress(i)) {
            return code[i];
        }
    }
    return std::nullopt;
}

class FakeEnvironment : public Shader::Environment {
public:
    u64 ReadInstruction(u32) override { return 0; }
    u32 ReadCbufValue(u32, u32) override { return 0; }
    Shader::TextureType ReadTextureType(u32) override { return Shader::TextureType::Color2D; }
    Shader::TexturePixelFormat ReadTexturePixelFormat(u32) override {
        return Shader::TexturePixelFormat::A8B8G8R8_UNORM;
    }
    bool IsTexturePixelFormatInteger(u32) override { return false; }
    u32 ReadViewportTransformState() override { return 1; }
    u32 TextureBoundBuffer() const override { return 0; }
    u32 LocalMemorySize() const override { return 0; }
    u32 SharedMemorySize() const override { return 0; }
    std::array<u32, 3> WorkgroupSize() const override { return {1, 1, 1}; }
    bool HasHLEMacroState() const override { return false; }
    std::optional<Shader::ReplaceConstant> GetReplaceConstBuffer(u32, u32) override {
        return std::nullopt;
    }
    void Dump(u64, u64) override {}
};

}
