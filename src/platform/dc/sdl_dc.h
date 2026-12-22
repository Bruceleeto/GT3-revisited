#pragma once

// The Dreamcast's SDL layer (sdl_dc.cpp): what the game calls besides SDL's own functions.

#include "base/bytes.h"

#include <SDL3/SDL_render.h>

#include <memory>

// A texture from an image converted offline (formats/dc/dc_images.h): `kind` 0 ARGB4444 (w x h), 1 pvrtex's .dt (VQ,
// the w x h image at the top left of its power-of-two texture). The texture keeps `data` (no copy).
SDL_Texture* dc_texture(unsigned kind, int w, int h, std::shared_ptr<const gt3r::Bytes> data);
