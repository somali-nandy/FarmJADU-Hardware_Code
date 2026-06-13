/*
 * FARMJADU: Single Code for ALL ESP8266 Devices
 * Upload the SAME code to all devices - each will auto-generate
 * its own unique topic using Chip ID
 */

#include <ESP8266WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <WiFiManager.h>
#include <time.h>
#include <Wire.h>
#include <Adafruit_ADS1X15.h>

// ============= ADS1115 SENSOR =============
Adafruit_ADS1115 ads;

// ============= RESET BUTTON =============
const int RESET_BUTTON = D7;

// ============= TIMING =============
unsigned long lastMsg = 0;
unsigned long lastMqttReconnectAttempt = 0; 
const long INTERVAL = 5000;  // Send data every 5 seconds

// ============= SENSOR CHANNELS =============
const int START_CHANNEL = 0;
const int END_CHANNEL = 3;

// ============= HIVEMQ CREDENTIALS =============
const char* mqtt_server = "78dfe086631c432fbd65eba9208b3539.s1.eu.hivemq.cloud";
const int mqtt_port = 8883;
const char* mqtt_user = "FarmJADU";
const char* mqtt_pass = "Startup@123";

// ✅ DYNAMIC MQTT TOPIC 
String deviceChipID;           
String mqtt_topic_str;         
char mqtt_topic[100];          

// ============= MQTT & WiFi CLIENTS =============
WiFiClientSecure espClient;
PubSubClient client(espClient);
WiFiManager wifiManager;

// ============= FUNCTIONS =============

void setDateTime() {
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");
  Serial.print("Waiting for NTP time sync: ");
  time_t now = time(nullptr);
  int retry = 0;
  while (now < 1000 && retry < 20) {
    delay(500);
    Serial.print(".");
    now = time(nullptr);
    retry++;
  }
  Serial.println("");
  struct tm timeinfo;
  gmtime_r(&now, &timeinfo);
  Serial.print("Current time: ");
  Serial.print(asctime(&timeinfo));
}

void mqttReconnect() {
  Serial.print("Attempting MQTT connection...");
  
  String clientId = "FarmJADU-" + deviceChipID;
  
  if (client.connect(clientId.c_str(), mqtt_user, mqtt_password)) {
    Serial.println("✅ MQTT connected");
    client.subscribe((deviceChipID + "/commands").c_str());
  } else {
    Serial.print("❌ Failed! rc=");
    Serial.print(client.state());
    Serial.println(" (Will try again in 10s...)");
  }
}

void checkResetButton() {
  if (digitalRead(RESET_BUTTON) == LOW) {
    Serial.println("\n⚠️  RESET BUTTON PRESSED!");
    Serial.println("Hold for 10 seconds to reset WiFi...");
    delay(10000);
    
    if (digitalRead(RESET_BUTTON) == LOW) {
      Serial.println("\n✅ Resetting WiFi settings...");
      wifiManager.resetSettings();
      Serial.println("Restarting...");
      delay(2000);
      ESP.restart();
    } else {
      Serial.println("Button released early. No reset performed.");
    }
  }
}

