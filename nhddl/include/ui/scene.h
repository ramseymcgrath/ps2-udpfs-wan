#ifndef _UI_SCENE_H_
#define _UI_SCENE_H_

#include <stdint.h>

// Places the drifting lights and gives the skyline random heights. Call once the screen size is known
void initScene();

// Moves everything by one frame. Without it, each draw repeats the same picture
void stepScene();

// Triangle wave from 0 up to amplitude and back, over period frames
int pulse(int period, int amplitude);

// Fills the screen with mist and seven circling lights. They are dimmer when bright is 0, for screens full of text
void drawScene(int bright);

// Fills the screen with the splash screen's sky, towers and lights. Towers stand on floorY
void drawSkyline(int floorY);

// Replaces the random towers with one for each height, from 1 to 255. The first ones stand in front.
// Does nothing if count is 0
#define SKYLINE_MAX 60
void setSkyline(const uint8_t *heights, int count);

#endif
