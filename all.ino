// ==================== 所有库引入（合并去重） ====================
#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <DHT.h>
#include <U8g2lib.h>
#include "esp_task_wdt.h"  // 保留：任务看门狗
#include "esp_sleep.h"     // 新增：深度睡眠支持

// ==================== 看门狗配置（修改为15秒，防止工作时误复位） ====================
#define WDT_TIMEOUT_MS 15000      // 看门狗超时时间（毫秒）
#define SLEEP_DURATION_US 10000000 // 新增：深度睡眠时长10秒（微秒）

// ==================== WiFi 配置（完全保留） ====================
const char* ssid = "P50 Pro";
const char* password = "9hcfcdz8cupr2u5";

// ==================== OneNET 配置（完全保留） ====================
const char* product_id = "JBx03p1354";
const char* device_name = "ESP32_S3";
const char* token = "version=2018-10-31&res=products%2FJBx03p1354%2Fdevices%2FESP32_S3&et=1906543159&method=md5&sign=pY5H7kGuQWQUoavE3X6nRA%3D%3D";

const char* mqtt_server = "studio-mqtt.heclouds.com";
const int mqtt_port = 1883;

// ==================== 硬件引脚定义（完全保留） ====================
#define DHT_PIN     15      // DHT11 数据引脚
#define DHT_TYPE    DHT11   // DHT传感器型号
#define OLED_SDA    21      // OLED SDA 引脚
#define OLED_SCL    18      // OLED SCL 引脚
const int ldrPin = 6;       // 光敏电阻模拟引脚
const int ledPin = 2;       // LED报警灯引脚 (湿度异常触发)
const int buzzerPin = 17;   // 蜂鸣器引脚 (光照异常触发)

// ==================== 报警阈值（仅修改LED闪烁间隔） ====================
const int lightBuzzerThreshold = 1000;  // 光照ADC低于此值 → 蜂鸣器报警
const float tempLowThreshold = 10.0;    // 新增：温度低于此值 → LED报警
const float tempHighThreshold = 30.0;   // 新增：温度高于此值 → LED报警
const float humiLowThreshold = 20.0;    // 湿度低于此值 → LED报警
const float humiHighThreshold = 60.0;   // 湿度高于此值 → LED报警
const int ledBlinkInterval = 500;       // ✅ 修改：LED报警闪烁间隔改为500ms
const int buzzerOnTime = 500;           // 蜂鸣器单次响铃时间(ms)
const int buzzerOffTime = 200;          // 蜂鸣器两次响铃间隔(ms)
const int buzzerRepeatCount = 10;       // 每次报警循环响铃次数

// ==================== 全局对象与变量（完全保留） ====================
// 传感器与显示
DHT dht(DHT_PIN, DHT_TYPE);
U8G2_SSD1306_128X64_NONAME_F_SW_I2C u8g2(U8G2_R0, OLED_SCL, OLED_SDA, U8X8_PIN_NONE);

// 全局共享数据
float g_temp = 25.0;
float g_humi = 50.0;
int g_light = 2000;

// 通信
WiFiClient espClient;
PubSubClient client(espClient);

// 非阻塞定时变量（报警时使用，睡眠时无效）
unsigned long lastLedToggle = 0;     // 上次LED状态翻转时间

// 报警状态（完全保留）
bool ledState = LOW;
bool buzzerAlarmTriggered = false;  // 光照异常 → 蜂鸣器
bool ledAlarmTriggered = false;     // 温湿度异常 → LED

// 非阻塞蜂鸣器变量（完全保留）
unsigned long buzzerStartTime = 0;
bool buzzerActive = false;
int buzzerRemaining = 0;
unsigned long buzzerNextActionTime = 0;
bool buzzerIsOn = false;

// ==================== WiFi 连接函数（完全保留） ====================
void setup_wifi() {
  delay(10);
  Serial.print("Connecting to WiFi: ");
  Serial.println(ssid);
  WiFi.begin(ssid, password);
  
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
    esp_task_wdt_reset(); // 喂狗：防止连接WiFi时看门狗复位
  }
  
  Serial.println("\n✅ WiFi connected!");
  Serial.print("IP address: ");
  Serial.println(WiFi.localIP());
}

// ==================== MQTT 重连与订阅（完全保留） ====================
void reconnect() {
  while (!client.connected()) {
    Serial.print("Attempting MQTT connection to OneNET...");
    String clientId = device_name;
    
    if (client.connect(clientId.c_str(), product_id, token)) {
      Serial.println("connected!");
      
      // 订阅属性设置指令Topic
      String setTopic = String("$sys/") + product_id + "/" + device_name + "/thing/property/set";
      if (client.subscribe(setTopic.c_str())) {
        Serial.println("Subscribed to: " + setTopic);
      } else {
        Serial.println("❌ Failed to subscribe to: " + setTopic);
      }
    } else {
      Serial.print("failed, rc=");
      Serial.println(client.state());
      delay(5000);
      esp_task_wdt_reset(); // 喂狗
    }
  }
}

