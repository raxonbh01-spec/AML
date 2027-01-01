#include <mod/amlmod.h>
#include <mod/logger.h>

#include <jni.h>
#include <android/bitmap.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <algorithm>
#include <string>
#include <vector>
#include <unordered_map>

#include "logo_data.h"

MYMOD(net.gtasa.persian, GTASA Persian, 1.0, user)
NEEDGAME(com.rockstargames.gtasa)

using std::string;
using std::u16string;

static const float ICON_SCALE = 1.6f;   // اندازه آیکون دکمه وسط متن
static const uint32_t BOX_ALPHA = 160;  // تیرگی کادر زیرنویس

struct CRect { float v[4]; };
struct RGB { uint8_t r, g, b; };

// ---------- توابع بازی ----------
static void  (*PrintString)(float, float, char16_t*);
static void  (*GetTextRect)(CRect*, float, float, char16_t*);
static int   (*GetNumberLines)(float, float, char16_t*);
static void  (*SetColor)(uintptr_t);
static void  (*SetOrientation)(uint8_t);
static void  (*SetWrapx)(float);
static void  (*SetCentreSize)(float);
static void  (*SetScale)(float);
static float (*GetHeight)(bool);
static float (*GetStringWidth)(char16_t*, uint8_t, uint8_t);
static void  (*SpriteDraw)(void*, const CRect*, const uint32_t*);
static void  (*DrawRect)(const CRect*, const uint32_t*);
static void* (*RasterCreate)(int, int, int, int);
static uint8_t* (*RasterLock)(void*, uint8_t, int);
static void* (*RasterUnlock)(void*);
static void* (*TextureCreate)(void*);
static int   (*TextureDestroy)(void*);
static uint8_t* rsGlobal;
static void* (*FindPlayerPed)(int);

// ---------- وضعیت فونت ----------
static uint32_t color = 0xffffffff;
static int orient = 1;              // 0 وسط، 1 چپ، 2 راست
static float wrapX = 0, centreSize = 0, fontScale = 0;
static string dataDir;

// ---------- متن ----------
static std::unordered_map<u16string, u16string> TR;
struct Template { std::vector<u16string> lit; std::vector<char> kind; u16string fa; };
static std::vector<Template> templates;

static u16string utf8to16(const uint8_t* s, size_t len) {
    u16string out;
    for (size_t i = 0; i < len;) {
        uint32_t a = s[i++];
        int n = a >= 0xf0 ? 3 : a >= 0xe0 ? 2 : a >= 0xc2 ? 1 : 0;
        uint32_t cp = n ? (a & (0x3f >> n)) : a;
        int k = 0;
        while (k < n && i + k < len && (s[i + k] & 0xc0) == 0x80) cp = (cp << 6) | (s[i + k++] & 0x3f);
        if (k == n) i += n; else cp = a;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out += (char16_t)(0xd800 + (cp >> 10));
            out += (char16_t)(0xdc00 + (cp & 0x3ff));
        } else out += (char16_t)cp;
    }
    return out;
}

static string narrow(const u16string& s) { // فقط برای لاگ
    string o;
    for (char16_t c : s) {
        if (c < 0x80) o += (char)c;
        else if (c < 0x800) { o += (char)(0xc0 | (c >> 6)); o += (char)(0x80 | (c & 63)); }
        else { o += (char)(0xe0 | (c >> 12)); o += (char)(0x80 | ((c >> 6) & 63)); o += (char)(0x80 | (c & 63)); }
    }
    return o;
}

static bool isSpace(char16_t c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 0xa0; }

// تگ‌های ~x~ رو برمی‌داره و فاصله‌ها رو یکی می‌کنه
static u16string stripTokens(const u16string& s) {
    u16string o;
    bool space = false;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '~') {
            size_t e = s.find(u'~', i + 1);
            if (e != u16string::npos) { i = e; continue; }
        }
        if (isSpace(s[i])) { space = !o.empty(); continue; }
        if (space) { o += u' '; space = false; }
        o += s[i];
    }
    return o;
}

static bool readFile(const string& path, std::vector<uint8_t>& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    out.resize(n > 0 ? n : 0);
    bool ok = n > 0 && fread(out.data(), 1, n, f) == (size_t)n;
    fclose(f);
    return ok;
}

// ---------- GXT ----------
typedef std::unordered_map<string, u16string> Gxt;

static bool readGxt(const string& path, Gxt& out) {
    std::vector<uint8_t> d;
    if (!readFile(path, d) || d.size() < 12) return false;
    auto u16 = [&](size_t o) -> uint32_t { return o + 2 <= d.size() ? d[o] | (d[o + 1] << 8) : 0; };
    auto u32 = [&](size_t o) -> uint32_t { return u16(o) | (u16(o + 2) << 16); };
    auto tag = [&](size_t o, const char* t) { return o + 4 <= d.size() && !memcmp(&d[o], t, 4); };
    uint32_t bpc = u16(2);
    if (u16(0) != 4 || (bpc != 8 && bpc != 16) || !tag(4, "TABL")) return false;

    size_t count = u32(8) / 12;
    for (size_t i = 0; i < count; i++) {
        size_t e = 12 + i * 12;
        if (e + 12 > d.size()) return false;
        string name((const char*)&d[e], strnlen((const char*)&d[e], 8));
        size_t p = u32(e + 8);
        if (!tag(p, "TKEY")) p += 8;
        if (!tag(p, "TKEY")) return false;
        size_t keys = u32(p + 4) / 8;
        size_t data = p + 8 + keys * 8 + 8;
        for (size_t k = 0; k < keys; k++) {
            size_t o = data + u32(p + 8 + k * 8);
            uint32_t hash = u32(p + 12 + k * 8);
            u16string s;
            if (bpc == 16) {
                for (; u16(o); o += 2) s += (char16_t)u16(o);
            } else if (o < d.size()) {
                s = utf8to16(&d[o], strnlen((const char*)&d[o], d.size() - o));
            }
            out[name + ":" + std::to_string(hash)] = s;
        }
    }
    return true;
}

