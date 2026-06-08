/*
 * ESP8266 Air Quality Monitor
 * Board:   NodeMCU 1.0 / Generic ESP8266
 * Sensors: DHT22 + MQ135
 * Display: I2C LCD 16x2
 *
 * Libraries needed:
 *   - DHT sensor library       (Adafruit)
 *   - Adafruit Unified Sensor  (Adafruit)
 *   - LiquidCrystal_I2C        (Frank de Brabander)
 *
 * Wiring:
 *   DHT22 DATA -> GPIO2  (D4) + 10k pull-up to 3.3V
 *   MQ135 AOUT -> A0
 *   LCD SDA    -> GPIO4  (D2)
 *   LCD SCL    -> GPIO5  (D1)
 */

#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <DHT.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>

// ── Pin Definitions (raw GPIO numbers, safe for all ESP8266 boards) ──────────
#define DHTPIN    2
#define SDA_PIN   4
#define SCL_PIN   5
#define MQ135_PIN A0
#define DHTTYPE   DHT22

// ── WiFi ─────────────────────────────────────────────────────────────────────
const char* ssid     = "OPPO";
const char* password = "12345678@";

// ── Objects ───────────────────────────────────────────────────────────────────
DHT                dht(DHTPIN, DHTTYPE);
LiquidCrystal_I2C  lcd(0x27, 16, 2);   // change 0x27 -> 0x3F if blank
ESP8266WebServer   server(80);

// ── History Buffer ────────────────────────────────────────────────────────────
#define MAX_HISTORY 60
float         tempHistory[MAX_HISTORY];
float         humHistory[MAX_HISTORY];
int           aqiHistory[MAX_HISTORY];
unsigned long timeHistory[MAX_HISTORY];
int  historyIndex = 0;
int  historyCount = 0;

// ── Live Values ───────────────────────────────────────────────────────────────
float currentTemp = NAN;
float currentHum  = NAN;
int   currentAQI  = 0;
int   currentRaw  = 0;
bool  dhtError    = false;
bool  mq135Ready  = false;

// ── Timing ────────────────────────────────────────────────────────────────────
unsigned long lastSensorRead = 0;
unsigned long lastLCDUpdate  = 0;
unsigned long lcdPage        = 0;
unsigned long startTime      = 0;

const unsigned long SENSOR_INTERVAL = 3000;
const unsigned long LCD_INTERVAL    = 4000;
const unsigned long MQ135_WARMUP_MS = 30000;

// ── Custom LCD Characters ─────────────────────────────────────────────────────
byte degreeChar[8] = {0b00110,0b01001,0b01001,0b00110,0b00000,0b00000,0b00000,0b00000};
byte wifiChar[8]   = {0b00000,0b01110,0b10001,0b00100,0b01010,0b00000,0b00100,0b00000};

// ─────────────────────────────────────────────────────────────────────────────
// HELPER FUNCTIONS
// ─────────────────────────────────────────────────────────────────────────────

int rawToAQI(int raw) {
  if (raw < 100) return map(raw,   0, 100,   0,  50);
  if (raw < 200) return map(raw, 100, 200,  50, 100);
  if (raw < 400) return map(raw, 200, 400, 100, 150);
  if (raw < 600) return map(raw, 400, 600, 150, 200);
  return           map(raw, 600, 1023, 200, 300);
}

String aqiCategory(int aqi) {
  if (aqi <= 50)  return "Good";
  if (aqi <= 100) return "Moderate";
  if (aqi <= 150) return "Sensitive";
  if (aqi <= 200) return "Unhealthy";
  return "Very Unhealthy";
}

String aqiCategoryShort(int aqi) {
  if (aqi <= 50)  return "GOOD";
  if (aqi <= 100) return "MODERATE";
  if (aqi <= 150) return "SENSITIVE";
  if (aqi <= 200) return "UNHEALTHY";
  return "V.UNHEALTHY";
}

// ─────────────────────────────────────────────────────────────────────────────
// WEB HANDLERS  (defined BEFORE setup so they are in scope)
// ─────────────────────────────────────────────────────────────────────────────

void handleData() {
  String json = "{";
  json += "\"temp\":"      + (isnan(currentTemp) ? String("null") : String(currentTemp, 1)) + ",";
  json += "\"hum\":"       + (isnan(currentHum)  ? String("null") : String(currentHum,  1)) + ",";
  json += "\"aqi\":"       + String(currentAQI)  + ",";
  json += "\"raw\":"       + String(currentRaw)  + ",";
  json += "\"dht_error\":" + String(dhtError   ? "true" : "false") + ",";
  json += "\"mq_ready\":"  + String(mq135Ready ? "true" : "false") + ",";
  json += "\"uptime\":"    + String(millis() / 1000);
  json += "}";
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", json);
}