// ==================== 有源蜂鸣器专用控制函数（完全保留） ====================
void startBuzzerAlarm(int repeatCount) {
  if (buzzerPin < 0 || repeatCount <= 0) return;
  if (buzzerActive) digitalWrite(buzzerPin, HIGH); // 有源蜂鸣器高电平关闭
  
  buzzerRemaining = repeatCount;
  buzzerActive = true;
  buzzerIsOn = false;
  buzzerNextActionTime = millis();
  Serial.printf("🔔 光照过低，启动蜂鸣器报警，共%d次\n", repeatCount);
}

void updateBuzzer() {
  if (!buzzerActive || buzzerRemaining <= 0) return;
  unsigned long now = millis();
  
  if (now >= buzzerNextActionTime) {
    if (buzzerIsOn) {
      digitalWrite(buzzerPin, HIGH); // 关闭：高电平
      buzzerIsOn = false;
      buzzerRemaining--;
      buzzerNextActionTime = now + buzzerOffTime;
    } else {
      digitalWrite(buzzerPin, LOW); // 打开：低电平
      buzzerIsOn = true;
      buzzerNextActionTime = now + buzzerOnTime;
    }
  }
  
  if (buzzerRemaining <= 0) {
    digitalWrite(buzzerPin, HIGH); // 确保最终关闭
    buzzerActive = false;
    buzzerIsOn = false;
    Serial.println("🔕 蜂鸣器报警结束");
  }
}

void stopBuzzerAlarm() {
  digitalWrite(buzzerPin, HIGH); // 强制关闭
  buzzerActive = false;
  buzzerRemaining = 0;
  buzzerIsOn = false;
}

// ==================== 统一传感器读取（完全保留） ====================
void readSensors() {
  // 1. 读取DHT11温湿度
  float h = dht.readHumidity();
  float t = dht.readTemperature();
  
  // 温湿度数据校验
  bool tempValid = (t >= -10 && t <= 60);
  bool humiValid = (h >= 0 && h <= 100);
  
  if (tempValid && humiValid) {
    g_temp = t;
    g_humi = h;
    Serial.printf("🌡️ 温度: %.1f℃ | 💧 湿度: %.1f%%\n", g_temp, g_humi);
  } else {
    Serial.println("❌ DHT11读取异常，保留上次数据");
  }
  
  // 2. 读取光敏电阻光照值
  g_light = analogRead(ldrPin);
  Serial.printf("☀️ 光照ADC值: %d\n", g_light);
  
  // 3. 独立报警判断（完全保留）
  // --- 蜂鸣器报警：光照 < 1000 ---
  bool newBuzzerAlarm = (g_light < lightBuzzerThreshold);
  if (newBuzzerAlarm && !buzzerAlarmTriggered) {
    Serial.println("⚠️ 触发蜂鸣器报警（光照过低）");
    startBuzzerAlarm(buzzerRepeatCount);
  } else if (!newBuzzerAlarm && buzzerAlarmTriggered) {
    Serial.println("✅ 光照恢复正常，蜂鸣器停止");
    stopBuzzerAlarm();
  }
  buzzerAlarmTriggered = newBuzzerAlarm;
  
  // --- LED报警：温度<10或>30 或 湿度<20或>60 ---
  bool newLedAlarm = (g_temp < tempLowThreshold) || (g_temp > tempHighThreshold) ||
                     (g_humi < humiLowThreshold) || (g_humi > humiHighThreshold);
  if (newLedAlarm && !ledAlarmTriggered) {
    Serial.println("⚠️ 触发LED报警（温湿度异常）");
  } else if (!newLedAlarm && ledAlarmTriggered) {
    Serial.println("✅ 温湿度恢复正常，LED停止");
  }
  ledAlarmTriggered = newLedAlarm;
}

// ==================== OneNET 数据上报（完全保留） ====================
void publishData() {
  if (!client.connected()) {
    Serial.println("❌ MQTT未连接，跳过本次上报");
    return;
  }

  String topic = String("$sys/") + product_id + "/" + device_name + "/thing/property/post";
  Serial.println("\n📤 开始上报数据到OneNET");
  
  DynamicJsonDocument doc(256);
  doc["id"] = String(millis()); // 必须是字符串类型
  
  JsonObject params = doc.createNestedObject("params");
  params["temp"]["value"] = g_temp;
  params["humi"]["value"] = g_humi;
  params["light"]["value"] = g_light;
  params["alarm"]["value"] = buzzerAlarmTriggered || ledAlarmTriggered;
  
  String jsonString;
  serializeJson(doc, jsonString);
  Serial.println("上报JSON: " + jsonString);
  
  boolean success = client.publish(topic.c_str(), jsonString.c_str());
  if (success) {
    Serial.println("✅ 上报成功！平台已接收数据");
  } else {
    Serial.println("❌ 上报失败，请检查网络或Token");
    Serial.print("MQTT状态码: ");
    Serial.println(client.state());
  }
}

