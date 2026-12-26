#include "ui/scene.h"
#include "ui/graphics.h"
#include <gsKit.h>
#include <math.h>

#define LIGHT_COUNT 14
static struct {
  float x, y, speed;
  uint8_t size;
} lights[LIGHT_COUNT];

// Slots for the towers: rows go back from the viewer
#define TOWER_COLUMNS 10
#define TOWER_ROWS (SKYLINE_MAX / TOWER_COLUMNS)
static struct {
  float offset; // From the middle of the screen, in front row pixels
  float height; // On the screen now, eases to target
  uint8_t target;
} towers[SKYLINE_MAX];

static uint32_t rngState = 0x2468ACE1;
static unsigned int animFrame;

static uint32_t nextRandom() {
  rngState = rngState * 1664525u + 1013904223u;
  return rngState >> 8;
}

void initScene() {
  for (int i = 0; i < LIGHT_COUNT; i++) {
    lights[i].x = nextRandom() % gsGlobal->Width;
    lights[i].y = nextRandom() % gsGlobal->Height;
    lights[i].size = 6 + nextRandom() % 7;
    // Bigger ones are nearer, so they move faster
    lights[i].speed = lights[i].size * 0.03f;
  }
  for (int i = 0; i < SKYLINE_MAX; i++) {
    int random = nextRandom() % 256;
    towers[i].offset = (i % TOWER_COLUMNS - (TOWER_COLUMNS - 1) / 2.0f) * 64 + (int)(nextRandom() % 24) - 12;
    towers[i].target = 16 + random * random / 280;
  }
}

void stepScene() {
  animFrame++;
  for (int i = 0; i < LIGHT_COUNT; i++) {
    lights[i].y -= lights[i].speed;
    if (lights[i].y < -lights[i].size) {
      lights[i].y = gsGlobal->Height + lights[i].size;
      lights[i].x = nextRandom() % gsGlobal->Width;
    }
  }
  for (int i = 0; i < SKYLINE_MAX; i++)
    towers[i].height += (towers[i].target - towers[i].height) * 0.1f;
}

int pulse(int period, int amplitude) {
  int t = animFrame % period;
  int half = period / 2;
  return ((t < half) ? t : period - t) * amplitude / half;
}

static void drawLights(uint8_t alpha) {
  for (int i = 0; i < LIGHT_COUNT; i++)
    drawGlow(lights[i].x, lights[i].y, lights[i].size, lights[i].size, GS_SETREG_RGBA(0x8C, 0xBE, 0xFF, alpha));
}

// Seven lights on a tilted ellipse, each with a trail that fades out behind it
static void drawOrbs(int bright) {
  static const uint8_t colors[][3] = {{120, 190, 255}, {150, 220, 255}, {110, 150, 255}, {170, 230, 255},
                                      {130, 170, 255}, {120, 220, 240}, {160, 190, 255}};
  const int count = sizeof(colors) / sizeof(colors[0]), trail = 26, period = 1800;
  float centerX = gsGlobal->Width * 0.73f, centerY = gsGlobal->Height * 0.48f;
  float power = bright ? 0.9f : 0.35f;
  for (int i = 0; i < count; i++) {
    float start = ((float)(animFrame % period) / period + (float)i / count) * 2 * (float)M_PI;
    for (int t = trail; t >= 0; t--) {
      float angle = start - t * 0.022f;
      float along = cosf(angle) * 190, across = sinf(angle);
      float x = centerX + along * 0.95f - across * 120 * 0.31f, y = centerY + along * 0.31f + across * 120 * 0.95f;
      // The lower half of the circle is nearer
      float near = 0.65f + 0.35f * across;
      float size = (t ? 9 * (1 - t / 40.0f) : 26) * near;
      int alpha = (t ? 0.22f * (1 - t / 27.0f) : 0.75f) * power * 0x80;
      drawGlow(x, y, size, size, GS_SETREG_RGBA(colors[i][0], colors[i][1], colors[i][2], alpha));
      if (!t)
        drawGlow(x, y, 8 * near, 8 * near, GS_SETREG_RGBA(0xFF, 0xFF, 0xFF, (int)(0x78 * power)));
    }
  }
}

