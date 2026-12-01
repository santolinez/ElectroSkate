#include <esp_now.h>
#include <WiFi.h>
#include <Wire.h>
#include <Adafruit_Sensor.h>
#include <Adafruit_BME280.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// ============================================================================
// QUE TENER EN CUENTA AL ENVIAR INFORMACION POR ESP-NOW:
// 1. Tamano maximo: un paquete ESP-NOW soporta hasta 250 bytes de payload.
//    Si envias estructuras grandes, archivos o muchos datos, dividelos en bloques
//    o usa campos compactos (uint8_t, int16_t, float solo cuando haga falta).
// 2. Alineacion y padding de struct: ambos lados deben usar exactamente la
//    misma definicion de struct (mismo orden y tipo de variables). Usar
//    __attribute__((packed)) evita diferencias de relleno (padding) entre
//    compiladores o arquitecturas.
// 3. Cadenas de texto (char[]): siempre reserva espacio suficiente para el
//    caracter nulo '\0' y usa snprintf(..., sizeof(campo), ...) para evitar
//    desbordamientos de memoria (buffer overflow).
// 4. Multiples formatos / pesos distintos: incluye un campo 'msgType' (y 'payloadLen')
//    para identificar si el paquete es telemetria, texto/comando o un bloque
//    binario/de bits, y valida siempre 'len' antes de copiar memoria.
// 5. Canal Wi-Fi y MAC: ambas ESP32 deben estar en el mismo canal Wi-Fi (1-13)
//    y tener registrada la MAC correcta de la placa opuesta (no uses FF:FF:...
//    si buscas comunicacion directa entre dos nodos concretos).
// 6. No bloquear con delay() largo ni while(1): en modo autonomo (solo 5V y GND)
//    sin PC, un bucle infinito o un delay largo impide reaccionar a tiempo.
//    Usa millis() para temporizar y reintenta en silencio si un periferico tarda.
// 7. Callbacks cortos: OnDataRecv y OnDataSent corren en contexto de sistema/Wi-Fi.
//    Copia los datos rapido y procesa/dibuja en loop() para no saturar la pila.
// ============================================================================

#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_ADDR 0x3C
#define BME_ADDR 0x76
#define SEND_INTERVAL_MS 10000UL

// Reemplaza por la direccion MAC real de la OTRA ESP32 (en modo STA)
uint8_t peerMacAddress[] = {0x24, 0x6F, 0x28, 0xAA, 0xBB, 0xCC};
// uint8_t broadcastAddress[] = {0x20, 0x50, 0x0d, 0xe9, 0x9c, 0x90};
// uint8_t broadcastAddress[] = {0xc8, 0x85, 0x41, 0x2a, 0x0b, 0x30};

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
Adafruit_BME280 bme;
esp_now_peer_info_t peerInfo;

// Tipos de mensaje para soportar distintos formatos y tamanos dentro de <= 250 bytes
enum MsgType : uint8_t {
  MSG_TELEMETRY = 1,  // Lecturas BME280 + estado
  MSG_TEXT_CMD  = 2,  // Mensaje de texto corto / comando
  MSG_RAW_BITS  = 3   // Carga util binaria / bits / bytes arbitrarios (hasta 180 bytes)
};

// Trama unificada empaquetada (cabe holgadamente en el limite de 250 bytes de ESP-NOW)
typedef struct __attribute__((packed)) {
  uint8_t msgType;      // Identifica el formato del mensaje (MsgType)
  uint8_t payloadLen;   // Cantidad de bytes validos usados en 'raw' o longitud de texto
  uint32_t seq;         // Numero de secuencia para detectar paquetes perdidos/orden
  float temp;           // Temperatura en °C (para MSG_TELEMETRY)
  float hum;            // Humedad en % (para MSG_TELEMETRY)
  float pres;           // Presion en hPa (para MSG_TELEMETRY)
  char text[48];        // Texto corto con terminador '\0' (para MSG_TEXT_CMD)
  uint8_t raw[160];     // Buffer generico para bytes, bits empaquetados o tramas variables
} espnow_packet_t;

espnow_packet_t txPacket;
espnow_packet_t rxPacket;

volatile bool newRxFlag = false;
volatile int lastRxLen = 0;

bool bmeReady = false;
bool oledReady = false;
bool espNowReady = false;
bool peerReady = false;

