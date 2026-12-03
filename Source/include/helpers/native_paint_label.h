#ifndef HELPERS_NATIVE_PAINT_LABEL_H
#define HELPERS_NATIVE_PAINT_LABEL_H
// Measured dump (platforms/3ds/runtime/gx_profile.hpp, GxUnowned): a packet
// that is not a J3D shape has no model, so nothing said whose time its
// painting and its draws were ("nobody's model": 6 to 16 ms of the second
// core in every room of the Alpha 24 console run). Its draw method names
// what it is; the label travels with what it issues to the thread that
// draws and to the PICA's command lists. Never read by a draw.
#if defined(DUSK_TARGET_3DS)
enum {
    duskPaintLabelGrass = 821,
    duskPaintLabelFlowers,
    duskPaintLabelClouds,
    duskPaintLabelSkyEffects,
    duskPaintLabelWeather,
    duskPaintLabelLines,
    duskPaintLabelCloth
};
#ifdef __cplusplus
extern "C"
#endif
void duskNativePaintOwner(unsigned owner);
#define DUSK_PAINT_LABEL(label) duskNativePaintOwner(label)
#else
#define DUSK_PAINT_LABEL(label) ((void)0)
#endif
#endif
