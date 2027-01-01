#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <vector>
#include <string>
#include <unordered_map>
#include "minhook_x64.h"

// ============================================================================
// 1. version.dll transparent forwarding
// ============================================================================
static HMODULE g_real_ver = NULL;
static void load_real_ver(void) {
    if (g_real_ver) return;
    char sys[MAX_PATH];
    GetSystemDirectoryA(sys, MAX_PATH);
    char path[MAX_PATH];
    _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\version.dll", sys);
    g_real_ver = LoadLibraryA(path);
}

#define FWD(name, ret, params, args) \
    typedef ret (WINAPI *t_##name) params; \
    extern "C" ret WINAPI Proxy_##name params { \
        load_real_ver(); \
        t_##name fn = g_real_ver ? (t_##name)GetProcAddress(g_real_ver, #name) : NULL; \
        return fn ? fn args : (ret)0; \
    }

FWD(GetFileVersionInfoA, BOOL, (LPCSTR a, DWORD b, DWORD c, LPVOID d), (a,b,c,d))
FWD(GetFileVersionInfoByHandle, int, (int a, LPCWSTR b, int c, int d), (a,b,c,d))
FWD(GetFileVersionInfoExA, BOOL, (DWORD a, LPCSTR b, DWORD c, DWORD d, LPVOID e), (a,b,c,d,e))
FWD(GetFileVersionInfoExW, BOOL, (DWORD a, LPCWSTR b, DWORD c, DWORD d, LPVOID e), (a,b,c,d,e))
FWD(GetFileVersionInfoSizeA, DWORD, (LPCSTR a, LPDWORD b), (a,b))
FWD(GetFileVersionInfoSizeExA, DWORD, (DWORD a, LPCSTR b, LPDWORD c), (a,b,c))
FWD(GetFileVersionInfoSizeExW, DWORD, (DWORD a, LPCWSTR b, LPDWORD c), (a,b,c))
FWD(GetFileVersionInfoSizeW, DWORD, (LPCWSTR a, LPDWORD b), (a,b))
FWD(GetFileVersionInfoW, BOOL, (LPCWSTR a, DWORD b, DWORD c, LPVOID d), (a,b,c,d))
FWD(VerFindFileA, DWORD, (DWORD a, LPCSTR b, LPCSTR c, LPCSTR d, LPSTR e, PUINT f, LPSTR g, PUINT h), (a,b,c,d,e,f,g,h))
FWD(VerFindFileW, DWORD, (DWORD a, LPCWSTR b, LPCWSTR c, LPCWSTR d, LPWSTR e, PUINT f, LPWSTR g, PUINT h), (a,b,c,d,e,f,g,h))
FWD(VerInstallFileA, DWORD, (DWORD a, LPCSTR b, LPCSTR c, LPCSTR d, LPCSTR e, LPCSTR f, LPSTR g, PUINT h), (a,b,c,d,e,f,g,h))
FWD(VerInstallFileW, DWORD, (DWORD a, LPCWSTR b, LPCWSTR c, LPCWSTR d, LPCWSTR e, LPCWSTR f, LPWSTR g, PUINT h), (a,b,c,d,e,f,g,h))
FWD(VerLanguageNameA, DWORD, (DWORD a, LPSTR b, DWORD c), (a,b,c))
FWD(VerLanguageNameW, DWORD, (DWORD a, LPWSTR b, DWORD c), (a,b,c))
FWD(VerQueryValueA, BOOL, (LPCVOID a, LPCSTR b, LPVOID* c, PUINT d), (a,b,c,d))
FWD(VerQueryValueW, BOOL, (LPCVOID a, LPCWSTR b, LPVOID* c, PUINT d), (a,b,c,d))

// ============================================================================
// 2. Chowdren Engine ABI & Globals
// ============================================================================
static uintptr_t g_base = 0;
#define VA(rva) ((void*)(g_base + (rva)))

// Chowdren string (SSO when (b[0] & 1) == 0, heap when (b[0] & 1) == 1)
struct ChowString {
    uint8_t raw[64];
};

static inline const char* chow_data(const void* s, uint32_t* out_len) {
    const uint8_t* b = (const uint8_t*)s;
    if ((b[0] & 1) == 0) {
        if (out_len) *out_len = (uint32_t)(b[0] >> 1);
        return (const char*)(b + 1);
    } else {
        if (out_len) *out_len = *(const uint32_t*)(b + 4);
        return *(const char* const*)(b + 8);
    }
}

typedef void (*t_chow_resize)(void* s, uint32_t len);
static void chow_assign(void* s, const char* data, uint32_t len) {
    t_chow_resize fn_resize = (t_chow_resize)VA(0x35890);
    fn_resize(s, len);
    uint8_t* b = (uint8_t*)s;
    char* dst = ((b[0] & 1) == 0) ? (char*)(b + 1) : *(char**)(b + 8);
    if (len > 0) memcpy(dst, data, len);
}

struct ChowImage {
    uint16_t id;
    uint16_t flags;
    int16_t  hx, hy;
    int16_t  ax, ay;
    int16_t  width, height;
    uint32_t tex;
    uint32_t _pad;
    uint8_t* data;
    void*    alpha_mask;
};

struct ChowTexEntry {
    void*    d3d_tex;
    uint32_t filter;
    uint32_t wrap;
};

struct ChowVert {
    float x, y;
    uint32_t color; // 0xAARRGGBB
    float u, v;
    float u2, v2;   // TEXCOORD1: (0..1) backbuffer UVs initialized once by Chowdren at 0x56A33 (used by heat/water shaders!)
};

typedef uint32_t (*t_create_tex)(const void* rgba, int fmt, int w, int h);
typedef void (*t_draw_quad_commit)(uint32_t tex_id);

// Hooked function typedefs
typedef void (*t_window_init)(uint8_t fullscreen);
typedef void (*t_ini_load_file)(void* self, const void* filename, uint8_t a3, uint8_t a4, uint8_t a5);
typedef const void* (*t_ini_get_string)(void* self, const void* group, const void* item, const void* def);
typedef int  (*t_find_string)(const void* haystack, const void* needle, int start_pos);
typedef void (*t_active_force_frame)(void* self, int frame);
typedef void (*t_active_dtor)(void* self);
typedef void (*t_image_upload)(ChowImage* img);
typedef void (*t_active_draw)(void* self);
typedef void (*t_fbo_blit)(uint32_t fbo_tex_id);
typedef void* (*t_memchr_fn)(const void* buf, int c, size_t n);

static t_window_init        orig_window_init = NULL;
static t_ini_load_file      orig_ini_load_file = NULL;
static t_ini_get_string     orig_ini_get_string = NULL;
static t_find_string        orig_find_string = NULL;
static t_memchr_fn          orig_memchr = NULL;
static t_active_force_frame orig_active_force_frame = NULL;
static t_active_dtor        orig_active_dtor = NULL;
static t_image_upload       orig_image_upload = NULL;
static t_active_draw        orig_active_draw = NULL;
static t_fbo_blit           orig_fbo_blit = NULL;