static bool addTemplate(const u16string& en, const u16string& fa) {
    u16string marked = en;
    const char16_t* from[2] = { u"~1~", u"~a~" };
    for (int i = 0; i < 2; i++) {
        size_t p;
        while ((p = marked.find(from[i])) != u16string::npos)
            marked.replace(p, 3, u16string(1, (char16_t)(1 + i)));
    }
    u16string src = stripTokens(marked);
    Template t;
    t.fa = fa;
    u16string cur;
    size_t literal = 0;
    for (char16_t c : src) {
        if (c == 1 || c == 2) { t.lit.push_back(cur); t.kind.push_back((char)c); literal += cur.size(); cur.clear(); }
        else cur += c;
    }
    if (t.kind.empty()) return false;
    t.lit.push_back(cur);
    if (literal + cur.size() >= 3) templates.push_back(t);
    return true;
}

static bool matchAt(const Template& t, size_t i, const u16string& s, size_t pos, std::vector<u16string>& got) {
    if (i == t.kind.size()) return pos == s.size();
    const u16string& next = t.lit[i + 1];
    for (size_t end = pos + 1; end <= s.size(); end++) {
        if (t.kind[i] == 1) {
            char16_t c = s[end - 1];
            if (!((c >= '0' && c <= '9') || (c == '-' && end - 1 == pos))) break;
        }
        if (s.compare(end, next.size(), next) != 0) continue;
        got.push_back(s.substr(pos, end - pos));
        if (matchAt(t, i + 1, s, end + next.size(), got)) return true;
        got.pop_back();
    }
    return false;
}

static u16string matchTemplate(const u16string& src) {
    std::vector<u16string> got;
    for (const Template& t : templates) {
        got.clear();
        if (src.compare(0, t.lit[0].size(), t.lit[0]) != 0) continue;
        const u16string& tail = t.lit.back();
        if (src.size() < tail.size() || src.compare(src.size() - tail.size(), tail.size(), tail) != 0) continue;
        if (!matchAt(t, 0, src, t.lit[0].size(), got)) continue;
        u16string fa = t.fa;
        size_t p = 0, n = 0;
        while (p + 2 < fa.size() && n < got.size()) {
            if (fa[p] == '~' && (fa[p + 1] == '1' || fa[p + 1] == 'a') && fa[p + 2] == '~') {
                fa.replace(p, 3, got[n]);
                p += got[n++].size();
            } else p++;
        }
        return fa;
    }
    return u16string();
}

static void loadTexts() {
    Gxt en, fa;
    if (readGxt(dataDir + "english.gxt", en) && readGxt(dataDir + "persian.gxt", fa)) {
        for (auto& kv : en) {
            auto it = fa.find(kv.first);
            if (it == fa.end() || it->second.empty() || it->second == kv.second) continue;
            if (!addTemplate(kv.second, it->second)) {
                u16string src = stripTokens(kv.second);
                if (!src.empty()) TR[src] = it->second;
            }
        }
    } else logger->Error("cannot read english.gxt / persian.gxt in %s", dataDir.c_str());

    std::vector<uint8_t> d;
    if (readFile(dataDir + "persian.txt", d)) {
        u16string text = utf8to16(d.data(), d.size());
        size_t pos = 0;
        while (pos < text.size()) {
            size_t end = text.find(u'\n', pos);
            if (end == u16string::npos) end = text.size();
            u16string line = text.substr(pos, end - pos);
            pos = end + 1;
            if (!line.empty() && line[0] == 0xfeff) line.erase(0, 1);
            while (!line.empty() && isSpace(line.back())) line.pop_back();
            size_t cut = line.find(u'|');
            if (cut == u16string::npos || cut < 1 || line[0] == '#') continue;
            u16string src = stripTokens(line.substr(0, cut)), val = line.substr(cut + 1);
            if (!src.empty() && !val.empty()) TR[src] = val;
        }
    }
    logger->Info("texts: %d, templates: %d", (int)TR.size(), (int)templates.size());
}

struct Hit { bool ok; u16string fa; };
static std::unordered_map<u16string, Hit> lookupCache;

static const Hit* lookup(const char16_t* raw) {
    if (!raw || !*raw) return nullptr;
    u16string key(raw);
    auto it = lookupCache.find(key);
    if (it == lookupCache.end()) {
        u16string src = stripTokens(key);
        auto f = TR.find(src);
        Hit h;
        h.fa = f != TR.end() ? f->second : matchTemplate(src);
        h.ok = !h.fa.empty();
        if (lookupCache.size() > 500) lookupCache.clear();
        it = lookupCache.emplace(key, h).first;
    }
    return it->second.ok ? &it->second : nullptr;
}

// ---------- تگ‌ها ----------
struct Span { int start, end; RGB color; };
struct Widget { int start, end; u16string tag; };
struct Parsed { u16string text; std::vector<Span> spans; std::vector<Widget> widgets; };

static bool tagColor(char16_t c, RGB& out) {
    switch (c) {
        case 'r': out = {180, 25, 29}; return true;
        case 'g': out = {54, 104, 44}; return true;
        case 'b': out = {50, 60, 127}; return true;
        case 'y': out = {226, 192, 99}; return true;
        case 'p': out = {168, 110, 252}; return true;
        case 'w': out = {225, 225, 225}; return true;
        case 'l': out = {0, 0, 0}; return true;
    }
    return false;
}

