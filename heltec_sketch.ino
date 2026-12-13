#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#define Vision_Master_E290
#include <heltec-eink-modules.h>
#include <time.h>
#include <esp_wifi.h>
#include <Fonts/FreeSans9pt7b.h>
#include <Fonts/FreeSansBold9pt7b.h>

// ================= USER CONFIGURATION =================
const char* WIFI_SSID     = "Connectforakiss";
const char* WIFI_PASSWORD = "12341234";

// Laimer Platz Station ID & Coordinates (forecast_days=2 guarantees 24 full upcoming hours)
// const char* MVG_URL = "https://www.mvg.de/api/bgw-pt/v3/departures?globalId=de:09162:1140&limit=30&transportTypes=UBAHN";
// const char* MVG_URL = "https://www.mvg.de/api/bgw-pt/v3/departures?globalId=de:09162:1140&limit=10&transportTypes=UBAHN";
// const char* MVG_URL = "https://www.mvg.de/api/bgw-pt/v3/departures?globalId=de:09162:280&limit=10&transportTypes=UBAHN";
const char* MVG_URL = "https://www.mvg.de/api/bgw-pt/v3/departures?globalId=de:09162:280&limit=100&transportTypes=UBAHN&label=U5";
const char* WEATHER_URL = "https://api.open-meteo.com/v1/forecast?latitude=48.1372&longitude=11.5761&hourly=temperature_2m,weather_code&timezone=Europe%2FBerlin&forecast_days=2"; //munich
// const char* WEATHER_URL = "https://api.open-meteo.com/v1/forecast?latitude=36.8848&longitude=30.7040&hourly=temperature_2m,weather_code&timezone=Europe%2FBerlin&forecast_days=2"; //antalya

// ======================================================

EInkDisplay_VisionMasterE290 display;

enum WeatherType { W_SUNNY, W_CLOUDY, W_RAINY, W_SNOWY };

struct HourlyWeather {
  int hour;
  int temp;
  WeatherType type;
  bool isToday;
};

int u5Minutes[3] = {-1, -1, -1};
HourlyWeather forecast[24]; // Full 24 upcoming hours

// ================= 10x10 MONOCHROME WEATHER BITMAPS =================
const unsigned char ICON_SUNNY[] PROGMEM = {
  0x21, 0x00, 0x12, 0x00, 0x0c, 0x00, 0x9e, 0x40, 0x3f, 0x00,
  0x3f, 0x00, 0x9e, 0x40, 0x0c, 0x00, 0x12, 0x00, 0x21, 0x00
};

const unsigned char ICON_CLOUDY[] PROGMEM = {
  0x00, 0x00, 0x00, 0x00, 0x1c, 0x00, 0x3e, 0x00, 0x7f, 0x80,
  0xff, 0xc0, 0xff, 0xc0, 0x7f, 0x80, 0x00, 0x00, 0x00, 0x00
};

const unsigned char ICON_RAINY[] PROGMEM = {
  0x1c, 0x00, 0x3e, 0x00, 0x7f, 0x80, 0xff, 0xc0, 0xff, 0xc0,
  0x00, 0x00, 0x49, 0x00, 0x92, 0x00, 0x49, 0x00, 0x00, 0x00
};

const unsigned char ICON_SNOWY[] PROGMEM = {
  0x21, 0x00, 0x12, 0x00, 0x8c, 0x40, 0x7f, 0x80, 0x1e, 0x00,
  0x7f, 0x80, 0x8c, 0x40, 0x12, 0x00, 0x21, 0x00, 0x00, 0x00
};
// ====================================================================

void setup() {
  Serial.begin(115200);
  
  // Enable Vext power pin for the E290 screen
  pinMode(18, OUTPUT);
  digitalWrite(18, HIGH);
  delay(100);

  display.landscape();
  connectWiFi();

  // Sync NTP time and block until valid time is received so tm_hour is accurate on boot
  configTzTime("CET-1CEST,M3.5.0,M10.5.0/3", "pool.ntp.org");
  struct tm timeinfo;
  int ntpAttempts = 0;
  while (!getLocalTime(&timeinfo, 5000) && ntpAttempts < 5) {
    delay(500);
    ntpAttempts++;
  }
}

void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    connectWiFi();
  }

  fetchMVG();
  fetchWeather();
  drawUI();

  // Wait 30 seconds before next refresh
  delay(3000);
}

