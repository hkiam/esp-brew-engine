/*
 * esp-brew-engine
 * Copyright (C) Dekien Jeroen 2024
 */
#include "brew-engine.h"

#include <cmath>
#include <cstdio>
#include "esp_rom_sys.h"
#include "esp_timer.h"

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

	if (this->invertOutputs)
	{
		this->gpioHigh = 0;
		this->gpioLow = 1;
	}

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

	this->initOneWire();

	this->detectOnewireTemperatureSensors();

	this->initMqtt();

	this->run = true;
	this->initButtons();
	this->initDisplay();

	xTaskCreate(&this->readLoop, "readloop_task", 4096, this, 5, NULL);

	this->server = this->startWebserver();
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
		this->initOutputPin(heater->pinNr);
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
	xTaskCreate(&this->buttonLoop, "button_task", 6144, this, 4, NULL); // start() -> loadSchedule braucht Stack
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

		// Plan-Taster: langer Druck (2 s) = Stop, auch während einer App-Session (Not-Aus am Gerät).
		// In einer App-Session ist der kurze Druck SET und wird erst beim Loslassen ausgewertet.
		bool scheduleDown = pressed(scheduleButton);
		bool appSession = false;
		{
			std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
			appSession = instance->extActive && instance->extApplied.session && instance->PressSetCallback;
		}
		if (scheduleButton.stablePressed && !scheduleButton.longHandled && scheduleButton.heldTicks >= kLongPressTicks)
		{
			scheduleButton.longHandled = true;
			std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
			ESP_LOGW(TAG, "Stop by long press");
			instance->stopUnlocked();
			instance->Beep(2);
		}
		if (appSession && scheduleButton.released && !scheduleButton.longHandled)
		{
			// Während einer Grainfather-Session wirkt der kurze Druck wie SET am G30
			ESP_LOGI(TAG, "SET pressed by button");
			instance->PressSetCallback();
		}
		if (scheduleDown && !appSession)
		{
			std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);
			if (instance->controlRun)
			{
				ESP_LOGI(TAG, "Schedule stopped by button");
				instance->stop();
			}
			else
			{
				if (instance->selectedMashScheduleName.empty())
				{
					ESP_LOGW(TAG, "No schedule selected; ignoring schedule button");
				}
				else
				{
					ESP_LOGI(TAG, "Schedule started by button");
					instance->start();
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
	this->invertOutputs = this->settingsManager->Read("invertOutputs", configInvertOutputs);

	// mqtt
	this->mqttUri = this->settingsManager->Read("mqttUri", (string)CONFIG_MQTT_URI);

	// temperature scale
	uint8_t defaultConfigScale = 0; // default to Celsius
#if defined(CONFIG_SCALE_FAHRENHEIT)
	defaultConfigScale = Fahrenheit;
#endif

	this->temperatureScale = (TemperatureScale)this->settingsManager->Read("tempScale", defaultConfigScale);

	ESP_LOGI(TAG, "Reading System Settings Done");
}

void BrewEngine::saveSystemSettingsJson(json config)
{
	ESP_LOGI(TAG, "Saving System Settings");

	if (!config["onewirePin"].is_null() && config["onewirePin"].is_number_integer())
	{
		int pin = config["onewirePin"];
		if (validOutputPin(pin))
		{
			this->settingsManager->Write("onewirePin", (uint16_t)pin);
			this->oneWire_PIN = (gpio_num_t)pin;
		}
		else
		{
			ESP_LOGW(TAG, "Ignoring invalid pin %d for onewirePin", pin);
		}
	}
	if (!config["displaySclPin"].is_null() && config["displaySclPin"].is_number())
	{
		this->settingsManager->Write("displaySclPin", (uint16_t)config["displaySclPin"]);
		this->displayScl_PIN = (gpio_num_t)config["displaySclPin"];
	}
	if (!config["displaySdaPin"].is_null() && config["displaySdaPin"].is_number())
	{
		this->settingsManager->Write("displaySdaPin", (uint16_t)config["displaySdaPin"]);
		this->displaySda_PIN = (gpio_num_t)config["displaySdaPin"];
	}
	if (!config["displayAddress"].is_null() && config["displayAddress"].is_number_unsigned())
	{
		uint8_t address = (uint8_t)config["displayAddress"];
		if (address >= 0x08 && address <= 0x77)
		{
			this->settingsManager->Write("displayAddr", address);
			this->displayAddress = address;
		}
	}
	if (!config["stirPin"].is_null() && config["stirPin"].is_number_integer())
	{
		int pin = config["stirPin"];
		if (validOutputPin(pin))
		{
			this->settingsManager->Write("stirPin", (uint16_t)pin);
			if (pin != this->stir_PIN)
			{
				// alten Ausgang sicher abschalten (früher lief das Rührwerk am alten Pin weiter, Review #30);
				// der neue Pin wird erst nach dem Neustart initialisiert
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
		}
		else
		{
			ESP_LOGW(TAG, "Ignoring invalid pin %d for stirPin", pin);
		}
	}
	if (!config["stirButtonPin"].is_null() && config["stirButtonPin"].is_number())
	{
		int pin = config["stirButtonPin"];
		if (pin >= 0 && pin <= 33 && (pin == 0 || GPIO_IS_VALID_GPIO(pin)))
		{
			this->settingsManager->Write("stirButtonPin", (uint16_t)pin);
			this->stirButton_PIN = (gpio_num_t)pin;
		}
	}
	if (!config["scheduleButtonPin"].is_null() && config["scheduleButtonPin"].is_number())
	{
		int pin = config["scheduleButtonPin"];
		if (pin >= 0 && pin <= 33 && (pin == 0 || GPIO_IS_VALID_GPIO(pin)))
		{
			this->settingsManager->Write("schedButtonPin", (uint16_t)pin);
			this->scheduleButton_PIN = (gpio_num_t)pin;
		}
	}
	if (!config["nextScheduleButtonPin"].is_null() && config["nextScheduleButtonPin"].is_number())
	{
		int pin = config["nextScheduleButtonPin"];
		if (pin >= 0 && pin <= 33 && (pin == 0 || GPIO_IS_VALID_GPIO(pin)))
		{
			this->settingsManager->Write("nextSchedBtnPin", (uint16_t)pin);
			this->nextScheduleButton_PIN = (gpio_num_t)pin;
		}
	}
	if (!config["buzzerPin"].is_null() && config["buzzerPin"].is_number_integer())
	{
		int pin = config["buzzerPin"];
		if (validOutputPin(pin))
		{
			this->settingsManager->Write("buzzerPin", (uint16_t)pin);
			if (pin != this->buzzer_PIN)
			{
				if (this->buzzer_PIN > 0)
				{
					gpio_set_level(this->buzzer_PIN, this->gpioLow);
				}
				this->buzzer_PIN = (gpio_num_t)0; // neuer Pin ist erst nach dem Neustart initialisiert
			}
		}
		else
		{
			ESP_LOGW(TAG, "Ignoring invalid pin %d for buzzerPin", pin);
		}
	}
	if (!config["buzzerTime"].is_null() && config["buzzerTime"].is_number())
	{
		this->settingsManager->Write("buzzerTime", (uint8_t)config["buzzerTime"]);
		this->buzzerTime = (uint8_t)config["buzzerTime"];
	}
	if (!config["invertOutputs"].is_null() && config["invertOutputs"].is_boolean())
	{
		// wirkt erst nach dem Neustart (Pegel gpioHigh/gpioLow werden beim Start festgelegt)
		this->settingsManager->Write("invertOutputs", (bool)config["invertOutputs"]);
	}
	if (!config["mqttUri"].is_null() && config["mqttUri"].is_string())
	{
		this->settingsManager->Write("mqttUri", (string)config["mqttUri"]);
		this->mqttUri = config["mqttUri"];
	}
	if (!config["temperatureScale"].is_null() && config["temperatureScale"].is_number() && (uint8_t)config["temperatureScale"] != this->temperatureScale && this->controlRun)
	{
		// Ein Wechsel C/F während des Betriebs würde Soll- und Istwerte in verschiedenen Einheiten mischen
		ESP_LOGW(TAG, "Temperature scale cannot be changed while running, ignoring");
	}
	else if (!config["temperatureScale"].is_null() && config["temperatureScale"].is_number() && (uint8_t)config["temperatureScale"] <= Fahrenheit)
	{
		uint8_t scale = (uint8_t)config["temperatureScale"];
		this->settingsManager->Write("tempScale", scale); // key is limited to x chars so we shorten it
		this->temperatureScale = (TemperatureScale)config["temperatureScale"];
	}

	ESP_LOGI(TAG, "Saving System Settings Done");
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

		ESP_LOGI(TAG, "Sensor From Settings address: %016llX, ID:%llu", sensorId, sensorId);

		this->sensors.insert_or_assign(sensorId, sensor);
	}
}

void BrewEngine::saveTempSensorSettings(const json &jTempSensors)
{
	ESP_LOGI(TAG, "Saving Temp Sensor Settings");

	if (!jTempSensors.is_array())
	{
		ESP_LOGW(TAG, "Temp settings must be an array!");
		return;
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
			sensor->name = jSensor["name"];
			sensor->color = jSensor["color"];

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

			if (!jSensor["compensateAbsolute"].is_null() && jSensor["compensateAbsolute"].is_number())
			{
				sensor->compensateAbsolute = (float)jSensor["compensateAbsolute"];
			}

			if (!jSensor["compensateRelative"].is_null() && jSensor["compensateRelative"].is_number())
			{
				sensor->compensateRelative = (float)jSensor["compensateRelative"];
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
					sensor->useForControl = true;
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

bool BrewEngine::start(string *error)
{
	std::lock_guard<std::recursive_mutex> lock(this->stateMutex);
	auto fail = [&](const string &msg)
	{
		ESP_LOGE(TAG, "Start failed: %s", msg.c_str());
		if (error)
		{
			*error = msg;
		}
		return false;
	};

	// don't start if we are already running
	if (this->controlRun)
	{
		return fail("A program is already running, stop it first");
	}
	this->paused = false;
	this->faultMessage.clear();

	this->inOverTime = false;
	this->boostStatus = Off;
	this->overrideTargetTemperature = std::nullopt;
	// clear old temp log
	this->tempLog.clear();

	// also clear old steps
	for (auto const &step : this->executionSteps)
	{
		delete step.second;
	}
	this->executionSteps.clear();

	bool withSchedule = false;
	if (this->selectedMashScheduleName.empty() == false)
	{
		this->loadSchedule();
		if (this->executionSteps.empty())
		{
			// früher: controlLoop griff auf nicht vorhandene Schritte zu -> Absturz
			return fail("Schedule " + this->selectedMashScheduleName + " could not be loaded");
		}
		this->currentMashStep = 1; // 0 is current temp, so we can start at 1
		withSchedule = true;
	}
	else
	{
		// if no schedule is selected, we set the boil flag based on temperature
		this->boilRun = this->targetTemperature >= this->boilPointDisplay() - this->kelvinDisplay(2.0f);
	}

	this->extOwnsRun = false; // Lauf gehört der Weboberfläche bzw. dem Taster
	this->startControlTasks(withSchedule);
	if (!this->controlRun)
	{
		return fail("Control tasks could not be started");
	}
	this->statusText = "Running";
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
		spawn(&this->controlLoop, "controlloop_task", 6144, 5);
	}
	if (!ok)
	{
		// früher lief z. B. der PID ohne Ablauf weiter; jetzt sauber abbrechen (Heap knapp?)
		this->stopUnlocked();
		this->faultMessage = "Control tasks could not be started (out of memory?)";
		this->statusText = "Fault";
	}
}

void BrewEngine::loadSchedule()
{
	auto pos = this->mashSchedules.find(this->selectedMashScheduleName);

	if (pos == this->mashSchedules.end())
	{
		ESP_LOGE(TAG, "Program with name: %s not found!", this->selectedMashScheduleName.c_str());
		return;
	}
	auto schedule = pos->second;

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

	string iso_string = this->to_iso_8601(prevTime);
	ESP_LOGI(TAG, "Time:%s, Temp:%f Extend:%d", iso_string.c_str(), prevTemp, execStep0->extendIfNeeded);

	int extendNotifications = 0;

	stepIndex++;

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
		float stepStartTemp = prevTemp;
		// a step can actualy be 2 different executions, 1 step time that needs substeps calcualted, and one fixed

		if (step->stepTime > 0 || step->extendStepTimeIfNeeded)
		{

			int stepTime = step->stepTime;

			// when the users request step extended, we need a step so 0 isn't valid we default to 1 min
			if (stepTime == 0)
			{
				stepTime = 1;
				extendNotifications += 60;
			}

			auto stepEndTime = prevTime + minutes(stepTime);

			int subStepsInStep;

			// When boost mode is active we don't want substeps this only complicates things
			if (step->allowBoost && this->boostModeUntil > 0)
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

			float tempDiffPerStep = (step->temperature - prevTemp) / (float)subStepsInStep;

			float prevStepTemp = prevTemp;

			for (int j = 0; j < subStepsInStep; j++)
			{
				system_clock::time_point executionStepTime = prevTime;
				executionStepTime += seconds((j + 1) * stepInterval);
				// der letzte Teilschritt endet immer genau am Rampenende; früher lag er bei Boost-Schritten
				// und bei stepInterval > Rampendauer ein Intervall nach dem Start bzw. hinter dem Ende
				// (Zeiten nicht monoton, Überzeit-Prüfung zur falschen Zeit)
				if (j == subStepsInStep - 1 || executionStepTime > stepEndTime)
				{
					executionStepTime = stepEndTime;
				}

				float subStepTemp = prevTemp + (tempDiffPerStep * ((float)j + 1));

				// insert the current as starting point
				auto execStep = new ExecutionStep();
				execStep->time = executionStepTime;
				execStep->temperature = subStepTemp;
				execStep->extendIfNeeded = false;
				annotate(execStep, step, stepStartTemp, false);

				if (step->allowBoost && this->boostModeUntil > 0)
				{
					execStep->allowBoost = true;
				}
				else
				{
					execStep->allowBoost = false;
				}

				// set extend if needed on last step if configured
				if (j == (subStepsInStep - 1) && step->extendStepTimeIfNeeded)
				{
					execStep->extendIfNeeded = true;
				}

				float diff = std::fabs(subStepTemp - prevStepTemp);
				// ESP_LOGI(TAG, "Diff:%f, subStepTemp:%f prevStepTemp:%f", diff, subStepTemp, prevStepTemp);

				// only insert if difference or if last step more then 1 degree
				if (diff > 1 || (j == subStepsInStep - 1))
				{
					this->executionSteps.insert(std::make_pair(stepIndex, execStep));
					prevStepTemp = execStep->temperature;
					stepIndex++;

					// Convert the time_point to an ISO 8601 string
					string iso_string = this->to_iso_8601(executionStepTime);

					ESP_LOGI(TAG, "Time:%s, Temp:%f Extend:%d", iso_string.c_str(), subStepTemp, execStep->extendIfNeeded);
				}
				else
				{
					delete execStep; // nicht übernommene Zwischenschritte freigeben (früher Speicherleck)
				}
			}

			prevTime = stepEndTime;
			prevTemp = prevStepTemp;
		}
		else
		{
			// we start in 10 seconds
			auto stepEndTime = prevTime + seconds(10);

			// go directly to temp
			auto execStep = new ExecutionStep();
			execStep->time = stepEndTime;
			execStep->temperature = (float)step->temperature;
			execStep->extendIfNeeded = step->extendStepTimeIfNeeded;
			annotate(execStep, step, stepStartTemp, false);

			this->executionSteps.insert(std::make_pair(stepIndex, execStep));

			stepIndex++;

			// Convert the time_point to an ISO 8601 string
			string iso_string = this->to_iso_8601(prevTime);

			ESP_LOGI(TAG, "Time:%s, Temp:%f Extend:%d", iso_string.c_str(), (float)step->temperature, execStep->extendIfNeeded);

			prevTime = stepEndTime;
			prevTemp = (float)step->temperature;
		}

		// for the hold time we just need add one point
		auto holdEndTime = prevTime + minutes(step->time);

		auto holdStep = new ExecutionStep();
		holdStep->time = holdEndTime;
		holdStep->temperature = (float)step->temperature;
		holdStep->extendIfNeeded = false;
		annotate(holdStep, step, step->temperature, true);

		this->executionSteps.insert(std::make_pair(stepIndex, holdStep));
		stepIndex++;

		prevTime = holdEndTime;
		prevTemp = step->temperature; // is normaly the same but this could change in futrure

		string iso_string2 = this->to_iso_8601(holdEndTime);
		ESP_LOGI(TAG, "Hold Time:%s, Temp:%f ", iso_string2.c_str(), (float)step->temperature);
	}

	// also add notifications
	for (auto const &notification : this->notifications)
	{
		delete notification;
	}
	this->notifications.clear();

	for (auto const &notification : schedule->notifications)
	{
		auto notificationTime = execStep0->time + minutes(notification->timeFromStart) + seconds(extendNotifications);

		// copy notification to new map
		auto newNotification = new Notification();
		newNotification->name = notification->name;
		newNotification->message = notification->message;
		newNotification->timeFromStart = notification->timeFromStart + (extendNotifications / 60); // in minutes
		newNotification->timePoint = notificationTime;
		newNotification->buzzer = notification->buzzer; // früher nicht übernommen -> Summer immer an

		this->notifications.push_back(newNotification);
	}

	// increate version so client can follow changes
	this->runningVersion++;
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

void BrewEngine::stop()
{
	std::lock_guard<std::recursive_mutex> lock(this->stateMutex);
	this->stopUnlocked();
}

void BrewEngine::stopUnlocked(bool latchExternal)
{
	if (latchExternal && (this->extApplied.heat || this->extOwnsRun))
	{
		// Stop durch Web, Taster, Übertemperatur oder Plausibilitätsprüfung: die App darf die
		// Heizung nicht von selbst wieder einschalten. Die Sperre fällt erst, wenn die App
		// "Heizung aus" meldet (Rückmeldung über ConsumeExternalStopRequest an den G30-Kern).
		this->extBlocked = true;
		this->extStopRequest = true;
		ESP_LOGW(TAG, "External control blocked until the app switches heating off");
	}
	this->extOwnsRun = false;
	this->paused = false;
	this->controlRun = false;
	++this->controlGeneration; // laufende Tasks dieser Runde beenden sich
	this->boostStatus = Off;
	this->inOverTime = false;
	this->manualOverrideOutput = std::nullopt; // Override nicht in den nächsten Lauf übernehmen
	this->statusText = "Idle";
	this->pidOutput = 0;
	this->allHeatersOff(); // sofort, nicht erst nach dem nächsten outputLoop-Durchlauf
}

void BrewEngine::allHeatersOff()
{
	for (auto const &heater : this->heaters)
	{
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
			timeSpan = std::clamp<int>(stirConfig["max"].get<int>(), 1, 1440);
		}
		if (stirConfig.contains("intervalStart") && stirConfig["intervalStart"].is_number())
		{
			intervalStart = std::clamp<int>(stirConfig["intervalStart"].get<int>(), 0, 1440);
		}
		if (stirConfig.contains("intervalStop") && stirConfig["intervalStop"].is_number())
		{
			intervalStop = std::clamp<int>(stirConfig["intervalStop"].get<int>(), 0, 1440);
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
			}
			else
			{
				system_clock::time_point now = std::chrono::system_clock::now();

				auto startStirTime = instance->stirStartCycle + minutes(instance->stirIntervalStart);
				auto stopStirTime = instance->stirStartCycle + minutes(instance->stirIntervalStop);
				auto cycleEnd = instance->stirStartCycle + minutes(instance->stirTimeSpan);

				gpio_set_level(instance->stir_PIN, (now >= startStirTime && now <= stopStirTime) ? instance->gpioHigh : instance->gpioLow);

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
		}
	}

	vTaskDelete(NULL);
}

void BrewEngine::readLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;

	int it = 0;
	uint32_t cycle = 0;

	while (instance->run)
	{
		instance->noteStack("read");
		vTaskDelay(pdMS_TO_TICKS(1000));
		cycle++;

		int nrOfSensors = 0;
		float sum = 0.0;
		std::vector<std::pair<uint64_t, float>> shownTemps;
		std::vector<uint64_t> lostSensors;

		{
			// Bus und Sensorliste exklusiv; Zustand wird danach unter stateMutex aktualisiert
			std::lock_guard<std::recursive_mutex> sensorLock(instance->sensorMutex);

			for (auto &[key, sensor] : instance->sensors)
			{
				if (!sensor->handle)
				{
					continue;
				}
				// getrennte Sensoren alle 30 s erneut versuchen (früher für immer deaktiviert)
				if (!sensor->connected && (cycle % 30) != 0)
				{
					continue;
				}

				float temperature = NAN;
				esp_err_t err = ds18b20_trigger_temperature_conversion(sensor->handle);
				if (err == ESP_OK)
				{
					err = ds18b20_get_temperature(sensor->handle, &temperature);
				}

				if (err == ESP_OK)
				{
					// 85 °C ist der Einschaltwert des DS18B20 (keine Wandlung erfolgt). Verglichen wird mit dem
					// letzten Rohwert (früher mit dem kompensierten Wert -> Offset konnte den Filter aushebeln).
					// Ein zweites 85 in Folge ist echt.
					bool powerOnValue = temperature == 85.0f && !(fabsf(sensor->lastRawC - 85.0f) <= 5.0f);
					sensor->lastRawC = temperature;
					if (!std::isfinite(temperature) || temperature < -55 || temperature > 125 || powerOnValue)
					{
						err = ESP_ERR_INVALID_RESPONSE;
					}
				}

				if (err != ESP_OK)
				{
					// einzelne Fehler tolerieren, nach 3 in Folge als getrennt markieren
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

				// conversion needed
				if (instance->temperatureScale == Fahrenheit)
				{
					temperature = (temperature * 1.8) + 32;
				}

				// apply compensation
				if (sensor->compensateAbsolute != 0)
				{
					temperature = temperature + sensor->compensateAbsolute;
				}
				if (sensor->compensateRelative != 0 && sensor->compensateRelative != 1)
				{
					temperature = temperature * sensor->compensateRelative;
				}

				if (sensor->useForControl)
				{
					sum += temperature;
					nrOfSensors++;
				}

				sensor->lastTemp = temperature;

				// we also add our temps to a map individualy, might be nice to see bottom and top temp in gui
				if (sensor->show)
				{
					shownTemps.emplace_back(key, temperature);
				}
			}
		}

		std::lock_guard<std::recursive_mutex> lock(instance->stateMutex);

		for (auto &[key, temp] : shownTemps)
		{
			instance->currentTemperatures.insert_or_assign(key, temp);
		}
		for (auto key : lostSensors)
		{
			instance->currentTemperatures.erase(key);
		}

		// Ohne gültigen Steuersensor bleibt der letzte Wert stehen, wird aber nach 10 s ungültig
		// (früher 0/0 = NaN -> PID vergiftet, Heizung u. U. dauerhaft an)
		if (nrOfSensors > 0)
		{
			float avg = sum / nrOfSensors;
			ESP_LOGD(TAG, "Avg Temperature: %.2f°", avg);
			instance->temperature = avg;
			instance->lastValidTemperatureUs = esp_timer_get_time();
		}

		bool fault = !instance->temperatureValid();
		if (fault != instance->sensorFault)
		{
			instance->sensorFault = fault;
			if (fault)
			{
				ESP_LOGE(TAG, "No valid temperature reading, heating is disabled!");
				instance->logRemote("Sensor fault: heating disabled");
				if (instance->controlRun)
				{
					instance->Beep(3); // früher stumm: der Plan lief ohne Heizung weiter
				}
			}
			else
			{
				ESP_LOGI(TAG, "Temperature reading recovered");
			}
		}

		// Übertemperaturschutz
		float tempC = instance->GetTemperatureC();
		if (std::isfinite(tempC) && tempC > instance->maxSafeTemperatureC && instance->controlRun)
		{
			ESP_LOGE(TAG, "Overtemperature %.1f°C, stopping!", tempC);
			instance->logRemote("Overtemperature: stopped");
			instance->stopUnlocked();
			instance->statusText = "Overtemperature";
			instance->faultMessage = "Overtemperature";
			instance->Beep(3);
		}

		// when controlrun is true we need to keep out data
		if (instance->controlRun && nrOfSensors > 0)
		{
			float avg = instance->temperature;
			// we don't have that much ram so we log only every 5 cycles

			it++;
			if (it > 5)
			{
				it = 0;
				int lastTemp = 0;

				if (!instance->tempLog.empty())
				{
					auto lastValue = instance->tempLog.rbegin();
					lastTemp = lastValue->second;
				}

				if (lastTemp != (int)avg)
				{
					time_t current_raw_time = time(0);
					instance->tempLog.insert(std::make_pair(current_raw_time, (int)avg));

					// Obergrenze, damit lange Läufe den Heap nicht aufbrauchen
					while (instance->tempLog.size() > 2000)
					{
						instance->tempLog.erase(instance->tempLog.begin());
					}

					ESP_LOGD(TAG, "Logging: %d°", (int)avg);
				}
			}

			if (instance->mqttEnabled)
			{
				string iso_datetime = to_iso_8601(std::chrono::system_clock::now());
				json jPayload;
				jPayload["time"] = iso_datetime;
				jPayload["temp"] = instance->temperature;
				jPayload["target"] = instance->targetTemperature;
				jPayload["output"] = instance->pidOutput;
				string payload = jPayload.dump(-1, ' ', false, json::error_handler_t::replace);

				// enqueue blockiert nicht (publish konnte bei nicht erreichbarem Broker den Messtakt anhalten)
				esp_mqtt_client_enqueue(instance->mqttClient, instance->mqttTopic.c_str(), payload.c_str(), 0, 1, 1, true);
			}
		}
	}

	vTaskDelete(NULL);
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
	int64_t windowStartUs = lastUs;
	int logCounter = 0;
	PlausibilityMonitor plausibility;

	while (instance->loopAlive(generation))
	{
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
			auto overrideOutput = instance->manualOverrideOutput;

			// PID immer in °C, damit dieselben Parameter für °C und °F gleich wirken
			auto toC = [&](float t)
			{ return instance->temperatureScale == Fahrenheit ? (t - 32.0) / 1.8 : (double)t; };

			// Kochen: Ziel auf den Siedepunkt begrenzen; ab Siedepunkt - 1 K feste Kochleistung
			double boilC = instance->activeBoilTempC();
			double targetC = toC(instance->targetTemperature);
			bool boilHold = valid && targetC >= boilC - 0.05 && toC(instance->temperature) >= boilC - 1.0;

			double pidOut = 0;
			if (valid)
			{
				// bei fester Leistung/Boost/Kochen den I-Anteil einfrieren (sonst Windup)
				bool integrate = !overrideOutput.has_value() && boost == Off && !boilHold;
				pidOut = pid->update(toC(instance->temperature), std::min(targetC, boilC), dt, integrate);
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
			else if (boilHold)
			{
				outputPercent = instance->boilPowerPercent;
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

			// Plausibilitätsprüfungen (nur mit gültigem Messwert)
			if (valid && instance->plausibilityChecks)
			{
				string fault = plausibility.check(nowUs, toC(instance->temperature), targetC, outputPercent, boilC);
				if (!fault.empty())
				{
					ESP_LOGE(TAG, "Plausibility: %s, stopping!", fault.c_str());
					instance->logRemote("Plausibility: " + fault);
					instance->stopUnlocked();
					instance->faultMessage = fault;
					instance->statusText = "Fault";
					instance->Beep(3);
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
				bool should = elapsed < onUntil;
				if (heater->burn && !should)
				{
					heater->burn = false;
					heater->offInWindow = true;
					ESP_LOGD(TAG, "Heater %s: Off", heater->name.c_str());
				}
				else if (!heater->burn && should && !heater->offInWindow)
				{
					heater->burn = true;
					ESP_LOGD(TAG, "Heater %s: On", heater->name.c_str());
				}
			}

			instance->pidHeartbeatUs = nowUs;
		}

		instance->noteStack("pid");
		vTaskDelay(pdMS_TO_TICKS(1000));
	}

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

	while (instance->loopAlive(generation))
	{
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
		}

		bool allowed = pidAlive && instance->temperatureValid();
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

			// Halt: Pause oder Fühlerausfall. Der Plan steht (alle Zeiten werden verschoben), die
			// Temperatur wird – mit gültigem Messwert – weiter gehalten. Früher lief der Plan bei
			// Fühlerausfall blind weiter und die Rasten waren hinterher zu kurz.
			bool hold = instance->paused || !instance->temperatureValid();
			if (hold)
			{
				if (!wasHolding)
				{
					ESP_LOGW(TAG, "Schedule on hold (%s)", instance->paused ? "paused" : "sensor fault");
				}
				holdMs += deltaMs;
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

	vTaskDelete(NULL);
}

void BrewEngine::controlTick(ControlState &st, system_clock::time_point now)
{
	auto nextPos = this->executionSteps.find(this->currentMashStep);
	if (nextPos == this->executionSteps.end())
	{
		// Programmende (früher: kein Signal, der Kessel blieb einfach stehen)
		ESP_LOGI(TAG, "Program Finished");
		this->logRemote("Program Finished");
		this->stopUnlocked(false);
		this->statusText = "Finished";
		this->Beep(3);
		return;
	}
	auto nextStep = nextPos->second;
	int64_t nowUs = esp_timer_get_time();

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

	// Boost: volle Leistung bis boostModeUntil % des Ziels, dann Pause bis die Temperatur wieder
	// fällt (Nachlauf des Heizelements abwarten). Früher endete die Pause beim ersten Rauschen um
	// 0,06 K oder hing ohne Abfall ewig; jetzt: Abfall um 0,2 K unter das Maximum oder 15 min.
	if (nextStep->allowBoost && !st.boostDone)
	{
		if (!std::isfinite(st.boostUntil))
		{
			st.boostUntil = nextStep->temperature * (float)this->boostModeUntil / 100.0f;
		}

		if (this->boostStatus == Off && this->temperature < st.boostUntil)
		{
			ESP_LOGI(TAG, "Boost Start Until: %.1f", st.boostUntil);
			this->logRemote("Boost Start");
			this->boostStatus = Boost;
			this->resetPitTime = true;
		}
		else if (this->boostStatus == Boost && this->temperature >= st.boostUntil)
		{
			ESP_LOGI(TAG, "Boost Rest Start");
			this->logRemote("Boost Rest Start");
			this->boostStatus = Rest;
			st.restMaxTemp = this->temperature;
			st.restStartUs = nowUs;
			this->resetPitTime = true;
		}
		else if (this->boostStatus == Rest)
		{
			st.restMaxTemp = std::max<float>(st.restMaxTemp, this->temperature);
			if (this->temperature < st.restMaxTemp - this->kelvinDisplay(0.2f) || nowUs - st.restStartUs > 15LL * 60 * 1000000)
			{
				ESP_LOGI(TAG, "Boost Rest End");
				this->logRemote("Boost Rest End");
				this->boostStatus = Off;
				st.boostDone = true; // kein zweiter Boost in diesem Schritt
				this->resetPitTime = true;
			}
		}
	}

	bool gotoNextStep = false;
	if (secondsToGo < 1)
	{
		// fehlender Abstand zum wirksamen Ziel (inkl. manuellem Sollwert); Abkühlschritte warten nach unten
		float missing = nextStep->cooling ? (this->temperature - reachTarget) : (reachTarget - this->temperature);

		if (nextStep->extendIfNeeded && !this->inOverTime && missing >= reachMargin)
		{
			ESP_LOGI(TAG, "OverTime Start");
			this->logRemote("OverTime Start");
			this->inOverTime = true;
			st.overTimeStartUs = nowUs;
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

			if (missing <= reachMargin || stagnant)
			{
				ESP_LOGI(TAG, "OverTime Done%s", stagnant ? " (stagnating)" : "");
				this->logRemote(stagnant ? "OverTime Done (stagnating)" : "OverTime Done");
				if (stagnant)
				{
					this->Beep(2);
				}
				this->inOverTime = false;
				this->recalculateScheduleAfterOverTime();
				gotoNextStep = true;
			}
			else if (!st.overTimeAlarmed && nowUs - st.overTimeStartUs > 30LL * 60 * 1000000)
			{
				ESP_LOGW(TAG, "OverTime longer than 30 min");
				this->logRemote("OverTime longer than 30 min");
				st.overTimeAlarmed = true;
				this->Beep(2);
			}
		}
		else
		{
			ESP_LOGI(TAG, "Going to next Step");
			gotoNextStep = true;
		}
	}

	// the pid needs to reset one step later so the next temp is set, oherwise it has a delay
	if (st.resetPIDNextStep)
	{
		st.resetPIDNextStep = false;
		this->resetPitTime = true;
	}

	if (gotoNextStep)
	{
		int prevMashStep = nextStep->mashStepIndex;
		this->currentMashStep++;

		this->boostStatus = Off;
		st.boostUntil = NAN;
		st.boostDone = false;

		auto following = this->executionSteps.find(this->currentMashStep);
		if (following != this->executionSteps.end() && following->second->mashStepIndex != prevMashStep)
		{
			this->overrideTargetTemperature = std::nullopt; // neuer Rast: manueller Sollwert endet
		}
		st.resetPIDNextStep = true;
	}

	// notifications, but only when not in overtime
	if (!this->inOverTime && !this->notifications.empty())
	{
		// they are sorted so we just have to check the first one that is not done
		for (auto &notification : this->notifications)
		{
			if (notification->done)
			{
				continue;
			}
			if (now > notification->timePoint)
			{
				ESP_LOGI(TAG, "Notify %s", notification->name.c_str());
				if (notification->buzzer)
				{
					this->Beep(1);
				}
				notification->done = true;
			}
			break;
		}
	}
}

bool BrewEngine::skipStep()
{
	// Rest der aktuellen Rast überspringen: alle folgenden Zeiten rücken nach vorn
	auto pos = this->executionSteps.find(this->currentMashStep);
	if (!this->controlRun || pos == this->executionSteps.end())
	{
		return false;
	}
	int mashStep = pos->second->mashStepIndex;
	auto last = pos;
	auto it = pos;
	while (it != this->executionSteps.end() && it->second->mashStepIndex == mashStep)
	{
		last = it;
		++it;
	}
	auto delta = chrono::duration_cast<chrono::seconds>(last->second->time - std::chrono::system_clock::now());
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
	this->resetPitTime = true;
	this->runningVersion++;
	ESP_LOGI(TAG, "Skipped mash step %d", mashStep);
	return true;
}

float BrewEngine::activeBoilTempC()
{
	if (this->extOwnsRun && this->extApplied.heat && std::isfinite(this->extApplied.boilTempC))
	{
		return this->extApplied.boilTempC;
	}
	return this->boilTemperatureC;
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
	}
	for (auto notification : schedule->notifications)
	{
		if (notification->timeFromStart < 0 || notification->timeFromStart > 2880)
		{
			return "notification time out of range (0-2880 min)";
		}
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
	if (this->buzzer_PIN > 0 && count > 0)
	{
		xTaskCreate(&this->buzzer, "buzzer_task", 2048, (void *)(uintptr_t)count, 10, NULL);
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
	if (!this->controlRun || !this->temperatureValid())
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
	if (this->extBlocked)
	{
		c.heat = false;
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

		// Ein laufender Web-Brauplan wird von der App übernommen; Wechsel Maische/Kochen braucht
		// einen Neustart, weil pidLoop Heizer und PID-Parameter beim Start festlegt.
		if (this->controlRun && (!this->extOwnsRun || this->boilRun != c.boil))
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
				this->tempLog.clear(); // neues Log nur bei echtem Neustart, nicht beim Wechsel Maische/Kochen
			}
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
			this->statusText = "Running";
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
		// nur abschalten, was die App selbst gestartet hat
		ESP_LOGI(TAG, "External control: heat off");
		this->stopUnlocked(false);
	}

	if (this->stir_PIN)
	{
		if (c.pump && !this->extStirOwned)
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

	this->extActive = c.session || c.heat || c.pump;
}

string BrewEngine::processCommand(const string &payLoad)
{
	ESP_LOGD(TAG, "payLoad %s", payLoad.c_str());

	json jCommand = json::parse(payLoad); // Fehler werden im apiPostHandler abgefangen
	if (!jCommand.is_object() || !jCommand.contains("command") || !jCommand["command"].is_string())
	{
		return R"({"data":null,"success":false,"message":"command missing"})";
	}
	string command = jCommand["command"];
	json data = jCommand.contains("data") ? jCommand["data"] : json();

	ESP_LOGD(TAG, "processCommand %s", command.c_str());
	ESP_LOGD(TAG, "data %s", data.dump(-1, ' ', false, json::error_handler_t::replace).c_str());

	// Lange blockierende Befehle (WLAN-Scan ~3 s, NVS, 1-Wire-Suche) laufen ohne stateMutex,
	// damit Regel- und Ausgabetasks nicht warten müssen. Sie fassen keinen Regelzustand an.
	static const char *const lockFreeCommands[] = {"ScanWifi", "GetWifiSettings", "SaveWifiSettings", "DetectTempSensors"};
	bool lockFree = std::any_of(std::begin(lockFreeCommands), std::end(lockFreeCommands), [&](const char *c)
								{ return command == c; });
	std::unique_lock<std::recursive_mutex> stateLock(this->stateMutex, std::defer_lock);
	if (!lockFree)
	{
		stateLock.lock();
	}
	uint32_t writeErrorsBefore = this->settingsManager->WriteErrors;

	json resultData = {};
	string message = "";
	bool success = true;

	// Betriebssicherheit: Während eines Laufs (Web, Taster oder App) keine Befehle, die das Gerät
	// neu starten oder Messung/Regelung umkonfigurieren. Ein Neustart mitten im Kochen schaltet die
	// Heizung ab und der Lauf ginge verloren; eine 1-Wire-Suche blockiert den Bus und kann einen
	// Sensorfehler auslösen. Erst stoppen, dann ausführen.
	static const char *const blockedWhileRunning[] = {"Reboot", "FactoryReset", "BootIntoRecovery", "DetectTempSensors", "SaveTempSettings", "SaveSystemSettings"};
	if (this->controlRun && std::any_of(std::begin(blockedWhileRunning), std::end(blockedWhileRunning), [&](const char *c)
										 { return command == c; }))
	{
		ESP_LOGW(TAG, "Command %s rejected: program running", command.c_str());
		json jBlocked;
		jBlocked["data"] = nullptr;
		jBlocked["success"] = false;
		jBlocked["message"] = "Not possible while a program is running. Stop the program first.";
		return jBlocked.dump();
	}

	if (command == "Data")
	{
		time_t lastLogDateTime = time(0);

		json jTempLog = json::array({});
		if (!this->tempLog.empty())
		{
			auto lastLog = this->tempLog.rbegin(); // früher rend() -> undefiniertes Verhalten
			lastLogDateTime = lastLog->first;

			// If we have a last date we only need to send the log increment
			if (!data["lastDate"].is_null() && data["lastDate"].is_number())
			{
				time_t lastClientDate = (time_t)data["lastDate"];
				ESP_LOGD(TAG, "lastClientDate %s", ctime(&lastClientDate));

				// most efficient seems to loop reverse and add until date is reached
				for (auto iter = this->tempLog.rbegin(); iter != this->tempLog.rend(); ++iter)
				{
					if (iter->first > lastClientDate)
					{
						json jTempLogItem;
						jTempLogItem["time"] = iter->first;
						jTempLogItem["temp"] = iter->second;
						jTempLog.push_back(jTempLogItem);
					}
					else
					{
						break;
					}
				}
			}
			else
			{
				for (auto iter = this->tempLog.rbegin(); iter != this->tempLog.rend(); ++iter)
				{
					json jTempLogItem;
					jTempLogItem["time"] = iter->first;
					jTempLogItem["temp"] = iter->second;
					jTempLog.push_back(jTempLogItem);
				}
			}
		}

		// currenttemps is an array of current temps, they are not necessarily all used for control
		json jCurrentTemps = json::array({});
		for (auto const &[key, val] : this->currentTemperatures)
		{
			json jCurrentTemp;
			jCurrentTemp["sensor"] = to_string(key);			   // js doesn't support unint64
			jCurrentTemp["temp"] = (double)((int)(val * 10)) / 10; // round float to 1 digit for display
			jCurrentTemps.push_back(jCurrentTemp);
		}

		resultData = {
			{"temp", (double)((int)(this->temperature * 10)) / 10}, // round float to 1 digit for display
			{"temps", jCurrentTemps},
			{"targetTemp", (double)((int)(this->targetTemperature * 10)) / 10}, // round float to 1 digit for display,
			{"manualOverrideTargetTemp", nullptr},
			{"output", this->pidOutput},
			{"manualOverrideOutput", nullptr},
			{"status", this->statusText},
			{"stirStatus", this->stirStatusText},
			{"lastLogDateTime", lastLogDateTime},
			{"tempLog", jTempLog},
			{"runningVersion", this->runningVersion},
			{"inOverTime", this->inOverTime},
			{"boostStatus", this->boostStatus.load()},
		};

		if (this->manualOverrideOutput.has_value())
		{
			resultData["manualOverrideOutput"] = this->manualOverrideOutput.value();
		}

		if (this->overrideTargetTemperature.has_value())
		{
			resultData["manualOverrideTargetTemp"] = this->overrideTargetTemperature.value();
		}

		resultData["sensorFault"] = (bool)this->sensorFault;
		resultData["fault"] = this->faultMessage.empty() ? json(nullptr) : json(this->faultMessage);
		resultData["paused"] = this->paused;
		resultData["serverTime"] = (int64_t)time(0); // UI rechnet Restzeiten mit der Uhr des ESP
		resultData["boilTemp"] = this->boilPointDisplay();
		resultData["running"] = (bool)this->controlRun;
		resultData["schedule"] = this->controlRun ? json(this->selectedMashScheduleName) : json(nullptr);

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
			int total = 0;
			for (auto &[key, step] : this->executionSteps)
			{
				total = std::max(total, step->mashStepIndex + 1);
			}
			resultData["currentStep"] = {
				{"index", mashStep},
				{"count", total},
				{"name", pos->second->name},
				{"hold", pos->second->hold},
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
			json jExecutionStep = val->to_json();
			jExecutionSteps.push_back(jExecutionStep);
		}
		jRunningSchedule["steps"] = jExecutionSteps;

		json jNotifications = json::array({});
		for (auto &notification : this->notifications)
		{
			json jNotification = notification->to_json();
			jNotifications.push_back(jNotification);
		}
		jRunningSchedule["notifications"] = jNotifications;

		resultData = jRunningSchedule;
	}
	else if (command == "SetTemp")
	{

		if (data["targetTemp"].is_null())
		{
			this->overrideTargetTemperature = std::nullopt;

			// when not in a program also direclty set targtetemp
			if (this->selectedMashScheduleName.empty() == true)
			{
				this->targetTemperature = 0;
			}
		}
		else if (data["targetTemp"].is_number() && (data["targetTemp"].get<double>() < 0 || data["targetTemp"].get<double>() > (this->temperatureScale == Fahrenheit ? 230 : 110)))
		{
			message = "Target temperature out of range";
			success = false;
		}
		else if (data["targetTemp"].is_number())
		{

			this->overrideTargetTemperature = (float)data["targetTemp"];

			// when not in a program also direclty set targtetemp
			if (this->selectedMashScheduleName.empty() == true)
			{
				this->targetTemperature = this->overrideTargetTemperature.value();
			}
		}
		else
		{
			this->overrideTargetTemperature = std::nullopt;

			message = "Incorrect data, integer or float expected!";
			success = false;
		}
	}
	else if (command == "SetOverrideOutput")
	{

		if (data["output"].is_null() == false && data["output"].is_number())
		{
			this->manualOverrideOutput = (int8_t)std::clamp(data["output"].get<int>(), 0, 100);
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
			message = "A program is already running, stop it first";
			success = false;
		}
		else
		{
			if (data["selectedMashSchedule"].is_string())
			{
				this->selectedMashScheduleName = data["selectedMashSchedule"].get<string>();
			}
			else
			{
				this->selectedMashScheduleName.clear();
			}
			string error;
			if (!this->start(&error))
			{
				message = error;
				success = false;
			}
		}
	}
	else if (command == "Pause" || command == "Resume")
	{
		if (!this->controlRun || this->executionSteps.empty())
		{
			message = "No schedule is running";
			success = false;
		}
		else
		{
			this->paused = command == "Pause";
			this->runningVersion++;
		}
	}
	else if (command == "ExtendStep")
	{
		int minutes = data.is_object() && data["minutes"].is_number() ? data["minutes"].get<int>() : 5;
		if (!this->controlRun || this->executionSteps.empty() || minutes < 1 || minutes > 240)
		{
			message = "No schedule is running or invalid minutes (1-240)";
			success = false;
		}
		else
		{
			// verlängert die laufende Rast: alle noch ausstehenden Zeiten wandern nach hinten
			auto delta = std::chrono::minutes(minutes);
			auto now = std::chrono::system_clock::now();
			for (auto &[key, step] : this->executionSteps)
			{
				if (key >= this->currentMashStep)
				{
					step->time += delta;
				}
			}
			for (auto &notification : this->notifications)
			{
				if (!notification->done && notification->timePoint > now)
				{
					notification->timePoint += delta;
				}
			}
			this->runningVersion++;
		}
	}
	else if (command == "SkipStep")
	{
		if (!this->skipStep())
		{
			message = "No schedule is running";
			success = false;
		}
	}
	else if (command == "StartStir")
	{
		this->startStir(data);
	}
	else if (command == "Stop")
	{
		this->stop();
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
			json jSchedule = val->to_json();
			jSchedules.push_back(jSchedule);
		}

		resultData = jSchedules;
	}
	else if (command == "SaveMashSchedule")
	{
		this->setMashSchedule(data, true);

		this->saveMashSchedules();
	}
	else if (command == "SetMashSchedule") // used by import function to set but not save
	{
		this->setMashSchedule(data, false);
	}
	else if (command == "DeleteMashSchedule")
	{
		string deleteName = (string)data["name"];

		auto pos = this->mashSchedules.find(deleteName);

		if (pos == this->mashSchedules.end())
		{
			message = "Schedule with name: " + deleteName + " not found";
			success = false;
		}
		else if (this->controlRun && this->selectedMashScheduleName == deleteName)
		{
			message = "You cannot delete the running schedule!";
			success = false;
		}
		else
		{
			delete pos->second; // früher Speicherleck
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
			{"boilTemperature", this->boilTemperatureC},
			{"boilPower", this->boilPowerPercent},
		};
	}
	else if (command == "SavePIDSettings")
	{
		// erst alles prüfen, dann übernehmen (früher: Teilübernahme/Überlauf bei falschen Werten)
		auto inRange = [&](const char *key, double lo, double hi)
		{ return data.contains(key) && data[key].is_number() && data[key].get<double>() >= lo && data[key].get<double>() <= hi; };

		if (!inRange("kP", 0, 1000) || !inRange("kI", 0, 1000) || !inRange("kD", 0, 1000) ||
			!inRange("boilkP", 0, 1000) || !inRange("boilkI", 0, 1000) || !inRange("boilkD", 0, 1000) ||
			!inRange("pidLoopTime", 5, 600) || !inRange("stepInterval", 10, 3600) || !inRange("boostModeUntil", 0, 100))
		{
			message = "Invalid PID settings (kP/kI/kD 0-1000, pidLoopTime 5-600, stepInterval 10-3600, boostModeUntil 0-100)";
			success = false;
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
			// Kochparameter optional (ältere Weboberflächen senden sie nicht)
			if (inRange("boilTemperature", 80, 105))
			{
				this->boilTemperatureC = (float)data["boilTemperature"].get<double>();
			}
			if (inRange("boilPower", 10, 100))
			{
				this->boilPowerPercent = (uint8_t)data["boilPower"].get<double>();
			}
			this->savePIDSettings();
		}
	}
	else if (command == "GetTempSettings")
	{
		// Convert sensors to json
		json jSensors = json::array({});

		for (auto const &[key, val] : this->sensors)
		{
			json jSensor = val->to_json();
			jSensors.push_back(jSensor);
		}

		resultData = jSensors;
	}
	else if (command == "SaveTempSettings")
	{
		this->saveTempSensorSettings(data);
	}
	else if (command == "DetectTempSensors")
	{
		this->detectOnewireTemperatureSensors();
	}
	else if (command == "GetHeaterSettings")
	{
		// Convert heaters to json
		json jHeaters = json::array({});

		for (auto const &heater : this->heaters)
		{
			json jHeater = heater->to_json();
			jHeaters.push_back(jHeater);
		}

		resultData = jHeaters;
	}
	else if (command == "SaveHeaterSettings")
	{
		if (this->controlRun)
		{
			message = "You cannot save heater settings while running!";
			success = false;
		}
		else
		{
			try
			{
				this->saveHeaterSettings(data);
			}
			catch (const std::exception &e)
			{
				message = e.what();
				success = false;
			}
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
		};
	}
	else if (command == "GetSystemSettings")
	{
		resultData = {
			{"onewirePin", this->oneWire_PIN},
			{"displaySclPin", this->displayScl_PIN},
			{"displaySdaPin", this->displaySda_PIN},
			{"displayAddress", this->displayAddress},
			// gespeicherte Werte anzeigen (gelten nach dem Neustart), nicht die gerade aktiven
			{"stirPin", this->settingsManager->Read("stirPin", (uint16_t)this->stir_PIN)},
			{"stirButtonPin", this->stirButton_PIN},
			{"scheduleButtonPin", this->scheduleButton_PIN},
			{"nextScheduleButtonPin", this->nextScheduleButton_PIN},
			{"buzzerPin", this->settingsManager->Read("buzzerPin", (uint16_t)this->buzzer_PIN)},
			{"buzzerTime", this->buzzerTime},
			{"invertOutputs", this->settingsManager->Read("invertOutputs", (bool)this->invertOutputs)},
			{"mqttUri", this->mqttUri},
			{"temperatureScale", this->temperatureScale},
			{"recoveryAvailable", esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL) != NULL},
		};
	}
	else if (command == "SaveSystemSettings")
	{
		this->saveSystemSettingsJson(data);
		message = "Please restart device for changes to have effect!";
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
			success = false;
		}
		else
		{
			xTaskCreate(&this->reboot, "reboot_task", 3072, this, 5, NULL);
		}
	}

	if (this->settingsManager->WriteErrors != writeErrorsBefore)
	{
		// früher meldete die Oberfläche "gespeichert", obwohl NVS voll/defekt war
		success = false;
		message = "Settings could not be saved to flash (NVS)";
	}

	json jResultPayload;
	jResultPayload["data"] = resultData;
	jResultPayload["success"] = success;

	if (message != "")
	{
		jResultPayload["message"] = message;
	}

	string resultPayload = jResultPayload.dump(-1, ' ', false, json::error_handler_t::replace);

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
	config.recv_wait_timeout = 5;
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
	if (this->mqttEnabled)
	{
		string iso_datetime = this->to_iso_8601(std::chrono::system_clock::now());
		json jPayload;
		jPayload["time"] = iso_datetime;
		jPayload["level"] = "Debug";
		jPayload["message"] = message;
		string payload = jPayload.dump(-1, ' ', false, json::error_handler_t::replace);

		esp_mqtt_client_enqueue(this->mqttClient, this->mqttTopicLog.c_str(), payload.c_str(), 0, 1, 1, true);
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

	while (remaining > 0)
	{
		int ret = httpd_req_recv(req, buf, std::min(remaining, sizeof(buf)));
		if (ret <= 0)
		{
			// früher uint32_t -> Fehlercodes nie erkannt, Endlosschleife bei Timeout
			if (ret == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5)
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
		commandResult = mainInstance->processCommand(stringBuffer); // sperrt selbst
	}
	catch (const std::exception &e)
	{
		// früher: jede Exception (kaputtes JSON, falscher Typ) -> abort() -> Neustart mitten im Brauen
		ESP_LOGW(TAG, "Command failed: %s", e.what());
		json jError;
		jError["data"] = nullptr;
		jError["success"] = false;
		jError["message"] = string("Invalid request: ") + e.what();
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
		httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");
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
