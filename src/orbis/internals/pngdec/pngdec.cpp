// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// scePngDec on stb_image (already linked for the UI; its implementation lives in ui/ui_bridge.cpp) instead of
// libpng. The header fields libpng reported (bit depth, PNG color type, interlace, tRNS) are read from the
// PNG chunks directly, and decoding forces RGBA8, which is what shadPS4's libpng transforms always produced:
// 16-bit is stripped to 8, palette and sub-8-bit gray are expanded, tRNS becomes alpha, gray becomes RGB.

#include <cstring>
#include <utility>
#include <stb_image.h>

#include "orbis/internals/libs.h"
#include "orbis/internals/pngdec/pngdec.h"
#include "orbis/internals/pngdec/pngdec_error.h"
#include "orbis/logging/log.h"

namespace Libraries::PngDec {
namespace {

// Lives in the guest work memory QueryMemorySize asks for; decoding is stateless, so the fields stay unused.
struct PngHandler {
    void* png_ptr;
    void* info_ptr;
};

struct PngHeader {
    u32 width = 0, height = 0;
    u16 bit_depth = 0;
    int color_type = -1; // PNG IHDR color type: 0 gray, 2 RGB, 3 palette, 4 gray+alpha, 6 RGBA
    bool interlaced = false;
    bool has_trns = false;
};

u32 ReadBE32(const u8* p) {
    return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | u32(p[3]);
}

OrbisPngDecColorSpace MapPngColor(int color_type) {
    switch (color_type) {
    case 0:
        return OrbisPngDecColorSpace::Grayscale;
    case 2:
        return OrbisPngDecColorSpace::Rgb;
    case 3:
        return OrbisPngDecColorSpace::Clut;
    case 4:
        return OrbisPngDecColorSpace::GrayscaleAlpha;
    default:
        return OrbisPngDecColorSpace::Rgba;
    }
}

bool ParsePngHeader(const u8* data, u32 size, PngHeader& out) {
    static constexpr u8 kSignature[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (data == nullptr || size < 8 || std::memcmp(data, kSignature, 8) != 0) {
        return false;
    }
    // First chunk must be a complete IHDR.
    if (size < 8 + 8 + 13 || ReadBE32(data + 8) != 13 || std::memcmp(data + 12, "IHDR", 4) != 0) {
        return false;
    }
    out.width = ReadBE32(data + 16);
    out.height = ReadBE32(data + 20);
    out.bit_depth = data[24];
    out.color_type = data[25];
    if (out.color_type != 0 && out.color_type != 2 && out.color_type != 3 && out.color_type != 4 &&
        out.color_type != 6) {
        return false;
    }
    out.interlaced = data[28] == 1;

    // Walk the remaining chunks to IDAT looking for tRNS (bounded, so a truncated file just stops the walk).
    for (u32 pos = 8 + 8 + 13 + 4; pos + 8 <= size;) {
        const u32 chunk_size = ReadBE32(data + pos);
        if (chunk_size > size || u64(pos) + 8 + chunk_size > size) {
            break;
        }
        if (std::memcmp(data + pos + 4, "IDAT", 4) == 0) {
            break;
        }
        if (std::memcmp(data + pos + 4, "tRNS", 4) == 0) {
            out.has_trns = true;
        }
        pos += 8 + chunk_size + 4;
    }
    return true;
}

void FillImageInfo(const PngHeader& header, OrbisPngDecImageInfo* image_info) {
    image_info->image_width = header.width;
    image_info->image_height = header.height;
    image_info->color_space = MapPngColor(header.color_type);
    image_info->bit_depth = header.bit_depth;
    image_info->image_flag = OrbisPngDecImageFlag::None;
    if (header.interlaced) {
        image_info->image_flag |= OrbisPngDecImageFlag::Adam7Interlace;
    }
    if (header.has_trns) {
        image_info->image_flag |= OrbisPngDecImageFlag::TrnsChunkExist;
    }
}

} // namespace

s32 PS4_SYSV_ABI scePngDecCreate(const OrbisPngDecCreateParam* param, void* memoryAddress,
                                 u32 memorySize, OrbisPngDecHandle* handle) {
    if (param == nullptr || param->attribute > 1) {
        LOG_ERROR(Lib_Png, "Invalid param!");
        return ORBIS_PNG_DEC_ERROR_INVALID_PARAM;
    }
    if (memoryAddress == nullptr) {
        LOG_ERROR(Lib_Png, "Invalid memory address!");
        return ORBIS_PNG_DEC_ERROR_INVALID_ADDR;
    }
    if (param->max_image_width - 1 > 1000000) {
        LOG_ERROR(Lib_Png, "Invalid size! width = {}", param->max_image_width);
        return ORBIS_PNG_DEC_ERROR_INVALID_SIZE;
    }
    auto pngh = static_cast<PngHandler*>(memoryAddress);
    *pngh = {};
    *handle = pngh;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI scePngDecDecode(OrbisPngDecHandle handle, const OrbisPngDecDecodeParam* param,
                                 OrbisPngDecImageInfo* imageInfo) {
    if (handle == nullptr) {
        LOG_ERROR(Lib_Png, "invalid handle!");
        return ORBIS_PNG_DEC_ERROR_INVALID_HANDLE;
    }
    if (param == nullptr) {
        LOG_ERROR(Lib_Png, "Invalid param!");
        return ORBIS_PNG_DEC_ERROR_INVALID_PARAM;
    }
    if (param->png_mem_addr == nullptr || param->image_mem_addr == nullptr) {
        LOG_ERROR(Lib_Png, "invalid image address!");
        return ORBIS_PNG_DEC_ERROR_INVALID_ADDR;
    }
    LOG_TRACE(Lib_Png,
              "pngMemSize = {} , imageMemSize = {} , pixelFormat = {} , alphaValue = {} , "
              "imagePitch = {}",
              param->png_mem_size, param->image_mem_size, int(param->pixel_format),
              param->alpha_value, param->image_pitch);

    PngHeader header;
    if (!ParsePngHeader(param->png_mem_addr, param->png_mem_size, header)) {
        LOG_ERROR(Lib_Png, "Memory doesn't contain a valid png file");
        return ORBIS_PNG_DEC_ERROR_INVALID_DATA;
    }
    if (imageInfo != nullptr) {
        FillImageInfo(header, imageInfo);
    }

    int width = 0, height = 0, comp = 0;
    u8* pixels = stbi_load_from_memory(param->png_mem_addr, int(param->png_mem_size), &width,
                                       &height, &comp, 4);
    if (pixels == nullptr) {
        LOG_ERROR(Lib_Png, "PNG decode failed");
        return ORBIS_PNG_DEC_ERROR_INVALID_DATA;
    }

    const u32 w = u32(width), h = u32(height);
    const bool has_alpha = header.color_type == 6 || header.color_type == 4 || header.has_trns;
    const u8 filler = param->alpha_value > 0xFF ? u8(param->alpha_value >> 8)
                                                : u8(param->alpha_value);
    for (u64 i = 0, count = u64(w) * h; i < count; ++i) {
        if (!has_alpha) {
            pixels[i * 4 + 3] = filler;
        }
        if (param->pixel_format == OrbisPngDecPixelFormat::B8G8R8A8) {
            std::swap(pixels[i * 4 + 0], pixels[i * 4 + 2]);
        }
    }

    const u32 stride = param->image_pitch > 0 ? param->image_pitch : w * 4;
    for (u32 y = 0; y < h; ++y) {
        std::memcpy(param->image_mem_addr + u64(y) * stride, pixels + u64(y) * w * 4, w * 4);
    }
    stbi_image_free(pixels);

    return (w > 32767 || h > 32767) ? 0 : s32((w << 16) | h);
}

s32 PS4_SYSV_ABI scePngDecDecodeWithInputControl() {
    LOG_ERROR(Lib_Png, "(STUBBED)called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI scePngDecDelete(OrbisPngDecHandle handle) {
    if (handle == nullptr) {
        return ORBIS_PNG_DEC_ERROR_INVALID_HANDLE;
    }
    *static_cast<PngHandler*>(handle) = {};
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI scePngDecParseHeader(const OrbisPngDecParseParam* param,
                                      OrbisPngDecImageInfo* imageInfo) {
    if (param == nullptr || imageInfo == nullptr) {
        LOG_ERROR(Lib_Png, "Invalid param!");
        return ORBIS_PNG_DEC_ERROR_INVALID_PARAM;
    }
    if (param->png_mem_addr == nullptr) {
        LOG_ERROR(Lib_Png, "Invalid png address!");
        return ORBIS_PNG_DEC_ERROR_INVALID_ADDR;
    }

    PngHeader header;
    if (!ParsePngHeader(param->png_mem_addr, param->png_mem_size, header)) {
        LOG_ERROR(Lib_Png, "Memory doesn't contain a valid png file");
        return ORBIS_PNG_DEC_ERROR_INVALID_DATA;
    }
    FillImageInfo(header, imageInfo);
    LOG_TRACE(
        Lib_Png,
        "imageWidth = {} , imageHeight = {} , colorSpace = {} , bitDepth = {} , imageFlag = {}",
        imageInfo->image_width, imageInfo->image_height, int(imageInfo->color_space),
        imageInfo->bit_depth, int(imageInfo->image_flag));
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI scePngDecQueryMemorySize(const OrbisPngDecCreateParam* param) {
    if (param == nullptr) {
        LOG_ERROR(Lib_Png, "Invalid param!");
        return ORBIS_PNG_DEC_ERROR_INVALID_PARAM;
    }
    if (param->attribute > 1) {
        LOG_ERROR(Lib_Png, "Invalid attribute! attribute = {}", param->attribute);
        return ORBIS_PNG_DEC_ERROR_INVALID_ADDR;
    }
    if (param->max_image_width - 1 > 1000000) {
        LOG_ERROR(Lib_Png, "Invalid size! width = {}", param->max_image_width);
        return ORBIS_PNG_DEC_ERROR_INVALID_SIZE;
    }
    return sizeof(PngHandler);
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("m0uW+8pFyaw", "libScePngDec", 1, "libScePngDec", scePngDecCreate);
    LIB_FUNCTION("WC216DD3El4", "libScePngDec", 1, "libScePngDec", scePngDecDecode);
    LIB_FUNCTION("cJ--1xAbj-I", "libScePngDec", 1, "libScePngDec", scePngDecDecodeWithInputControl);
    LIB_FUNCTION("QbD+eENEwo8", "libScePngDec", 1, "libScePngDec", scePngDecDelete);
    LIB_FUNCTION("U6h4e5JRPaQ", "libScePngDec", 1, "libScePngDec", scePngDecParseHeader);
    LIB_FUNCTION("-6srIGbLTIU", "libScePngDec", 1, "libScePngDec", scePngDecQueryMemorySize);
}

} // namespace Libraries::PngDec