// ============================================================================
// 3. Logging (optional, enabled only if esa_zh/debug.flag exists)
// ============================================================================
static FILE* g_log = NULL;
static char g_game_dir[MAX_PATH] = {0};

static void init_game_dir(void) {
    if (g_game_dir[0]) return;
    GetModuleFileNameA(NULL, g_game_dir, MAX_PATH);
    char* sl = strrchr(g_game_dir, '\\');
    if (sl) *sl = 0;
}

static void logf(const char* fmt, ...) {
    if (!g_log) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fflush(g_log);
}

// ============================================================================
// 4. Safe Self-Synchronizing 2-Byte CJK Codec + Pixel-Art Glyph Atlas
// ============================================================================
// Excluded bytes: 0xA4 ('¤'), 0xC4 ('Ä'), 0xC5 ('Å'), 0xD6 ('Ö'), 0xE4 ('ä'), 0xE9 ('é'), 0xFF
static uint8_t g_lead_bytes[60];
static uint8_t g_trail_bytes[60];
static int8_t  g_lead_idx[256];
static int8_t  g_trail_idx[256];

static void init_safe_codec(void) {
    memset(g_lead_idx, -1, sizeof(g_lead_idx));
    memset(g_trail_idx, -1, sizeof(g_trail_idx));
    int n = 0;
    for (int b = 0x80; b <= 0xFE; b++) {
        if (b == 0xA4 || b == 0xC4 || b == 0xC5 || b == 0xD6 || b == 0xE4 || b == 0xE9) continue;
        if (n < 60) {
            g_lead_bytes[n] = (uint8_t)b;
            g_lead_idx[b] = (int8_t)n;
            n++;
        } else if (n < 120) {
            int ti = n - 60;
            g_trail_bytes[ti] = (uint8_t)b;
            g_trail_idx[b] = (int8_t)ti;
            n++;
        }
    }
}

// Glyph Atlas: 1024 x 1024 RGBA, 64 x 64 grid of 16 x 16 cells = 4096 glyphs!
// Uses SimSun 12px (NONANTIALIASED_QUALITY) hand-hinted crisp retro pixel bitmaps!
static const int ATLAS_SIZE = 1024;
static const int CELL_SIZE  = 16;
static const int GRID_COLS  = ATLAS_SIZE / CELL_SIZE; // 64
static const int MAX_GLYPHS = GRID_COLS * GRID_COLS;  // 4096

struct GlyphInfo {
    wchar_t cp;
    uint16_t cell_idx;
    uint8_t  adv_px; // pixel advance width in 12px font (6 for half-width ASCII, 12 for CJK)
    uint8_t  pad;
    float    u1, v1, u2, v2; // exact UV of the 12x12 (or 6x12) glyph region inside cell
};

static uint8_t* g_atlas_rgba = NULL;
static uint32_t g_atlas_tex_id = 0;
static bool     g_atlas_dirty = false;
static int      g_glyph_count = 0;
static std::unordered_map<wchar_t, int> g_cp_to_glyph;
static std::vector<GlyphInfo> g_glyphs;

// Bidirectional table for our 2-byte safe code (index 0..3599 -> wchar_t)
static wchar_t g_code_to_cp[3600];
static std::unordered_map<wchar_t, uint16_t> g_cp_to_code;
static uint16_t g_code_count = 0;

// GDI scratch surface for rasterizing 16x16 glyphs cleanly
static HDC     g_gdi_dc = NULL;
static HBITMAP g_gdi_bm = NULL;
static HFONT   g_gdi_font = NULL;
static uint8_t* g_gdi_bits = NULL;

static void init_gdi_rasterizer(void) {
    if (g_gdi_dc) return;
    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = CELL_SIZE;
    bmi.bmiHeader.biHeight = -CELL_SIZE;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    g_gdi_dc = CreateCompatibleDC(NULL);
    void* bits = NULL;
    g_gdi_bm = CreateDIBSection(g_gdi_dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    g_gdi_bits = (uint8_t*)bits;
    SelectObject(g_gdi_dc, g_gdi_bm);

    // SimSun 12px has hand-tuned crisp 12x12 monochrome pixel bitmaps (EBDT)!
    g_gdi_font = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             GB2312_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             NONANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"SimSun");
    SelectObject(g_gdi_dc, g_gdi_font);
    SetBkMode(g_gdi_dc, TRANSPARENT);
    SetTextColor(g_gdi_dc, RGB(255, 255, 255));

    g_atlas_rgba = (uint8_t*)calloc((size_t)ATLAS_SIZE * ATLAS_SIZE * 4, 1);
}

static int ensure_glyph(wchar_t cp) {
    auto it = g_cp_to_glyph.find(cp);
    if (it != g_cp_to_glyph.end()) return it->second;
    if (g_glyph_count >= MAX_GLYPHS) return -1;

    init_gdi_rasterizer();
    int idx = g_glyph_count++;
    int cx = (idx % GRID_COLS) * CELL_SIZE;
    int cy = (idx / GRID_COLS) * CELL_SIZE;

    memset(g_gdi_bits, 0, (size_t)CELL_SIZE * CELL_SIZE * 4);
    wchar_t ch = cp;
    SIZE sz = { 12, 12 };
    GetTextExtentPoint32W(g_gdi_dc, &ch, 1, &sz);
    int adv = (int)sz.cx;
    if (adv <= 0) adv = (cp < 0x80) ? 6 : 12;
    if (adv > 14) adv = 14;

    // Render at (2, 2) inside 16x16 cell so 2px transparent border prevents any sampling bleed
    TextOutW(g_gdi_dc, 2, 2, &ch, 1);
    GdiFlush();

    for (int y = 0; y < CELL_SIZE; y++) {
        for (int x = 0; x < CELL_SIZE; x++) {
            uint8_t v = g_gdi_bits[(y * CELL_SIZE + x) * 4 + 0];
            uint8_t* dst = g_atlas_rgba + (((cy + y) * ATLAS_SIZE + (cx + x)) * 4);
            if (v > 0) {
                dst[0] = 255; dst[1] = 255; dst[2] = 255; dst[3] = 255;
            } else {
                dst[0] = 0; dst[1] = 0; dst[2] = 0; dst[3] = 0;
            }
        }
    }

    GlyphInfo gi;
    gi.cp = cp;
    gi.cell_idx = (uint16_t)idx;
    gi.adv_px = (uint8_t)adv;
    gi.pad = 0;
    // Exact UV of the [2..2+adv] x [2..14] box (12px tall)
    gi.u1 = (float)(cx + 2) / (float)ATLAS_SIZE;
    gi.v1 = (float)(cy + 2) / (float)ATLAS_SIZE;
    gi.u2 = (float)(cx + 2 + adv) / (float)ATLAS_SIZE;
    gi.v2 = (float)(cy + 14) / (float)ATLAS_SIZE;

    g_glyphs.push_back(gi);
    g_cp_to_glyph[cp] = idx;
    g_atlas_dirty = true;
    return idx;
}

