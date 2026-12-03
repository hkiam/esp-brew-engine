/*
 * esp-brew-engine
 * Copyright (C) Dekien Jeroen 2024
 */
#include "brew-engine.h"

#include <cmath>
#include <cstdio>
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_task_wdt.h"
#include "esp_heap_caps.h"
#include "lwip/sockets.h"
#include "esp_app_desc.h"

using namespace std;
using json = nlohmann::json;

static const char *TAG = "BrewEngine";

namespace
{
constexpr uint8_t LCD_RS = 0x01;
constexpr uint8_t LCD_ENABLE = 0x04;
constexpr uint8_t LCD_BACKLIGHT = 0x08;
constexpr uint8_t LCD_ROW_OFFSETS[] = {0x00, 0x40, 0x14, 0x54};
}

static string getHeader(httpd_req_t *req, const char *name);

// esp http server only works with static handlers, no other option atm then to save a pointer.
BrewEngine *mainInstance;

BrewEngine::BrewEngine(SettingsManager *settingsManager)
{
	ESP_LOGI(TAG, "BrewEngine Construct");
	this->settingsManager = settingsManager;
	mainInstance = this;
}

bool BrewEngine::validOutputPin(int pin)
{
	// 0 = deaktiviert; GPIO 6-11 sind der SPI-Flash, 34-39 sind reine Eingänge
	return pin == 0 || (GPIO_IS_VALID_OUTPUT_GPIO(pin) && !(pin >= 6 && pin <= 11));
}

void BrewEngine::setHighImpedance(gpio_num_t pin)
{
	// Eingang ohne Pull-up/-down: ein SSR/Relais sieht weder high noch low aktiv (bei beiden Polaritäten aus)
	gpio_config_t config = {};
	config.pin_bit_mask = 1ULL << pin;
	config.mode = GPIO_MODE_INPUT;
	config.pull_up_en = GPIO_PULLUP_DISABLE;
	config.pull_down_en = GPIO_PULLDOWN_DISABLE;
	config.intr_type = GPIO_INTR_DISABLE;
	gpio_config(&config);
}

std::vector<safety::PinUse> BrewEngine::pinUses()
{
	using safety::PinKind;
	std::vector<safety::PinUse> uses;
	for (size_t i = 0; i < this->heaters.size(); i++)
	{
		uses.push_back({"Heater " + to_string(i + 1) + " (" + this->heaters[i]->name + ")", (int)this->heaters[i]->pinNr, PinKind::Power});
	}
	uses.push_back({"Stir", (int)this->stir_PIN, PinKind::Power});
	uses.push_back({"Buzzer", (int)this->buzzer_PIN, PinKind::Signal});
	uses.push_back({"Stir button", (int)this->stirButton_PIN, PinKind::Input});
	uses.push_back({"Schedule button", (int)this->scheduleButton_PIN, PinKind::Input});
	uses.push_back({"Next schedule button", (int)this->nextScheduleButton_PIN, PinKind::Input});
	uses.push_back({"1-Wire", (int)this->oneWire_PIN, PinKind::Bus});
	if (this->displayScl_PIN && this->displaySda_PIN)
	{
		uses.push_back({"Display SCL", (int)this->displayScl_PIN, PinKind::Bus});
		uses.push_back({"Display SDA", (int)this->displaySda_PIN, PinKind::Bus});
	}
	return uses;
}

void BrewEngine::checkPinConfiguration()
{
	auto uses = this->pinUses();
	auto report = safety::checkPins(uses);
	this->pinWarnings = report.warnings;
	for (auto &w : report.warnings)
	{
		ESP_LOGW(TAG, "Pin warning: %s", w.c_str());
	}
	if (!report.errors.empty())
	{
		// Doppelbelegung/ungeeigneter Pin: betroffene Ausgänge bleiben hochohmig, Heizen ist gesperrt
		this->configFault = "Pin configuration: " + safety::joinLines(report.errors);
		ESP_LOGE(TAG, "%s", this->configFault.c_str());
		for (size_t i = 0; i < this->heaters.size(); i++)
		{
			auto heater = this->heaters[i];
			if (safety::roleAffected(uses, uses[i].role))
			{
				heater->watt = 0;
				if (heater->pinNr > GPIO_NUM_0 && GPIO_IS_VALID_GPIO(heater->pinNr))
				{
					this->setHighImpedance(heater->pinNr);
				}
				heater->pinNr = GPIO_NUM_0;
			}
		}
		if (safety::roleAffected(uses, "Stir"))
		{
			this->stir_PIN = GPIO_NUM_0;
		}
		if (safety::roleAffected(uses, "Buzzer"))
		{
			this->buzzer_PIN = GPIO_NUM_0;
		}
		// Eingänge mit Pull-up auf einem Ausgangspin könnten ein SSR einschalten -> ebenfalls abschalten
		if (safety::roleAffected(uses, "Stir button"))
		{
			this->stirButton_PIN = GPIO_NUM_0;
		}
		if (safety::roleAffected(uses, "Schedule button"))
		{
			this->scheduleButton_PIN = GPIO_NUM_0;
		}
		if (safety::roleAffected(uses, "Next schedule button"))
		{
			this->nextScheduleButton_PIN = GPIO_NUM_0;
		}
		if (safety::roleAffected(uses, "1-Wire"))
		{
			this->oneWire_PIN = GPIO_NUM_NC;
		}
		if (safety::roleAffected(uses, "Display SCL") || safety::roleAffected(uses, "Display SDA"))
		{
			this->displayScl_PIN = GPIO_NUM_0;
			this->displaySda_PIN = GPIO_NUM_0;
		}
	}
}

void BrewEngine::initOutputPin(gpio_num_t pin)
{
	// Pegel VOR dem Umschalten auf Ausgang setzen und keine Pull-ups: kein kurzer EIN-Puls beim Booten
	gpio_set_level(pin, this->gpioLow);
	gpio_config_t config = {};
	config.pin_bit_mask = 1ULL << pin;
	config.mode = GPIO_MODE_OUTPUT;
	config.pull_up_en = GPIO_PULLUP_DISABLE;
	config.pull_down_en = GPIO_PULLDOWN_DISABLE;
	config.intr_type = GPIO_INTR_DISABLE;
	gpio_config(&config);
	gpio_set_level(pin, this->gpioLow);
}

void BrewEngine::InitOutputs()
{
	if (this->outputsInitialized)
	{
		return;
	}
	this->outputsInitialized = true;

	// read the post important settings first so when van set outputs asap.
	this->readSystemSettings();
	this->readHeaterSettings();

	if (!this->polarityConfirmed)
	{
		// Ohne bestätigte Polarität wissen wir nicht, welcher Pegel "aus" ist. Früher wurde bei leerem
		// oder gelöschtem NVS der Kconfig-Standard angenommen: bei invertierter Verdrahtung lief die
		// Heizung dann ab dem Booten auf voller Leistung. Jetzt bleiben alle Ausgänge hochohmig.
		// Pin-Prüfung trotzdem zuerst: ein Taster/I²C/1-Wire auf einem Heizerpin bekäme sonst seinen
		// Pull-up und könnte einen Treiber über den hochohmigen Pin einschalten.
		this->checkPinConfiguration();
		string pinFault = this->configFault;
		this->configFault = "Output polarity not confirmed: check 'Invert outputs' in the system settings and save them once";
		if (!pinFault.empty())
		{
			this->configFault += "; " + pinFault;
		}
		ESP_LOGE(TAG, "%s", this->configFault.c_str());
		for (auto const &heater : this->heaters)
		{
			if (heater->pinNr > GPIO_NUM_0 && validOutputPin(heater->pinNr))
			{
				this->setHighImpedance(heater->pinNr);
			}
		}
		for (gpio_num_t pin : {this->stir_PIN, this->buzzer_PIN})
		{
			if (pin > GPIO_NUM_0 && validOutputPin(pin))
			{
				this->setHighImpedance(pin);
			}
		}
		this->stir_PIN = GPIO_NUM_0;
		this->buzzer_PIN = GPIO_NUM_0;
		this->stirStatusText = "Disabled";
		this->outputsEnabled = false;
		return;
	}

	if (this->invertOutputs)
	{
		this->gpioHigh = 0;
		this->gpioLow = 1;
	}

	this->checkPinConfiguration();
	this->outputsEnabled = true;

	this->initHeaters();

	if (!this->stir_PIN)
	{
		ESP_LOGW(TAG, "StirPin is not configured!");
		this->stirStatusText = "Disabled";
	}
	else
	{
		this->initOutputPin(this->stir_PIN);
	}

	if (!this->buzzer_PIN)
	{
		ESP_LOGW(TAG, "Buzzer is not configured!");
	}
	else
	{
		this->initOutputPin(this->buzzer_PIN);
	}
}

void BrewEngine::Init()
{
	this->InitOutputs();

	// read other settings like maishschedules and pid
	this->readSettings();

	this->readTempSensorSettings();

	switch (esp_reset_reason())
	{
	case ESP_RST_POWERON: this->resetReason = "power_on"; break;
	case ESP_RST_SW: this->resetReason = "software"; break;
	case ESP_RST_PANIC: this->resetReason = "panic"; break;
	case ESP_RST_INT_WDT: this->resetReason = "int_wdt"; break;
	case ESP_RST_TASK_WDT: this->resetReason = "task_wdt"; break;
	case ESP_RST_WDT: this->resetReason = "wdt"; break;
	case ESP_RST_BROWNOUT: this->resetReason = "brownout"; break;
	case ESP_RST_DEEPSLEEP: this->resetReason = "deep_sleep"; break;
	case ESP_RST_EXT: this->resetReason = "external"; break;
	default: this->resetReason = "unknown"; break;
	}
	this->tempLog.reserve(); // fester Speicher, kein Wachsen während des Laufs
	this->readRunState();
	if (this->resetReason != "power_on" && this->resetReason != "software")
	{
		this->logEvent("system", "Restart after " + this->resetReason);
	}

	this->initOneWire();

	this->detectOnewireTemperatureSensors();

	this->initMqtt();

	this->run = true;
	this->initButtons();
	this->initDisplay();

	xTaskCreate(&this->readLoop, "readloop_task", 8192, this, 5, NULL);

	this->server = this->startWebserver();

	if (!this->resumeInfo.is_null())
	{
		// unterbrochener Lauf: nicht selbst heizen, aber auf sich aufmerksam machen
		std::lock_guard<std::recursive_mutex> lock(this->stateMutex);
		this->raiseEvent("notification", "Interrupted run", "The device restarted during a run (" + this->resetReason + "). Resume or discard it.", true, 3);
	}
}

void BrewEngine::initHeaters()
{
	for (auto const &heater : this->heaters)
	{
		if (heater->pinNr == GPIO_NUM_0 || !validOutputPin(heater->pinNr))
		{
			// GPIO0 ist ein Strapping-Pin und gilt (wie bei HEAT2/STIR) als "deaktiviert"
			ESP_LOGW(TAG, "Heater %s has no valid output pin (GPIO%d), ignoring it", heater->name.c_str(), heater->pinNr);
			heater->watt = 0;
			continue;
		}
		if (heater->watt == 0)
		{
			ESP_LOGW(TAG, "Heater %s has 0 Watt configured and will not be used!", heater->name.c_str());
		}

		ESP_LOGI(TAG, "Heater %s Configured", heater->name.c_str());
		if (this->outputsEnabled)
		{
			this->initOutputPin(heater->pinNr);
		}
		else
		{
			this->setHighImpedance(heater->pinNr); // Polarität unbestätigt: hochohmig lassen
		}
	}
}

esp_err_t BrewEngine::displayWriteByte(uint8_t value, bool data)
{
	uint8_t mode = LCD_BACKLIGHT | (data ? LCD_RS : 0);
	uint8_t high = (value & 0xF0) | mode;
	uint8_t low = ((value << 4) & 0xF0) | mode;
	uint8_t sequence[] = {
		high,
		(uint8_t)(high | LCD_ENABLE),
		high,
		low,
		(uint8_t)(low | LCD_ENABLE),
		low,
	};

	return esp_lcd_panel_io_tx_param(this->displayIo, -1, sequence, sizeof(sequence));
}

esp_err_t BrewEngine::displayWriteLine(uint8_t row, const char *text)
{
	if (row >= 4)
	{
		return ESP_ERR_INVALID_ARG;
	}

	esp_err_t err = this->displayWriteByte(0x80 | LCD_ROW_OFFSETS[row], false);
	bool padding = false;
	for (size_t column = 0; err == ESP_OK && column < 20; column++)
	{
		if (!padding && text[column] == '\0')
		{
			padding = true;
		}
		uint8_t character = padding ? ' ' : (uint8_t)text[column];
		err = this->displayWriteByte(character, true);
	}
	return err;
}

void BrewEngine::initDisplay()
{
	if (!this->displayScl_PIN || !this->displaySda_PIN)
	{
		ESP_LOGI(TAG, "Display is disabled");
		return;
	}

	i2c_master_bus_config_t busConfig = {};
	busConfig.i2c_port = I2C_NUM_0;
	busConfig.sda_io_num = this->displaySda_PIN;
	busConfig.scl_io_num = this->displayScl_PIN;
	busConfig.clk_source = I2C_CLK_SRC_DEFAULT;
	busConfig.glitch_ignore_cnt = 7;
	busConfig.flags.enable_internal_pullup = true;

	esp_err_t err = i2c_new_master_bus(&busConfig, &this->displayBus);
	if (err != ESP_OK)
	{
		ESP_LOGE(TAG, "Could not initialize display I2C bus: %s", esp_err_to_name(err));
		return;
	}

	esp_lcd_panel_io_i2c_config_t ioConfig = {};
	ioConfig.dev_addr = this->displayAddress;
	ioConfig.control_phase_bytes = 1;
	ioConfig.dc_bit_offset = 0;
	ioConfig.lcd_cmd_bits = 8;
	ioConfig.lcd_param_bits = 8;
	ioConfig.flags.disable_control_phase = true;
	ioConfig.scl_speed_hz = 100000;

	err = esp_lcd_new_panel_io_i2c(this->displayBus, &ioConfig, &this->displayIo);
	if (err != ESP_OK)
	{
		ESP_LOGE(TAG, "Could not initialize display at 0x%02X: %s", this->displayAddress, esp_err_to_name(err));
		i2c_del_master_bus(this->displayBus);
		this->displayBus = NULL;
		return;
	}

	// HD44780 4-bit initialization through the common PCF8574 backpack mapping.
	esp_rom_delay_us(50000);
	uint8_t initSequence[] = {0x30, 0x30, 0x30, 0x20};
	for (uint8_t nibble : initSequence)
	{
		uint8_t sequence[] = {
			(uint8_t)(nibble | LCD_BACKLIGHT),
			(uint8_t)(nibble | LCD_BACKLIGHT | LCD_ENABLE),
			(uint8_t)(nibble | LCD_BACKLIGHT),
		};
		err = esp_lcd_panel_io_tx_param(this->displayIo, -1, sequence, sizeof(sequence));
		if (err != ESP_OK)
		{
			break;
		}
		esp_rom_delay_us(5000);
	}

	if (err == ESP_OK) err = this->displayWriteByte(0x28, false); // 4-bit, 2-line font (also used by 20x4)
	if (err == ESP_OK) err = this->displayWriteByte(0x08, false); // display off
	if (err == ESP_OK) err = this->displayWriteByte(0x01, false); // clear
	esp_rom_delay_us(2000);
	if (err == ESP_OK) err = this->displayWriteByte(0x06, false); // increment cursor
	if (err == ESP_OK) err = this->displayWriteByte(0x0C, false); // display on, cursor off

	if (err != ESP_OK)
	{
		ESP_LOGE(TAG, "Could not configure display at 0x%02X: %s", this->displayAddress, esp_err_to_name(err));
		esp_lcd_panel_io_del(this->displayIo);
		i2c_del_master_bus(this->displayBus);
		this->displayIo = NULL;
		this->displayBus = NULL;
		return;
	}

	ESP_LOGI(TAG, "2004 display initialized at I2C address 0x%02X", this->displayAddress);
	xTaskCreate(&this->displayLoop, "display_task", 3072, this, 4, NULL);
}

void BrewEngine::displayLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;
	char oneLine[21];
	char twoLine[21];
	char threeLine[21];
	char fourLine[21];

	while (instance->run)
	{
		char scale;
		float current, target;
		unsigned int output;
		string stirText, scheduleText, externalText;
		bool fault, running;
		{
			// Werte werden von anderen Tasks geändert -> Kopie unter Lock
			std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
			scale = instance->temperatureScale == Fahrenheit ? 'F' : 'C';
			current = std::isfinite(instance->temperature) ? instance->temperature : 0.0f;
			target = std::isfinite(instance->targetTemperature) ? instance->targetTemperature : 0.0f;
			output = instance->pidOutput;
			stirText = instance->stirStatusText;
			scheduleText = instance->selectedMashScheduleName;
			fault = instance->sensorFault;
			running = instance->controlRun;
		}
		if (instance->ExternalStatusText)
		{
			externalText = instance->ExternalStatusText();
		}
		const char *state = fault ? "SENSOR!" : (running ? "Running" : "Stopped");
		snprintf(oneLine, sizeof(oneLine), "%-7.7s   Set %3.1f%c", state, target, /*(char)0xDF,*/ scale);
		snprintf(twoLine, sizeof(twoLine), "Out:%4u%% Act %3.1f%c", output, current, /*(char)0xDF,*/ scale);
		snprintf(threeLine, sizeof(threeLine), "Stir: %-14.14s", stirText.c_str());
		if (!externalText.empty())
		{
			snprintf(fourLine, sizeof(fourLine), "%-20.20s", externalText.c_str());
		}
		else
		{
			snprintf(fourLine, sizeof(fourLine), "Schd: %-14.14s", scheduleText.c_str());
		}

		if (instance->displayWriteLine(0, oneLine) != ESP_OK ||
			instance->displayWriteLine(1, twoLine) != ESP_OK ||
			instance->displayWriteLine(2, threeLine) != ESP_OK ||
			instance->displayWriteLine(3, fourLine) != ESP_OK)
		{
			ESP_LOGW(TAG, "Failed to update display");
		}

		instance->noteStack("display");
		vTaskDelay(pdMS_TO_TICKS(1000));
	}

	vTaskDelete(NULL);
}

void BrewEngine::initButtons()
{
	uint64_t pinMask = 0;
	if (this->stirButton_PIN > GPIO_NUM_0 && this->stirButton_PIN == this->scheduleButton_PIN)
	{
		ESP_LOGE(TAG, "Stir and schedule buttons use the same GPIO%d; disabling the schedule button",
			this->scheduleButton_PIN);
		this->scheduleButton_PIN = GPIO_NUM_NC;
	}
	if (this->nextScheduleButton_PIN > GPIO_NUM_0 &&
		(this->nextScheduleButton_PIN == this->stirButton_PIN || this->nextScheduleButton_PIN == this->scheduleButton_PIN))
	{
		ESP_LOGE(TAG, "Next-schedule button duplicates another button on GPIO%d; disabling it",
			this->nextScheduleButton_PIN);
		this->nextScheduleButton_PIN = GPIO_NUM_NC;
	}
	auto addButton = [&pinMask](gpio_num_t &pin, const char *name)
	{
		if (pin == GPIO_NUM_0)
		{
			return;
		}
		if (!GPIO_IS_VALID_GPIO(pin) || pin > GPIO_NUM_33)
		{
			ESP_LOGE(TAG, "%s button GPIO%d is invalid; disabling it", name, pin);
			pin = GPIO_NUM_NC;
			return;
		}
		pinMask |= 1ULL << pin;
	};

	addButton(this->stirButton_PIN, "Stir");
	addButton(this->scheduleButton_PIN, "Schedule");
	addButton(this->nextScheduleButton_PIN, "Next-schedule");
	if (pinMask == 0)
	{
		ESP_LOGI(TAG, "Button inputs are disabled");
		return;
	}

	gpio_config_t config = {};
	config.pin_bit_mask = pinMask;
	config.mode = GPIO_MODE_INPUT;
	config.pull_up_en = GPIO_PULLUP_ENABLE;
	config.pull_down_en = GPIO_PULLDOWN_DISABLE;
	config.intr_type = GPIO_INTR_DISABLE;
	esp_err_t err = gpio_config(&config);
	if (err != ESP_OK)
	{
		ESP_LOGE(TAG, "Could not initialize button inputs: %s", esp_err_to_name(err));
		return;
	}

	ESP_LOGI(TAG, "Button inputs initialized (stir GPIO%d, schedule GPIO%d, next schedule GPIO%d)",
		this->stirButton_PIN, this->scheduleButton_PIN, this->nextScheduleButton_PIN);
	xTaskCreate(&this->buttonLoop, "button_task", 8192, this, 4, NULL); // start() -> loadSchedule braucht Stack
}

void BrewEngine::buttonLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;
	struct ButtonState
	{
		gpio_num_t pin;
		bool candidatePressed = false;
		bool stablePressed = false;
		uint8_t stableSamples = 0;
		bool released = false;   // Flanke "losgelassen" im letzten Durchlauf
		uint32_t heldTicks = 0;  // Dauer des aktuellen Drucks in 20-ms-Schritten
		bool longHandled = false;
	};

	ButtonState stirButton = {instance->stirButton_PIN};
	ButtonState scheduleButton = {instance->scheduleButton_PIN};
	ButtonState nextScheduleButton = {instance->nextScheduleButton_PIN};

	auto pressed = [](ButtonState &button)
	{
		if (button.pin <= GPIO_NUM_0)
		{
			return false;
		}

		bool currentPressed = gpio_get_level(button.pin) == 0;
		if (currentPressed != button.candidatePressed)
		{
			button.candidatePressed = currentPressed;
			button.stableSamples = 1;
		}
		else if (button.stableSamples < 3)
		{
			button.stableSamples++;
		}

		button.released = false;
		if (button.stableSamples >= 3 && button.stablePressed != button.candidatePressed)
		{
			button.stablePressed = button.candidatePressed;
			button.released = !button.stablePressed;
			if (button.stablePressed)
			{
				button.heldTicks = 0;
				button.longHandled = false;
			}
			return button.stablePressed;
		}
		if (button.stablePressed)
		{
			button.heldTicks++;
		}
		return false;
	};
	constexpr uint32_t kLongPressTicks = 2000 / 20; // 2 s

	while (instance->run)
	{
		if (pressed(stirButton))
		{
			std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
			if (instance->stirRun)
			{
				ESP_LOGI(TAG, "Stir stopped by button");
				instance->stopStir();
			}
			else
			{
				ESP_LOGI(TAG, "Stir started by button");
				json stirConfig = {
					{"max", instance->stirTimeSpan},
					{"intervalStart", instance->stirIntervalStart},
					{"intervalStop", instance->stirIntervalStop},
				};
				instance->startStir(stirConfig);
			}
		}

		// Plan-Taster:
		//  - langer Druck (2 s): läuft etwas -> Stop (auch während einer App-Session, Not-Aus am Gerät);
		//    sonst Start des gewählten Plans. Früher startete/stoppte schon ein kurzer Druck, ein
		//    versehentliches Antippen beendete so einen laufenden Sud.
		//  - kurzer Druck: wartende Bestätigung erteilen, sonst Hinweise/Störung quittieren;
		//    in einer App-Session wirkt er wie SET am G30.
		pressed(scheduleButton);
		bool appSession = false;
		{
			std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
			appSession = instance->extActive && instance->extApplied.session && instance->PressSetCallback;
		}
		if (scheduleButton.stablePressed && !scheduleButton.longHandled && scheduleButton.heldTicks >= kLongPressTicks)
		{
			scheduleButton.longHandled = true;
			std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
			// während einer App-Session (auch ohne laufende Regelung, z. B. verzögerter Start oder
			// Rast ohne Heizung) beendet der lange Druck die Session, statt einen Web-Plan zu starten
			if (instance->controlRun || instance->extActive)
			{
				ESP_LOGW(TAG, "Stop by long press");
				instance->stopUnlocked();
				instance->logEvent("stop", "Stopped by button");
				instance->Beep(2);
			}
			else if (instance->selectedMashScheduleName.empty())
			{
				ESP_LOGW(TAG, "No schedule selected; ignoring long press");
				instance->Beep(3);
			}
			else
			{
				ESP_LOGI(TAG, "Schedule started by button");
				string error;
				if (!instance->start(&error))
				{
					instance->logEvent("error", "Start by button refused: " + error);
					instance->Beep(3);
				}
			}
		}
		if (scheduleButton.released && !scheduleButton.longHandled)
		{
			if (appSession)
			{
				ESP_LOGI(TAG, "SET pressed by button");
				instance->PressSetCallback();
			}
			else
			{
				std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
				if (instance->awaitingConfirm.has_value())
				{
					ESP_LOGI(TAG, "Confirmed by button");
					instance->confirm(std::nullopt);
				}
				else
				{
					if (instance->notifyLog.oldestOpen())
					{
						instance->notifyLog.ack(instance->notifyLog.seq());
					}
					if (!instance->faultAcked)
					{
						instance->faultAcked = true;
						instance->logEvent("fault", "Fault acknowledged by button");
						if (!instance->controlRun && (instance->statusText == "Fault" || instance->statusText == "Overtemperature"))
						{
							instance->statusText = instance->resumeInfo.is_null() ? "Idle" : "Resumable";
						}
					}
				}
			}
		}

		if (pressed(nextScheduleButton))
		{
			std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
			if (instance->controlRun)
			{
				ESP_LOGW(TAG, "Schedule is running; ignoring next-schedule button");
			}
			else if (instance->mashSchedules.empty())
			{
				ESP_LOGW(TAG, "No mash schedules are available; ignoring next-schedule button");
			}
			else
			{
				auto schedule = instance->mashSchedules.find(instance->selectedMashScheduleName);
				if (schedule == instance->mashSchedules.end() || ++schedule == instance->mashSchedules.end())
				{
					schedule = instance->mashSchedules.begin();
				}
				instance->selectedMashScheduleName = schedule->first;
				ESP_LOGI(TAG, "Selected mash schedule: %s", instance->selectedMashScheduleName.c_str());
			}
		}

		instance->noteStack("button");
		vTaskDelay(pdMS_TO_TICKS(20));
	}

	vTaskDelete(NULL);
}

void BrewEngine::readSystemSettings()
{
	ESP_LOGI(TAG, "Reading System Settings");

	// io settings
	this->oneWire_PIN = (gpio_num_t)this->settingsManager->Read("onewirePin", (uint16_t)CONFIG_ONEWIRE);
	this->displayScl_PIN = (gpio_num_t)this->settingsManager->Read("displaySclPin", (uint16_t)CONFIG_DISPLAY_SCL);
	this->displaySda_PIN = (gpio_num_t)this->settingsManager->Read("displaySdaPin", (uint16_t)CONFIG_DISPLAY_SDA);
	this->displayAddress = this->settingsManager->Read("displayAddr", (uint8_t)CONFIG_DISPLAY_ADDRESS);
	this->stir_PIN = (gpio_num_t)this->settingsManager->Read("stirPin", (uint16_t)CONFIG_STIR);
	this->stirButton_PIN = (gpio_num_t)this->settingsManager->Read("stirButtonPin", (uint16_t)CONFIG_STIR_BUTTON);
	this->scheduleButton_PIN = (gpio_num_t)this->settingsManager->Read("schedButtonPin", (uint16_t)CONFIG_SCHEDULE_BUTTON);
	this->nextScheduleButton_PIN = (gpio_num_t)this->settingsManager->Read("nextSchedBtnPin", (uint16_t)CONFIG_NEXT_SCHEDULE_BUTTON);
	this->buzzer_PIN = (gpio_num_t)this->settingsManager->Read("buzzerPin", (uint16_t)CONFIG_BUZZER);
	this->buzzerTime = this->settingsManager->Read("buzzerTime", (uint8_t)2);

	bool configInvertOutputs = false;
// is there a cleaner way to do this?, config to bool doesn't seem to work properly
#if defined(CONFIG_InvertOutputs)
	configInvertOutputs = true;
#endif
	// Polarität gilt nur als bekannt, wenn sie einmal bewusst gespeichert wurde ("outPolConf").
	// Früher wurde beim ersten Lesen der Kconfig-Standard ins NVS geschrieben und galt danach als
	// eingestellt; nach einem NVS-Fehler oder Werksreset konnte so "aus" zu "voll an" werden.
	this->polarityConfirmed = this->settingsManager->IsOpen() && this->settingsManager->Exists("outPolConf") &&
							  this->settingsManager->Exists("invertOutputs");
	this->invertOutputs = this->polarityConfirmed ? this->settingsManager->Read("invertOutputs", configInvertOutputs) : configInvertOutputs;

	this->appHeatAllowed = this->settingsManager->Read("appHeat", false);
	this->heatRequiresPump = this->settingsManager->Read("heatReqPump", false);
	this->apiPin = this->settingsManager->Read("apiPin", (string) "");
	if (!this->apiPin.empty() && (this->apiPin.size() < 4 || this->apiPin.size() > 8 ||
								  !std::all_of(this->apiPin.begin(), this->apiPin.end(), [](char c)
											   { return c >= '0' && c <= '9'; })))
	{
		ESP_LOGE(TAG, "Stored API PIN is invalid, ignoring it");
		this->apiPin.clear();
	}
	this->acceptDefaultApPassword = this->settingsManager->Read("acceptDefAp", false);

	// mqtt
	this->mqttUri = this->settingsManager->Read("mqttUri", (string)CONFIG_MQTT_URI);

	// temperature scale
	uint8_t defaultConfigScale = 0; // default to Celsius
#if defined(CONFIG_SCALE_FAHRENHEIT)
	defaultConfigScale = Fahrenheit;
#endif

	this->temperatureScale = (TemperatureScale)this->settingsManager->Read("tempScale", defaultConfigScale);
	if (!this->settingsManager->Exists("tempScale"))
	{
		// einmalig festschreiben: Pläne sind in dieser Einheit gespeichert. Ein späteres Firmware-Build
		// mit anderem Standard (CONFIG_SCALE_FAHRENHEIT) würde sonst die Einheit still wechseln.
		this->settingsManager->Write("tempScale", (uint8_t)this->temperatureScale);
	}

	ESP_LOGI(TAG, "Reading System Settings Done");
}

