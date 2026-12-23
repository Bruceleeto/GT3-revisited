#include "text/game_font.h"

#include "base/log.h"
#include "platform/dc_mimic.h"
#include "vfs/vfs.h"

#include <atomic>
#include <bit>
#include <algorithm>
#include <mutex>

#ifdef _arch_dreamcast
#include "platform/dc/sdl_dc.h"
#endif

namespace gt3r::text {

namespace {

constexpr int kKanjiPageSize = 512; // cells per page = (512 / cell)^2

std::string_view view(ByteSpan s) { return {reinterpret_cast<const char*>(s.data()), s.size()}; }

LayoutOptions options(const TextStyle& s) {
    LayoutOptions o;
    o.scale_x = s.scale * s.scale_x;
    o.scale_y = s.scale * s.scale_y;
    o.spacing = s.spacing;
    o.line_spacing = s.line_spacing;
    o.align = s.align;
    o.valign = s.valign;
    return o;
}

SDL_Texture* make_texture(SDL_Renderer* r, int w, int h, const u32* rgba) {
    SDL_Texture* t = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!t) {
        LOG_WARN("font texture %dx%d: %s", w, h, SDL_GetError());
        return nullptr;
    }
    if (rgba) SDL_UpdateTexture(t, nullptr, rgba, w * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
    return t;
}

} // namespace

// --- GameFont ----------------------------------------------------------------

// Text is measured and drawn dozens of times a frame: its working memory is kept from one to the next.
namespace {
struct Scratch {
    std::u32string text;
    std::vector<GlyphRef> refs;
    TextLayout lay;
    // The layouts of the last texts, by what they were made of: most of a screen's are the same the next frame.
    struct Kept {
        const LatinFont* font = nullptr;
        unsigned fonts = 0; // g_fonts_loaded when made
        unsigned used = 0; // the later the greater
        bool game = false;
        float at[2] = {};
        LayoutOptions o;
        std::string text;
        TextLayout lay;
    };
    std::vector<Kept> kept; // 64 once there is a text, two places for each
    unsigned uses = 0;
};
std::atomic<unsigned> g_fonts_loaded{1};
constexpr size_t kKeptText = 40; // bytes at most
Scratch& scratch() {
    static thread_local Scratch s;
    return s;
}

bool same(const LayoutOptions& a, const LayoutOptions& b) {
    return a.scale_x == b.scale_x && a.scale_y == b.scale_y && a.spacing == b.spacing && a.line_spacing == b.line_spacing &&
           a.align == b.align && a.valign == b.valign;
}

// The kept layout of a text, or the place for it with `font` null; none for a long one, or one that may need the kanji font.
Scratch::Kept* kept(const LatinFont* font, bool game, std::string_view s, float x, float y, const LayoutOptions& o) {
    if (s.size() > kKeptText) return nullptr;
    u32 h = game ? 0x811C9DC6u : 0x811C9DC5u;
    for (char c : s) {
        if (u8(c) >= 0x80) return nullptr;
        h = (h ^ u8(c)) * 0x01000193u;
    }
    h ^= std::bit_cast<u32>(x) >> 13 ^ std::bit_cast<u32>(y) >> 11 ^ u32(uintptr_t(font) >> 4);
    Scratch& all = scratch();
    if (all.kept.empty()) all.kept.resize(64);
    Scratch::Kept* const two = &all.kept[(h ^ h >> 6 ^ h >> 15) & 62];
    const unsigned fonts = g_fonts_loaded.load(std::memory_order_relaxed);
    for (Scratch::Kept* k = two; k < two + 2; ++k)
        if (k->font == font && k->fonts == fonts && k->game == game && k->at[0] == x && k->at[1] == y && same(k->o, o) && k->text == s)
            return k->used = ++all.uses, k;
    Scratch::Kept& k = two[two[1].used < two[0].used];
    k.used = ++all.uses;
    k.font = nullptr, k.fonts = fonts, k.game = game, k.at[0] = x, k.at[1] = y, k.o = o, k.text = s;
    return &k;
}
} // namespace

const TextLayout& GameFont::laid_out(float x, float y, std::string_view s, bool game, const TextStyle& style) const {
    Scratch::Kept* k = kept(data_, game, s, x, y, options(style));
    if (k && k->font) return k->lay;
    TextLayout& lay = k ? k->lay : scratch().lay;
    if (game) lay_out_game(x, y, ByteSpan(reinterpret_cast<const u8*>(s.data()), s.size()), style, lay);
    else lay_out(x, y, s, style, lay);
    if (k) k->font = data_;
    return lay;
}

void GameFont::lay_out(float x, float y, std::string_view utf8, const TextStyle& style, TextLayout& out) const {
    std::u32string& text = scratch().text;
    std::vector<GlyphRef>& refs = scratch().refs;
    utf8_decode(utf8, text);
    // (the kanji font read only for a text with characters past Latin: a European game may never need its MBs)
    const bool wide = std::any_of(text.begin(), text.end(), [](char32_t c) { return c >= 0x2000; });
    const KanjiFont* k = wide ? owner_->kanji() : nullptr;
    map_unicode(text, *data_, k, owner_->jis(), refs);
    layout_text(refs, *data_, k, x, y, options(style), out);
}

void GameFont::lay_out_game(float x, float y, ByteSpan game_text, const TextStyle& style, TextLayout& out) const {
    std::vector<GlyphRef>& refs = scratch().refs;
    map_game_text(game_text, refs);
    const bool wide = std::any_of(refs.begin(), refs.end(), [](const GlyphRef& g) { return g.kanji; });
    layout_text(refs, *data_, wide ? owner_->kanji() : nullptr, x, y, options(style), out);
}

TextLayout GameFont::layout(float x, float y, std::string_view utf8, const TextStyle& style) const {
    TextLayout lay;
    lay_out(x, y, utf8, style, lay);
    return lay;
}

TextLayout GameFont::layout_game(float x, float y, ByteSpan game_text, const TextStyle& style) const {
    TextLayout lay;
    lay_out_game(x, y, game_text, style, lay);
    return lay;
}

SDL_FPoint GameFont::measure(std::string_view utf8, const TextStyle& style) const {
    const TextLayout& lay = laid_out(0, 0, utf8, false, style);
    return {lay.width, lay.height};
}

SDL_FPoint GameFont::measure_game(ByteSpan game_text, const TextStyle& style) const {
    const TextLayout& lay = laid_out(0, 0, view(game_text), true, style);
    return {lay.width, lay.height};
}

SDL_FRect GameFont::draw(float x, float y, std::string_view utf8, const TextStyle& style) {
    return render(laid_out(x, y, utf8, false, style), style);
}

SDL_FRect GameFont::draw_game(float x, float y, ByteSpan game_text, const TextStyle& style) {
    return render(laid_out(x, y, view(game_text), true, style), style);
}

SDL_FRect GameFont::render(const TextLayout& lay, const TextStyle& style) {
    SDL_Renderer* r = owner_->renderer();
    size_t v = size_t(style.variant) % kFontVariants;
    SDL_Texture* atlas = atlas_[v];
    if (atlas) {
        SDL_SetTextureColorMod(atlas, style.color.r, style.color.g, style.color.b);
        SDL_SetTextureAlphaMod(atlas, style.color.a);
    }
    for (const GlyphQuad& q : lay.quads) {
        SDL_FRect dst{q.x, q.y, q.w, q.h};
        if (q.kanji) {
            SDL_FRect src;
            SDL_Texture* t = owner_->kanji_texture(q.code, style.variant, src);
            if (!t) continue;
            SDL_SetTextureColorMod(t, style.color.r, style.color.g, style.color.b);
            SDL_SetTextureAlphaMod(t, style.color.a);
            SDL_RenderTexture(r, t, &src, &dst);
        } else if (atlas) {
            const float* k = atlas_scale_[v];
            SDL_FRect src{q.sx * k[0], q.sy * k[1], q.sw * k[0], q.sh * k[1]};
            SDL_RenderTexture(r, atlas, &src, &dst);
        }
    }
    return {lay.x, lay.y, lay.width, lay.height};
}

// --- GameFonts ---------------------------------------------------------------

GameFonts::GameFonts() = default;
GameFonts::~GameFonts() { unload(); }

void GameFonts::unload() {
    ++g_fonts_loaded;
#ifndef _arch_dreamcast // (the Dreamcast's are the game's: Data::dc_atlas)
    for (auto& f : fonts_)
        for (SDL_Texture*& t : f->atlas_)
            if (t) SDL_DestroyTexture(t);
#endif
    fonts_.clear();
    data_.reset();
    for (int v = 0; v < kFontVariants; ++v) {
        for (KanjiPage& p : kanji_pages_[v])
            if (p.tex) SDL_DestroyTexture(p.tex);
        kanji_pages_[v].clear();
        kanji_slots_[v].clear();
    }
    renderer_ = nullptr;
}

const KanjiFont* GameFonts::kanji() const {
    if (!data_) return nullptr;
    std::call_once(data_->kanji_once, [d = data_.get()] {
        try {
            // The language's cell font (Korean and Chinese have their own on later discs of this engine), else the
            // kanji font.
            auto f = d->vfs->read(kanji_font_path(Language(d->language)));
            if (!f) f = d->vfs->read("font/system.kf");
            if (f) d->kanji = std::make_unique<KanjiFont>(KanjiFont::parse(*f));
            LOG_INFO("fonts: %zu kanji", d->kanji ? d->kanji->glyph_count() : 0);
        } catch (const std::exception& e) {
            LOG_WARN("fonts: kanji support unavailable: %s", e.what());
        }
    });
    return data_->kanji.get();
}

std::shared_ptr<const GameFonts::Data> GameFonts::shared_data(const Vfs& vfs) {
    static std::mutex lock;
    static std::weak_ptr<const Data> cache;
    std::lock_guard<std::mutex> hold(lock);
    if (std::shared_ptr<const Data> d = cache.lock(); d && d->language == int(vfs.language())) return d;
    auto data = std::make_shared<Data>();
    data->language = int(vfs.language());
    std::vector<FontFile>& files_ = data->files;
    for (const char* path : {"font/system.fnt", "font/menu.fnt"}) {
        auto data = vfs.read(path);
        if (!data) {
            LOG_WARN("fonts: %s missing", path);
            continue;
        }
        try {
            files_.push_back(FontFile::parse(*data));
        } catch (const std::exception& e) {
            LOG_WARN("fonts: %s: %s", path, e.what());
        }
    }
    try {
        if (auto d = vfs.read("font/jis2uni.dat")) data->jis = JisTable::parse(*d);
    } catch (const std::exception& e) {
        LOG_WARN("fonts: %s", e.what());
    }
    data->vfs = &vfs; // (the kanji font when first needed: kanji())
    LOG_INFO("fonts: %zu files, %zu JIS codes", files_.size(), data->jis.size());
    cache = data;
#ifdef _arch_dreamcast
    static std::shared_ptr<const Data> keep; // (its textures stay with it)
    keep = data;
#endif
    return data;
}

bool GameFonts::load(const Vfs& vfs, SDL_Renderer* renderer) {
    unload();
    renderer_ = renderer;
    data_ = shared_data(vfs);
#ifdef _arch_dreamcast
    std::lock_guard<std::mutex> hold(data_->dc_lock);
    size_t index = 0;
#endif
    for (const FontFile& file : data_->files)
        for (const LatinFont& lf : file.fonts) {
            auto f = std::unique_ptr<GameFont>(new GameFont(this, &lf));
#ifdef _arch_dreamcast
            // Both variants (the letters and their outlines) as one 4-bit texture through two palettes, kept in VRAM
            // and not in RAM: their pixels go once it is made.
            static_assert(kFontVariants == 2);
            if (data_->dc_atlas.size() < (index + 1) * kFontVariants) data_->dc_atlas.resize((index + 1) * kFontVariants);
            if (const Tex1::Image &a = lf.atlas[0], &b = lf.atlas[1];
                !data_->dc_atlas[index * 2] && a.width && a.height && a.width == b.width && a.height == b.height &&
                a.rgba.size() == size_t(a.width) * a.height && b.rgba.size() == a.rgba.size()) {
                SDL_Texture *ta = nullptr, *tb = nullptr;
                if (dc_texture_pair(int(a.width), int(a.height), a.rgba.data(), b.rgba.data(), &ta, &tb)) {
                    for (SDL_Texture* t : {ta, tb}) {
                        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
                        SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
                    }
                    data_->dc_atlas[index * 2] = ta, data_->dc_atlas[index * 2 + 1] = tb;
                    std::vector<u32>().swap(const_cast<Tex1::Image&>(a).rgba);
                    std::vector<u32>().swap(const_cast<Tex1::Image&>(b).rgba);
                }
            }
#endif
            for (int v = 0; v < kFontVariants; ++v) {
                const Tex1::Image& img = lf.atlas[v];
                const Tex1::Image& shown = lf.pack_atlas[v].width ? lf.pack_atlas[v] : img;
                if (!img.width || !img.height) continue;
#ifdef _arch_dreamcast
                const size_t k = index * kFontVariants + size_t(v);
                if (data_->dc_atlas.size() <= k) data_->dc_atlas.resize(k + 1);
                SDL_Texture*& t = data_->dc_atlas[k];
                if (!t) {
                    t = make_texture(renderer, int(shown.width), int(shown.height), shown.rgba.data());
                    std::vector<u32>().swap(const_cast<Tex1::Image&>(shown).rgba);
                }
                f->atlas_[v] = t;
#else
                platform::dc_vram_only(true);
                f->atlas_[v] = make_texture(renderer, int(shown.width), int(shown.height), shown.rgba.data());
                platform::dc_vram_only(false);
                if (platform::dc_paths()) std::vector<u32>().swap(const_cast<Tex1::Image&>(shown).rgba); // (as the Dreamcast)
#endif
                f->atlas_scale_[v][0] = float(shown.width) / float(img.width);
                f->atlas_scale_[v][1] = float(shown.height) / float(img.height);
            }
            fonts_.push_back(std::move(f));
#ifdef _arch_dreamcast
            ++index;
#endif
        }
    return loaded();
}

GameFont* GameFonts::get(std::string_view name) {
    for (auto& f : fonts_)
        if (f->name() == name) return f.get();
    return nullptr;
}

GameFont* GameFonts::resolve(std::string_view spec, TextStyle& style) {
    size_t end = spec.find_first_of("#*,");
    GameFont* f = get(spec.substr(0, end));
    if (!f) f = default_font();
    if (!f && !fonts_.empty()) f = fonts_.front().get();
    auto number = [&](size_t& i) {
        int v = 0;
        while (i < spec.size() && spec[i] >= '0' && spec[i] <= '9') v = v * 10 + (spec[i++] - '0');
        return v;
    };
    for (size_t i = end; i < spec.size();) {
        char c = spec[i++];
        if (c == '#' && i < spec.size()) {
            int v = spec[i++] - '0';
            style.variant = FontVariant(v >= 0 && v < kFontVariants ? v : 0);
        } else if (c == '*') {
            int x = number(i), y = x;
            if (i < spec.size() && spec[i] == ',') {
                ++i;
                y = number(i);
            }
            style.scale_x = float(x) * 0.01f;
            style.scale_y = float(y) * 0.01f;
        }
    }
    return f;
}

std::vector<std::string> GameFonts::names() const {
    std::vector<std::string> out;
    for (auto& f : fonts_) out.push_back(f->name());
    return out;
}

SDL_Texture* GameFonts::kanji_texture(u16 jis, FontVariant variant, SDL_FRect& out) {
    const KanjiFont* kanji_ = kanji();
    if (!kanji_ || !renderer_) return nullptr;
    int v = int(variant) % kFontVariants;
    int cw = int(kanji_->cell_width()), ch = int(kanji_->cell_height());
    // One pixel of padding around each cell keeps linear filtering clean.
    int pw = cw + 2, ph = ch + 2;
    int cols = kKanjiPageSize / pw, per_page = cols * (kKanjiPageSize / ph);
    auto it = kanji_slots_[v].find(jis);
    int page, slot;
    if (it != kanji_slots_[v].end()) {
        std::tie(page, slot) = it->second;
    } else {
        std::vector<u32> cell(size_t(cw * ch));
        if (!kanji_->render(jis, variant, cell.data())) return nullptr;
        auto& pages = kanji_pages_[v];
        if (pages.empty() || pages.back().used >= per_page) {
            KanjiPage p;
            std::vector<u32> clear(size_t(kKanjiPageSize * kKanjiPageSize), 0);
            p.tex = make_texture(renderer_, kKanjiPageSize, kKanjiPageSize, clear.data());
            if (!p.tex) return nullptr;
            pages.push_back(p);
        }
        page = int(pages.size()) - 1;
        slot = pages.back().used++;
        SDL_Rect dst{(slot % cols) * pw + 1, (slot / cols) * ph + 1, cw, ch};
        SDL_UpdateTexture(pages.back().tex, &dst, cell.data(), cw * 4);
        kanji_slots_[v][jis] = {page, slot};
    }
    out = {float((slot % cols) * pw + 1), float((slot / cols) * ph + 1), float(cw), float(ch)};
    return kanji_pages_[v][size_t(page)].tex;
}

} // namespace gt3r::text
