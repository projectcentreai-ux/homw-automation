#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <time.h>

// WiFi credentials - UPDATE THESE
const char* ssid = "Airtel_iyya_8857";
const char* password = "air41674";

// MQTT Broker settings (Non-SSL)
const char* mqtt_server = "broker.emqx.io";  // Public broker for testing
const int mqtt_port = 1883;  // Non-SSL port
const char* mqtt_user = "";  // No authentication for public broker
const char* mqtt_password = "";
const char* mqtt_client_id = "ellectra123";

// Topics
const char* topic_command = "ellectra/command";
const char* topic_status = "ellectra/status";
const char* topic_feedback = "ellectra/feedback";
const char* topic_timer = "ellectra/timer";

// Pin definitions
const int RELAY_PINS[] = {17, 19, 21, 22};  // Fan, Light1, Light2, LED
const int FEEDBACK_PINS[] = {14, 13, 12, 27}; // Feedback pins (active LOW)
const int NUM_DEVICES = 4;

// Device states
bool relayStates[NUM_DEVICES] = {false, false, false, false};
bool lastFeedbackStates[NUM_DEVICES] = {false, false, false, false};

// Timer settings for devices 1, 2, 3 ONLY
int timerStartHour[3] = {18, 18, 18};  // 6 PM for each
int timerEndHour[3] = {6, 6, 6};       // 6 AM for each
bool timerEnabled[3] = {false, false, false};  // All disabled by default
bool lastTimerState[3] = {false, false, false};

WiFiClient espClient;
PubSubClient client(espClient);

unsigned long lastFeedbackSend = 0;
unsigned long lastTimerCheck = 0;
unsigned long lastReconnectAttempt = 0;
const long feedbackInterval = 500;  // Check feedback every 500ms
const long timerCheckInterval = 30000;  // Check timer every 30 seconds

void setup() {
  Serial.begin(115200);
  delay(1000);
  
  Serial.println("\n\n=== Ellectra Home Automation ===");
  Serial.println("Device 4 = Normal ON/OFF Switch");
  Serial.println("Devices 1,2,3 = Can have timers");
  
  // Initialize relay pins (active HIGH)
  for (int i = 0; i < NUM_DEVICES; i++) {
    pinMode(RELAY_PINS[i], OUTPUT);
    digitalWrite(RELAY_PINS[i], LOW);
    relayStates[i] = false;
  }
  Serial.println("✅ Relay pins initialized");
  
  // Initialize feedback pins (with internal pullup)
  for (int i = 0; i < NUM_DEVICES; i++) {
    pinMode(FEEDBACK_PINS[i], INPUT_PULLUP);
  }
  Serial.println("✅ Feedback pins initialized");
  
  // Connect to WiFi
  setup_wifi();
  
  // Setup time (for timer functionality) - IST timezone
  configTime(19800, 0, "pool.ntp.org", "time.nist.gov");
  Serial.println("✅ Time sync started");
  
  // Setup MQTT
  client.setServer(mqtt_server, mqtt_port);
  client.setCallback(callback);
  client.setKeepAlive(60);
  client.setBufferSize(512);
  
  Serial.println("✅ Setup completed!");
}

void setup_wifi() {
  delay(10);
  Serial.println();
  Serial.print("Connecting to WiFi: ");
  Serial.println(ssid);

  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 30) {
    delay(500);
    Serial.print(".");
    attempts++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\n✅ WiFi connected!");
    Serial.print("IP address: ");
    Serial.println(WiFi.localIP());
    Serial.print("Signal strength (RSSI): ");
    Serial.print(WiFi.RSSI());
    Serial.println(" dBm");
  } else {
    Serial.println("\n❌ WiFi connection failed!");
    Serial.println("Restarting in 5 seconds...");
    delay(5000);
    ESP.restart();
  }
}

