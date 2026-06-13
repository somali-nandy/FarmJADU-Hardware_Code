/*
 * FARMJADU: Receiver Unit (AUTONOMOUS ARCHITECTURE)
 * Features: 2-Min Hardware Fail-Safe, Non-Blocking MQTT, SSL,
 * DYNAMIC TOPICS, and local JSON Rulebook parsing!
 */

#include <ESP8266WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <WiFiManager.h>
#include <ArduinoJson.h> // NEW: Required for parsing the Cloud Rulebook

// ============= PIN DEFINITIONS =============
const int PIN_RELAY_PUMP = D1;  
const int PIN_RELAY_VALVE = D2; 
const int RESET_BUTTON = D7; // Hold for 10s to reset WiFi

// ============= TIMING & FAILSAFE =============
unsigned long pumpStartTime = 0;
bool isWatering = false;
// const unsigned long MAX_RUN_TIME = 120000; // 2 Minutes (120,000 ms)
const unsigned long MAX_RUN_TIME = 1800000; // 30 Minutes (180,0000 ms)

unsigned long lastMqttReconnectAttempt = 0; 
WiFiManager wifiManager;

// ============= HIVEMQ CREDENTIALS =============
const char* mqtt_server = "78dfe086631c432fbd65eba9208b3539.s1.eu.hivemq.cloud";
const int mqtt_port = 8883;
const char* mqtt_user = "FarmJADU";
const char* mqtt_pass = "Startup@123";

// ============= DYNAMIC TOPICS & MEMORY =============
String deviceChipID;           
String topic_control;      
String topic_settings;
String topic_status; // NEW: Topic to broadcast actual pump state     

// AUTONOMOUS BRAIN MEMORY (The Rulebook)
String targetSensorTopic = "";
float thresholdMin = 20.0;
float thresholdMax = 80.0;
bool activeSensors[4] = {true, true, true, true};
int calibAir[4] = {30000, 30000, 30000, 30000};
int calibWater[4] = {10000, 10000, 10000, 10000};

WiFiClientSecure espClient;
PubSubClient client(espClient);

// ============= FUNCTIONS =============

void checkResetButton() {
  if (digitalRead(RESET_BUTTON) == LOW) {
    Serial.println("\n⚠️  RESET BUTTON PRESSED!");
    Serial.println("Hold for 10 seconds to reset WiFi...");
    delay(10000);
    
    if (digitalRead(RESET_BUTTON) == LOW) {
      Serial.println("\n✅ Resetting WiFi settings...");
      digitalWrite(PIN_RELAY_PUMP, HIGH);  
      digitalWrite(PIN_RELAY_VALVE, HIGH); 
      wifiManager.resetSettings();
      Serial.println("Restarting...");
      delay(2000);
      ESP.restart();
    } else {
      Serial.println("Button released early. No reset performed.");
    }
  }
}

void mqttReconnect() {
  Serial.print("Attempting MQTT connection...");
  String clientId = "FarmJADU-Receiver-" + deviceChipID;
  
  // --- 🟢 NEW: Define the Last Will topic ---
  String willTopic = "farmjadu/" + deviceChipID + "/status";

  // --- 🟢 NEW: Update the connect line with the Last Will envelope ("OFFLINE") ---
  if (client.connect(clientId.c_str(), mqtt_user, mqtt_pass, willTopic.c_str(), 0, true, "OFFLINE")) {
    Serial.println("✅ MQTT connected with Last Will!");
    
    // --- 🟢 NEW: Broadcast that we are alive right after connecting ---
    // (Assuming the pump is OFF when the ESP first boots up)
    publishPumpStatus("OFF"); 
    
    // 1. Subscribe to the manual override control topic
    client.subscribe(topic_control.c_str());
    
    // 2. Subscribe to the persistent Rulebook settings topic
    client.subscribe(topic_settings.c_str());
    
    // 3. If we already know the sensor topic, re-subscribe to it
    if (targetSensorTopic != "") {
      client.subscribe(targetSensorTopic.c_str());
    }
    
    Serial.println("🎧 Listening for Rules on: " + topic_settings);
  } else {
    Serial.print("❌ Failed! rc=");
    Serial.print(client.state());
    Serial.println(" (Will try again in 10s...)");
  }
}