void connectWiFi() {
  WiFi.disconnect(true, true);
  delay(200);
  WiFi.mode(WIFI_STA);

  // Print exact 802.11 disconnect reason if rejected
  WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
    Serial.printf("\n[WiFi Disconnected] Reason: %d\n", info.wifi_sta_disconnected.reason);
  }, WiFiEvent_t::ARDUINO_EVENT_WIFI_STA_DISCONNECTED);

  wifi_country_t country = {
    .cc = "DE",
    .schan = 1,
    .nchan = 13,
    .policy = WIFI_COUNTRY_POLICY_MANUAL
  };
  esp_wifi_set_country(&country);
  WiFi.setMinSecurity(WIFI_AUTH_WPA2_PSK);
  WiFi.setTxPower(WIFI_POWER_15dBm);

  // Find the strongest BSSID for WIFI_SSID (avoids locking onto the -87 dBm node)
  int n = WiFi.scanNetworks();
  int bestIdx = -1;
  int bestRSSI = -999;
  for (int i = 0; i < n; ++i) {
    if (WiFi.SSID(i) == WIFI_SSID && WiFi.RSSI(i) > bestRSSI) {
      bestRSSI = WiFi.RSSI(i);
      bestIdx = i;
    }
  }

  Serial.print("Connecting to: ");
  Serial.println(WIFI_SSID);

  if (bestIdx >= 0) {
    Serial.printf("Locking onto strongest AP: %s (Ch %d, %d dBm)\n",
                  WiFi.BSSIDstr(bestIdx).c_str(),
                  WiFi.channel(bestIdx),
                  bestRSSI);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD, WiFi.channel(bestIdx), WiFi.BSSID(bestIdx));
  } else {
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
  WiFi.scanDelete();

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 25) {
    delay(500);
    Serial.print(".");
    attempts++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("\nConnected! IP: %s\n", WiFi.localIP().toString().c_str());
  }
}

void fetchMVG() {
  for (int i = 0; i < 3; i++) u5Minutes[i] = -1;

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(10000);

  if (http.begin(client, MVG_URL)) {
    http.addHeader("User-Agent", "Mozilla/5.0 (ESP32)");
    http.addHeader("Accept", "application/json");
    int httpCode = http.GET();

    if (httpCode == 200) {
      String payload = http.getString();
      JsonDocument doc;
      DeserializationError error = deserializeJson(doc, payload);

      if (!error) {
        int found = 0;
        time_t now;
        time(&now);
        uint64_t nowMs = (uint64_t)now * 1000ULL;

        for (JsonObject dep : doc.as<JsonArray>()) {
          const char* label = dep["label"];
          const char* dest  = dep["destination"];
          bool cancelled    = dep["cancelled"] | false;

          // Skip cancelled trains
          if (cancelled) continue;

          if (label && dest && strcmp(label, "U5") == 0 && strstr(dest, "Neuperlach") != nullptr) {
            uint64_t depTime = dep["realtimeDepartureTime"] | dep["plannedDepartureTime"];
            int mins = (depTime > nowMs) ? (int)((depTime - nowMs) / 60000) : 0;

            u5Minutes[found] = mins;
            found++;
            if (found >= 3) break;
          }
        }
      }
    }
    http.end();
  }
}

WeatherType decodeWeatherType(int code) {
  if (code == 0) return W_SUNNY;
  if ((code >= 71 && code <= 77) || (code >= 85 && code <= 86)) return W_SNOWY;
  if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82) || code >= 95) return W_RAINY;
  return W_CLOUDY;
}

void fetchWeather() {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;

  if (http.begin(client, WEATHER_URL)) {
    int httpCode = http.GET();
    if (httpCode == 200) {
      String payload = http.getString();
      JsonDocument doc;
      DeserializationError error = deserializeJson(doc, payload);

      if (!error) {
        struct tm timeinfo;
        int currentHour = getLocalTime(&timeinfo) ? timeinfo.tm_hour : 0;

        JsonArray times = doc["hourly"]["time"];
        JsonArray temps = doc["hourly"]["temperature_2m"];
        JsonArray codes = doc["hourly"]["weather_code"];
        int totalEntries = (int)times.size();

        for (int i = 0; i < 24; i++) {
          int targetIdx = currentHour + i;
          if (targetIdx < totalEntries) {
            String fullTime = times[targetIdx].as<String>();
            forecast[i].hour = fullTime.substring(11, 13).toInt();
            forecast[i].temp = round(temps[targetIdx].as<float>());
            forecast[i].type = decodeWeatherType(codes[targetIdx].as<int>());
            // Hours 0..23 in Open-Meteo response belong to today; 24..47 belong to tomorrow
            forecast[i].isToday = (targetIdx < 24);
          }
        }
      }
    }
    http.end();
  }
}