static Parsed parseTags(const u16string& s, RGB base, int iconSpaces) {
    Parsed out;
    RGB cur = base;
    auto add = [&](const u16string& t) {
        if (t.empty()) return;
        out.spans.push_back({(int)out.text.size(), (int)(out.text.size() + t.size()), cur});
        out.text += t;
    };
    size_t i = 0, last = 0;
    while (i < s.size()) {
        if (s[i] != '~') { i++; continue; }
        size_t e = s.find(u'~', i + 1);
        if (e == u16string::npos) break;
        add(s.substr(last, i - last));
        u16string name = s.substr(i + 1, e - i - 1);
        size_t next = e + 1;
        bool mWidget = (name == u"m" || name == u"M") && s.compare(next, 8, u"~widget_") == 0;
        if (mWidget || name.compare(0, 7, u"widget_") == 0) {
            size_t end = next;
            if (mWidget) {
                size_t we = s.find(u'~', next + 1);
                end = we == u16string::npos ? s.size() : we + 1;
            }
            if (s.compare(end, 3, u"~m~") == 0) end += 3;
            int start = (int)out.text.size();
            add(u16string(iconSpaces, (char16_t)0xa0));
            out.widgets.push_back({start, (int)out.text.size(), s.substr(i, end - i)});
            next = end;
        } else if (name.size() == 1) {
            char16_t c = name[0] | 0x20;
            if (c == 'n') add(u"\n");
            else if (c == 's') cur = base;
            else if (c == 'h') cur = {(uint8_t)std::min(255, cur.r * 3 / 2), (uint8_t)std::min(255, cur.g * 3 / 2), (uint8_t)std::min(255, cur.b * 3 / 2)};
            else tagColor(c, cur);
        }
        i = last = next;
    }
    add(s.substr(last));
    return out;
}

// ---------- رسم متن با اندروید ----------
static jint argb(RGB c) { return (jint)(0xff000000u | (c.r << 16) | (c.g << 8) | c.b); }

struct Icon { float x, y; u16string tag; };
struct Entry { void* sprite; void* texture; int w, h; float textW, textH; std::vector<Icon> icons; uint32_t used; bool wrapped; };

static jobject typeface;
static bool failed;

static bool jfail(JNIEnv* env) {
    if (!env->ExceptionCheck()) return false;
    env->ExceptionDescribe();
    env->ExceptionClear();
    return true;
}

static jstring jstr(JNIEnv* env, const u16string& s) {
    return env->NewString((const jchar*)s.data(), (jsize)s.size());
}

static bool loadTypeface(JNIEnv* env) {
    if (typeface) return true;
    jclass tf = env->FindClass("android/graphics/Typeface");
    jobject t = nullptr;
    string path = dataDir + "fa.ttf";
    if (access(path.c_str(), R_OK) == 0) {
        jmethodID m = env->GetStaticMethodID(tf, "createFromFile", "(Ljava/lang/String;)Landroid/graphics/Typeface;");
        t = env->CallStaticObjectMethod(tf, m, env->NewStringUTF(path.c_str()));
        jfail(env);
    }
    if (!t) {
        logger->Info("fa.ttf not found, using default font");
        t = env->GetStaticObjectField(tf, env->GetStaticFieldID(tf, "DEFAULT_BOLD", "Landroid/graphics/Typeface;"));
    }
    if (t) typeface = env->NewGlobalRef(t);
    return typeface != nullptr;
}

static int pow2(float n) { int p = 16; while (p < n) p *= 2; return p; }

#define CLS(v, n) jclass v = env->FindClass(n); if (!v || jfail(env)) return false
#define MID(v, c, n, s) jmethodID v = env->GetMethodID(c, n, s); if (!v || jfail(env)) return false
#define SMID(v, c, n, s) jmethodID v = env->GetStaticMethodID(c, n, s); if (!v || jfail(env)) return false
#define CHECK() if (jfail(env)) return false