// THE NEW AUTONOMOUS BRAIN CALLBACK
void callback(char* topic, byte* payload, unsigned int length) {
  String msg;
  for (int i = 0; i < length; i++) msg += (char)payload[i];
  String currentTopic = String(topic);
  
  // --- SCENARIO 1: MANUAL OVERRIDE (From Website Buttons/Failsafes) ---
  if (currentTopic == topic_control) {
    if (msg == "ON" && !isWatering) {
      Serial.println("💧 MANUAL OVERRIDE: Turning ON Valve and Pump...");
      digitalWrite(PIN_RELAY_VALVE, LOW); 
      delay(500); 
      digitalWrite(PIN_RELAY_PUMP, LOW);  
      isWatering = true;
      pumpStartTime = millis(); 
    } 
    else if (msg == "OFF" && isWatering) {
      Serial.println("🛑 MANUAL OVERRIDE: Turning OFF Pump and Valve...");
      digitalWrite(PIN_RELAY_PUMP, HIGH);  
      delay(500); 
      digitalWrite(PIN_RELAY_VALVE, HIGH); 
      isWatering = false;
      publishPumpStatus("OFF");
    }
    return;
  }

  // --- SCENARIO 2: RECEIVING THE RULEBOOK FROM THE CLOUD ---
  if (currentTopic == topic_settings) {
    Serial.println("\n📥 New Rulebook Received from Cloud!");
    StaticJsonDocument<1024> doc;
    DeserializationError error = deserializeJson(doc, msg);
    
    if (!error) {
      // Unsubscribe from the old sensor just in case it changed
      if (targetSensorTopic != "") client.unsubscribe(targetSensorTopic.c_str());

      // Save the new rules to local memory
      targetSensorTopic = doc["sensorTopic"].as<String>();
      thresholdMin = doc["min"];
      thresholdMax = doc["max"];
      
      for(int i=0; i<4; i++) {
        activeSensors[i] = doc["active"][i];
        calibAir[i] = doc["sensors"][i]["air"];
        calibWater[i] = doc["sensors"][i]["water"];
      }
      
      // Subscribe to the newly assigned field's soil data
      client.subscribe(targetSensorTopic.c_str());
      Serial.println("✅ Brain Updated. Now autonomously monitoring: " + targetSensorTopic);
    } else {
      Serial.println("❌ Failed to parse Rulebook JSON.");
    }
    return;
  }

  // --- SCENARIO 3: RECEIVING RAW SOIL DATA (THE AUTONOMOUS LOOP) ---
  if (currentTopic == targetSensorTopic) {
    StaticJsonDocument<512> doc;
    if (!deserializeJson(doc, msg)) {
      bool shouldWater = false;
      bool shouldStop = false;
      int activeCount = 0;

      // Do the math locally on the ESP
      for(int i=0; i<4; i++) {
        if(activeSensors[i]) {
          activeCount++;
          String sensorKey = "sensor_" + String(i);
          float rawVal = doc[sensorKey];
          
          float pct = (rawVal - calibAir[i]) / (calibWater[i] - calibAir[i]) * 100.0;
          if (pct < 0) pct = 0;
          if (pct > 100) pct = 100;

          if (pct < thresholdMin) shouldWater = true;
          if (pct > thresholdMax) shouldStop = true;
        }
      }

      // Execute the Valve Logic based on Priority
      if (activeCount == 0 && isWatering) {
        Serial.println("🛑 No Active Sensors. Safety Shutoff.");
        digitalWrite(PIN_RELAY_PUMP, HIGH); 
        delay(500); 
        digitalWrite(PIN_RELAY_VALVE, HIGH); 
        isWatering = false;
        publishPumpStatus("OFF");
      } else if (shouldWater && !isWatering) {
        Serial.println("⚠️ Soil is Dry! Triggering Pump autonomously.");
        digitalWrite(PIN_RELAY_VALVE, LOW); 
        delay(500); 
        digitalWrite(PIN_RELAY_PUMP, LOW);  
        isWatering = true;
        pumpStartTime = millis();
        publishPumpStatus("ON");
      } else if (shouldStop && !shouldWater && isWatering) {
        Serial.println("✅ Soil is Wet. Stopping Pump autonomously.");
        digitalWrite(PIN_RELAY_PUMP, HIGH);  
        delay(500); 
        digitalWrite(PIN_RELAY_VALVE, HIGH); 
        isWatering = false;
        publishPumpStatus("OFF");
      }
    }
  }
}