// ============= SETUP =============
void setup() {
  Serial.begin(115200);
  delay(1000);
  
  Serial.println("\n\n╔════════════════════════════════════════╗");
  Serial.println("║   FarmJADU Soil Moisture Monitor       ║");
  Serial.println("║   Single Code for All Devices          ║");
  Serial.println("╚════════════════════════════════════════╝\n");
  
  // ===== STEP 1: Get Unique Chip ID =====
  deviceChipID = String(ESP.getChipId());
  Serial.print("✅ My Device Chip ID: ");
  Serial.println(deviceChipID);
  
  // ===== STEP 2: Auto-Generate MQTT Topic =====
  mqtt_topic_str = "farmjadu/" + deviceChipID + "/soil";
  mqtt_topic_str.toCharArray(mqtt_topic, 100);
  
  Serial.print("✅ My MQTT Topic: ");
  Serial.println(mqtt_topic);
  
  // ===== STEP 3: Initialize Reset Button =====
  pinMode(RESET_BUTTON, INPUT_PULLUP);
  Serial.println("✅ Reset button initialized");
  
  // ===== STEP 4: Initialize ADS1115 =====
  Serial.println("\n--- Initializing Sensors ---");
  Wire.begin(D2, D1);  // SDA=D2, SCL=D1
  
  if (!ads.begin(0x48, &Wire)) {
    Serial.println("❌ ADS1115 initialization failed!");
    while (1);
  }
  ads.setGain(GAIN_ONE);  // +/- 4.096V
  Serial.println("✅ ADS1115 initialized");
  
  // ===== STEP 5: WiFi Setup =====
  Serial.println("\n--- WiFi Configuration ---");
  Serial.println("First time? Device creates 'FarmJADU' hotspot");
  Serial.println("Connect phone → Browser: 192.168.4.1");
  Serial.println("Later? Hold RESET button 10 seconds\n");
  
  if (!wifiManager.autoConnect("FarmJADU", "farmjadu")) {
    Serial.println("❌ WiFi failed. Restarting...");
    delay(3000);
    ESP.restart();
  }
  
  Serial.println("✅ WiFi connected!");
  Serial.print("   SSID: ");
  Serial.println(WiFi.SSID());
  Serial.print("   IP: ");
  Serial.println(WiFi.localIP());
  
  // ===== STEP 6: Setup SSL & MQTT (FIXED) =====
  Serial.println("\n--- MQTT Setup ---");
  setDateTime();
  
  // 1. Allocate RAM for the heavy HiveMQ SSL Handshake
  espClient.setBufferSizes(1024, 1024);

  // 2. Bypass certificate verification to save memory
  espClient.setInsecure(); 

  client.setServer(mqtt_server, mqtt_port);
  client.setBufferSize(1024);
  
  // 3. Keep the connection alive longer for cloud latency
  client.setKeepAlive(60); 
  
  Serial.println("✅ Setup complete!");
  Serial.println("━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━");
  Serial.println("📤 Ready to publish soil moisture data!");
  Serial.println("━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━\n");
}

// ============= MAIN LOOP =============
void loop() {
  checkResetButton();
  
  // ===== SMART WIFI RECONNECT LOGIC =====
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("\n⚠️ WiFi disconnected! Attempting standard reconnect for 15 seconds...");
    
    WiFi.reconnect();
    unsigned long startAttempt = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - startAttempt < 15000) {
      delay(500);
      Serial.print(".");
      checkResetButton(); 
    }
    Serial.println();

    if (WiFi.status() != WL_CONNECTED) {
      Serial.println("❌ Old WiFi not found.");
      Serial.println("📡 Firing up WiFiManager Portal for 60 seconds...");
      
      wifiManager.setConfigPortalTimeout(60); 
      
      if (!wifiManager.startConfigPortal("FarmJADU", "farmjadu")) {
        Serial.println("⏱️ Portal timeout! Checking if the old WiFi is back...");
        delay(2000);
        return; 
      } else {
        Serial.println("✅ Connected to a new network!");
        return; 
      }
    }
  }

  // ===== SMART MQTT RECONNECT LOGIC (FIXED) =====
  if (WiFi.status() == WL_CONNECTED && !client.connected()) {
    unsigned long currentMillis = millis();
    
    // Give it 10 seconds between attempts so the SSL handshake can finish!
    if (currentMillis - lastMqttReconnectAttempt > 10000) { 
      lastMqttReconnectAttempt = currentMillis;
      mqttReconnect();
    }
  }
  
  client.loop(); 
  
  // ===== SENSOR READING & PUBLISHING =====
  unsigned long now = millis();
  
  if (now - lastMsg > INTERVAL && client.connected()) { // Only read/publish if MQTT is ready
    lastMsg = now;
    
    String jsonPayload = "{";
    
    for (int i = START_CHANNEL; i <= END_CHANNEL; i++) {
      if (i > 3) continue;
      
      int16_t adcValue = ads.readADC_SingleEnded(i);
      float voltage = ads.computeVolts(adcValue);
      
      Serial.print("Sensor "); Serial.print(i);
      Serial.print(" | RAW: "); Serial.print(adcValue);
      Serial.print(" | Volts: "); Serial.println(voltage, 3);
      
      jsonPayload += "\"sensor_" + String(i) + "\": " + String(adcValue);
      
      if (i < END_CHANNEL) {
        jsonPayload += ", ";
      }
      
      delay(20); 
    }
    
    jsonPayload += "}";
    
    char msgBuffer[256];
    jsonPayload.toCharArray(msgBuffer, 256);
    
    Serial.println("━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━");
    Serial.print("📤 Publishing to: ");
    Serial.println(mqtt_topic);
    Serial.print("   Data: ");
    Serial.println(jsonPayload);
    
    if (client.publish(mqtt_topic, msgBuffer)) {
      Serial.println("✅ Published successfully!");
    } else {
      Serial.println("❌ Publishing failed!");
    }
    Serial.println("━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━\n");
  }
}