static bool render(JNIEnv* env, const u16string& fa, int size, RGB base, int align, int maxW, Entry& out) {
    if (!loadTypeface(env)) return false;
    CLS(cPaint, "android/text/TextPaint");
    CLS(cLayout, "android/text/Layout");
    CLS(cBuilder, "android/text/StaticLayout$Builder");
    CLS(cAlign, "android/text/Layout$Alignment");
    CLS(cDirs, "android/text/TextDirectionHeuristics");
    CLS(cSsb, "android/text/SpannableStringBuilder");
    CLS(cSpan, "android/text/style/ForegroundColorSpan");
    CLS(cBitmap, "android/graphics/Bitmap");
    CLS(cConfig, "android/graphics/Bitmap$Config");
    CLS(cCanvas, "android/graphics/Canvas");

    MID(paintNew, cPaint, "<init>", "(I)V");
    MID(setSize, cPaint, "setTextSize", "(F)V");
    MID(setFace, cPaint, "setTypeface", "(Landroid/graphics/Typeface;)Landroid/graphics/Typeface;");
    MID(setCol, cPaint, "setColor", "(I)V");
    MID(measure, cPaint, "measureText", "(Ljava/lang/String;)F");
    jobject paint = env->NewObject(cPaint, paintNew, 1);
    CHECK();
    env->CallVoidMethod(paint, setSize, (jfloat)size);
    env->CallObjectMethod(paint, setFace, typeface);
    env->CallVoidMethod(paint, setCol, argb(base));
    CHECK();

    // جای آیکون دکمه
    float iconW = size * 1.4f;
    size_t w0 = fa.find(u"~widget_");
    if (w0 != u16string::npos) {
        size_t w1 = fa.find(u'~', w0 + 1);
        if (w1 != u16string::npos) {
            u16string tag = fa.substr(w0, w1 - w0 + 1);
            float w = GetStringWidth(&tag[0], 1, 0);
            if (w > size * 0.5f && w < size * 4) iconW = w;
        }
    }
    iconW *= ICON_SCALE;
    float spaceW = env->CallFloatMethod(paint, measure, jstr(env, u"\u00a0"));
    CHECK();
    Parsed parsed = parseTags(fa, base, std::max(1, (int)ceilf(iconW / std::max(1.0f, spaceW))));

    MID(ssbNew, cSsb, "<init>", "()V");
    MID(append, cSsb, "append", "(Ljava/lang/CharSequence;)Landroid/text/SpannableStringBuilder;");
    MID(setSpan, cSsb, "setSpan", "(Ljava/lang/Object;III)V");
    MID(spanNew, cSpan, "<init>", "(I)V");
    jobject text = env->NewObject(cSsb, ssbNew);
    env->CallObjectMethod(text, append, jstr(env, parsed.text));
    CHECK();
    for (const Span& s : parsed.spans) {
        jobject span = env->NewObject(cSpan, spanNew, argb(s.color));
        env->CallVoidMethod(text, setSpan, span, s.start, s.end, 33);
        env->DeleteLocalRef(span);
        CHECK();
    }

    SMID(desired, cLayout, "getDesiredWidth", "(Ljava/lang/CharSequence;Landroid/text/TextPaint;)F");
    float dw = env->CallStaticFloatMethod(cLayout, desired, text, paint);
    CHECK();
    int layoutW = std::min((int)ceilf(dw) + 2, maxW);

    SMID(obtain, cBuilder, "obtain", "(Ljava/lang/CharSequence;IILandroid/text/TextPaint;I)Landroid/text/StaticLayout$Builder;");
    MID(setAlign, cBuilder, "setAlignment", "(Landroid/text/Layout$Alignment;)Landroid/text/StaticLayout$Builder;");
    MID(setDir, cBuilder, "setTextDirection", "(Landroid/text/TextDirectionHeuristic;)Landroid/text/StaticLayout$Builder;");
    MID(build, cBuilder, "build", "()Landroid/text/StaticLayout;");
    jobject builder = env->CallStaticObjectMethod(cBuilder, obtain, text, 0, (jint)parsed.text.size(), paint, layoutW);
    CHECK();
    jobject al = env->GetStaticObjectField(cAlign, env->GetStaticFieldID(cAlign,
        align == 0 ? "ALIGN_CENTER" : "ALIGN_NORMAL", "Landroid/text/Layout$Alignment;"));
    jobject rtl = env->GetStaticObjectField(cDirs, env->GetStaticFieldID(cDirs, "RTL", "Landroid/text/TextDirectionHeuristic;"));
    env->CallObjectMethod(builder, setAlign, al);
    env->CallObjectMethod(builder, setDir, rtl);
    jobject layout = env->CallObjectMethod(builder, build);
    CHECK();

    MID(lineCount, cLayout, "getLineCount", "()I");
    MID(lineBottom, cLayout, "getLineBottom", "(I)I");
    MID(lineTop, cLayout, "getLineTop", "(I)I");
    MID(lineFor, cLayout, "getLineForOffset", "(I)I");
    MID(horiz, cLayout, "getPrimaryHorizontal", "(I)F");
    MID(drawL, cLayout, "draw", "(Landroid/graphics/Canvas;)V");

    const int pad = 4;
    int textH = env->CallIntMethod(layout, lineBottom, env->CallIntMethod(layout, lineCount) - 1);
    CHECK();
    int w = pow2(layoutW + pad * 2), h = pow2(textH + pad * 2);

    jobject config = env->GetStaticObjectField(cConfig, env->GetStaticFieldID(cConfig, "ARGB_8888", "Landroid/graphics/Bitmap$Config;"));
    SMID(createBmp, cBitmap, "createBitmap", "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;");
    MID(recycle, cBitmap, "recycle", "()V");
    jobject bmp = env->CallStaticObjectMethod(cBitmap, createBmp, w, h, config);
    CHECK();
    MID(canvasNew, cCanvas, "<init>", "(Landroid/graphics/Bitmap;)V");
    MID(translate, cCanvas, "translate", "(FF)V");
    jobject canvas = env->NewObject(cCanvas, canvasNew, bmp);
    env->CallVoidMethod(canvas, translate, (jfloat)pad, (jfloat)pad);
    env->CallVoidMethod(layout, drawL, canvas);
    CHECK();

    for (const Widget& g : parsed.widgets) {
        int line = env->CallIntMethod(layout, lineFor, g.start);
        float a = env->CallFloatMethod(layout, horiz, g.start);
        float b = env->CallFloatMethod(layout, horiz, g.end);
        float top = (float)env->CallIntMethod(layout, lineTop, line);
        CHECK();
        out.icons.push_back({std::min(a, b), top, g.tag});
    }

    void* raster = RasterCreate(w, h, 32, 0x504);
    if (!raster) return false;
    uint8_t* dst = RasterLock(raster, 0, 5);
    void* pixels = nullptr;
    if (dst && AndroidBitmap_lockPixels(env, bmp, &pixels) == 0) {
        size_t row = (size_t)w * 4;
        for (int i = 0; i < h; i++) // رستر نسبت به بیت‌مپ سر و ته‌ست
            memcpy(dst + (h - 1 - i) * row, (uint8_t*)pixels + i * row, row);
        AndroidBitmap_unlockPixels(env, bmp);
    }
    RasterUnlock(raster);
    env->CallVoidMethod(bmp, recycle);
    CHECK();

    out.texture = TextureCreate(raster);
    if (!out.texture) return false;
    out.sprite = out.texture;
    out.w = w; out.h = h;
    out.textW = (float)layoutW; out.textH = (float)textH;
    out.wrapped = (int)ceilf(dw) + 2 > maxW;
    return true;
}

static std::unordered_map<u16string, Entry> cache;

struct Prepared { Entry* e; int size, align, scW, scH; uint32_t tint; };

// تگ رنگ داره؟ اگه نه، متن سفید ساخته میشه و موقع کشیدن رنگ می‌خوره
static bool hasColorTag(const u16string& s) {
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != '~') continue;
        size_t e = s.find(u'~', i + 1);
        if (e == u16string::npos) break;
        if (e - i == 2 && (s[i + 1] | 0x20) != 'n') return true;
        i = e;
    }
    return false;
}