void handleHistory() {
  int start = (historyCount < MAX_HISTORY) ? 0 : historyIndex;

  String json = "{\"temp\":[";
  for (int i = 0; i < historyCount; i++) {
    int idx = (start + i) % MAX_HISTORY;
    if (i) json += ",";
    json += isnan(tempHistory[idx]) ? "null" : String(tempHistory[idx], 1);
  }
  json += "],\"hum\":[";
  for (int i = 0; i < historyCount; i++) {
    int idx = (start + i) % MAX_HISTORY;
    if (i) json += ",";
    json += isnan(humHistory[idx]) ? "null" : String(humHistory[idx], 1);
  }
  json += "],\"aqi\":[";
  for (int i = 0; i < historyCount; i++) {
    int idx = (start + i) % MAX_HISTORY;
    if (i) json += ",";
    json += String(aqiHistory[idx]);
  }
  json += "],\"time\":[";
  for (int i = 0; i < historyCount; i++) {
    int idx = (start + i) % MAX_HISTORY;
    if (i) json += ",";
    json += String(timeHistory[idx]);
  }
  json += "]}";
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", json);
}

void handleRoot() {
  String html = F(R"rawhtml(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>Air Quality Monitor</title>
<script src="https://cdn.jsdelivr.net/npm/chart.js@4.4.0/dist/chart.umd.min.js"></script>
<style>
  :root{--bg:#0a0f1e;--card:#111827;--border:#1f2d47;--accent:#00d4ff;
    --good:#22c55e;--mod:#eab308;--bad:#ef4444;--text:#e2e8f0;--muted:#64748b}
  *{margin:0;padding:0;box-sizing:border-box}
  body{background:var(--bg);color:var(--text);
       font-family:'Segoe UI',system-ui,sans-serif;padding:20px}
  h1{text-align:center;font-size:1.5rem;letter-spacing:2px;
     color:var(--accent);margin-bottom:4px;text-transform:uppercase}
  .sub{text-align:center;color:var(--muted);font-size:.75rem;margin-bottom:20px}
  .grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));
        gap:14px;max-width:860px;margin:0 auto 20px}
  .card{background:var(--card);border:1px solid var(--border);
        border-radius:12px;padding:18px 14px;text-align:center}
  .lbl{font-size:.65rem;text-transform:uppercase;letter-spacing:1.5px;
       color:var(--muted);margin-bottom:8px}
  .val{font-size:2rem;font-weight:700;line-height:1}
  .unit{font-size:.8rem;color:var(--muted);margin-top:4px}
  .badge{font-size:.7rem;margin-top:8px;padding:3px 10px;
         border-radius:20px;display:inline-block;font-weight:600}
  .errbadge{font-size:.65rem;color:#f97316;margin-top:6px}
  .cc{background:var(--card);border:1px solid var(--border);
      border-radius:12px;padding:18px;max-width:860px;margin:0 auto 16px}
  .cc h3{font-size:.7rem;text-transform:uppercase;letter-spacing:1.5px;
         color:var(--muted);margin-bottom:12px}
  .sbar{text-align:center;font-size:.72rem;color:var(--muted);margin-top:8px}
  #lu{color:var(--accent)}
  .gb{background:rgba(34,197,94,.15);color:var(--good)}
  .mb{background:rgba(234,179,8,.15);color:var(--mod)}
  .sb{background:rgba(249,115,22,.15);color:#f97316}
  .ub{background:rgba(239,68,68,.15);color:var(--bad)}
</style>
</head>
<body>
<h1>&#127807; Air Quality Monitor</h1>
<p class="sub">ESP8266 &bull; DHT22 &bull; MQ135 &bull; Live</p>

<div class="grid">
  <div class="card">
    <div class="lbl">Temperature</div>
    <div class="val" id="temp" style="color:var(--good)">--</div>
    <div class="unit">&deg;C</div>
    <div class="errbadge" id="dhtErr" style="display:none">&#9888; DHT22 Error</div>
  </div>
  <div class="card">
    <div class="lbl">Humidity</div>
    <div class="val" id="hum" style="color:var(--accent)">--</div>
    <div class="unit">%</div>
  </div>
  <div class="card">
    <div class="lbl">Air Quality Index</div>
    <div class="val" id="aqi" style="color:var(--mod)">--</div>
    <div class="unit">AQI</div>
    <span class="badge" id="aqiCat">--</span>
  </div>
  <div class="card">
    <div class="lbl">MQ135 Raw</div>
    <div class="val" id="raw" style="color:var(--muted)">--</div>
    <div class="unit">ADC 0-1023</div>
  </div>
</div>

<div class="cc">
  <h3>&#127777; Temperature &amp; Humidity History</h3>
  <canvas id="thC" height="90"></canvas>
</div>
<div class="cc">
  <h3>&#129301; Air Quality Index History</h3>
  <canvas id="aqC" height="90"></canvas>
</div>
<div class="sbar">Refreshes every 5s &bull; Last update: <span id="lu">--</span></div>

<script>
const grd={responsive:true,animation:{duration:300},
  plugins:{legend:{labels:{color:'#94a3b8',boxWidth:10}}},
  scales:{
    x:{ticks:{color:'#475569',maxTicksLimit:10},grid:{color:'#1f2d47'}},
    y:{ticks:{color:'#475569'},grid:{color:'#1f2d47'}}
  }
};
const thC=new Chart(document.getElementById('thC'),{
  type:'line',
  data:{labels:[],datasets:[
    {label:'Temp \u00b0C',data:[],borderColor:'#22c55e',
     backgroundColor:'rgba(34,197,94,.07)',tension:.4,pointRadius:2,yAxisID:'y'},
    {label:'Humidity %',data:[],borderColor:'#00d4ff',
     backgroundColor:'rgba(0,212,255,.07)',tension:.4,pointRadius:2,yAxisID:'y1'}
  ]},
  options:{...grd,scales:{
    x:grd.scales.x,
    y:{...grd.scales.y,title:{display:true,text:'\u00b0C',color:'#475569'}},
    y1:{position:'right',ticks:{color:'#475569'},grid:{drawOnChartArea:false},
        title:{display:true,text:'%',color:'#475569'}}
  }}
});
const aqC=new Chart(document.getElementById('aqC'),{
  type:'line',
  data:{labels:[],datasets:[{
    label:'AQI',data:[],borderColor:'#f97316',
    backgroundColor:'rgba(249,115,22,.1)',tension:.4,pointRadius:2,fill:true
  }]},
  options:{...grd,scales:{
    x:grd.scales.x,
    y:{...grd.scales.y,min:0,title:{display:true,text:'AQI',color:'#475569'}}
  }}
});
function aqiStyle(v){
  if(v<=50)  return['Good','gb'];
  if(v<=100) return['Moderate','mb'];
  if(v<=150) return['Sensitive','sb'];
  if(v<=200) return['Unhealthy','ub'];
  return['Very Unhealthy','ub'];
}
function upCards(d){
  document.getElementById('temp').textContent=d.dht_error?'ERR':d.temp.toFixed(1);
  document.getElementById('hum').textContent =d.dht_error?'ERR':d.hum.toFixed(1);
  document.getElementById('aqi').textContent =d.aqi;
  document.getElementById('raw').textContent =d.raw;
  document.getElementById('dhtErr').style.display=d.dht_error?'block':'none';
  const[cat,cls]=aqiStyle(d.aqi);
  const el=document.getElementById('aqiCat');
  el.textContent=cat; el.className='badge '+cls;
}
function upCharts(h){
  const lbl=h.time.map(t=>{
    const s=t%60,m=Math.floor(t/60)%60;
    return String(m).padStart(2,'0')+':'+String(s).padStart(2,'0');
  });
  thC.data.labels=lbl;
  thC.data.datasets[0].data=h.temp;
  thC.data.datasets[1].data=h.hum;
  aqC.data.labels=lbl;
  aqC.data.datasets[0].data=h.aqi;
  thC.update(); aqC.update();
}
async function poll(){
  try{
    const[dr,hr]=await Promise.all([fetch('/data'),fetch('/history')]);
    const d=await dr.json(),h=await hr.json();
    upCards(d); upCharts(h);
    document.getElementById('lu').textContent=new Date().toLocaleTimeString();
  }catch(e){console.warn('fetch error',e);}
}
poll(); setInterval(poll,5000);
</script>
</body>
</html>
)rawhtml");
  server.send(200, "text/html", html);
}