static uint16_t register_safe_cp(wchar_t cp) {
    auto it = g_cp_to_code.find(cp);
    if (it != g_cp_to_code.end()) return it->second;
    if (g_code_count >= 3600) return 0;
    uint16_t id = g_code_count++;
    g_code_to_cp[id] = cp;
    g_cp_to_code[cp] = id;
    ensure_glyph(cp);
    return id;
}

// Decode UTF-8 text (with \cXX and \eXX escapes) into ESA's safe byte encoding!
static std::string encode_esa_text(const std::string& utf8) {
    std::string out;
    out.reserve(utf8.size());
    size_t i = 0, n = utf8.size();
    while (i < n) {
        uint8_t c = (uint8_t)utf8[i];
        // Escape sequences: \cXX -> 0xA4 XX, \eXX -> raw byte 0xXX
        if (c == '\\' && i + 3 < n && utf8[i + 1] == 'c') {
            out.push_back((char)0xA4);
            out.push_back(utf8[i + 2]);
            out.push_back(utf8[i + 3]);
            i += 4;
            continue;
        }
        if (c == '\\' && i + 3 < n && utf8[i + 1] == 'e') {
            char hx[3] = { utf8[i + 2], utf8[i + 3], 0 };
            unsigned int val = 0;
            if (sscanf_s(hx, "%x", &val) == 1) {
                out.push_back((char)(val & 0xFF));
                i += 4;
                continue;
            }
        }
        if (c < 0x80) {
            out.push_back((char)c);
            i++;
            continue;
        }
        // Decode UTF-8 codepoint
        uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0 && i + 1 < n) {
            cp = ((c & 0x1F) << 6) | ((uint8_t)utf8[i + 1] & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < n) {
            cp = ((c & 0x0F) << 12) | (((uint8_t)utf8[i + 1] & 0x3F) << 6) | ((uint8_t)utf8[i + 2] & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < n) {
            cp = ((c & 0x07) << 18) | (((uint8_t)utf8[i + 1] & 0x3F) << 12) |
                 (((uint8_t)utf8[i + 2] & 0x3F) << 6) | ((uint8_t)utf8[i + 3] & 0x3F);
            i += 4;
        } else {
            i++;
            continue;
        }
        // Preserve raw ESA control codepoints if author wrote literal '¤','Ä','Å','Ö','ä','é'
        if (cp == 0xA4 || cp == 0xC4 || cp == 0xC5 || cp == 0xD6 || cp == 0xE4 || cp == 0xE9) {
            out.push_back((char)(cp & 0xFF));
            continue;
        }
        if (cp <= 0xFFFF) {
            uint16_t id = register_safe_cp((wchar_t)cp);
            out.push_back((char)g_lead_bytes[id / 60]);
            out.push_back((char)g_trail_bytes[id % 60]);
        }
    }
    return out;
}

static std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

// ============================================================================
// 5. Localization Data Tables (loaded from esa_zh/*.tsv)
// ============================================================================
struct DialogueEntry {
    ChowString cs;
};
static std::unordered_map<std::string, DialogueEntry*> g_dialogue_map; // key = "section\x01item" (lowercased!)
static void* g_dialogue_ini = NULL;

struct BlankRect {
    int x, y, w, h;
    uint32_t rgba;       // fill color in RGBA byte order
    uint32_t match_rgba; // if use_match: only replace pixels matching this RGBA
    bool auto_sample;
    bool use_match;
};

struct UiTextItem {
    std::wstring text;
    float x, y, w, h;     // rect in sprite local coords (game pixels!)
    float glyph_h;        // height in game pixels (e.g. 6.0f, 5.5f, 8.0f)
    uint32_t top_argb;    // 0xAARRGGBB
    uint32_t bot_argb;    // 0xAARRGGBB
    int align;            // 0 = left, 1 = center, 2 = right
    int shadow;           // 0 = none, 1 = 1px shadow
};

struct UiSpriteOverride {
    std::vector<BlankRect> blanks;
    std::vector<UiTextItem> texts;
};

static std::unordered_map<uint16_t, UiSpriteOverride> g_ui_sprites;

// Per-image sampled gradient colors + 1-bit opacity mask for exact Z-order occlusion!
struct ImgGradient {
    bool valid;
    uint8_t tr, tg, tb; // top/bright color
    uint8_t br, bg, bb; // bottom/rich color
    uint16_t mask_w, mask_h;
    std::vector<uint8_t> opaque_bits; // 1 bit per pixel (alpha >= 200), populated if w*h >= 64
};
static ImgGradient g_img_colors[6500];

static inline bool img_pixel_opaque(const ImgGradient& im, int lx, int ly) {
    if (im.opaque_bits.empty() || lx < 0 || ly < 0 || lx >= (int)im.mask_w || ly >= (int)im.mask_h) return false;
    size_t bit = (size_t)ly * (size_t)im.mask_w + (size_t)lx;
    return (im.opaque_bits[bit >> 3] & (1u << (bit & 7))) != 0;
}

static std::string to_lower_ascii(const char* s, size_t n) {
    std::string r;
    r.reserve(n);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        r.push_back((c >= 'A' && c <= 'Z') ? (char)(c | 0x20) : (char)c);
    }
    return r;
}

static bool read_file_lines(const char* rel_path, std::vector<std::string>& lines) {
    char path[MAX_PATH];
    _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\%s", g_game_dir, rel_path);
    FILE* f = NULL;
    fopen_s(&f, path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return true; }
    std::string buf((size_t)sz, '\0');
    fread(&buf[0], 1, (size_t)sz, f);
    fclose(f);
    // Strip UTF-8 BOM if present
    size_t pos = 0;
    if (buf.size() >= 3 && (uint8_t)buf[0] == 0xEF && (uint8_t)buf[1] == 0xBB && (uint8_t)buf[2] == 0xBF) {
        pos = 3;
    }
    while (pos < buf.size()) {
        size_t nl = buf.find('\n', pos);
        if (nl == std::string::npos) nl = buf.size();
        std::string ln = buf.substr(pos, nl - pos);
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        lines.push_back(ln);
        pos = nl + 1;
    }
    return true;
}

static std::vector<std::string> split_tabs(const std::string& s) {
    std::vector<std::string> out;
    size_t p = 0;
    while (true) {
        size_t t = s.find('\t', p);
        if (t == std::string::npos) {
            out.push_back(s.substr(p));
            break;
        }
        out.push_back(s.substr(p, t - p));
        p = t + 1;
    }
    return out;
}

