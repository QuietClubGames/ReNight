// Menu art (menu_art.cpp). ReNight makes its art as files (game_art_N.png, with --make-menu-art), so the list
// of pictures built at start-up (from ReSho 64's sprite ROMs) stays empty.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>

struct MenuArt {
    std::string name;               // fighting style
    int w = 0, h = 0;
    std::vector<uint32_t> pixels;   // 0xAARRGGBB, row by row
};

void menu_art_build(void);                    // after hw_init + video_init
const std::vector<MenuArt>& menu_art_all(void);
void menu_art_make(void);                     // --make-menu-art: before the game starts
