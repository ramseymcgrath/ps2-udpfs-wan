#include "ui/graphics.h"
#include "dprintf.h"
#include "ui/dejavu_sans.h"
#include "ui/icons.h"
#include <dmaKit.h>
#include <gsKit.h>
#include <gsToolkit.h>
#include <malloc.h>
#include <math.h>
#include <png.h>
#include <stdlib.h>
#include <string.h>

GSGLOBAL *gsGlobal;

// Array of initialized GS textures containing font pages
GSTEXTURE **fontPages;
// Graphics textures
GSTEXTURE *icons;
GSTEXTURE *logo;
// White spot that fades out to its edge, for soft lights
#define GLOW_SIZE 64
static GSTEXTURE *glow;

// Used font
const struct BMFont font = BMFONT_DEJAVU_SANS;

static void initGlow() {
  glow = calloc(sizeof(GSTEXTURE), 1);
  glow->Width = glow->Height = GLOW_SIZE;
  glow->PSM = GS_PSM_CT32;
  glow->Filter = GS_FILTER_LINEAR;
  glow->Mem = memalign(128, gsKit_texture_size(GLOW_SIZE, GLOW_SIZE, GS_PSM_CT32));
  for (int y = 0; y < GLOW_SIZE; y++)
    for (int x = 0; x < GLOW_SIZE; x++) {
      float dx = x - (GLOW_SIZE - 1) / 2.0f, dy = y - (GLOW_SIZE - 1) / 2.0f;
      // Reaches zero before the edge, so stretching it never shows a border
      float light = 1 - sqrtf(dx * dx + dy * dy) / (GLOW_SIZE / 2 - 1);
      uint32_t alpha = light > 0 ? light * sqrtf(light) * 0x80 : 0;
      glow->Mem[y * GLOW_SIZE + x] = alpha << 24 | 0x808080;
    }
  gsKit_TexManager_bind(gsGlobal, glow);
}

// Initializes and uploads graphics resources to GS VRAM
static int initGraphics() {
  if (font.pageCount == 0) {
    DPRINTF("ERROR: Invalid number of font pages\n");
    return -1;
  }
  fontPages = calloc(sizeof(GSTEXTURE *), font.pageCount);

  // Upload font pages to GS
  for (int i = 0; i < font.pageCount; i++) {
    fontPages[i] = calloc(sizeof(GSTEXTURE), 1);
    if (gsKit_texture_png_mem(gsGlobal, fontPages[i], font.pages[i].data, font.pages[i].size)) {
      DPRINTF("ERROR: Failed to load page %d\n", i);
      return -1;
    }
  }

  // Upload icons texture to GS
  icons = calloc(sizeof(GSTEXTURE), 1);
  if (gsKit_texture_png_mem(gsGlobal, icons, ICONS_PNG, SIZE_ICONS_PNG)) {
    DPRINTF("ERROR: Failed to load icons texture\n");
    return -1;
  }

  // Upload logo texture to GS
  logo = calloc(sizeof(GSTEXTURE), 1);
  if (gsKit_texture_png_mem(gsGlobal, logo, LOGO_PNG, SIZE_LOGO_PNG)) {
    DPRINTF("ERROR: Failed to load logo texture\n");
    return -1;
  }
  logo->Filter = GS_FILTER_LINEAR; // Enable bilinear filtering
  initGlow();

  return 0;
}

static void initVMode(int mode) {
  switch (mode) {
  case GS_MODE_NTSC:
    DPRINTF("Forcing NTSC mode\n");
    gsGlobal->Mode = GS_MODE_NTSC;
    gsGlobal->Interlace = GS_INTERLACED;
    gsGlobal->Field = GS_FIELD;
    gsGlobal->Width = 640;
    gsGlobal->Height = 448;
    break;
  case GS_MODE_PAL:
    DPRINTF("Forcing PAL mode\n");
    gsGlobal->Mode = GS_MODE_PAL;
    gsGlobal->Interlace = GS_INTERLACED;
    gsGlobal->Field = GS_FIELD;
    gsGlobal->Width = 640;
    gsGlobal->Height = 512;
    break;
  case GS_MODE_DTV_480P:
    DPRINTF("Forcing 480p mode\n");
    gsGlobal->Mode = GS_MODE_DTV_480P;
    gsGlobal->Interlace = GS_NONINTERLACED;
    gsGlobal->Field = GS_FRAME;
    gsGlobal->Width = 640;
    gsGlobal->Height = 448;
    break;
  default:
  }
}