void callback(char* topic, byte* payload, unsigned int length) {
  String message = "";
  for (int i = 0; i < length; i++) {
    message += (char)payload[i];
  }
  
  Serial.print("📩 Message arrived [");
  Serial.print(topic);
  Serial.print("]: ");
  Serial.println(message);
  
  String topicStr = String(topic);
  
  // Handle toggle commands
  if (topicStr == topic_command) {
    if (message.startsWith("toggle")) {
      int deviceNum = message.substring(6).toInt() - 1;
      if (deviceNum >= 0 && deviceNum < NUM_DEVICES) {
        // Toggle relay state
        relayStates[deviceNum] = !relayStates[deviceNum];
        digitalWrite(RELAY_PINS[deviceNum], relayStates[deviceNum] ? HIGH : LOW);
        
        Serial.print("🔄 Device ");
        Serial.print(deviceNum + 1);
        Serial.print(" toggled to ");
        Serial.println(relayStates[deviceNum] ? "ON" : "OFF");
        
        // Send immediate feedback
        delay(100);  // Small delay for relay to settle
        sendFeedback();
      }
    }
    // Handle timer settings for devices 1, 2, 3
    else if (message.startsWith("timer:")) {
      StaticJsonDocument<256> doc;
      String jsonStr = message.substring(6);
      DeserializationError error = deserializeJson(doc, jsonStr);
      
      if (!error) {
        int device = doc["device"] | 1;  // Which device (1, 2, or 3)
        
        if (device >= 1 && device <= 3) {
          int idx = device - 1;
          timerStartHour[idx] = doc["start"] | 18;
          timerEndHour[idx] = doc["end"] | 6;
          timerEnabled[idx] = doc["enabled"] | false;
          
          Serial.print("⏰ Timer settings updated for Device ");
          Serial.println(device);
          Serial.print("  Start: ");
          Serial.print(timerStartHour[idx]);
          Serial.print(":00, End: ");
          Serial.print(timerEndHour[idx]);
          Serial.print(":00, Enabled: ");
          Serial.println(timerEnabled[idx] ? "Yes" : "No");
          
          // Send confirmation
          sendTimerStatus();
          
          // Immediately check and apply timer
          checkTimer();
        } else {
          Serial.println("⚠️ Timer not applicable for Device 4 (Normal Switch)");
        }
      } else {
        Serial.println("❌ Failed to parse timer settings");
      }
    }
  }
}

bool reconnect() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("WiFi disconnected! Reconnecting...");
    setup_wifi();
    return false;
  }
  
  Serial.print("🔌 Attempting MQTT connection to ");
  Serial.print(mqtt_server);
  Serial.print(":");
  Serial.print(mqtt_port);
  Serial.print("...");
  
  // Attempt to connect
  bool connected = false;
  if (mqtt_user && strlen(mqtt_user) > 0) {
    connected = client.connect(mqtt_client_id, mqtt_user, mqtt_password);
  } else {
    connected = client.connect(mqtt_client_id);
  }
  
  if (connected) {
    Serial.println(" ✅ Connected!");
    
    // Subscribe to topics
    client.subscribe(topic_command);
    Serial.print("📡 Subscribed to: ");
    Serial.println(topic_command);
    
    // Send initial status
    delay(500);
    sendStatus();
    sendFeedback();
    sendTimerStatus();
    
    return true;
  } else {
    Serial.print(" ❌ Failed, rc=");
    Serial.println(client.state());
    return false;
  }
}

void sendFeedback() {
  StaticJsonDocument<256> doc;
  JsonArray states = doc.createNestedArray("states");
  
  bool stateChanged = false;
  
  for (int i = 0; i < NUM_DEVICES; i++) {
    // Read feedback pin (LOW = device ON, HIGH = device OFF)
    bool currentState = (digitalRead(FEEDBACK_PINS[i]) == LOW);
    
    // Add to JSON
    states.add(currentState ? "green" : "red");
    
    // Check if state changed
    if (currentState != lastFeedbackStates[i]) {
      stateChanged = true;
      lastFeedbackStates[i] = currentState;
      Serial.print("📊 Device ");
      Serial.print(i + 1);
      Serial.print(" feedback: ");
      Serial.println(currentState ? "GREEN (ON)" : "RED (OFF)");
    }
  }
  
  String output;
  serializeJson(doc, output);
  
  if (client.publish(topic_feedback, output.c_str(), true)) {
    if (stateChanged) {
      Serial.println("✅ Feedback sent: " + output);
    }
  }
}