static u16string cacheKey(int size, uint32_t rgb, int align, int maxW, const u16string& text) {
    char head[64];
    snprintf(head, sizeof(head), "%d,%06x,%d,%d|", size, rgb, align, maxW);
    u16string key;
    for (const char* c = head; *c; c++) key += (char16_t)*c;
    return key + text;
}

// فقط قدیمی‌ترین‌ها پاک میشن، نه کل کش
static void trimCache() {
    if (cache.size() < 384) return;
    std::vector<uint32_t> ages;
    for (auto& kv : cache) ages.push_back(kv.second.used);
    std::nth_element(ages.begin(), ages.begin() + 32, ages.end());
    uint32_t limit = ages[32];
    for (auto it = cache.begin(); it != cache.end();) {
        if (it->second.used < limit) { TextureDestroy(it->second.texture); it = cache.erase(it); }
        else ++it;
    }
}

static bool prepare(float x, const Hit& hit, Prepared& p) {
    p.size = std::max(16, (int)lroundf(GetHeight(false)));
    p.scW = rsGlobal ? *(int*)(rsGlobal + sizeof(void*)) : 0;
    p.scH = rsGlobal ? *(int*)(rsGlobal + sizeof(void*) + 4) : 0;
    p.align = orient;

    int maxW = 1600;
    if (p.scW > 0) {
        float w = orient == 0 ? centreSize : wrapX - x;
        if (!(w > p.size * 6 && w <= p.scW)) w = orient == 0 ? p.scW * 0.8f : orient == 2 ? x : p.scW - x;
        maxW = (int)lroundf(std::max(p.size * 6.0f, std::min(w, (float)(p.scW - p.size))));
    }
    bool colored = hasColorTag(hit.fa);
    uint32_t rgb = colored ? color & 0xffffff : 0xffffff;
    p.tint = colored ? 0xffffff : color & 0xffffff;
    RGB base = {(uint8_t)rgb, (uint8_t)(rgb >> 8), (uint8_t)(rgb >> 16)};

    static uint32_t tick = 0;
    // متنی که تو یه خط جا شده، با هر عرضی که توش جا بشه همونه
    u16string shortKey = cacheKey(p.size, rgb, p.align, 0, hit.fa);
    auto it = cache.find(shortKey);
    if (it == cache.end() || it->second.textW > maxW) {
        u16string key = cacheKey(p.size, rgb, p.align, maxW, hit.fa);
        it = cache.find(key);
        if (it == cache.end()) {
            trimCache();
            JNIEnv* env = aml->GetJNIEnvironment();
            if (!env || env->PushLocalFrame(64) != 0) return false;
            Entry e{};
            bool ok = render(env, hit.fa, p.size, base, p.align, maxW, e);
            env->PopLocalFrame(nullptr);
            if (!ok) { failed = true; logger->Error("render failed, Persian text disabled"); return false; }
            it = cache.emplace(e.wrapped ? key : shortKey, e).first;
        }
    }
    it->second.used = ++tick;
    p.e = &it->second;
    return true;
}

static void place(float x, float y, const Prepared& p, float& left, float& top) {
    left = x;
    if (p.align == 0) left = x - p.e->textW / 2;
    else if (p.align == 2) left = x - p.e->textW;
    top = y;
    if (p.scW > 0) {
        float m = roundf(p.size * 0.2f);
        left = std::max(m, std::min(left, p.scW - p.e->textW - m));
        top = std::min(y, p.scH - p.e->textH - m);
    }
}

static void draw(Entry& e, float left, float top, uint32_t packed) {
    CRect r = {{left, top, left + e.w, top + e.h}};
    void* sprite = e.sprite; // CSprite2d = یه اشاره‌گر تکسچر
    SpriteDraw(&sprite, &r, &packed);
}

static const float OUTLINE = 0.055f;  // ضخامت حاشیه مشکی (نسبت به اندازه فونت)، 0 = بدون حاشیه

// متن با حاشیه مشکی مثل خود بازی، تا رنگ‌ها پررنگ دیده بشن
static void drawText(Entry& e, float left, float top, int size, uint32_t alpha, uint32_t tint) {
    float r = OUTLINE > 0 ? std::max(2.0f, roundf(size * OUTLINE)) : 0;
    if (r > 0) {
        float d = r * 0.71f;
        const float off[8][2] = {{-r, 0}, {r, 0}, {0, -r}, {0, r}, {-d, -d}, {d, -d}, {-d, d}, {d, d}};
        for (auto& o : off) draw(e, left + o[0], top + o[1], alpha);
    }
    draw(e, left, top, alpha | tint);
    draw(e, left, top, alpha | tint); // دوبار، تا لبه حروف کم‌رنگ نشه
}

// ---------- لوگوی مترجم تو منو ----------
// همه اندازه‌ها نسبت به ارتفاع صفحه
static const float LOGO_LEFT   = 0.154f;  // فاصله لوگو از چپ
static const float LOGO_BOTTOM = 0.086f;  // فاصله لوگو از پایین
static const float LOGO_HEIGHT = 0.255f;  // ارتفاع لوگو
static const float CREDIT_SIZE = 0.050f;  // اندازه نوشته بالای لوگو
static const float CREDIT_SHIFT = -0.080f; // جابه‌جایی افقی نوشته (منفی = چپ، مثبت = راست)
static const float CREDIT_GAP  = 0.008f;  // فاصله نوشته تا لوگو
static const RGB CREDIT_COLOR = {255, 165, 0};  // رنگ نوشته (قرمز، سبز، آبی)
static const char16_t* CREDIT_TEXT = u"ترجمه شده توسط";

struct Logo { void* texture; int w, h, texW, texH; };
static Logo logo;
static Entry credit;
static int creditScH;
static bool logoFailed;