string BrewEngine::saveSystemSettingsJson(json config)
{
	ESP_LOGI(TAG, "Saving System Settings");

	// Erst alles prüfen, dann schreiben. Früher wurden Pins einzeln übernommen: ein Heizer auf dem
	// Summer-Pin oder zwei Taster auf einem Eingang ließen sich speichern.
	auto pinField = [&](const char *key, int current) -> int
	{
		return config.contains(key) && config[key].is_number_integer() ? config[key].get<int>() : current;
	};
	int oneWire = pinField("onewirePin", this->settingsManager->Read("onewirePin", (uint16_t)CONFIG_ONEWIRE));
	int scl = pinField("displaySclPin", this->settingsManager->Read("displaySclPin", (uint16_t)CONFIG_DISPLAY_SCL));
	int sda = pinField("displaySdaPin", this->settingsManager->Read("displaySdaPin", (uint16_t)CONFIG_DISPLAY_SDA));
	int stir = pinField("stirPin", this->settingsManager->Read("stirPin", (uint16_t)CONFIG_STIR));
	int stirButton = pinField("stirButtonPin", this->settingsManager->Read("stirButtonPin", (uint16_t)CONFIG_STIR_BUTTON));
	int schedButton = pinField("scheduleButtonPin", this->settingsManager->Read("schedButtonPin", (uint16_t)CONFIG_SCHEDULE_BUTTON));
	int nextButton = pinField("nextScheduleButtonPin", this->settingsManager->Read("nextSchedBtnPin", (uint16_t)CONFIG_NEXT_SCHEDULE_BUTTON));
	int buzzer = pinField("buzzerPin", this->settingsManager->Read("buzzerPin", (uint16_t)CONFIG_BUZZER));

	using safety::PinKind;
	std::vector<safety::PinUse> uses;
	for (size_t i = 0; i < this->heaters.size(); i++)
	{
		uses.push_back({"Heater " + to_string(i + 1) + " (" + this->heaters[i]->name + ")", (int)this->heaters[i]->pinNr, PinKind::Power});
	}
	uses.push_back({"Stir", stir, PinKind::Power});
	uses.push_back({"Buzzer", buzzer, PinKind::Signal});
	uses.push_back({"Stir button", stirButton, PinKind::Input});
	uses.push_back({"Schedule button", schedButton, PinKind::Input});
	uses.push_back({"Next schedule button", nextButton, PinKind::Input});
	uses.push_back({"1-Wire", oneWire, PinKind::Bus});
	if (scl && sda)
	{
		uses.push_back({"Display SCL", scl, PinKind::Bus});
		uses.push_back({"Display SDA", sda, PinKind::Bus});
	}
	auto report = safety::checkPins(uses);
	if (oneWire == 0)
	{
		report.errors.push_back("1-Wire: a pin is required");
	}
	bool requiresPump = config.contains("heatRequiresPump") && config["heatRequiresPump"].is_boolean() ? config["heatRequiresPump"].get<bool>() : this->heatRequiresPump;
	if (requiresPump && stir == 0)
	{
		report.errors.push_back("heatRequiresPump needs a stir/pump pin");
	}
	if (!report.errors.empty())
	{
		return safety::joinLines(report.errors);
	}

	string pinValue;
	bool pinChange = false;
	if (config.contains("apiPin") && config["apiPin"].is_string())
	{
		pinValue = config["apiPin"].get<string>();
		if (pinValue != "********")
		{
			bool digits = std::all_of(pinValue.begin(), pinValue.end(), [](char c)
									  { return c >= '0' && c <= '9'; });
			if (!pinValue.empty() && (pinValue.size() < 4 || pinValue.size() > 8 || !digits))
			{
				return "apiPin must be 4-8 digits";
			}
			pinChange = true;
		}
	}
	if (config.contains("displayAddress") && config["displayAddress"].is_number_unsigned())
	{
		uint64_t address = config["displayAddress"].get<uint64_t>();
		if (address < 0x08 || address > 0x77)
		{
			return "displayAddress must be 0x08-0x77";
		}
	}
	if (config.contains("temperatureScale") && !config["temperatureScale"].is_null())
	{
		// erst als double prüfen: (uint8_t)256 war früher 0 = Celsius
		double v = config["temperatureScale"].is_number() ? config["temperatureScale"].get<double>() : -1;
		if (v != 0 && v != 1)
		{
			return "temperatureScale must be 0 (Celsius) or 1 (Fahrenheit)";
		}
	}
	if (config.contains("temperatureScale") && config["temperatureScale"].is_number() && (uint8_t)config["temperatureScale"].get<double>() != this->temperatureScale && (this->controlRun || !this->resumeInfo.is_null()))
	{
		// Ein Wechsel C/F während des Betriebs würde Soll- und Istwerte in verschiedenen Einheiten mischen
		return "Temperature scale cannot be changed while running or while a run can be resumed";
	}

	// ---- übernehmen
	this->settingsManager->Write("onewirePin", (uint16_t)oneWire);
	this->settingsManager->Write("displaySclPin", (uint16_t)scl);
	this->settingsManager->Write("displaySdaPin", (uint16_t)sda);
	this->settingsManager->Write("stirButtonPin", (uint16_t)stirButton);
	this->settingsManager->Write("schedButtonPin", (uint16_t)schedButton);
	this->settingsManager->Write("nextSchedBtnPin", (uint16_t)nextButton);
	// Pins wirken erst nach dem Neustart (Ein-/Ausgänge werden beim Booten eingerichtet)

	if (config.contains("displayAddress") && config["displayAddress"].is_number_unsigned())
	{
		this->settingsManager->Write("displayAddr", (uint8_t)config["displayAddress"]);
	}
	if ((int)this->settingsManager->Read("stirPin", (uint16_t)CONFIG_STIR) != stir)
	{
		this->settingsManager->Write("stirPin", (uint16_t)stir);
		// alten Ausgang sicher abschalten (Review #30); der neue Pin wird erst nach dem Neustart initialisiert
		if (this->stirRun)
		{
			this->stopStir();
			this->extStirOwned = false;
		}
		if (this->stir_PIN)
		{
			gpio_set_level(this->stir_PIN, this->gpioLow);
		}
		this->stir_PIN = (gpio_num_t)0; // bis zum Neustart kein Rührwerk
	}
	if ((int)this->settingsManager->Read("buzzerPin", (uint16_t)CONFIG_BUZZER) != buzzer)
	{
		this->settingsManager->Write("buzzerPin", (uint16_t)buzzer);
		if (this->buzzer_PIN > 0)
		{
			gpio_set_level(this->buzzer_PIN, this->gpioLow);
		}
		this->buzzer_PIN = (gpio_num_t)0; // neuer Pin ist erst nach dem Neustart initialisiert
	}
	if (!config["buzzerTime"].is_null() && config["buzzerTime"].is_number())
	{
		uint8_t buzzerTime = (uint8_t)std::clamp(config["buzzerTime"].get<double>(), 1.0, 10.0);
		this->settingsManager->Write("buzzerTime", buzzerTime);
		this->buzzerTime = buzzerTime;
	}
	if (config.contains("invertOutputs") && config["invertOutputs"].is_boolean())
	{
		// Nur mit ausdrücklicher Bestätigung (confirmOutputPolarity: true). Früher galt jedes Speichern
		// der Systemeinstellungen (z. B. "Risiko akzeptieren" beim AP-Passwort) als Bestätigung, auch
		// wenn nur der ungeprüfte Standard mitgeschickt wurde. Wirkt erst nach dem Neustart.
		bool confirmed = config.contains("confirmOutputPolarity") && config["confirmOutputPolarity"].is_boolean() &&
						 config["confirmOutputPolarity"].get<bool>();
		if (confirmed)
		{
			this->settingsManager->Write("invertOutputs", (bool)config["invertOutputs"]);
			this->settingsManager->Write("outPolConf", (uint8_t)1);
			this->logEvent("settings", string("Output polarity confirmed: ") + (config["invertOutputs"].get<bool>() ? "inverted" : "normal") + " (after restart)");
		}
		else
		{
			ESP_LOGW(TAG, "invertOutputs ignored without confirmOutputPolarity");
		}
	}
	if (!config["mqttUri"].is_null() && config["mqttUri"].is_string())
	{
		this->settingsManager->Write("mqttUri", (string)config["mqttUri"]);
		this->mqttUri = config["mqttUri"];
	}
	if (config.contains("temperatureScale") && config["temperatureScale"].is_number())
	{
		uint8_t scale = (uint8_t)config["temperatureScale"].get<double>(); // oben auf 0/1 geprüft
		if (scale != this->temperatureScale)
		{
			this->convertTemperatureScale((TemperatureScale)scale);
		}
		this->settingsManager->Write("tempScale", scale); // key is limited to x chars so we shorten it
		this->temperatureScale = (TemperatureScale)scale;
	}
	if (config.contains("appHeatAllowed") && config["appHeatAllowed"].is_boolean())
	{
		this->appHeatAllowed = config["appHeatAllowed"];
		this->settingsManager->Write("appHeat", this->appHeatAllowed);
	}
	if (config.contains("heatRequiresPump") && config["heatRequiresPump"].is_boolean())
	{
		this->heatRequiresPump = config["heatRequiresPump"];
		this->settingsManager->Write("heatReqPump", this->heatRequiresPump);
	}
	if (config.contains("acceptDefaultApPassword") && config["acceptDefaultApPassword"].is_boolean())
	{
		this->acceptDefaultApPassword = config["acceptDefaultApPassword"];
		this->settingsManager->Write("acceptDefAp", this->acceptDefaultApPassword);
	}
	if (pinChange)
	{
		std::lock_guard<std::mutex> apiLock(this->apiMutex);
		this->apiPin = pinValue;
		this->settingsManager->Write("apiPin", pinValue);
		this->pinGuards.clear();
		this->pinGlobalLockedUntilUs = 0;
		this->pinFailCount = 0;
	}

	ESP_LOGI(TAG, "Saving System Settings Done");
	return "";
}

void BrewEngine::readSettings()
{
	ESP_LOGI(TAG, "Reading Settings");

	vector<uint8_t> empty = json::to_msgpack(json::array({}));
	vector<uint8_t> serialized = this->settingsManager->Read("mashschedules", empty);

	json jSchedules = json::from_msgpack(serialized, true, false); // ungültige Daten -> discarded statt Exception
	if (!jSchedules.is_array())
	{
		ESP_LOGE(TAG, "Stored mash schedules are invalid, using defaults");
		jSchedules = json::array({});
	}

	if (jSchedules.empty())
	{
		ESP_LOGI(TAG, "Adding Default Mash Schedules");
		this->addDefaultMash();
		this->saveMashSchedules();
	}
	else
	{
		for (const auto &el : jSchedules.items())
		{
			auto schedule = new MashSchedule();
			try
			{
				schedule->from_json(el.value());
			}
			catch (const std::exception &e)
			{
				ESP_LOGE(TAG, "Skipping invalid stored mash schedule: %s", e.what());
				delete schedule;
				continue;
			}

			auto existing = this->mashSchedules.find(schedule->name);
			if (existing != this->mashSchedules.end())
			{
				delete existing->second;
			}
			this->mashSchedules.insert_or_assign(schedule->name, schedule);
		}
	}

	// we save and load pid doubles as unit16 becease nvs doesnt' have double support, and we are happy with only 1 decimal
	uint16_t pint = this->settingsManager->Read("kP", (uint16_t)(this->mashkP * 10));
	uint16_t iint = this->settingsManager->Read("kI", (uint16_t)(this->mashkI * 10));
	uint16_t dint = this->settingsManager->Read("kD", (uint16_t)(this->mashkD * 10));

	this->mashkP = (double)pint / 10;
	this->mashkI = (double)iint / 10;
	this->mashkD = (double)dint / 10;

	uint16_t bpint = this->settingsManager->Read("boilkP", (uint16_t)(this->boilkP * 10));
	uint16_t biint = this->settingsManager->Read("boilkI", (uint16_t)(this->boilkI * 10));
	uint16_t bdint = this->settingsManager->Read("boilkD", (uint16_t)(this->boilkD * 10));

	this->boilkP = (double)bpint / 10;
	this->boilkI = (double)biint / 10;
	this->boilkD = (double)bdint / 10;

	this->pidLoopTime = this->settingsManager->Read("pidLoopTime", (uint16_t)CONFIG_PID_LOOPTIME);
	this->stepInterval = this->settingsManager->Read("stepInterval", (uint16_t)CONFIG_PID_LOOPTIME); // we use same as pidloop time

	this->boostModeUntil = this->settingsManager->Read("boostModeUntil", (uint8_t)this->boostModeUntil);

	// alte/fehlerhafte Werte (0 -> Division durch 0 bzw. Endlosschleife ohne Delay) korrigieren
	this->pidLoopTime = std::clamp<uint16_t>(this->pidLoopTime, 5, 600);
	this->stepInterval = std::clamp<uint16_t>(this->stepInterval, 10, 3600);
	this->boostModeUntil = std::min<uint8_t>(this->boostModeUntil, 100);

	this->boilTemperatureC = std::clamp<float>(this->settingsManager->Read("boilTemp10", (uint16_t)1000) / 10.0f, 80.0f, 105.0f);
	this->boilPowerPercent = std::clamp<uint8_t>(this->settingsManager->Read("boilPower", (uint8_t)100), 10, 100);

	this->boostOffsetK = std::clamp<uint8_t>(this->settingsManager->Read("boostOffK", (uint8_t)8), 1, 30);
	this->maxBoilMinutes = std::clamp<uint16_t>(this->settingsManager->Read("maxBoilMin", (uint16_t)150), 30, 600);
	this->maxRunHours = std::clamp<uint8_t>(this->settingsManager->Read("maxRunHours", (uint8_t)6), 1, 24);
	this->maxOvertimeMinutes = std::clamp<uint16_t>(this->settingsManager->Read("maxOvertime", (uint16_t)180), 10, 600);
	this->kettleVolumeL = std::min<uint16_t>(this->settingsManager->Read("kettleVolL", (uint16_t)0), 500);
}

void BrewEngine::setMashSchedule(const json &jSchedule, bool persist)
{
	auto newMash = new MashSchedule();
	try
	{
		newMash->from_json(jSchedule);
		if (newMash->name.empty())
		{
			throw std::invalid_argument("schedule name is empty");
		}
		string invalid = this->validateSchedule(newMash);
		if (!invalid.empty())
		{
			throw std::invalid_argument(invalid);
		}
	}
	catch (...)
	{
		delete newMash;
		throw;
	}
	newMash->sort_steps();
	newMash->sort_notifications();
	if (!persist)
	{
		newMash->temporary = true; // Import: nur setzen, nicht speichern
	}
	else
	{
		newMash->temporary = false;
	}

	auto existing = this->mashSchedules.find(newMash->name);
	if (existing != this->mashSchedules.end())
	{
		delete existing->second; // früher Speicherleck bei jedem Speichern
	}
	this->mashSchedules.insert_or_assign(newMash->name, newMash);
}

// Wechsel °C/°F: gespeicherte Pläne und Sollwerte umrechnen. Früher galten z. B. 152 °F nach dem
// Wechsel als 152 °C (= Kochen mit Maische im Kessel). Nur im Leerlauf ohne fortsetzbaren Lauf erlaubt.
void BrewEngine::convertTemperatureScale(TemperatureScale to)
{
	auto conv = [&](float t)
	{
		float r = to == Fahrenheit ? t * 1.8f + 32.0f : (t - 32.0f) / 1.8f;
		return std::round(r * 10.0f) / 10.0f;
	};
	for (auto const &[name, schedule] : this->mashSchedules)
	{
		for (auto &step : schedule->steps)
		{
			step->temperature = conv(step->temperature);
			if (step->strikeTemp > 0)
			{
				step->strikeTemp = conv(step->strikeTemp);
			}
		}
	}
	this->saveMashSchedules();
	this->overrideTargetTemperature = std::nullopt;
	if (std::isfinite(this->targetTemperature))
	{
		this->targetTemperature = conv(this->targetTemperature);
	}
	if (std::isfinite(this->temperature))
	{
		this->temperature = conv(this->temperature);
	}
	this->tempLog.clear(); // Verlauf in alter Einheit
	this->lastLogPointTemp = NAN;
	if (!this->controlRun)
	{
		// angezeigte Ausführungsschritte des letzten Laufs wären in der alten Einheit
		for (auto const &step : this->executionSteps)
		{
			delete step.second;
		}
		this->executionSteps.clear();
	}
	this->logEvent("settings", string("Temperature scale changed to ") + (to == Fahrenheit ? "Fahrenheit" : "Celsius") + "; schedules converted");
}

void BrewEngine::saveMashSchedules()
{
	ESP_LOGI(TAG, "Saving Mash Schedules");

	json jSchedules = json::array({});
	for (auto const &[key, mashSchedule] : this->mashSchedules)
	{

		if (!mashSchedule->temporary)
		{
			json jSchedule = mashSchedule->to_json();
			jSchedules.push_back(jSchedule);
		}
	}

	// serialize to MessagePack for size
	vector<uint8_t> serialized = json::to_msgpack(jSchedules);

	this->settingsManager->Write("mashschedules", serialized);

	ESP_LOGI(TAG, "Saving Mash Schedules Done, %d bytes", serialized.size());
}

void BrewEngine::savePIDSettings()
{
	SettingsBatch batch(this->settingsManager); // ein Commit für alle Werte
	ESP_LOGI(TAG, "Saving PID Settings");

	// gerundet statt abgeschnitten (0.3*10 = 2.9999 -> früher 2)
	uint16_t pint = static_cast<uint16_t>(std::lround(this->mashkP * 10));
	uint16_t iint = static_cast<uint16_t>(std::lround(this->mashkI * 10));
	uint16_t dint = static_cast<uint16_t>(std::lround(this->mashkD * 10));

	this->settingsManager->Write("kP", pint);
	this->settingsManager->Write("kI", iint);
	this->settingsManager->Write("kD", dint);

	uint16_t bpint = static_cast<uint16_t>(std::lround(this->boilkP * 10));
	uint16_t biint = static_cast<uint16_t>(std::lround(this->boilkI * 10));
	uint16_t bdint = static_cast<uint16_t>(std::lround(this->boilkD * 10));

	this->settingsManager->Write("boilkP", bpint);
	this->settingsManager->Write("boilkI", biint);
	this->settingsManager->Write("boilkD", bdint);

	this->settingsManager->Write("pidLoopTime", this->pidLoopTime);
	this->settingsManager->Write("stepInterval", this->stepInterval);

	this->settingsManager->Write("boostModeUntil", this->boostModeUntil);
	this->settingsManager->Write("boilTemp10", (uint16_t)std::lround(this->boilTemperatureC * 10));
	this->settingsManager->Write("boilPower", this->boilPowerPercent);
	this->settingsManager->Write("boostOffK", this->boostOffsetK);
	this->settingsManager->Write("maxBoilMin", this->maxBoilMinutes);
	this->settingsManager->Write("maxRunHours", this->maxRunHours);
	this->settingsManager->Write("maxOvertime", this->maxOvertimeMinutes);
	this->settingsManager->Write("kettleVolL", this->kettleVolumeL);

	ESP_LOGI(TAG, "Saving PID Settings Done");
}

void BrewEngine::addDefaultMash()
{
	auto defaultMash = new MashSchedule();
	defaultMash->name = "Default";
	defaultMash->boil = false;

	auto defaultMash_s1 = new MashStep();
	defaultMash_s1->index = 0;
	defaultMash_s1->name = "Beta Amylase";
	defaultMash_s1->temperature = (this->temperatureScale == Celsius) ? 64 : 150;
	defaultMash_s1->stepTime = 5;
	defaultMash_s1->extendStepTimeIfNeeded = true;
	defaultMash_s1->allowBoost = true;
	defaultMash_s1->time = 45;
	defaultMash->steps.push_back(defaultMash_s1);

	auto defaultMash_s2 = new MashStep();
	defaultMash_s2->index = 1;
	defaultMash_s2->name = "Alpha Amylase";
	defaultMash_s2->temperature = (this->temperatureScale == Celsius) ? 72 : 160;
	defaultMash_s2->stepTime = 5;
	defaultMash_s2->extendStepTimeIfNeeded = true;
	defaultMash_s2->allowBoost = false;
	defaultMash_s2->time = 20;
	defaultMash->steps.push_back(defaultMash_s2);

	auto defaultMash_s3 = new MashStep();
	defaultMash_s3->index = 2;
	defaultMash_s3->name = "Mash Out";
	defaultMash_s3->temperature = (this->temperatureScale == Celsius) ? 78 : 170;
	defaultMash_s3->stepTime = 5;
	defaultMash_s3->extendStepTimeIfNeeded = true;
	defaultMash_s3->allowBoost = false;
	defaultMash_s3->time = 5;
	defaultMash->steps.push_back(defaultMash_s3);

	auto defaultMash_n1 = new Notification();
	defaultMash_n1->name = "Add Grains";
	defaultMash_n1->message = "Please add Grains";
	defaultMash_n1->timeFromStart = 5;
	defaultMash_n1->buzzer = true;
	defaultMash->notifications.push_back(defaultMash_n1);

	auto defaultMash_n2 = new Notification();
	defaultMash_n2->name = "Start Lautering";
	defaultMash_n2->message = "Please Start Lautering/Sparging";
	defaultMash_n2->timeFromStart = 85;
	defaultMash_n2->buzzer = true;
	defaultMash->notifications.push_back(defaultMash_n2);

	this->mashSchedules.insert_or_assign(defaultMash->name, defaultMash);

	auto ryeMash = new MashSchedule();
	ryeMash->name = "Rye Mash";
	ryeMash->boil = false;

	auto ryeMash_s1 = new MashStep();
	ryeMash_s1->index = 0;
	ryeMash_s1->name = "Beta Glucanase";
	ryeMash_s1->temperature = (this->temperatureScale == Celsius) ? 43 : 110;
	ryeMash_s1->stepTime = 5;
	ryeMash_s1->extendStepTimeIfNeeded = true;
	ryeMash_s1->allowBoost = true;
	ryeMash_s1->time = 20;
	ryeMash->steps.push_back(ryeMash_s1);

	auto ryeMash_s2 = new MashStep();
	ryeMash_s2->index = 1;
	ryeMash_s2->name = "Beta Amylase";
	ryeMash_s2->temperature = (this->temperatureScale == Celsius) ? 64 : 150;
	ryeMash_s2->stepTime = 5;
	ryeMash_s2->extendStepTimeIfNeeded = true;
	ryeMash_s2->allowBoost = false;
	ryeMash_s2->time = 45;
	ryeMash->steps.push_back(ryeMash_s2);

	auto ryeMash_s3 = new MashStep();
	ryeMash_s3->index = 2;
	ryeMash_s3->name = "Alpha Amylase";
	ryeMash_s3->temperature = (this->temperatureScale == Celsius) ? 72 : 160;
	ryeMash_s3->stepTime = 5;
	ryeMash_s3->extendStepTimeIfNeeded = true;
	ryeMash_s3->allowBoost = false;
	ryeMash_s3->time = 20;
	ryeMash->steps.push_back(ryeMash_s3);

	auto ryeMash_s4 = new MashStep();
	ryeMash_s4->index = 3;
	ryeMash_s4->name = "Mash Out";
	ryeMash_s4->temperature = (this->temperatureScale == Celsius) ? 78 : 170;
	ryeMash_s4->stepTime = 5;
	ryeMash_s4->extendStepTimeIfNeeded = true;
	ryeMash_s4->allowBoost = false;
	ryeMash_s4->time = 5;
	ryeMash->steps.push_back(ryeMash_s4);

	auto ryeMash_n1 = new Notification();
	ryeMash_n1->name = "Add Grains";
	ryeMash_n1->message = "Please add Grains";
	ryeMash_n1->timeFromStart = 5;
	ryeMash_n1->buzzer = true;
	ryeMash->notifications.push_back(ryeMash_n1);

	auto ryeMash_n2 = new Notification();
	ryeMash_n2->name = "Start Lautering";
	ryeMash_n2->message = "Please Start Lautering/Sparging";
	ryeMash_n2->timeFromStart = 110;
	ryeMash_n2->buzzer = true;
	ryeMash->notifications.push_back(ryeMash_n2);

	this->mashSchedules.insert_or_assign(ryeMash->name, ryeMash);

	auto boil = new MashSchedule();
	boil->name = "Boil 70 Min";
	boil->boil = true;

	auto boil_s1 = new MashStep();
	boil_s1->index = 0;
	boil_s1->name = "Boil";
	boil_s1->temperature = (this->temperatureScale == Celsius) ? 100 : 212; // wird auf den eingestellten Siedepunkt begrenzt (101 hing früher endlos in der Überzeit)
	boil_s1->stepTime = 0;
	boil_s1->extendStepTimeIfNeeded = true;
	boil_s1->time = 70;
	boil->steps.push_back(boil_s1);

	auto boil_n1 = new Notification();
	boil_n1->name = "Bittering Hops";
	boil_n1->message = "Please add Bittering Hops";
	boil_n1->timeFromStart = 0;
	boil_n1->buzzer = true;
	boil->notifications.push_back(boil_n1);

	auto boil_n2 = new Notification();
	boil_n2->name = "Aroma Hops";
	boil_n2->message = "Please add Aroma Hops";
	boil_n2->timeFromStart = 55;
	boil_n2->buzzer = true;
	boil->notifications.push_back(boil_n2);

	this->mashSchedules.insert_or_assign(boil->name, boil);
}

void BrewEngine::addDefaultHeaters()
{
	auto defaultHeater1 = new Heater();
	defaultHeater1->id = 1;
	defaultHeater1->name = "Heater 1";
	defaultHeater1->pinNr = (gpio_num_t)CONFIG_HEAT1;
	defaultHeater1->preference = 1;
	defaultHeater1->watt = 1500;
	defaultHeater1->useForMash = true;
	defaultHeater1->useForBoil = true;

	this->heaters.push_back(defaultHeater1);

	if (CONFIG_HEAT2 == 0)
	{
		return; // "Set to 0 to disable" (früher trotzdem Heizer auf GPIO0)
	}

	auto defaultHeater2 = new Heater();
	defaultHeater2->id = 2;
	defaultHeater2->name = "Heater 2";
	defaultHeater2->pinNr = (gpio_num_t)CONFIG_HEAT2;
	defaultHeater2->preference = 2;
	defaultHeater2->watt = 1500;
	defaultHeater2->useForMash = true;
	defaultHeater2->useForBoil = true;
	this->heaters.push_back(defaultHeater2);
}

void BrewEngine::readHeaterSettings()
{
	vector<uint8_t> empty = json::to_msgpack(json::array({}));
	vector<uint8_t> serialized = this->settingsManager->Read("heaters", empty);

	json jHeaters = json::from_msgpack(serialized, true, false);
	if (!jHeaters.is_array())
	{
		ESP_LOGE(TAG, "Stored heater settings are invalid, using defaults");
		jHeaters = json::array({});
	}

	if (jHeaters.empty())
	{
		ESP_LOGI(TAG, "Adding Default Heaters");
		this->addDefaultHeaters();
	}
	else
	{

		for (auto &el : jHeaters.items())
		{
			auto heater = new Heater();
			try
			{
				heater->from_json(el.value());
			}
			catch (const std::exception &e)
			{
				ESP_LOGE(TAG, "Skipping invalid stored heater: %s", e.what());
				delete heater;
				continue;
			}

			ESP_LOGI(TAG, "Heater From Settings ID:%d", heater->id);

			this->heaters.push_back(heater);
		}
	}

	// Sort on preference
	sort(this->heaters.begin(), this->heaters.end(), [](Heater *h1, Heater *h2)
		 { return (h1->preference < h2->preference); });
}

void BrewEngine::saveHeaterSettings(const json &jHeaters)
{
	ESP_LOGI(TAG, "Saving Heater Settings");

	if (!jHeaters.is_array())
	{
		throw std::invalid_argument("Heater settings must be an array!");
	}

	// erst alles parsen und prüfen; bei Fehlern bleibt die alte Konfiguration unverändert
	std::vector<Heater *> newHeaters;
	json jNormalized = json::array({});
	uint8_t newId = 0;
	try
	{
		for (auto &el : jHeaters.items())
		{
			if (++newId > 10)
			{
				ESP_LOGE(TAG, "Only 10 heaters supported!");
				break;
			}
			json jHeater = el.value(); // Kopie: wird unten ergänzt
			jHeater["id"] = newId;

			auto heater = new Heater();
			newHeaters.push_back(heater);
			heater->from_json(jHeater);
			heater->id = newId;

			if (heater->pinNr == GPIO_NUM_0 || !validOutputPin(heater->pinNr))
			{
				throw std::invalid_argument("Heater " + heater->name + ": invalid output pin " + to_string(heater->pinNr));
			}
			if (heater->watt == 0)
			{
				throw std::invalid_argument("Heater " + heater->name + ": watt must be greater than 0");
			}
			jNormalized.push_back(heater->to_json());
		}
	}
	catch (...)
	{
		for (auto heater : newHeaters)
		{
			delete heater;
		}
		throw;
	}

	// neue Heizerpins gegen alle anderen Pins prüfen (Doppelbelegung mit Rührwerk, Summer, Tastern ...)
	{
		using safety::PinKind;
		std::vector<safety::PinUse> uses;
		for (size_t i = 0; i < newHeaters.size(); i++)
		{
			uses.push_back({"Heater " + to_string(i + 1) + " (" + newHeaters[i]->name + ")", (int)newHeaters[i]->pinNr, PinKind::Power});
		}
		// gespeicherte Pins (nicht die zur Laufzeit ggf. abgeschalteten, z. B. ohne bestätigte Polarität)
		auto stored = [&](const char *key, uint16_t def)
		{ return (int)this->settingsManager->Read(key, def); };
		uses.push_back({"Stir", stored("stirPin", CONFIG_STIR), PinKind::Power});
		uses.push_back({"Buzzer", stored("buzzerPin", CONFIG_BUZZER), PinKind::Signal});
		uses.push_back({"Stir button", stored("stirButtonPin", CONFIG_STIR_BUTTON), PinKind::Input});
		uses.push_back({"Schedule button", stored("schedButtonPin", CONFIG_SCHEDULE_BUTTON), PinKind::Input});
		uses.push_back({"Next schedule button", stored("nextSchedBtnPin", CONFIG_NEXT_SCHEDULE_BUTTON), PinKind::Input});
		uses.push_back({"1-Wire", stored("onewirePin", CONFIG_ONEWIRE), PinKind::Bus});
		int scl = stored("displaySclPin", CONFIG_DISPLAY_SCL), sda = stored("displaySdaPin", CONFIG_DISPLAY_SDA);
		if (scl && sda)
		{
			uses.push_back({"Display SCL", scl, PinKind::Bus});
			uses.push_back({"Display SDA", sda, PinKind::Bus});
		}
		auto report = safety::checkPins(uses);
		if (!report.errors.empty())
		{
			for (auto heater : newHeaters)
			{
				delete heater;
			}
			throw std::invalid_argument(safety::joinLines(report.errors));
		}
	}

	// alte Pins in sicheren Zustand bringen und Liste tauschen (Aufrufer garantiert: kein Programm läuft)
	for (auto const &heater : this->heaters)
	{
		gpio_set_level(heater->pinNr, this->gpioLow);
		delete heater;
	}
	this->heaters = newHeaters;

	sort(this->heaters.begin(), this->heaters.end(), [](Heater *h1, Heater *h2)
		 { return (h1->preference < h2->preference); });

	// normalisierte Daten speichern (früher rohes Client-JSON)
	this->settingsManager->Write("heaters", json::to_msgpack(jNormalized));

	this->initHeaters();

	ESP_LOGI(TAG, "Saving Heater Settings Done");
}

void BrewEngine::readTempSensorSettings()
{
	vector<uint8_t> empty = json::to_msgpack(json::array({}));
	vector<uint8_t> serialized = this->settingsManager->Read("tempsensors", empty);

	json jTempSensors = json::from_msgpack(serialized, true, false);
	if (!jTempSensors.is_array())
	{
		ESP_LOGE(TAG, "Stored sensor settings are invalid, ignoring them");
		jTempSensors = json::array({});
	}
	bool migrateF = !this->settingsManager->Exists("compC") && this->temperatureScale == Fahrenheit && !jTempSensors.empty();

	for (auto &el : jTempSensors.items())
	{
		auto sensor = new TemperatureSensor();
		try
		{
			sensor->from_json(el.value());
		}
		catch (const std::exception &e)
		{
			ESP_LOGE(TAG, "Skipping invalid stored sensor: %s", e.what());
			delete sensor;
			continue;
		}

		uint64_t sensorId = sensor->id;
		if (migrateF)
		{
			// Kompensation gilt jetzt in °C (früher in der Anzeigeeinheit): Offset einmalig umrechnen
			sensor->compensateAbsolute = safety::clampOffset(sensor->compensateAbsolute / 1.8f);
		}

		ESP_LOGI(TAG, "Sensor From Settings address: %016llX, ID:%llu", sensorId, sensorId);

		this->sensors.insert_or_assign(sensorId, sensor);
	}
	if (!this->settingsManager->Exists("compC"))
	{
		if (migrateF)
		{
			json jSensors = json::array({});
			for (auto const &[key, val] : this->sensors)
			{
				jSensors.push_back(val->to_json());
			}
			this->settingsManager->Write("tempsensors", json::to_msgpack(jSensors));
			ESP_LOGW(TAG, "Sensor offsets converted from °F to K");
		}
		this->settingsManager->Write("compC", (uint8_t)1);
	}
}