// ============= SETUP =============
void setup() {
  Serial.begin(115200);
  delay(1000);
  
  Serial.println("\n\n╔════════════════════════════════════════╗");
  Serial.println("║   FarmJADU Autonomous Edge Receiver    ║");
  Serial.println("╚════════════════════════════════════════╝\n");

  deviceChipID = String(ESP.getChipId());
  Serial.println("✅ My Device Chip ID: " + deviceChipID);
  
  // Generate MQTT Topics
  topic_control = "farmjadu/" + deviceChipID + "/control";
  topic_settings = "farmjadu/" + deviceChipID + "/settings";
  topic_status = "farmjadu/" + deviceChipID + "/status"; // NEW

  pinMode(PIN_RELAY_PUMP, OUTPUT);
  pinMode(PIN_RELAY_VALVE, OUTPUT);
  pinMode(RESET_BUTTON, INPUT_PULLUP);

  digitalWrite(PIN_RELAY_PUMP, HIGH); 
  digitalWrite(PIN_RELAY_VALVE, HIGH);
  Serial.println("✅ Relays initialized (OFF)");

  if (!wifiManager.autoConnect("FarmJADU-Receiver", "farmjadu")) {
    Serial.println("❌ WiFi failed. Restarting...");
    delay(3000);
    ESP.restart();
  }
  Serial.println("✅ WiFi connected!");

  // MQTT Setup
  espClient.setBufferSizes(1024, 1024);
  espClient.setInsecure(); 
  client.setServer(mqtt_server, mqtt_port);
  
  // NEW: Increase MQTT internal buffer size so the JSON rulebook fits!
  client.setBufferSize(1024);
  
  client.setKeepAlive(60); 
  client.setCallback(callback);
}

void publishPumpStatus(String state) {
  if (client.connected()) {
    // The "true" at the end makes this a Retained Message!
    // If the farmer logs in 5 minutes later, they instantly see the current state.
    client.publish(topic_status.c_str(), state.c_str(), true); 
  }
}

// ============= MAIN LOOP =============
void loop() {
  checkResetButton();

  // --- 🚨 HARDWARE DEAD-MAN SWITCH ---
  if (isWatering && (millis() - pumpStartTime >= MAX_RUN_TIME)) {
    Serial.println("\n🚨 FAILSAFE TRIGGERED: Valve ON for > 2 Minutes. Forcing OFF.");
    digitalWrite(PIN_RELAY_PUMP, HIGH);  
    delay(500);
    digitalWrite(PIN_RELAY_VALVE, HIGH); 
    isWatering = false; 
    publishPumpStatus("OFF");
  }

  // ===== SMART WIFI RECONNECT LOGIC =====
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("\n⚠️ WiFi disconnected! Waiting 15s...");
    WiFi.reconnect();
    unsigned long startAttempt = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - startAttempt < 15000) {
      delay(500);
      Serial.print(".");
      checkResetButton(); 
      
      // Failsafe runs even if WiFi drops
      if (isWatering && (millis() - pumpStartTime >= MAX_RUN_TIME)) {
        Serial.println("\n🚨 FAILSAFE TRIGGERED (During WiFi drop)!");
        digitalWrite(PIN_RELAY_PUMP, HIGH);  
        delay(500);
        digitalWrite(PIN_RELAY_VALVE, HIGH); 
        isWatering = false; 
        publishPumpStatus("OFF");
      }
    }
    Serial.println();

    if (WiFi.status() != WL_CONNECTED) {
      Serial.println("📡 Old WiFi lost. Firing up 'FarmJADU-Receiver' Portal...");
      if(isWatering){
         digitalWrite(PIN_RELAY_PUMP, HIGH);  
         delay(500);
         digitalWrite(PIN_RELAY_VALVE, HIGH); 
         isWatering = false;
         publishPumpStatus("OFF");
      }
      wifiManager.setConfigPortalTimeout(60); 
      if (!wifiManager.startConfigPortal("FarmJADU-Receiver", "farmjadu")) {
        delay(2000);
        return; 
      } else {
        return; 
      }
    }
  }

  // ===== SMART MQTT RECONNECT LOGIC =====
  if (WiFi.status() == WL_CONNECTED && !client.connected()) {
    unsigned long currentMillis = millis();
    if (currentMillis - lastMqttReconnectAttempt > 10000) {
      lastMqttReconnectAttempt = currentMillis;
      mqttReconnect();
    }
  }

  client.loop(); 
}