static bool loadLogo(JNIEnv* env) {
    CLS(cFactory, "android/graphics/BitmapFactory");
    CLS(cOpts, "android/graphics/BitmapFactory$Options");
    CLS(cBitmap, "android/graphics/Bitmap");
    CLS(cConfig, "android/graphics/Bitmap$Config");
    MID(optsNew, cOpts, "<init>", "()V");
    jobject opts = env->NewObject(cOpts, optsNew);
    CHECK();
    env->SetBooleanField(opts, env->GetFieldID(cOpts, "inPremultiplied", "Z"), JNI_FALSE);
    env->SetObjectField(opts, env->GetFieldID(cOpts, "inPreferredConfig", "Landroid/graphics/Bitmap$Config;"),
        env->GetStaticObjectField(cConfig, env->GetStaticFieldID(cConfig, "ARGB_8888", "Landroid/graphics/Bitmap$Config;")));
    CHECK();
    SMID(decode, cFactory, "decodeByteArray", "([BIILandroid/graphics/BitmapFactory$Options;)Landroid/graphics/Bitmap;");
    // لوگو داخل خود so. هست (به‌هم‌ریخته، که راحت پیدا و عوض نشه)
    std::vector<uint8_t> png(sizeof(LOGO_DATA));
    for (size_t i = 0; i < png.size(); i++) png[i] = LOGO_DATA[i] ^ (uint8_t)(i * 31 + 0x5a);
    jbyteArray bytes = env->NewByteArray((jsize)png.size());
    CHECK();
    env->SetByteArrayRegion(bytes, 0, (jsize)png.size(), (const jbyte*)png.data());
    jobject bmp = env->CallStaticObjectMethod(cFactory, decode, bytes, 0, (jint)png.size(), opts);
    CHECK();
    if (!bmp) return false;

    AndroidBitmapInfo info;
    if (AndroidBitmap_getInfo(env, bmp, &info) != 0 || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888) return false;
    if (info.width == 0 || info.height == 0 || info.width > 2048 || info.height > 2048) {
        logger->Error("logo must be at most 2048x2048");
        return false;
    }
    int tw = pow2((float)info.width), th = pow2((float)info.height);
    void* raster = RasterCreate(tw, th, 32, 0x504);
    if (!raster) return false;
    uint8_t* dst = RasterLock(raster, 0, 5);
    void* pixels = nullptr;
    int cw = 0, ch = 0;
    bool copied = dst && AndroidBitmap_lockPixels(env, bmp, &pixels) == 0;
    if (copied) {
        memset(dst, 0, (size_t)tw * th * 4);
        uint32_t x0 = info.width, y0 = info.height, x1 = 0, y1 = 0;
        for (uint32_t i = 0; i < info.height; i++) {
            const uint8_t* row = (const uint8_t*)pixels + (size_t)i * info.stride;
            for (uint32_t j = 0; j < info.width; j++) {
                if (row[j * 4 + 3] <= 16) continue;
                x0 = std::min(x0, j); x1 = std::max(x1, j + 1);
                y0 = std::min(y0, i); y1 = std::max(y1, i + 1);
            }
        }
        if (x1 <= x0 || y1 <= y0) { x0 = y0 = 0; x1 = info.width; y1 = info.height; }
        cw = (int)(x1 - x0); ch = (int)(y1 - y0);
        for (int i = 0; i < ch; i++)
            memcpy(dst + (size_t)(th - 1 - i) * tw * 4,
                   (uint8_t*)pixels + (size_t)(y0 + i) * info.stride + x0 * 4, (size_t)cw * 4);
        AndroidBitmap_unlockPixels(env, bmp);
    }
    RasterUnlock(raster);
    MID(recycle, cBitmap, "recycle", "()V");
    env->CallVoidMethod(bmp, recycle);
    CHECK();
    if (!copied) return false;
    logo = {TextureCreate(raster), cw, ch, tw, th};
    return logo.texture != nullptr;
}

// نوشته پایین منوی اصلی (کاشی انتخاب‌شده)
static bool isMenuLabel(float y, const char16_t* raw, const Hit* hit, int scH) {
    if (scH <= 0 || y < scH * 0.75f) return false;
    if (hit && hit->fa.find(u"ادامه") == 0 && hit->fa.size() <= 8) return true;
    u16string src = stripTokens(raw);
    for (char16_t& c : src) if (c >= 'A' && c <= 'Z') c += 32;
    static const char16_t* labels[] = { u"resume", u"continue", u"start game", u"new game", u"load game",
                                        u"settings", u"options", u"stats", u"social club", u"info" };
    for (const char16_t* l : labels) if (src == l) return true;
    return false;
}

static void drawLogo(int scH) {
    if (logoFailed) return;
    if (!logo.texture || creditScH != scH) {
        JNIEnv* env = aml->GetJNIEnvironment();
        if (!env || env->PushLocalFrame(64) != 0) return;
        bool ok = logo.texture || loadLogo(env);
        if (ok) {
            if (credit.texture) TextureDestroy(credit.texture);
            credit = Entry{};
            ok = render(env, CREDIT_TEXT, std::max(16, (int)lroundf(scH * CREDIT_SIZE)), CREDIT_COLOR, 0, 1600, credit);
        }
        jfail(env);
        env->PopLocalFrame(nullptr);
        if (!ok) { logoFailed = true; logger->Error("logo disabled"); return; }
        creditScH = scH;
    }

    uint32_t alpha = color & 0xff000000;
    float k = scH * LOGO_HEIGHT / logo.h;
    float left = scH * LOGO_LEFT;
    float top = scH * (1.0f - LOGO_BOTTOM - LOGO_HEIGHT);
    CRect r = {{left, top, left + logo.texW * k, top + logo.texH * k}};
    uint32_t white = alpha | 0x00ffffff;
    void* sprite = logo.texture;
    SpriteDraw(&sprite, &r, &white);

    float cl = left + (logo.w * k - credit.textW) / 2 + scH * CREDIT_SHIFT;
    float ct = top - credit.textH - scH * CREDIT_GAP;
    draw(credit, cl - 4 + 2, ct - 4 + 2, alpha);   // سایه
    draw(credit, cl - 4, ct - 4, white);
}