static void load_dialogue_tsv(void) {
    std::vector<std::string> lines;
    if (!read_file_lines("esa_zh\\dialogue.tsv", lines)) {
        logf("dialogue.tsv not found\n");
        return;
    }
    int loaded = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        if (lines[i].empty() || lines[i][0] == '#') continue;
        auto cols = split_tabs(lines[i]);
        if (cols.size() < 3) continue;
        if (i == 0 && cols[0] == "section") continue;
        std::string sec = to_lower_ascii(cols[0].c_str(), cols[0].size());
        std::string key = to_lower_ascii(cols[1].c_str(), cols[1].size());
        std::string zh  = cols[2];
        if (zh.empty()) continue;
        std::string enc = encode_esa_text(zh);
        DialogueEntry* de = (DialogueEntry*)calloc(1, sizeof(DialogueEntry));
        chow_assign(&de->cs, enc.data(), (uint32_t)enc.size());
        g_dialogue_map[sec + "\x01" + key] = de;
        loaded++;
    }
    logf("Loaded %d dialogue entries\n", loaded);
}

static void load_and_patch_global_strings(void) {
    std::vector<std::string> lines;
    if (!read_file_lines("esa_zh\\strings.tsv", lines)) {
        logf("strings.tsv not found\n");
        return;
    }
    int patched = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        if (lines[i].empty() || lines[i][0] == '#') continue;
        auto cols = split_tabs(lines[i]);
        if (cols.size() < 2) continue;
        if (i == 0 && cols[0] == "rva") continue;
        unsigned long rva = strtoul(cols[0].c_str(), NULL, 16);
        if (rva < 0x66A000 || rva >= 0x80E000) continue;
        std::string zh = cols[1];
        if (zh.empty()) continue;
        std::string enc = encode_esa_text(zh);
        chow_assign(VA(rva), enc.data(), (uint32_t)enc.size());
        patched++;
    }
    logf("Patched %d global strings\n", patched);
}

static void load_ui_sprites_tsv(void) {
    std::vector<std::string> lines;
    if (!read_file_lines("esa_zh\\ui_sprites.tsv", lines)) {
        logf("ui_sprites.tsv not found\n");
        return;
    }
    // Format:
    //   BLANK \t img_id_hex \t x \t y \t w \t h \t fill_hex_or_AUTO
    //   TEXT  \t img_id_hex \t x \t y \t w \t h \t glyph_h \t top_argb \t bot_argb \t align \t shadow \t utf8_text
    int nb = 0, nt = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        if (lines[i].empty() || lines[i][0] == '#') continue;
        auto cols = split_tabs(lines[i]);
        if (cols.size() < 7) continue;
        if (cols[0] == "BLANK" || cols[0] == "REPL") {
            uint16_t id = (uint16_t)strtoul(cols[1].c_str(), NULL, 16);
            BlankRect br;
            br.x = atoi(cols[2].c_str());
            br.y = atoi(cols[3].c_str());
            br.w = atoi(cols[4].c_str());
            br.h = atoi(cols[5].c_str());
            br.use_match = (cols[0] == "REPL");
            br.match_rgba = 0;
            size_t fill_col = br.use_match ? 7 : 6;
            if (br.use_match) {
                if (cols.size() < 8) continue;
                uint32_t mv = (uint32_t)strtoul(cols[6].c_str(), NULL, 16);
                uint8_t mr = (mv >> 24) & 0xFF, mg = (mv >> 16) & 0xFF, mb = (mv >> 8) & 0xFF, ma = mv & 0xFF;
                br.match_rgba = (uint32_t)mr | ((uint32_t)mg << 8) | ((uint32_t)mb << 16) | ((uint32_t)ma << 24);
            }
            if (cols[fill_col] == "AUTO" || cols[fill_col] == "auto") {
                br.auto_sample = true;
                br.rgba = 0;
            } else {
                br.auto_sample = false;
                uint32_t v = (uint32_t)strtoul(cols[fill_col].c_str(), NULL, 16);
                uint8_t r = (v >> 24) & 0xFF, g = (v >> 16) & 0xFF, b = (v >> 8) & 0xFF, a = v & 0xFF;
                br.rgba = (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
            }
            g_ui_sprites[id].blanks.push_back(br);
            nb++;
        } else if (cols[0] == "TEXT" && cols.size() >= 12) {
            uint16_t id = (uint16_t)strtoul(cols[1].c_str(), NULL, 16);
            UiTextItem ti;
            ti.x = (float)atof(cols[2].c_str());
            ti.y = (float)atof(cols[3].c_str());
            ti.w = (float)atof(cols[4].c_str());
            ti.h = (float)atof(cols[5].c_str());
            ti.glyph_h = (float)atof(cols[6].c_str());
            ti.top_argb = (uint32_t)strtoul(cols[7].c_str(), NULL, 16);
            ti.bot_argb = (uint32_t)strtoul(cols[8].c_str(), NULL, 16);
            ti.align = atoi(cols[9].c_str());
            ti.shadow = atoi(cols[10].c_str());
            ti.text = utf8_to_wide(cols[11]);
            for (wchar_t ch : ti.text) {
                if (ch != L' ' && ch != L'\n') ensure_glyph(ch);
            }
            g_ui_sprites[id].texts.push_back(ti);
            nt++;
        }
    }
    logf("Loaded %d UI blank rects, %d UI text items across %zu sprites\n", nb, nt, g_ui_sprites.size());
}

// ============================================================================
// 6. Active Letter Tracking + Per-Frame High-Res Glyph Queue
// ============================================================================
enum ActiveGlyphKind : uint8_t {
    AG_HIDDEN = 1,
    AG_CJK    = 2
};

struct ActiveGlyphTag {
    ActiveGlyphKind kind;
    wchar_t cp;
};

static std::unordered_map<void*, ActiveGlyphTag> g_active_map;
static int      g_pending_kind = 0; // 1 = lead, 2 = trail
static uint8_t  g_pending_byte = 0;
static void*    g_last_lead_obj = NULL;
static uint8_t  g_last_lead_byte = 0;
static int      g_last_lead_y = 0;

struct QueuedGlyph {
    int      glyph_idx;
    float    gx, gy, gw, gh; // in 160x128 game coords!
    uint32_t top_argb;
    uint32_t bot_argb;
    uint8_t  shadow;
};

static std::vector<QueuedGlyph> g_draw_queue;