// Im Lauf nur, was einen ausgefallenen Fühler ersetzt/abwählt oder die Anzeige betrifft. Kompensation
// und zusätzliche Steuerfühler ändern den Messwert der Regelung (Offset -10 K = Maische 10 K zu heiß,
// zweiter Steuerfühler = Abbruch wegen Spreizung). Ein Fühler darf einen anderen als einzigen
// Steuerfühler ersetzen (Rettung bei Fühlerausfall). Leer = erlaubt.
string BrewEngine::sensorChangeWhileRunning(const json &list)
{
	std::lock_guard<std::recursive_mutex> sensorLock(this->sensorMutex);
	int controlLeft = 0; // verbundene Steuerfühler danach
	int controlAll = 0;  // alle Steuerfühler danach (auch ausgefallene)
	bool added = false;
	for (auto const &[id, sensor] : this->sensors)
	{
		const json *el = nullptr;
		for (auto &j : list)
		{
			if (j.is_object() && j.contains("id") && j["id"].is_string() && j["id"].get<string>() == to_string(id))
			{
				el = &j;
				break;
			}
		}
		if (!el)
		{
			continue; // wird entfernt
		}
		auto changed = [&](const char *key, float current)
		{
			return el->contains(key) && (*el)[key].is_number() && std::fabs((*el)[key].get<float>() - current) > 0.001f;
		};
		if (changed("compensateAbsolute", sensor->compensateAbsolute) || changed("compensateRelative", sensor->compensateRelative))
		{
			return "Sensor compensation cannot be changed while a program is running";
		}
		bool control = el->contains("useForControl") && (*el)["useForControl"].is_boolean() ? (*el)["useForControl"].get<bool>() : sensor->useForControl;
		added = added || (control && !sensor->useForControl);
		controlAll += control ? 1 : 0;
		if (control && sensor->handle)
		{
			controlLeft++;
		}
	}
	if (controlLeft == 0)
	{
		return "At least one connected control sensor must remain while a program is running";
	}
	if (added && controlAll > 1)
	{
		return "While a program is running, a sensor can only replace the control sensor, not be added as a second one";
	}
	return "";
}

void BrewEngine::saveTempSensorSettings(const json &jTempSensors)
{
	ESP_LOGI(TAG, "Saving Temp Sensor Settings");

	if (!jTempSensors.is_array())
	{
		ESP_LOGW(TAG, "Temp settings must be an array!");
		return;
	}

	// erst alles prüfen: ein fehlerhaftes Element darf nicht die Hälfte der Fühler ändern
	for (auto &el : jTempSensors)
	{
		if (!el.is_object() || !el.contains("id") || !el["id"].is_string() || el["id"].get<string>().empty() ||
			el["id"].get<string>().find_first_not_of("0123456789") != string::npos || el["id"].get<string>().size() > 20)
		{
			throw std::invalid_argument("Each sensor needs a numeric string id");
		}
		// 20 Ziffern können über uint64 liegen: stoull würfe erst mitten in der Übernahme
		std::stoull(el["id"].get<string>()); // wirft out_of_range hier, vor jeder Änderung
	}

	// Sensorliste exklusiv sperren (früher Flag + 2 s Warten, nicht ausnahmesicher)
	std::lock_guard<std::recursive_mutex> sensorLock(this->sensorMutex);

	// update running data
	for (auto &el : jTempSensors.items())
	{
		json jSensor = el.value(); // Kopie: operator[] auf fehlende Schlüssel braucht ein nicht-konstantes Objekt
		string stringId = jSensor["id"].get<string>();
		uint64_t sensorId = std::stoull(stringId);

		std::map<uint64_t, TemperatureSensor *>::iterator it;
		it = this->sensors.find(sensorId);

		if (it == this->sensors.end())
		{
			// doesn't exist anymore, just ignore
			ESP_LOGI(TAG, "doesn't exist anymore, just ignore %llu", sensorId);
			continue;
		}
		else
		{
			ESP_LOGI(TAG, "Updating Sensor %llu", sensorId);
			// update it
			TemperatureSensor *sensor = it->second;
			if (jSensor["name"].is_string())
			{
				sensor->name = jSensor["name"].get<string>().substr(0, 40);
			}
			if (jSensor["color"].is_string())
			{
				sensor->color = jSensor["color"].get<string>().substr(0, 20);
			}

			if (!jSensor["useForControl"].is_null() && jSensor["useForControl"].is_boolean())
			{
				sensor->useForControl = jSensor["useForControl"];
			}

			if (!jSensor["show"].is_null() && jSensor["show"].is_boolean())
			{
				sensor->show = jSensor["show"];

				if (!sensor->show)
				{
					// when show is disabled we also remove it from current, so it doesn't showup anymore
					this->currentTemperatures.erase(sensorId);
				}
			}

			// Grenzen: Offset ±10 K, Faktor 0,8-1,2 (Prüfung vor dem Speichern im Aufrufer)
			if (!jSensor["compensateAbsolute"].is_null() && jSensor["compensateAbsolute"].is_number())
			{
				sensor->compensateAbsolute = safety::clampOffset((float)jSensor["compensateAbsolute"]);
			}

			if (!jSensor["compensateRelative"].is_null() && jSensor["compensateRelative"].is_number())
			{
				sensor->compensateRelative = safety::clampFactor((float)jSensor["compensateRelative"]);
			}
		}
	}

	// We also need to delete sensors that are no longer in the list
	vector<uint64_t> sensorsToDelete;

	for (auto const &[key, sensor] : this->sensors)
	{
		uint64_t sensorId = sensor->id;
		string stringId = to_string(sensorId); // json doesn't support unit64 so in out json id is string
		auto foundSensor = std::find_if(jTempSensors.begin(), jTempSensors.end(), [&stringId](const json &x)
										{
											auto it = x.find("id");
											return it != x.end() and it.value() == stringId; });

		// remove it
		if (foundSensor == jTempSensors.end())
		{
			ESP_LOGI(TAG, "Erasing Sensor %llu", sensorId);
			sensorsToDelete.push_back(sensorId);
			this->currentTemperatures.erase(sensorId);
		}
	}

	// erase in second loop, we can't mutate wile in auto loop (c++ limitation atm)
	for (auto &sensorId : sensorsToDelete)
	{
		auto it = this->sensors.find(sensorId);
		if (it != this->sensors.end())
		{
			if (it->second->handle)
			{
				ds18b20_del_device(it->second->handle);
			}
			delete it->second; // früher Speicherleck
			this->sensors.erase(it);
		}
	}

	// // Convert sensors to json and save to nvram
	json jSensors = json::array({});

	for (auto const &[key, val] : this->sensors)
	{
		json jSensor = val->to_json();
		jSensors.push_back(jSensor);
	}

	// Serialize to MessagePack for size
	vector<uint8_t> serialized = json::to_msgpack(jSensors);

	this->settingsManager->Write("tempsensors", serialized);

	ESP_LOGI(TAG, "Saving Temp Sensor Settings Done");
}

void BrewEngine::initMqtt()
{
	// return if no broker is configured
	if (this->mqttUri.find("mqtt://") == std::string::npos)
	{
		return;
	}

	ESP_LOGI(TAG, "initMqtt: Start");

	esp_mqtt_client_config_t mqtt5_cfg = {};
	mqtt5_cfg.broker.address.uri = this->mqttUri.c_str();
	mqtt5_cfg.session.protocol_ver = MQTT_PROTOCOL_V_5;
	mqtt5_cfg.network.disable_auto_reconnect = false;

	this->mqttClient = esp_mqtt_client_init(&mqtt5_cfg);
	// atm we don't need an event
	// esp_mqtt_client_register_event(this->mqttClient, MQTT_EVENT_ANY, this->mqtt_event_handler, this);
	esp_err_t err = esp_mqtt_client_start(this->mqttClient);

	if (err != ESP_OK)
	{
		ESP_LOGW(TAG, "Error Creating MQTT Client");
		return;
	}

	// string iso_datetime = this->to_iso_8601(std::chrono::system_clock::now());
	// string iso_date = iso_datetime.substr(0, 10);

	// we create a topic and just post all out data to runningLog, more complex configuration can follow in the future
	this->mqttTopic = "esp-brew-engine/" + this->Hostname + "/history";
	this->mqttTopicLog = "esp-brew-engine/" + this->Hostname + "/log";
	this->mqttEnabled = true;

	ESP_LOGI(TAG, "initMqtt: Done");
}

void BrewEngine::initOneWire()
{
	ESP_LOGI(TAG, "initOneWire: Start");
	if (this->oneWire_PIN <= GPIO_NUM_0)
	{
		ESP_LOGE(TAG, "1-Wire is disabled (pin configuration), no temperature readings");
		this->obh = NULL;
		return;
	}

	onewire_bus_config_t bus_config;
	bus_config.bus_gpio_num = this->oneWire_PIN;

	onewire_bus_rmt_config_t rmt_config;
	rmt_config.max_rx_bytes = 10; // 1byte ROM command + 8byte ROM number + 1byte device command

	esp_err_t err = onewire_new_bus_rmt(&bus_config, &rmt_config, &this->obh);
	if (err != ESP_OK)
	{
		// früher ESP_ERROR_CHECK -> Boot-Schleife bei falschem Pin; ohne Bus gibt es keine Messwerte
		// und die Heizung bleibt durch die Sensorüberwachung aus
		ESP_LOGE(TAG, "Could not install 1-Wire bus on GPIO%d: %s", this->oneWire_PIN, esp_err_to_name(err));
		this->obh = NULL;
		return;
	}
	ESP_LOGI(TAG, "1-Wire bus installed on GPIO%d", this->oneWire_PIN);

	ESP_LOGI(TAG, "initOneWire: Done");
}

void BrewEngine::detectOnewireTemperatureSensors()
{

	if (!this->obh)
	{
		return;
	}
	std::lock_guard<std::recursive_mutex> sensorLock(this->sensorMutex);

	// sensors are already loaded via json settings, but we need to add handles and status
	onewire_device_iter_handle_t iter = NULL;
	esp_err_t search_result = ESP_OK;

	// create 1-wire device iterator, which is used for device search
	if (onewire_new_device_iter(this->obh, &iter) != ESP_OK)
	{
		ESP_LOGE(TAG, "Could not create 1-Wire device iterator");
		return;
	}
	ESP_LOGI(TAG, "Device iterator created, start searching...");

	int i = 0;
	int rounds = 0;
	do
	{

		onewire_device_t next_onewire_device = {};

		search_result = onewire_device_iter_get_next(iter, &next_onewire_device);
		// Früher endete die Schleife nur bei ESP_ERR_NOT_FOUND. Ohne Fühler/Pull-up liefert der
		// Bus-Reset aber ESP_ERR_TIMEOUT bzw. danach ESP_ERR_INVALID_STATE -> Endlosschleife,
		// app_main hing (kein Webserver, kein BLE, Task-Watchdog), "Sensoren suchen" blockierte.
		if (search_result != ESP_OK && search_result != ESP_ERR_NOT_FOUND)
		{
			ESP_LOGW(TAG, "1-Wire search aborted: %s (no sensor connected or pull-up missing?)", esp_err_to_name(search_result));
			break;
		}
		if (++rounds > 64)
		{
			ESP_LOGW(TAG, "1-Wire search aborted after %d rounds", rounds - 1);
			break;
		}
		if (search_result == ESP_OK)
		{ // found a new device, let's check if we can upgrade it to a DS18B20
			ds18b20_config_t ds_cfg = {};

			ds18b20_device_handle_t newHandle;

			if (ds18b20_new_device(&next_onewire_device, &ds_cfg, &newHandle) == ESP_OK)
			{
				uint64_t sensorId = next_onewire_device.address;

				ESP_LOGI(TAG, "Found a DS18B20[%d], address: %016llX ID:%llu", i, sensorId, sensorId);
				i++;

				std::map<uint64_t, TemperatureSensor *>::iterator it;
				it = this->sensors.find(sensorId);

				// nur NEUE Sensoren begrenzen (früher zählten getrennte Sensoren aus dem NVS mit)
				if (it == this->sensors.end() && this->sensors.size() >= ONEWIRE_MAX_DS18B20)
				{
					ESP_LOGI(TAG, "Max DS18B20 number reached, stop searching...");
					ds18b20_del_device(newHandle);
					break;
				}

				if (it == this->sensors.end())
				{
					ESP_LOGI(TAG, "New Sensor");

					// doesn't exist yet, we need to add it
					auto sensor = new TemperatureSensor();
					sensor->id = sensorId;
					sensor->name = to_string(sensorId);
					sensor->color = "#ffffff";
					// nur der erste Fühler steuert automatisch: ein weiterer (RIMS-Auslass, oben/unten) führte
					// beim Aufheizen zu > 10 K Spreizung und SENSOR_SPREAD-Abbruch. Bewusst zuschalten.
					sensor->useForControl = std::none_of(this->sensors.begin(), this->sensors.end(), [](auto &kv)
														 { return kv.second->useForControl; });
					sensor->show = true;
					sensor->connected = true;
					sensor->compensateAbsolute = 0;
					sensor->compensateRelative = 1;
					sensor->handle = newHandle;
					this->sensors.insert_or_assign(sensor->id, sensor);
				}
				else
				{
					ESP_LOGI(TAG, "Existing Sensor");
					// just set connected and handle
					TemperatureSensor *sensor = it->second;
					if (sensor->handle && sensor->handle != newHandle)
					{
						ds18b20_del_device(sensor->handle); // altes Handle freigeben
					}
					sensor->handle = newHandle;
					sensor->connected = true;
					sensor->failCount = 0;
				}

				// set resolution for all DS18B20s
				ds18b20_set_resolution(newHandle, DS18B20_RESOLUTION_12B);
			}
			else
			{
				ESP_LOGI(TAG, "Found an unknown device, address: %016llX", next_onewire_device.address);
			}
		}
	} while (search_result != ESP_ERR_NOT_FOUND);

	onewire_del_device_iter(iter);
	ESP_LOGI(TAG, "Searching done, %d DS18B20 device(s) known", this->sensors.size());
}

// Gemeinsame Startvoraussetzungen für Start, Fortsetzen und den Heizstart der App (früher prüfte
// der App-Weg und das Fortsetzen nur einen Teil). Leer = in Ordnung.
string BrewEngine::hardwareStartCheck(string *code)
{
	auto fail = [&](const char *c, const string &msg)
	{
		if (code)
			*code = c;
		return msg;
	};
	if (!this->temperatureValid())
	{
		return fail("NO_SENSOR", "No valid temperature reading");
	}
	{
		// beim Booten nicht gefundener Steuerfühler: sonst regelte still nur der zweite (z. B. am Heizelement)
		std::lock_guard<std::recursive_mutex> sensorLock(this->sensorMutex);
		for (auto &[id, sensor] : this->sensors)
		{
			if (sensor->useForControl && !sensor->handle)
			{
				return fail("NO_SENSOR", "Control sensor " + sensor->name + " was not found at boot; check it or deselect it in the sensor settings");
			}
		}
	}
	// ein Lauf, der nie heizen kann, zeigte früher "läuft" mit 0 % bis zur Überzeitgrenze
	bool anyHeater = std::any_of(this->heaters.begin(), this->heaters.end(), [](Heater *h)
								 { return h->pinNr != GPIO_NUM_0 && h->watt > 0 && (h->useForMash || h->useForBoil); });
	if (!anyHeater)
	{
		return fail("NO_HEATER", "No usable heater configured (pin and power)");
	}
	if (this->heatRequiresPump && !this->stir_PIN)
	{
		return fail("NO_HEATER", "Heating requires the pump, but no pump/stir pin is active (restart after changing the pin)");
	}
	return "";
}

string BrewEngine::scheduleStartCheck(MashSchedule *schedule, int startStep, string *code)
{
	auto fail = [&](const char *c, const string &msg)
	{
		if (code)
			*code = c;
		return msg;
	};
	// erneut prüfen (Einheit kann sich seit dem Speichern geändert haben, Import ohne Prüfung)
	string invalid = this->validateSchedule(schedule);
	if (!invalid.empty())
	{
		return fail("INVALID", "Schedule " + schedule->name + ": " + invalid);
	}
	// Kochrasten gegen den Trockenkochschutz: sonst endete ein langes Kochen ohne Vorwarnung mit
	// MAX_BOIL_TIME (Lauf verworfen). Reserve 15 min für Aufheizen/Verlängern.
	int boilMinutes = 0;
	for (int i = std::max(0, startStep); i < (int)schedule->steps.size(); i++)
	{
		if (schedule->steps[i]->temperature >= this->boilPointDisplay() - this->kelvinDisplay(1.0f))
		{
			boilMinutes += schedule->steps[i]->time;
		}
	}
	if (boilMinutes + 15 > this->maxBoilMinutes)
	{
		return fail("LIMIT", "Boil steps take " + to_string(boilMinutes) + " min, the boil-dry protection stops after " +
								 to_string(this->maxBoilMinutes) + " min; raise 'max boil time' in the PID settings");
	}
	// Pumpenverriegelung: eine Rast mit "Pumpe aus" könnte nicht heizen und liefe erst am Brautag in
	// Überzeit und Schutzabschaltung. Lieber vor dem Start ablehnen.
	if (this->heatRequiresPump && this->stir_PIN)
	{
		for (int i = std::max(0, startStep); i < (int)schedule->steps.size(); i++)
		{
			if (schedule->steps[i]->pump == "off")
			{
				return fail("PUMP_CONFLICT", "Step " + to_string(i + 1) + " (" + schedule->steps[i]->name +
												 ") switches the pump off, but heating requires the pump; set it to keep or on");
			}
		}
	}
	return "";
}

bool BrewEngine::start(string *error, string *code, int startStep)
{
	std::lock_guard<std::recursive_mutex> lock(this->stateMutex);
	auto fail = [&](const char *c, const string &msg)
	{
		ESP_LOGE(TAG, "Start failed: %s", msg.c_str());
		if (error)
		{
			*error = msg;
		}
		if (code)
		{
			*code = c;
		}
		return false;
	};

	// don't start if we are already running
	if (this->controlRun)
	{
		return fail("ALREADY_RUNNING", "A program is already running, stop it first");
	}
	if (!this->configFault.empty())
	{
		return fail("CONFIG_FAULT", this->configFault);
	}
	if (!this->faultAcked)
	{
		// eine Schutzabschaltung muss bewusst zur Kenntnis genommen werden, bevor wieder geheizt wird
		return fail("FAULT_UNACKED", "Acknowledge the last safety shutdown first: " + this->faultMessage);
	}
	if (!this->resumeInfo.is_null())
	{
		return fail("RESUME_PENDING", "An interrupted run can be resumed; resume or discard it first");
	}
	// erkannter Siedepunkt/Kochzeit des letzten Laufs gelten nicht für die Prüfungen eines neuen Laufs
	this->boilControl.reset();
	this->detectedBoilC = NAN;
	{
		string hwCode;
		string hwError = this->hardwareStartCheck(&hwCode);
		if (!hwError.empty())
		{
			return fail(hwCode.c_str(), hwError);
		}
	}

	bool withSchedule = !this->selectedMashScheduleName.empty();
	std::unique_ptr<MashSchedule> schedule;
	if (withSchedule)
	{
		auto pos = this->mashSchedules.find(this->selectedMashScheduleName);
		if (pos == this->mashSchedules.end())
		{
			return fail("NOT_FOUND", "Schedule " + this->selectedMashScheduleName + " not found");
		}
		// Kopie: Bearbeiten/Löschen des Plans während des Laufs wirkt nicht auf den Lauf
		schedule = std::make_unique<MashSchedule>();
		schedule->from_json(pos->second->to_json());
		schedule->sort_steps();
		schedule->sort_notifications();
		if (startStep < 0 || startStep >= (int)schedule->steps.size())
		{
			return fail("OUT_OF_RANGE", "startStep out of range");
		}
		string schedCode;
		string schedError = this->scheduleStartCheck(schedule.get(), startStep, &schedCode);
		if (!schedError.empty())
		{
			return fail(schedCode.c_str(), schedError);
		}
	}
	else
	{
		// nur ein ausdrücklich gesetztes Ziel (SetTemp); targetTemperature kann vom letzten Lauf stammen
		// (z. B. 100 °C nach dem Kochen) und würde sonst einen ungewollten Kochlauf starten
		float target = this->overrideTargetTemperature.value_or(NAN);
		if (!std::isfinite(target) || target <= 0)
		{
			// früher heizte ein Start ohne Sollwert gegen 0 °C (also gar nicht) und zeigte "läuft"
			return fail("NO_TARGET", "Set a target temperature first");
		}
		this->targetTemperature = target;
	}

	// Protokoll eines Suds zusammenhalten (Maischen + Kochen); löschen, wenn es älter als 6 h ist
	auto lastPoint = this->tempLog.last();
	if (!lastPoint || (int64_t)time(0) - (int64_t)lastPoint->time > 6 * 3600)
	{
		this->tempLog.clear();
		this->eventLog.clear();
	}

	this->paused = false;
	this->faultMessage.clear();
	this->faultCode.clear();
	this->awaitingConfirm.reset();
	this->inOverTime = false;
	this->boostStatus = Off;
	this->overrideTargetTemperature = std::nullopt;
	this->manualOverrideOutput = std::nullopt; // eine im Leerlauf gesetzte feste Leistung gilt nicht für den Lauf
	this->heatWaitPump = false;
	this->mashInConfirmed = false;
	this->runScheduleSaved = false;

	// also clear old steps
	for (auto const &step : this->executionSteps)
	{
		delete step.second;
	}
	this->executionSteps.clear();

	if (withSchedule)
	{
		this->runningSchedule = std::move(schedule);
		if (!this->loadSchedule(startStep))
		{
			this->runningSchedule.reset();
			// früher: controlLoop griff auf nicht vorhandene Schritte zu -> Absturz
			return fail("INVALID", "Schedule " + this->selectedMashScheduleName + " could not be loaded");
		}
		if (this->executionSteps.size() > 600)
		{
			// Schritte wachsen mit dem Temperaturhub; sehr viele sprengen Heap und JSON-Antworten
			this->runningSchedule.reset();
			for (auto const &step : this->executionSteps)
			{
				delete step.second;
			}
			this->executionSteps.clear();
			return fail("LIMIT", "Schedule " + this->selectedMashScheduleName + " is too large (too many ramp points; increase the step interval)");
		}
		this->currentMashStep = 1; // 0 is current temp, so we can start at 1
		// erstes Ziel sofort setzen (sonst evtl. ein PID-Takt mit dem Ziel des letzten Laufs)
		auto first = this->executionSteps.find(1);
		if (first != this->executionSteps.end())
		{
			this->targetTemperature = first->second->temperature;
		}
	}
	else
	{
		this->runningSchedule.reset();
		// if no schedule is selected, we set the boil flag based on temperature
		this->boilRun = this->targetTemperature >= this->boilPointDisplay() - this->kelvinDisplay(2.0f);
	}

	this->extOwnsRun = false; // Lauf gehört der Weboberfläche bzw. dem Taster
	this->runStartUs = esp_timer_get_time();
	this->boilControl.reset(); // neuer Lauf: Kochzeit und erkannter Siedepunkt neu
	this->detectedBoilC = NAN;
	this->ctlClockValid = false; // Uhrenabgleich gehört zur neuen Runde
	this->extHeatOffUs = INT64_MIN / 2; // ein späterer App-Lauf beginnt seine Laufzeitgrenze neu
	this->startControlTasks(withSchedule);
	if (!this->controlRun)
	{
		return fail("OTHER", "Control tasks could not be started");
	}
	this->statusText = "Running";
	char buf[48];
	snprintf(buf, sizeof(buf), "%.1f", this->targetTemperature);
	this->logEvent("start", withSchedule ? "Started " + this->selectedMashScheduleName + (startStep > 0 ? " at step " + to_string(startStep + 1) : "")
										 : "Started manual run, target " + string(buf));
	this->saveRunState(true);
	return true;
}

void BrewEngine::startControlTasks(bool withSchedule)
{
	this->controlRun = true;
	uint32_t generation = ++this->controlGeneration;

	bool ok = true;
	auto spawn = [&](TaskFunction_t fn, const char *name, uint32_t stack, UBaseType_t prio)
	{
		if (!ok)
		{
			return;
		}
		auto arg = new LoopArg{this, generation};
		if (xTaskCreate(fn, name, stack, arg, prio, NULL) != pdPASS)
		{
			ESP_LOGE(TAG, "Could not start %s", name);
			delete arg;
			ok = false;
		}
	};

	// outputLoop zuerst: ohne ihn darf nie geheizt werden
	spawn(&this->outputLoop, "outputloop_task", 4096, 6);
	spawn(&this->pidLoop, "pidloop_task", 8192, 5);
	if (withSchedule)
	{
		spawn(&this->controlLoop, "controlloop_task", 8192, 5);
	}
	if (!ok)
	{
		// früher lief z. B. der PID ohne Ablauf weiter; jetzt sauber abbrechen (Heap knapp?)
		this->stopUnlocked();
		this->faultMessage = "Control tasks could not be started (out of memory?)";
		this->faultCode = "TASK_START";
		this->statusText = "Fault";
	}
}

bool BrewEngine::loadSchedule(int startStep, int firstHoldSeconds, bool mashedIn)
{
	auto schedule = this->runningSchedule.get();
	if (!schedule || schedule->steps.empty())
	{
		ESP_LOGE(TAG, "No schedule to load");
		return false;
	}

	if (this->stepInterval == 0)
	{
		this->stepInterval = 60; // Division durch 0 vermeiden
	}

	system_clock::time_point prevTime = std::chrono::system_clock::now();

	for (auto const &step : this->executionSteps)
	{
		delete step.second;
	}
	this->executionSteps.clear();

	this->currentExecutionStep = 0;
	this->boilRun = schedule->boil;
	int stepIndex = 0;

	float prevTemp = this->temperature;
	// insert the current as starting point
	auto execStep0 = new ExecutionStep();
	execStep0->time = prevTime;
	execStep0->temperature = prevTemp;
	execStep0->extendIfNeeded = false;
	this->executionSteps.insert(std::make_pair(stepIndex, execStep0));
	stepIndex++;

	// Zeitachse des Plans ("nominal", Minuten ab Start, wie im Editor) und eingefügte Zeiten:
	// Hinweise mit Bezug "start" liegen auf der nominalen Achse und verschieben sich nur um die
	// Einfügungen, die VOR ihnen liegen. Früher verschob jede 1-min-Rampe (stepTime 0) alle Hinweise,
	// auch die vor der Rampe, um 60 s.
	std::vector<std::pair<double, int>> insertions; // (nominale Minute, Sekunden)
	std::vector<double> nominalStart(schedule->steps.size(), 0);
	{
		double cursor = 0;
		for (size_t i = 0; i < schedule->steps.size(); i++)
		{
			nominalStart[i] = cursor;
			cursor += schedule->steps[i]->stepTime + schedule->steps[i]->time;
		}
	}
	std::vector<system_clock::time_point> holdStart(schedule->steps.size(), prevTime);
	std::vector<system_clock::time_point> holdEnd(schedule->steps.size(), prevTime);

	float boilPoint = this->boilPointDisplay();
	int mashStepIndex = -1;
	auto annotate = [&](ExecutionStep *e, const MashStep *step, float fromTemp, bool hold)
	{
		e->mashStepIndex = mashStepIndex;
		e->name = step->name;
		e->hold = hold;
		e->cooling = step->temperature < fromTemp - 0.01f;
	};

	for (auto const &step : schedule->steps)
	{
		mashStepIndex++;
		if (mashStepIndex < startStep)
		{
			continue; // Start ab einer späteren Rast
		}
		bool first = mashStepIndex == startStep;
		bool resumeHold = first && firstHoldSeconds >= 0;
		// Neustart nach bestätigtem Einmaischen, aber vor der Haltezeit: nicht nochmals einmaischen
		bool resumeMashedIn = first && mashedIn && !resumeHold;
		bool boilStep = step->temperature >= boilPoint - this->kelvinDisplay(1.0f);
		// Bestätigung beim Einmaischen: nicht nach einem Neustart in der Haltezeit (Malz ist schon drin)
		bool confirmStart = step->waitForConfirm && !resumeHold && !resumeMashedIn;
		float rampTarget = confirmStart && step->strikeTemp > 0 ? step->strikeTemp : step->temperature;
		float stepStartTemp = prevTemp;
		double nominalHere = nominalStart[mashStepIndex] - nominalStart[startStep];
		// a step can actualy be 2 different executions, 1 step time that needs substeps calcualted, and one fixed

		if (!resumeHold && (step->stepTime > 0 || step->extendStepTimeIfNeeded || confirmStart))
		{
			int stepTime = step->stepTime;

			// when the users request step extended, we need a step so 0 isn't valid we default to 1 min
			if (stepTime == 0)
			{
				stepTime = 1;
				insertions.emplace_back(nominalHere, 60);
			}

			auto stepEndTime = prevTime + minutes(stepTime);
			// Boost nur in Maischrasten (beim Kochen regelt die Kochleistung)
			bool boost = step->allowBoost && this->boostModeUntil > 0 && !boilStep;

			int subStepsInStep;

			// When boost mode is active we don't want substeps this only complicates things
			if (boost)
			{
				subStepsInStep = 1;
			}
			else
			{
				auto secondsInStep = chrono::duration_cast<chrono::seconds>(stepEndTime - prevTime).count();
				// früher "- 1": die Rampe endete ein stepInterval zu früh (Review #32)
				subStepsInStep = secondsInStep / this->stepInterval;

				// we need atleast one step
				if (subStepsInStep < 1)
				{
					subStepsInStep = 1;
				}
			}

			float tempDiffPerStep = (rampTarget - prevTemp) / (float)subStepsInStep;

			float prevStepTemp = prevTemp;

			for (int j = 0; j < subStepsInStep; j++)
			{
				system_clock::time_point executionStepTime = prevTime;
				executionStepTime += seconds((j + 1) * stepInterval);
				// der letzte Teilschritt endet immer genau am Rampenende (Zeiten monoton)
				if (j == subStepsInStep - 1 || executionStepTime > stepEndTime)
				{
					executionStepTime = stepEndTime;
				}

				float subStepTemp = prevTemp + (tempDiffPerStep * ((float)j + 1));

				auto execStep = new ExecutionStep();
				execStep->time = executionStepTime;
				execStep->temperature = subStepTemp;
				execStep->extendIfNeeded = false;
				annotate(execStep, step, stepStartTemp, false);
				execStep->cooling = rampTarget < stepStartTemp - 0.01f;
				execStep->allowBoost = boost;

				bool last = j == (subStepsInStep - 1);
				// set extend if needed on last step if configured; vor einer Bestätigung muss das Ziel erreicht sein
				if (last && (step->extendStepTimeIfNeeded || confirmStart))
				{
					execStep->extendIfNeeded = true;
				}
				if (last && confirmStart)
				{
					execStep->confirmAfter = true;
					execStep->confirmKind = "start";
				}

				float diff = std::fabs(subStepTemp - prevStepTemp);

				// only insert if difference or if last step more then 1 degree
				if (diff > 1 || last)
				{
					this->executionSteps.insert(std::make_pair(stepIndex, execStep));
					prevStepTemp = execStep->temperature;
					stepIndex++;
					ESP_LOGI(TAG, "Time:%s, Temp:%f Extend:%d", this->to_iso_8601(executionStepTime).c_str(), subStepTemp, execStep->extendIfNeeded);
				}
				else
				{
					delete execStep; // nicht übernommene Zwischenschritte freigeben
				}
			}

			prevTime = stepEndTime;
			prevTemp = prevStepTemp;

			if (confirmStart)
			{
				// nach dem Einmaischen von der Einmaischtemperatur auf die Rasttemperatur (meist abkühlend).
				// Auch ohne eigene Einmaischtemperatur: das Malz kühlt die Maische ab, die Haltezeit beginnt
				// erst bei Rasttemperatur (früher lief sie sofort, großteils darunter)
				auto settle = new ExecutionStep();
				settle->time = prevTime + seconds(10);
				settle->temperature = step->temperature;
				settle->extendIfNeeded = true;
				annotate(settle, step, rampTarget, false);
				settle->settle = true;
				this->executionSteps.insert(std::make_pair(stepIndex++, settle));
				insertions.emplace_back(nominalHere + step->stepTime, 10);
				prevTime = settle->time;
				prevTemp = step->temperature;
			}
		}
		else
		{
			// direkt auf die Temperatur (10 s), beim Fortsetzen mit Überzeit, falls sie gefallen ist
			auto stepEndTime = prevTime + seconds(10);

			auto execStep = new ExecutionStep();
			execStep->time = stepEndTime;
			execStep->temperature = (float)step->temperature;
			execStep->extendIfNeeded = step->extendStepTimeIfNeeded || resumeHold || resumeMashedIn;
			annotate(execStep, step, stepStartTemp, false);
			execStep->settle = resumeHold || resumeMashedIn;
			execStep->resumeHoldSeconds = resumeHold ? firstHoldSeconds : -1;

			this->executionSteps.insert(std::make_pair(stepIndex, execStep));
			stepIndex++;
			insertions.emplace_back(nominalHere, 10);

			ESP_LOGI(TAG, "Time:%s, Temp:%f Extend:%d", this->to_iso_8601(prevTime).c_str(), (float)step->temperature, execStep->extendIfNeeded);

			prevTime = stepEndTime;
			prevTemp = (float)step->temperature;
		}

		// for the hold time we just need add one point
		holdStart[mashStepIndex] = prevTime;
		auto holdEndTime = resumeHold ? prevTime + seconds(firstHoldSeconds) : prevTime + minutes(step->time);

		auto holdStep = new ExecutionStep();
		holdStep->time = holdEndTime;
		holdStep->temperature = (float)step->temperature;
		holdStep->extendIfNeeded = false;
		annotate(holdStep, step, step->temperature, true);
		if (step->confirmAtEnd)
		{
			holdStep->confirmAfter = true;
			holdStep->confirmKind = "end";
		}

		this->executionSteps.insert(std::make_pair(stepIndex, holdStep));
		stepIndex++;
		holdEnd[mashStepIndex] = holdEndTime;

		prevTime = holdEndTime;
		prevTemp = step->temperature;

		ESP_LOGI(TAG, "Hold Time:%s, Temp:%f ", this->to_iso_8601(holdEndTime).c_str(), (float)step->temperature);
	}

	// Hinweise
	for (auto const &notification : this->notifications)
	{
		delete notification;
	}
	this->notifications.clear();

	double startNominal = nominalStart[startStep];
	int sourceIndex = 0;
	for (auto const &notification : schedule->notifications)
	{
		auto n = new Notification();
		n->name = notification->name;
		n->message = notification->message;
		n->timeFromStart = notification->timeFromStart;
		n->buzzer = notification->buzzer; // früher nicht übernommen -> Summer immer an
		n->ref = notification->ref;
		n->stepIndex = notification->stepIndex;
		n->sourceIndex = sourceIndex++;

		if (n->ref == "start")
		{
			double nominal = notification->timeFromStart - startNominal;
			if (nominal < 0)
			{
				n->done = true; // gehört zu übersprungenen Rasten
			}
			int inserted = 0;
			for (auto &[at, secs] : insertions)
			{
				if (at <= nominal + 1e-6)
				{
					inserted += secs;
				}
			}
			n->timePoint = execStep0->time + seconds((int64_t)std::llround(std::max(0.0, nominal) * 60) + inserted);
		}
		else
		{
			int idx = std::clamp(n->stepIndex, 0, (int)schedule->steps.size() - 1);
			if (idx < startStep)
			{
				n->done = true;
				n->timePoint = execStep0->time;
			}
			else if (n->ref == "stepStart")
			{
				n->timePoint = holdStart[idx] + minutes(n->timeFromStart);
			}
			else
			{
				n->timePoint = std::max(holdStart[idx], holdEnd[idx] - minutes(n->timeFromStart));
			}
		}
		this->notifications.push_back(n);
	}
	std::stable_sort(this->notifications.begin(), this->notifications.end(), [](Notification *a, Notification *b)
					 { return a->timePoint < b->timePoint; });

	// increate version so client can follow changes
	this->runningVersion++;
	return this->executionSteps.size() > 1;
}