const unsigned char* getWeatherBitmap(WeatherType t) {
  switch (t) {
    case W_SUNNY:  return ICON_SUNNY;
    case W_RAINY:  return ICON_RAINY;
    case W_SNOWY:  return ICON_SNOWY;
    default:       return ICON_CLOUDY;
  }
}
void drawMetroPanel() {
  // ================= LEFT HALF: MVG U5 (X: 0 to 124) =================
  display.setTextSize(1);
  display.setCursor(2, 5);
  display.print("LAIMER PLATZ");

  // \x81 prints 'ü' in CP437 font encoding (split string prevents \x81d hex parsing)
  display.setCursor(2, 17);
  display.print("U5 Neuperlach S\x81" "d");
  display.drawLine(2, 27, 122, 27, BLACK);

  // 1st train (Large font)
  display.setTextSize(5);
  display.setCursor(2, 36);
  if (u5Minutes[0] >= 0) {
    display.print(u5Minutes[0]);
    display.setTextSize(2);
    display.print(" min");
  } else {
    display.setTextSize(2);
    display.print("No data");
  }

  // 2nd and 3rd trains
  display.setTextSize(2);
  display.setCursor(2, 80);
  display.print(u5Minutes[1] >= 0 ? String(u5Minutes[1]) + " min" : "--");

  display.setCursor(2, 104);
  display.print(u5Minutes[2] >= 0 ? String(u5Minutes[2]) + " min" : "--");
}

void drawWeatherGrid() {
  // ================= RIGHT HALF: 24H FORECAST GRID (X: 130 to 296) =================
  // 4 columns (41px wide each) x 6 rows (20px tall each) = 24 hours
  for (int i = 0; i < 24; i++) {
    int col = i % 4;
    int row = i / 4;

    int cellX = 130 + (col * 41);
    int cellY = 4 + (row * 20);

    // Grid divider lines
    if (row > 0) {
      display.drawLine(129, cellY - 2, 294, cellY - 2, BLACK);
    }
    if (col > 0) {
      display.drawLine(cellX - 2, 3, cellX - 2, 125, BLACK);
    }

    // Ensure default bitmap font is active for the small hour indicator
    display.setFont(NULL);
    display.setTextSize(1);

    if (i == 0) {
      // First cell only: show current hour in top-left, icon below it
      display.setCursor(cellX, cellY);
      if (forecast[i].hour < 10) display.print("0");
      display.print(forecast[i].hour);

      display.drawBitmap(cellX + 1, cellY + 8, getWeatherBitmap(forecast[i].type), 10, 10, BLACK);
    } else {
      // Remaining 23 cells: vertically center the weather icon on the left
      display.drawBitmap(cellX + 1, cellY + 4, getWeatherBitmap(forecast[i].type), 10, 10, BLACK);
    }

    // Medium 9pt Celsius temperature (~7x12px, right between size 1 and size 2)
    int tempVal = forecast[i].temp;
    bool isNeg = (tempVal < 0);
    int absTemp = abs(tempVal);

    int numX = cellX + 14;
    int baseY = cellY + 14; // Baseline Y for 9pt FreeFont

    if (isNeg) {
      // Narrow 5x2px minus bar aligned to the vertical center of 9pt digits
      display.fillRect(cellX + 13, cellY + 8, 5, 2, BLACK);
      numX = cellX + 19;
    }

    // Native bold font for today, regular 9pt font for tomorrow
    display.setFont(forecast[i].isToday ? &FreeSansBold9pt7b : &FreeSans9pt7b);
    display.setCursor(numX, baseY);
    display.print(absTemp);

    // Small 3x3px degree circle near the top-right of the last digit
    int degX = display.getCursorX() + 1;
    display.drawRect(degX, cellY + 3, 3, 3, BLACK);
  }

  // Reset to default font before leaving function so drawMetroPanel() isn't affected
  display.setFont(NULL);
}

void drawUI() {
  static int refreshCount = 0;
  // Trigger a clean hardware full refresh every 20 cycles
  if (refreshCount % 20 == 0) {
    display.fastmodeOff();
  } else {
    display.fastmodeOn();
  }
  refreshCount++;

  DRAW(display) {
    display.cp437(true);
    display.setTextColor(BLACK);

    drawMetroPanel();

    // Vertical divider between Metro and Weather sections
    display.drawLine(126, 2, 126, 126, BLACK);

    drawWeatherGrid();
  }
}