static uint32_t modulate_argb(uint8_t r, uint8_t g, uint8_t b, uint32_t blend_rgba) {
    uint8_t br = (blend_rgba >> 0) & 0xFF;
    uint8_t bg = (blend_rgba >> 8) & 0xFF;
    uint8_t bb = (blend_rgba >> 16) & 0xFF;
    uint8_t ba = (blend_rgba >> 24) & 0xFF;
    uint8_t or_ = (uint8_t)((r * br) / 255);
    uint8_t og_ = (uint8_t)((g * bg) / 255);
    uint8_t ob_ = (uint8_t)((b * bb) / 255);
    return ((uint32_t)ba << 24) | ((uint32_t)or_ << 16) | ((uint32_t)og_ << 8) | (uint32_t)ob_;
}

static uint32_t modulate_argb_full(uint32_t argb, uint32_t blend_rgba) {
    uint8_t a = (argb >> 24) & 0xFF;
    uint8_t r = (argb >> 16) & 0xFF;
    uint8_t g = (argb >> 8)  & 0xFF;
    uint8_t b = (argb >> 0)  & 0xFF;
    uint8_t br = (blend_rgba >> 0) & 0xFF;
    uint8_t bg = (blend_rgba >> 8) & 0xFF;
    uint8_t bb = (blend_rgba >> 16) & 0xFF;
    uint8_t ba = (blend_rgba >> 24) & 0xFF;
    uint8_t oa = (uint8_t)((a * ba) / 255);
    uint8_t or_ = (uint8_t)((r * br) / 255);
    uint8_t og_ = (uint8_t)((g * bg) / 255);
    uint8_t ob_ = (uint8_t)((b * bb) / 255);
    return ((uint32_t)oa << 24) | ((uint32_t)or_ << 16) | ((uint32_t)og_ << 8) | (uint32_t)ob_;
}

static void queue_ui_text(const UiTextItem& ti, float base_x, float base_y,
                          float sx, float sy, uint32_t blend_rgba) {
    if (ti.text.empty()) return;
    float gh = ti.glyph_h * sy;
    float px_scale_x = (ti.glyph_h / 12.0f) * sx;
    // Measure total width in game pixels
    float total_w = 0.0f;
    for (wchar_t ch : ti.text) {
        if (ch == L' ') {
            total_w += 3.0f * (ti.glyph_h / 12.0f) * sx;
        } else {
            int gi = ensure_glyph(ch);
            if (gi >= 0) total_w += (float)g_glyphs[gi].adv_px * px_scale_x;
        }
    }
    float box_w = ti.w * sx;
    float box_h = ti.h * sy;
    // Auto-shrink horizontally slightly if text is wider than box
    float squeeze = 1.0f;
    if (box_w > 0.0f && total_w > box_w) {
        squeeze = box_w / total_w;
        total_w = box_w;
    }
    float cur_x = base_x + ti.x * sx;
    if (ti.align == 1 && box_w > 0.0f) cur_x += (box_w - total_w) * 0.5f;
    else if (ti.align == 2 && box_w > 0.0f) cur_x += (box_w - total_w);
    float cur_y = base_y + ti.y * sy;
    if (box_h > 0.0f) cur_y += (box_h - gh) * 0.5f;

    uint32_t top_c = modulate_argb_full(ti.top_argb, blend_rgba);
    uint32_t bot_c = modulate_argb_full(ti.bot_argb, blend_rgba);

    for (wchar_t ch : ti.text) {
        if (ch == L' ') {
            cur_x += 3.0f * (ti.glyph_h / 12.0f) * sx * squeeze;
            continue;
        }
        int gi = ensure_glyph(ch);
        if (gi < 0) continue;
        float gw = (float)g_glyphs[gi].adv_px * px_scale_x * squeeze;
        QueuedGlyph q;
        q.glyph_idx = gi;
        q.gx = cur_x;
        q.gy = cur_y;
        q.gw = gw;
        q.gh = gh;
        q.top_argb = top_c;
        q.bot_argb = bot_c;
        q.shadow = (uint8_t)ti.shadow;
        g_draw_queue.push_back(q);
        cur_x += gw;
    }
}

// ============================================================================
// 7. Hook Implementations
// ============================================================================
static bool g_initialized = false;

static void esa_zh_init(void) {
    if (g_initialized) return;
    g_initialized = true;
    init_game_dir();

    char dbg_flag[MAX_PATH];
    _snprintf_s(dbg_flag, sizeof(dbg_flag), _TRUNCATE, "%s\\esa_zh\\debug.flag", g_game_dir);
    if (GetFileAttributesA(dbg_flag) != INVALID_FILE_ATTRIBUTES) {
        char log_path[MAX_PATH];
        _snprintf_s(log_path, sizeof(log_path), _TRUNCATE, "%s\\esa_zh\\esa_zh.log", g_game_dir);
        fopen_s(&g_log, log_path, "w");
    }
    logf("=== ESA Chinese Localization Engine init (base=0x%llX) ===\n", (unsigned long long)g_base);

    init_safe_codec();
    // Pre-populate ASCII glyphs for UI labels
    for (wchar_t c = 0x21; c <= 0x7E; c++) ensure_glyph(c);

    load_dialogue_tsv();
    load_and_patch_global_strings();
    load_ui_sprites_tsv();
    logf("Atlas pre-rasterized %d glyphs, %u safe CJK codes\n", g_glyph_count, (unsigned)g_code_count);
}

static void hk_window_init(uint8_t fullscreen) {
    esa_zh_init();
    orig_window_init(fullscreen);
}

static void hk_ini_load_file(void* self, const void* filename, uint8_t a3, uint8_t a4, uint8_t a5) {
    if (filename) {
        uint32_t len = 0;
        const char* fn = chow_data(filename, &len);
        std::string low = to_lower_ascii(fn, len);
        if (low.find("dialogue.lar") != std::string::npos) {
            g_dialogue_ini = self;
            logf("Captured Dialogue INI object: %p (%.*s)\n", self, (int)len, fn);
        }
    }
    orig_ini_load_file(self, filename, a3, a4, a5);
}

static const void* hk_ini_get_string(void* self, const void* group, const void* item, const void* def) {
    if (self == g_dialogue_ini && group && item && !g_dialogue_map.empty()) {
        uint32_t glen = 0, ilen = 0;
        const char* g = chow_data(group, &glen);
        const char* it = chow_data(item, &ilen);
        std::string key = to_lower_ascii(g, glen) + "\x01" + to_lower_ascii(it, ilen);
        auto f = g_dialogue_map.find(key);
        if (f != g_dialogue_map.end()) {
            return &f->second->cs;
        }
    }
    return orig_ini_get_string(self, group, item, def);
}

static int hk_find_string(const void* haystack, const void* needle, int start_pos) {
    if (needle) {
        uint32_t nlen = 0;
        const char* nd = chow_data(needle, &nlen);
        if (nlen == 1) {
            uint8_t b = (uint8_t)nd[0];
            if (g_lead_idx[b] >= 0) {
                g_pending_kind = 1;
                g_pending_byte = b;
                return 0x10000000;
            }
            if (g_trail_idx[b] >= 0) {
                g_pending_kind = 2;
                g_pending_byte = b;
                return 0x10000000;
            }
        }
    }
    g_pending_kind = 0;
    return orig_find_string(haystack, needle, start_pos);
}