void BrewEngine::recalculateScheduleAfterOverTime()
{
	ESP_LOGI(TAG, "Recalculate Schedule after OverTime");

	int currentStepIndex = this->currentMashStep;

	auto currentPos = this->executionSteps.find(currentStepIndex);

	if (currentPos == this->executionSteps.end())
	{
		ESP_LOGE(TAG, "Steps not availible anymore");
		this->stopUnlocked();
		return;
	}

	auto currentStep = currentPos->second;
	system_clock::time_point plannedEnd = currentStep->time;

	system_clock::time_point now = std::chrono::system_clock::now();
	auto extraSeconds = chrono::duration_cast<chrono::seconds>(now - plannedEnd).count();

	for (auto it = currentPos; it != this->executionSteps.end(); ++it)
	{
		auto step = it->second;
		auto newTime = step->time + seconds(extraSeconds);

		string iso_string = this->to_iso_8601(step->time);
		string iso_string2 = this->to_iso_8601(newTime);

		ESP_LOGI(TAG, "Time Changend From: %s, To:%s ", iso_string.c_str(), iso_string2.c_str());

		step->time = newTime;
	}

	// also increase notifications
	for (auto &notification : this->notifications)
	{
		auto newTime = notification->timePoint + seconds(extraSeconds);

		string iso_string = this->to_iso_8601(notification->timePoint);
		string iso_string2 = this->to_iso_8601(newTime);

		ESP_LOGI(TAG, "Notification Time Changend From: %s, To:%s ", iso_string.c_str(), iso_string2.c_str());

		notification->timePoint = newTime;
	}

	// increate version so client can follow changes
	this->runningVersion++;
}

bool BrewEngine::ConsumeExternalStopRequest()
{
	return this->extStopRequest.exchange(false);
}

bool BrewEngine::ConsumeExternalAbortRequest()
{
	return this->extAbortRequest.exchange(false);
}

void BrewEngine::ExternalConnectionChanged(int connections)
{
	std::lock_guard<std::recursive_mutex> lock(this->stateMutex);
	if (connections > 0)
	{
		this->logEvent("app", "App connected");
	}
	else if ((this->controlRun && this->extOwnsRun) || this->extApplied.delayedStart || this->extApplied.session)
	{
		// wie beim echten G30: die Session läuft weiter (Schutzgrenzen gelten weiter), auch ein
		// geplanter verzögerter Heizstart. Deutlich melden, damit niemand mit einer laufenden
		// Session ohne App rechnet.
		string what = this->controlRun && this->extOwnsRun ? "the app session continues heating" : (this->extApplied.delayedStart ? "a delayed heat start by the app is still scheduled" : "the app session continues");
		this->logEvent("app", "App disconnected; " + what + " (stop on the device or in the web interface if needed)");
		// Summer höchstens alle 10 min (schwaches BLE trennt und verbindet oft)
		int64_t nowUs = esp_timer_get_time();
		if (nowUs - this->extDisconnectNotifyUs > 10LL * 60 * 1000000)
		{
			this->extDisconnectNotifyUs = nowUs;
			this->raiseEvent("notification", "App disconnected", what, true, 2);
		}
	}
	else
	{
		this->logEvent("app", "App disconnected");
	}
}

void BrewEngine::stop()
{
	std::lock_guard<std::recursive_mutex> lock(this->stateMutex);
	this->stopUnlocked();
}

void BrewEngine::stopUnlocked(bool latchExternal, bool keepRunState)
{
	if (latchExternal)
	{
		// Stop durch Web, Taster, Übertemperatur oder Plausibilitätsprüfung: die App-Session endet
		// im G30-Kern vollständig (auch ein geplanter verzögerter Heizstart, der ohne laufende
		// Regelung nicht sichtbar ist). Bis der Kern "Heizung aus" meldet, wird Heizen ignoriert.
		this->extAbortRequest = true;
		if (this->extApplied.heat || this->extOwnsRun || this->extActive)
		{
			this->extBlocked = true;
			this->extStopRequest = true;
			ESP_LOGW(TAG, "External control blocked until the app switches heating off");
		}
	}
	// zuerst abschalten, dann alles andere (Protokoll, NVS)
	bool wasRunning = this->controlRun;
	bool saveForResume = keepRunState && wasRunning && !this->extOwnsRun;
	this->controlRun = false;
	++this->controlGeneration; // laufende Tasks dieser Runde beenden sich
	this->pidOutput = 0;
	this->allHeatersOff(); // sofort, nicht erst nach dem nächsten outputLoop-Durchlauf

	if (saveForResume)
	{
		// aktuellen Stand sichern (die Heizung ist schon aus). Darf den Rest des Stopps nie verhindern
		// (bad_alloc bei knappem Heap): dann bleibt der letzte gespeicherte Stand.
		try
		{
			this->saveRunState(true, true);
		}
		catch (...)
		{
			ESP_LOGE(TAG, "Could not save the run state while stopping");
		}
	}
	this->detectedBoilC = NAN; // Anzeige/Übertemperaturgrenze im Leerlauf wieder mit dem eingestellten Siedepunkt

	bool wasOwnedByApp = this->extOwnsRun;
	this->extOwnsRun = false;
	this->paused = false;
	this->boostStatus = Off;
	this->inOverTime = false;
	this->manualOverrideOutput = std::nullopt; // Override nicht in den nächsten Lauf übernehmen
	this->overrideTargetTemperature = std::nullopt; // Sollwert nicht in den nächsten Lauf übernehmen
	this->awaitingConfirm.reset();
	this->heatWaitPump = false;
	this->mashInConfirmed = false;
	this->statusText = this->resumeInfo.is_null() ? "Idle" : "Resumable";
	if (saveForResume)
	{
		// Schutzabschaltung, nach der Weiterbrauen sinnvoll sein kann: Lauf bleibt fortsetzbar
		// (früher verworfen, z. B. nach einer Task-Ausnahme oder einer vergessenen Pause)
		try
		{
			this->readRunState();
		}
		catch (...)
		{
			this->resumeInfo = nullptr; // nach dem Neustart wird der gespeicherte Stand erneut gelesen
		}
		this->statusText = this->resumeInfo.is_null() ? "Idle" : "Resumable";
	}
	else if (wasRunning && !wasOwnedByApp)
	{
		// bewusst beendet: nichts fortzusetzen. Ein Stop im Leerlauf verwirft keinen fortsetzbaren
		// Lauf (dafür gibt es DiscardRun)
		this->clearRunState();
		this->statusText = "Idle";
	}
}

void BrewEngine::taskException(const char *task, const char *what, uint32_t generation, bool checkGeneration)
{
	ESP_LOGE(TAG, "Exception in %s task: %s", task, what);
	std::lock_guard<std::recursive_mutex> lock(this->stateMutex);
	if (!checkGeneration || this->controlGeneration == generation)
	{
		// zuerst abschalten, ohne Speicher anzufordern (bei bad_alloc würde jede Allokation erneut werfen)
		this->allHeatersOff();
	}
	try
	{
		string msg = string("Internal error in the ") + task + " task (" + what + "); restart the device";
		if (!checkGeneration)
		{
			// Messtask beendet: ohne neue Messwerte wird der Wert nach 10 s ungültig (Heizung aus);
			// bis zum Neustart keinen Lauf mehr zulassen
			this->configFault = msg;
		}
		if (!checkGeneration || this->controlGeneration == generation)
		{
			if (this->controlRun)
			{
				// Lauf bleibt fortsetzbar: nach dem Neustart ResumeRun (früher verworfen)
				this->safetyStop("TASK_EXCEPTION", msg, "Fault", true);
			}
			else
			{
				this->logEvent("fault", msg);
			}
		}
	}
	catch (...)
	{
		// kein Speicher für die Meldung: Regelung trotzdem vollständig beenden (Heizung ist bereits aus);
		// die App darf ohne Quittung nicht wieder heizen
		this->controlRun = false;
		++this->controlGeneration;
		this->allHeatersOff();
		this->faultAcked = false;
		this->extOwnsRun = false;
		this->extApplied.heat = false;
		this->extBlocked = true;
		this->extStopRequest = true;
		this->extAbortRequest = true;
		this->paused = false;
		this->awaitingConfirm.reset();
		this->statusText = "Fault";
		if (this->stir_PIN)
		{
			this->stirRun = false; // Pumpe aus (wie stopStir, ohne Allokation)
			++this->stirGeneration;
			gpio_set_level(this->stir_PIN, this->gpioLow);
			this->stirOutputOn = false;
		}
	}
}

void BrewEngine::idleHeatingFault(float tempC)
{
	char buf[200];
	snprintf(buf, sizeof(buf), "Temperature rises without a running program (%.1f °C): heater output stuck or wrong output polarity. "
							   "Heater outputs disabled; check the wiring and confirm the output polarity again.",
			 tempC);
	ESP_LOGE(TAG, "%s", buf);
	// alle Heizerausgänge hochohmig: aus bei beiden Polaritäten (ein klebendes Relais hilft das nicht,
	// dann bleibt nur der Alarm)
	for (auto const &heater : this->heaters)
	{
		heater->burn = false;
		if (heater->pinNr > GPIO_NUM_0 && validOutputPin(heater->pinNr))
		{
			this->setHighImpedance(heater->pinNr);
		}
	}
	this->outputsEnabled = false;
	this->configFault = buf; // kein Start bis zum Neustart
	if (this->settingsManager->IsOpen() && this->settingsManager->Exists("outPolConf"))
	{
		// nach dem Neustart bleiben die Ausgänge hochohmig, bis die Polarität bewusst bestätigt ist
		this->settingsManager->Erase("outPolConf");
	}
	this->faultMessage = buf;
	this->faultCode = "IDLE_HEATING";
	this->faultAcked = false;
	this->statusText = "Fault";
	this->logEvent("fault", string("IDLE_HEATING: ") + buf);
	this->raiseEvent("fault", "IDLE_HEATING", buf, true, 3);
}

void BrewEngine::safetyStop(const string &code, const string &message, const char *status, bool keepRun)
{
	ESP_LOGE(TAG, "Safety shutdown %s: %s", code.c_str(), message.c_str());
	this->stopUnlocked(true, keepRun);
	if (this->stirRun)
	{
		// Pumpe nicht trocken weiterlaufen lassen (Trockenlauf, Fühler außerhalb ...)
		this->stopStir();
		this->extStirOwned = false;
	}
	this->faultMessage = message;
	this->faultCode = code;
	this->faultAcked = false;
	this->statusText = status;
	this->logEvent("fault", code + ": " + message);
	this->raiseEvent("fault", code, message, true, 3);
}

void BrewEngine::logEvent(const string &type, const string &text)
{
	this->eventLog.add((uint32_t)time(0), type, text);
	this->logRemote(text);
}

uint32_t BrewEngine::raiseEvent(const string &kind, const string &name, const string &message, bool buzzer, uint8_t beeps)
{
	uint32_t seq = this->notifyLog.push(kind, name, message, (uint32_t)time(0), buzzer);
	if (buzzer)
	{
		this->Beep(beeps);
		this->lastRepeatBeepUs = esp_timer_get_time();
	}
	return seq;
}

void BrewEngine::repeatAlarm(int64_t nowUs)
{
	// Unquittierte Hinweise/Alarme alle 30 s wiederholen (höchstens 20 min lang). Früher piepte ein
	// Hinweis genau einmal; wer gerade nicht am Kessel stand, verpasste die Hopfengabe.
	// neuester offener Eintrag, der jünger als 20 min ist (ein alter unquittierter Hinweis darf
	// neue Alarme nicht stummschalten)
	auto open = this->notifyLog.newestOpen(true, (uint32_t)std::max<int64_t>(0, (int64_t)time(0) - 20 * 60));
	if (!open || nowUs - this->lastRepeatBeepUs < 30LL * 1000000)
	{
		return;
	}
	this->lastRepeatBeepUs = nowUs;
	this->Beep(open->kind == "fault" ? 3 : (open->kind == "notification" ? 1 : 2));
}

void BrewEngine::fireNotification(Notification *notification)
{
	if (notification->done)
	{
		return;
	}
	notification->done = true;
	ESP_LOGI(TAG, "Notify %s", notification->name.c_str());
	this->logEvent("notification", notification->name + (notification->message.empty() ? "" : ": " + notification->message));
	this->raiseEvent("notification", notification->name, notification->message, notification->buzzer, 1);
}

bool BrewEngine::confirm(std::optional<uint32_t> seq)
{
	if (!this->awaitingConfirm.has_value() || (seq.has_value() && seq.value() != this->awaitingConfirm->seq))
	{
		return false;
	}
	auto pos = this->executionSteps.find(this->currentMashStep);
	if (pos != this->executionSteps.end())
	{
		pos->second->confirmAfter = false; // der nächste Takt geht weiter
		if (pos->second->confirmKind == "start")
		{
			// Malz ist drin, die Maische liegt jetzt unter der Einmaischtemperatur: dieser Schritt darf
			// nicht in die Überzeit gehen (sonst heizt er die Maische zurück auf strikeTemp)
			pos->second->extendIfNeeded = false;
			this->mashInConfirmed = true;
			if (this->overrideTargetTemperature.has_value())
			{
				// ein beim Warten aufs Einmaischen gesetzter Sollwert galt für die Einmaischtemperatur,
				// nicht für die Rast (früher galt er für die ganze Rast, z. B. 75 statt 67 °C)
				this->overrideTargetTemperature = std::nullopt;
				this->logEvent("control", "Manual target cleared after mash-in; the rest temperature applies");
			}
		}
		this->inOverTime = false;
	}
	this->notifyLog.ackOne(this->awaitingConfirm->seq);
	this->logEvent("confirm", "Confirmed: " + this->awaitingConfirm->name);
	this->awaitingConfirm.reset();
	this->resetPitTime = true;
	this->runningVersion++;
	this->saveRunState(true);
	return true;
}

void BrewEngine::applyStepPump(const string &pump)
{
	if (!this->stir_PIN || pump == "keep")
	{
		return;
	}
	if (pump == "on")
	{
		this->startStir(json{{"max", 60}, {"intervalStart", 0}, {"intervalStop", 60}});
	}
	else if (pump == "off" && this->stirRun)
	{
		if (this->heatRequiresPump)
		{
			// sonst stünde die Heizung bis zum Rastende (z. B. nach Fortsetzen mit geänderter Einstellung)
			this->logEvent("pump", "Pump kept running: heating requires the pump");
			this->extStirOwned = false;
			return;
		}
		this->stopStir();
	}
	this->extStirOwned = false;
}

float BrewEngine::expectedRateKPerMin()
{
	if (this->kettleVolumeL == 0)
	{
		return NAN;
	}
	uint32_t watts = 0;
	for (auto const &heater : this->heaters)
	{
		if (heater->useForMash && heater->pinNr != GPIO_NUM_0)
		{
			watts += heater->watt;
		}
	}
	// Wasser 4186 J/(kg K), ~85 % Wirkungsgrad (Verluste, Kessel), Malz ignoriert (konservativ höher)
	return watts * 60.0f * 0.85f / (4186.0f * this->kettleVolumeL);
}

// ---------------------------------------------------------------- Fortsetzen nach Neustart
// Während eines Laufs wird alle 60 s (und bei jedem Rastwechsel) ein kleiner Datensatz ins NVS
// geschrieben. Nach Stromausfall, Watchdog oder Absturz meldet das Gerät "Resumable" und heizt NICHT
// von selbst; der Brauer entscheidet (ResumeRun / DiscardRun). Bewusstes Stoppen löscht den Datensatz.
void BrewEngine::saveRunState(bool force, bool stopping)
{
	if ((!this->controlRun && !stopping) || this->extOwnsRun)
	{
		return;
	}
	int64_t nowUs = esp_timer_get_time();
	if (!force && nowUs - this->lastRunSaveUs < 60LL * 1000000)
	{
		return;
	}
	auto now = std::chrono::system_clock::now();
	if (this->ctlClockValid)
	{
		// Uhrsprung (SNTP), den der Ablauf noch nicht verschoben hat: jetzt gespeicherte Restzeiten
		// wären falsch (z. B. alle 0 -> beim Fortsetzen sofort Rastende). Nächste Runde speichern.
		auto jump = chrono::duration_cast<chrono::seconds>((now - this->ctlLastSystem) - (std::chrono::steady_clock::now() - this->ctlLastSteady)).count();
		if (jump > 5 || jump < -5)
		{
			// ein erzwungenes Speichern (Rastwechsel, Bestätigung) nicht verlieren: im nächsten Takt
			this->runSavePending = this->runSavePending || force;
			return;
		}
	}
	this->lastRunSaveUs = nowUs;
	this->runSavePending = false;

	json rec;
	rec["v"] = 1;
	rec["unit"] = (int)this->temperatureScale;
	rec["savedAt"] = (int64_t)time(0);
	rec["boil"] = this->boilRun;
	rec["paused"] = (bool)this->paused;
	if (this->overrideTargetTemperature.has_value())
	{
		rec["override"] = this->overrideTargetTemperature.value();
	}
	if (this->runningSchedule)
	{
		rec["name"] = this->selectedMashScheduleName;
		if (!this->runScheduleSaved)
		{
			this->settingsManager->Write("runSched", json::to_msgpack(this->runningSchedule->to_json()));
			this->runScheduleSaved = true;
		}
		rec["sched"] = true; // Plan liegt unter "runSched"
		auto pos = this->executionSteps.find(this->currentMashStep);
		if (pos == this->executionSteps.end())
		{
			return;
		}
		int mashStep = std::max(0, pos->second->mashStepIndex);
		auto last = pos;
		for (auto it = pos; it != this->executionSteps.end() && it->second->mashStepIndex == mashStep; ++it)
		{
			last = it;
		}
		bool hold = pos->second->hold && !this->inOverTime;
		int64_t remaining = 0;
		if (hold)
		{
			remaining = std::max<int64_t>(0, chrono::duration_cast<chrono::seconds>(last->second->time - now).count());
		}
		else if (pos->second->resumeHoldSeconds >= 0)
		{
			// Wiederaufheizen nach einem Neustart in der Haltezeit: weiterhin die alte Resthaltezeit
			// (sonst begänne die Rast nach einem zweiten Ausfall von vorn, inkl. Einmaischen)
			hold = true;
			remaining = pos->second->resumeHoldSeconds;
		}
		rec["stepIndex"] = mashStep;
		rec["stepName"] = pos->second->name;
		rec["hold"] = hold;
		rec["mashedIn"] = this->mashInConfirmed && !hold;
		rec["remaining"] = remaining;
		json notif = json::array();
		// In der Überzeit (auch beim Wiederaufheizen nach Fortsetzen) werden Hinweiszeiten erst am Ende
		// der Überzeit verschoben: Restzeit dann ab dem geplanten Schrittende rechnen, nicht ab jetzt
		// (sonst schrumpfte sie während der Überzeit und der Hinweis kam nach dem Fortsetzen zu früh).
		auto ref = this->inOverTime && pos->second->time < now ? pos->second->time : now;
		for (auto &n : this->notifications)
		{
			int64_t r = n->done ? -1 : std::max<int64_t>(0, chrono::duration_cast<chrono::seconds>(n->timePoint - ref).count());
			notif.push_back(json::array({n->sourceIndex, r}));
		}
		rec["notif"] = notif;
	}
	else
	{
		rec["manualTarget"] = this->targetTemperature;
	}
	this->settingsManager->Write("runState", json::to_msgpack(rec));
}

void BrewEngine::clearRunState()
{
	this->resumeInfo = nullptr;
	this->runScheduleSaved = false;
	if (this->settingsManager->Exists("runState"))
	{
		this->settingsManager->Erase("runState");
	}
	if (this->settingsManager->Exists("runSched"))
	{
		this->settingsManager->Erase("runSched");
	}
}

void BrewEngine::readRunState()
{
	this->resumeInfo = nullptr;
	if (!this->settingsManager->Exists("runState"))
	{
		return;
	}
	json rec = json::from_msgpack(this->settingsManager->Read("runState", vector<uint8_t>{}), true, false);
	if (rec.is_object() && rec.value("sched", false))
	{
		json sched = this->settingsManager->Exists("runSched") ? json::from_msgpack(this->settingsManager->Read("runSched", vector<uint8_t>{}), true, false) : json();
		if (sched.is_object())
		{
			rec["schedule"] = sched;
		}
		else
		{
			rec = json(); // Plan fehlt: ungültig
		}
	}
	bool valid = rec.is_object() && rec.value("v", 0) == 1 && rec.value("unit", -1) == (int)this->temperatureScale;
	if (valid && rec.contains("schedule"))
	{
		try
		{
			MashSchedule check;
			check.from_json(rec["schedule"]);
			int idx = rec.value("stepIndex", -1);
			valid = idx >= 0 && idx < (int)check.steps.size() && this->validateSchedule(&check).empty();
		}
		catch (const std::exception &e)
		{
			valid = false;
		}
	}
	else if (valid)
	{
		valid = rec.contains("manualTarget") && rec["manualTarget"].is_number() && rec["manualTarget"].get<double>() > 0;
	}
	if (!valid)
	{
		ESP_LOGW(TAG, "Discarding invalid saved run");
		this->settingsManager->Erase("runState");
		return;
	}
	this->resumeInfo = rec;
	this->statusText = "Resumable";
	ESP_LOGW(TAG, "Interrupted run found (reset reason %s); waiting for ResumeRun or DiscardRun", this->resetReason.c_str());
}

bool BrewEngine::resumeRun(string *error, string *code)
{
	auto fail = [&](const char *c, const string &msg)
	{
		if (error)
			*error = msg;
		if (code)
			*code = c;
		return false;
	};
	if (this->resumeInfo.is_null())
	{
		return fail("INVALID", "Nothing to resume");
	}
	if (this->controlRun)
	{
		return fail("ALREADY_RUNNING", "A program is already running");
	}
	if (!this->configFault.empty())
	{
		return fail("CONFIG_FAULT", this->configFault);
	}
	if (!this->faultAcked)
	{
		return fail("FAULT_UNACKED", "Acknowledge the last safety shutdown first");
	}
	{
		// dieselben Voraussetzungen wie beim Start (Einstellungen können sich seit dem Speichern geändert haben)
		string hwCode;
		string hwError = this->hardwareStartCheck(&hwCode);
		if (!hwError.empty())
		{
			return fail(hwCode.c_str(), hwError);
		}
	}
	json rec = this->resumeInfo;
	if (rec.value("unit", -1) != (int)this->temperatureScale)
	{
		// alle Temperaturen des Laufs sind in der damaligen Einheit gespeichert
		return fail("INVALID", "The temperature scale was changed since the run was saved; switch it back or discard the run");
	}
	if (rec.contains("schedule"))
	{
		try
		{
			MashSchedule check;
			check.from_json(rec["schedule"]);
			check.sort_steps();
			string schedCode;
			string schedError = this->scheduleStartCheck(&check, rec.value("stepIndex", 0), &schedCode);
			if (!schedError.empty())
			{
				return fail(schedCode.c_str(), schedError);
			}
		}
		catch (const std::exception &e)
		{
			return fail("INVALID", "Saved schedule could not be loaded");
		}
	}

	this->paused = false;
	this->faultMessage.clear();
	this->faultCode.clear();
	this->awaitingConfirm.reset();
	this->inOverTime = false;
	this->boostStatus = Off;
	this->overrideTargetTemperature = std::nullopt;
	this->manualOverrideOutput = std::nullopt;
	this->heatWaitPump = false;
	this->mashInConfirmed = rec.value("mashedIn", false) || rec.value("hold", false);
	this->runScheduleSaved = false;
	for (auto const &step : this->executionSteps)
	{
		delete step.second;
	}
	this->executionSteps.clear();

	bool withSchedule = rec.contains("schedule");
	if (withSchedule)
	{
		auto schedule = std::make_unique<MashSchedule>();
		schedule->from_json(rec["schedule"]);
		schedule->sort_steps();
		schedule->sort_notifications();
		this->runningSchedule = std::move(schedule);
		this->selectedMashScheduleName = rec.value("name", this->runningSchedule->name);
		bool hold = rec.value("hold", false);
		int remaining = (int)std::max<int64_t>(0, rec.value("remaining", (int64_t)0));
		if (!this->loadSchedule(rec["stepIndex"].get<int>(), hold ? remaining : -1, rec.value("mashedIn", false)))
		{
			this->runningSchedule.reset();
			return fail("INVALID", "Saved schedule could not be loaded");
		}
		// Hinweise: erledigte bleiben erledigt, offene mit ihrer Restzeit zum Zeitpunkt des Speicherns
		auto now = std::chrono::system_clock::now();
		int stepIndex = rec["stepIndex"].get<int>();
		// Ende der (neu berechneten) Aufheizphase der aktuellen Rast
		auto rampEnd = now;
		for (auto &[key, step] : this->executionSteps)
		{
			if (step->mashStepIndex != stepIndex)
			{
				continue;
			}
			if (step->hold)
			{
				break;
			}
			rampEnd = step->time;
		}
		if (rec.contains("notif") && rec["notif"].is_array())
		{
			for (auto &entry : rec["notif"])
			{
				if (!entry.is_array() || entry.size() != 2)
				{
					continue;
				}
				if (!entry[0].is_number_integer() || !entry[1].is_number_integer())
				{
					continue;
				}
				int src = entry[0].get<int>();
				int64_t r = entry[1].get<int64_t>();
				for (auto &n : this->notifications)
				{
					if (n->sourceIndex == src)
					{
						n->done = r < 0;
						// Neustart in der Aufheizphase: die Rast beginnt neu, Hinweise mit Bezug auf eine Rast
						// (stepStart/stepEnd) liegen auf der neu berechneten Zeitachse richtig. Sonst (Haltezeit,
						// Bezug Programmstart) gilt die gespeicherte Restzeit.
						// Hinweise einer früheren Rast (stepIndex < aktuelle) hat loadSchedule als "jetzt" markiert:
						// dort gilt die gespeicherte Restzeit (früher kamen sie sofort).
						bool keepComputed = !hold && n->ref != "start" && n->stepIndex >= stepIndex;
						if (r >= 0 && !keepComputed)
						{
							n->timePoint = now + seconds(r);
							if (!hold && n->ref == "start" && rampEnd > now)
							{
								// Aufheizen beginnt neu: nicht vor dem Ende der Aufheizphase (z. B. "Malz
								// einmaischen" kam sonst sofort bei 50 °C statt bei Rasttemperatur)
								n->timePoint = std::max(n->timePoint, rampEnd);
							}
						}
					}
				}
			}
			std::stable_sort(this->notifications.begin(), this->notifications.end(), [](Notification *a, Notification *b)
							 { return a->timePoint < b->timePoint; });
		}
		this->currentMashStep = 1;
		// erstes Ziel sofort setzen: sonst sah der erste PID-Takt evtl. das Ziel des letzten Laufs
		// (z. B. 100 °C nach dem Kochen -> Kochmodus mit 100 % für einen Takt)
		auto first = this->executionSteps.find(1);
		if (first != this->executionSteps.end())
		{
			this->targetTemperature = first->second->temperature;
		}
	}
	else
	{
		this->runningSchedule.reset();
		this->selectedMashScheduleName.clear();
		this->targetTemperature = rec["manualTarget"].get<float>();
		this->boilRun = rec.value("boil", false);
	}

	this->extOwnsRun = false;
	this->runStartUs = esp_timer_get_time();
	// Kochzeit NICHT zurücksetzen: nach einer Schutzabschaltung im Kochen (z. B. MAX_OVERTIME, Task-
	// Ausnahme) erlaubte das Fortsetzen sonst ein zweites volles Kochen. pidLoop vergisst sie nach
	// 30 min ohne Kochen; nach einem Neustart beginnt sie ohnehin bei null.
	this->ctlClockValid = false; // Uhrenabgleich gehört zur neuen Runde
	// Pause und manueller Sollwert gelten weiter (früher nach dem Fortsetzen verloren)
	if (withSchedule && rec.contains("override") && rec["override"].is_number())
	{
		this->overrideTargetTemperature = rec["override"].get<float>();
		this->targetTemperature = this->overrideTargetTemperature.value();
	}
	this->paused = rec.value("paused", false);
	this->startControlTasks(withSchedule);
	if (!this->controlRun)
	{
		// gespeicherten Lauf behalten (stopUnlocked hätte ihn gelöscht): erneut schreiben
		rec.erase("sched"); // Plan steht in rec (runSched wurde ggf. gelöscht)
		this->settingsManager->Write("runState", json::to_msgpack(rec));
		this->resumeInfo = rec;
		this->statusText = "Resumable";
		return fail("OTHER", "Control tasks could not be started");
	}
	this->resumeInfo = nullptr;
	this->statusText = "Running";
	this->logEvent("resume", "Resumed after restart (" + this->resetReason + ")");
	this->saveRunState(true);
	return true;
}

void BrewEngine::allHeatersOff()
{
	int64_t nowUs = esp_timer_get_time();
	for (auto const &heater : this->heaters)
	{
		if (heater->burn)
		{
			heater->lastSwitchUs = nowUs; // Mindest-Auszeit gilt auch nach einer Abschaltung
		}
		heater->burn = false;
		heater->burnTime = 0;
		if (heater->pinNr != GPIO_NUM_0)
		{
			gpio_set_level(heater->pinNr, this->gpioLow);
		}
	}
}

bool BrewEngine::temperatureValid()
{
	int64_t last = this->lastValidTemperatureUs;
	return std::isfinite(this->temperature) && last > 0 && (esp_timer_get_time() - last) < 10 * 1000 * 1000;
}