// ─────────────────────────────────────────────────────────────────────────────
// READ SENSORS
// ─────────────────────────────────────────────────────────────────────────────

void readSensors() {
  // MQ135 — always runs
  currentRaw  = analogRead(MQ135_PIN);
  mq135Ready  = (millis() - startTime) >= MQ135_WARMUP_MS;
  if (mq135Ready) currentAQI = rawToAQI(currentRaw);

  // DHT22 — fault tolerant, keeps last good value on error
  float t = dht.readTemperature();
  float h = dht.readHumidity();
  if (isnan(t) || isnan(h)) {
    dhtError = true;
    Serial.println("[DHT22] Error — keeping last value");
  } else {
    dhtError    = false;
    currentTemp = t;
    currentHum  = h;
  }

  // Save to history buffer
  tempHistory[historyIndex]  = currentTemp;
  humHistory[historyIndex]   = currentHum;
  aqiHistory[historyIndex]   = currentAQI;
  timeHistory[historyIndex]  = millis() / 1000;
  historyIndex = (historyIndex + 1) % MAX_HISTORY;
  if (historyCount < MAX_HISTORY) historyCount++;

  Serial.printf("[Sensors] T:%.1f H:%.1f AQI:%d Raw:%d Err:%s\n",
    currentTemp, currentHum, currentAQI, currentRaw,
    dhtError ? "YES" : "NO");
}