void sendStatus() {
  StaticJsonDocument<384> doc;
  doc["online"] = true;
  doc["ip"] = WiFi.localIP().toString();
  doc["rssi"] = WiFi.RSSI();
  doc["uptime"] = millis() / 1000;
  doc["device4_mode"] = "normal";  // Indicate device 4 is normal switch
  
  String output;
  serializeJson(doc, output);
  
  if (client.publish(topic_status, output.c_str(), true)) {
    Serial.println("✅ Status sent: " + output);
  }
}

void sendTimerStatus() {
  StaticJsonDocument<512> doc;
  
  JsonArray timers = doc.createNestedArray("timers");
  
  for (int i = 0; i < 3; i++) {
    JsonObject timer = timers.createNestedObject();
    timer["device"] = i + 1;
    timer["start"] = timerStartHour[i];
    timer["end"] = timerEndHour[i];
    timer["enabled"] = timerEnabled[i];
  }
  
  struct tm timeinfo;
  if (getLocalTime(&timeinfo)) {
    char timeStr[20];
    sprintf(timeStr, "%02d:%02d:%02d", timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec);
    doc["currentTime"] = timeStr;
  }
  
  String output;
  serializeJson(doc, output);
  
  if (client.publish(topic_timer, output.c_str(), true)) {
    Serial.println("⏰ Timer status sent");
  }
}

void checkTimer() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    return;
  }
  
  int currentHour = timeinfo.tm_hour;
  
  // Check timer for devices 1, 2, 3 only
  for (int i = 0; i < 3; i++) {
    if (!timerEnabled[i]) {
      continue;
    }
    
    bool shouldBeOn = false;
    
    // Handle timer logic (works across midnight)
    if (timerStartHour[i] < timerEndHour[i]) {
      // Same day timer (e.g., 9 AM to 5 PM)
      shouldBeOn = (currentHour >= timerStartHour[i] && currentHour < timerEndHour[i]);
    } else {
      // Overnight timer (e.g., 6 PM to 6 AM)
      shouldBeOn = (currentHour >= timerStartHour[i] || currentHour < timerEndHour[i]);
    }
    
    // Only change state if different
    if (shouldBeOn != lastTimerState[i]) {
      lastTimerState[i] = shouldBeOn;
      
      // Control device
      relayStates[i] = shouldBeOn;
      digitalWrite(RELAY_PINS[i], shouldBeOn ? HIGH : LOW);
      
      Serial.print("⏰ Timer: Device ");
      Serial.print(i + 1);
      Serial.print(" set to ");
      Serial.print(shouldBeOn ? "ON" : "OFF");
      Serial.print(" (Current hour: ");
      Serial.print(currentHour);
      Serial.println(")");
      
      // Send immediate feedback
      delay(100);
      sendFeedback();
    }
  }
  
  // Device 4 is NOT controlled by timer - it's a normal switch
}

void loop() {
  unsigned long now = millis();
  
  // Maintain MQTT connection
  if (!client.connected()) {
    if (now - lastReconnectAttempt > 5000) {
      lastReconnectAttempt = now;
      if (reconnect()) {
        lastReconnectAttempt = 0;
      }
    }
  } else {
    client.loop();
  }
  
  // Send feedback at regular intervals
  if (now - lastFeedbackSend > feedbackInterval) {
    lastFeedbackSend = now;
    if (client.connected()) {
      sendFeedback();
    }
  }
  
  // Check timer at regular intervals (only for devices 1, 2, 3)
  if (now - lastTimerCheck > timerCheckInterval) {
    lastTimerCheck = now;
    checkTimer();
  }
  
  // Small delay to prevent watchdog issues
  delay(10);
}










   hti si the ronbotics webs te oerking code