void BrewEngine::shiftRunningTimes(std::chrono::seconds delta)
{
	for (auto &[key, step] : this->executionSteps)
	{
		step->time += delta;
	}
	for (auto &notification : this->notifications)
	{
		notification->timePoint += delta;
	}
	this->stirStartCycle += delta;
	this->runningVersion++;
}

void BrewEngine::startStir(const json &stirConfig)
{
	std::lock_guard<std::recursive_mutex> lock(this->stateMutex);

	if (!this->stir_PIN)
	{
		ESP_LOGW(TAG, "StirPin is not configured, ignoring startStir!");
		return;
	}

	uint16_t timeSpan = this->stirTimeSpan;
	uint16_t intervalStart = this->stirIntervalStart;
	uint16_t intervalStop = this->stirIntervalStop;

	if (stirConfig.is_object())
	{
		if (stirConfig.contains("max") && stirConfig["max"].is_number())
		{
			timeSpan = (int)std::clamp<double>(stirConfig["max"].get<double>(), 1, 1440);
		}
		if (stirConfig.contains("intervalStart") && stirConfig["intervalStart"].is_number())
		{
			intervalStart = (int)std::clamp<double>(stirConfig["intervalStart"].get<double>(), 0, 1440);
		}
		if (stirConfig.contains("intervalStop") && stirConfig["intervalStop"].is_number())
		{
			intervalStop = (int)std::clamp<double>(stirConfig["intervalStop"].get<double>(), 0, 1440);
		}
	}
	intervalStop = std::min(intervalStop, timeSpan);
	intervalStart = std::min(intervalStart, intervalStop);

	this->stirTimeSpan = timeSpan;
	this->stirIntervalStart = intervalStart;
	this->stirIntervalStop = intervalStop;
	this->stirStartCycle = std::chrono::system_clock::now();
	this->stirStatusText = "Running";

	if (this->stirRun)
	{
		return; // läuft bereits: nur Konfiguration übernehmen (früher zweiter Task)
	}
	this->stirRun = true;
	auto arg = new LoopArg{this, ++this->stirGeneration};
	if (xTaskCreate(&this->stirLoop, "stirloop_task", 4096, arg, 10, &this->stirLoopHandle) != pdPASS)
	{
		delete arg;
		this->stirRun = false;
		this->stirStatusText = "Idle";
	}
}

void BrewEngine::stopStir()
{
	std::lock_guard<std::recursive_mutex> lock(this->stateMutex);

	if (!this->stir_PIN)
	{
		ESP_LOGW(TAG, "StirPin is not configured, ignoring stopStir!");
		return;
	}

	this->stirRun = false;
	++this->stirGeneration;

	// stop at once
	gpio_set_level(this->stir_PIN, this->gpioLow);
	this->stirOutputOn = false;

	this->stirStatusText = "Idle";
}

void BrewEngine::stirLoop(void *arg)
{
	auto loopArg = (LoopArg *)arg;
	BrewEngine *instance = loopArg->engine;
	uint32_t generation = loopArg->generation;
	delete loopArg;

	auto alive = [&]()
	{ return instance->run && instance->stirRun && instance->stirGeneration == generation; };

	while (alive())
	{
		{
			std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
			if (!alive())
			{
				break;
			}

			if (instance->stirIntervalStart == 0 && instance->stirIntervalStop == instance->stirTimeSpan)
			{
				// always on, just set high and wait for end
				gpio_set_level(instance->stir_PIN, instance->gpioHigh);
				instance->stirOutputOn = true;
			}
			else
			{
				system_clock::time_point now = std::chrono::system_clock::now();

				auto startStirTime = instance->stirStartCycle + minutes(instance->stirIntervalStart);
				auto stopStirTime = instance->stirStartCycle + minutes(instance->stirIntervalStop);
				auto cycleEnd = instance->stirStartCycle + minutes(instance->stirTimeSpan);

				bool on = now >= startStirTime && now <= stopStirTime;
				gpio_set_level(instance->stir_PIN, on ? instance->gpioHigh : instance->gpioLow);
				instance->stirOutputOn = on;

				// start next cycle (ganze Zyklen überspringen, falls die Uhr gesprungen ist)
				if (now >= cycleEnd && instance->stirTimeSpan > 0)
				{
					auto span = minutes(instance->stirTimeSpan);
					auto cycles = (now - instance->stirStartCycle) / span;
					instance->stirStartCycle += span * cycles;
				}
			}
		}

		instance->noteStack("stir");
		vTaskDelay(pdMS_TO_TICKS(1000));
	}

	// nur abschalten, wenn keine neue Runde läuft (früher konnte der Pin nach Stop high bleiben)
	{
		std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
		if (!instance->stirRun)
		{
			gpio_set_level(instance->stir_PIN, instance->gpioLow);
			instance->stirOutputOn = false;
		}
	}

	vTaskDelete(NULL);
}

void BrewEngine::readLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;

	uint32_t cycle = 0;
	safety::IdleHeatMonitor idleHeat;
	bool idleHeatTripped = false;
	int64_t idleOverAlarmUs = 0;
	auto lastSystem = std::chrono::system_clock::now();
	auto lastSteady = std::chrono::steady_clock::now();

	// Task-Watchdog: hängt die Messung (1-Wire, Lock), startet das Gerät neu statt blind weiterzuheizen
	esp_task_wdt_add(NULL);

	try
	{
	while (instance->run)
	{
		instance->noteStack("read");
		esp_task_wdt_reset();
		vTaskDelay(pdMS_TO_TICKS(200));
		cycle++;

		int nrOfSensors = 0;
		float sum = 0.0;
		float maxC = NAN, minC = NAN;
		bool controlFailed = false; // ein Steuerfühler lieferte in diesem Durchlauf keinen gültigen Wert
		std::vector<std::pair<uint64_t, float>> shownTemps;
		std::vector<uint64_t> lostSensors;

		{
			// Bus und Sensorliste exklusiv; Zustand wird danach unter stateMutex aktualisiert
			std::lock_guard<std::recursive_mutex> sensorLock(instance->sensorMutex);

			// Wandlung aller Fühler gleichzeitig starten (Skip ROM + Convert T): eine Wartezeit von
			// 800 ms statt 800 ms je Fühler. Früher dauerte ein Messzyklus mit 3 Fühlern ~3,5 s.
			bool converted = false;
			if (instance->obh && !instance->sensors.empty())
			{
				esp_err_t err = onewire_bus_reset(instance->obh);
				if (err == ESP_OK)
				{
					const uint8_t convertAll[] = {0xCC, 0x44};
					err = onewire_bus_write_bytes(instance->obh, convertAll, sizeof(convertAll));
				}
				if (err == ESP_OK)
				{
					converted = true;
					vTaskDelay(pdMS_TO_TICKS(800)); // 12 bit
				}
				esp_task_wdt_reset();
			}

			for (auto &[key, sensor] : instance->sensors)
			{
				if (!sensor->handle)
				{
					continue; // beim Booten nicht gefunden
				}
				// getrennte Fühler etwa alle 3 s erneut versuchen
				if (!sensor->connected && (cycle % 3) != 0)
				{
					controlFailed |= sensor->useForControl;
					continue;
				}

				float raw = NAN;
				esp_err_t err = converted ? ds18b20_get_temperature(sensor->handle, &raw) : ESP_ERR_INVALID_STATE;
				// 85 °C (Einschaltwert), 0 °C (Null-Scratchpad mit gültiger CRC), -127, Sprünge
				if (err == ESP_OK && !sensor->filter.accept(raw))
				{
					err = ESP_ERR_INVALID_RESPONSE;
				}

				if (err != ESP_OK)
				{
					// Ein Fehllesen eines Steuerfühlers verfälscht sonst den Mittelwert (anderer Fühler
					// allein, z. B. am Boden): in diesem Durchlauf keinen neuen Mittelwert bilden.
					controlFailed |= sensor->useForControl;
					// nach 3 Fehlern in Folge als getrennt markieren
					if (sensor->connected && ++sensor->failCount >= 3)
					{
						ESP_LOGW(TAG, "Error Reading from [%llu], disabling sensor!", key);
						sensor->connected = false;
						sensor->lastTemp = 0;
						lostSensors.push_back(key);
					}
					continue;
				}

				if (!sensor->connected)
				{
					ESP_LOGI(TAG, "Sensor [%llu] is back", key);
					sensor->connected = true;
				}
				sensor->failCount = 0;
				sensor->lastRawC = raw;

				// Kompensation in °C (früher in der Anzeigeeinheit: derselbe Offset wirkte in °F anders)
				float c = safety::compensate(raw, sensor->compensateAbsolute, sensor->compensateRelative);
				float temperature = instance->temperatureScale == Fahrenheit ? c * 1.8f + 32 : c;

				if (sensor->useForControl)
				{
					sum += temperature;
					nrOfSensors++;
					maxC = std::isfinite(maxC) ? std::max(maxC, c) : c;
					minC = std::isfinite(minC) ? std::min(minC, c) : c;
				}

				sensor->lastTemp = temperature;

				// we also add our temps to a map individualy, might be nice to see bottom and top temp in gui
				if (sensor->show)
				{
					shownTemps.emplace_back(key, temperature);
				}
			}
		}
		esp_task_wdt_reset();

		{
			std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
			int64_t nowUs = esp_timer_get_time();

			for (auto &[key, temp] : shownTemps)
			{
				instance->currentTemperatures.insert_or_assign(key, temp);
			}
			for (auto key : lostSensors)
			{
				instance->currentTemperatures.erase(key);
				instance->logEvent("sensor", "Sensor " + to_string(key) + " lost");
			}

			// Mittelwert nur, wenn ALLE Steuerfühler gültig gelesen wurden. Ohne gültigen Wert bleibt
			// der letzte stehen, wird aber nach 10 s ungültig (Heizung aus, Plan hält an).
			if (nrOfSensors > 0 && !controlFailed)
			{
				instance->temperature = sum / nrOfSensors;
				instance->lastValidTemperatureUs = nowUs;
				instance->maxControlTempC = maxC;
			}
			else if (!instance->temperatureValid())
			{
				instance->maxControlTempC = NAN;
			}

			bool fault = !instance->temperatureValid();
			if (fault != instance->sensorFault)
			{
				instance->sensorFault = fault;
				if (fault)
				{
					ESP_LOGE(TAG, "No valid temperature reading, heating is disabled!");
					instance->logEvent("sensor", "Sensor fault: heating disabled, schedule on hold");
					if (instance->controlRun)
					{
						instance->raiseEvent("notification", "Sensor fault", "No valid temperature reading: heating is off and the schedule is on hold", true, 3);
					}
				}
				else
				{
					ESP_LOGI(TAG, "Temperature reading recovered");
					instance->logEvent("sensor", "Temperature reading recovered");
				}
			}

			if (instance->controlRun)
			{
				// Steuerfühler weichen dauerhaft stark voneinander ab: einer liegt vermutlich außerhalb
				// des Kessels oder am Heizelement
				float spread = (nrOfSensors >= 2 && !controlFailed) ? maxC - minC : NAN;
				if (instance->spreadMonitor.check(nowUs, spread))
				{
					char buf[96];
					snprintf(buf, sizeof(buf), "Control sensors differ by %.1f K for more than 2 min", spread);
					instance->safetyStop("SENSOR_SPREAD", buf, "Fault", true);
				}

				// Übertemperatur am HÖCHSTEN Steuerfühler (früher Mittelwert: ein Fühler am trockenen
				// Heizelement wurde vom zweiten im Wasser verdeckt), Grenze Siedepunkt + 8 K
				float limit = safety::overTemperatureLimitC(instance->activeBoilTempC());
				if (instance->controlRun && std::isfinite(instance->maxControlTempC) && instance->maxControlTempC > limit)
				{
					char buf[96];
					snprintf(buf, sizeof(buf), "Overtemperature %.1f °C (limit %.1f °C)", instance->maxControlTempC, limit);
					instance->safetyStop("OVERTEMP", buf, "Overtemperature");
				}

				// Läufe ohne Plan (manuell, App) haben kein natürliches Ende
				if (instance->controlRun && instance->executionSteps.empty() &&
					nowUs - instance->runStartUs > (int64_t)instance->maxRunHours * 3600 * 1000000)
				{
					instance->safetyStop("MAX_RUN_TIME", "Run without schedule exceeded " + to_string(instance->maxRunHours) + " h");
				}
			}
			else
			{
				instance->spreadMonitor.reset();
			}

			// Leerlauf: stetiger Anstieg oder Übertemperatur ohne laufendes Programm heißt, ein Ausgang
			// heizt trotzdem (falsche Polarität, klebendes Relais/SSR). Früher gab es im Leerlauf gar
			// keine Überwachung.
			if (!instance->controlRun && instance->temperatureValid() && std::isfinite(instance->maxControlTempC))
			{
				float limit = safety::overTemperatureLimitC(instance->activeBoilTempC());
				if (!idleHeatTripped && idleHeat.check(nowUs, instance->maxControlTempC, limit))
				{
					idleHeatTripped = true;
					idleOverAlarmUs = nowUs;
					instance->idleHeatingFault(instance->maxControlTempC);
				}
				else if (idleHeatTripped && (instance->maxControlTempC > limit || instance->maxControlTempC >= instance->activeBoilTempC() - 3.0f) &&
						 nowUs - idleOverAlarmUs > 15LL * 60 * 1000000)
				{
					// Ausgänge sind hochohmig; steigt es trotzdem weiter (klebendes Relais), erneut alarmieren
					// (die Alarmwiederholung endet nach 20 min)
					idleOverAlarmUs = nowUs;
					char buf[120];
					snprintf(buf, sizeof(buf), "Still hot or heating without a program (%.1f °C): disconnect the heater from mains!", instance->maxControlTempC);
					instance->logEvent("fault", buf);
					instance->raiseEvent("fault", "IDLE_HEATING", buf, true, 3);
				}
			}
			else
			{
				idleHeat.reset();
				if (instance->controlRun)
				{
					idleHeatTripped = false;
				}
			}

			// Uhrsprung (erste SNTP-Synchronisation): Protokolle mitverschieben
			auto sysNow = std::chrono::system_clock::now();
			auto steadyNow = std::chrono::steady_clock::now();
			auto jump = chrono::duration_cast<chrono::seconds>((sysNow - lastSystem) - (steadyNow - lastSteady)).count();
			if (jump > 5 || jump < -5)
			{
				instance->tempLog.shift(jump);
				instance->eventLog.shift(jump);
				instance->notifyLog.shift(jump);
			}
			lastSystem = sysNow;
			lastSteady = steadyNow;

			// Verlauf: bei Änderung >= 0,2 K oder spätestens nach 60 s, höchstens alle 10 s
			if (instance->controlRun && instance->temperatureValid())
			{
				int64_t since = nowUs - instance->lastLogPointUs;
				bool changed = !std::isfinite(instance->lastLogPointTemp) ||
							   std::fabs(instance->temperature - instance->lastLogPointTemp) >= instance->kelvinDisplay(0.2f);
				if (instance->lastLogPointUs == 0 || (since >= 10LL * 1000000 && (changed || since >= 60LL * 1000000)))
				{
					instance->tempLog.add((uint32_t)time(0), instance->temperature);
					instance->lastLogPointUs = nowUs;
					instance->lastLogPointTemp = instance->temperature;
				}

				if (instance->mqttEnabled && (cycle % 5) == 0)
				{
					json jPayload;
					jPayload["time"] = to_iso_8601(std::chrono::system_clock::now());
					jPayload["temp"] = std::round(instance->temperature * 10) / 10.0;
					jPayload["target"] = instance->targetTemperature;
					jPayload["output"] = instance->pidOutput;
					std::lock_guard<std::mutex> mqttLock(instance->mqttMutex);
					if (instance->mqttQueue.size() < 30)
					{
						instance->mqttQueue.emplace_back(instance->mqttTopic, jPayload.dump(-1, ' ', false, json::error_handler_t::replace));
					}
				}
			}

			instance->repeatAlarm(nowUs);
			instance->saveRunState(instance->runSavePending);
		}

		// MQTT außerhalb des stateMutex senden (früher unter Lock: ein hängender Broker bremste die Regelung)
		instance->flushMqtt();
	}
	}
	catch (const std::exception &e)
	{
		// ungefangene Ausnahme (z. B. bad_alloc): früher std::terminate -> Neustart mitten im Sud
		instance->taskException("read", e.what(), 0, false);
	}
	catch (...)
	{
		instance->taskException("read", "unknown", 0, false);
	}

	esp_task_wdt_delete(NULL);
	vTaskDelete(NULL);
}

void BrewEngine::flushMqtt()
{
	std::deque<std::pair<string, string>> pending;
	{
		std::lock_guard<std::mutex> lock(this->mqttMutex);
		pending.swap(this->mqttQueue);
	}
	if (!this->mqttEnabled)
	{
		return;
	}
	for (auto &[topic, payload] : pending)
	{
		// enqueue blockiert nicht (publish konnte bei nicht erreichbarem Broker den Messtakt anhalten)
		esp_mqtt_client_enqueue(this->mqttClient, topic.c_str(), payload.c_str(), 0, 1, 1, true);
	}
}

void BrewEngine::pidLoop(void *arg)
{
	auto loopArg = (LoopArg *)arg;
	BrewEngine *instance = loopArg->engine;
	uint32_t generation = loopArg->generation;
	delete loopArg;

	uint32_t totalWattage = 0;
	std::optional<PIDController> pid;
	uint16_t window = 60;

	{
		std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);

		double kP, kI, kD;
		if (instance->boilRun)
		{
			kP = instance->boilkP;
			kI = instance->boilkI;
			kD = instance->boilkD;
		}
		else
		{
			kP = instance->mashkP;
			kI = instance->mashkI;
			kD = instance->mashkD;
		}

		window = std::clamp<uint16_t>(instance->pidLoopTime, 5, 600);
		pid.emplace(kP, kI, kD, (double)window);
		pid->setMin(0);
		pid->setMax(100);

		// we calculate the total wattage we have availible, depens on heaters and on mash or boil
		for (auto &heater : instance->heaters)
		{
			// alte burn-Flags zurücksetzen (früher blieben nicht freigegebene Heizer u. U. an)
			heater->burn = false;
			heater->burnTime = 0;
			heater->offInWindow = false;

			bool forMode = instance->boilRun ? heater->useForBoil : heater->useForMash;
			heater->enabled = forMode && heater->watt > 0; // 0 W -> früher dauerhaft 100 %
			if (heater->enabled)
			{
				totalWattage += heater->watt;
			}
		}
	}

	if (totalWattage == 0)
	{
		ESP_LOGE(TAG, "No usable heater for this mode!");
	}

	// Zeitproportional-Ansteuerung: Der PID wird jede Sekunde neu berechnet (früher einmal pro
	// Fenster). Jeder Heizer bekommt höchstens einen Ein-Puls je Fenster, ab Fensterbeginn:
	// sinkt der Bedarf, schaltet er sofort ab; steigt er, darf er nur einschalten, wenn er in
	// diesem Fenster noch nicht abgeschaltet hat. Relais schalten damit nicht öfter als bisher.
	int64_t lastUs = esp_timer_get_time();
	int64_t lastPumpLogUs = -(int64_t)3600 * 1000000;
	int64_t windowStartUs = lastUs;
	int logCounter = 0;
	PlausibilityMonitor plausibility;
	bool lastPlausState = false;
	int lastOutputPercent = 0;
	bool boilLimitWarned = false;
	int64_t waitPumpSinceUs = -1;
	bool waitPumpAlarmed = false;
	std::optional<int8_t> lastPlausOverride;
	// Kochzeit zählt über kurze Neustarts der Regelung hinweg weiter (App schaltet Heizung aus/ein;
	// früher begann der Trockenkochschutz dann wieder bei null). Nach 30 min Pause neu.
	BoilControl &boilControl = instance->boilControl;
	{
		std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
		if (esp_timer_get_time() - instance->boilTrackedUs > 30LL * 60 * 1000000)
		{
			boilControl.reset();
			instance->detectedBoilC = NAN;
		}
	}

	esp_task_wdt_add(NULL);

	try
	{
	while (instance->loopAlive(generation))
	{
		esp_task_wdt_reset();
		{
			std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
			if (!instance->loopAlive(generation))
			{
				break;
			}

			int64_t nowUs = esp_timer_get_time();
			double dt = (double)(nowUs - lastUs) / 1e6;
			lastUs = nowUs;

			bool newWindow = (nowUs - windowStartUs) >= (int64_t)window * 1000000;
			if (newWindow)
			{
				windowStartUs = nowUs;
			}
			// Sollwert-/Boost-Änderung: im laufenden Fenster wieder einschalten dürfen, aber kein neues
			// Fenster beginnen (sonst hebeln häufige Änderungen, z. B. U/D der App, das Fenster aus)
			bool changed = instance->resetPitTime.exchange(false);
			if (newWindow || changed)
			{
				for (auto &heater : instance->heaters)
				{
					heater->offInWindow = false;
				}
			}
			double elapsed = (double)(nowUs - windowStartUs) / 1e6;

			bool valid = instance->temperatureValid();
			BoostStatus boost = instance->boostStatus;
			if (instance->paused || instance->awaitingConfirm.has_value())
			{
				boost = Off; // im Halt regelt der PID (Temperatur halten), nie fester Boost
			}
			auto overrideOutput = instance->manualOverrideOutput;

			// PID immer in °C, damit dieselben Parameter für °C und °F gleich wirken
			auto toC = [&](float t)
			{ return instance->temperatureScale == Fahrenheit ? (t - 32.0) / 1.8 : (double)t; };

			// Kochen (Soll >= Siedepunkt): volle Leistung bis Siedepunkt - 1 K, dann verriegelt feste
			// Kochleistung bis unter Siedepunkt - 3 K (siehe boil-control.h). Früher regelte der PID bis
			// kurz vor dem Siedepunkt und drosselte; es stagnierte bei 97-98 °C.
			double boilC = instance->activeBoilTempC();
			double targetC = toC(instance->targetTemperature);
			double tempC = toC(instance->temperature);
			bool boilTarget = BoilControl::isBoilTarget(targetC, boilC);
			bool boilMode = valid && boilTarget;
			// Trockenkochschutz auch bei fester Leistung (Override, App-Leistung): sonst kocht z. B.
			// "100 %" bei einer Maischrast unbegrenzt, ohne dass die Kochzeit gezählt wird
			bool heatingToBoil = boilTarget || (overrideOutput.has_value() && overrideOutput.value() > 0);
			if (valid)
			{
				// ein kurzer Messaussetzer setzt weder Kochzeit noch Verriegelung zurück
				// Siedepunkt-Erkennung nur beim echten Kochen mit voller Leistung (nicht bei fester Leistung)
				bool detectBoil = boilTarget && !overrideOutput.has_value() && lastOutputPercent >= 100;
				boilControl.track(dt, heatingToBoil, tempC, boilC, detectBoil);
				if (heatingToBoil)
				{
					instance->boilTrackedUs = nowUs;
				}
				instance->detectedBoilC = boilControl.boilDetected() ? (float)boilControl.effectiveBoilC(boilC) : NAN;
				if (boilControl.takeDetectionEvent())
				{
					char buf[160];
					snprintf(buf, sizeof(buf), "Boiling detected at %.1f °C (boil point setting %.1f °C); boil time starts. Check the boil point setting.",
							 tempC, instance->boilTemperatureC);
					instance->logEvent("boil", buf);
					instance->raiseEvent("notification", "Boil", buf, false);
				}
			}
			if (valid && heatingToBoil && !boilLimitWarned && boilControl.secondsAtBoil() > (instance->maxBoilMinutes - 10) * 60.0)
			{
				boilLimitWarned = true;
				instance->raiseEvent("notification", "Boil time", "Boil-dry protection stops heating in 10 min (max boil time " + to_string(instance->maxBoilMinutes) + " min)", true, 2);
			}
			if (boilControl.secondsAtBoil() < (instance->maxBoilMinutes - 10) * 60.0)
			{
				boilLimitWarned = false;
			}
			if (valid && heatingToBoil && boilControl.secondsAtBoil() > instance->maxBoilMinutes * 60.0)
			{
				instance->safetyStop("MAX_BOIL_TIME", "Boiling longer than " + to_string(instance->maxBoilMinutes) + " min (boil-dry protection)");
				break;
			}

			double pidOut = 0;
			if (valid)
			{
				// bei fester Leistung/Boost/Kochen den I-Anteil einfrieren (sonst Windup)
				// ebenso im Pumpenhalt (Ausgabe wird danach auf 0 gezwungen, der Regler wüsste es nicht)
				bool pumpHold = instance->heatRequiresPump && !instance->stirOutputOn;
				bool integrate = !overrideOutput.has_value() && boost == Off && !boilMode && !pumpHold;
				pidOut = pid->update(tempC, std::min(targetC, boilC), dt, integrate);
			}
			else
			{
				pid->update(NAN, NAN, dt); // Steigungspuffer verwerfen: kein D-Sprung über die Messlücke
			}
			int outputPercent = (int)std::lround(pidOut);
			instance->pidOutput = outputPercent;

			if (!valid)
			{
				outputPercent = 0; // ohne gültigen Messwert niemals heizen
			}
			else if (overrideOutput.has_value())
			{
				// Here we don't override the pidOutput display since we want the user to see the pid values even when overriding
				outputPercent = std::clamp<int>(overrideOutput.value(), 0, 100);
			}
			else if (boilMode)
			{
				outputPercent = boilControl.output(tempC, boilC, instance->boilPowerPercent);
				instance->pidOutput = outputPercent;
			}
			else if (boost == Boost)
			{
				outputPercent = 100;
				instance->pidOutput = 100;
			}
			else if (boost == Rest)
			{
				outputPercent = 0;
				instance->pidOutput = 0;
			}

			// Pumpenverriegelung: nur heizen, solange Pumpe/Rührwerk läuft (Anbrennen, Trockenlauf
			// des Heizelements bei RIMS/HERMS)
			bool waitPump = instance->heatRequiresPump && !instance->stirOutputOn;
			if (waitPump)
			{
				outputPercent = 0;
				// länger als 60 s ohne Pumpe: Alarm (früher nur ein Protokolleintrag, der Lauf zeigte
				// "läuft" mit 0 % bis zur Überzeitgrenze)
				if (waitPumpSinceUs < 0)
				{
					waitPumpSinceUs = nowUs;
				}
				else if (!waitPumpAlarmed && nowUs - waitPumpSinceUs > 60LL * 1000000)
				{
					waitPumpAlarmed = true;
					instance->raiseEvent("notification", "Pump", "Heating is waiting for the pump (heating requires the pump): start the pump", true, 2);
				}
			}
			else
			{
				waitPumpSinceUs = -1;
				waitPumpAlarmed = false;
			}
			lastOutputPercent = outputPercent;
			if (waitPump != instance->heatWaitPump)
			{
				instance->heatWaitPump = waitPump;
				// Intervall-Rühren schaltet oft: höchstens alle 10 min ein Eintrag (verdrängt sonst Start/Störung)
				if (nowUs - lastPumpLogUs > 10LL * 60 * 1000000)
				{
					lastPumpLogUs = nowUs;
					instance->logEvent("pump", waitPump ? "Heating held: pump is off" : "Pump running, heating released");
				}
			}

			// Plausibilitätsprüfungen (nur mit gültigem Messwert). Feste Leistung (Override,
			// App-Leistungsmodus) ohne die Bedingung "weit unter dem Ziel" prüfen.
			// Fenster neu beginnen, wenn die Messung fehlte (Heizung war aus) oder sich die Lage ändert
			// (Einmaischen/Bestätigung, Pumpenhalt, feste Leistung): sonst falsches NO_RISE danach
			bool plausState = waitPump || instance->awaitingConfirm.has_value();
			std::optional<int8_t> plausOverride = overrideOutput;
			if (!valid || plausState != lastPlausState || plausOverride != lastPlausOverride)
			{
				plausibility.reset();
			}
			lastPlausState = plausState;
			lastPlausOverride = plausOverride;
			if (valid && instance->plausibilityChecks)
			{
				string fault = plausibility.check(nowUs, tempC, targetC, outputPercent, boilC, overrideOutput.has_value());
				if (!fault.empty())
				{
					ESP_LOGE(TAG, "Plausibility: %s, stopping!", fault.c_str());
					// Heizer-/Füllfehler (NO_RISE): nach Behebung fortsetzbar. Klebendes Relais (RISE_WITHOUT_HEAT)
					// und eingefrorener Messwert (SENSOR_FROZEN: ein Fortsetzen heizte wieder blind) nicht.
					string plausCode = plausibility.lastCode();
					instance->safetyStop(plausCode, fault, "Fault", plausCode == "NO_RISE");
					break;
				}
			}

			if (++logCounter >= window || newWindow)
			{
				logCounter = 0;
				ESP_LOGI(TAG, "Pid Output: %d (P:%.1f I:%.1f D:%.1f) Target: %.2f Temp: %.2f", outputPercent,
						 pid->pTerm(), pid->iTerm(), pid->dTerm(), instance->targetTemperature, (float)instance->temperature);
			}

			// calc the wattage we need (früher (total/100)*pct -> Rundungsverlust)
			int outputWatt = (int)(((int64_t)totalWattage * outputPercent) / 100);

			for (auto &heater : instance->heaters)
			{
				heater->burnTime = 0;
				if (!heater->enabled || outputWatt <= 0)
				{
					continue;
				}
				if (heater->watt > outputWatt)
				{
					// we can complete it with this heater
					heater->burnTime = (uint8_t)((outputWatt * 100) / heater->watt);
					outputWatt = 0;
				}
				else
				{
					// we can't complete it, take out part and continue
					outputWatt -= heater->watt;
					heater->burnTime = 100;
				}
			}

			for (auto &heater : instance->heaters)
			{
				double onUntil = heater->enabled ? heater->burnTime * window / 100.0 : 0; // % -> Sekunden im Fenster
				// Mindest-Ein-/Auszeit 5 s: kürzere Pulse belasten Relais/Schütze und bringen kaum Wärme.
				// Kurze Fenster (< 15 s) sind für SSR gedacht: dort keine Mindestzeit.
				int64_t minSwitchUs = window >= 15 ? 5LL * 1000000 : 0;
				if (window >= 15)
				{
					if (onUntil > 0 && onUntil < 5)
					{
						onUntil = 0;
					}
					else if (onUntil < window && window - onUntil < 5)
					{
						onUntil = window;
					}
				}
				bool should = elapsed < onUntil;
				// Mindestschaltzeit auch bei Sollwert-/Boost-Wechseln (früher nur je Fenster geplant:
				// aus -> ein innerhalb 1 s möglich). Sicherheitsabschaltungen laufen über den outputLoop.
				if (heater->burn && !should && safety::switchAllowed(true, false, nowUs, heater->lastSwitchUs, minSwitchUs))
				{
					heater->burn = false;
					heater->offInWindow = true;
					heater->lastSwitchUs = nowUs;
					ESP_LOGD(TAG, "Heater %s: Off", heater->name.c_str());
				}
				else if (!heater->burn && should && !heater->offInWindow &&
						 safety::switchAllowed(false, true, nowUs, heater->lastSwitchUs, minSwitchUs))
				{
					heater->burn = true;
					heater->lastSwitchUs = nowUs;
					ESP_LOGD(TAG, "Heater %s: On", heater->name.c_str());
				}
			}

			instance->pidHeartbeatUs = nowUs;
		}

		instance->noteStack("pid");
		vTaskDelay(pdMS_TO_TICKS(1000));
	}
	}
	catch (const std::exception &e)
	{
		// ungefangene Ausnahme (z. B. bad_alloc): früher std::terminate -> Neustart mitten im Sud
		instance->taskException("pid", e.what(), generation, true);
	}
	catch (...)
	{
		instance->taskException("pid", "unknown", generation, true);
	}
	esp_task_wdt_delete(NULL);

	{
		std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
		// eine bereits gestartete neue Runde nicht stören (deren pidLoop setzt burn selbst)
		if (instance->controlGeneration == generation || !instance->controlRun)
		{
			for (auto &heater : instance->heaters)
			{
				heater->burn = false;
				heater->burnTime = 0;
			}
			instance->pidOutput = 0;
		}
	}

	vTaskDelete(NULL);
}

