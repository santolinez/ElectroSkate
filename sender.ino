#include <esp_now.h>
#include <WiFi.h>

// Dirección MAC de la ESP32 receptora
uint8_t broadcastAddress[] = {0x20, 0x50, 0x0d, 0xe9, 0x9c, 0x90};

// Debe coincidir exactamente con la estructura del receptor
typedef struct struct_message {
  char a[80];
  int b;
  float c;
  bool d;
} struct_message;

struct_message myData;
esp_now_peer_info_t peerInfo;

bool espNowInitialized = false;
bool peerAdded = false;
bool lastDeliveryOk = false;

// Callback cuando termina el intento de envío (compatible con ESP32 core 3.x y 2.x)
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
void OnDataSent(const wifi_tx_info_t *info, esp_now_send_status_t status) {
#else
void OnDataSent(const uint8_t *mac_addr, esp_now_send_status_t status) {
#endif
  lastDeliveryOk = (status == ESP_NOW_SEND_SUCCESS);
  Serial.print("\r\nLast Packet Send Status:\t");
  Serial.println(lastDeliveryOk ? "Delivery Success" : "Delivery Fail (buscando receptor...)");
}

bool ensurePeerRegistered() {
  if (!espNowInitialized) {
    return false;
  }
  if (peerAdded && esp_now_is_peer_exist(broadcastAddress)) {
    return true;
  }

  memset(&peerInfo, 0, sizeof(peerInfo));
  memcpy(peerInfo.peer_addr, broadcastAddress, 6);
  peerInfo.channel = 0;  // 0 usa el canal Wi-Fi actual; pon el mismo canal (1-13) si usas canal fijo
  peerInfo.encrypt = false;

  esp_err_t addStatus = esp_now_add_peer(&peerInfo);
  if (addStatus == ESP_OK || addStatus == ESP_ERR_ESPNOW_EXIST) {
    peerAdded = true;
    return true;
  }

  peerAdded = false;
  Serial.println("Peer no disponible aún, reintentando...");
  return false;
}

void setup() {
  Serial.begin(115200);
  delay(200);

  WiFi.mode(WIFI_STA);

  if (esp_now_init() == ESP_OK) {
    espNowInitialized = true;
    esp_now_register_send_cb(OnDataSent);
    ensurePeerRegistered();
  } else {
    espNowInitialized = false;
    Serial.println("Error initializing ESP-NOW, se reintentará en loop...");
  }
}

void loop() {
  if (!espNowInitialized) {
    WiFi.mode(WIFI_STA);
    if (esp_now_init() == ESP_OK) {
      espNowInitialized = true;
      esp_now_register_send_cb(OnDataSent);
    } else {
      delay(2000);
      return;
    }
  }

  if (!ensurePeerRegistered()) {
    delay(2000);
    return;
  }

  // Mensaje inequívoco para verificar recepción
  snprintf(myData.a, sizeof(myData.a), "Hola aqui sender, hoy es 1ro de diciembre, ya huele a natilla");
  myData.b = random(1, 20);
  myData.c = 1.2f;
  myData.d = false;

  esp_err_t result = esp_now_send(broadcastAddress, (const uint8_t *)&myData, sizeof(myData));

  if (result == ESP_OK) {
    Serial.println("Sent with success (esperando confirmación de entrega...)");
  } else {
    Serial.println("Error sending the data, reintentando...");
    peerAdded = false;
  }

  delay(2000);
}