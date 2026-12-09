#include "Switches.h"
#include <freertos/queue.h>

Switches::Switches() {
	this->pin = 0;
	this->pin = false;
	this->pressed = false;
	this->hold_lim = 2000;
	this->cur_hold = 0;
	this->isheld = false;
	
	pinMode(this->pin, INPUT);
	
	return;
}

Switches::Switches(int pin, uint32_t hold_lim, bool pullup) {
	this->pin = pin;
	this->pullup = pullup;
	this->pressed = false;
	this->hold_lim = hold_lim;
	this->cur_hold = 0;
	this->isheld = false;
	
	if (this->pin < 0)
		return;

  if (pullup)
  	pinMode(this->pin, INPUT_PULLUP);
  else
    pinMode(this->pin, INPUT_PULLDOWN);
	
	return;
}

int Switches::getPin() {
	return this->pin;
}

bool Switches::getPullup() {
	return this->pullup;
}

bool Switches::isHeld() {
	return this->isheld;
}

bool Switches::getButtonState() {
	if (this->pin < 0)
		return false;

	int buttonState = digitalRead(this->pin);
	
	if ((this->pullup) && (buttonState == LOW))
		return true;
	else if ((!this->pullup) && (buttonState == HIGH))
		return true;
	else
		return false;
}

// One producer (the button timer) and one consumer (the UI). Keep the order
// of taps on different buttons even if the main loop stalls on SD I/O.
static QueueHandle_t presses;

void Switches::setCapture(bool enabled) {
  static StaticQueue_t control;
  static uint8_t storage[32];
  presses = enabled ? xQueueCreateStatic(sizeof(storage), sizeof(uint8_t), storage, &control) : nullptr;
}

bool Switches::hasPendingPress() {
  return presses && uxQueueMessagesWaiting(presses);
}

void Switches::discardPresses() {
  if (presses) xQueueReset(presses);
}

void Switches::primeSample() {
  stableSample = previousSample = getButtonState();
}

void Switches::sample() {
  const bool down = getButtonState();
  if (down == previousSample && down != stableSample) {
    stableSample = down;
    if (down && presses) {
      const uint8_t key = pin;
      xQueueSend(presses, &key, 0);
    }
  }
  previousSample = down;
}

bool Switches::justPressed() {
  if (presses) {
    uint8_t key;
    return xQueuePeek(presses, &key, 0) && key == pin && xQueueReceive(presses, &key, 0);
  }
	bool btn_state = this->getButtonState();
	
	// Button was JUST pressed
	if (btn_state && !this->pressed) {
		this->hold_init = millis();
		this->pressed = btn_state;
		return true;
	}
	else if (btn_state) { // Button is STILL pressed
		// Check if button is held
		//Serial.println("cur_hold: " + (String)this->cur_hold);
		if ((millis() - this->hold_init) < this->hold_lim) {
			this->isheld = false;
		}
		else {
			this->isheld = true;
		}
		
		this->pressed = btn_state;
		return false;
	}
	else { // Button is not pressed
		this->pressed = btn_state;
		this->isheld = false;
		return false;
	}
}

bool Switches::justReleased() {
	bool btn_state = this->getButtonState();
	
	// Button was JUST released
	if (!btn_state && this->pressed) {
		this->isheld = false;
		this->pressed = btn_state;
		return true;
	}
	else { // Button is STILL released
		this->pressed = btn_state;
		return false;
	}
	
}
