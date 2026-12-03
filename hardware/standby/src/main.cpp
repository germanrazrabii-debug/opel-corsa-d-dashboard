#include <WiFi.h>
#include <WebServer.h>

const char* WIFI_SSID = "MAD_DOG";
const char* WIFI_PASSWORD = "CHANGE_THIS_LOCAL_VALUE";

const IPAddress WIFI_IP(192, 168, 1, 111);
const IPAddress WIFI_GATEWAY(192, 168, 1, 1);
const IPAddress WIFI_SUBNET(255, 255, 255, 0);

constexpr uint8_t RELAY_PIN = 25;
constexpr uint8_t POWER_SENSE_PIN = 27;
constexpr uint32_t POWER_SENSE_DEBOUNCE_MS = 50;
constexpr uint32_t WIFI_RECONNECT_INTERVAL_MS = 5000;
constexpr uint32_t BLINK_INTERVAL_MS = 300;

#ifndef LED_BUILTIN
#define LED_BUILTIN 2
#endif

WebServer webServer(80);

bool relayState = false;
bool powerSenseState = false;
bool lastPowerSenseRaw = false;
bool ledState = false;

uint32_t lastPowerSenseChangeMs = 0;
uint32_t lastReconnectMs = 0;
uint32_t lastBlinkMs = 0;

const char INDEX_HTML[] PROGMEM = R"HTML(
<!doctype html>
<html lang="ru">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width,initial-scale=1">
  <title>DEGURKA</title>
  <style>
    *{box-sizing:border-box}body{margin:0;min-height:100vh;display:grid;place-items:center;background:#111;color:#eee;font:18px Arial,sans-serif}.card{width:min(92vw,360px);padding:28px;border-radius:18px;background:#1d1d1d;text-align:center;box-shadow:0 8px 30px #0008}h1{margin:0 0 22px;font-size:26px}.state{margin:0 0 18px;font-size:22px;font-weight:700}.on{color:#55dd77}.off{color:#ff6868}button{width:100%;padding:16px;border:0;border-radius:12px;color:#fff;font-size:20px;font-weight:700;cursor:pointer;background:#2878d0}button:disabled{opacity:.55}.info{margin-top:18px;color:#aaa;font-size:14px}
  </style>
</head>
<body>
  <main class="card">
    <h1>DEGURKA</h1>
    <div id="state" class="state">Загрузка...</div>
    <button id="toggle" onclick="toggleRelay()" disabled>...</button>
    <div id="sense" class="info"></div>
  </main>
  <script>
    let relayOn=false;
    async function refresh(){
      try{
        const r=await fetch('/api/state',{cache:'no-store'});
        const s=await r.json();
        relayOn=s.relay;
        const state=document.getElementById('state');
        state.textContent=relayOn?'Реле включено':'Реле выключено';
        state.className='state '+(relayOn?'on':'off');
        document.getElementById('toggle').textContent=relayOn?'Выключить':'Включить';
        document.getElementById('toggle').disabled=false;
        document.getElementById('sense').textContent='Контроль GPIO27: '+(s.powerSense?'есть сигнал':'нет сигнала');
      }catch(e){document.getElementById('state').textContent='Нет связи';}
    }
    async function toggleRelay(){
      const b=document.getElementById('toggle');b.disabled=true;
      try{await fetch('/api/relay/toggle',{method:'POST'});}finally{await refresh();}
    }
    refresh();setInterval(refresh,2000);
  </script>
</body>
</html>
)HTML";

void setRelay(bool enabled, const char* source)
{
    relayState = enabled;
    digitalWrite(RELAY_PIN, enabled ? HIGH : LOW);

    Serial.printf("Relay: %s (source: %s)\n",
                  enabled ? "ON" : "OFF",
                  source);
}

void toggleRelay(const char* source)
{
    setRelay(!relayState, source);
}

void connectWiFi()
{
    WiFi.mode(WIFI_STA);

    if (!WiFi.config(WIFI_IP, WIFI_GATEWAY, WIFI_SUBNET))
    {
        Serial.println("Wi-Fi static IP configuration failed");
    }

    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
}

void sendRelayState()
{
    const String json = String("{\"relay\":") + (relayState ? "true" : "false") +
                        ",\"powerSense\":" + (powerSenseState ? "true" : "false") +
                        ",\"ip\":\"" + WiFi.localIP().toString() + "\"}";

    webServer.sendHeader("Cache-Control", "no-store");
    webServer.send(200, "application/json; charset=utf-8", json);
}

void configureWebServer()
{
    webServer.on("/", HTTP_GET, []()
    {
        webServer.send_P(200, "text/html; charset=utf-8", INDEX_HTML);
    });

    webServer.on("/api/state", HTTP_GET, sendRelayState);

    webServer.on("/api/relay/on", HTTP_POST, []()
    {
        setRelay(true, "web");
        sendRelayState();
    });

    webServer.on("/api/relay/off", HTTP_POST, []()
    {
        setRelay(false, "web");
        sendRelayState();
    });

    webServer.on("/api/relay/toggle", HTTP_POST, []()
    {
        toggleRelay("web");
        sendRelayState();
    });

    webServer.onNotFound([]()
    {
        webServer.send(404, "text/plain; charset=utf-8", "Not found");
    });

    webServer.begin();
    Serial.println("Web server started on port 80");
}

void updatePowerSense()
{
    const bool rawState = digitalRead(POWER_SENSE_PIN) == HIGH;
    const uint32_t now = millis();

    if (rawState != lastPowerSenseRaw)
    {
        lastPowerSenseRaw = rawState;
        lastPowerSenseChangeMs = now;
    }

    if (rawState != powerSenseState &&
        now - lastPowerSenseChangeMs >= POWER_SENSE_DEBOUNCE_MS)
    {
        powerSenseState = rawState;
        setRelay(powerSenseState, "GPIO27");
    }
}

void updateWiFiStatusLed()
{
    const uint32_t now = millis();

    if (WiFi.status() == WL_CONNECTED)
    {
        digitalWrite(LED_BUILTIN, HIGH);
        ledState = true;
        return;
    }

    if (now - lastBlinkMs >= BLINK_INTERVAL_MS)
    {
        lastBlinkMs = now;
        ledState = !ledState;
        digitalWrite(LED_BUILTIN, ledState ? HIGH : LOW);
    }

    if (now - lastReconnectMs >= WIFI_RECONNECT_INTERVAL_MS)
    {
        lastReconnectMs = now;
        Serial.println("Wi-Fi reconnecting...");
        WiFi.reconnect();
    }
}

void setup()
{
    Serial.begin(115200);

    pinMode(RELAY_PIN, OUTPUT);
    digitalWrite(RELAY_PIN, LOW);

    // GPIO27 is safe only for a 0..3.3 V logic signal. Never connect car 12 V
    // directly: use an automotive-rated divider/protection or an optocoupler.
    pinMode(POWER_SENSE_PIN, INPUT_PULLDOWN);
    powerSenseState = digitalRead(POWER_SENSE_PIN) == HIGH;
    lastPowerSenseRaw = powerSenseState;
    setRelay(powerSenseState, "startup GPIO27");

    pinMode(LED_BUILTIN, OUTPUT);
    digitalWrite(LED_BUILTIN, LOW);

    WiFi.setAutoReconnect(true);
    WiFi.persistent(false);
    connectWiFi();
    configureWebServer();

    Serial.printf("DEGURKA started. Web UI: http://%s/\n",
                  WIFI_IP.toString().c_str());
}

void loop()
{
    updatePowerSense();
    updateWiFiStatusLed();
    webServer.handleClient();
}