// ─────────────────────────────────────────────────────────────────────────────
// UPDATE LCD
// ─────────────────────────────────────────────────────────────────────────────

void updateLCD() {
  bool warming = (millis() - startTime) < MQ135_WARMUP_MS;
  unsigned long warmLeft = warming ? (MQ135_WARMUP_MS - (millis() - startTime)) / 1000 : 0;
  char r0[17], r1[17];

  switch (lcdPage % 3) {

    case 0: // Temp & Humidity
      if (!isnan(currentTemp)) snprintf(r0, 17, "Temp: %.1f      ", currentTemp);
      else                     snprintf(r0, 17, "Temp: ERROR     ");
      if (!isnan(currentHum))  snprintf(r1, 17, "Hum:  %.1f %%    ", currentHum);
      else                     snprintf(r1, 17, "Hum:  ERROR     ");
      lcd.setCursor(0,0); lcd.print(r0);
      lcd.setCursor(0,1); lcd.print(r1);
      // degree symbol after temperature value
      if (!isnan(currentTemp)) { lcd.setCursor(12,0); lcd.write((uint8_t)0); lcd.print("C"); }
      break;

    case 1: // AQI
      if (warming) {
        snprintf(r0, 17, "AQI:Warm %lus   ", warmLeft);
        snprintf(r1, 17, "Please wait...  ");
      } else {
        snprintf(r0, 17, "AQI:  %-4d      ", currentAQI);
        snprintf(r1, 17, "%-16s", aqiCategoryShort(currentAQI).c_str());
      }
      lcd.setCursor(0,0); lcd.print(r0);
      lcd.setCursor(0,1); lcd.print(r1);
      break;

    case 2: // IP & Status
      lcd.setCursor(0,0);
      if (WiFi.status() == WL_CONNECTED) {
        lcd.write((uint8_t)1);
        lcd.print(" ");
        String ip = WiFi.localIP().toString();
        while (ip.length() < 14) ip += " ";
        lcd.print(ip.substring(0,14));
      } else {
        lcd.print("WiFi: Offline   ");
      }
      lcd.setCursor(0,1);
      if (dhtError) lcd.print("! DHT22 Error   ");
      else          lcd.print("Status: OK      ");
      break;
  }
  lcdPage++;
}

// ─────────────────────────────────────────────────────────────────────────────
// SETUP
// ─────────────────────────────────────────────────────────────────────────────

void setup() {
  Serial.begin(115200);
  delay(100);
  startTime = millis();

  Wire.begin(SDA_PIN, SCL_PIN);
  lcd.init();
  lcd.backlight();
  lcd.createChar(0, degreeChar);
  lcd.createChar(1, wifiChar);
  lcd.setCursor(0,0); lcd.print("Air Quality Mon.");
  lcd.setCursor(0,1); lcd.print("Starting...     ");

  dht.begin();

  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  lcd.setCursor(0,1); lcd.print("WiFi Connecting ");
  Serial.print("Connecting WiFi");
  int tries = 0;
  while (WiFi.status() != WL_CONNECTED && tries < 40) {
    delay(500); Serial.print("."); tries++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nIP: " + WiFi.localIP().toString());
    lcd.setCursor(0,0); lcd.print("WiFi Connected! ");
    lcd.setCursor(0,1);
    String ip = WiFi.localIP().toString();
    while (ip.length() < 16) ip += " ";
    lcd.print(ip.substring(0,16));
    delay(2500);
  } else {
    Serial.println("\nWiFi failed.");
    lcd.setCursor(0,0); lcd.print("WiFi FAILED     ");
    lcd.setCursor(0,1); lcd.print("Offline Mode    ");
    delay(2000);
  }

  // handlers are already defined above — no scope issue
  server.on("/",        handleRoot);
  server.on("/data",    handleData);
  server.on("/history", handleHistory);
  server.begin();
  Serial.println("Server started");

  lcd.setCursor(0,0); lcd.print("MQ135 Warmup... ");
  lcd.setCursor(0,1); lcd.print("Wait ~30 seconds");
}

// ─────────────────────────────────────────────────────────────────────────────
// LOOP
// ─────────────────────────────────────────────────────────────────────────────

void loop() {
  server.handleClient();
  unsigned long now = millis();
  if (now - lastSensorRead >= SENSOR_INTERVAL) { lastSensorRead = now; readSensors(); }
  if (now - lastLCDUpdate  >= LCD_INTERVAL)    { lastLCDUpdate  = now; updateLCD();   }
}