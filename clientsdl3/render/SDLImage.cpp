/*
 * SDLImage.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "SDLImage.h"
#include "GpuResources.h"
#include "RenderHandler.h"

#include "SDLImageLoader.h"
#include "SDLImageScaler.h"
#include "SDL_Extensions.h"

#include "render/ColorFilter.h"
#include "render/CBitmapHandler.h"
#include "render/CDefFile.h"
#include "CMT.h"
#include "GameEngine.h"
#include "IScreenHandler.h"

#include "lib/AsyncRunner.h"
#include "lib/CConfigHandler.h"
#include "lib/texts/TextOperations.h"

#include <tbb/parallel_for.h>
#include <chrono>

#include <SDL3_image/SDL_image.h>
#include <SDL3/SDL_render.h>
#include <SDL3/SDL_surface.h>
#include <SDL3/SDL_version.h>

class SDLImageLoader;

int IImage::width() const
{
	return dimensions().x;
}

int IImage::height() const
{
	return dimensions().y;
}

SDLImageShared::SDLImageShared(const CDefFile * data, const AnimationPath & filename, size_t frame, size_t group)
	: margins(0, 0),
	fullSize(0, 0),
	sourceName(filename.getOriginalName() + ", group " + std::to_string(group) + ", frame " + std::to_string(frame) + " (" + data->getName(frame, group) + ")")
{
	SDLImageLoader loader(this);
	data->loadFrame(frame, group, loader);

	savePalette();
}

SDLImageShared::SDLImageShared(SDL_Surface * from, bool premultipliedAlpha)
	: margins(0, 0),
	fullSize(0, 0),
	premultipliedAlpha(premultipliedAlpha)
{
	surf = from;
	if (surf == nullptr)
		return;

	savePalette();

	surf->refcount++;
	fullSize.x = surf->w;
	fullSize.y = surf->h;
}

SDLImageShared::SDLImageShared(const ImagePath & filename, bool optimizeImage)
	: margins(0, 0),
	fullSize(0, 0),
	sourceName(filename.getOriginalName())
{
	surf = BitmapHandler::loadBitmap(filename);

	if(surf == nullptr)
	{
		logGlobal->error("Error: failed to load image %s", filename.getOriginalName());
		return;
	}
	else
	{
		savePalette();
		fullSize.x = surf->w;
		fullSize.y = surf->h;

		if(optimizeImage)
			optimizeSurface();
	}
}

SDL_Surface * SDLImageShared::getConvertedSurface(SDL_Palette * palette, uint32_t format) const
{
    using Clock = std::chrono::steady_clock;
    static thread_local auto reportStart = Clock::now();
    static thread_local uint64_t calls = 0;
    static thread_local uint64_t hits = 0;
    static thread_local uint64_t misses = 0;
    static thread_local double conversionTotalMs = 0.0;
    static thread_local double conversionMaxMs = 0.0;
    const auto report = [&]()
    {
        ++calls;
        if ((calls & 127u) != 0)
            return;
        const auto now = Clock::now();
        const double elapsed = std::chrono::duration<double>(now - reportStart).count();
        if (elapsed < 5.0)
            return;
        const double divisor = std::max(1.0, static_cast<double>(misses));
        logGlobal->info("Dual-screen V10 sprite cache (%.1fs): hits=%llu misses=%llu convert_avg=%.2f max=%.2f ms",
            elapsed, static_cast<unsigned long long>(hits), static_cast<unsigned long long>(misses),
            conversionTotalMs / divisor, conversionMaxMs);
        reportStart = now;
        calls = hits = misses = 0;
        conversionTotalMs = conversionMaxMs = 0.0;
    };

    if (!surf)
        return nullptr;

    SDL_Palette * sourcePalette = CSDL_Ext::getPalette(surf);
    SDL_Palette * effectivePalette = sourcePalette ? (palette ? palette : sourcePalette) : nullptr;
    const uint32_t paletteVersion = effectivePalette ? effectivePalette->version : 0;
    const uint32_t sourcePaletteVersion = sourcePalette ? sourcePalette->version : 0;
    const uint64_t stamp = ++convertedSurfaceClock;

    for (auto & entry : convertedSurfaces)
    {
        if (entry.surface && entry.palette == effectivePalette &&
            entry.paletteVersion == paletteVersion &&
            entry.sourcePaletteVersion == sourcePaletteVersion && entry.format == format)
        {
            entry.useStamp = stamp;
            ++hits;
            report();
            return entry.surface;
        }
    }

    ++misses;
    const auto conversionStart = Clock::now();
    SDL_Surface * paletteCopy = SDL_DuplicateSurface(surf);
    if (!paletteCopy)
    {
        report();
        return nullptr;
    }
    if (effectivePalette && !SDL_SetSurfacePalette(paletteCopy, effectivePalette))
    {
        SDL_DestroySurface(paletteCopy);
        const double failedMs = std::chrono::duration<double, std::milli>(Clock::now() - conversionStart).count();
        conversionTotalMs += failedMs;
        conversionMaxMs = std::max(conversionMaxMs, failedMs);
        report();
        return nullptr;
    }

    uint32_t sourceColorKey = 0;
    const bool hasSourceColorKey = SDL_SurfaceHasColorKey(surf)
        && SDL_GetSurfaceColorKey(surf, &sourceColorKey);
    const SDL_Color sourceKeyColor = hasSourceColorKey
        ? CSDL_Ext::getColor(paletteCopy, sourceColorKey)
        : SDL_Color{};

    SDL_Surface * converted = nullptr;
    if (effectivePalette)
    {
        // Keep palette images indexed. SDL's SDL3 conversion path can turn the
        // transparent palette index into opaque black on software blits.
        converted = paletteCopy;
        paletteCopy = nullptr;
        if (hasSourceColorKey && !SDL_SetSurfaceColorKey(converted, true, sourceColorKey))
        {
            logGlobal->warn("V13: failed to preserve indexed color key for '%s': %s", sourceName, SDL_GetError());
            SDL_DestroySurface(converted);
            converted = nullptr;
        }
    }
    else
    {
        converted = SDL_ConvertSurface(paletteCopy, static_cast<SDL_PixelFormat>(format));
        if (converted && hasSourceColorKey)
        {
            // Re-map the key when converting a non-indexed surface to another format.
            const uint32_t convertedColorKey = CSDL_Ext::mapColor(converted, sourceKeyColor);
            if (!SDL_SetSurfaceColorKey(converted, true, convertedColorKey))
            {
                logGlobal->warn("V13: failed to preserve converted color key for '%s': %s", sourceName, SDL_GetError());
                SDL_DestroySurface(converted);
                converted = nullptr;
            }
        }
    }
    SDL_DestroySurface(paletteCopy);
    const double conversionMs = std::chrono::duration<double, std::milli>(Clock::now() - conversionStart).count();
    conversionTotalMs += conversionMs;
    conversionMaxMs = std::max(conversionMaxMs, conversionMs);
    if (!converted)
    {
        report();
        return nullptr;
    }

    auto victim = convertedSurfaces.begin();
    for (auto it = convertedSurfaces.begin(); it != convertedSurfaces.end(); ++it)
    {
        if (!it->surface)
        {
            victim = it;
            break;
        }
        if (it->useStamp < victim->useStamp)
            victim = it;
    }

    if (victim->surface)
        SDL_DestroySurface(victim->surface);
    victim->surface = converted;
    victim->palette = effectivePalette;
    victim->paletteVersion = paletteVersion;
    victim->sourcePaletteVersion = sourcePaletteVersion;
    victim->format = format;
    victim->useStamp = stamp;
    report();
    return victim->surface;
}void SDLImageShared::scaledDraw(SDL_Surface * where, SDL_Palette * palette, const Point & scaleTo, const Point & dest, const Rect * src, const ColorRGBA & colorMultiplier, uint8_t alpha, EImageBlitMode mode) const
{
	if(upscalingInProgress)
		throw std::runtime_error("Attempt to access images that is still being loaded!");

	if (!surf)
		return;

	Rect sourceRect(0, 0, surf->w, surf->h);
	Point destShift(0, 0);
	Point destScale = Point(surf->w, surf->h) * scaleTo / dimensions();
	Point marginsScaled = margins * scaleTo / dimensions();

	if(src)
	{
		Rect srcUnscaled(Point(src->topLeft() * dimensions() / scaleTo), Point(src->dimensions() * dimensions() / scaleTo));

		if(srcUnscaled.x < margins.x)
			destShift.x += marginsScaled.x - src->x;

		if(srcUnscaled.y < margins.y)
			destShift.y += marginsScaled.y - src->y;

		sourceRect = Rect(srcUnscaled).intersect(Rect(margins.x, margins.y, surf->w, surf->h));

		destScale.x = std::min(destScale.x, sourceRect.w * scaleTo.x / dimensions().x);
		destScale.y = std::min(destScale.y, sourceRect.h * scaleTo.y / dimensions().y);

		sourceRect -= margins;
	}
	else
		destShift = marginsScaled;

	destShift += dest;

    SDL_Surface * drawSurface = getConvertedSurface(palette, static_cast<uint32_t>(where->format));
    if (!drawSurface)
    {
        logGlobal->warn("V10: palette surface conversion failed for '%s' (%dx%d): %s", sourceName, surf->w, surf->h, SDL_GetError());
        return;
    }

    SDL_SetSurfaceColorMod(drawSurface, colorMultiplier.r, colorMultiplier.g, colorMultiplier.b);
    SDL_SetSurfaceAlphaMod(drawSurface, alpha);
    if (alpha != SDL_ALPHA_OPAQUE || (mode != EImageBlitMode::OPAQUE && CSDL_Ext::getFormat(drawSurface)->Amask != 0))
        SDL_SetSurfaceBlendMode(drawSurface, SDL_BLENDMODE_BLEND);
    else
        SDL_SetSurfaceBlendMode(drawSurface, SDL_BLENDMODE_NONE);

    SDL_Rect srcRect = CSDL_Ext::toSDL(sourceRect);
    SDL_Rect dstRect = CSDL_Ext::toSDL(Rect(destShift, destScale));

    bool result = SDL_BlitSurfaceScaled(drawSurface, &srcRect, where, &dstRect, SDL_SCALEMODE_NEAREST);
    if (!result)
        logGlobal->error("SDL_BlitSurfaceScaled failed! %s", SDL_GetError());
}

void SDLImageShared::dropTexture() const
{
	// destroying the renderer already destroyed everything it owned, so a stale
	// generation means the pointer must be dropped rather than freed
	if(texture && textureGeneration == GpuResources::get().generation())
		GpuResources::get().destroyTextureDeferred(texture);

	texture = nullptr;
}

SDL_Texture * SDLImageShared::getTexture(SDL_Palette * palette) const
{
	SDL_Renderer * renderer = GpuResources::get().renderer();

	if(upscalingInProgress || surf == nullptr || renderer == nullptr)
		return nullptr;

	// an upscaled image is plain RGBA - the palette never reaches its texture, so keying the
	// cache on it would rebuild the texture for every instance that shares the image
	SDL_Palette * effectivePalette = CSDL_Ext::getPalette(surf) ? palette : nullptr;

	// effectivePalette is mutated in place by its owner (overlay/effect colors, recoloring, ...),
	// so the pointer alone does not tell a stale build from a current one - its SDL-maintained
	// version does, since every actual color change goes through SDL_SetPaletteColors()
	const uint32_t effectivePaletteVersion = effectivePalette ? effectivePalette->version : 0;

	if(texture && textureGeneration == GpuResources::get().generation() && texturePalette == effectivePalette && texturePaletteVersion == effectivePaletteVersion)
		return texture;

	dropTexture();

    SDL_Surface * textureSource = SDL_DuplicateSurface(surf);
    if (textureSource)
    {
        if (effectivePalette && !SDL_SetSurfacePalette(textureSource, effectivePalette))
            logGlobal->warn("V10: failed to apply texture palette for '%s': %s", sourceName, SDL_GetError());
        texture = SDL_CreateTextureFromSurface(renderer, textureSource);
        SDL_DestroySurface(textureSource);
    }
    else
    {
        texture = nullptr;
    }

    if(texture == nullptr)
		logGlobal->error("Failed to create texture from image '%s' (%dx%d)! %s", sourceName, surf->w, surf->h, SDL_GetError());

	texturePalette = effectivePalette;
	texturePaletteVersion = effectivePaletteVersion;
	textureGeneration = GpuResources::get().generation();

	return texture;
}

bool SDLImageShared::scaledDrawTexture(SDL_Renderer * renderer, SDL_Palette * palette, const Point & scaleTo, const Point & dest, const Rect * src, const ColorRGBA & colorMultiplier, uint8_t alpha, EImageBlitMode mode, const ImageFlip & flip) const
{
	if(upscalingInProgress || !surf)
		return false;

	SDL_Texture * source = getTexture(palette);
	if(!source)
		return false;

	// same geometry as scaledDraw(), the GPU just does the stretching for us
	Rect sourceRect(0, 0, surf->w, surf->h);
	Point destShift(0, 0);
	Point destScale = Point(surf->w, surf->h) * scaleTo / dimensions();
	Point marginsScaled = margins * scaleTo / dimensions();

	if(src)
	{
		Rect srcUnscaled(Point(src->topLeft() * dimensions() / scaleTo), Point(src->dimensions() * dimensions() / scaleTo));

		if(srcUnscaled.x < margins.x)
			destShift.x += marginsScaled.x - src->x;

		if(srcUnscaled.y < margins.y)
			destShift.y += marginsScaled.y - src->y;

		sourceRect = Rect(srcUnscaled).intersect(Rect(margins.x, margins.y, surf->w, surf->h));

		destScale.x = std::min(destScale.x, sourceRect.w * scaleTo.x / dimensions().x);
		destScale.y = std::min(destScale.y, sourceRect.h * scaleTo.y / dimensions().y);

		sourceRect -= margins;
	}
	else
		destShift = marginsScaled;

	// mirroring moves the cropped-away margin to the opposite side. Only reached without a source
	// rectangle, which is what ScalableImageShared asks to mirror.
	if(flip.x)
		destShift.x = scaleTo.x - destScale.x - destShift.x;

	if(flip.y)
		destShift.y = scaleTo.y - destScale.y - destShift.y;

	destShift += dest;

	if(sourceRect.w <= 0 || sourceRect.h <= 0 || destScale.x <= 0 || destScale.y <= 0)
		return true;

	SDL_SetTextureColorMod(source, colorMultiplier.r, colorMultiplier.g, colorMultiplier.b);
	SDL_SetTextureAlphaMod(source, alpha);

	// Sprites must not inherit the renderer-wide scale quality: a smoothed stand-in would
	// visibly differ from the nearest-scaled xBRZ image that replaces it.
	SDL_SetTextureScaleMode(source, SDL_SCALEMODE_NEAREST);

	// Unlike the surface path this cannot test the alpha mask: SDL_CreateTextureFromSurface turns
	// a paletted surface's color key into real alpha, so only a truly opaque image may skip blending
	if(alpha != SDL_ALPHA_OPAQUE || mode != EImageBlitMode::OPAQUE)
		SDL_SetTextureBlendMode(source, premultipliedAlpha ? SDL_BLENDMODE_BLEND_PREMULTIPLIED : SDL_BLENDMODE_BLEND);
	else
		SDL_SetTextureBlendMode(source, SDL_BLENDMODE_NONE);

	SDL_FRect sdlSource = CSDL_Ext::toSDLFloat(sourceRect);
	SDL_FRect sdlTarget = CSDL_Ext::toSDLFloat(Rect(destShift, destScale));

	if(flip.any())
	{
		const auto flipMode = static_cast<SDL_FlipMode>((flip.x ? SDL_FLIP_HORIZONTAL : 0) | (flip.y ? SDL_FLIP_VERTICAL : 0));
		SDL_RenderTextureRotated(renderer, source, &sdlSource, &sdlTarget, 0.0, nullptr, flipMode);
	}
	else
		SDL_RenderTexture(renderer, source, &sdlSource, &sdlTarget);

	return true;
}

bool SDLImageShared::drawTexture(SDL_Renderer * renderer, SDL_Palette * palette, const Point & dest, const Rect * src, const ColorRGBA & colorMultiplier, uint8_t alpha, EImageBlitMode mode, const ImageFlip & flip) const
{
	// drawing at native size is the scaled path with a scale of one, and the geometry
	// there reduces exactly to the unscaled case
	return scaledDrawTexture(renderer, palette, dimensions(), dest, src, colorMultiplier, alpha, mode, flip);
}

void SDLImageShared::draw(SDL_Surface * where, SDL_Palette * palette, const Point & dest, const Rect * src, const ColorRGBA & colorMultiplier, uint8_t alpha, EImageBlitMode mode) const
{
	if(upscalingInProgress)
		throw std::runtime_error("Attempt to access images that is still being loaded!");

	if (!surf)
		return;

	Rect sourceRect(0, 0, surf->w, surf->h);

	Point destShift(0, 0);

	if(src)
	{
		if(src->x < margins.x)
			destShift.x += margins.x - src->x;

		if(src->y < margins.y)
			destShift.y += margins.y - src->y;

		sourceRect = Rect(*src).intersect(Rect(margins.x, margins.y, surf->w, surf->h));

		sourceRect -= margins;
	}
	else
		destShift = margins;

	destShift += dest;

    SDL_Surface * drawSurface = getConvertedSurface(palette, static_cast<uint32_t>(surf->format));
    if (!drawSurface)
    {
        logGlobal->warn("V10: palette surface cache creation failed for '%s' (%dx%d): %s", sourceName, surf->w, surf->h, SDL_GetError());
        return;
    }
    SDL_SetSurfaceColorMod(drawSurface, colorMultiplier.r, colorMultiplier.g, colorMultiplier.b);
    SDL_SetSurfaceAlphaMod(drawSurface, alpha);
    if (alpha != SDL_ALPHA_OPAQUE || (mode != EImageBlitMode::OPAQUE && CSDL_Ext::getFormat(drawSurface)->Amask != 0))
        SDL_SetSurfaceBlendMode(drawSurface, SDL_BLENDMODE_BLEND);
    else
        SDL_SetSurfaceBlendMode(drawSurface, SDL_BLENDMODE_NONE);

    if(CSDL_Ext::getPalette(drawSurface) && mode != EImageBlitMode::OPAQUE && mode != EImageBlitMode::COLORKEY)
        CSDL_Ext::blit8bppAlphaTo24bpp(drawSurface, sourceRect, where, destShift, alpha);
    else
        CSDL_Ext::blitSurface(drawSurface, sourceRect, where, destShift);
}

void SDLImageShared::optimizeSurface()
{
	assert(upscalingInProgress == false);
	if (!surf)
		return;

	SDLImageOptimizer optimizer(surf, Rect(margins, fullSize));

	optimizer.optimizeSurface(surf);
	SDL_DestroySurface(surf);

	surf = optimizer.acquireResultSurface();
	margins = optimizer.getResultDimensions().topLeft();
	fullSize = optimizer.getResultDimensions().dimensions();
}

std::shared_ptr<const ISharedImage> SDLImageShared::scaleInteger(int factor, SDL_Palette * palette, EImageBlitMode mode) const
{
	if(upscalingInProgress)
		throw std::runtime_error("Attempt to access images that is still being loaded!");

	if (factor <= 0)
		throw std::runtime_error("Unable to scale by integer value of " + std::to_string(factor));

	if (!surf)
		return shared_from_this();

	if (palette && CSDL_Ext::getPalette(surf))
		SDL_SetSurfacePalette(surf, palette);

	// simple heuristics to differentiate tileable UI elements from map object / combat assets
	EScalingAlgorithm algorithm;
	if (mode == EImageBlitMode::OPAQUE || mode == EImageBlitMode::COLORKEY || mode == EImageBlitMode::SIMPLE)
		algorithm = EScalingAlgorithm::XBRZ_OPAQUE;
	else
		algorithm = EScalingAlgorithm::XBRZ_ALPHA;

	auto result = SDLImageShared::createScaled(this, factor, algorithm);

	if (CSDL_Ext::getPalette(surf))
		SDL_SetSurfacePalette(surf, originalPalette);

	return result;
}

std::shared_ptr<SDLImageShared> SDLImageShared::createScaled(const SDLImageShared * from, int integerScaleFactor, EScalingAlgorithm algorithm)
{
	auto self = std::make_shared<SDLImageShared>(nullptr);
	self->sourceName = from->sourceName;
	self->upscalingInProgress = true;

	auto scaler = std::make_shared<SDLImageScaler>(from->surf, Rect(from->margins, from->fullSize), true);

	const auto & scalingTask = [self, algorithm, scaler]()
	{
		scaler->scaleSurfaceIntegerFactor(ENGINE->screenHandler().getScalingFactor(), algorithm);

		if (ENGINE->screenHandler().isSharpeningEnabled())
			scaler->sharpenResult(ENGINE->screenHandler().getSharpeningStrength());

		self->surf = scaler->acquireResultSurface();
		self->fullSize = scaler->getResultDimensions().dimensions();
		self->margins = scaler->getResultDimensions().topLeft();
		self->upscalingInProgress = false;
	};

	if(settings["video"]["asyncUpscaling"].Bool() && from->getAsyncUpscale())
		ENGINE->async().run(scalingTask);
	else
		scalingTask();

	return self;
}

size_t SDLImageShared::bytesUsed() const
{
	if(surf == nullptr)
		return sizeof(SDLImageShared);

	// a surface can be shared between several images, so split its cost between the holders
	size_t pixelBytes = static_cast<size_t>(surf->h) * surf->pitch / surf->refcount;

	size_t paletteBytes = 0;
	if(SDL_Palette * palette = CSDL_Ext::getPalette(surf))
		paletteBytes = static_cast<size_t>(palette->ncolors) * sizeof(SDL_Color);

	// The texture holds the same pixels a second time, always 32 bit and belonging to this image
	// alone. It comes out of the same RAM as everything else on a mobile GPU, so leaving it out
	// would let the budget govern half of what an image really costs - and for a palette image,
	// where the surface is a quarter of the texture, closer to a fifth.
	size_t textureBytes = 0;
    if(texture != nullptr)
        textureBytes = static_cast<size_t>(surf->w) * surf->h * 4;
    size_t convertedBytes = 0;
    for (const auto & entry : convertedSurfaces)
        if (entry.surface)
            convertedBytes += static_cast<size_t>(entry.surface->h) * entry.surface->pitch;

    return pixelBytes + paletteBytes + textureBytes + convertedBytes + sizeof(SDLImageShared);
}

void SDLImageShared::releaseTemporaryCache() const
{
    for (auto & entry : convertedSurfaces)
    {
        if (entry.surface)
            SDL_DestroySurface(entry.surface);
        entry = ConvertedSurfaceEntry{};
    }
    convertedSurfaceClock = 0;
}
bool SDLImageShared::isLoading() const
{
	return upscalingInProgress;
}

void SDLImageShared::setAsyncUpscale(bool on)
{
	asyncUpscale = on;
}

bool SDLImageShared::getAsyncUpscale() const
{
	return asyncUpscale;
}

std::shared_ptr<const ISharedImage> SDLImageShared::scaleTo(const Point & size, SDL_Palette * palette) const
{
	if(upscalingInProgress)
		throw std::runtime_error("Attempt to access images that is still being loaded!");

	if (palette && CSDL_Ext::getPalette(surf))
		SDL_SetSurfacePalette(surf, palette);

	SDLImageScaler scaler(surf, Rect(margins, fullSize), true);

	scaler.scaleSurface(size, EScalingAlgorithm::XBRZ_ALPHA);

	auto scaled = scaler.acquireResultSurface();

	if (scaled->format && CSDL_Ext::getPalette(scaled)) // fix color keying, because SDL loses it at this point
		CSDL_Ext::setColorKey(scaled, CSDL_Ext::getPalette(scaled)->colors[0]);
	else if(scaled->format && CSDL_Ext::getFormat(scaled)->Amask)
		SDL_SetSurfaceBlendMode(scaled, SDL_BLENDMODE_BLEND);//just in case
	else
		CSDL_Ext::setDefaultColorKey(scaled);//just in case

	auto ret = std::make_shared<SDLImageShared>(scaled);
	ret->sourceName = sourceName;
	ret->fullSize = scaler.getResultDimensions().dimensions();
	ret->margins = scaler.getResultDimensions().topLeft();

	// erase our own reference
	SDL_DestroySurface(scaled);

	if (CSDL_Ext::getPalette(surf))
		SDL_SetSurfacePalette(surf, originalPalette);

	return ret;
}

void SDLImageShared::exportBitmap(const boost::filesystem::path& path, SDL_Palette * palette) const
{
	auto directory = path;
	directory.remove_filename();
	boost::filesystem::create_directories(directory);

	if(upscalingInProgress)
		throw std::runtime_error("Attempt to access images that is still being loaded!");

	if (!surf)
		return;

	if (palette && CSDL_Ext::getPalette(surf))
		SDL_SetSurfacePalette(surf, palette);
	IMG_SavePNG(surf, TextOperations::filesystemPathToUtf8(path).c_str());
	if (palette && CSDL_Ext::getPalette(surf))
		SDL_SetSurfacePalette(surf, originalPalette);
}

bool SDLImageShared::isTransparent(const Point & coords) const
{
	if(upscalingInProgress)
		throw std::runtime_error("Attempt to access images that is still being loaded!");

	if (!surf)
		return true;

	Point test = coords - margins;

	if (test.x < 0 || test.y < 0 || test.x >= surf->w || test.y >= surf->h)
		return true;

	SDL_Color color = CSDL_Ext::getColor(surf, CSDL_Ext::getPixel(surf, test.x, test.y));

	bool pixelTransparent = color.a < 128;
	bool pixelCyan = (color.r == 0 && color.g == 255 && color.b == 255);

	return pixelTransparent || pixelCyan;
}

Rect SDLImageShared::contentRect() const
{
	if(upscalingInProgress)
		throw std::runtime_error("Attempt to access images that is still being loaded!");

	if (!surf)
		return Rect();

	return Rect(margins, Point(surf->w, surf->h));
}

const SDL_Palette * SDLImageShared::getPalette() const
{
	if(upscalingInProgress)
		throw std::runtime_error("Attempt to access images that is still being loaded!");

	if (!surf)
		return nullptr;
	return CSDL_Ext::getPalette(surf);
}

Point SDLImageShared::dimensions() const
{
	if(upscalingInProgress)
		throw std::runtime_error("Attempt to access images that is still being loaded!");

	return fullSize;
}

std::shared_ptr<const ISharedImage> SDLImageShared::horizontalFlip() const
{
	if(upscalingInProgress)
		throw std::runtime_error("Attempt to access images that is still being loaded!");

	if (!surf)
		return shared_from_this();

	SDL_Surface * flipped = CSDL_Ext::horizontalFlip(surf);
	auto ret = std::make_shared<SDLImageShared>(flipped);
	ret->sourceName = sourceName;
	ret->fullSize = fullSize;
	ret->margins.x = margins.x;
	ret->margins.y = fullSize.y - surf->h - margins.y;
	ret->fullSize = fullSize;

	// erase our own reference
	SDL_DestroySurface(flipped);

	return ret;
}

std::shared_ptr<const ISharedImage> SDLImageShared::verticalFlip() const
{
	if(upscalingInProgress)
		throw std::runtime_error("Attempt to access images that is still being loaded!");

	if (!surf)
		return shared_from_this();

	SDL_Surface * flipped = CSDL_Ext::verticalFlip(surf);
	auto ret = std::make_shared<SDLImageShared>(flipped);
	ret->sourceName = sourceName;
	ret->fullSize = fullSize;
	ret->margins.x = fullSize.x - surf->w - margins.x;
	ret->margins.y = margins.y;
	ret->fullSize = fullSize;

	// erase our own reference
	SDL_DestroySurface(flipped);

	return ret;
}

std::shared_ptr<SDLImageShared> SDLImageShared::generateCropped(const std::function<SDL_Surface *(SDL_Surface *)> & generate, int border, double shearX) const
{
	// Shadows are downscaled vertically by 4 with a nearest-neighbour sampling grid, which starts at the top of the processed surface.
	// A cut at another position or height moves the grid and the shadow of the frame jumps, so top edge and height stay multiples of 4.
	// The sheared shadow moves to the left by up to shearX * its height.
	const SDLImageMargins keep{border + static_cast<int>(std::ceil(shearX * (surf->h - 1))), border, border, border};

	SDLImageOptimizer optimizer(surf, Rect(margins, fullSize));
	optimizer.optimizeSurface(surf, keep, 4);
	SDL_Surface * cut = optimizer.acquireResultSurface();
	SDL_Surface * generated = cut ? generate(cut) : nullptr;
	SDL_DestroySurface(cut);

	auto ret = std::make_shared<SDLImageShared>(generated);
	ret->sourceName = sourceName;
	ret->fullSize = fullSize;
	ret->margins = optimizer.getResultDimensions().topLeft();
	ret->optimizeSurface();

	// erase our own reference
	SDL_DestroySurface(generated);

	return ret;
}

std::shared_ptr<SDLImageShared> SDLImageShared::drawShadow(bool doSheer) const
{
	if(upscalingInProgress)
		throw std::runtime_error("Attempt to access images that is still being loaded!");

	if (!surf)
		return nullptr;

	// border: the blur reaches 1 pixel
	return generateCropped([doSheer](SDL_Surface * source) { return CSDL_Ext::drawShadow(source, doSheer); }, 4, doSheer ? CSDL_Ext::shadowShearX : 0.0);
}

std::shared_ptr<SDLImageShared> SDLImageShared::drawOutline(const ColorRGBA & color, int thickness) const
{
	if(upscalingInProgress)
		throw std::runtime_error("Attempt to access images that is still being loaded!");

	if (!surf)
		return nullptr;

	SDL_Color sdlColor = { color.r, color.g, color.b, color.a };
	return generateCropped([sdlColor, thickness](SDL_Surface * source) { return CSDL_Ext::drawOutline(source, sdlColor, thickness); }, thickness + 3, 0.0);
}

void SDLImageShared::setMargins(const Point & newMargins)
{
	margins = newMargins;
}

void SDLImageShared::setFullSize(const Point & newSize)
{
	fullSize = newSize;
}

// Keep the original palette, in order to do color switching operation
void SDLImageShared::savePalette()
{
	if(upscalingInProgress)
		throw std::runtime_error("Attempt to access images that is still being loaded!");

	// For some images that don't have palette, skip this
	if(CSDL_Ext::getPalette(surf) == nullptr)
		return;

	if(originalPalette == nullptr)
		originalPalette = SDL_CreatePalette(CSDL_Ext::getPalette(surf)->ncolors);

	SDL_SetPaletteColors(originalPalette, CSDL_Ext::getPalette(surf)->colors, 0, CSDL_Ext::getPalette(surf)->ncolors);
}

SDLImageShared::~SDLImageShared()
{
    releaseTemporaryCache();
    dropTexture();
	SDL_DestroySurface(surf);
	if (originalPalette)
		SDL_DestroyPalette(originalPalette);
}
