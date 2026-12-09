#ifndef Switches_h
#define Switches_h

#include <Arduino.h>

class Switches {
	private:
		int pin;
		uint32_t hold_lim;
		uint32_t cur_hold;
		
		uint32_t hold_init = millis();
		
		bool isheld;
		
		bool pullup;
		
		bool pressed;
		
		bool previousSample = false;
		bool stableSample = false;
		bool getButtonState();
		
	public:
		Switches();
		
		Switches(int pin, uint32_t hold_lim, bool pullup);
		
		int getPin();
		bool getPullup();
		
		void primeSample();
		void sample();
		static void setCapture(bool enabled);
		static void discardPresses();
		static bool hasPendingPress();
		bool justPressed();
		bool justReleased();
		bool isHeld();
};

#endif