void BrewEngine::outputLoop(void *arg)
{
	auto loopArg = (LoopArg *)arg;
	BrewEngine *instance = loopArg->engine;
	uint32_t generation = loopArg->generation;
	delete loopArg;

	std::vector<gpio_num_t> pins; // zwischengespeichert für die Notabschaltung ohne Lock
	{
		std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
		instance->allHeatersOff();
		for (auto const &heater : instance->heaters)
		{
			if (heater->pinNr != GPIO_NUM_0)
			{
				pins.push_back(heater->pinNr);
			}
		}
	}
	bool pidWasStale = false;
	int64_t lastLockedUs = esp_timer_get_time();
	bool lockStarved = false;

	esp_task_wdt_add(NULL);

	try
	{
	while (instance->loopAlive(generation))
	{
		esp_task_wdt_reset();
		instance->noteStack("output");
		vTaskDelay(pdMS_TO_TICKS(1000));
		if (!instance->loopAlive(generation))
		{
			break;
		}

		// Watchdog: hängt der PID-Task oder fehlen Messwerte, wird abgeschaltet
		bool pidAlive = (esp_timer_get_time() - instance->pidHeartbeatUs) < 5 * 1000 * 1000;
		if (!pidAlive && !pidWasStale)
		{
			ESP_LOGE(TAG, "PID task not responding, heaters off!");
		}
		pidWasStale = !pidAlive;

		// Den Zustand nur mit Lock lesen, aber nie unbegrenzt darauf warten: hält ein anderer Task
		// den stateMutex zu lange (Hänger, blockierender Netzwerkzugriff), wird nach 3 s ohne Lock
		// direkt über die zwischengespeicherten Pins abgeschaltet.
		std::unique_lock<std::recursive_mutex> lock(instance->stateMutex, std::defer_lock);
		for (int i = 0; i < 25 && !lock.try_lock(); i++)
		{
			vTaskDelay(pdMS_TO_TICKS(20));
		}
		if (!lock.owns_lock())
		{
			if (esp_timer_get_time() - lastLockedUs > 3 * 1000 * 1000)
			{
				if (!lockStarved)
				{
					ESP_LOGE(TAG, "State lock blocked for >3 s, heaters off!");
				}
				lockStarved = true;
				for (auto pin : pins)
				{
					gpio_set_level(pin, instance->gpioLow);
				}
			}
			continue;
		}
		lastLockedUs = esp_timer_get_time();
		if (lockStarved)
		{
			ESP_LOGW(TAG, "State lock available again");
			lockStarved = false;
			// Pins waren hart abgeschaltet: burn/Mindestschaltzeit nachziehen, sonst schaltete das Relais
			// sofort wieder ein (bei wiederholten Engpässen Klappern)
			instance->allHeatersOff();
		}

		bool allowed = pidAlive && instance->temperatureValid() && instance->outputsEnabled && instance->configFault.empty() &&
					   (!instance->heatRequiresPump || instance->stirOutputOn);
		for (auto const &heater : instance->heaters)
		{
			if (heater->pinNr == GPIO_NUM_0)
			{
				continue;
			}
			bool on = allowed && heater->enabled && heater->burn;
			gpio_set_level(heater->pinNr, on ? instance->gpioHigh : instance->gpioLow);
		}
	}
	}
	catch (const std::exception &e)
	{
		// ungefangene Ausnahme (z. B. bad_alloc): früher std::terminate -> Neustart mitten im Sud
		instance->taskException("output", e.what(), generation, true);
	}
	catch (...)
	{
		instance->taskException("output", "unknown", generation, true);
	}

	esp_task_wdt_delete(NULL);

	// set outputs off and quit thread; eine neue Runde schaltet innerhalb 1 s wieder ein
	{
		std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
		if (instance->controlGeneration == generation || !instance->controlRun)
		{
			instance->allHeatersOff(); // nicht die Ausgänge einer bereits laufenden neuen Runde abschalten
		}
	}

	vTaskDelete(NULL);
}

void BrewEngine::controlLoop(void *arg)
{
	auto loopArg = (LoopArg *)arg;
	BrewEngine *instance = loopArg->engine;
	uint32_t generation = loopArg->generation;
	delete loopArg;

	ControlState st;

	// Erkennung von Zeitsprüngen der Systemuhr (z. B. erste SNTP-Synchronisation nach dem Start)
	auto lastSystem = std::chrono::system_clock::now();
	auto lastSteady = std::chrono::steady_clock::now();
	int64_t holdMs = 0;
	bool wasHolding = false;
	int64_t holdStartUs = 0;
	int64_t holdLastUs = 0;
	int holdRemindedMin = 0;

	try
	{
	while (instance->loopAlive(generation))
	{
		{
			std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
			if (!instance->loopAlive(generation))
			{
				break;
			}

			system_clock::time_point now = std::chrono::system_clock::now();
			auto steadyNow = std::chrono::steady_clock::now();
			auto jump = chrono::duration_cast<chrono::seconds>((now - lastSystem) - (steadyNow - lastSteady));
			if (jump > seconds(5) || jump < seconds(-5))
			{
				// früher lief der Plan nach einem Uhrsprung in Sekunden durch
				ESP_LOGW(TAG, "System clock jumped by %llds, shifting schedule", (long long)jump.count());
				instance->shiftRunningTimes(jump);
			}
			int64_t deltaMs = chrono::duration_cast<chrono::milliseconds>(steadyNow - lastSteady).count();
			lastSystem = now;
			lastSteady = steadyNow;
			instance->ctlLastSystem = now;
			instance->ctlLastSteady = steadyNow;
			instance->ctlClockValid = true;

			// Halt: Pause oder Fühlerausfall. Der Plan steht (alle Zeiten werden verschoben), die
			// Temperatur wird – mit gültigem Messwert – weiter gehalten. Früher lief der Plan bei
			// Fühlerausfall blind weiter und die Rasten waren hinterher zu kurz.
			// Bestätigung ausstehend: Plan steht ebenfalls, die Temperatur wird gehalten
			bool hold = instance->paused || !instance->temperatureValid() || instance->awaitingConfirm.has_value();
			if (hold)
			{
				if (instance->boostStatus != Off)
				{
					// Boost/Boostpause wird nur von controlTick fortgeschaltet, der im Halt nicht läuft:
					// sonst heizte eine Pause im Boost unbegrenzt mit 100 % (bis zum Kochen)
					instance->boostStatus = Off;
					st.boostDone = false; // nach dem Halt neu entscheiden
					instance->resetPitTime = true;
				}
				int64_t nowUs = esp_timer_get_time();
				if (!wasHolding)
				{
					ESP_LOGW(TAG, "Schedule on hold (%s)", instance->paused ? "paused" : (instance->awaitingConfirm.has_value() ? "waiting for confirmation" : "sensor fault"));
					holdStartUs = nowUs;
					holdRemindedMin = 0;
				}
				// Bestätigung am Kochende: nicht unbegrenzt weiterkochen (Würze dampft ein, im Grenzfall
				// trocken), sondern knapp unter dem Siedepunkt heiß halten, bis bestätigt ist. Nur beim
				// Rastende ("end"); vor dem Beginn eines Kochschritts ("start") soll es weiter aufheizen.
				// Auch in einer Pause (sonst setzte "Sollwert zurücksetzen" in der Pause wieder 100 °C).
				float boilPoint = instance->boilPointDisplay();
				if (instance->awaitingConfirm.has_value() && instance->awaitingConfirm->kind == "end" &&
					!instance->overrideTargetTemperature.has_value() && instance->targetTemperature >= boilPoint - instance->kelvinDisplay(1.0f))
				{
					instance->targetTemperature = boilPoint - instance->kelvinDisplay(5.0f);
					instance->resetPitTime = true;
					instance->logEvent("boil", "Waiting for confirmation: holding just below the boil point");
				}
				// vergessene Pause/Bestätigung: erinnern, nach maxRunHours abschalten (früher unbegrenzt)
				if (!instance->temperatureValid() && wasHolding)
				{
					// Fühlerhalt heizt nicht: Zähler anhalten (nicht zurücksetzen - sonst schob ein
					// sporadisch ausfallender Fühler die Haltegrenze unbegrenzt hinaus)
					holdStartUs += nowUs - holdLastUs;
				}
				holdLastUs = nowUs;
				int64_t heldMin = (nowUs - holdStartUs) / (60LL * 1000000);
				if (!instance->temperatureValid())
				{
					// während des Fühlerausfalls keine Haltegrenze/Erinnerung (Zähler steht)
				}
				else if (heldMin >= (int64_t)std::max<int>(instance->maxRunHours, 4) * 60)
				{
					// mindestens 4 h (maxRunHours kann für manuelle Läufe kurz eingestellt sein);
					// der Lauf bleibt fortsetzbar
					instance->safetyStop("HOLD_LIMIT", "Program held (paused / waiting for confirmation) longer than " + to_string(std::max<int>(instance->maxRunHours, 4)) + " h; the run can be resumed", "Fault", true);
					break;
				}
				else if (heldMin >= holdRemindedMin + 30)
				{
					holdRemindedMin = (int)heldMin;
					instance->raiseEvent("notification", "On hold", "The program has been on hold for " + to_string(heldMin) + " min (heating holds the temperature)", true, 2);
				}
				holdMs += deltaMs;
				// Überzeitgrenzen zählen nur, solange der Plan läuft (Pause, Fühlerhalt, Bestätigung)
				st.overTimeStartUs += deltaMs * 1000;
				st.overTimeSamples.clear();
				if (holdMs >= 1000)
				{
					auto delta = seconds(holdMs / 1000);
					instance->shiftRunningTimes(delta);
					holdMs -= delta.count() * 1000;
				}
			}
			else
			{
				if (wasHolding)
				{
					ESP_LOGI(TAG, "Schedule resumed");
				}
				instance->controlTick(st, now);
			}
			wasHolding = hold;
		}

		instance->noteStack("control");
		vTaskDelay(pdMS_TO_TICKS(1000));
	}
	}
	catch (const std::exception &e)
	{
		// ungefangene Ausnahme (z. B. bad_alloc): früher std::terminate -> Neustart mitten im Sud
		instance->taskException("control", e.what(), generation, true);
	}
	catch (...)
	{
		instance->taskException("control", "unknown", generation, true);
	}

	vTaskDelete(NULL);
}

void BrewEngine::controlTick(ControlState &st, system_clock::time_point now)
{
	if (this->stepSkipped)
	{
		// Rast übersprungen: Boost der neuen Rast neu entscheiden (früher blieb boostDone stehen)
		this->stepSkipped = false;
		st.boostDone = false;
		st.boostUntil = NAN;
		this->boostStatus = Off;
	}
	auto nextPos = this->executionSteps.find(this->currentMashStep);
	if (nextPos == this->executionSteps.end())
	{
		// Programmende: zuerst alle noch offenen Hinweise (früher gingen Hinweise kurz vor dem Ende
		// verloren, z. B. "Flameout-Hopfen"), dann das Ende melden
		for (auto &notification : this->notifications)
		{
			this->fireNotification(notification);
		}
		ESP_LOGI(TAG, "Program Finished");
		string name = this->selectedMashScheduleName;
		string next = this->runningSchedule ? this->runningSchedule->nextSchedule : "";
		this->stopUnlocked(false);
		this->statusText = "Finished";
		this->logEvent("finished", "Program " + name + " finished");
		this->raiseEvent("finished", name, next.empty() ? "Program finished" : "Program finished, next: " + next, true, 3);
		if (!next.empty() && this->mashSchedules.count(next))
		{
			this->selectedMashScheduleName = next; // Folgeplan vorwählen (nicht automatisch starten)
		}
		return;
	}
	auto nextStep = nextPos->second;
	int64_t nowUs = esp_timer_get_time();

	// Rastwechsel: Pumpe nach Einstellung der Rast, Laufzustand sichern
	if (nextStep->mashStepIndex != st.lastMashStep)
	{
		st.lastMashStep = nextStep->mashStepIndex;
		if (this->runningSchedule && nextStep->mashStepIndex >= 0 && nextStep->mashStepIndex < (int)this->runningSchedule->steps.size())
		{
			auto mashStep = this->runningSchedule->steps[nextStep->mashStepIndex];
			this->applyStepPump(mashStep->pump);
			this->logEvent("step", "Step " + to_string(nextStep->mashStepIndex + 1) + ": " + mashStep->name);
		}
		this->saveRunState(true);
	}

	// Ziel: ein manueller Sollwert gilt für die ganze Rast (früher nur bis zum nächsten Teilschritt)
	this->targetTemperature = this->overrideTargetTemperature.has_value() ? this->overrideTargetTemperature.value() : nextStep->temperature;

	// Kochen: Ziel auf den Siedepunkt begrenzen, Siedepunkt - 1 K gilt als erreicht
	float boilPoint = this->boilPointDisplay();
	float reachTarget = std::min(this->targetTemperature, boilPoint);
	float reachMargin = this->targetTemperature >= boilPoint ? std::max(this->tempMargin, this->kelvinDisplay(1.0f)) : this->tempMargin;

	uint secondsToGo = 0;
	if (nextStep->time > now)
	{
		secondsToGo = chrono::duration_cast<chrono::seconds>(nextStep->time - now).count();
	}

	// Boost: volle Leistung bis boostOffsetK unter dem Ziel, dann Pause, bis die Temperatur nicht
	// mehr steigt (Nachlauf des Heizelements), höchstens 5 min. Früher endete der Boost bei einem
	// Prozentsatz des Ziels in °C/°F (in °F viel zu früh) und die Pause dauerte bis zu 15 min.
	if (nextStep->allowBoost && !st.boostDone)
	{
		// wirksames Ziel (inkl. manuellem Sollwert): ein niedrigerer Sollwert beendet den Boost sofort
		st.boostUntil = reachTarget - this->kelvinDisplay((float)this->boostOffsetK);

		if (this->boostStatus == Off && this->temperature < st.boostUntil)
		{
			ESP_LOGI(TAG, "Boost Start Until: %.1f", st.boostUntil);
			this->logEvent("boost", "Boost start");
			this->boostStatus = Boost;
			this->resetPitTime = true;
		}
		else if (this->boostStatus == Off)
		{
			st.boostDone = true; // schon nah genug am Ziel: kein Boost
		}
		else if (this->boostStatus == Boost && this->temperature >= st.boostUntil)
		{
			ESP_LOGI(TAG, "Boost Rest Start");
			this->logEvent("boost", "Boost rest");
			this->boostStatus = Rest;
			st.restMaxTemp = this->temperature;
			st.restMaxUs = nowUs;
			st.restStartUs = nowUs;
			this->resetPitTime = true;
		}
		else if (this->boostStatus == Rest)
		{
			if (this->temperature > st.restMaxTemp + this->kelvinDisplay(0.05f))
			{
				st.restMaxTemp = this->temperature;
				st.restMaxUs = nowUs;
			}
			bool noLongerRising = nowUs - st.restMaxUs > 60LL * 1000000;
			bool falling = this->temperature < st.restMaxTemp - this->kelvinDisplay(0.2f);
			if (noLongerRising || falling || nowUs - st.restStartUs > 5LL * 60 * 1000000)
			{
				ESP_LOGI(TAG, "Boost Rest End");
				this->logEvent("boost", "Boost rest end");
				this->boostStatus = Off;
				st.boostDone = true; // kein zweiter Boost in diesem Schritt
				this->resetPitTime = true;
			}
		}
	}

	bool gotoNextStep = false;
	if (secondsToGo < 1 && nextStep->settle && !this->inOverTime)
	{
		// Richtung erst jetzt festlegen: nach dem Einmaischen liegt die Maische oft UNTER der Rast-
		// temperatur (dann aufheizen), bei zu heißem Einmaischen darüber (dann abkühlen lassen)
		nextStep->cooling = this->temperature > reachTarget;
	}
	if (secondsToGo < 1)
	{
		// fehlender Abstand zum wirksamen Ziel (inkl. manuellem Sollwert); Abkühlschritte warten nach unten
		float missing = nextStep->cooling ? (this->temperature - reachTarget) : (reachTarget - this->temperature);

		if (nextStep->extendIfNeeded && !this->inOverTime && missing >= reachMargin)
		{
			ESP_LOGI(TAG, "OverTime Start");
			this->logEvent("overtime", "Overtime start (target not reached)");
			this->inOverTime = true;
			st.overTimeStartUs = nowUs;
			st.overTimeStartTemp = this->temperature;
			st.overTimeAlarmed = false;
			st.overTimeSamples.clear();
		}
		else if (this->inOverTime)
		{
			// Stagnation: knapp unter dem Ziel und seit 5 min praktisch kein Anstieg mehr
			// (z. B. Leistung reicht nicht, falscher Siedepunkt). Früher endlose Überzeit.
			st.overTimeSamples.emplace_back(nowUs, this->temperature);
			while (!st.overTimeSamples.empty() && nowUs - st.overTimeSamples.front().first > 5LL * 60 * 1000000)
			{
				st.overTimeSamples.pop_front();
			}
			bool stagnant = false;
			if (!nextStep->cooling && st.overTimeSamples.size() > 1 &&
				st.overTimeSamples.back().first - st.overTimeSamples.front().first >= 5LL * 60 * 1000000 - 2000000)
			{
				float rise = st.overTimeSamples.back().second - st.overTimeSamples.front().second;
				stagnant = missing <= this->kelvinDisplay(1.5f) && rise < this->kelvinDisplay(0.5f);
			}

			// Grenze für Aufheiz-Überzeit; mit bekanntem Kesselvolumen mindestens die doppelte
			// erwartete Aufheizzeit (großer Kessel, schwache Heizung)
			double limitMin = this->maxOvertimeMinutes;
			float rate = this->expectedRateKPerMin();
			if (std::isfinite(rate) && rate > 0)
			{
				double expected = std::fabs(reachTarget - st.overTimeStartTemp) / this->kelvinDisplay(1.0f) / rate;
				limitMin = std::max(limitMin, 2.0 * expected);
			}

			if (missing <= reachMargin || stagnant)
			{
				ESP_LOGI(TAG, "OverTime Done%s", stagnant ? " (stagnating)" : "");
				this->logEvent("overtime", stagnant ? "Overtime done (temperature stagnating)" : "Overtime done");
				if (stagnant)
				{
					this->raiseEvent("notification", "Target not reached", "Temperature stopped rising below the target; the schedule continues", true, 2);
				}
				this->inOverTime = false;
				this->recalculateScheduleAfterOverTime();
				gotoNextStep = true;
			}
			else if (!nextStep->cooling && nowUs - st.overTimeStartUs > (int64_t)(limitMin * 60 * 1000000))
			{
				this->safetyStop("MAX_OVERTIME", "Heating overtime exceeded " + to_string((int)limitMin) + " min (heater or sensor fault?)", "Fault", true);
				return;
			}
			else if (!st.overTimeAlarmed && nowUs - st.overTimeStartUs > 30LL * 60 * 1000000)
			{
				ESP_LOGW(TAG, "OverTime longer than 30 min");
				this->logEvent("overtime", "Overtime longer than 30 min");
				st.overTimeAlarmed = true;
				this->raiseEvent("notification", "Long overtime", "The target temperature has not been reached for 30 min", true, 2);
			}
		}
		else
		{
			gotoNextStep = true;
		}
	}

	// the pid needs to reset one step later so the next temp is set, oherwise it has a delay
	if (st.resetPIDNextStep)
	{
		st.resetPIDNextStep = false;
		this->resetPitTime = true;
	}

	// Hinweise (nicht in der Überzeit: deren Zeiten werden danach verschoben). Alle fälligen auf
	// einmal (früher höchstens einer je Sekunde und erst nach dem Zeitpunkt).
	auto fireDueNotifications = [&]()
	{
		if (this->inOverTime)
		{
			return;
		}
		bool fired = false;
		for (auto &notification : this->notifications)
		{
			if (!notification->done && now >= notification->timePoint)
			{
				this->fireNotification(notification);
				fired = true;
			}
		}
		if (fired)
		{
			// sofort speichern: sonst kam ein Hinweis (z. B. Hopfengabe) nach einem Neustart doppelt
			this->saveRunState(true);
		}
	};

	if (gotoNextStep && nextStep->confirmAfter)
	{
		// Bestätigung abwarten (Malz eingemaischt, Läutern fertig ...): Temperatur halten, Plan steht.
		// Fällige Hinweise vorher auslösen (z. B. "Malz einmaischen" am Rampenende kam früher erst
		// nach der Bestätigung, weil der Halt alle Zeiten verschiebt)
		fireDueNotifications();
		if (!this->awaitingConfirm.has_value())
		{
			bool start = nextStep->confirmKind == "start";
			string message = start ? "Temperature reached: add the malt, then confirm" : "Rest finished: confirm to continue";
			uint32_t seq = this->raiseEvent("confirm", nextStep->name, message, true, 2);
			this->awaitingConfirm = AwaitConfirm{seq, nextStep->name, message, nextStep->confirmKind, time(0)};
			this->logEvent("confirm", "Waiting for confirmation: " + nextStep->name);
			this->runningVersion++;
			this->saveRunState(true);
		}
		return;
	}

	if (gotoNextStep)
	{
		ESP_LOGI(TAG, "Going to next Step");
		int prevMashStep = nextStep->mashStepIndex;
		this->currentMashStep++;

		this->boostStatus = Off;
		st.boostUntil = NAN;
		st.boostDone = false;

		auto following = this->executionSteps.find(this->currentMashStep);
		if (following != this->executionSteps.end() && following->second->mashStepIndex != prevMashStep)
		{
			this->overrideTargetTemperature = std::nullopt; // neuer Rast: manueller Sollwert endet
			this->mashInConfirmed = false;
		}
		st.resetPIDNextStep = true;
	}

	fireDueNotifications();
}

bool BrewEngine::skipStep()
{
	// Rest der aktuellen Rast überspringen: alle folgenden Zeiten rücken nach vorn
	auto pos = this->executionSteps.find(this->currentMashStep);
	if (!this->controlRun || pos == this->executionSteps.end())
	{
		return false;
	}
	this->stepSkipped = true;
	int mashStep = pos->second->mashStepIndex;
	auto last = pos;
	auto it = pos;
	while (it != this->executionSteps.end() && it->second->mashStepIndex == mashStep)
	{
		last = it;
		++it;
	}
	auto now = std::chrono::system_clock::now();
	// Hinweise im übersprungenen Teil jetzt auslösen (früher wurden sie nach vorne geschoben und
	// lagen dann in der Vergangenheit oder gingen verloren)
	for (auto &notification : this->notifications)
	{
		if (!notification->done && notification->timePoint <= last->second->time)
		{
			this->fireNotification(notification);
		}
	}
	auto delta = chrono::duration_cast<chrono::seconds>(last->second->time - now);
	for (auto j = it; j != this->executionSteps.end(); ++j)
	{
		j->second->time -= delta;
	}
	for (auto &notification : this->notifications)
	{
		if (!notification->done && notification->timePoint > last->second->time)
		{
			notification->timePoint -= delta;
		}
	}
	this->currentMashStep = it == this->executionSteps.end() ? (uint16_t)(last->first + 1) : (uint16_t)it->first;
	this->inOverTime = false;
	this->boostStatus = Off;
	this->overrideTargetTemperature = std::nullopt;
	this->mashInConfirmed = false;
	if (this->awaitingConfirm.has_value())
	{
		this->notifyLog.ackOne(this->awaitingConfirm->seq);
		this->awaitingConfirm.reset();
	}
	this->resetPitTime = true;
	this->runningVersion++;
	this->logEvent("step", "Skipped step " + to_string(mashStep + 1));
	ESP_LOGI(TAG, "Skipped mash step %d", mashStep);
	this->saveRunState(true);
	return true;
}

float BrewEngine::activeBoilTempC()
{
	float c = this->boilTemperatureC;
	if (this->extOwnsRun && this->extApplied.heat && std::isfinite(this->extApplied.boilTempC))
	{
		c = this->extApplied.boilTempC;
	}
	// erkannter tatsächlicher Siedepunkt (Einstellung zu hoch): sonst endete die Aufheizphase des
	// Kochens nie und es heizte mit 100 % statt Kochleistung
	if (std::isfinite(this->detectedBoilC))
	{
		c = std::min(c, this->detectedBoilC);
	}
	return c;
}

float BrewEngine::boilPointDisplay()
{
	float c = this->activeBoilTempC();
	return this->temperatureScale == Fahrenheit ? c * 1.8f + 32 : c;
}

string BrewEngine::validateSchedule(MashSchedule *schedule)
{
	float maxTemp = this->temperatureScale == Fahrenheit ? 230 : 110;
	if (schedule->steps.empty())
	{
		return "schedule has no steps";
	}
	if (schedule->steps.size() > 30 || schedule->notifications.size() > 50)
	{
		return "too many steps (max 30) or notifications (max 50)";
	}
	for (auto step : schedule->steps)
	{
		if (!std::isfinite(step->temperature) || step->temperature < 0 || step->temperature > maxTemp)
		{
			return "step temperature out of range";
		}
		if (step->stepTime < 0 || step->stepTime > 1440 || step->time < 0 || step->time > 1440)
		{
			return "step time out of range (0-1440 min)";
		}
		if (!std::isfinite(step->strikeTemp) || step->strikeTemp < 0 || step->strikeTemp > maxTemp)
		{
			return "strike temperature out of range";
		}
		if (step->name.size() > 60)
		{
			return "step name too long (max 60)";
		}
	}
	for (auto notification : schedule->notifications)
	{
		if (notification->timeFromStart < 0 || notification->timeFromStart > 2880)
		{
			return "notification time out of range (0-2880 min)";
		}
		if (notification->ref != "start" && (notification->stepIndex < 0 || notification->stepIndex >= (int)schedule->steps.size()))
		{
			return "notification refers to a step that does not exist";
		}
		if (notification->name.size() > 60 || notification->message.size() > 200)
		{
			return "notification name/message too long (60/200)";
		}
	}
	if (schedule->nextSchedule.size() > 60 || schedule->name.size() > 60)
	{
		return "schedule name too long (max 60)";
	}
	return "";
}

string BrewEngine::bootIntoRecovery()
{
	// recovery is our factory
	esp_partition_subtype_t t = ESP_PARTITION_SUBTYPE_APP_FACTORY;
	const esp_partition_t *factory_partition = esp_partition_find_first(ESP_PARTITION_TYPE_APP, t, NULL);

	if (factory_partition == NULL)
	{
		// App wurde ohne Loader geflasht (Partitionstabelle ohne factory), Review #36
		ESP_LOGE(TAG, "Factory Partition not found!");
		return "Error: No recovery available, the firmware was flashed without the loader. Flash the loader once (see README) to enable recovery.";
	}

	// nur umschalten, wenn dort wirklich ein gültiger Loader liegt (sonst bootet das Gerät nicht mehr)
	esp_app_desc_t factoryDesc;
	if (esp_ota_get_partition_description(factory_partition, &factoryDesc) != ESP_OK)
	{
		ESP_LOGE(TAG, "Factory Partition contains no valid app!");
		return "Error: Recovery partition is empty, flash the loader once to enable recovery.";
	}

	if (esp_ota_set_boot_partition(factory_partition) == ESP_OK)
	{
		return "Device is booting into recovery hold on!";
	}

	return "Error: Unable to chage boot Partition!";
}

void BrewEngine::reboot(void *arg)
{
	vTaskDelay(2000 / portTICK_PERIOD_MS);
	esp_restart();
}

void BrewEngine::Beep(uint8_t count)
{
	// höchstens ein Summer-Task gleichzeitig (Programmende löst evtl. viele Hinweise auf einmal aus;
	// je Hinweis ein 2-KB-Task). Unquittierte Alarme wiederholt repeatAlarm ohnehin.
	if (this->buzzer_PIN > 0 && count > 0 && this->outputsEnabled && !this->buzzerBusy.exchange(true))
	{
		if (xTaskCreate(&this->buzzer, "buzzer_task", 2048, (void *)(uintptr_t)count, 10, NULL) != pdPASS)
		{
			this->buzzerBusy = false;
		}
	}
}

void BrewEngine::buzzer(void *arg)
{
	BrewEngine *instance = mainInstance;
	uint8_t count = (uint8_t)(uintptr_t)arg;

	if (instance->buzzer_PIN > 0)
	{
		if (count <= 1)
		{
			gpio_set_level(instance->buzzer_PIN, instance->gpioHigh);
			vTaskDelay(pdMS_TO_TICKS(instance->buzzerTime * 1000));
			gpio_set_level(instance->buzzer_PIN, instance->gpioLow);
		}
		else
		{
			for (uint8_t i = 0; i < count; i++)
			{
				gpio_set_level(instance->buzzer_PIN, instance->gpioHigh);
				vTaskDelay(pdMS_TO_TICKS(300));
				gpio_set_level(instance->buzzer_PIN, instance->gpioLow);
				vTaskDelay(pdMS_TO_TICKS(300));
			}
		}
	}

	instance->buzzerBusy = false;
	vTaskDelete(NULL);
}

void BrewEngine::noteStack(const char *name)
{
	// uxTaskGetStackHighWaterMark liefert auf dem ESP32 Bytes
	uint32_t freeBytes = (uint32_t)uxTaskGetStackHighWaterMark(NULL);
	std::lock_guard<std::mutex> lock(this->stackMutex);
	auto it = this->stackFreeMin.find(name);
	if (it == this->stackFreeMin.end() || freeBytes < it->second)
	{
		this->stackFreeMin[name] = freeBytes;
		if (freeBytes < 768)
		{
			ESP_LOGW(TAG, "Task %s: only %lu bytes stack left!", name, (unsigned long)freeBytes);
		}
	}
}

float BrewEngine::GetTemperatureC()
{
	std::lock_guard<std::recursive_mutex> lock(this->stateMutex);
	if (!this->temperatureValid())
	{
		return NAN;
	}
	float t = this->temperature;
	return this->temperatureScale == Fahrenheit ? (t - 32) / 1.8f : t;
}

int BrewEngine::GetOutputPercent()
{
	std::lock_guard<std::recursive_mutex> lock(this->stateMutex);
	if (!this->controlRun || !this->temperatureValid() || this->heatWaitPump)
	{
		return 0;
	}
	if (this->manualOverrideOutput.has_value())
	{
		return std::clamp<int>(this->manualOverrideOutput.value(), 0, 100);
	}
	if (this->boostStatus == Boost)
	{
		return 100;
	}
	if (this->boostStatus == Rest)
	{
		return 0;
	}
	return std::clamp<int>(this->pidOutput, 0, 100);
}