int initScreen(int mode) {
  gsGlobal = gsKit_init_global();
  initVMode(mode);
  gsGlobal->PSM = GS_PSM_CT24; // Set color depth to avoid PAL VRAM issues
  gsGlobal->PSMZ = GS_PSMZ_16S;
  gsGlobal->PrimAlphaEnable = GS_SETTING_ON;
  gsGlobal->DoubleBuffering = GS_SETTING_ON;
  // Setup TEST register to ignore fully transparent pixels
  gsGlobal->Test->ATST = 7;    // Set alpha test method to NOTEQUAL (pixels with A not equal to AREF pass)
  gsGlobal->Test->AREF = 0x00; // Set reference value to 0x00 (transparent)
  gsGlobal->Test->AFAIL = 0;   // Don't update buffers when test fails

  dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC, D_CTRL_STD_OFF, D_CTRL_RCYC_8, 1 << DMA_CHANNEL_GIF);

  // Initialize the DMAC
  int res;
  if ((res = dmaKit_chan_init(DMA_CHANNEL_GIF))) {
    DPRINTF("ERROR: Failed to initlize DMAC: %d\n", res);
    return res;
  }

  // Init screen
  gsKit_vram_clear(gsGlobal);
  gsKit_init_screen(gsGlobal);
  gsKit_display_buffer(gsGlobal); // Switch display buffer to avoid garbage appearing on screen
  gsKit_TexManager_init(gsGlobal);
  // Set alpha and mode, clear active buffer
  gsKit_set_primalpha(gsGlobal, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
  gsKit_set_test(gsGlobal, GS_ATEST_ON);
  gsKit_mode_switch(gsGlobal, GS_ONESHOT);
  gsKit_clear(gsGlobal, BGColor);

  // Initialize resources
  if (initGraphics()) {
    DPRINTF("ERROR: Failed to initialize font\n");
    return -1;
  };

  return 0;
}

// Frees memory used by font pages, logo and icon textures
void closeFont() {
  for (int i = 0; i < font.pageCount; i++) {
    free(fontPages[0]->Mem);
    free(fontPages[i]);
  }
  free(fontPages);

  free(icons->Mem);
  free(icons);
  free(logo->Mem);
  free(logo);
  free(glow->Mem);
  free(glow);
  return;
}

// Fills the screen with a gradient and resets the depth of everything drawn before
void drawGradient(uint64_t top, uint64_t middle, uint64_t bottom) {
  // gsKit_clear also resets the Z buffer. Without it, the cover art and logo
  // (drawn at a higher Z) keep winning the depth test and never get painted over.
  gsKit_clear(gsGlobal, bottom);
  float w = gsGlobal->Width, h = gsGlobal->Height;
  gsKit_prim_quad_gouraud(gsGlobal, 0, 0, w, 0, 0, h / 2, w, h / 2, 0, top, top, middle, middle);
  gsKit_prim_quad_gouraud(gsGlobal, 0, h / 2, w, h / 2, 0, h, w, h, 0, middle, middle, bottom, bottom);
}