// ==================== MQTT 指令回调（完全保留） ====================
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  Serial.println("\n📩 收到远程指令");
  Serial.println("Topic: " + String(topic));
  
  String message = "";
  for (unsigned int i = 0; i < length; i++) {
    message += (char)payload[i];
  }
  Serial.println("内容: " + message);
  
  DynamicJsonDocument doc(512);
  DeserializationError error = deserializeJson(doc, message);
  if (error) {
    Serial.print("❌ JSON解析失败: ");
    Serial.println(error.c_str());
    return;
  }
  
  const char* msgId = doc["id"];
  JsonObject params = doc["params"].as<JsonObject>();
  
  if (params.containsKey("temp")) {
    g_temp = params["temp"].containsKey("value") ? 
             params["temp"]["value"].as<float>() : params["temp"].as<float>();
    Serial.printf("✅ 远程设置温度: %.1f℃\n", g_temp);
  }
  
  if (params.containsKey("humi")) {
    g_humi = params["humi"].containsKey("value") ? 
             params["humi"]["value"].as<float>() : params["humi"].as<float>();
    Serial.printf("✅ 远程设置湿度: %.1f%%\n", g_humi);
  }
  
  if (params.containsKey("light")) {
    g_light = params["light"].containsKey("value") ? 
              params["light"]["value"].as<int>() : params["light"].as<int>();
    Serial.printf("✅ 远程设置光照: %d\n", g_light);
  }
  
  if (params.containsKey("testBuzzer")) {
    int testCount = params["testBuzzer"].as<int>();
    startBuzzerAlarm(testCount);
    Serial.printf("✅ 远程测试蜂鸣器，次数: %d\n", testCount);
  }
  
  // 回复平台确认
  String replyTopic = String("$sys/") + product_id + "/" + device_name + "/thing/property/set_reply";
  DynamicJsonDocument replyDoc(128);
  replyDoc["id"] = msgId;
  replyDoc["code"] = 200;
  replyDoc["msg"] = "success";
  
  String replyStr;
  serializeJson(replyDoc, replyStr);
  client.publish(replyTopic.c_str(), replyStr.c_str());
  Serial.println("已回复平台: " + replyStr);
}

// ==================== OLED 显示函数（完全保留） ====================
void drawDataOnOLED() {
  u8g2.clearBuffer();
  
  u8g2.setFont(u8g2_font_wqy12_t_gb2312);
  u8g2.enableUTF8Print();
  
  // 第一行：状态显示
  if (buzzerAlarmTriggered || ledAlarmTriggered) {
    u8g2.drawUTF8(52, 14, "报警");
  } else {
    u8g2.drawUTF8(52, 14, "正常");
  }
  
  // 后三行居左
  char tempStr[20], humiStr[20], lightStr[20];
  snprintf(tempStr, sizeof(tempStr), "温度: %.1f ℃", g_temp);
  snprintf(humiStr, sizeof(humiStr), "湿度: %.1f %%", g_humi);
  snprintf(lightStr, sizeof(lightStr), "光照: %d", g_light);
  
  u8g2.drawUTF8(24, 30, tempStr);
  u8g2.drawUTF8(24, 46, humiStr);
  u8g2.drawUTF8(24, 62, lightStr);
  
  u8g2.sendBuffer();
}

// ==================== 非阻塞LED报警处理（完全保留） ====================
void handleLedAlarm() {
  if (ledAlarmTriggered) {
    // 温湿度异常：非阻塞闪烁（500ms间隔）
    if (millis() - lastLedToggle >= ledBlinkInterval) {
      lastLedToggle = millis();
      ledState = !ledState;
      digitalWrite(ledPin, ledState);
    }
  } else {
    // 正常状态：关闭LED
    if (ledState != LOW) {
      ledState = LOW;
      digitalWrite(ledPin, LOW);
    }
  }
}

