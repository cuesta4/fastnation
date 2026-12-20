// SPDX-License-Identifier: GPL-2.0-or-later
#include "ui/trophies.h"
#include <array>
#include <climits>
#include <format>
#include <iterator>
#include <vector>
#include "orbis/common/endian.h"
#include "orbis/core/file_sys/fs.h"
#include "ui/imgui_texture.h"

namespace Fastnation::Trophies {
namespace {
struct Row {
    Grade grade;
    std::string_view english;
    std::array<std::string_view, 14> text;  // the game's languages, in its own order: DK ... LAS
};
constexpr Row catalog[]{
#include "deadnation_trophies.inc"
};
static_assert(std::size(catalog) == size_t(Count));

struct TrpHeader {
    u32_be magic, version;
    u64_be size;
    u32_be count, stride;
};
struct TrpEntry {
    char name[32];
    u64_be offset, size;
    u32_be flags;
    char padding[12];
};
static_assert(sizeof(TrpHeader) == 24 && sizeof(TrpEntry) == 64);
}

std::string_view Name(int id, int language) {
    const auto& row = catalog[id];
    return size_t(language) < row.text.size() ? row.text[size_t(language)] : row.english;
}

static std::vector<u8> ReadIcon(int id) {
    auto* mounts = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    auto file = mounts->Open("/app0/sce_sys/trophy/trophy00.trp");
    TrpHeader header{};
    constexpr u64 table_offset = 0x60;
    using Common::FS::SeekOrigin;
    if (!file || file->Read(&header, sizeof(header)) != sizeof(header) || header.magic != 0xDCA24D00)
        return {};
    const u64 size = file->Size();
    const u32 stride = header.stride, count = header.count;
    if (header.size != size || size < table_offset || stride < sizeof(TrpEntry) ||
        count > (size - table_offset) / stride) return {};
    const u64 end_table = table_offset + u64(count) * stride;
    const auto icon = std::format("TROP{:03}.PNG", id);
    for (u64 pos = table_offset; pos < end_table; pos += stride) {
        TrpEntry entry{};
        if (!file->Seek(s64(pos), SeekOrigin::SetOrigin) || file->Read(&entry, sizeof(entry)) != sizeof(entry))
            return {};
        const std::string_view name(entry.name, sizeof(entry.name));
        if (entry.flags != 0 || name.substr(0, name.find('\0')) != icon) continue;
        const u64 offset = entry.offset, length = entry.size;
        if (offset < end_table || offset > size || length > size - offset || length > INT_MAX ||
            !file->Seek(s64(offset), SeekOrigin::SetOrigin)) return {};
        std::vector<u8> png(static_cast<size_t>(length));
        if (file->Read(png.data(), length) != s64(length)) return {};
        return png;
    }
    return {};
}

Grade GradeOf(int id) { return catalog[id].grade; }

ImGui::RefCountedTexture DecodeIcon(int id, int max_side) {
    return ImGui::RefCountedTexture::DecodePngTexture(ReadIcon(id), max_side);
}
}
