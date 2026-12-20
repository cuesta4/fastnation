// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// libSceXml SAX half (sce::Xml::Sax::Parser), implemented from the PS4 SDK headers: shadPS4 has no Xml
// implementation. Guest object layouts follow those headers (all single `impl` pointers; String is
// {buffer, size} with a 64-bit size), and DocumentHandler/MemAllocator are guest C++ objects reached
// through their vtables with the SysV ABI (complete dtor, deleting dtor, then the declared virtuals).

#include <cstring>
#include <deque>
#include <new>
#include <string>
#include <string_view>
#include <vector>

#include "orbis/common/types.h"
#include "orbis/internals/libs.h"
#include "orbis/logging/log.h"

namespace Libraries::Xml {
namespace {

// ---- guest layouts (PS4 SDK 4.50 xml/xml_types.h) ----

struct GuestString {
    const char* buffer;
    u64 size;
};

struct GuestInitParameter {
    void* allocator; // sce::Xml::MemAllocator*
    void* userData;
    s32 reserve[4];
};

struct GuestImplObject {
    void* impl;
};

// ---- host-side impls ----

struct InitializerImpl {
    void* allocator; // guest MemAllocator*, or nullptr for host allocation
    void* userData;
};

struct AttrImpl {
    std::string name;
    std::string value;
    bool owned = false; // freed by Attr::terminate when the guest owns the Attr
};

struct AttributeListImpl {
    std::vector<AttrImpl*> attrs;
    bool guest_owned = false; // freed by AttributeList::~AttributeList when the guest owns the list
};

struct ParserImpl {
    void* allocator = nullptr;
    void* userData = nullptr;
    void* handler = nullptr; // guest Sax::DocumentHandler*
    void* saxUserData = nullptr;
    bool skipWs = false;
    bool resolveEntity = false;
    std::string input;
    size_t pos = 0;
    std::vector<std::string> stack;
    std::deque<std::string> arena; // element names and text handed to the handler during an event
    bool started = false;
    bool sawRoot = false;
    bool failed = false;
    s32 error = 0;
};

// ---- result codes (xml/xml_result.h: error offset 0x80850000, info offset 0x00850000) ----

constexpr s32 kOk = 0;
constexpr s32 kNoMemory = -2138767359;
constexpr s32 kNotInitialized = -2138767358;
constexpr s32 kInvalidArgument = -2138767357;
constexpr s32 kUnexpectedEoF = -2138767352;
constexpr s32 kSyntaxError = -2138767351;
constexpr s32 kEndTagMismatch = -2138767350;
constexpr s32 kInvalidDecValue = -2138767348;
constexpr s32 kInvalidHexValue = -2138767347;
constexpr s32 kClosingBracketNotFound = -2138767346;
constexpr s32 kEqualityNotFound = -2138767345;
constexpr s32 kSemicolonNotFound = -2138767344;
constexpr s32 kQuoteNotFound = -2138767343;
constexpr s32 kCommentEndNotFound = -2138767342;
constexpr s32 kCdataEndNotFound = -2138767341;
constexpr s32 kDtdEndNotFound = -2138767340;
constexpr s32 kHandlerNotSet = -2138767338;
constexpr s32 kDocumentElementNotFound = -2138767335;
constexpr s32 kDuplicateAttrName = -2138767334;
constexpr s32 kParseInProgress = 8716289;
constexpr s32 kParseAborted = 8716290;
constexpr s32 kMultipleInitialized = 8716291;

// ---- guest MemAllocator (vtable: dtor complete, dtor deleting, allocate, deallocate) ----

using GuestAllocate = void* PS4_SYSV_ABI (*)(void* self, u64 size, void* userData);
using GuestDeallocate = void PS4_SYSV_ABI (*)(void* self, void* ptr, void* userData);

void** GuestVtable(void* obj) {
    return *reinterpret_cast<void***>(obj);
}

template <typename T>
T* ImplAlloc(void* allocator, void* userData) {
    void* mem = nullptr;
    if (allocator != nullptr) {
        auto allocate = reinterpret_cast<GuestAllocate>(GuestVtable(allocator)[2]);
        mem = allocate(allocator, sizeof(T), userData);
    } else {
        mem = ::operator new(sizeof(T));
    }
    return mem != nullptr ? new (mem) T() : nullptr;
}

template <typename T>
void ImplFree(T* ptr, void* allocator, void* userData) {
    if (ptr == nullptr) {
        return;
    }
    ptr->~T();
    if (allocator != nullptr) {
        auto deallocate = reinterpret_cast<GuestDeallocate>(GuestVtable(allocator)[3]);
        deallocate(allocator, ptr, userData);
    } else {
        ::operator delete(ptr);
    }
}

void DeleteAttrListImpl(AttributeListImpl* impl) {
    if (impl == nullptr) {
        return;
    }
    for (AttrImpl* attr : impl->attrs) {
        delete attr;
    }
    delete impl;
}

// ---- SAX event dispatch (vtable: dtor x2, startDocument, startElement, characters, endElement,
// ----                       endDocument, skippedText, entityData, fatalError) ----

using EvStartDocument = s32 PS4_SYSV_ABI (*)(void* self, void* userData);
using EvStartElement = s32 PS4_SYSV_ABI (*)(void* self, void* userData, const GuestString* name,
                                            const GuestImplObject* attrList);
using EvCharacters = s32 PS4_SYSV_ABI (*)(void* self, void* userData, const GuestString* ch);
using EvEndElement = s32 PS4_SYSV_ABI (*)(void* self, void* userData, const GuestString* name);
using EvSkippedText = s32 PS4_SYSV_ABI (*)(void* self, void* userData, s32 tokenType,
                                           const GuestString* text);
using EvEntityData = s32 PS4_SYSV_ABI (*)(void* self, void* userData, s32 entityType,
                                          const GuestString* name);
using EvFatalError = void PS4_SYSV_ABI (*)(void* self, void* userData, s32 errCode);

template <typename Fn>
Fn HandlerFn(ParserImpl& impl, int slot) {
    return reinterpret_cast<Fn>(GuestVtable(impl.handler)[slot]);
}

s32 EvStartDocumentCall(ParserImpl& impl) {
    return HandlerFn<EvStartDocument>(impl, 2)(impl.handler, impl.saxUserData);
}

s32 EvStartElementCall(ParserImpl& impl, const GuestString& name, const GuestImplObject& attrList) {
    return HandlerFn<EvStartElement>(impl, 3)(impl.handler, impl.saxUserData, &name, &attrList);
}

s32 EvCharactersCall(ParserImpl& impl, const GuestString& ch) {
    return HandlerFn<EvCharacters>(impl, 4)(impl.handler, impl.saxUserData, &ch);
}

s32 EvEndElementCall(ParserImpl& impl, const GuestString& name) {
    return HandlerFn<EvEndElement>(impl, 5)(impl.handler, impl.saxUserData, &name);
}

s32 EvEndDocumentCall(ParserImpl& impl) {
    return HandlerFn<EvStartDocument>(impl, 6)(impl.handler, impl.saxUserData);
}

s32 EvSkippedTextCall(ParserImpl& impl, s32 tokenType, const GuestString& text) {
    return HandlerFn<EvSkippedText>(impl, 7)(impl.handler, impl.saxUserData, tokenType, &text);
}

s32 EvEntityDataCall(ParserImpl& impl, s32 entityType, const GuestString& name) {
    return HandlerFn<EvEntityData>(impl, 8)(impl.handler, impl.saxUserData, entityType, &name);
}

void EvFatalErrorCall(ParserImpl& impl, s32 errCode) {
    HandlerFn<EvFatalError>(impl, 9)(impl.handler, impl.saxUserData, errCode);
}

// Arena-copy a string for the duration of one handler call and view it as a guest String.
GuestString ArenaString(ParserImpl& impl, std::string_view text) {
    impl.arena.emplace_back(text);
    const std::string& stored = impl.arena.back();
    return {stored.data(), stored.size()};
}

s32 Fail(ParserImpl& impl, s32 errCode) {
    impl.failed = true;
    impl.error = errCode;
    EvFatalErrorCall(impl, errCode);
    return errCode;
}

// Token kinds for skippedText (xml/xml_types.h TokenType).
enum {
    kTokenDtd = 4,
    kTokenPi = 6,
    kTokenCdata = 8,
    kTokenComment = 10,
};

// Entity kinds for entityData (xml/xml_types.h EntityType).
enum {
    kEntityUnknown = 0,
    kEntityCharRef = 1,
    kEntityAmp = 2,
    kEntityQuot = 3,
    kEntityLt = 4,
    kEntityGt = 5,
    kEntityApos = 6,
};

constexpr s32 kNeedMore = 0x7FFFFFFF; // internal: token incomplete, wait for the next chunk

bool IsWs(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

void AppendUtf8(std::string& out, u32 cp) {
    if (cp < 0x80) {
        out += char(cp);
    } else if (cp < 0x800) {
        out += char(0xC0 | (cp >> 6));
        out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += char(0xE0 | (cp >> 12));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    } else {
        out += char(0xF0 | (cp >> 18));
        out += char(0x80 | ((cp >> 12) & 0x3F));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    }
}

// Resolve built-in entities and character references into `out`; unknown entities are reported with
// entityData and contribute nothing. Returns 0, a negative error, or kParseAborted.
s32 DecodeEntities(ParserImpl& impl, std::string_view text, std::string& out) {
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] != '&') {
            out += text[i++];
            continue;
        }
        const size_t semi = text.find(';', i);
        if (semi == std::string_view::npos) {
            return kSemicolonNotFound;
        }
        const std::string_view ent = text.substr(i + 1, semi - i - 1);
        if (!ent.empty() && ent[0] == '#') {
            bool hex = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X');
            std::string_view digits = ent.substr(hex ? 2 : 1);
            if (digits.empty()) {
                return hex ? kInvalidHexValue : kInvalidDecValue;
            }
            u32 cp = 0;
            for (char d : digits) {
                u32 v = 0;
                if (d >= '0' && d <= '9') {
                    v = u32(d - '0');
                } else if (hex && d >= 'a' && d <= 'f') {
                    v = u32(d - 'a' + 10);
                } else if (hex && d >= 'A' && d <= 'F') {
                    v = u32(d - 'A' + 10);
                } else {
                    return hex ? kInvalidHexValue : kInvalidDecValue;
                }
                cp = cp * (hex ? 16 : 10) + v;
            }
            AppendUtf8(out, cp);
        } else if (ent == "amp") {
            out += '&';
        } else if (ent == "quot") {
            out += '"';
        } else if (ent == "lt") {
            out += '<';
        } else if (ent == "gt") {
            out += '>';
        } else if (ent == "apos") {
            out += '\'';
        } else {
            const GuestString name = ArenaString(impl, ent);
            if (EvEntityDataCall(impl, kEntityUnknown, name) != 0) {
                return kParseAborted;
            }
        }
        i = semi + 1;
    }
    return kOk;
}

