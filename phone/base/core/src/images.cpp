#include "core/images.hpp"
#include "core/image_abi.hpp"

#include "core/host.hpp"
#include "ol/log.hpp"
#include "ol/text.hpp"

namespace ol {

namespace {

/* The game passes it by value as two packed floats in one register. */
using Vec2 = detail::ImageVec2;

using detail::ImageSize;

using CreateImage = void *(uint64_t, uint64_t, ImageSize *size, uint64_t, uint64_t, uint64_t);

/* Wraps a texture the game already has, named by hash, as a GFx image. */
using WrapTexture = void *(uint64_t manager, uint64_t dictionary, uint32_t texture, uint32_t flags, uint32_t, uint32_t,
                           Vec2 origin, Vec2 size);

uint64_t field(const void *object, ValueId place) {
    return *reinterpret_cast<const uint64_t *>(static_cast<const uint8_t *>(object) + place.get());
}

void releaseImage(void *image) {
    using Release = void(void *image);
    Release *const *functions = *static_cast<Release *const *const *>(image);
    functions[values::imageReleaseSlot.get()](image);
}

void write(const Picture &picture, uint8_t *data, uint64_t pitch) {
    const uint8_t *color = picture.data + (Picture::colors * 3);
    for (int32_t y = 0; y < picture.height; y++) {
        uint8_t *pixel = data + (static_cast<uint64_t>(y) * pitch);
        for (int32_t x = 0; x < picture.width; x++, pixel += 4, color++) {
            __builtin_memcpy(pixel, picture.data + (uint64_t{*color} * 3), 3);
            pixel[3] = 255;
        }
    }
}

bool isUsable(const Picture &picture) {
    return picture.data && picture.width > 0 && picture.height > 0;
}

/* One of our own that the loader brought, or an empty one. */
Picture pictureAt(const char *url) {
    if (sameText(url, urls::header)) {
        return host()->header;
    }
    return sameText(url, urls::footer) ? host()->footer : Picture{};
}

void *blurredScene(const void *creator, const void *args) {
    constexpr int32_t largest = 0x2000;
    const uint64_t manager = field(creator, values::creatorTextures);
    const auto *size = reinterpret_cast<const volatile int32_t *>(addresses::blurSize.get());
    const int32_t width = size[0];
    const int32_t height = size[1];
    if (!manager || width <= 0 || height <= 0 || width > largest || height > largest) {
        return nullptr;
    }
    auto *const wrap = addresses::gfxTextureImage.function<WrapTexture>();
    return wrap(manager, 0, static_cast<uint32_t>(values::blurTexture.get()),
                static_cast<uint32_t>(field(args, values::createArgsFlags)), 0x3fffff, 0, {.x = 0.0F, .y = 0.0F},
                {.x = static_cast<float>(width), .y = static_cast<float>(height)});
}

void *newImage(const Picture &picture) {
    ImageSize size = {
        .width = static_cast<uint32_t>(picture.width),
        .height = static_cast<uint32_t>(picture.height),
    };
    void *image = addresses::gfxCreateImage.function<CreateImage>()(1, 1, &size, 0, 0, 0);
    if (!image) {
        return nullptr;
    }
    const auto *texture = reinterpret_cast<const void *>(field(image, values::imageTexture));
    if (!texture) {
        releaseImage(image);
        return nullptr;
    }
    const uint64_t pitch = field(texture, values::texturePitch);
    auto *data = reinterpret_cast<uint8_t *>(field(texture, values::textureData));
    if (__builtin_memcmp(texture, &size, sizeof size) != 0 || !data || pitch < uint64_t{size.width} * 4 ||
        field(texture, values::textureSize) < pitch * size.height) {
        log("[ol] gfx image texture unexpected");
        releaseImage(image);
        return nullptr;
    }
    write(picture, data, pitch);
    return image;
}

void *newCoverImage() {
    const Host *const active = host();
    if (!active || !active->shared) {
        return nullptr;
    }
    const PhoneCover &cover = active->shared->phone.cover;
    const uint32_t before = __atomic_load_n(&cover.seq, __ATOMIC_ACQUIRE);
    if (before == 0 || (before & 1U) != 0) {
        return nullptr;
    }
    const uint32_t width = __atomic_load_n(&cover.width, __ATOMIC_ACQUIRE);
    const uint32_t height = __atomic_load_n(&cover.height, __ATOMIC_ACQUIRE);
    if (width == 0 || height == 0 || width > static_cast<uint32_t>(PhoneCover::maxWidth) ||
        height > static_cast<uint32_t>(PhoneCover::maxHeight)) {
        return nullptr;
    }
    ImageSize size = {.width = width, .height = height};
    void *image = addresses::gfxCreateImage.function<CreateImage>()(1, 1, &size, 0, 0, 0);
    if (!image) {
        return nullptr;
    }
    const auto *texture = reinterpret_cast<const void *>(field(image, values::imageTexture));
    if (!texture) {
        releaseImage(image);
        return nullptr;
    }
    const uint64_t pitch = field(texture, values::texturePitch);
    auto *data = reinterpret_cast<uint8_t *>(field(texture, values::textureData));
    if (__builtin_memcmp(texture, &size, sizeof size) != 0 || !data || pitch < uint64_t{width} * 4 ||
        field(texture, values::textureSize) < pitch * height) {
        releaseImage(image);
        return nullptr;
    }
    constexpr uint64_t sourcePitch = uint64_t{PhoneCover::maxWidth} * 4;
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t *source = cover.pixels + (uint64_t{y} * sourcePitch);
        uint8_t *pixel = data + (uint64_t{y} * pitch);
        for (uint32_t x = 0; x < width; x++, pixel += 4, source += 4) {
            pixel[0] = source[0];
            pixel[1] = source[1];
            pixel[2] = source[2];
            pixel[3] = 255;
        }
    }
    const uint32_t after = __atomic_load_n(&cover.seq, __ATOMIC_ACQUIRE);
    if (before != after) {
        releaseImage(image);
        return nullptr;
    }
    return image;
}

void *newRgbaImage(const uint8_t *pixels, uint32_t width, uint32_t height, uint64_t sourcePitch) {
    ImageSize size = {.width = width, .height = height};
    void *image = addresses::gfxCreateImage.function<CreateImage>()(1, 1, &size, 0, 0, 0);
    if (!image) {
        return nullptr;
    }
    const auto *texture = reinterpret_cast<const void *>(field(image, values::imageTexture));
    if (!texture) {
        releaseImage(image);
        return nullptr;
    }
    const uint64_t pitch = field(texture, values::texturePitch);
    auto *data = reinterpret_cast<uint8_t *>(field(texture, values::textureData));
    if (__builtin_memcmp(texture, &size, sizeof size) != 0 || !data || pitch < uint64_t{width} * 4 ||
        field(texture, values::textureSize) < pitch * height) {
        log("[ol] gfx image texture unexpected");
        releaseImage(image);
        return nullptr;
    }
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t *source = pixels + (uint64_t{y} * sourcePitch);
        uint8_t *pixel = data + (uint64_t{y} * pitch);
        for (uint32_t x = 0; x < width; x++, pixel += 4, source += 4) {
            pixel[0] = source[0];
            pixel[1] = source[1];
            pixel[2] = source[2];
            pixel[3] = 255;
        }
    }
    return image;
}

