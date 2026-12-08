#ifndef display_h
#define display_h

#include <FS.h>
#include <LinkedList.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>
#include <functional>

#include "configs.h"
#include "assets.h"

#include "BatteryInterface.h"

extern BatteryInterface battery;

#ifdef JCMK_HOST_BOARD
  #define CYAN 0xFFE0
#else
  #define CYAN ST77XX_CYAN
#endif

class Display {
  public:
    int _cs, _dc, _rst;
    Display(SPIClass* spi, int cs, int dc, int rst);
    Adafruit_ST7735* tft;

    void begin();
    void main(uint32_t currentTime);
    bool adminExitHint = false;
    void clearScreen();
    void ctrlBacklight(bool on = true);
    void drawCenteredText(String text, bool centerVertically = false);
    void drawUploadProgress(unsigned percent);

  private:
    SPIClass* _spi;

};

#endif
