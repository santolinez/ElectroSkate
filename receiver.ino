#include <esp_now.h>
#include <WiFi.h>

// Debe coincidir exactamente con la estructura del emisor
typedef struct struct_message {
  char a[80];
  int b;
  float c;
  bool d;
} struct_message;

struct_message incomingReadings;
volatile bool newDataAvailable = false;
int lastPacketLen = 0;

// Callback al recibir datos (compatible con ESP32 core 3.x y 2.x)
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
void OnDataRecv(const esp_now_recv_info_t *recv_info, const uint8_t *incomingData, int len) {
#else
void OnDataRecv(const uint8_t *mac_addr, const uint8_t *incomingData, int len) {
#endif
  if (len <= 0 || len > (int)sizeof(incomingReadings)) {
    return;
  }

  memcpy(&incomingReadings, incomingData, len);
  if (len >= (int)sizeof(incomingReadings.a)) {
    incomingReadings.a[sizeof(incomingReadings.a) - 1] = '\0';
  } else {
    incomingReadings.a[len] = '\0';
  }

  lastPacketLen = len;
  newDataAvailable = true;
}

void setup() {
  Serial.begin(115200);
  delay(200);

  // Modo estación Wi-Fi requerido por ESP-NOW
  WiFi.mode(WIFI_STA);

  // Inicializar ESP-NOW
  if (esp_now_init() != ESP_OK) {
    Serial.println("Error initializing ESP-NOW");
    return;
  }

  // Registrar callback de recepción
  esp_now_register_recv_cb(OnDataRecv);

  Serial.print("Receptor ESP-NOW listo. MAC: ");
  Serial.println(WiFi.macAddress());
  Serial.println("Esperando mensajes del emisor (sin enviar solicitud de conexion)...");
}

void loop() {
  if (newDataAvailable) {
    noInterrupts();
    newDataAvailable = false;
    int len = lastPacketLen;
    struct_message dataCopy = incomingReadings;
    interrupts();

    Serial.println("--- Nuevo mensaje recibido ---");
    Serial.print("Bytes received: ");
    Serial.println(len);
    Serial.print("Mensaje: ");
    Serial.println(dataCopy.a);
    Serial.print("Int: ");
    Serial.println(dataCopy.b);
    Serial.print("Float: ");
    Serial.println(dataCopy.c);
    Serial.print("Bool: ");
    Serial.println(dataCopy.d ? "true" : "false");
    Serial.println();
  }

  delay(20);
}