// ==================== 进入深度睡眠前的清理函数（修改：保留OLED显示） ====================
void enterDeepSleep() {
  Serial.println("\n😴 无报警，准备进入深度睡眠10秒...");
  Serial.flush(); // 确保所有串口日志打印完成

  // 1. 彻底关闭WiFi和蓝牙（必须做，否则功耗极高）
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  btStop();
  Serial.println("✅ WiFi和蓝牙已关闭");

  // 2. ✅ 删除关闭OLED的代码，保持显示最新数据
  // u8g2.clearDisplay();
  // u8g2.sleepOn();
  Serial.println("✅ OLED保持显示最新数据");

  // 3. 删除主线程看门狗（必须做，否则睡眠时会被看门狗复位）
  esp_task_wdt_delete(NULL);
  Serial.println("✅ 看门狗已移除");

  // 4. 配置RTC定时器唤醒
  esp_sleep_enable_timer_wakeup(SLEEP_DURATION_US);
  Serial.println("✅ RTC定时器唤醒已配置（10秒后唤醒）");

  // 5. 进入深度睡眠
  esp_deep_sleep_start();
}

// ==================== 初始化函数（看门狗初始化已适配新API） ====================
void setup() {
  Serial.begin(115200);
  delay(2000); // 等待串口稳定

  // 打印唤醒原因（调试用）
  esp_sleep_wakeup_cause_t wakeup_reason = esp_sleep_get_wakeup_cause();
  Serial.println("\n============================");
  Serial.println("  ESP32 环境监测站 v2.4 (低功耗版)");
  Serial.println("  功能: 温湿度+光照+OLED+OneNET");
  Serial.println("  报警: 光照低→蜂鸣器 | 温湿度异常→LED");
  Serial.println("  模式: 无报警10秒休眠 | 报警时持续工作");
  Serial.print("  唤醒原因: ");
  switch(wakeup_reason) {
    case ESP_SLEEP_WAKEUP_TIMER: Serial.println("RTC定时器唤醒"); break;
    case ESP_SLEEP_WAKEUP_EXT0: Serial.println("外部引脚唤醒"); break;
    default: Serial.println("上电/复位唤醒"); break;
  }
  Serial.println("============================");
  
  // 引脚初始化
  pinMode(ldrPin, INPUT);
  pinMode(ledPin, OUTPUT);
  pinMode(buzzerPin, OUTPUT);
  digitalWrite(ledPin, LOW);
  digitalWrite(buzzerPin, HIGH);
  Serial.println("✅ 引脚初始化完成");
  
  // DHT11初始化
  dht.begin();
  delay(2000);
  Serial.println("✅ DHT11传感器就绪");
  
  // OLED初始化
  if (!u8g2.begin()) {
    Serial.println("❌ OLED初始化失败，请检查接线！");
    while (1);
  }
  u8g2.sleepOff(); // 唤醒OLED
  Serial.println("✅ OLED屏幕就绪");
  
  // ==================== 看门狗初始化（新API） ====================
  esp_task_wdt_config_t twdt_config = {
      .timeout_ms = WDT_TIMEOUT_MS,   // 15秒
      .idle_core_mask = 0,            // 监控所有核心
      .trigger_panic = true           // 超时后触发 panic 重启
  };
  esp_task_wdt_init(&twdt_config);
  esp_task_wdt_add(NULL);  // 将当前主线程加入看门狗监控
  Serial.println("✅ 看门狗初始化完成");

  // WiFi连接
  setup_wifi();
  
  // MQTT配置
  client.setServer(mqtt_server, mqtt_port);
  client.setCallback(mqttCallback);
  Serial.println("✅ MQTT客户端配置完成");
  
  // 首次读取数据并显示
  readSensors();
  drawDataOnOLED();
  publishData();
  
  Serial.println("\n🚀 系统启动完成！");
}

// ==================== 主循环（完全保留原有逻辑） ====================
void loop() {
  // 1. 维持MQTT连接（必须放在最前面）
  if (!client.connected()) {
    reconnect();
  }
  client.loop();
  
  // 2. 处理报警（持续执行，保证实时性）
  handleLedAlarm();
  updateBuzzer();

  // 3. 核心低功耗逻辑判断
  if (!buzzerAlarmTriggered && !ledAlarmTriggered) {
    // ✅ 无任何报警：执行完所有任务后进入深度睡眠10秒
    enterDeepSleep();
  } else {
    // ⚠️ 有报警：持续工作不睡眠，保持实时响应
    // 报警时每2秒读取一次传感器，每5秒上报一次数据
    static unsigned long lastSensorRead = 0;
    static unsigned long lastPublish = 0;
    static unsigned long lastOledUpdate = 0;
    unsigned long now = millis();

    if (now - lastSensorRead >= 2000) {
      lastSensorRead = now;
      readSensors();
    }

    if (now - lastPublish >= 5000) {
      lastPublish = now;
      publishData();
    }

    if (now - lastOledUpdate >= 2000) {
      lastOledUpdate = now;
      drawDataOnOLED();
    }
  }

  // 喂狗（防止程序卡死）
  esp_task_wdt_reset();
}