// رتبه مسابقه (1ST, 2ND, ...) که بالای زمان رکورد نوشته میشه
static const float RANK_LIFT = 0.35f;  // چقدر بالا بره (نسبت به اندازه فونت)
static bool isRank(const char16_t* raw) {
    u16string src = stripTokens(raw);
    size_t n = 0;
    while (n < src.size() && src[n] >= '0' && src[n] <= '9') n++;
    if (n == 0 || n > 2) return false;
    u16string end = src.substr(n);
    return end == u"ST" || end == u"ND" || end == u"RD" || end == u"TH";
}

// اسم مهارت (چربی، عضله، ...) تو کادر بالا سمت چپ که زیرش نوار داره
static const float STAT_LIFT = 0.5f;  // چقدر بالا بره (نسبت به اندازه فونت)
static bool isStatLabel(float x, float y, const Prepared& p) {
    return p.align == 1 && x < p.scW * 0.25f && y < p.scH * 0.15f     // جای کادر راهنما
        && p.e->textW < p.size * 7 && p.e->textH < p.size * 2;         // فقط اسم کوتاه، نه جمله
}

// ---------- هوک‌ها ----------
static void HookPrintString(float x, float y, char16_t* s) {
    const Hit* hit = failed ? nullptr : lookup(s);
    int scH = rsGlobal ? *(int*)(rsGlobal + sizeof(void*) + 4) : 0;
    if (s && *s) {
        if (isMenuLabel(y, s, hit, scH)) {
            bool inGame = FindPlayerPed && FindPlayerPed(-1) != nullptr;
            if (!inGame) drawLogo(scH);
        }
    }
    Prepared p;
    if (!hit || !prepare(x, *hit, p)) { PrintString(x, y, s); return; }
    float left, top;
    place(x, y, p, left, top);
    if (p.align == 2 && isRank(s)) top -= roundf(p.size * RANK_LIFT); // تا به زمان زیرش نچسبه
    if (isStatLabel(x, y, p)) top -= roundf(p.size * STAT_LIFT); // تا نوار روش نیفته
    Entry& e = *p.e;
    uint32_t alpha = color & 0xff000000;
    if (p.align == 0 && p.scH > 0 && top > p.scH * 0.6f) {
        CRect box = {{left - p.size * 0.4f, top - p.size * 0.1f,
                      left + e.textW + p.size * 0.4f, top + e.textH + p.size * 0.1f}};
        uint32_t black = BOX_ALPHA << 24;
        DrawRect(&box, &black);
    }
    drawText(e, left - 4, top - 4, p.size, alpha, p.tint);

    if (!e.icons.empty()) { // آیکون‌ها رو خود بازی می‌کشه
        float saved = fontScale;
        int align = p.align;
        std::vector<Icon> icons = e.icons;
        SetOrientation(1);
        if (saved > 0) SetScale(saved * ICON_SCALE);
        float lift = saved > 0 ? p.size * (ICON_SCALE - 1) / 2 : 0;
        for (Icon& g : icons) PrintString(left + g.x, top + g.y - lift, &g.tag[0]);
        if (saved > 0) SetScale(saved);
        SetOrientation((uint8_t)align);
    }
}

static void HookGetTextRect(CRect* out, float x, float y, char16_t* s) {
    GetTextRect(out, x, y, s);
    const Hit* hit = failed ? nullptr : lookup(s);
    Prepared p;
    if (!hit || !prepare(x, *hit, p)) return;
    float left, top;
    place(x, y, p, left, top);
    float* v = out->v;
    int lo = v[1] <= v[3] ? 1 : 3, hi = lo == 1 ? 3 : 1;
    float pad = std::max(4.0f, std::min(y - std::min(v[1], v[3]), p.size * 0.6f));
    v[lo] = top - pad;
    v[hi] = top + p.e->textH + pad;
    v[0] = std::min(v[0], left - pad);
    v[2] = std::max(v[2], left + p.e->textW + pad);
}

static int HookGetNumberLines(float x, float y, char16_t* s) {
    const Hit* hit = failed ? nullptr : lookup(s);
    Prepared p;
    if (!hit || !prepare(x, *hit, p)) return GetNumberLines(x, y, s);
    return std::max(1, (int)ceilf(p.e->textH / p.size - 0.3f));
}

// CRGBA ممکنه به صورت اشاره‌گر یا مقدار بیاد؛ یه بار تشخیص میدیم
static void HookSetColor(uintptr_t v) {
    static int isPointer = -1;
    if (isPointer < 0) {
        uintptr_t size = (uintptr_t)sysconf(_SC_PAGESIZE);
        uintptr_t page = v & ~(size - 1);
        unsigned char vec;
        isPointer = page != 0 && mincore((void*)page, size, &vec) == 0;
    }
    color = isPointer ? *(uint32_t*)v : (uint32_t)v;
    SetColor(v);
}
static void HookSetOrientation(uint8_t o) { orient = o; SetOrientation(o); }
static void HookSetWrapx(float v) { wrapX = v; SetWrapx(v); }
static void HookSetCentreSize(float v) { centreSize = v; SetCentreSize(v); }
static void HookSetScale(float v) { fontScale = v; SetScale(v); }

// ---------- لاگ موقت برای کادر مهارت ----------
static void (*AddHelp)(uint8_t*, uint16_t*, bool, uint16_t, float, float, uint32_t);
static void HookAddHelp(uint8_t* w, uint16_t* s, bool q, uint16_t stat, float a, float b, uint32_t c) {
    AddHelp(w, s, q, stat, a, b, c);
    int used = 0;
    for (int i = 0; i < 10; i++) used += *(const uint16_t*)(w + 0xb8 + i * 0x334) != 0;
    logger->Info("HELP add stat=%u used=%d state=%d", stat, used, *(const int*)(w + 0x9c));
}
static void (*ProcessTop)(uint8_t*);
static void HookProcessTop(uint8_t* w) {
    ProcessTop(w);
    static int last = -1, frames = 0;
    int state = *(const int*)(w + 0x9c);
    if (state != last) { last = state; frames = 0; }
    else if (state == 0 || ++frames % 120) return;
    logger->Info("HELP state=%d alpha=%.2f timer=%.2f duration=%.2f lines=%.2f box=%.2f", state,
        *(const float*)(w + 0x90), *(const float*)(w + 0x98), *(const float*)(w + 0x3d8),
        *(const float*)(w + 0xa0), *(const float*)(w + 0xa4));
}