void drawScene(int bright) {
  static const struct {
    float x, y, size;
    uint8_t r, g, b, a;
  } mist[] = {
      {0.19f, 0.20f, 240, 40, 80, 170, 0x26}, {0.67f, 0.51f, 300, 34, 92, 170, 0x2B}, {0.39f, 0.87f, 260, 50, 60, 160, 0x26},
      {0.94f, 0.13f, 220, 30, 110, 150, 0x1E}, {0.09f, 0.67f, 200, 60, 70, 170, 0x17},
  };
  drawGradient(MistTopColor, MistMiddleColor, MistBottomColor);
  for (int i = 0; i < (int)(sizeof(mist) / sizeof(mist[0])); i++) {
    // Each patch sways at its own pace
    const int period = 1500 + i * 400;
    float sway = sinf((float)(animFrame % period) / period * 2 * (float)M_PI) * 50;
    drawGlow(mist[i].x * gsGlobal->Width + sway, mist[i].y * gsGlobal->Height, mist[i].size, mist[i].size,
             GS_SETREG_RGBA(mist[i].r, mist[i].g, mist[i].b, mist[i].a));
  }
  drawOrbs(bright);
  drawLights(bright ? 0x24 : 0x10);
}

void setSkyline(const uint8_t *heights, int count) {
  if (count <= 0)
    return;
  // Hand out the slots from the middle of the front row outwards
  uint8_t taken[SKYLINE_MAX] = {0};
  for (int i = 0; i < SKYLINE_MAX; i++) {
    int slot = -1;
    float nearest = 0;
    for (int j = 0; j < SKYLINE_MAX; j++) {
      float back = j / TOWER_COLUMNS * 90;
      float distance = towers[j].offset * towers[j].offset + back * back;
      if (!taken[j] && (slot < 0 || distance < nearest)) {
        slot = j;
        nearest = distance;
      }
    }
    taken[slot] = 1;
    towers[slot].target = i < count ? heights[i] : 0;
  }
}

static uint64_t fade(int r, int g, int b, float alpha) { return GS_SETREG_RGBA(r, g, b, (int)(alpha * 0x80)); }

void drawSkyline(int floorY) {
  float width = gsGlobal->Width;
  drawGradient(SkyTopColor, SkyMiddleColor, SkyBottomColor);
  drawGlow(width / 2, floorY - 120, width * 0.55f, 300, GS_SETREG_RGBA(60, 110, 255, 0x36));

  // Back to front, so nearer towers cover the ones behind them
  for (int row = TOWER_ROWS - 1; row >= 0; row--) {
    float scale = 1 / (1 + row * 0.22f);
    float base = floorY - row * 24 * scale - (1 - scale) * 50;
    float alpha = 0.30f + 0.45f * scale;
    float w = 28 * scale, side = w * 0.35f, rise = w * 0.32f;
    for (int i = row * TOWER_COLUMNS; i < (row + 1) * TOWER_COLUMNS; i++) {
      if (towers[i].height < 1)
        continue;
      float x1 = width / 2 + towers[i].offset * scale - (w + side) / 2, x2 = x1 + w;
      float y = base - towers[i].height * 0.72f * scale;
      uint64_t top = fade(225, 243, 255, alpha + 0.15f);
      uint64_t frontTop = fade(150, 205, 255, alpha), frontBottom = fade(40, 60, 190, alpha * 0.35f);
      uint64_t sideTop = fade(60, 95, 215, alpha), sideBottom = fade(20, 30, 110, 0.12f);
      gsKit_prim_quad_gouraud(gsGlobal, x1, y, x2, y, x1, base, x2, base, 0, frontTop, frontTop, frontBottom, frontBottom);
      gsKit_prim_quad_gouraud(gsGlobal, x1 + side, y - rise, x2 + side, y - rise, x1, y, x2, y, 0, top, top, top, top);
      gsKit_prim_quad_gouraud(gsGlobal, x2, y, x2 + side, y - rise, x2, base, x2 + side, base - rise, 0, sideTop, sideTop, sideBottom, sideBottom);
    }
  }
  drawLights(0x50);
}