void *newPhoneArtImage(uint32_t slot) {
    const Host *const active = host();
    if (!active || !active->shared || slot >= static_cast<uint32_t>(phoneArtSlots)) {
        return nullptr;
    }
    const PhoneArtSlot &art = active->shared->phone.art.slots[slot];
    const uint32_t before = __atomic_load_n(&art.seq, __ATOMIC_ACQUIRE);
    if (before == 0 || (before & 1U) != 0) {
        return nullptr;
    }
    void *image = newRgbaImage(art.pixels, static_cast<uint32_t>(phoneArtSize),
                               static_cast<uint32_t>(phoneArtSize), uint64_t{phoneArtSize} * 4);
    if (!image) {
        return nullptr;
    }
    const uint32_t after = __atomic_load_n(&art.seq, __ATOMIC_ACQUIRE);
    if (before != after) {
        releaseImage(image);
        return nullptr;
    }
    return image;
}

/* Whether we hold one of the game's blur requests. */
bool blurWanted;

} // namespace

NumberedUrl::NumberedUrl(const char *start, int32_t number) {
    TextWriter(text_).append(start, number);
}

NumberedUrl accentUrl(int32_t accent) {
    return {"img://0/186937550", accent};
}

/* The dictionary of the game's map icons, and in it a texture as a signed 32-bit number. */
NumberedUrl iconUrl(uint32_t icon) {
    return {"img://7862371198674901435/", static_cast<int32_t>(icon)};
}

void *createImage(const void *creator, const void *args, const void *url) {
    if (!url) {
        return nullptr;
    }
    /* The game's string: a tagged pointer to a header and then the text. */
    const uintptr_t string = *static_cast<const uintptr_t *>(url) & ~uintptr_t{3};
    if (!string) {
        return nullptr;
    }
    const auto *text = reinterpret_cast<const char *>(string + values::stringText.get());
    if (sameText(text, urls::blur)) {
        return blurredScene(creator, args);
    }
    if (sameText(text, urls::cover)) {
        return newCoverImage();
    }
    static constexpr char artPrefix[] = "img://0/";
    if (__builtin_memcmp(text, artPrefix, sizeof artPrefix - 1) == 0) {
        uint32_t value = 0;
        const char *digits = text + sizeof artPrefix - 1;
        bool numeric = *digits != '\0';
        for (const char *p = digits; *p; p++) {
            if (*p < '0' || *p > '9') {
                numeric = false;
                break;
            }
            value = value * 10 + static_cast<uint32_t>(*p - '0');
        }
        if (numeric && value >= urls::phoneArtBase && value < urls::phoneArtBase + phoneArtSlots) {
            return newPhoneArtImage(value - urls::phoneArtBase);
        }
    }
    const Picture picture = pictureAt(text);
    return isUsable(picture) ? newImage(picture) : nullptr;
}

void resetSceneBlur() {
    blurWanted = false;
}

void setSceneBlur(bool wanted) {
    if (wanted == blurWanted) {
        return;
    }
    __atomic_fetch_add(reinterpret_cast<int32_t *>(addresses::blurRequests.get()), wanted ? 1 : -1, __ATOMIC_ACQ_REL);
    blurWanted = wanted;
}

} // namespace ol
