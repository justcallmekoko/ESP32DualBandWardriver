#include "display.h"

//Display::Display() {
//
//}

Display::Display(SPIClass* spi, int cs, int dc, int rst)
  : _spi(spi), _cs(cs), _dc(dc), _rst(rst) {
    tft = new Adafruit_ST7735(_spi, _cs, _dc, _rst);
}

void Display::begin() {
  pinMode(TFT_BL, OUTPUT);
  
  this->ctrlBacklight(false);

  //tft.init();
  #ifndef JCMK_HOST_BOARD
    tft->initR(INITR_MINI160x80_PLUGIN);
  #else
    tft->initR(INITR_MINI160x80);
  #endif

  tft->setSPISpeed(TFT_SPI_SPEED);

  this->clearScreen();
  
  tft->setTextWrap(false);

  tft->setRotation(3);

  tft->drawBitmap(LogoX, LogoY, startupLogo, LogoWidth, LogoHeight, ST77XX_WHITE);

  this->ctrlBacklight(true);
}

void Display::drawCenteredText(String text, bool centerVertically) {
  tft->setRotation(3);  // Landscape
  tft->setTextSize(1);  // 6x8 per char
  tft->setTextColor(ST77XX_WHITE, ST77XX_BLACK);
  tft->setTextWrap(false);

  uint8_t charWidth = 6;
  uint8_t charHeight = 8;

  uint16_t textWidth = text.length() * charWidth;
  uint16_t textHeight = charHeight;

  uint16_t x = (TFT_WIDTH - textWidth) / 2;
  uint16_t y = centerVertically ? (TFT_HEIGHT - textHeight) / 2 : tft->getCursorY();

  tft->setCursor(x, y);
  tft->print(text);
}

void Display::drawUploadProgress(unsigned percent) {
  char label[5];
  snprintf(label, sizeof(label), "%3u%%", percent > 100 ? 100 : percent);
  constexpr int cellWidth = 12;  // Four opaque 2x text cells below the service name.
  constexpr int left = (TFT_WIDTH - 4 * cellWidth) / 2;
  constexpr int top = TFT_HEIGHT / 2 + SMALL_CHAR_HEIGHT;
  for (int i = 0; i < 4; ++i)
    tft->drawChar(left + i * cellWidth, top, label[i], ST77XX_WHITE, ST77XX_BLACK, 2);
}

void Display::ctrlBacklight(bool on) {
  if (on)
    digitalWrite(TFT_BL, ON);
  else
    digitalWrite(TFT_BL, OFF);
}

void Display::clearScreen() {
  tft->fillScreen(ST77XX_BLACK);
#if C_BTN >= 0
  if (adminExitHint) {
    // Keep the last row visible without moving the caller's text cursor.
    constexpr char hint[] = "Press SELECT to exit admin";
    static_assert((sizeof(hint) - 1) * 6 <= TFT_WIDTH);
    for (size_t i = 0; i < sizeof(hint) - 1; ++i)
      tft->drawChar(i * 6, TFT_HEIGHT - SMALL_CHAR_HEIGHT, hint[i], ST77XX_WHITE, ST77XX_BLACK, 1);
  }
#endif
}

void Display::main(uint32_t currentTime) {

}