static void* hk_inlined_memchr(const void* buf, int c, size_t n) {
    uint8_t b = (uint8_t)(c & 0xFF);
    if (g_lead_idx[b] >= 0) {
        g_pending_kind = 1;
        g_pending_byte = b;
        return NULL;
    }
    if (g_trail_idx[b] >= 0) {
        g_pending_kind = 2;
        g_pending_byte = b;
        return NULL;
    }
    g_pending_kind = 0;
    return orig_memchr ? orig_memchr(buf, c, n) : NULL;
}

static void hk_active_force_frame(void* self, int frame) {
    if (((frame & 0xFFFF0000) == 0x10000000 || frame == -1) && g_pending_kind != 0) {
        int kind = g_pending_kind;
        uint8_t b = g_pending_byte;
        g_pending_kind = 0;

        orig_active_force_frame(self, 0);

        if (kind == 1) {
            g_active_map[self] = { AG_HIDDEN, 0 };
            g_last_lead_obj = self;
            g_last_lead_byte = b;
            g_last_lead_y = *(int*)((char*)self + 0x0C);
        } else if (kind == 2) {
            int li = g_lead_idx[g_last_lead_byte];
            int ti = g_trail_idx[b];
            if (g_last_lead_obj != NULL && li >= 0 && ti >= 0) {
                int code = li * 60 + ti;
                wchar_t cp = (code < 3600) ? g_code_to_cp[code] : 0;
                int cur_y = *(int*)((char*)self + 0x0C);
                if (cp != 0) {
                    if (cur_y == g_last_lead_y && g_last_lead_obj != self) {
                        g_active_map[g_last_lead_obj] = { AG_CJK, cp };
                        g_active_map[self] = { AG_HIDDEN, 0 };
                    } else {
                        g_active_map[self] = { AG_CJK, cp };
                    }
                } else {
                    g_active_map[self] = { AG_HIDDEN, 0 };
                }
            } else {
                g_active_map[self] = { AG_HIDDEN, 0 };
            }
            g_last_lead_obj = NULL;
        }
        return;
    }

    // Normal frame: clear any stale CJK tag on pooled/reused Active objects
    if (!g_active_map.empty()) {
        g_active_map.erase(self);
    }
    orig_active_force_frame(self, frame);
}

static void hk_active_dtor(void* self) {
    if (g_last_lead_obj == self) g_last_lead_obj = NULL;
    if (!g_active_map.empty()) g_active_map.erase(self);
    orig_active_dtor(self);
}

static void hk_image_upload(ChowImage* img) {
    if (img && img->tex == 0 && img->data != NULL && img->id < 6500) {
        int w = img->width, h = img->height;
        uint8_t* p = img->data;

        // 1. Sample brightest & bottom/rich opaque colors for automatic CJK palette matching
        int best_lum = -1;
        uint8_t tr = 255, tg = 255, tb = 255;
        int min_lum = 100000;
        uint8_t br = 220, bg = 180, bb = 120;
        bool found_any = false;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                uint8_t* px = p + (y * w + x) * 4;
                if (px[3] >= 180) {
                    found_any = true;
                    int lum = px[0] * 3 + px[1] * 6 + px[2];
                    if (lum > best_lum) { best_lum = lum; tr = px[0]; tg = px[1]; tb = px[2]; }
                    if (lum < min_lum)  { min_lum = lum;  br = px[0]; bg = px[1]; bb = px[2]; }
                }
            }
        }
        if (found_any) {
            g_img_colors[img->id].valid = true;
            g_img_colors[img->id].tr = tr; g_img_colors[img->id].tg = tg; g_img_colors[img->id].tb = tb;
            // If monochrome sprite, make bottom slightly richer/darker for authentic ESA shading
            if (best_lum == min_lum) {
                g_img_colors[img->id].br = (uint8_t)(tr * 82 / 100);
                g_img_colors[img->id].bg = (uint8_t)(tg * 78 / 100);
                g_img_colors[img->id].bb = (uint8_t)(tb * 85 / 100);
            } else {
                g_img_colors[img->id].br = br; g_img_colors[img->id].bg = bg; g_img_colors[img->id].bb = bb;
            }
        }

        // 2. Apply UI sprite blanking rects to erase baked English text before D3D9 upload
        auto it = g_ui_sprites.find(img->id);
        if (it != g_ui_sprites.end()) {
            for (const auto& br_rect : it->second.blanks) {
                uint32_t fill = br_rect.rgba;
                if (br_rect.auto_sample) {
                    int sx = br_rect.x; if (sx < 0) sx = 0; if (sx >= w) sx = w - 1;
                    int sy = br_rect.y; if (sy < 0) sy = 0; if (sy >= h) sy = h - 1;
                    memcpy(&fill, p + (sy * w + sx) * 4, 4);
                }
                int x0 = br_rect.x < 0 ? 0 : br_rect.x;
                int y0 = br_rect.y < 0 ? 0 : br_rect.y;
                int x1 = br_rect.x + br_rect.w; if (x1 > w) x1 = w;
                int y1 = br_rect.y + br_rect.h; if (y1 > h) y1 = h;
                for (int y = y0; y < y1; y++) {
                    for (int x = x0; x < x1; x++) {
                        uint8_t* dst = p + (y * w + x) * 4;
                        if (br_rect.use_match) {
                            uint32_t cur = 0;
                            memcpy(&cur, dst, 4);
                            if (cur != br_rect.match_rgba) continue;
                        }
                        memcpy(dst, &fill, 4);
                    }
                }
            }
        }

        // 3. Build 1-bit opacity mask (after blanking) for exact Z-order occlusion of earlier queued text!
        if (w > 0 && h > 0 && (w * h) >= 64) {
            ImgGradient& meta = g_img_colors[img->id];
            meta.mask_w = (uint16_t)w;
            meta.mask_h = (uint16_t)h;
            size_t nbits = (size_t)w * (size_t)h;
            meta.opaque_bits.assign((nbits + 7) >> 3, 0);
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < w; x++) {
                    if (p[(y * w + x) * 4 + 3] >= 200) {
                        size_t bit = (size_t)y * (size_t)w + (size_t)x;
                        meta.opaque_bits[bit >> 3] |= (uint8_t)(1u << (bit & 7));
                    }
                }
            }
        }
    }
    orig_image_upload(img);
}