static void drawSpot(float x, float y, float rx, float ry, uint64_t color, uint64_t blend) {
  gsKit_set_primalpha(gsGlobal, blend, 0);
  gsKit_prim_sprite_texture(gsGlobal, glow, x - rx, y - ry, 0, 0, x + rx, y + ry, GLOW_SIZE, GLOW_SIZE, 0, color);
  gsKit_set_primalpha(gsGlobal, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
}

// Adds a soft light centered at x and y that fades out at rx and ry
void drawGlow(float x, float y, float rx, float ry, uint64_t color) {
  // Added to what is behind it: color * alpha + destination
  drawSpot(x, y, rx, ry, color, GS_SETREG_ALPHA(0, 2, 0, 1, 0));
}

// Darkens the same way
void drawShade(float x, float y, float rx, float ry, uint8_t alpha) {
  drawSpot(x, y, rx, ry, GS_SETREG_RGBA(0x00, 0x02, 0x0A, alpha), GS_SETREG_ALPHA(0, 1, 0, 1, 0));
}

// Draws a filled rectangle. Alpha below 0x80 blends with what is behind it
void drawRect(float x1, float y1, float x2, float y2, int z, uint64_t color) { gsKit_prim_sprite(gsGlobal, x1, y1, x2, y2, z, color); }

// Returns icon height
int getIconHeight(IconType iconType) { return ICONS[iconType].height; }

// Returns icon width
int getIconWidth(IconType iconType) { return ICONS[iconType].width; }

// Draws the icon at specified coordinates
void drawIcon(float x, float y, int z, uint64_t color, IconType iconType) {
  Icon icon = ICONS[iconType];

  gsKit_set_primalpha(gsGlobal, GS_BLEND_BACK2FRONT, 0);
  gsKit_set_test(gsGlobal, GS_ATEST_OFF);
  gsKit_prim_sprite_texture(gsGlobal, icons,          // font page
                            x,                        // x1 (destination)
                            y,                        // y1
                            icon.x,                   // u1 (source texture)
                            icon.y,                   // v1
                            x + icon.width,           // x2 (destination)
                            y + icon.height,          // y2
                            icon.x + icon.width + 1,  // u2 (source texture)
                            icon.y + icon.height + 1, // v2
                            z, color);
  gsKit_set_test(gsGlobal, GS_ATEST_ON);
  gsKit_set_primalpha(gsGlobal, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
}

// Returns logo height
int getLogoHeight() { return logo->Height; }

// Returns logo width
int getLogoWidth() { return logo->Width; }

// Draws the logo at specified coordinates
void drawLogo(float x, float y, int z) {
  gsKit_set_primalpha(gsGlobal, GS_BLEND_BACK2FRONT, 0);
  gsKit_set_test(gsGlobal, GS_ATEST_OFF);
  gsKit_prim_sprite_texture(gsGlobal, logo,   // Logo texture
                            x,                // x1 (destination)
                            y,                // y1
                            0,                // u1 (source texture)
                            0,                // v1
                            x + logo->Width,  // x2 (destination)
                            y + logo->Height, // y2
                            logo->Width + 1,  // u2 (source texture)
                            logo->Height + 1, // v2
                            z, TextureColor);
  gsKit_set_test(gsGlobal, GS_ATEST_ON);
  gsKit_set_primalpha(gsGlobal, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
}

// Draws the icon in [x1,y1],[x2,y2] window.
void drawIconWindow(int x1, int y1, int x2, int y2, int z, uint64_t color, uint8_t alignment, IconType iconType) {
  Icon icon = ICONS[iconType];

  // Apply vertical alignment
  if (y2) {
    if (alignment & ALIGN_VCENTER) {
      y1 += ((y2 - y1) - icon.height) / 2;
    } else if (alignment & ALIGN_BOTTOM) {
      y1 = y2 - icon.height;
    }
  }

  // Apply horizontal alignment
  if (x2) {
    if (alignment & ALIGN_HCENTER) {
      x1 = x1 + (((x2 - x1) - icon.width) / 2);
    } else if (alignment & ALIGN_RIGHT) {
      x1 = x2 - icon.width;
    }
  }

  drawIcon(x1, y1, z, color, iconType);
}

// Returns line height for used font
uint8_t getFontLineHeight() { return font.lineHeight; }

// Returns pointer to the glyph or NULL if the font doesn't have a glyph for this character
const BMFontChar *getGlyph(uint32_t character) {
  for (int i = 0; i < font.bucketCount; i++) {
    if ((font.buckets[i].startChar <= character) && (font.buckets[i].endChar >= character)) {
      return &font.buckets[i].chars[character - font.buckets[i].startChar];
    }
  }
  return NULL;
}

// Draws glyph at specified coordinates
static void drawGlyph(const BMFontChar *glyph, float x, float y, int z, uint64_t color) {
  gsKit_prim_sprite_texture(gsGlobal, fontPages[glyph->page],   // font page
                            x + glyph->xoffset,                 // x1 (destination)
                            y + glyph->yoffset,                 // y1
                            glyph->x,                           // u1 (source texture)
                            glyph->y,                           // v1
                            x + glyph->xoffset + glyph->width,  // x2 (destination)
                            y + glyph->yoffset + glyph->height, // y2
                            glyph->x + glyph->width + 1,        // u2 (source texture, without +1 all characters are cut off on real hardware)
                            glyph->y + glyph->height + 1,       // v2
                            z, color);
}

// Draws the text with specified max dimensions relative to x and y
// Returns the bottom Y coordinate of the last line that can be used to draw the next text
int drawText(int x, int y, int z, int maxWidth, int maxHeight, uint64_t color, const char *text) {
  int curX = x;
  const BMFontChar *glyph;

  // Set alpha
  gsKit_set_primalpha(gsGlobal, GS_BLEND_BACK2FRONT, 0);
  gsKit_set_test(gsGlobal, GS_ATEST_OFF);

  int curHeight = 0;
  for (int i = 0; text[i] != '\0'; i++) {
    if (text[i] == '\n') {
      curX = x;
      curHeight += font.lineHeight;
      continue;
    }

    if (maxWidth && (curX > maxWidth)) {
      continue;
    }

    glyph = getGlyph(text[i]);
    if (glyph == NULL) {
      continue;
    }

    if (maxHeight && ((curHeight + font.lineHeight) > maxHeight)) {
      break;
    }

    drawGlyph(glyph, curX, y + curHeight, z, color);
    curX += glyph->xadvance;

    // Account for kerning if kernings are present and next char is not a null terminator
    if (glyph->kernings && (text[i + 1] != '\0')) {
      for (int i = 0; i < glyph->kerningsCount; i++) {
        if (glyph->kernings[i].secondChar == text[i + 1]) {
          curX += glyph->kernings[i].amount;
        }
      }
    }
  }

  // Reset alpha
  gsKit_set_test(gsGlobal, GS_ATEST_ON);
  gsKit_set_primalpha(gsGlobal, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);

  return (y + curHeight + font.lineHeight);
}

// Draws glowing text up to right, or without a limit if it is 0. Returns the same as drawText
int drawGlowText(int x, int y, int right, uint64_t color, uint64_t glow, const char *text) {
  float width = getLineWidth(text);
  if (right && x + width > right)
    width = right - x;
  drawGlow(x + width / 2, y + font.lineHeight / 2, width / 2 + 50, font.lineHeight * 1.4f, glow);
  for (int i = -1; i <= 1; i += 2) {
    drawText(x + i, y, 0, right, 0, TextEdgeColor, text);
    drawText(x, y + i, 0, right, 0, TextEdgeColor, text);
  }
  return drawText(x, y, 0, right, 0, color, text);
}

// Draws an entry of a menu, glowing if it is selected
int drawItem(int x, int y, int right, int selected, const char *text) {
  return selected ? drawGlowText(x, y, right, ColorSelected, GlowColor, text) : drawText(x, y, 0, right, 0, FontMainColor, text);
}

// Gets the line width for the first line in text
float getLineWidth(const char *text) {
  float lineWidth = 0;
  const BMFontChar *glyph;
  for (int i = 0; text[i] != '\0'; i++) {
    if (text[i] == '\n') {
      return lineWidth;
    }

    glyph = getGlyph(text[i]);
    if (glyph == NULL) {
      continue;
    }

    lineWidth += glyph->xadvance;
    // Account for kerning
    if (glyph->kernings && (text[i + 1] != '\0')) {
      for (int i = 0; i < glyph->kerningsCount; i++) {
        if (glyph->kernings[i].secondChar == text[i + 1]) {
          lineWidth += glyph->kernings[i].amount;
        }
      }
    }
  }
  return lineWidth;
}

// Draws the text in [x1,y1],[x2,y2] window.
// Doesn't draw the glyphs that do not fit in the set window.
// Returns the bottom Y coordinate of the last line that can be used to draw the next text.
// Use the faster drawText method if window limits are not important.
int drawTextWindow(int x1, int y1, int x2, int y2, int z, uint64_t color, uint8_t alignment, const char *text) {
  if (!x2 && !y2) {
    // If window limits are not set, use faster drawing function
    return drawText(x1, x2, z, 0, 0, color, text);
  }
  float curX = x1;
  float curY = y1;

  // Determine text height
  int maxHeight = font.lineHeight;
  for (int i = 0; text[i] != '\0'; i++) {
    if (text[i] == '\n')
      maxHeight += font.lineHeight;
  }

  // Apply vertical alignment if text fits within set y2
  if (y2) {
    if ((alignment & ALIGN_VCENTER) && (maxHeight < y2)) {
      curY += ((y2 - y1) - maxHeight) / 2;
    } else if ((alignment & ALIGN_BOTTOM) && (maxHeight < y2)) {
      curY = y2 - maxHeight;
    }
  }

  // Set alpha
  gsKit_set_primalpha(gsGlobal, GS_BLEND_BACK2FRONT, 0);
  gsKit_set_test(gsGlobal, GS_ATEST_OFF);

  // Get the width of the first line
  int lineWidth = getLineWidth(text);
  // Determine line offset according to alignment
  if (x2) {
    if (alignment & ALIGN_HCENTER) {
      curX = x1 + (((x2 - x1) - lineWidth) / 2);
    } else if (alignment & ALIGN_RIGHT) {
      curX = x2 - lineWidth;
    }
  }

  const BMFontChar *glyph;
  for (int i = 0; text[i] != '\0'; i++) {
    if (text[i] == '\n') {
      curX = x1;
      curY += font.lineHeight;
      // Get the width of the next line
      lineWidth = getLineWidth(&text[i + 1]);
      // Set line offset according to alignment
      if (x2) {
        if (alignment & ALIGN_HCENTER) {
          curX = x1 + (((x2 - x1) - lineWidth) / 2);
        } else if (alignment & ALIGN_RIGHT) {
          curX = x2 - lineWidth;
        }
      }
      continue;
    }

    glyph = getGlyph(text[i]);
    if (glyph == NULL) {
      continue;
    }

    if (y2 && ((curY + font.lineHeight) > y2)) {
      // If window bottom border has been reached, break
      break;
    }

    // Skip drawing glyph if doesn't fit in the window
    if (!((curY < y1) || (curX < x1) || (x2 && (curX + 1 >= x2)))) {
      drawGlyph(glyph, curX, curY, z, color);
    }

    curX += glyph->xadvance;
    // Account for kerning if kernings are present and next char is not a null terminator
    if (glyph->kernings && (text[i + 1] != '\0')) {
      for (int i = 0; i < glyph->kerningsCount; i++) {
        if (glyph->kernings[i].secondChar == text[i + 1]) {
          curX += glyph->kernings[i].amount;
        }
      }
    }
  }

  // Reset alpha
  gsKit_set_test(gsGlobal, GS_ATEST_ON);
  gsKit_set_primalpha(gsGlobal, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);

  return curY + font.lineHeight;
}

// Loads an RGB or RGBA PNG texture from memory into GSTEXTURE and uploads it to GS VRAM.
// Code based on gsToolkit.
int gsKit_texture_png_mem(GSGLOBAL *gsGlobal, GSTEXTURE *texture, void *buf, size_t size) {
  FILE *file = fmemopen(buf, size, "rb");
  if (file == NULL) {
    DPRINTF("ERROR: Failed to load PNG file\n");
    return -1;
  }

  png_structp png_ptr;
  png_infop info_ptr;
  png_uint_32 width, height;
  png_bytep *row_pointers;

  uint32_t sig_read = 0;
  int row, i, k = 0, j, bit_depth, color_type, interlace_type;

  png_ptr = png_create_read_struct(PNG_LIBPNG_VER_STRING, (png_voidp)NULL, NULL, NULL);

  if (!png_ptr) {
    DPRINTF("ERROR: Failed to init libpng read struct\n");
    fclose(file);
    return -1;
  }

  info_ptr = png_create_info_struct(png_ptr);

  if (!info_ptr) {
    DPRINTF("ERROR: Failed to init libpng info struct\n");
    fclose(file);
    png_destroy_read_struct(&png_ptr, (png_infopp)NULL, (png_infopp)NULL);
    return -1;
  }

  if (setjmp(png_jmpbuf(png_ptr))) {
    DPRINTF("ERROR: Failed to setup libpng long jump\n");
    png_destroy_read_struct(&png_ptr, &info_ptr, (png_infopp)NULL);
    fclose(file);
    return -1;
  }

  png_init_io(png_ptr, file);
  png_set_sig_bytes(png_ptr, sig_read);
  png_read_info(png_ptr, info_ptr);
  png_get_IHDR(png_ptr, info_ptr, &width, &height, &bit_depth, &color_type, &interlace_type, NULL, NULL);

  if (color_type != PNG_COLOR_TYPE_RGB_ALPHA && color_type != PNG_COLOR_TYPE_RGB) {
    DPRINTF("ERROR: Only RGB and RGBA textures are supported\n");
    png_destroy_read_struct(&png_ptr, &info_ptr, (png_infopp)NULL);
    fclose(file);
    return -1;
  }

  if (bit_depth == 16)
    png_set_strip_16(png_ptr);

  png_set_filler(png_ptr, 0xff, PNG_FILLER_AFTER);
  png_read_update_info(png_ptr, info_ptr);

  texture->Width = width;
  texture->Height = height;
  texture->VramClut = 0;
  texture->Clut = NULL;
  texture->PSM = color_type == PNG_COLOR_TYPE_RGB ? GS_PSM_CT24 : GS_PSM_CT32;
  texture->Filter = GS_FILTER_NEAREST;
  texture->Mem = memalign(128, gsKit_texture_size_ee(texture->Width, texture->Height, texture->PSM));

  int row_bytes = png_get_rowbytes(png_ptr, info_ptr);
  row_pointers = calloc(height, sizeof(png_bytep));
  for (row = 0; row < height; row++)
    row_pointers[row] = malloc(row_bytes);

  png_read_image(png_ptr, row_pointers);

  uint8_t *pixels = (uint8_t *)texture->Mem;

  // The filler makes RGB rows 4 bytes per pixel too
  for (i = 0; i < height; i++) {
    for (j = 0; j < width; j++) {
      pixels[k++] = row_pointers[i][4 * j];
      pixels[k++] = row_pointers[i][4 * j + 1];
      pixels[k++] = row_pointers[i][4 * j + 2];
      if (texture->PSM == GS_PSM_CT32)
        pixels[k++] = 128 - ((int)row_pointers[i][4 * j + 3] * 128 / 255);
    }
  }

  for (row = 0; row < height; row++)
    free(row_pointers[row]);

  free(row_pointers);
  png_read_end(png_ptr, NULL);
  png_destroy_read_struct(&png_ptr, &info_ptr, (png_infopp)NULL);
  fclose(file);

  // Upload texture to GS
  if (texture->Delayed)
    gsKit_setup_tbw(texture);
  else
    gsKit_TexManager_bind(gsGlobal, texture);

  return 0;
}

//
// GameID code based on https://github.com/CosmicScale/Retro-GEM-PS2-Disc-Launcher
//

static uint8_t calculateCRC(const uint8_t *data, int len) {
  uint8_t crc = 0x00;
  for (int i = 0; i < len; i++) {
    crc += data[i];
  }
  return 0x100 - crc;
}

void drawGameID(const char *gameID) {
  uint8_t data[64] = {0};
  int gidlen = strnlen(gameID, 11); // Ensure the length does not exceed 11 characters

  int dpos = 0;
  data[dpos++] = 0xA5; // detect word
  data[dpos++] = 0x00; // address offset
  dpos++;
  data[dpos++] = gidlen;

  memcpy(&data[dpos], gameID, gidlen);
  dpos += gidlen;

  data[dpos++] = 0x00;
  data[dpos++] = 0xD5; // end word
  data[dpos++] = 0x00; // padding

  int data_len = dpos;
  data[2] = calculateCRC(&data[3], data_len - 3);

  int xstart = (gsGlobal->Width / 2) - (data_len * 8);
  int ystart = gsGlobal->Height - (((gsGlobal->Height / 8) * 2) + 20);
  int height = 2;

  for (int i = 0; i < data_len; i++) {
    for (int j = 7; j >= 0; j--) {
      int x = xstart + (i * 16 + ((7 - j) * 2));
      int x1 = x + 1;
      gsKit_prim_sprite(gsGlobal, x, ystart, x1, ystart + height, 0, GS_SETREG_RGBA(0xFF, 0x00, 0xFF, 0x80));

      uint32_t color = (data[i] >> j) & 1 ? GS_SETREG_RGBA(0x00, 0xFF, 0xFF, 0x80) : GS_SETREG_RGBA(0xFF, 0xFF, 0x00, 0x80);
      gsKit_prim_sprite(gsGlobal, x1, ystart, x1 + 1, ystart + height, 0, color);
    }
  }
}