String lastSendStatus = "Esperando envio...";
float incomingTemp = 0.0f;
float incomingHum = 0.0f;
float incomingPres = 0.0f;
String incomingText = "";
uint8_t incomingRawLen = 0;
uint32_t txSeq = 0;
unsigned long lastSendMillis = 0;

// Callback cuando termina una transmision (compatible con ESP32 core 3.x y 2.x)
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
void OnDataSent(const wifi_tx_info_t *info, esp_now_send_status_t status) {
#else
void OnDataSent(const uint8_t *mac_addr, esp_now_send_status_t status) {
#endif
  bool ok = (status == ESP_NOW_SEND_SUCCESS);
  lastSendStatus = ok ? "Delivery Success :)" : "Delivery Fail :(";
  Serial.print("\r\nLast Packet Send Status:\t");
  Serial.println(ok ? "Delivery Success" : "Delivery Fail");
}

// Callback cuando llega un paquete ESP-NOW
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
void OnDataRecv(const esp_now_recv_info_t *recv_info, const uint8_t *incomingData, int len) {
#else
void OnDataRecv(const uint8_t *mac_addr, const uint8_t *incomingData, int len) {
#endif
  // Verifica que el tamano recibido no exceda el limite ESP-NOW (250 bytes) ni la struct
  if (len <= 0 || len > 250 || len > (int)sizeof(espnow_packet_t)) {
    return;
  }

  memset(&rxPacket, 0, sizeof(rxPacket));
  memcpy(&rxPacket, incomingData, len);

  // Asegura terminacion segura de cadena si el mensaje es de texto
  rxPacket.text[sizeof(rxPacket.text) - 1] = '\0';

  lastRxLen = len;
  newRxFlag = true;
}

bool ensurePeer() {
  if (!espNowReady) return false;
  if (peerReady && esp_now_is_peer_exist(peerMacAddress)) return true;

  memset(&peerInfo, 0, sizeof(peerInfo));
  memcpy(peerInfo.peer_addr, peerMacAddress, 6);
  peerInfo.channel = 0;    // 0 usa el canal actual; fija el mismo numero (1-13) en ambos lados si hay interferencia
  peerInfo.encrypt = false;

  esp_err_t err = esp_now_add_peer(&peerInfo);
  if (err == ESP_OK || err == ESP_ERR_ESPNOW_EXIST) {
    peerReady = true;
    return true;
  }

  peerReady = false;
  return false;
}

void initPeripheralsNonBlocking() {
  if (!bmeReady) {
    bmeReady = bme.begin(BME_ADDR);
    if (!bmeReady) {
      Serial.println("BME280 no detectado aun, se reintentara...");
    }
  }

  if (!oledReady) {
    oledReady = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
    if (!oledReady) {
      Serial.println(F("SSD1306 no detectado aun, se reintentara..."));
    } else {
      display.clearDisplay();
      display.display();
    }
  }
}

void initEspNowNonBlocking() {
  if (!espNowReady) {
    WiFi.mode(WIFI_STA);
    if (esp_now_init() == ESP_OK) {
      espNowReady = true;
      esp_now_register_send_cb(OnDataSent);
      esp_now_register_recv_cb(OnDataRecv);
      Serial.print("ESP32 lista. MAC STA: ");
      Serial.println(WiFi.macAddress());
    } else {
      Serial.println("Error inicializando ESP-NOW, reintentando...");
      return;
    }
  }

  ensurePeer();
}

// Envio 1: telemetria BME280
void sendTelemetryPacket() {
  if (!espNowReady || !ensurePeer()) return;

  float t = bmeReady ? bme.readTemperature() : NAN;
  float h = bmeReady ? bme.readHumidity() : NAN;
  float p = bmeReady ? (bme.readPressure() / 100.0F) : NAN;

  memset(&txPacket, 0, sizeof(txPacket));
  txPacket.msgType = MSG_TELEMETRY;
  txPacket.seq = ++txSeq;
  txPacket.temp = t;
  txPacket.hum = h;
  txPacket.pres = p;
  txPacket.payloadLen = sizeof(float) * 3;

  // Envia solo la parte util de la estructura para ahorrar bytes y tiempo en el aire
  size_t bytesToSend = offsetof(espnow_packet_t, text);
  esp_err_t res = esp_now_send(peerMacAddress, (const uint8_t *)&txPacket, bytesToSend);
  Serial.println(res == ESP_OK ? "Telemetria encolada para envio" : "Error al enviar telemetria");
}

// Envio 2: ejemplo de mensaje de texto o comando
void sendTextMessage(const char *msg) {
  if (!espNowReady || !ensurePeer()) return;

  memset(&txPacket, 0, sizeof(txPacket));
  txPacket.msgType = MSG_TEXT_CMD;
  txPacket.seq = ++txSeq;
  snprintf(txPacket.text, sizeof(txPacket.text), "%s", msg);
  txPacket.payloadLen = strlen(txPacket.text);

  size_t bytesToSend = offsetof(espnow_packet_t, raw);
  esp_now_send(peerMacAddress, (const uint8_t *)&txPacket, bytesToSend);
}

// Envio 3: ejemplo de carga util variable en bytes/bits (hasta sizeof(txPacket.raw))
void sendRawBytes(const uint8_t *data, size_t len) {
  if (!espNowReady || !ensurePeer() || data == nullptr || len == 0) return;
  if (len > sizeof(txPacket.raw)) {
    len = sizeof(txPacket.raw);
  }

  memset(&txPacket, 0, sizeof(txPacket));
  txPacket.msgType = MSG_RAW_BITS;
  txPacket.seq = ++txSeq;
  txPacket.payloadLen = (uint8_t)len;
  memcpy(txPacket.raw, data, len);

  size_t bytesToSend = offsetof(espnow_packet_t, raw) + len;
  esp_now_send(peerMacAddress, (const uint8_t *)&txPacket, bytesToSend);
}

void processIncomingPacket() {
  if (!newRxFlag) return;

  noInterrupts();
  newRxFlag = false;
  int len = lastRxLen;
  espnow_packet_t localCopy = rxPacket;
  interrupts();

  Serial.println("--- Paquete ESP-NOW recibido ---");
  Serial.print("Bytes recibidos: ");
  Serial.print(len);
  Serial.print(" | Seq: ");
  Serial.print(localCopy.seq);
  Serial.print(" | Tipo: ");
  Serial.println(localCopy.msgType);

  if (localCopy.msgType == MSG_TELEMETRY) {
    incomingTemp = localCopy.temp;
    incomingHum = localCopy.hum;
    incomingPres = localCopy.pres;
    Serial.printf("Temp: %.2f C | Hum: %.2f %% | Pres: %.2f hPa\n", incomingTemp, incomingHum, incomingPres);
  } else if (localCopy.msgType == MSG_TEXT_CMD) {
    incomingText = String(localCopy.text);
    Serial.print("Texto: ");
    Serial.println(incomingText);
  } else if (localCopy.msgType == MSG_RAW_BITS) {
    incomingRawLen = localCopy.payloadLen;
    Serial.print("Raw/Bits (bytes): ");
    Serial.println(incomingRawLen);
  }
}

void updateDisplay() {
  if (!oledReady) return;

  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  display.println("ESP-NOW BIDIRECCIONAL");

  display.setCursor(0, 14);
  display.print("T:");
  display.print(incomingTemp, 1);
  display.print("C H:");
  display.print(incomingHum, 0);
  display.print("%");

  display.setCursor(0, 26);
  display.print("P:");
  display.print(incomingPres, 0);
  display.print("hPa");

  display.setCursor(0, 38);
  if (incomingText.length() > 0) {
    display.print("Rx:");
    display.println(incomingText.substring(0, 18));
  } else {
    display.print("RxBytes:");
    display.println(incomingRawLen);
  }

  display.setCursor(0, 54);
  display.print(lastSendStatus);
  display.display();
}

void setup() {
  Serial.begin(115200);
  delay(150);

  // Inicia bus I2C antes de tocar BME280 y OLED
  Wire.begin();
  initPeripheralsNonBlocking();
  initEspNowNonBlocking();

  lastSendMillis = millis() - SEND_INTERVAL_MS;
}

void loop() {
  // Mantiene ESP-NOW y perifericos activos sin bloquear si algo aun no responde
  initPeripheralsNonBlocking();
  initEspNowNonBlocking();

  // Procesa cualquier dato entrante de forma inmediata
  processIncomingPacket();

  // Envio periodico sin bloquear el resto del bucle
  unsigned long now = millis();
  if (now - lastSendMillis >= SEND_INTERVAL_MS) {
    lastSendMillis = now;
    sendTelemetryPacket();
    updateDisplay();
  }

  delay(10);
}