static void hk_active_draw(void* self) {
    auto it = g_active_map.find(self);
    if (it != g_active_map.end()) {
        if (it->second.kind == AG_HIDDEN) return;

        // AG_CJK: queue high-res pixel-art Chinese glyph instead of drawing dummy 4x6 English frame!
        int view_w = *(int*)VA(0x7569E0);
        int view_h = *(int*)VA(0x7569E4);
        if (view_w == 160 && view_h == 128) {
            float sx = *(float*)((char*)self + 0xD0);
            float sy = *(float*)((char*)self + 0xD4);
            uint32_t blend = *(uint32_t*)((char*)self + 0x5C);
            if (sx > 0.0f && sy > 0.0f && ((blend >> 24) & 0xFF) > 0) {
                int x = *(int*)((char*)self + 0x08);
                int y = *(int*)((char*)self + 0x0C);
                ChowImage* img = *(ChowImage**)((char*)self + 0x170);
                int hx = img ? img->hx : 0;
                int hy = img ? img->hy : 0;
                int off_x = *(int*)VA(0x7569D0);
                int off_y = *(int*)VA(0x7569D4);
                int vx    = *(int*)VA(0x7569D8);
                int vy    = *(int*)VA(0x7569DC);

                float gx = (float)(x + off_x - vx) - (float)hx * sx;
                float gy = (float)(y + off_y - vy) - (float)hy * sy;

                // Ensure image is loaded & uploaded once so we have sampled its exact RGB colors!
                uint8_t tr = 255, tg = 224, tb = 128, br = 228, bg = 153, bb = 80;
                if (img && img->id < 6500) {
                    if (!g_img_colors[img->id].valid && img->tex == 0) {
                        if (img->data == NULL) {
                            ((t_image_upload)VA(0x5D340))(img); // Image::load
                        }
                        if (img->data != NULL) {
                            hk_image_upload(img);
                        }
                    }
                    if (g_img_colors[img->id].valid) {
                        tr = g_img_colors[img->id].tr; tg = g_img_colors[img->id].tg; tb = g_img_colors[img->id].tb;
                        br = g_img_colors[img->id].br; bg = g_img_colors[img->id].bg; bb = g_img_colors[img->id].bb;
                    }
                }
                int gi = ensure_glyph(it->second.cp);
                if (gi >= 0) {
                    QueuedGlyph q;
                    q.glyph_idx = gi;
                    // Chinese occupies 2 English cells = 8 x 6 game pixels (English ink is 5px tall + 1px line gap).
                    // Use 5.4f height (ink ~4.95px) top-aligned at gy - 0.35f so CJK aligns cleanly with English
                    // and leaves a crisp 1px inter-line gap in Credits and multi-line Dialogue boxes!
                    float cell_w = 8.0f * sx;
                    float draw_h = 5.4f * sy;
                    float draw_w = ((float)g_glyphs[gi].adv_px / 12.0f) * 5.6f * sx;
                    q.gx = gx + (cell_w - draw_w) * 0.5f;
                    q.gy = gy - 0.35f * sy;
                    q.gw = draw_w;
                    q.gh = draw_h;
                    q.top_argb = modulate_argb(tr, tg, tb, blend);
                    q.bot_argb = modulate_argb(br, bg, bb, blend);
                    q.shadow = 1;
                    g_draw_queue.push_back(q);
                }
            }
        }
        return;
    }

    // Normal Active object: draw sprite first (ensures hk_image_upload populates opacity mask)
    orig_active_draw(self);

    ChowImage* img = *(ChowImage**)((char*)self + 0x170);
    if (!img) return;

    int view_w = *(int*)VA(0x7569E0);
    int view_h = *(int*)VA(0x7569E4);
    if (view_w != 160 || view_h != 128) return;

    float sx = *(float*)((char*)self + 0xD0);
    float sy = *(float*)((char*)self + 0xD4);
    uint32_t blend = *(uint32_t*)((char*)self + 0x5C);
    uint8_t blend_a = (uint8_t)((blend >> 24) & 0xFF);
    if (sx <= 0.0f || sy <= 0.0f || blend_a == 0) return;

    int x = *(int*)((char*)self + 0x08);
    int y = *(int*)((char*)self + 0x0C);
    int off_x = *(int*)VA(0x7569D0);
    int off_y = *(int*)VA(0x7569D4);
    int vx    = *(int*)VA(0x7569D8);
    int vy    = *(int*)VA(0x7569DC);

    float base_x = (float)(x + off_x - vx) - (float)img->hx * sx;
    float base_y = (float)(y + off_y - vy) - (float)img->hy * sy;

    // 1. Z-order occlusion: if an opaque panel/cover sprite (e.g. Map cursor frame 0x0555,
    //    Quit confirmation 0x0A10/0x10EC, dialogue backdrop, fade curtain) draws opaque pixels
    //    over earlier queued glyphs, remove those occluded glyphs so they never punch through!
    //    Skip shader-driven effect sprites (e.g. heat/water wave overlay 0x371) which distort
    //    the backbuffer rather than covering UI with solid pixels.
    int obj_shader = *(int*)((char*)self + 0x60);
    if (!g_draw_queue.empty() && obj_shader == 0 && blend_a >= 200 && img->id < 6500) {
        const ImgGradient& meta = g_img_colors[img->id];
        float draw_w = (float)img->width * sx;
        float draw_h = (float)img->height * sy;
        if (!meta.opaque_bits.empty() && draw_w >= 16.0f && draw_h >= 5.0f) {
            float rx1 = base_x + draw_w;
            float ry1 = base_y + draw_h;
            size_t write_i = 0;
            for (size_t i = 0; i < g_draw_queue.size(); i++) {
                const QueuedGlyph& q = g_draw_queue[i];
                float cx = q.gx + q.gw * 0.5f;
                float cy = q.gy + q.gh * 0.5f;
                bool occluded = false;
                if (cx >= base_x && cx < rx1 && cy >= base_y && cy < ry1) {
                    int lx = (int)((cx - base_x) / sx);
                    int ly = (int)((cy - base_y) / sy);
                    if (img_pixel_opaque(meta, lx, ly)) {
                        occluded = true;
                    }
                }
                if (!occluded) {
                    if (write_i != i) g_draw_queue[write_i] = q;
                    write_i++;
                }
            }
            g_draw_queue.resize(write_i);
        }
    }

    // 2. Queue this sprite's own localized Chinese UI text overlays (drawn on top of itself!)
    if (g_ui_sprites.empty()) return;
    auto uit = g_ui_sprites.find(img->id);
    if (uit == g_ui_sprites.end() || uit->second.texts.empty()) return;

    for (const auto& ti : uit->second.texts) {
        queue_ui_text(ti, base_x, base_y, sx, sy, blend);
    }
}