void BrewEngine::SetExternalControl(const ExternalControl &requested)
{
	std::lock_guard<std::recursive_mutex> lock(this->stateMutex);

	// Sperre nach einem lokalen Stop: erst die Flanke "Heizung aus" der App gibt wieder frei
	if (this->extBlocked && !requested.heat)
	{
		this->extBlocked = false;
		ESP_LOGI(TAG, "External control unblocked");
	}
	ExternalControl c = requested;
	// Werte der App begrenzen (gleiche Grenzen wie im Web; der G30-Kern begrenzt bereits, das hier
	// ist die zweite Ebene)
	c.targetC = std::isfinite(c.targetC) ? std::clamp(c.targetC, 0.0f, 110.0f) : 0.0f;
	c.boilTempC = std::isfinite(c.boilTempC) ? std::clamp(c.boilTempC, 80.0f, 105.0f) : 100.0f;
	if (this->extBlocked)
	{
		c.heat = false;
	}
	if (!this->appHeatAllowed && (c.heat || c.pump))
	{
		// Standard: die App darf nur anzeigen. Ein BLE-Gerät in Reichweite könnte sonst ohne jede
		// Anmeldung heizen (das G30-Protokoll kennt keine Authentifizierung).
		if (c.heat && !this->extApplied.heat && !this->extHeatRefusedLogged)
		{
			this->logEvent("app", "App heat request ignored: 'Allow app to heat' is off");
			this->extHeatRefusedLogged = true;
		}
		if (c.heat)
		{
			this->extStopRequest = true;
		}
		c.heat = false;
		c.pump = false;
	}
	else if (c.heat && !this->extApplied.heat)
	{
		// Neues Heizen durch die App: dieselben Sperren wie beim Start im Web
		string refused;
		if (!this->configFault.empty())
			refused = "configuration fault";
		else if (!this->faultAcked)
			refused = "safety shutdown not acknowledged";
		else if (this->controlRun && !this->extOwnsRun)
			refused = "a program from the web interface is running";
		else if (!this->resumeInfo.is_null())
			// früher verwarf ein Heizbefehl der App den fortsetzbaren Lauf ohne Rückfrage
			refused = "an interrupted run can be resumed; resume or discard it in the web interface first";
		else if (!this->controlRun)
			refused = this->hardwareStartCheck(nullptr); // Fühler, Heizer, Pumpe wie beim Start im Web
		if (!refused.empty())
		{
			// früher übernahm die App einen laufenden Web-Brauplan einfach (der Plan war weg)
			if (!this->extHeatRefusedLogged)
			{
				this->logEvent("app", "App heat request refused: " + refused);
				this->extHeatRefusedLogged = true;
			}
			// Session im G30-Kern beenden: sonst liefen Rasttimer/verzögerter Start weiter und die App
			// heizte nach Wegfall des Grundes (Quittung, Ende des Web-Laufs) beim nächsten Stufenwechsel
			// von selbst
			this->extStopRequest = true;
			this->extAbortRequest = true;
			c.heat = false;
		}
	}
	if (!requested.heat)
	{
		this->extHeatRefusedLogged = false; // nächster Heizwunsch wird wieder protokolliert
	}

	// nur Änderungen umsetzen
	if (c == this->extApplied)
	{
		return;
	}
	ExternalControl prev = this->extApplied;
	this->extApplied = c;

	if (c.heat)
	{
		float target = c.targetC;
		if (this->temperatureScale == Fahrenheit)
		{
			target = target * 1.8f + 32;
		}

		// Wechsel Maische/Kochen braucht einen Neustart, weil pidLoop Heizer und PID-Parameter beim
		// Start festlegt. Ein Web-Lauf wird nie übernommen (oben abgewiesen).
		if (this->controlRun && this->extOwnsRun && this->boilRun != c.boil)
		{
			this->stopUnlocked(false);
		}

		if (!this->controlRun)
		{
			ESP_LOGI(TAG, "External control: start (%s)", c.boil ? "boil" : "mash");
			this->faultMessage.clear();
			this->paused = false;
			this->selectedMashScheduleName.clear();
			this->overrideTargetTemperature = std::nullopt;
			this->inOverTime = false;
			this->boostStatus = Off;
			if (!prev.heat)
			{
				// neuer Lauf: Protokoll nur löschen, wenn es alt ist (Maischen + Kochen bleiben zusammen)
				auto lastPoint = this->tempLog.last();
				if (!lastPoint || (int64_t)time(0) - (int64_t)lastPoint->time > 6 * 3600)
				{
					this->tempLog.clear();
					this->eventLog.clear();
				}
				// Laufzeitgrenze je Phase (Maischen/Kochen); kurzes Aus/Ein der App setzt sie nicht zurück
				int64_t nowUs = esp_timer_get_time();
				if (c.boil != this->extLastPhaseBoil || nowUs - this->extHeatOffUs > 30LL * 60 * 1000000)
				{
					this->runStartUs = nowUs;
				}
				this->logEvent("app", string("App started heating (") + (c.boil ? "boil" : "mash") + ")");
			}
			else if (prev.boil != c.boil)
			{
				this->runStartUs = esp_timer_get_time(); // Wechsel Maischen/Kochen: neue Phase
			}
			this->extLastPhaseBoil = c.boil;
			for (auto const &step : this->executionSteps)
			{
				delete step.second;
			}
			this->executionSteps.clear();
			this->boilRun = c.boil;
			this->targetTemperature = target;
			this->manualOverrideOutput = c.powerPercent.has_value() ? std::optional<int8_t>((int8_t)std::min<int>(c.powerPercent.value(), 100)) : std::nullopt;
			this->startControlTasks(false);
			this->extOwnsRun = this->controlRun;
			if (this->controlRun)
			{
				this->statusText = "Running"; // sonst bleibt "Fault" aus startControlTasks stehen
			}
			else
			{
				this->extApplied.heat = false;
				this->extStopRequest = true;
				this->extAbortRequest = true;
			}
		}
		else
		{
			std::optional<int8_t> ov = c.powerPercent.has_value() ? std::optional<int8_t>((int8_t)std::min<int>(c.powerPercent.value(), 100)) : std::nullopt;
			if (this->targetTemperature != target || this->manualOverrideOutput != ov)
			{
				this->targetTemperature = target;
				this->manualOverrideOutput = ov;
				this->resetPitTime = true; // sofort wirksam
			}
		}
	}
	else if (prev.heat && this->controlRun && this->extOwnsRun)
	{
		this->extHeatOffUs = esp_timer_get_time();
		// nur abschalten, was die App selbst gestartet hat
		ESP_LOGI(TAG, "External control: heat off");
		this->stopUnlocked(false);
		this->logEvent("app", "App switched heating off");
	}

	bool webRun = this->controlRun && !this->extOwnsRun;
	if (this->stir_PIN && !webRun)
	{
		if (c.pump && !this->extStirOwned && !this->stirRun)
		{
			// dauerhaft an: Intervall = gesamte Zyklusdauer
			this->startStir(json{{"max", 60}, {"intervalStart", 0}, {"intervalStop", 60}});
			this->extStirOwned = true;
		}
		else if (!c.pump && this->extStirOwned)
		{
			this->stopStir();
			this->extStirOwned = false;
		}
	}

	this->extActive = c.session || c.heat || c.pump || c.delayedStart;
}

string BrewEngine::processCommand(const string &payLoad, const string &pin, const string &client)
{
	ESP_LOGD(TAG, "payLoad %s", payLoad.c_str());

	json jCommand = json::parse(payLoad); // Fehler werden im apiPostHandler abgefangen
	if (!jCommand.is_object() || !jCommand.contains("command") || !jCommand["command"].is_string())
	{
		return R"({"data":null,"success":false,"message":"command missing","code":"INVALID"})";
	}
	string command = jCommand["command"];
	json data = jCommand.contains("data") && jCommand["data"].is_object() ? jCommand["data"] : json::object();
	string requestId = jCommand.contains("requestId") && jCommand["requestId"].is_string() ? jCommand["requestId"].get<string>() : "";
	if (requestId.size() > 40)
	{
		requestId.clear();
	}

	ESP_LOGD(TAG, "processCommand %s", command.c_str());

	auto reply = [](const json &resultData, bool success, const string &message, const string &code)
	{
		json j;
		j["data"] = resultData;
		j["success"] = success;
		if (!message.empty())
		{
			j["message"] = message;
		}
		if (!code.empty())
		{
			j["code"] = code;
		}
		return j.dump(-1, ' ', false, json::error_handler_t::replace);
	};

	static const char *const readOnlyCommands[] = {"Data", "GetRunningSchedule", "GetMashSchedules", "GetPIDSettings", "GetTempSettings",
												   "GetHeaterSettings", "GetSystemSettings", "GetWifiSettings", "GetStackInfo", "GetBrewLog"};
	bool readOnly = std::any_of(std::begin(readOnlyCommands), std::end(readOnlyCommands), [&](const char *c)
								{ return command == c; });

	// Lange blockierende Befehle (WLAN-Scan ~3 s, NVS, 1-Wire-Suche) laufen ohne stateMutex,
	// damit Regel- und Ausgabetasks nicht warten müssen. Sie fassen keinen Regelzustand an.
	// Große Antworten werden komplett im Heap aufgebaut. Bei knappem Heap lieber ablehnen: sonst
	// trifft ein bad_alloc womöglich einen Regeltask (dort nicht abgefangen -> Neustart im Sud)
	static const char *const heavyCommands[] = {"GetRunningSchedule", "GetMashSchedules", "GetBrewLog", "SaveMashSchedule", "SetMashSchedule"};
	if (std::any_of(std::begin(heavyCommands), std::end(heavyCommands), [&](const char *c)
					{ return command == c; }) &&
		heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < 40 * 1024)
	{
		ESP_LOGW(TAG, "Command %s refused: low heap (largest block %u, free %u)", command.c_str(),
				 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), (unsigned)esp_get_free_heap_size());
		return reply(nullptr, false, "Not enough memory right now, try again", "LOW_MEMORY");
	}

	static const char *const lockFreeCommands[] = {"ScanWifi", "GetWifiSettings", "SaveWifiSettings", "DetectTempSensors"};
	bool lockFree = std::any_of(std::begin(lockFreeCommands), std::end(lockFreeCommands), [&](const char *c)
								{ return command == c; });
	std::unique_lock<std::recursive_mutex> stateLock(this->stateMutex, std::defer_lock);
	if (!lockFree)
	{
		stateLock.lock();
	}

	// PIN: alle ändernden Befehle außer Stop (Not-Aus muss immer gehen)
	// apiPin wird unter stateMutex UND apiMutex geschrieben; hier (auch ohne stateMutex) unter apiMutex lesen
	std::unique_lock<std::mutex> pinLock(this->apiMutex);
	if (!readOnly && command != "Stop" && !this->apiPin.empty())
	{
		int64_t nowUs = esp_timer_get_time();
		// Sperre je Client (früher global: ein Gerät im WLAN konnte so den Brauer aussperren). Wiederholte
		// Sperren verdoppeln die Wartezeit (bis 30 min) gegen Durchprobieren der PIN.
		PinGuard *guard = nullptr;
		for (auto &g : this->pinGuards)
		{
			if (g.client == client)
			{
				guard = &g;
				break;
			}
		}
		if (!guard)
		{
			if (this->pinGuards.size() >= 16)
			{
				// nie einen gesperrten Eintrag verdrängen (sonst hob ein Wechsel der Absenderadresse die
				// Sperre auf) und keinen bekannten Client (richtige PIN in den letzten 12 h; sonst fiele
				// der Brauer unter die globale Sperre): zuerst den ältesten unauffälligen, dann den
				// ältesten nicht gesperrten
				auto known = [&](const PinGuard &g)
				{ return nowUs - g.lastOkUs < 12LL * 3600 * 1000000; };
				auto victim = std::find_if(this->pinGuards.begin(), this->pinGuards.end(), [&](const PinGuard &g)
										   { return nowUs >= g.lockedUntilUs && g.lockouts == 0 && g.failures == 0 && !known(g); });
				if (victim == this->pinGuards.end())
				{
					victim = std::find_if(this->pinGuards.begin(), this->pinGuards.end(), [&](const PinGuard &g)
										  { return nowUs >= g.lockedUntilUs && !known(g); });
				}
				if (victim == this->pinGuards.end())
				{
					return reply(nullptr, false, "Too many wrong PINs, try again later", "PIN_LOCKED");
				}
				this->pinGuards.erase(victim);
			}
			this->pinGuards.push_back(PinGuard{client, 0, 0, 0, INT64_MIN / 2});
			guard = &this->pinGuards.back();
		}
		if (nowUs < guard->lockedUntilUs)
		{
			int secs = (int)((guard->lockedUntilUs - nowUs) / 1000000) + 1;
			return reply(nullptr, false, "Too many wrong PINs, try again in " + to_string(secs) + " s", "PIN_LOCKED");
		}
		bool knownClient = nowUs - guard->lastOkUs < 12LL * 3600 * 1000000;
		if (nowUs < this->pinGlobalLockedUntilUs && !knownClient)
		{
			int secs = (int)((this->pinGlobalLockedUntilUs - nowUs) / 1000000) + 1;
			return reply(nullptr, false, "Too many wrong PINs, try again in " + to_string(secs) + " s", "PIN_LOCKED");
		}
		// Vergleich in konstanter Zeit
		bool ok = pin.size() == this->apiPin.size();
		uint8_t diff = 0;
		for (size_t i = 0; i < this->apiPin.size(); i++)
		{
			diff |= (uint8_t)(this->apiPin[i] ^ (i < pin.size() ? pin[i] : 0));
		}
		ok = ok && diff == 0;
		if (!ok)
		{
			if (!pin.empty())
			{
				if (++guard->failures >= 5)
				{
					guard->failures = 0;
					guard->lockouts = std::min(guard->lockouts + 1, 6);
					guard->lockedUntilUs = nowUs + (60LL << (guard->lockouts - 1)) * 1000000; // 1, 2, 4 ... 32 min
				}
				// global: mehr als 20 Fehlversuche in 10 min (z. B. über viele Adressen) sperren unbekannte
				// Clients für 10 min; Clients mit richtiger PIN in den letzten 12 h bleiben bedienbar
				if (nowUs - this->pinFailWindowStartUs > 10LL * 60 * 1000000)
				{
					this->pinFailWindowStartUs = nowUs;
					this->pinFailCount = 0;
				}
				if (++this->pinFailCount > 20)
				{
					this->pinGlobalLockedUntilUs = nowUs + 10LL * 60 * 1000000;
					this->pinFailCount = 0;
					ESP_LOGW(TAG, "Many wrong PINs from several clients: PIN entry locked for unknown clients");
				}
			}
			return reply(nullptr, false, pin.empty() ? "PIN required" : "Wrong PIN", "PIN_REQUIRED");
		}
		guard->failures = 0;
		guard->lockouts = 0;
		guard->lastOkUs = nowUs;
	}
	pinLock.unlock();

	// Wiederholte Anfrage (Timeout über schwaches WLAN): gespeicherte Antwort, nicht erneut ausführen
	if (!readOnly && !requestId.empty())
	{
		std::lock_guard<std::mutex> apiLock(this->apiMutex);
		for (auto &[id, response] : this->requestCache)
		{
			if (id == command + "\n" + requestId) // Schlüssel Befehl + ID (gleiche ID, anderer Befehl: ausführen)
			{
				return response;
			}
		}
	}

	uint32_t writeErrorsBefore = this->settingsManager->WriteErrors;

	json resultData = {};
	string message = "";
	string code = "";
	bool success = true;
	auto fail = [&](const char *c, const string &msg)
	{
		success = false;
		code = c;
		message = msg;
	};
	auto expectedStepMatches = [&]()
	{
		if (!data.contains("expectedStep") || !data["expectedStep"].is_number_integer())
		{
			return true;
		}
		auto pos = this->executionSteps.find(this->currentMashStep);
		return pos != this->executionSteps.end() && data["expectedStep"].is_number() && (double)pos->second->mashStepIndex == data["expectedStep"].get<double>();
	};

	// Betriebssicherheit: Während eines Laufs (Web, Taster oder App) keine Befehle, die das Gerät
	// neu starten oder die Messung umkonfigurieren. Ein Neustart mitten im Kochen schaltet die
	// Heizung ab; eine 1-Wire-Suche blockiert den Bus. Erst stoppen, dann ausführen.
	// (Fühlereinstellungen sind erlaubt: einen ausgefallenen Steuerfühler abwählen hält den Sud am Laufen.)
	static const char *const blockedWhileRunning[] = {"Reboot", "FactoryReset", "BootIntoRecovery", "DetectTempSensors", "SaveSystemSettings", "SaveHeaterSettings", "ClearLog"};
	if (this->controlRun && std::any_of(std::begin(blockedWhileRunning), std::end(blockedWhileRunning), [&](const char *c)
										 { return command == c; }))
	{
		ESP_LOGW(TAG, "Command %s rejected: program running", command.c_str());
		return reply(nullptr, false, "Not possible while a program is running. Stop the program first.", "RUNNING");
	}

	auto round1 = [](float v)
	{ return std::round(v * 10) / 10.0; };

	auto tempLogChunk = [&](json &target)
	{
		int64_t after = data.contains("lastDate") && data["lastDate"].is_number() ? data["lastDate"].get<int64_t>() : -1;
		json jTempLog = json::array();
		bool complete = this->tempLog.forEachAfter(after, 120, [&](const TempLog::Point &p)
												   { jTempLog.push_back({{"time", p.time}, {"temp", p.tenths / 10.0}}); });
		target["tempLog"] = jTempLog;
		target["logComplete"] = complete;
		auto last = this->tempLog.last();
		target["lastLogDateTime"] = last ? (int64_t)last->time : (int64_t)time(0);
	};

	if (command == "Data")
	{
		json jCurrentTemps = json::array({});
		for (auto const &[key, val] : this->currentTemperatures)
		{
			jCurrentTemps.push_back({{"sensor", to_string(key)}, {"temp", round1(val)}}); // js doesn't support unint64
		}

		resultData = {
			{"temp", round1(this->temperature)},
			{"temps", jCurrentTemps},
			{"tempUnit", this->temperatureScale == Fahrenheit ? "F" : "C"},
			{"targetTemp", round1(this->targetTemperature)},
			{"manualOverrideTargetTemp", this->overrideTargetTemperature.has_value() ? json(round1(this->overrideTargetTemperature.value())) : json(nullptr)},
			{"output", this->heatWaitPump ? 0 : this->pidOutput},
			{"manualOverrideOutput", this->manualOverrideOutput.has_value() ? json(this->manualOverrideOutput.value()) : json(nullptr)},
			{"status", this->statusText},
			{"stirStatus", this->stirStatusText},
			{"runningVersion", this->runningVersion},
			{"inOverTime", this->inOverTime},
			{"boostStatus", this->boostStatus.load()},
		};
		tempLogChunk(resultData);

		resultData["sensorFault"] = (bool)this->sensorFault;
		resultData["fault"] = this->faultMessage.empty() ? json(nullptr) : json(this->faultMessage);
		resultData["faultCode"] = this->faultCode.empty() ? json(nullptr) : json(this->faultCode);
		resultData["faultAcked"] = this->faultAcked;
		resultData["configFault"] = this->configFault.empty() ? json(nullptr) : json(this->configFault);
		resultData["heatWaitPump"] = this->heatWaitPump;
		resultData["paused"] = this->paused;
		resultData["serverTime"] = (int64_t)time(0); // UI rechnet Restzeiten mit der Uhr des ESP
		resultData["uptime"] = (int64_t)(esp_timer_get_time() / 1000000);
		resultData["resetReason"] = this->resetReason;
		resultData["boilTemp"] = round1(this->boilPointDisplay());
		resultData["running"] = (bool)this->controlRun;
		// App-Session ohne laufende Regelung (z. B. geplanter verzögerter Heizstart): Stop anbieten
		resultData["appSession"] = (bool)this->extActive;
		resultData["appDelayedStart"] = this->extApplied.delayedStart;
		resultData["schedule"] = this->controlRun && this->runningSchedule ? json(this->selectedMashScheduleName) : json(nullptr);
		float rate = this->expectedRateKPerMin();
		resultData["expectedRateKPerMin"] = std::isfinite(rate) ? json(std::round(this->kelvinDisplay(rate) * 100) / 100.0) : json(nullptr);
		resultData["pinRequired"] = !this->apiPin.empty();
		resultData["defaultApPassword"] = this->IsApPasswordPublic && this->IsApPasswordPublic() && !this->acceptDefaultApPassword;
		resultData["appHeatAllowed"] = this->appHeatAllowed;

		// aktueller Schritt: Rastname, Phase und Ende der Rast (letzter Ausführungsschritt der Rast)
		resultData["currentStep"] = nullptr;
		auto pos = this->executionSteps.find(this->currentMashStep);
		if (this->controlRun && pos != this->executionSteps.end())
		{
			int mashStep = pos->second->mashStepIndex;
			auto last = pos;
			for (auto it = pos; it != this->executionSteps.end() && it->second->mashStepIndex == mashStep; ++it)
			{
				last = it;
			}
			int total = this->runningSchedule ? (int)this->runningSchedule->steps.size() : 0;
			resultData["currentStep"] = {
				{"index", mashStep},
				{"count", total},
				{"name", pos->second->name},
				{"hold", pos->second->hold},
				{"phase", this->awaitingConfirm.has_value() ? "confirm" : (pos->second->hold ? "hold" : "ramp")},
				{"target", pos->second->temperature},
				{"endTime", (int64_t)std::chrono::system_clock::to_time_t(last->second->time)},
				{"programEndTime", (int64_t)std::chrono::system_clock::to_time_t(this->executionSteps.rbegin()->second->time)},
			};
		}
		resultData["nextNotification"] = nullptr;
		if (this->controlRun)
		{
			for (auto &notification : this->notifications)
			{
				if (!notification->done)
				{
					resultData["nextNotification"] = {
						{"name", notification->name},
						{"message", notification->message},
						{"time", (int64_t)std::chrono::system_clock::to_time_t(notification->timePoint)},
					};
					break;
				}
			}
		}

		resultData["notifySeq"] = this->notifyLog.seq();
		resultData["notifyAckSeq"] = this->notifyLog.acked();
		json jEvents = json::array();
		for (auto &e : this->notifyLog.all())
		{
			jEvents.push_back({{"seq", e.seq}, {"kind", e.kind}, {"name", e.name}, {"message", e.message}, {"time", e.time}, {"acked", e.acked || e.seq <= this->notifyLog.acked()}});
		}
		resultData["events"] = jEvents;
		resultData["awaitingConfirm"] = nullptr;
		if (this->awaitingConfirm.has_value())
		{
			auto &a = this->awaitingConfirm.value();
			resultData["awaitingConfirm"] = {{"seq", a.seq}, {"name", a.name}, {"message", a.message}, {"kind", a.kind}, {"since", (int64_t)a.since}};
		}
		resultData["resume"] = nullptr;
		if (!this->resumeInfo.is_null())
		{
			auto &r = this->resumeInfo;
			bool hasSchedule = r.contains("schedule");
			resultData["resume"] = {
				{"schedule", hasSchedule ? json(r.value("name", "")) : json(nullptr)},
				{"stepIndex", hasSchedule ? json(r.value("stepIndex", 0)) : json(nullptr)},
				{"stepName", hasSchedule ? json(r.value("stepName", "")) : json(nullptr)},
				{"remainingSeconds", hasSchedule && r.value("hold", false) ? json(r.value("remaining", (int64_t)0)) : json(nullptr)},
				{"savedAt", r.value("savedAt", (int64_t)0)},
				{"manualTarget", hasSchedule ? json(nullptr) : json(r.value("manualTarget", 0.0))},
				{"paused", r.value("paused", false)},
				{"overrideTarget", hasSchedule && r.contains("override") && r["override"].is_number() ? r["override"] : json(nullptr)},
			};
		}
		if (this->ExternalStatusJson)
		{
			resultData["ble"] = this->ExternalStatusJson();
		}
	}
	else if (command == "GetRunningSchedule")
	{
		json jRunningSchedule;
		jRunningSchedule["version"] = this->runningVersion;

		json jExecutionSteps = json::array({});
		for (auto const &[key, val] : this->executionSteps)
		{
			jExecutionSteps.push_back(val->to_json());
		}
		jRunningSchedule["steps"] = jExecutionSteps;

		json jNotifications = json::array({});
		for (auto &notification : this->notifications)
		{
			jNotifications.push_back(notification->to_json());
		}
		jRunningSchedule["notifications"] = jNotifications;

		resultData = jRunningSchedule;
	}
	else if (command == "GetBrewLog")
	{
		json jEvents = json::array();
		for (auto &e : this->eventLog.all())
		{
			jEvents.push_back({{"time", e.time}, {"type", e.type}, {"text", e.text}});
		}
		resultData = {{"events", jEvents}, {"tempUnit", this->temperatureScale == Fahrenheit ? "F" : "C"}};
		tempLogChunk(resultData);
	}
	else if (command == "ClearLog")
	{
		this->tempLog.clear();
		this->eventLog.clear();
		this->lastLogPointUs = 0;
	}
	else if (command == "SetTemp")
	{
		double maxTemp = this->temperatureScale == Fahrenheit ? 230 : 110;
		bool manualRun = this->controlRun && !this->runningSchedule && !this->extOwnsRun;
		if (data.contains("targetTemp") && data["targetTemp"].is_null())
		{
			if (manualRun)
			{
				// ein manueller Lauf ohne Ziel würde gegen 0 °C regeln (also nicht heizen, aber "laufen")
				fail("NO_TARGET", "A manual run needs a target temperature; stop the run instead");
			}
			else
			{
				this->overrideTargetTemperature = std::nullopt;
				if (!this->controlRun && this->selectedMashScheduleName.empty())
				{
					this->targetTemperature = 0;
				}
				else if (this->controlRun && this->runningSchedule)
				{
					// sofort wieder das Ziel des laufenden Schritts (auch in Pause/Bestätigung, wo der
					// Ablauf das Ziel nicht nachführt)
					auto pos = this->executionSteps.find(this->currentMashStep);
					if (pos != this->executionSteps.end())
					{
						this->targetTemperature = pos->second->temperature;
					}
				}
				this->resetPitTime = true;
			}
		}
		else if (!data.contains("targetTemp") || !data["targetTemp"].is_number())
		{
			fail("INVALID", "Incorrect data, number or null expected");
		}
		else if (!(data["targetTemp"].get<double>() > 0) || data["targetTemp"].get<double>() > maxTemp)
		{
			// früher wurde ein leeres Feld als 0 übernommen
			fail("OUT_OF_RANGE", "Target temperature must be > 0 and <= " + to_string((int)maxTemp));
		}
		else if (this->extOwnsRun)
		{
			fail("APP_CONTROL", "The Grainfather app controls the kettle");
		}
		else
		{
			this->overrideTargetTemperature = (float)data["targetTemp"].get<double>();
			// direkt als Ziel übernehmen: ohne Plan (manuell, auch vor dem Start) und im laufenden Plan.
			// Früher wirkte er im Plan erst über den Ablauf, der in Pause/Bestätigung/Fühlerhalt nicht
			// läuft: das Gerät heizte dort weiter auf das alte Ziel. Im Plan gilt er je Rast.
			if (manualRun || (!this->controlRun && this->selectedMashScheduleName.empty()) || (this->controlRun && this->runningSchedule))
			{
				this->targetTemperature = this->overrideTargetTemperature.value();
			}
			this->resetPitTime = true;
		}
	}
	else if (command == "SetOverrideOutput")
	{
		if (this->extOwnsRun)
		{
			fail("APP_CONTROL", "The Grainfather app controls the kettle");
		}
		else if (data.contains("output") && data["output"].is_number())
		{
			this->manualOverrideOutput = (int8_t)std::clamp(data["output"].get<double>(), 0.0, 100.0);
		}
		else
		{
			this->manualOverrideOutput = std::nullopt;
		}

		// reset so effect is immidiate
		this->resetPitTime = true;
	}
	else if (command == "Start")
	{
		if (this->controlRun)
		{
			// früher wurde trotzdem der Planname umgestellt -> Anzeige und App-Übergabe falsch
			fail("ALREADY_RUNNING", "A program is already running, stop it first");
		}
		else
		{
			string previous = this->selectedMashScheduleName;
			if (data.contains("selectedMashSchedule") && data["selectedMashSchedule"].is_string())
			{
				this->selectedMashScheduleName = data["selectedMashSchedule"].get<string>();
			}
			else
			{
				this->selectedMashScheduleName.clear();
			}
			int startStep = data.contains("startStep") && data["startStep"].is_number_integer() ? data["startStep"].get<int>() : 0;
			string error, errorCode;
			if (!this->start(&error, &errorCode, startStep))
			{
				fail(errorCode.empty() ? "INVALID" : errorCode.c_str(), error);
				if (errorCode == "NOT_FOUND")
				{
					this->selectedMashScheduleName = previous;
				}
			}
		}
	}
	else if (command == "ResumeRun")
	{
		string error, errorCode;
		if (!this->resumeRun(&error, &errorCode))
		{
			fail(errorCode.c_str(), error);
		}
	}
	else if (command == "DiscardRun")
	{
		if (this->resumeInfo.is_null())
		{
			fail("INVALID", "Nothing to discard");
		}
		else
		{
			this->clearRunState();
			this->statusText = "Idle";
			this->logEvent("resume", "Interrupted run discarded");
		}
	}
	else if (command == "Pause" || command == "Resume")
	{
		if (!this->controlRun || this->executionSteps.empty())
		{
			fail("NOT_RUNNING", "No schedule is running");
		}
		else
		{
			bool pause = command == "Pause";
			if (pause != this->paused)
			{
				this->paused = pause;
				this->logEvent("pause", pause ? "Paused" : "Resumed");
			}
			this->runningVersion++;
		}
	}
	else if (command == "Confirm")
	{
		std::optional<uint32_t> seq;
		if (data.contains("seq") && data["seq"].is_number_unsigned())
		{
			seq = data["seq"].get<uint32_t>();
		}
		if (!this->confirm(seq))
		{
			fail("NOT_WAITING", "Nothing to confirm (or it was already confirmed)");
		}
	}
	else if (command == "AckNotification")
	{
		if (!data.contains("seq") || !data["seq"].is_number_unsigned())
		{
			fail("INVALID", "seq expected");
		}
		else
		{
			uint32_t seq = data["seq"].get<uint32_t>();
			// eine wartende Bestätigung wird dadurch nicht erteilt, nur der Summer verstummt
			this->notifyLog.ack(seq);
		}
	}
	else if (command == "AckFault")
	{
		if (!this->faultAcked)
		{
			this->faultAcked = true;
			this->logEvent("fault", "Fault acknowledged");
			// zugehörige Alarm-Ereignisse quittieren
			for (auto &e : this->notifyLog.all())
			{
				if (e.kind == "fault" && !e.acked)
				{
					this->notifyLog.ackOne(e.seq);
				}
			}
		}
		if (!this->controlRun && (this->statusText == "Fault" || this->statusText == "Overtemperature"))
		{
			this->statusText = this->resumeInfo.is_null() ? "Idle" : "Resumable"; // fortsetzbarer Lauf nach Schutzabschaltung
		}
	}
	else if (command == "ExtendStep")
	{
		double minutesD = data.contains("minutes") && data["minutes"].is_number() ? data["minutes"].get<double>() : -1;
		int minutes = std::isfinite(minutesD) && minutesD >= 1 && minutesD <= 240 ? (int)minutesD : -1;
		if (!this->controlRun || this->executionSteps.empty())
		{
			fail("NOT_RUNNING", "No schedule is running");
		}
		else if (minutes < 1 || minutes > 240)
		{
			fail("OUT_OF_RANGE", "minutes must be 1-240");
		}
		else if (!expectedStepMatches())
		{
			fail("STEP_CHANGED", "The step has changed meanwhile");
		}
		else if ([&]()
				 {
					 // Kochen verlängern: nicht über den Trockenkochschutz hinaus (sonst MAX_BOIL_TIME ohne Vorwarnung)
					 auto pos = this->executionSteps.find(this->currentMashStep);
					 if (pos == this->executionSteps.end() || pos->second->temperature < this->boilPointDisplay() - this->kelvinDisplay(1.0f))
					 {
						 return false;
					 }
					 auto last = pos;
					 for (auto it = pos; it != this->executionSteps.end() && it->second->mashStepIndex == pos->second->mashStepIndex; ++it)
					 {
						 last = it;
					 }
					 int64_t remainingMin = std::max<int64_t>(0, chrono::duration_cast<chrono::minutes>(last->second->time - std::chrono::system_clock::now()).count());
					 int64_t boiledMin = (int64_t)(this->boilControl.secondsAtBoil() / 60.0);
					 return boiledMin + remainingMin + minutes + 5 > this->maxBoilMinutes;
				 }())
		{
			fail("LIMIT", "Extending would exceed the boil-dry protection (max boil time " + to_string(this->maxBoilMinutes) + " min)");
		}
		else
		{
			// verlängert die laufende Rast: alle noch ausstehenden Zeiten wandern nach hinten
			auto delta = std::chrono::minutes(minutes);
			auto now = std::chrono::system_clock::now();
			auto pos = this->executionSteps.find(this->currentMashStep);
			bool inHold = pos != this->executionSteps.end() && pos->second->hold;
			int mashStep = pos != this->executionSteps.end() ? pos->second->mashStepIndex : -1;
			// Beim Warten auf "Malz eingemaischt" ist der laufende Schritt das Aufheizen auf die
			// Einmaischtemperatur. Ihn zu verschieben hieß: nach der Bestätigung noch +x min mit Ziel
			// Einmaischtemperatur (Maische überhitzt), die Rast selbst wurde nicht länger. Jetzt
			// verlängert sich die Rast (alle folgenden Schritte).
			bool mashInWait = this->awaitingConfirm.has_value() && pos != this->executionSteps.end() && pos->second->confirmKind == "start";
			for (auto &[key, step] : this->executionSteps)
			{
				if (mashInWait ? key > this->currentMashStep : key >= this->currentMashStep)
				{
					step->time += delta;
				}
			}
			if (pos != this->executionSteps.end() && pos->second->resumeHoldSeconds >= 0)
			{
				// Wiederaufheizen nach Fortsetzen: die Verlängerung auch bei einem weiteren Ausfall behalten
				pos->second->resumeHoldSeconds += minutes * 60;
			}
			for (auto &notification : this->notifications)
			{
				// "x min nach Beginn der Haltezeit" der laufenden Rast bleibt, wenn die Haltezeit schon läuft
				bool anchoredHere = inHold && notification->ref == "stepStart" && notification->stepIndex == mashStep;
				if (!notification->done && notification->timePoint > now && !anchoredHere)
				{
					notification->timePoint += delta;
				}
			}
			this->runningVersion++;
			this->logEvent("step", "Step extended by " + to_string(minutes) + " min");
			this->saveRunState(true);
		}
	}
	else if (command == "SkipStep")
	{
		if (!this->controlRun || this->executionSteps.empty())
		{
			fail("NOT_RUNNING", "No schedule is running");
		}
		else if (!expectedStepMatches())
		{
			fail("STEP_CHANGED", "The step has changed meanwhile");
		}
		else if (!this->skipStep())
		{
			fail("NOT_RUNNING", "No schedule is running");
		}
	}
	else if (command == "StartStir")
	{
		if (!this->stir_PIN)
		{
			fail("INVALID", "No stir/pump output configured");
		}
		else
		{
			this->startStir(data);
		}
	}
	else if (command == "Stop")
	{
		bool wasActive = this->controlRun || this->extActive;
		this->stop();
		if (wasActive)
		{
			this->logEvent("stop", "Stopped");
		}
	}
	else if (command == "StopStir")
	{
		this->stopStir();
	}
	else if (command == "GetMashSchedules")
	{
		json jSchedules = json::array({});
		for (auto const &[key, val] : this->mashSchedules)
		{
			jSchedules.push_back(val->to_json());
		}
		resultData = jSchedules;
	}
	else if (command == "SaveMashSchedule" || command == "SetMashSchedule") // Set: Import, nicht speichern
	{
		// Grenzen für Anzahl und Gesamtgröße (Heap, NVS-Blob); früher unbegrenzt. Importierte
		// (nicht gespeicherte) Pläne zählen beim Heap mit: sonst ließ sich der Speicher mit Importen füllen.
		string newName = data.contains("name") && data["name"].is_string() ? data["name"].get<string>() : "";
		size_t newSize = json::to_msgpack(data).size();
		size_t savedTotal = newSize, allTotal = newSize;
		for (auto const &[key, val] : this->mashSchedules)
		{
			if (key != newName)
			{
				size_t sz = json::to_msgpack(val->to_json()).size();
				allTotal += sz;
				if (!val->temporary)
				{
					savedTotal += sz;
				}
			}
		}
		if (!this->mashSchedules.count(newName) && this->mashSchedules.size() >= 30)
		{
			fail("LIMIT", "Too many schedules (max 30); delete one first");
		}
		else if (command == "SaveMashSchedule" && savedTotal > 48 * 1024)
		{
			fail("LIMIT", "Schedules too large in total (max 48 KB); delete or shorten some");
		}
		else if (allTotal > 64 * 1024)
		{
			fail("LIMIT", "Schedules too large in total (max 64 KB including imported ones); delete some");
		}
		else
		try
		{
			this->setMashSchedule(data, command == "SaveMashSchedule");
			if (command == "SaveMashSchedule")
			{
				this->saveMashSchedules();
			}
		}
		catch (const std::exception &e)
		{
			fail("INVALID", e.what());
		}
	}
	else if (command == "DeleteMashSchedule")
	{
		string deleteName = data.contains("name") && data["name"].is_string() ? data["name"].get<string>() : "";
		auto pos = this->mashSchedules.find(deleteName);

		if (pos == this->mashSchedules.end())
		{
			fail("NOT_FOUND", "Schedule with name: " + deleteName + " not found");
		}
		else
		{
			// der laufende Lauf nutzt eine Kopie, Löschen ist daher auch während des Laufs sicher
			delete pos->second;
			this->mashSchedules.erase(pos);
			this->saveMashSchedules();
		}
	}
	else if (command == "GetPIDSettings")
	{
		resultData = {
			{"kP", this->mashkP},
			{"kI", this->mashkI},
			{"kD", this->mashkD},
			{"boilkP", this->boilkP},
			{"boilkI", this->boilkI},
			{"boilkD", this->boilkD},
			{"pidLoopTime", this->pidLoopTime},
			{"stepInterval", this->stepInterval},
			{"boostModeUntil", this->boostModeUntil},
			{"boostOffsetK", this->boostOffsetK},
			{"boilTemperature", this->boilTemperatureC},
			{"boilPower", this->boilPowerPercent},
			{"maxBoilMinutes", this->maxBoilMinutes},
			{"maxRunHours", this->maxRunHours},
			{"maxOvertimeMinutes", this->maxOvertimeMinutes},
			{"kettleVolumeL", this->kettleVolumeL},
		};
	}
	else if (command == "SavePIDSettings")
	{
		// erst alles prüfen, dann übernehmen (früher: Teilübernahme/Überlauf bei falschen Werten)
		auto inRange = [&](const char *key, double lo, double hi)
		{ return data.contains(key) && data[key].is_number() && data[key].get<double>() >= lo && data[key].get<double>() <= hi; };
		auto optionalOk = [&](const char *key, double lo, double hi)
		{ return !data.contains(key) || data[key].is_null() || inRange(key, lo, hi); };

		if (!inRange("kP", 0, 1000) || !inRange("kI", 0, 1000) || !inRange("kD", 0, 1000) ||
			!inRange("boilkP", 0, 1000) || !inRange("boilkI", 0, 1000) || !inRange("boilkD", 0, 1000) ||
			!inRange("pidLoopTime", 5, 600) || !inRange("stepInterval", 10, 3600) || !inRange("boostModeUntil", 0, 100) ||
			!optionalOk("boilTemperature", 80, 105) || !optionalOk("boilPower", 10, 100) || !optionalOk("boostOffsetK", 1, 30) ||
			!optionalOk("maxBoilMinutes", 30, 600) || !optionalOk("maxRunHours", 1, 24) || !optionalOk("maxOvertimeMinutes", 10, 600) ||
			!optionalOk("kettleVolumeL", 0, 500))
		{
			fail("OUT_OF_RANGE", "Invalid PID settings (kP/kI/kD 0-1000, pidLoopTime 5-600, stepInterval 10-3600, boostModeUntil 0-100, "
								 "boilTemperature 80-105, boilPower 10-100, boostOffsetK 1-30, maxBoilMinutes 30-600, maxRunHours 1-24, "
								 "maxOvertimeMinutes 10-600, kettleVolumeL 0-500)");
		}
		else if (this->controlRun &&
				 [&]()
				 {
					 // Schutzgrenzen und Siedepunkt wirken sofort: im Lauf z. B. sofortige MAX_BOIL_TIME-
					 // Abschaltung oder eine Rast wird zum Kochschritt. Nur unveränderte Werte annehmen.
					 auto changed = [&](const char *key, double current)
					 { return data.contains(key) && data[key].is_number() && std::fabs(data[key].get<double>() - current) > 1e-3; };
					 return changed("boilTemperature", this->boilTemperatureC) || changed("maxBoilMinutes", this->maxBoilMinutes) ||
							changed("maxRunHours", this->maxRunHours) || changed("maxOvertimeMinutes", this->maxOvertimeMinutes);
				 }())
		{
			fail("RUNNING", "Boil point and safety limits cannot be changed while a program is running");
		}
		else
		{
			this->mashkP = data["kP"].get<double>();
			this->mashkI = data["kI"].get<double>();
			this->mashkD = data["kD"].get<double>();
			this->boilkP = data["boilkP"].get<double>();
			this->boilkI = data["boilkI"].get<double>();
			this->boilkD = data["boilkD"].get<double>();
			this->pidLoopTime = (uint16_t)data["pidLoopTime"].get<double>();
			this->stepInterval = (uint16_t)data["stepInterval"].get<double>();
			this->boostModeUntil = (uint8_t)data["boostModeUntil"].get<double>();
			// optionale Felder (ältere Weboberflächen senden sie nicht)
			if (inRange("boilTemperature", 80, 105))
				this->boilTemperatureC = (float)data["boilTemperature"].get<double>();
			if (inRange("boilPower", 10, 100))
				this->boilPowerPercent = (uint8_t)data["boilPower"].get<double>();
			if (inRange("boostOffsetK", 1, 30))
				this->boostOffsetK = (uint8_t)data["boostOffsetK"].get<double>();
			if (inRange("maxBoilMinutes", 30, 600))
				this->maxBoilMinutes = (uint16_t)data["maxBoilMinutes"].get<double>();
			if (inRange("maxRunHours", 1, 24))
				this->maxRunHours = (uint8_t)data["maxRunHours"].get<double>();
			if (inRange("maxOvertimeMinutes", 10, 600))
				this->maxOvertimeMinutes = (uint16_t)data["maxOvertimeMinutes"].get<double>();
			if (inRange("kettleVolumeL", 0, 500))
				this->kettleVolumeL = (uint16_t)data["kettleVolumeL"].get<double>();
			this->savePIDSettings();
		}
	}
	else if (command == "GetTempSettings")
	{
		std::lock_guard<std::recursive_mutex> sensorLock(this->sensorMutex);
		json jSensors = json::array({});
		for (auto const &[key, val] : this->sensors)
		{
			jSensors.push_back(val->to_json());
		}
		resultData = jSensors;
	}
	else if (command == "SaveTempSettings")
	{
		// Pflichtangaben und Grenzen prüfen, bevor etwas übernommen wird
		json list = jCommand.contains("data") ? jCommand["data"] : json();
		string invalid;
		if (!list.is_array())
		{
			invalid = "Temp settings must be an array";
		}
		else
		{
			for (auto &jSensor : list)
			{
				if (!jSensor.is_object() || !jSensor.contains("id") || !jSensor["id"].is_string())
				{
					invalid = "Each sensor needs an id";
				}
				else if (jSensor.contains("compensateAbsolute") && jSensor["compensateAbsolute"].is_number() && !safety::offsetValid(jSensor["compensateAbsolute"].get<float>()))
				{
					invalid = "compensateAbsolute must be within ±10 K";
				}
				else if (jSensor.contains("compensateRelative") && jSensor["compensateRelative"].is_number() && !safety::factorValid(jSensor["compensateRelative"].get<float>()))
				{
					invalid = "compensateRelative must be within 0.8-1.2";
				}
			}
		}
		if (!invalid.empty())
		{
			fail("OUT_OF_RANGE", invalid);
		}
		else if (string running = this->controlRun ? this->sensorChangeWhileRunning(list) : ""; !running.empty())
		{
			fail("RUNNING", running);
		}
		else
		{
			this->saveTempSensorSettings(list);
			if (this->controlRun)
			{
				this->logEvent("sensor", "Sensor settings changed during the run");
			}
		}
	}
	else if (command == "DetectTempSensors")
	{
		this->detectOnewireTemperatureSensors();
	}
	else if (command == "GetHeaterSettings")
	{
		json jHeaters = json::array({});
		for (auto const &heater : this->heaters)
		{
			jHeaters.push_back(heater->to_json());
		}
		resultData = jHeaters;
	}
	else if (command == "SaveHeaterSettings")
	{
		try
		{
			this->saveHeaterSettings(jCommand.contains("data") ? jCommand["data"] : json());
		}
		catch (const std::exception &e)
		{
			fail("INVALID", e.what());
		}
	}
	else if (command == "GetWifiSettings")
	{
		// get data from wifi-connect
		if (this->GetWifiSettingsJson)
		{
			resultData = this->GetWifiSettingsJson();
		}
	}
	else if (command == "SaveWifiSettings")
	{
		// save via wifi-connect
		if (this->SaveWifiSettingsJson)
		{
			this->SaveWifiSettingsJson(data);
		}
		message = "Please restart device for changes to have effect!";
	}
	else if (command == "ScanWifi")
	{
		// scans for networks
		if (this->ScanWifiJson)
		{
			resultData = this->ScanWifiJson();
		}
	}
	else if (command == "GetStackInfo")
	{
		// minimal freier Stack je Task seit dem Start (Review #27), plus Heap
		json jStacks = json::object();
		{
			std::lock_guard<std::mutex> lock(this->stackMutex);
			for (auto &[name, freeBytes] : this->stackFreeMin)
			{
				jStacks[name] = freeBytes;
			}
		}
		resultData = {
			{"stackFreeMin", jStacks},
			{"heapFree", esp_get_free_heap_size()},
			{"heapFreeMin", esp_get_minimum_free_heap_size()},
			{"uptime", (int64_t)(esp_timer_get_time() / 1000000)},
			{"resetReason", this->resetReason},
		};
	}
	else if (command == "GetSystemSettings")
	{
		// gespeicherte Werte anzeigen (gelten nach dem Neustart), nicht die gerade aktiven
		resultData = {
			{"onewirePin", this->settingsManager->Read("onewirePin", (uint16_t)CONFIG_ONEWIRE)},
			{"displaySclPin", this->settingsManager->Read("displaySclPin", (uint16_t)CONFIG_DISPLAY_SCL)},
			{"displaySdaPin", this->settingsManager->Read("displaySdaPin", (uint16_t)CONFIG_DISPLAY_SDA)},
			{"displayAddress", this->displayAddress},
			{"stirPin", this->settingsManager->Read("stirPin", (uint16_t)CONFIG_STIR)},
			{"stirButtonPin", this->settingsManager->Read("stirButtonPin", (uint16_t)CONFIG_STIR_BUTTON)},
			{"scheduleButtonPin", this->settingsManager->Read("schedButtonPin", (uint16_t)CONFIG_SCHEDULE_BUTTON)},
			{"nextScheduleButtonPin", this->settingsManager->Read("nextSchedBtnPin", (uint16_t)CONFIG_NEXT_SCHEDULE_BUTTON)},
			{"buzzerPin", this->settingsManager->Read("buzzerPin", (uint16_t)CONFIG_BUZZER)},
			{"buzzerTime", this->buzzerTime},
			{"invertOutputs", this->polarityConfirmed ? this->settingsManager->Read("invertOutputs", (bool)this->invertOutputs) : (bool)this->invertOutputs},
			{"outputPolarityConfirmed", this->polarityConfirmed},
			{"mqttUri", this->mqttUri},
			{"temperatureScale", this->temperatureScale},
			{"recoveryAvailable", esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL) != NULL},
			{"appHeatAllowed", this->appHeatAllowed},
			{"heatRequiresPump", this->heatRequiresPump},
			{"apiPin", this->apiPin.empty() ? "" : "********"},
			{"apiPinSet", !this->apiPin.empty()},
			{"acceptDefaultApPassword", this->acceptDefaultApPassword},
			{"configFault", this->configFault.empty() ? json(nullptr) : json(this->configFault)},
			{"pinWarnings", this->pinWarnings},
		};
	}
	else if (command == "SaveSystemSettings")
	{
		string error = this->saveSystemSettingsJson(data);
		if (!error.empty())
		{
			fail("INVALID", error);
		}
		else
		{
			message = "Please restart device for changes to have effect!";
		}
	}
	else if (command == "Reboot")
	{
		xTaskCreate(&this->reboot, "reboot_task", 3072, this, 5, NULL);
	}
	else if (command == "FactoryReset")
	{
		this->settingsManager->FactoryReset();
		message = "Device will restart shortly, reconnect to factory wifi settings to continue!";
		xTaskCreate(&this->reboot, "reboot_task", 3072, this, 5, NULL);
	}
	else if (command == "BootIntoRecovery")
	{
		message = this->bootIntoRecovery();

		if (message.find("Error") != std::string::npos)
		{
			fail("OTHER", message);
		}
		else
		{
			xTaskCreate(&this->reboot, "reboot_task", 3072, this, 5, NULL);
		}
	}
	else
	{
		fail("INVALID", "Unknown command " + command);
	}

	// nur unter stateMutex eindeutig diesem Befehl zuzuordnen (sonst evtl. Fehler eines anderen Tasks)
	// SaveWifiSettings läuft ohne stateMutex, schreibt aber selbst ins NVS (früher: Fehler als Erfolg gemeldet)
	if ((!lockFree || command == "SaveWifiSettings") && !readOnly && this->settingsManager->WriteErrors != writeErrorsBefore)
	{
		// früher meldete die Oberfläche "gespeichert", obwohl NVS voll/defekt war
		fail("NVS_ERROR", "Settings could not be saved to flash (NVS)");
	}

	string resultPayload = reply(resultData, success, message, code);

	if (!readOnly && !requestId.empty())
	{
		std::lock_guard<std::mutex> apiLock(this->apiMutex);
		this->requestCache.emplace_back(command + "\n" + requestId, resultPayload);
		while (this->requestCache.size() > 16)
		{
			this->requestCache.pop_front();
		}
	}

	return resultPayload;
}

