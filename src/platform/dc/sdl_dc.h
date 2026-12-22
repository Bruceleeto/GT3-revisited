#pragma once

// The Dreamcast's SDL layer (sdl_dc.cpp): what the game calls besides SDL's own functions.

#include "base/bytes.h"

#include <SDL3/SDL_render.h>

#include <memory>

// A texture from an image converted offline (formats/dc/dc_images.h): `kind` 0 ARGB4444 (w x h), 1 pvrtex's .dt (VQ,
// the w x h image at the top left of its power-of-two texture). The texture keeps `data` (no copy).
SDL_Texture* dc_texture(unsigned kind, int w, int h, std::shared_ptr<const gt3r::Bytes> data);
// A font's two variants as one 4-bit texture in VRAM for good, through two palettes (no copy in RAM); false: make two
// ordinary textures.
bool dc_texture_pair(int w, int h, const void* rgba_a, const void* rgba_b, SDL_Texture** ta, SDL_Texture** tb);
