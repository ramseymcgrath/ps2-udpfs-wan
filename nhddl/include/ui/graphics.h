#ifndef _UI_GRAPHICS_H_
#define _UI_GRAPHICS_H_

#include <gsKit.h>
#include <stdint.h>

// Every color of the theme except the lights and towers in scene.c.
// Shapes are untextured, so 0xFF is full brightness. For text and textures, 0x80 is. 0x80 alpha is opaque
static const uint64_t BGColor = GS_SETREG_RGBA(0x00, 0x00, 0x00, 0x80);
static const uint64_t MistTopColor = GS_SETREG_RGBA(0x02, 0x03, 0x0A, 0x80);
static const uint64_t MistMiddleColor = GS_SETREG_RGBA(0x06, 0x0D, 0x22, 0x80);
static const uint64_t MistBottomColor = GS_SETREG_RGBA(0x03, 0x06, 0x11, 0x80);
static const uint64_t SkyTopColor = GS_SETREG_RGBA(0x01, 0x02, 0x0A, 0x80);
static const uint64_t SkyMiddleColor = GS_SETREG_RGBA(0x06, 0x0B, 0x25, 0x80);
static const uint64_t SkyBottomColor = GS_SETREG_RGBA(0x0A, 0x14, 0x40, 0x80);
static const uint64_t AccentColor = GS_SETREG_RGBA(0x78, 0xD0, 0xFF, 0x80);
static const uint64_t AccentDimColor = GS_SETREG_RGBA(0x18, 0x38, 0x68, 0x80);
static const uint64_t GlowColor = GS_SETREG_RGBA(0x28, 0x8C, 0xFF, 0x38);
static const uint64_t OfflineGlowColor = GS_SETREG_RGBA(0xC0, 0x78, 0x20, 0x20);
static const uint64_t CoverGlowColor = GS_SETREG_RGBA(0x46, 0xA0, 0xFF, 0x48);
// Text
static const uint64_t FontMainColor = GS_SETREG_RGBA(0x5C, 0x64, 0x74, 0x80);
static const uint64_t ColorSelected = GS_SETREG_RGBA(0x70, 0x80, 0x80, 0x80);
static const uint64_t TextEdgeColor = GS_SETREG_RGBA(0x04, 0x18, 0x30, 0x80);
static const uint64_t TextBrightColor = GS_SETREG_RGBA(0x6C, 0x74, 0x80, 0x80);
static const uint64_t TextAccentColor = GS_SETREG_RGBA(0x30, 0x70, 0x80, 0x80);
static const uint64_t HeaderTextColor = GS_SETREG_RGBA(0x4A, 0x54, 0x68, 0x80);
static const uint64_t OfflineTextColor = GS_SETREG_RGBA(0x50, 0x40, 0x28, 0x80);
static const uint64_t OfflineSelectedColor = GS_SETREG_RGBA(0x80, 0x6C, 0x44, 0x80);
static const uint64_t WarnTextColor = GS_SETREG_RGBA(0x78, 0x68, 0x20, 0x80);
static const uint64_t ErrorTextColor = GS_SETREG_RGBA(0x80, 0x30, 0x28, 0x80);
static const uint64_t TextureColor = GS_SETREG_RGBA(0x80, 0x80, 0x80, 0x80);

// Set by initScreen
extern GSGLOBAL *gsGlobal;

#define ALIGN_LEFT 0 << 0
#define ALIGN_RIGHT 1 << 0
#define ALIGN_TOP 0 << 1
#define ALIGN_BOTTOM 1 << 1
#define ALIGN_VCENTER 1 << 2
#define ALIGN_HCENTER 1 << 3
#define ALIGN_NONE (ALIGN_TOP | ALIGN_LEFT)
#define ALIGN_CENTER (ALIGN_VCENTER | ALIGN_HCENTER)

// Icon types, must match ICONS array index in gui_icons.h
typedef enum {
  ICON_CIRCLE,
  ICON_CROSS,
  ICON_SQUARE,
  ICON_TRIANGLE,
  ICON_L1,
  ICON_R1,
  ICON_SELECT,
  ICON_START,
  ICON_ENABLED,
} IconType;

// Fills the screen with a gradient and resets the depth of everything drawn before
void drawGradient(uint64_t top, uint64_t middle, uint64_t bottom);

// Adds a soft light centered at x and y that fades out at rx and ry
void drawGlow(float x, float y, float rx, float ry, uint64_t color);

// Darkens the same way
void drawShade(float x, float y, float rx, float ry, uint8_t alpha);

// Draws a filled rectangle. Alpha below 0x80 blends with what is behind it
void drawRect(float x1, float y1, float x2, float y2, int z, uint64_t color);

// Sets up the screen in a GS_MODE_*, or the console's own if mode is 0, and uploads the graphics resources to GS VRAM
int initScreen(int mode);

// Draws the text with specified max dimensions relative to x and y
// Returns the bottom Y coordinate of the last line that can be used to draw the next text
int drawText(int x, int y, int z, int maxWidth, int maxHeight, uint64_t color, const char *text);

// Draws glowing text up to right, or without a limit if it is 0. Returns the same as drawText
int drawGlowText(int x, int y, int right, uint64_t color, uint64_t glow, const char *text);

// Draws an entry of a menu, glowing if it is selected
int drawItem(int x, int y, int right, int selected, const char *text);

// Draws the text in [x1,y1],[x2,y2] window.
// Doesn't draw the glyphs that do not fit in the set window.
// Returns the bottom Y coordinate of the last line that can be used to draw the next text.
// Use the faster drawText method if window limits are not important.
int drawTextWindow(int x1, int y1, int x2, int y2, int z, uint64_t color, uint8_t alignment, const char *text);

// Loads an RGB or RGBA PNG file in memory and uploads it to GS VRAM, unless the texture is Delayed
int gsKit_texture_png_mem(GSGLOBAL *gsGlobal, GSTEXTURE *texture, void *buf, size_t size);

// Frees memory used by the font
void closeFont();

// Returns line height for used font
uint8_t getFontLineHeight();

// Gets the line width for the first line in text
float getLineWidth(const char *text);

// Returns icon height
int getIconHeight(IconType iconType);

// Returns icon width
int getIconWidth(IconType iconType);

// Draws the icon at specified coordinates
void drawIcon(float x, float y, int z, uint64_t color, IconType iconType);

// Draws the icon in [x1,y1],[x2,y2] window.
void drawIconWindow(int x1, int y1, int x2, int y2, int z, uint64_t color, uint8_t alignment, IconType iconType);

// Draws the logo at specified coordinates
void drawLogo(float x, float y, int z);

// Returns logo height
int getLogoHeight();

// Returns logo width
int getLogoWidth();

// Draws the game ID as a barcode for devices like the RetroGEM
void drawGameID(const char *gameID);

#endif