httpd_handle_t BrewEngine::startWebserver(void)
{

	httpd_uri_t indexUri;
	indexUri.uri = "/";
	indexUri.method = HTTP_GET;
	indexUri.handler = this->indexGetHandler;

	httpd_uri_t logoUri;
	logoUri.uri = "/logo.svg";
	logoUri.method = HTTP_GET;
	logoUri.handler = this->logoGetHandler;

	httpd_uri_t manifestUri;
	manifestUri.uri = "/manifest.json";
	manifestUri.method = HTTP_GET;
	manifestUri.handler = this->manifestGetHandler;

	httpd_uri_t postUri;
	postUri.uri = "/api";
	postUri.method = HTTP_POST;
	postUri.handler = this->apiPostHandler;

	httpd_uri_t optionsUri;
	optionsUri.uri = "/api";
	optionsUri.method = HTTP_OPTIONS;
	optionsUri.handler = this->apiOptionsHandler;

	httpd_uri_t otherUri;
	otherUri.uri = "/*";
	otherUri.method = HTTP_GET;
	otherUri.handler = this->otherGetHandler;

	httpd_handle_t server = NULL;
	httpd_config_t config = HTTPD_DEFAULT_CONFIG();
	// whiout this the esp crashed whitout a proper warning
	config.stack_size = 20480;
	config.uri_match_fn = httpd_uri_match_wildcard;
	// Browser halten mehrere Keep-Alive-Verbindungen offen. Ohne LRU-Purge nahm der Server nach
	// 7 belegten Sockets keine neuen Verbindungen mehr an -> API hing minutenlang (im Test gesehen).
	config.lru_purge_enable = true;
	config.max_open_sockets = 7; // LWIP_MAX_SOCKETS (10) - 3 interne
	// kurz: ein langsamer Client hält den einzigen httpd-Task (und damit auch "Stop" über das Web) fest
	config.recv_wait_timeout = 2;
	config.send_wait_timeout = 5;

	// Start the httpd server
	ESP_LOGI(TAG, "Starting server on port: '%d'", config.server_port);
	if (httpd_start(&server, &config) == ESP_OK)
	{
		// Set URI handlers
		httpd_register_uri_handler(server, &indexUri);
		httpd_register_uri_handler(server, &logoUri);
		httpd_register_uri_handler(server, &manifestUri);
		httpd_register_uri_handler(server, &otherUri);
		httpd_register_uri_handler(server, &postUri);
		httpd_register_uri_handler(server, &optionsUri);
		return server;
	}

	ESP_LOGI(TAG, "Error starting server!");
	return NULL;
}

void BrewEngine::logRemote(const string &message)
{
	if (!this->mqttEnabled)
	{
		return;
	}
	json jPayload;
	jPayload["time"] = this->to_iso_8601(std::chrono::system_clock::now());
	jPayload["level"] = "Info";
	jPayload["message"] = message;
	// nur einreihen; gesendet wird im Messtask ohne stateMutex
	std::lock_guard<std::mutex> lock(this->mqttMutex);
	if (this->mqttQueue.size() < 30)
	{
		this->mqttQueue.emplace_back(this->mqttTopicLog, jPayload.dump(-1, ' ', false, json::error_handler_t::replace));
	}
}

void BrewEngine::stopWebserver(httpd_handle_t server)
{
	// Stop the httpd server
	httpd_stop(server);
}

esp_err_t BrewEngine::indexGetHandler(httpd_req_t *req)
{
	// ESP_LOGI(TAG, "index_get_handler");
	extern const unsigned char index_html_start[] asm("_binary_index_html_gz_start");
	extern const unsigned char index_html_end[] asm("_binary_index_html_gz_end");
	const size_t index_html_size = (index_html_end - index_html_start);

	// ETag aus dem Firmware-Hash: nach einem Update lädt der Browser die neue Oberfläche sicher neu,
	// sonst reicht eine 304-Antwort (spart ~100 KB über schwaches WLAN)
	static char etag[24] = {0};
	if (etag[0] == 0)
	{
		char sha[17] = {0};
		esp_app_get_elf_sha256(sha, sizeof(sha));
		snprintf(etag, sizeof(etag), "\"%s\"", sha);
	}
	httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
	httpd_resp_set_hdr(req, "ETag", etag);
	if (getHeader(req, "If-None-Match") == etag)
	{
		httpd_resp_set_status(req, "304 Not Modified");
		httpd_resp_send(req, NULL, 0);
		return ESP_OK;
	}
	httpd_resp_set_type(req, "text/html");
	httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
	httpd_resp_send(req, (const char *)index_html_start, index_html_size);

	return ESP_OK;
}

esp_err_t BrewEngine::logoGetHandler(httpd_req_t *req)
{
	extern const unsigned char logo_svg_file_start[] asm("_binary_logo_svg_gz_start");
	extern const unsigned char logo_svg_file_end[] asm("_binary_logo_svg_gz_end");
	const size_t logo_svg_file_size = (logo_svg_file_end - logo_svg_file_start);
	httpd_resp_set_type(req, "image/svg+xml");
	httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
	httpd_resp_send(req, (const char *)logo_svg_file_start, logo_svg_file_size);

	return ESP_OK;
}

esp_err_t BrewEngine::manifestGetHandler(httpd_req_t *req)
{
	extern const unsigned char manifest_json_file_start[] asm("_binary_manifest_json_start");
	extern const unsigned char manifest_json_file_end[] asm("_binary_manifest_json_end");
	const size_t manifest_json_file_size = (manifest_json_file_end - manifest_json_file_start);
	httpd_resp_set_type(req, "application/json");
	httpd_resp_send(req, (const char *)manifest_json_file_start, manifest_json_file_size);

	return ESP_OK;
}

esp_err_t BrewEngine::otherGetHandler(httpd_req_t *req)
{
	// Seiten der Web-App (z. B. /control, /mashschedules) direkt ausliefern, damit Neuladen und
	// Lesezeichen funktionieren. Pfade mit Dateiendung (unbekannte Dateien) weiter auf / umleiten.
	string uri = req->uri;
	auto q = uri.find('?');
	string path = q == string::npos ? uri : uri.substr(0, q);
	if (path.find('.') == string::npos && path.rfind("/api", 0) != 0)
	{
		return indexGetHandler(req);
	}

	httpd_resp_set_status(req, "307 Temporary Redirect");
	httpd_resp_set_hdr(req, "Location", "/");
	httpd_resp_send(req, "<html><body>Wrong</body></html>", 0); // Response body can be empty

	return ESP_OK;
}

// ---------------------------------------------------------------- API-Absicherung
// Früher: "Access-Control-Allow-Origin: *" -> jede Webseite im Browser eines Nutzers im LAN konnte
// die Heizung steuern und das WLAN-Passwort lesen. Jetzt:
//  - CORS nur für eine per Kconfig freigegebene Origin (Web-Entwicklung), sonst gar nicht
//  - POST nur mit Content-Type application/json (erzwingt bei fremden Seiten einen Preflight)
//  - Origin muss zum Host passen (Schutz vor CSRF)
//  - Host muss eine IP oder der eigene Hostname sein (Schutz vor DNS-Rebinding, abschaltbar)
static string getHeader(httpd_req_t *req, const char *name)
{
	size_t len = httpd_req_get_hdr_value_len(req, name);
	if (len == 0 || len > 256)
	{
		return "";
	}
	string value(len + 1, '\0');
	if (httpd_req_get_hdr_value_str(req, name, value.data(), value.size()) != ESP_OK)
	{
		return "";
	}
	value.resize(len);
	return value;
}

static string toLower(string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c)
				   { return (char)std::tolower(c); });
	return s;
}

static bool corsOriginAllowed(const string &origin)
{
#ifdef CONFIG_API_CORS_ORIGIN
	string allowed = CONFIG_API_CORS_ORIGIN;
	return !allowed.empty() && toLower(origin) == toLower(allowed);
#else
	return false;
#endif
}

static bool hostAllowed(const string &hostHeader, const string &hostname)
{
#if defined(CONFIG_API_STRICT_HOST) && !CONFIG_API_STRICT_HOST
	return true;
#else
	string host = toLower(hostHeader);
	if (host.empty())
	{
		return true; // HTTP/1.0-Clients ohne Host-Header (Browser senden ihn immer)
	}
	if (host[0] == '[')
	{
		return true; // IPv6-Literal
	}
	auto colon = host.find(':');
	if (colon != string::npos)
	{
		host.resize(colon);
	}
	if (!host.empty() && std::all_of(host.begin(), host.end(), [](char c)
									 { return std::isdigit((unsigned char)c) || c == '.'; }))
	{
		return true; // IPv4-Literal
	}
	string own = toLower(hostname);
	if (own.empty())
	{
		return false;
	}
	if (host == own)
	{
		return true;
	}
	// nur übliche lokale Domains: "brewengine.angreifer.de" darf nicht passen (der Standard-Hostname
	// ist öffentlich bekannt). Andere Aliasse: CONFIG_API_STRICT_HOST abschalten.
	static const char *localSuffixes[] = {"local", "lan", "home", "home.arpa", "localdomain", "fritz.box", "internal", "intranet", "box"};
	for (const char *suffix : localSuffixes)
	{
		if (host == own + "." + suffix)
		{
			return true;
		}
	}
	return false;
#endif
}

// liefert leeren String, wenn erlaubt, sonst den Grund
static string checkApiRequest(httpd_req_t *req, const string &hostname, bool isPost)
{
	string host = getHeader(req, "Host");
	if (!hostAllowed(host, hostname))
	{
		return "host not allowed";
	}
	string origin = getHeader(req, "Origin");
	if (!origin.empty() && !corsOriginAllowed(origin))
	{
		auto pos = origin.find("://");
		string originHost = pos == string::npos ? origin : origin.substr(pos + 3);
		if (toLower(originHost) != toLower(host))
		{
			return "cross-origin request not allowed";
		}
	}
	if (isPost && toLower(getHeader(req, "Content-Type")).rfind("application/json", 0) != 0)
	{
		return "content-type must be application/json";
	}
	return "";
}

static void setCorsHeaders(httpd_req_t *req)
{
	string origin = getHeader(req, "Origin");
	if (!origin.empty() && corsOriginAllowed(origin))
	{
		// httpd kopiert den Wert nicht -> statischer Puffer aus der Konfiguration
#ifdef CONFIG_API_CORS_ORIGIN
		httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", CONFIG_API_CORS_ORIGIN);
		httpd_resp_set_hdr(req, "Vary", "Origin");
#endif
	}
}

// Adresse des HTTP-Clients (für die PIN-Sperre je Client)
static string clientAddress(httpd_req_t *req)
{
	int fd = httpd_req_to_sockfd(req);
	struct sockaddr_storage addr = {};
	socklen_t len = sizeof(addr);
	if (fd < 0 || getpeername(fd, (struct sockaddr *)&addr, &len) != 0)
	{
		return "";
	}
	char buf[48] = {};
	if (addr.ss_family == AF_INET)
	{
		inet_ntop(AF_INET, &((struct sockaddr_in *)&addr)->sin_addr, buf, sizeof(buf));
	}
#if LWIP_IPV6
	else if (addr.ss_family == AF_INET6)
	{
		inet_ntop(AF_INET6, &((struct sockaddr_in6 *)&addr)->sin6_addr, buf, sizeof(buf));
	}
#endif
	return buf;
}

esp_err_t BrewEngine::apiPostHandler(httpd_req_t *req)
{
	string denied = checkApiRequest(req, mainInstance->Hostname, true);
	if (!denied.empty())
	{
		ESP_LOGW(TAG, "API request rejected: %s", denied.c_str());
		httpd_resp_set_status(req, "403 Forbidden");
		httpd_resp_set_type(req, "text/plain");
		httpd_resp_sendstr(req, denied.c_str());
		return ESP_OK;
	}

	constexpr size_t maxBody = 16384; // Schutz vor Heap-Erschöpfung (Schedules sind deutlich kleiner)
	if (req->content_len > maxBody)
	{
		httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Request too large");
		return ESP_FAIL;
	}

	string stringBuffer;
	stringBuffer.reserve(req->content_len);
	char buf[256];
	size_t remaining = req->content_len;
	int timeouts = 0;

	// Gesamtfrist: ein Client, der alle paar Sekunden ein Byte schickt, blockierte sonst den einzigen
	// httpd-Task (und damit auch "Stop") beliebig lange
	int64_t recvStartUs = esp_timer_get_time();
	while (remaining > 0)
	{
		if (esp_timer_get_time() - recvStartUs > 4LL * 1000000) // 16 KB brauchen auch im schwachen WLAN < 1 s
		{
			ESP_LOGW(TAG, "Request body too slow, aborting");
			return ESP_FAIL;
		}
		int ret = httpd_req_recv(req, buf, std::min(remaining, sizeof(buf)));
		if (ret <= 0)
		{
			// früher uint32_t -> Fehlercodes nie erkannt, Endlosschleife bei Timeout
			if (ret == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3)
			{
				continue;
			}
			return ESP_FAIL;
		}
		remaining -= ret;
		stringBuffer.append(buf, ret);
	}

	string commandResult;
	try
	{
		if (!jsonutil::depthOk(stringBuffer, 16))
		{
			json jError;
			jError["data"] = nullptr;
			jError["success"] = false;
			jError["message"] = "Request nested too deeply";
			jError["code"] = "TOO_DEEP";
			commandResult = jError.dump();
		}
		else
		{
			commandResult = mainInstance->processCommand(stringBuffer, getHeader(req, "X-Brew-Pin"), clientAddress(req)); // sperrt selbst
		}
	}
	catch (const std::exception &e)
	{
		// früher: jede Exception (kaputtes JSON, falscher Typ) -> abort() -> Neustart mitten im Brauen
		ESP_LOGW(TAG, "Command failed: %s", e.what());
		json jError;
		jError["data"] = nullptr;
		jError["success"] = false;
		jError["message"] = string("Invalid request: ") + e.what();
		jError["code"] = "INVALID";
		commandResult = jError.dump(-1, ' ', false, json::error_handler_t::replace);
	}

	httpd_resp_set_type(req, "application/json");
	setCorsHeaders(req);
	httpd_resp_sendstr(req, commandResult.c_str());

	return ESP_OK;
}

// needed for cors
esp_err_t BrewEngine::apiOptionsHandler(httpd_req_t *req)
{
	// Preflight nur für die freigegebene Entwicklungs-Origin beantworten
	string origin = getHeader(req, "Origin");
	if (!origin.empty() && corsOriginAllowed(origin))
	{
		setCorsHeaders(req);
		httpd_resp_set_hdr(req, "Access-Control-Max-Age", "600");
		httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "POST, OPTIONS");
		httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type, X-Brew-Pin");
		httpd_resp_set_status(req, "204 No Content");
	}
	else
	{
		httpd_resp_set_status(req, "403 Forbidden");
	}
	httpd_resp_send(req, NULL, 0);

	return ESP_OK;
}

string BrewEngine::to_iso_8601(std::chrono::time_point<std::chrono::system_clock> t)
{
	// e.g. 2016-08-30T08:18:51.867479 (UTC)
	// strftime in einen Puffer statt stringstream/put_time (Review #37), gmtime_r ist threadsicher
	auto epoch_seconds = std::chrono::system_clock::to_time_t(t);
	auto truncated = std::chrono::system_clock::from_time_t(epoch_seconds);
	long long delta_us = std::chrono::duration_cast<std::chrono::microseconds>(t - truncated).count();
	if (delta_us < 0)
	{
		delta_us = 0;
	}

	struct tm tmUtc;
	gmtime_r(&epoch_seconds, &tmUtc);
	char buf[40];
	size_t n = strftime(buf, sizeof(buf), "%FT%T", &tmUtc);
	snprintf(buf + n, sizeof(buf) - n, ".%06lld", delta_us);
	return string(buf);
}