// Deliver one character-data run. Text outside the root element is ignored, as sceXml ignores it.
s32 DeliverText(ParserImpl& impl, std::string_view raw) {
    if (impl.stack.empty()) {
        return kOk;
    }
    bool all_ws = true;
    for (char c : raw) {
        if (!IsWs(c)) {
            all_ws = false;
            break;
        }
    }
    if (all_ws && impl.skipWs) {
        return kOk;
    }
    std::string decoded;
    if (impl.resolveEntity) {
        const s32 res = DecodeEntities(impl, raw, decoded);
        if (res != kOk) {
            return res;
        }
    } else {
        decoded.assign(raw);
    }
    const GuestString ch = ArenaString(impl, decoded);
    return EvCharactersCall(impl, ch) != 0 ? kParseAborted : kOk;
}

bool StartsWithAt(const std::string& s, size_t pos, std::string_view prefix) {
    return pos + prefix.size() <= s.size() && s.compare(pos, prefix.size(), prefix) == 0;
}

std::string_view TrimWs(std::string_view text) {
    while (!text.empty() && IsWs(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && IsWs(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

bool IsNameStart(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == ':' || c >= 0x80;
}

bool IsNameChar(unsigned char c) {
    return IsNameStart(c) || (c >= '0' && c <= '9') || c == '-' || c == '.';
}

// Parse one markup token at impl.pos (which points at '<'). On success impl.pos moves past the token
// and events have been delivered. Returns 0, kNeedMore (incomplete token, more input may follow),
// kParseAborted, or a negative error already routed through fatalError.
s32 ParseMarkup(ParserImpl& impl, bool is_final) {
    const std::string& in = impl.input;
    const size_t pos = impl.pos;
    const size_t size = in.size();
    const auto incomplete = [&](s32 final_error) -> s32 {
        return is_final ? Fail(impl, final_error) : kNeedMore;
    };
    const auto skipped = [&](s32 token, std::string_view text, size_t next) -> s32 {
        impl.pos = next;
        const GuestString value = ArenaString(impl, text);
        return EvSkippedTextCall(impl, token, value) != 0 ? kParseAborted : kOk;
    };

    if (pos + 1 >= size) {
        return incomplete(kUnexpectedEoF);
    }
    const char second = in[pos + 1];

    if (second == '/') { // end tag
        const size_t gt = in.find('>', pos + 2);
        if (gt == std::string::npos) {
            return incomplete(kClosingBracketNotFound);
        }
        const std::string_view name = TrimWs(std::string_view(in).substr(pos + 2, gt - pos - 2));
        if (impl.stack.empty() || std::string(name) != impl.stack.back()) {
            return Fail(impl, kEndTagMismatch);
        }
        impl.stack.pop_back();
        impl.pos = gt + 1;
        const GuestString value = ArenaString(impl, name);
        return EvEndElementCall(impl, value) != 0 ? kParseAborted : kOk;
    }
    if (second == '?') { // processing instruction / XML declaration
        const size_t end = in.find("?>", pos + 2);
        if (end == std::string::npos) {
            return incomplete(kClosingBracketNotFound);
        }
        return skipped(kTokenPi, TrimWs(std::string_view(in).substr(pos + 2, end - pos - 2)),
                       end + 2);
    }
    if (second == '!') {
        if (StartsWithAt(in, pos, "<!--")) {
            const size_t end = in.find("-->", pos + 4);
            if (end == std::string::npos) {
                return incomplete(kCommentEndNotFound);
            }
            return skipped(kTokenComment, std::string_view(in).substr(pos + 4, end - pos - 4),
                           end + 3);
        }
        if (StartsWithAt(in, pos, "<![CDATA[")) {
            const size_t end = in.find("]]>", pos + 9);
            if (end == std::string::npos) {
                return incomplete(kCdataEndNotFound);
            }
            return skipped(kTokenCdata, std::string_view(in).substr(pos + 9, end - pos - 9),
                           end + 3);
        }
        // DOCTYPE or other declaration: scan to '>' outside quotes and an internal subset.
        size_t i = pos + 2;
        int bracket_depth = 0;
        char quote = 0;
        while (i < size) {
            const char c = in[i];
            if (quote != 0) {
                if (c == quote) {
                    quote = 0;
                }
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '[') {
                ++bracket_depth;
            } else if (c == ']') {
                if (bracket_depth > 0) {
                    --bracket_depth;
                }
            } else if (c == '>' && bracket_depth == 0) {
                return skipped(kTokenDtd, std::string_view(in).substr(pos + 2, i - pos - 2), i + 1);
            }
            ++i;
        }
        return incomplete(kDtdEndNotFound);
    }
    if (!IsNameStart(static_cast<unsigned char>(second))) {
        return Fail(impl, kSyntaxError);
    }

    // Start tag: scan without consuming, so an incomplete tag is reparsed whole on the next chunk.
    size_t i = pos + 1;
    const size_t name_start = i;
    while (i < size && IsNameChar(static_cast<unsigned char>(in[i]))) {
        ++i;
    }
    if (i >= size) {
        return incomplete(kClosingBracketNotFound);
    }
    const std::string_view name = std::string_view(in).substr(name_start, i - name_start);
    std::vector<std::pair<std::string, std::string>> attrs;
    bool self_close = false;
    while (true) {
        while (i < size && IsWs(in[i])) {
            ++i;
        }
        if (i >= size) {
            return incomplete(kClosingBracketNotFound);
        }
        if (in[i] == '>') {
            ++i;
            break;
        }
        if (in[i] == '/') {
            if (i + 1 >= size) {
                return incomplete(kClosingBracketNotFound);
            }
            if (in[i + 1] != '>') {
                return Fail(impl, kSyntaxError);
            }
            self_close = true;
            i += 2;
            break;
        }
        const size_t attr_start = i;
        while (i < size && IsNameChar(static_cast<unsigned char>(in[i]))) {
            ++i;
        }
        if (i >= size) {
            return incomplete(kClosingBracketNotFound);
        }
        const std::string attr_name = in.substr(attr_start, i - attr_start);
        if (attr_name.empty()) {
            return Fail(impl, kSyntaxError);
        }
        while (i < size && IsWs(in[i])) {
            ++i;
        }
        if (i >= size) {
            return incomplete(kClosingBracketNotFound);
        }
        if (in[i] != '=') {
            return Fail(impl, kEqualityNotFound);
        }
        ++i;
        while (i < size && IsWs(in[i])) {
            ++i;
        }
        if (i >= size) {
            return incomplete(kQuoteNotFound);
        }
        const char quote = in[i];
        if (quote != '"' && quote != '\'') {
            return Fail(impl, kQuoteNotFound);
        }
        ++i;
        const size_t value_start = i;
        while (i < size && in[i] != quote) {
            ++i;
        }
        if (i >= size) {
            return incomplete(kQuoteNotFound);
        }
        std::string attr_value(in.substr(value_start, i - value_start));
        ++i;
        for (const auto& seen : attrs) {
            if (seen.first == attr_name) {
                return Fail(impl, kDuplicateAttrName);
            }
        }
        attrs.emplace_back(attr_name, std::move(attr_value));
    }

    impl.pos = i;
    auto* list_impl = new AttributeListImpl();
    for (auto& [attr_name, attr_value] : attrs) {
        std::string decoded = attr_value;
        if (impl.resolveEntity) {
            decoded.clear();
            const s32 res = DecodeEntities(impl, attr_value, decoded);
            if (res != kOk) {
                DeleteAttrListImpl(list_impl);
                return res == kParseAborted ? kParseAborted : Fail(impl, res);
            }
        }
        list_impl->attrs.push_back(new AttrImpl{attr_name, decoded, false});
    }
    GuestImplObject guest_list{list_impl};
    const GuestString guest_name = ArenaString(impl, name);
    impl.sawRoot = true;
    if (!self_close) {
        impl.stack.emplace_back(name);
    }
    const s32 start_res = EvStartElementCall(impl, guest_name, guest_list);
    DeleteAttrListImpl(list_impl);
    if (start_res != 0) {
        return kParseAborted;
    }
    if (self_close) {
        const GuestString end_name = ArenaString(impl, name);
        return EvEndElementCall(impl, end_name) != 0 ? kParseAborted : kOk;
    }
    return kOk;
}

void ResetDocument(ParserImpl& impl) {
    impl.input.clear();
    impl.pos = 0;
    impl.stack.clear();
    impl.arena.clear();
    impl.started = false;
    impl.sawRoot = false;
    impl.failed = false;
    impl.error = 0;
}

s32 ParseLoop(ParserImpl& impl, bool is_final) {
    if (!impl.started) {
        // Skip a UTF-8 BOM; a partial BOM at a chunk boundary waits for the rest.
        if (impl.pos == 0 && impl.input.size() >= 3 &&
            static_cast<unsigned char>(impl.input[0]) == 0xEF && static_cast<unsigned char>(impl.input[1]) == 0xBB &&
            static_cast<unsigned char>(impl.input[2]) == 0xBF) {
            impl.pos = 3;
        } else if (impl.pos == 0 && impl.input.size() < 3 && !is_final) {
            static constexpr char kBomPrefix[3] = {char(0xEF), char(0xBB), char(0xBF)};
            bool prefix = true;
            for (size_t i = 0; i < impl.input.size(); ++i) {
                prefix &= impl.input[i] == kBomPrefix[i];
            }
            if (prefix) {
                return kParseInProgress;
            }
        }
        impl.started = true;
        if (EvStartDocumentCall(impl) != 0) {
            return kParseAborted;
        }
    }

    while (impl.pos < impl.input.size()) {
        if (impl.input[impl.pos] == '<') {
            const s32 res = ParseMarkup(impl, is_final);
            if (res == kNeedMore) {
                break;
            }
            if (res != kOk) {
                return res;
            }
        } else {
            const size_t lt = impl.input.find('<', impl.pos);
            const size_t end = lt == std::string::npos ? impl.input.size() : lt;
            const std::string_view raw = std::string_view(impl.input).substr(impl.pos, end - impl.pos);
            const s32 res = DeliverText(impl, raw);
            impl.pos = end;
            if (res != kOk) {
                return res < 0 ? Fail(impl, res) : res;
            }
        }
    }
    if (impl.pos == impl.input.size()) {
        impl.input.clear();
        impl.pos = 0;
    }
    if (!is_final) {
        return kParseInProgress;
    }
    if (impl.pos < impl.input.size()) {
        return Fail(impl, kUnexpectedEoF);
    }
    if (!impl.stack.empty()) {
        return Fail(impl, kUnexpectedEoF);
    }
    if (!impl.sawRoot) {
        return Fail(impl, kDocumentElementNotFound);
    }
    if (EvEndDocumentCall(impl) != 0) {
        return kParseAborted;
    }
    return kOk;
}

} // namespace

namespace {

InitializerImpl* InitImplOf(void* self) {
    return static_cast<InitializerImpl*>(static_cast<GuestImplObject*>(self)->impl);
}

const InitializerImpl* InitImplOf(const void* self) {
    return static_cast<const InitializerImpl*>(static_cast<const GuestImplObject*>(self)->impl);
}

ParserImpl* ParserImplOf(void* self) {
    return static_cast<ParserImpl*>(static_cast<GuestImplObject*>(self)->impl);
}

AttributeListImpl* ListImplOf(void* self) {
    return static_cast<AttributeListImpl*>(static_cast<GuestImplObject*>(self)->impl);
}

const AttributeListImpl* ListImplOf(const void* self) {
    return static_cast<const AttributeListImpl*>(static_cast<const GuestImplObject*>(self)->impl);
}

AttrImpl* AttrImplOf(void* self) {
    return static_cast<AttrImpl*>(static_cast<GuestImplObject*>(self)->impl);
}

const AttrImpl* AttrImplOf(const void* self) {
    return static_cast<const AttrImpl*>(static_cast<const GuestImplObject*>(self)->impl);
}

void FreeInitializerImpl(InitializerImpl* impl) {
    ImplFree<InitializerImpl>(impl, impl != nullptr ? impl->allocator : nullptr,
                              impl != nullptr ? impl->userData : nullptr);
}

void FreeParserImpl(ParserImpl* impl) {
    ImplFree<ParserImpl>(impl, impl != nullptr ? impl->allocator : nullptr,
                         impl != nullptr ? impl->userData : nullptr);
}

} // namespace

// ---- sce::Xml::MemAllocator (base class of a guest subclass; its ctor runs before the subclass
// ---- vtable is installed, so there is nothing to set up here) ----

void PS4_SYSV_ABI _ZN3sce3Xml12MemAllocatorC2Ev(void*) {}

void PS4_SYSV_ABI _ZN3sce3Xml12MemAllocatorD1Ev(void*) {}

void PS4_SYSV_ABI _ZN3sce3Xml12MemAllocatorD2Ev(void*) {}

// ---- sce::Xml::String ----

void PS4_SYSV_ABI _ZN3sce3Xml6StringC1Ev(void* self) {
    *static_cast<GuestString*>(self) = {nullptr, 0};
}

void PS4_SYSV_ABI _ZN3sce3Xml6StringC2Ev(void* self) {
    *static_cast<GuestString*>(self) = {nullptr, 0};
}

void PS4_SYSV_ABI _ZN3sce3Xml6StringC1EPKc(void* self, const char* str) {
    *static_cast<GuestString*>(self) = {str, str != nullptr ? std::strlen(str) : 0};
}

void PS4_SYSV_ABI _ZN3sce3Xml6StringC2EPKc(void* self, const char* str) {
    *static_cast<GuestString*>(self) = {str, str != nullptr ? std::strlen(str) : 0};
}

void PS4_SYSV_ABI _ZN3sce3Xml6StringC1EPKcm(void* self, const char* str, u64 size) {
    *static_cast<GuestString*>(self) = {str, str != nullptr ? size : 0};
}

void PS4_SYSV_ABI _ZN3sce3Xml6StringC2EPKcm(void* self, const char* str, u64 size) {
    *static_cast<GuestString*>(self) = {str, str != nullptr ? size : 0};
}

void PS4_SYSV_ABI _ZN3sce3Xml6StringC1ERKS1_(void* self, const GuestString* src) {
    *static_cast<GuestString*>(self) = *src;
}

void PS4_SYSV_ABI _ZN3sce3Xml6StringC2ERKS1_(void* self, const GuestString* src) {
    *static_cast<GuestString*>(self) = *src;
}

GuestString* PS4_SYSV_ABI _ZN3sce3Xml6StringaSERKS1_(void* self, const GuestString* src) {
    *static_cast<GuestString*>(self) = *src;
    return static_cast<GuestString*>(self);
}

// ---- sce::Xml::Initializer ----

void PS4_SYSV_ABI _ZN3sce3Xml11InitializerC1Ev(void* self) {
    static_cast<GuestImplObject*>(self)->impl = nullptr;
}

void PS4_SYSV_ABI _ZN3sce3Xml11InitializerC2Ev(void* self) {
    static_cast<GuestImplObject*>(self)->impl = nullptr;
}

void PS4_SYSV_ABI _ZN3sce3Xml11InitializerD1Ev(void* self) {
    auto* obj = static_cast<GuestImplObject*>(self);
    FreeInitializerImpl(static_cast<InitializerImpl*>(obj->impl));
    obj->impl = nullptr;
}

void PS4_SYSV_ABI _ZN3sce3Xml11InitializerD2Ev(void* self) {
    auto* obj = static_cast<GuestImplObject*>(self);
    FreeInitializerImpl(static_cast<InitializerImpl*>(obj->impl));
    obj->impl = nullptr;
}

s32 PS4_SYSV_ABI _ZN3sce3Xml11Initializer10initializeEPKNS0_13InitParameterE(
    void* self, const GuestInitParameter* param) {
    if (InitImplOf(self) != nullptr) {
        return kMultipleInitialized;
    }
    if (param == nullptr) {
        return kInvalidArgument;
    }
    auto* impl = ImplAlloc<InitializerImpl>(param->allocator, param->userData);
    if (impl == nullptr) {
        return kNoMemory;
    }
    impl->allocator = param->allocator;
    impl->userData = param->userData;
    static_cast<GuestImplObject*>(self)->impl = impl;
    return kOk;
}

s32 PS4_SYSV_ABI _ZN3sce3Xml11Initializer9terminateEv(void* self) {
    auto* obj = static_cast<GuestImplObject*>(self);
    FreeInitializerImpl(static_cast<InitializerImpl*>(obj->impl));
    obj->impl = nullptr;
    return kOk;
}

// ---- sce::Xml::Sax::Parser ----

void PS4_SYSV_ABI _ZN3sce3Xml3Sax6ParserC1Ev(void* self) {
    static_cast<GuestImplObject*>(self)->impl = nullptr;
}

void PS4_SYSV_ABI _ZN3sce3Xml3Sax6ParserC2Ev(void* self) {
    static_cast<GuestImplObject*>(self)->impl = nullptr;
}

void PS4_SYSV_ABI _ZN3sce3Xml3Sax6ParserD1Ev(void* self) {
    auto* obj = static_cast<GuestImplObject*>(self);
    FreeParserImpl(static_cast<ParserImpl*>(obj->impl));
    obj->impl = nullptr;
}

void PS4_SYSV_ABI _ZN3sce3Xml3Sax6ParserD2Ev(void* self) {
    auto* obj = static_cast<GuestImplObject*>(self);
    FreeParserImpl(static_cast<ParserImpl*>(obj->impl));
    obj->impl = nullptr;
}

s32 PS4_SYSV_ABI _ZN3sce3Xml3Sax6Parser10initializeEPKNS0_11InitializerE(void* self,
                                                                        const void* init) {
    if (ParserImplOf(self) != nullptr) {
        return kMultipleInitialized;
    }
    const InitializerImpl* init_impl = init != nullptr ? InitImplOf(init) : nullptr;
    if (init_impl == nullptr) {
        return kInvalidArgument;
    }
    auto* impl = ImplAlloc<ParserImpl>(init_impl->allocator, init_impl->userData);
    if (impl == nullptr) {
        return kNoMemory;
    }
    impl->allocator = init_impl->allocator;
    impl->userData = init_impl->userData;
    static_cast<GuestImplObject*>(self)->impl = impl;
    return kOk;
}

s32 PS4_SYSV_ABI _ZN3sce3Xml3Sax6Parser9terminateEv(void* self) {
    auto* obj = static_cast<GuestImplObject*>(self);
    FreeParserImpl(static_cast<ParserImpl*>(obj->impl));
    obj->impl = nullptr;
    return kOk;
}

s32 PS4_SYSV_ABI _ZN3sce3Xml3Sax6Parser5resetEv(void* self) {
    ParserImpl* impl = ParserImplOf(self);
    if (impl == nullptr) {
        return kNotInitialized;
    }
    ResetDocument(*impl);
    return kOk;
}

void PS4_SYSV_ABI _ZN3sce3Xml3Sax6Parser18setDocumentHandlerEPNS1_15DocumentHandlerE(void* self,
                                                                                      void* handler) {
    if (ParserImpl* impl = ParserImplOf(self)) {
        impl->handler = handler;
    }
}

void PS4_SYSV_ABI _ZN3sce3Xml3Sax6Parser11setUserDataEPv(void* self, void* data) {
    if (ParserImpl* impl = ParserImplOf(self)) {
        impl->saxUserData = data;
    }
}

void PS4_SYSV_ABI _ZN3sce3Xml3Sax6Parser26setSkipIgnorableWhiteSpaceEb(void* self, bool skipped) {
    if (ParserImpl* impl = ParserImplOf(self)) {
        impl->skipWs = skipped;
    }
}

void PS4_SYSV_ABI _ZN3sce3Xml3Sax6Parser16setResolveEntityEb(void* self, bool resolved) {
    if (ParserImpl* impl = ParserImplOf(self)) {
        impl->resolveEntity = resolved;
    }
}

s32 PS4_SYSV_ABI _ZN3sce3Xml3Sax6Parser5parseEPKNS0_6StringEb(void* self,
                                                                const GuestString* text,
                                                                bool is_final) {
    ParserImpl* impl = ParserImplOf(self);
    if (impl == nullptr) {
        return kNotInitialized;
    }
    if (impl->failed) {
        return impl->error;
    }
    if (text == nullptr) {
        return kInvalidArgument;
    }
    if (impl->handler == nullptr) {
        return kHandlerNotSet;
    }
    if (text->buffer != nullptr && text->size > 0) {
        impl->input.append(text->buffer, size_t(text->size));
    }
    const s32 res = ParseLoop(*impl, is_final);
    if (res == kOk && is_final) {
        ResetDocument(*impl); // a final parse resets the parser for the next document
    }
    return res;
}

// ---- sce::Xml::AttributeList (read path used inside startElement) ----

void PS4_SYSV_ABI _ZN3sce3Xml13AttributeListC1Ev(void* self) {
    static_cast<GuestImplObject*>(self)->impl = nullptr;
}

void PS4_SYSV_ABI _ZN3sce3Xml13AttributeListC2Ev(void* self) {
    static_cast<GuestImplObject*>(self)->impl = nullptr;
}

void PS4_SYSV_ABI _ZN3sce3Xml13AttributeListC1ERKS1_(void* self, const void* src) {
    static_cast<GuestImplObject*>(self)->impl = static_cast<const GuestImplObject*>(src)->impl;
}

void PS4_SYSV_ABI _ZN3sce3Xml13AttributeListC2ERKS1_(void* self, const void* src) {
    static_cast<GuestImplObject*>(self)->impl = static_cast<const GuestImplObject*>(src)->impl;
}

// The impl is owned by whoever created the list (the parser during an event, the guest after
// initialize); destroying a view of it must not free it, so only terminate() releases it.
void PS4_SYSV_ABI _ZN3sce3Xml13AttributeListD1Ev(void*) {}

void PS4_SYSV_ABI _ZN3sce3Xml13AttributeListD2Ev(void*) {}

s32 PS4_SYSV_ABI _ZN3sce3Xml13AttributeList10initializeEPKNS0_11InitializerE(void* self,
                                                                            const void* init) {
    if (init == nullptr) {
        return kInvalidArgument;
    }
    auto* obj = static_cast<GuestImplObject*>(self);
    if (obj->impl == nullptr) {
        auto* impl = new AttributeListImpl();
        impl->guest_owned = true;
        obj->impl = impl;
    }
    return kOk;
}

s32 PS4_SYSV_ABI _ZN3sce3Xml13AttributeList9terminateEv(void* self) {
    auto* obj = static_cast<GuestImplObject*>(self);
    auto* impl = static_cast<AttributeListImpl*>(obj->impl);
    if (impl != nullptr && impl->guest_owned) {
        DeleteAttrListImpl(impl);
    }
    obj->impl = nullptr;
    return kOk;
}

u64 PS4_SYSV_ABI _ZNK3sce3Xml13AttributeList9getLengthEv(const void* self) {
    const AttributeListImpl* impl = ListImplOf(self);
    return impl != nullptr ? impl->attrs.size() : 0;
}

bool PS4_SYSV_ABI _ZNK3sce3Xml13AttributeList11isAvailableEv(const void* self) {
    return ListImplOf(self) != nullptr;
}

void PS4_SYSV_ABI _ZN3sce3Xml13AttributeList5clearEv(void* self) {
    AttributeListImpl* impl = ListImplOf(self);
    if (impl != nullptr) {
        for (AttrImpl* attr : impl->attrs) {
            delete attr;
        }
        impl->attrs.clear();
    }
}

s32 PS4_SYSV_ABI _ZN3sce3Xml13AttributeList12addAttributeEPKNS0_6StringES4_(
    void* self, const GuestString* name, const GuestString* value) {
    AttributeListImpl* impl = ListImplOf(self);
    if (impl == nullptr || name == nullptr) {
        return kInvalidArgument;
    }
    auto* attr = new AttrImpl();
    if (name->buffer != nullptr) {
        attr->name.assign(name->buffer, size_t(name->size));
    }
    if (value != nullptr && value->buffer != nullptr) {
        attr->value.assign(value->buffer, size_t(value->size));
    }
    impl->attrs.push_back(attr);
    return kOk;
}

// sce::Xml::Attr is a single impl pointer, returned by value from getAttribute.
struct GuestAttr {
    AttrImpl* impl;
};

GuestAttr PS4_SYSV_ABI _ZNK3sce3Xml13AttributeList12getAttributeEj(const void* self, u32 index) {
    const AttributeListImpl* impl = ListImplOf(self);
    if (impl == nullptr || index >= impl->attrs.size()) {
        return {nullptr};
    }
    return {impl->attrs[index]};
}

GuestAttr PS4_SYSV_ABI _ZNK3sce3Xml13AttributeList12getAttributeEPKNS0_6StringE(
    const void* self, const GuestString* name) {
    const AttributeListImpl* impl = ListImplOf(self);
    if (impl == nullptr) {
        return {nullptr};
    }
    const std::string_view wanted = name != nullptr && name->buffer != nullptr
                                        ? std::string_view(name->buffer, size_t(name->size))
                                        : std::string_view{};
    for (AttrImpl* attr : impl->attrs) {
        if (attr->name == wanted) {
            return {attr};
        }
    }
    return {nullptr};
}

// ---- sce::Xml::Attr ----

void PS4_SYSV_ABI _ZN3sce3Xml4AttrC1Ev(void* self) {
    static_cast<GuestImplObject*>(self)->impl = nullptr;
}

void PS4_SYSV_ABI _ZN3sce3Xml4AttrC2Ev(void* self) {
    static_cast<GuestImplObject*>(self)->impl = nullptr;
}

void PS4_SYSV_ABI _ZN3sce3Xml4AttrC1ERKS1_(void* self, const void* src) {
    static_cast<GuestImplObject*>(self)->impl = static_cast<const GuestImplObject*>(src)->impl;
}

void PS4_SYSV_ABI _ZN3sce3Xml4AttrC2ERKS1_(void* self, const void* src) {
    static_cast<GuestImplObject*>(self)->impl = static_cast<const GuestImplObject*>(src)->impl;
}

GuestAttr* PS4_SYSV_ABI _ZN3sce3Xml4AttraSERKS1_(void* self, const void* src) {
    static_cast<GuestImplObject*>(self)->impl = static_cast<const GuestImplObject*>(src)->impl;
    return static_cast<GuestAttr*>(self);
}

// Same ownership rule as AttributeList: only terminate() releases a guest-owned Attr.
void PS4_SYSV_ABI _ZN3sce3Xml4AttrD1Ev(void*) {}

void PS4_SYSV_ABI _ZN3sce3Xml4AttrD2Ev(void*) {}

s32 PS4_SYSV_ABI _ZN3sce3Xml4Attr10initializeEPKNS0_11InitializerE(void* self, const void* init) {
    if (init == nullptr) {
        return kInvalidArgument;
    }
    auto* obj = static_cast<GuestImplObject*>(self);
    if (obj->impl == nullptr) {
        auto* impl = new AttrImpl();
        impl->owned = true;
        obj->impl = impl;
    }
    return kOk;
}

s32 PS4_SYSV_ABI _ZN3sce3Xml4Attr9terminateEv(void* self) {
    auto* obj = static_cast<GuestImplObject*>(self);
    auto* impl = static_cast<AttrImpl*>(obj->impl);
    if (impl != nullptr && impl->owned) {
        delete impl;
    }
    obj->impl = nullptr;
    return kOk;
}

GuestString PS4_SYSV_ABI _ZNK3sce3Xml4Attr7getNameEv(const void* self) {
    const AttrImpl* impl = AttrImplOf(self);
    if (impl == nullptr) {
        return {"", 0};
    }
    return {impl->name.data(), impl->name.size()};
}

GuestString PS4_SYSV_ABI _ZNK3sce3Xml4Attr8getValueEv(const void* self) {
    const AttrImpl* impl = AttrImplOf(self);
    if (impl == nullptr) {
        return {"", 0};
    }
    return {impl->value.data(), impl->value.size()};
}

s32 PS4_SYSV_ABI _ZN3sce3Xml4Attr7setNameEPKNS0_6StringE(void* self, const GuestString* str) {
    AttrImpl* impl = AttrImplOf(self);
    if (impl == nullptr) {
        return kInvalidArgument;
    }
    impl->name.clear();
    if (str != nullptr && str->buffer != nullptr) {
        impl->name.assign(str->buffer, size_t(str->size));
    }
    return kOk;
}

s32 PS4_SYSV_ABI _ZN3sce3Xml4Attr8setValueEPKNS0_6StringE(void* self, const GuestString* str) {
    AttrImpl* impl = AttrImplOf(self);
    if (impl == nullptr) {
        return kInvalidArgument;
    }
    impl->value.clear();
    if (str != nullptr && str->buffer != nullptr) {
        impl->value.assign(str->buffer, size_t(str->size));
    }
    return kOk;
}

bool PS4_SYSV_ABI _ZNK3sce3Xml4Attr11isAvailableEv(const void* self) {
    return AttrImplOf(self) != nullptr;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("cXQ1mGsUUso", "libSceXml", 1, "libSceXml", _ZN3sce3Xml12MemAllocatorC2Ev);
    LIB_FUNCTION("WyGkGjCMbhc", "libSceXml", 1, "libSceXml", _ZN3sce3Xml12MemAllocatorD1Ev);
    LIB_FUNCTION("kaTn7C8H6iU", "libSceXml", 1, "libSceXml", _ZN3sce3Xml12MemAllocatorD2Ev);
    LIB_FUNCTION("Z9kvulfEIVU", "libSceXml", 1, "libSceXml", _ZN3sce3Xml6StringC1Ev);
    LIB_FUNCTION("UUydNdNg5Aw", "libSceXml", 1, "libSceXml", _ZN3sce3Xml6StringC2Ev);
    LIB_FUNCTION("t2dW1YJCdBE", "libSceXml", 1, "libSceXml", _ZN3sce3Xml6StringC1EPKc);
    LIB_FUNCTION("B6e7H-CKcPQ", "libSceXml", 1, "libSceXml", _ZN3sce3Xml6StringC2EPKc);
    LIB_FUNCTION("UmfVPAXbsR0", "libSceXml", 1, "libSceXml", _ZN3sce3Xml6StringC1EPKcm);
    LIB_FUNCTION("LOdAMm2YXIs", "libSceXml", 1, "libSceXml", _ZN3sce3Xml6StringC2EPKcm);
    LIB_FUNCTION("e9TNH6eNEnA", "libSceXml", 1, "libSceXml", _ZN3sce3Xml6StringC1ERKS1_);
    LIB_FUNCTION("20wueHdL0Nk", "libSceXml", 1, "libSceXml", _ZN3sce3Xml6StringC2ERKS1_);
    LIB_FUNCTION("vlhKurmO2dM", "libSceXml", 1, "libSceXml", _ZN3sce3Xml6StringaSERKS1_);
    LIB_FUNCTION("ZJgKN+own3w", "libSceXml", 1, "libSceXml", _ZN3sce3Xml11InitializerC1Ev);
    LIB_FUNCTION("HzmsiSfYg3Q", "libSceXml", 1, "libSceXml", _ZN3sce3Xml11InitializerC2Ev);
    LIB_FUNCTION("OUDdcf1tv80", "libSceXml", 1, "libSceXml", _ZN3sce3Xml11InitializerD1Ev);
    LIB_FUNCTION("6lEc1ExhDbE", "libSceXml", 1, "libSceXml", _ZN3sce3Xml11InitializerD2Ev);
    LIB_FUNCTION("0a42xZWTRqA", "libSceXml", 1, "libSceXml",
                 _ZN3sce3Xml11Initializer10initializeEPKNS0_13InitParameterE);
    LIB_FUNCTION("R2dhCyaDT48", "libSceXml", 1, "libSceXml", _ZN3sce3Xml11Initializer9terminateEv);
    LIB_FUNCTION("EpIfo9S64Yc", "libSceXml", 1, "libSceXml", _ZN3sce3Xml3Sax6ParserC1Ev);
    LIB_FUNCTION("E1QbfONrBrI", "libSceXml", 1, "libSceXml", _ZN3sce3Xml3Sax6ParserC2Ev);
    LIB_FUNCTION("gyuVdpJihv0", "libSceXml", 1, "libSceXml", _ZN3sce3Xml3Sax6ParserD1Ev);
    LIB_FUNCTION("xOC0RMoxhIM", "libSceXml", 1, "libSceXml", _ZN3sce3Xml3Sax6ParserD2Ev);
    LIB_FUNCTION("Jn066JNHRQc", "libSceXml", 1, "libSceXml",
                 _ZN3sce3Xml3Sax6Parser10initializeEPKNS0_11InitializerE);
    LIB_FUNCTION("c1T+xl90CI8", "libSceXml", 1, "libSceXml", _ZN3sce3Xml3Sax6Parser9terminateEv);
    LIB_FUNCTION("cR4ywoNCJ0M", "libSceXml", 1, "libSceXml", _ZN3sce3Xml3Sax6Parser5resetEv);
    LIB_FUNCTION("iwGQqOKMxec", "libSceXml", 1, "libSceXml",
                 _ZN3sce3Xml3Sax6Parser18setDocumentHandlerEPNS1_15DocumentHandlerE);
    LIB_FUNCTION("niOakMzo8VQ", "libSceXml", 1, "libSceXml", _ZN3sce3Xml3Sax6Parser11setUserDataEPv);
    LIB_FUNCTION("Q1PLuSTqHHU", "libSceXml", 1, "libSceXml",
                 _ZN3sce3Xml3Sax6Parser26setSkipIgnorableWhiteSpaceEb);
    LIB_FUNCTION("a-xgqpSqYX8", "libSceXml", 1, "libSceXml",
                 _ZN3sce3Xml3Sax6Parser16setResolveEntityEb);
    LIB_FUNCTION("ncY4waWIyVU", "libSceXml", 1, "libSceXml",
                 _ZN3sce3Xml3Sax6Parser5parseEPKNS0_6StringEb);
    LIB_FUNCTION("BmJSILyuz90", "libSceXml", 1, "libSceXml", _ZN3sce3Xml13AttributeListC1Ev);
    LIB_FUNCTION("MYonML9r0sQ", "libSceXml", 1, "libSceXml", _ZN3sce3Xml13AttributeListC2Ev);
    LIB_FUNCTION("NU1VKlqKDrA", "libSceXml", 1, "libSceXml", _ZN3sce3Xml13AttributeListC1ERKS1_);
    LIB_FUNCTION("Z56irUtiXt0", "libSceXml", 1, "libSceXml", _ZN3sce3Xml13AttributeListC2ERKS1_);
    LIB_FUNCTION("X4NiektK72E", "libSceXml", 1, "libSceXml", _ZN3sce3Xml13AttributeListD1Ev);
    LIB_FUNCTION("VwkgbfMINsc", "libSceXml", 1, "libSceXml", _ZN3sce3Xml13AttributeListD2Ev);
    LIB_FUNCTION("UrDhHj0xBLs", "libSceXml", 1, "libSceXml",
                 _ZN3sce3Xml13AttributeList10initializeEPKNS0_11InitializerE);
    LIB_FUNCTION("ezzkCWLzmI0", "libSceXml", 1, "libSceXml", _ZN3sce3Xml13AttributeList9terminateEv);
    LIB_FUNCTION("BcCD3V30xsk", "libSceXml", 1, "libSceXml",
                 _ZNK3sce3Xml13AttributeList9getLengthEv);
    LIB_FUNCTION("jO6F+B5EbzU", "libSceXml", 1, "libSceXml",
                 _ZNK3sce3Xml13AttributeList11isAvailableEv);
    LIB_FUNCTION("WLaUXcixYPw", "libSceXml", 1, "libSceXml",
                 _ZNK3sce3Xml13AttributeList12getAttributeEj);
    LIB_FUNCTION("r5YSgAZsO4o", "libSceXml", 1, "libSceXml",
                 _ZNK3sce3Xml13AttributeList12getAttributeEPKNS0_6StringE);
    LIB_FUNCTION("XarSmMr1Rf0", "libSceXml", 1, "libSceXml", _ZN3sce3Xml13AttributeList5clearEv);
    LIB_FUNCTION("ZnX-pfQnudw", "libSceXml", 1, "libSceXml",
                 _ZN3sce3Xml13AttributeList12addAttributeEPKNS0_6StringES4_);
    LIB_FUNCTION("GJucNrTY5kk", "libSceXml", 1, "libSceXml", _ZN3sce3Xml4AttrC1Ev);
    LIB_FUNCTION("Y+75-LnHTVo", "libSceXml", 1, "libSceXml", _ZN3sce3Xml4AttrC2Ev);
    LIB_FUNCTION("h4EDPDzHiX0", "libSceXml", 1, "libSceXml", _ZN3sce3Xml4AttrC1ERKS1_);
    LIB_FUNCTION("t1foZtjoF2w", "libSceXml", 1, "libSceXml", _ZN3sce3Xml4AttrC2ERKS1_);
    LIB_FUNCTION("4b-vop3WuR4", "libSceXml", 1, "libSceXml", _ZN3sce3Xml4AttraSERKS1_);
    LIB_FUNCTION("sfRXuOQix9A", "libSceXml", 1, "libSceXml", _ZN3sce3Xml4AttrD1Ev);
    LIB_FUNCTION("pCEC6vbRldc", "libSceXml", 1, "libSceXml", _ZN3sce3Xml4AttrD2Ev);
    LIB_FUNCTION("lT+hm4QHVUI", "libSceXml", 1, "libSceXml",
                 _ZN3sce3Xml4Attr10initializeEPKNS0_11InitializerE);
    LIB_FUNCTION("oBPtPb7GaMg", "libSceXml", 1, "libSceXml", _ZN3sce3Xml4Attr9terminateEv);
    LIB_FUNCTION("KgzBbi3DUDA", "libSceXml", 1, "libSceXml", _ZNK3sce3Xml4Attr7getNameEv);
    LIB_FUNCTION("QOmIaoXFNig", "libSceXml", 1, "libSceXml", _ZNK3sce3Xml4Attr8getValueEv);
    LIB_FUNCTION("2NrQs5Oc5NU", "libSceXml", 1, "libSceXml", _ZN3sce3Xml4Attr7setNameEPKNS0_6StringE);
    LIB_FUNCTION("ztPRp3gnFeo", "libSceXml", 1, "libSceXml", _ZN3sce3Xml4Attr8setValueEPKNS0_6StringE);
    LIB_FUNCTION("wlgM8cLl1mQ", "libSceXml", 1, "libSceXml", _ZNK3sce3Xml4Attr11isAvailableEv);
}

} // namespace Libraries::Xml