static void draw_screen_quad(float sx1, float sy1, float sx2, float sy2,
                             float u1, float v1, float u2, float v2,
                             uint32_t top_argb, uint32_t bot_argb, uint32_t tex_id,
                             int win_w, int win_h) {
    float nx1 = (sx1 - 0.5f) * (2.0f / (float)win_w) - 1.0f;
    float nx2 = (sx2 - 0.5f) * (2.0f / (float)win_w) - 1.0f;
    float ny1 = -((sy1 - 0.5f) * (2.0f / (float)win_h) - 1.0f);
    float ny2 = -((sy2 - 0.5f) * (2.0f / (float)win_h) - 1.0f);

    // Preserve Chowdren's static TEXCOORD1 (u2, v2) layout set once at 0x56A33:
    // (0,0), (1,0), (1,1), (1,1), (0,1), (0,0). Backbuffer shaders (e.g. Volcano heat
    // haze & underwater distortion) rely on these never being overwritten!
    ChowVert* v = (ChowVert*)VA(0x756920);
    v[0] = { nx1, ny1, top_argb, u1, v1, 0.0f, 0.0f };
    v[1] = { nx2, ny1, top_argb, u2, v1, 1.0f, 0.0f };
    v[2] = { nx2, ny2, bot_argb, u2, v2, 1.0f, 1.0f };
    v[3] = { nx2, ny2, bot_argb, u2, v2, 1.0f, 1.0f };
    v[4] = { nx1, ny2, bot_argb, u1, v2, 0.0f, 1.0f };
    v[5] = { nx1, ny1, top_argb, u1, v1, 0.0f, 0.0f };

    t_draw_quad_commit commit = (t_draw_quad_commit)VA(0x560B0);
    commit(tex_id);
}

static void ensure_atlas_uploaded(void) {
    if (!g_atlas_rgba) return;
    ChowTexEntry* tex_table = (ChowTexEntry*)VA(0x6F4E68);
    bool need_upload = (g_atlas_tex_id == 0) || g_atlas_dirty ||
                       (g_atlas_tex_id < 25000 && tex_table[g_atlas_tex_id].d3d_tex == NULL);
    if (!need_upload) return;

    t_create_tex create_tex = (t_create_tex)VA(0x55AE0);
    // Note: if already uploaded once and just dirty, allocate new texture (rare - only if a new char appears)
    uint32_t new_id = create_tex(g_atlas_rgba, 0, ATLAS_SIZE, ATLAS_SIZE);
    if (new_id != 0) {
        g_atlas_tex_id = new_id;
        tex_table[new_id].filter = 1; // D3DTEXF_POINT -> razor-sharp retro pixels!
        tex_table[new_id].wrap   = 3; // D3DTADDRESS_CLAMP
        g_atlas_dirty = false;
    }
}

static void hk_fbo_blit(uint32_t fbo_tex_id) {
    orig_fbo_blit(fbo_tex_id);

    if (g_draw_queue.empty()) return;

    int win_w = *(int*)VA(0x66F398);
    int win_h = *(int*)VA(0x66F39C);
    int bx1   = *(int*)VA(0x66F3A0);
    int by1   = *(int*)VA(0x66F3A4);
    int bx2   = *(int*)VA(0x66F3A8);
    int by2   = *(int*)VA(0x66F3AC);
    if (win_w <= 0 || win_h <= 0 || bx2 <= bx1 || by2 <= by1) {
        g_draw_queue.clear();
        return;
    }

    ensure_atlas_uploaded();
    if (g_atlas_tex_id == 0) {
        g_draw_queue.clear();
        return;
    }

    float scale_x = (float)(bx2 - bx1) / 160.0f;
    float scale_y = (float)(by2 - by1) / 128.0f;
    float sh_off  = (scale_x >= 4.0f) ? floorf(scale_x * 0.25f) : 1.0f;
    if (sh_off < 1.0f) sh_off = 1.0f;

    for (const auto& q : g_draw_queue) {
        if (q.glyph_idx < 0 || q.glyph_idx >= (int)g_glyphs.size()) continue;
        // Skip glyphs completely outside 160x128 viewport
        if (q.gx + q.gw < -2.0f || q.gx > 162.0f || q.gy + q.gh < -2.0f || q.gy > 130.0f) continue;

        const GlyphInfo& gi = g_glyphs[q.glyph_idx];
        float sx1 = floorf((float)bx1 + q.gx * scale_x + 0.5f);
        float sy1 = floorf((float)by1 + q.gy * scale_y + 0.5f);
        float sx2 = floorf((float)bx1 + (q.gx + q.gw) * scale_x + 0.5f);
        float sy2 = floorf((float)by1 + (q.gy + q.gh) * scale_y + 0.5f);

        if (q.shadow) {
            uint8_t a = (uint8_t)((q.top_argb >> 24) & 0xFF);
            uint32_t sh_c = ((uint32_t)((a * 190) / 255) << 24); // black with proportional alpha
            draw_screen_quad(sx1 + sh_off, sy1 + sh_off, sx2 + sh_off, sy2 + sh_off,
                             gi.u1, gi.v1, gi.u2, gi.v2, sh_c, sh_c, g_atlas_tex_id, win_w, win_h);
        }
        draw_screen_quad(sx1, sy1, sx2, sy2,
                         gi.u1, gi.v1, gi.u2, gi.v2, q.top_argb, q.bot_argb, g_atlas_tex_id, win_w, win_h);
    }

    g_draw_queue.clear();
}

// ============================================================================
// 8. DllMain
// ============================================================================
BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hInst);
        load_real_ver();
        g_base = (uintptr_t)GetModuleHandleA(NULL);
        g_draw_queue.reserve(512);

        orig_window_init        = (t_window_init)       install_hook_near(VA(0x033F10), (void*)hk_window_init,        9);
        orig_ini_load_file      = (t_ini_load_file)     install_hook_near(VA(0x4205E0), (void*)hk_ini_load_file,     15);
        orig_ini_get_string     = (t_ini_get_string)    install_hook_near(VA(0x41FA30), (void*)hk_ini_get_string,    15);
        orig_find_string        = (t_find_string)       install_hook_near(VA(0x117D90), (void*)hk_find_string,       15);
        orig_memchr             = (t_memchr_fn)         patch_call_near(VA(0x0F6E0B),   (void*)hk_inlined_memchr);
                                                        patch_call_near(VA(0x3F444B),   (void*)hk_inlined_memchr);
        orig_active_force_frame = (t_active_force_frame)install_hook_near(VA(0x41B360), (void*)hk_active_force_frame, 8);
        orig_active_dtor        = (t_active_dtor)       install_hook_near(VA(0x41B250), (void*)hk_active_dtor,       10);
        orig_image_upload       = (t_image_upload)      install_hook_near(VA(0x069FB0), (void*)hk_image_upload,      10);
        orig_active_draw        = (t_active_draw)       install_hook_near(VA(0x41ACA0), (void*)hk_active_draw,       16);
        orig_fbo_blit           = (t_fbo_blit)          install_hook_near(VA(0x0561C0), (void*)hk_fbo_blit,          15);
    }
    return TRUE;
}