static void* lib;

// تابع‌های کوچیک رو دستکاری نمی‌کنیم؛ فقط آدرسشون تو GOT عوض میشه
static int hookGot(void* target, void* repl, void** orig) {
    *orig = target;
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    char line[512], perm[5];
    int count = 0;
    while (fgets(line, sizeof(line), f)) {
        unsigned long a, b;
        if (!strstr(line, "libGTASA.so") || sscanf(line, "%lx-%lx %4s", &a, &b, perm) != 3) continue;
        if (perm[0] != 'r' || perm[2] == 'x') continue;
        for (uintptr_t* p = (uintptr_t*)a; p < (uintptr_t*)b; p++) {
            if ((*p & ~(uintptr_t)1) != ((uintptr_t)target & ~(uintptr_t)1)) continue;
            size_t size = (size_t)sysconf(_SC_PAGESIZE); // بعضی گوشی‌ها ۱۶ کیلوبایتیه
            void* page = (void*)((uintptr_t)p & ~(uintptr_t)(size - 1));
            if (mprotect(page, size, PROT_READ | PROT_WRITE)) continue;
            *p = (uintptr_t)repl;
            if (perm[1] != 'w') mprotect(page, size, PROT_READ);
            count++;
        }
    }
    fclose(f);
    return count;
}
static bool missing;

template <class T> static void sym(T& out, const char* name) {
    out = reinterpret_cast<T>(aml->GetSym(lib, name));
    if (!out) { logger->Error("symbol not found: %s", name); missing = true; }
}

ON_MOD_LOAD()
{
    logger->SetTag("GTASA Persian");
    lib = aml->GetLibHandle("libGTASA.so");
    if (!lib) { logger->Error("libGTASA.so not found"); return; }

    dataDir = aml->GetAndroidDataPath();
    if (!dataDir.empty() && dataDir.back() != '/') dataDir += '/';
    logger->Info("data folder: %s", dataDir.c_str());

    void *aPrint, *aRect, *aLines, *aColor, *aOrient, *aWrap, *aCentre, *aScale;
    sym(aPrint, "_ZN5CFont11PrintStringEffPt");
    sym(aRect, "_ZN5CFont11GetTextRectEP5CRectffPt");
    sym(aLines, "_ZN5CFont14GetNumberLinesEffPt");
    sym(aColor, "_ZN5CFont8SetColorE5CRGBA");
    sym(aOrient, "_ZN5CFont14SetOrientationEh");
    sym(aWrap, "_ZN5CFont8SetWrapxEf");
    sym(aCentre, "_ZN5CFont13SetCentreSizeEf");
    sym(aScale, "_ZN5CFont8SetScaleEf");
    sym(GetHeight, "_ZN5CFont9GetHeightEb");
    sym(GetStringWidth, "_ZN5CFont14GetStringWidthEPthh");
    sym(SpriteDraw, "_ZN9CSprite2d4DrawERK5CRectRK5CRGBA");
    sym(DrawRect, "_ZN9CSprite2d8DrawRectERK5CRectRK5CRGBA");
    sym(RasterCreate, "_Z14RwRasterCreateiiii");
    sym(RasterLock, "_Z12RwRasterLockP8RwRasterhi");
    sym(RasterUnlock, "_Z14RwRasterUnlockP8RwRaster");
    sym(TextureCreate, "_Z15RwTextureCreateP8RwRaster");
    sym(TextureDestroy, "_Z16RwTextureDestroyP9RwTexture");
    rsGlobal = (uint8_t*)aml->GetSym(lib, "RsGlobal");
    if (missing) return;
    FindPlayerPed = reinterpret_cast<void* (*)(int)>(aml->GetSym(lib, "_Z13FindPlayerPedi"));

    loadTexts();

    if (!hookGot(aColor, (void*)HookSetColor, (void**)&SetColor)) logger->Error("no GOT entry: SetColor");
    if (!hookGot(aOrient, (void*)HookSetOrientation, (void**)&SetOrientation)) logger->Error("no GOT entry: SetOrientation");
    if (!hookGot(aWrap, (void*)HookSetWrapx, (void**)&SetWrapx)) logger->Error("no GOT entry: SetWrapx");
    if (!hookGot(aCentre, (void*)HookSetCentreSize, (void**)&SetCentreSize)) logger->Error("no GOT entry: SetCentreSize");
    if (!hookGot(aScale, (void*)HookSetScale, (void**)&SetScale)) logger->Error("no GOT entry: SetScale");
    aml->Hook(aRect, (void*)HookGetTextRect, (void**)&GetTextRect);
    aml->Hook(aLines, (void*)HookGetNumberLines, (void**)&GetNumberLines);
    aml->Hook(aPrint, (void*)HookPrintString, (void**)&PrintString);
    void* aAdd = (void*)aml->GetSym(lib, "_ZN15CWidgetHelpText17AddMessageToQueueEPtbtffj");
    void* aTop = (void*)aml->GetSym(lib, "_ZN15CWidgetHelpText15ProcessTopStyleEv");
    if (aAdd) aml->Hook(aAdd, (void*)HookAddHelp, (void**)&AddHelp);
    if (aTop) aml->Hook(aTop, (void*)HookProcessTop, (void**)&ProcessTop);
    logger->Info("loaded");
}
