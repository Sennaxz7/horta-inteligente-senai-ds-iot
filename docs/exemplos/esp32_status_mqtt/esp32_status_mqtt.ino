#include <WiFi.h>
#include <PubSubClient.h>
#include <esp_random.h>
#include <time.h>

constexpr char wifiNome[] = "NOME_DO_WIFI";
constexpr char wifiSenha[] = "SENHA_DO_WIFI";
constexpr char broker[] = "192.168.1.50";
constexpr uint16_t porta = 1884;
constexpr char prefixo[] = "senai/bancada";
constexpr char dispositivoId[] = "COLE_O_UUID_DO_DISPOSITIVO_SIMULADO";

WiFiClient conexao;
PubSubClient mqtt(conexao);
char topico[160];
char clienteId[36];
unsigned long ultimaPublicacao = 0;
bool publicou = false;

void gerarUuid(char (&id)[37]) {
  snprintf(id, sizeof(id), "%08lx-%04lx-4%03lx-8%03lx-%04lx%08lx",
           (unsigned long)esp_random(), (unsigned long)(esp_random() & 0xffff),
           (unsigned long)(esp_random() & 0xfff), (unsigned long)(esp_random() & 0xfff),
           (unsigned long)(esp_random() & 0xffff), (unsigned long)esp_random());
}

void setup() {
  Serial.begin(115200);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(wifiNome, wifiSenha);
  configTime(0, 0, "pool.ntp.org", "time.google.com");

  snprintf(topico, sizeof(topico), "%s/%s/status", prefixo, dispositivoId);
  snprintf(clienteId, sizeof(clienteId), "horta-esp32-%llx",
           (unsigned long long)ESP.getEfuseMac());
  mqtt.setServer(broker, porta);
  mqtt.setBufferSize(512);
}

void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Aguardando Wi-Fi...");
    delay(2000);
    return;
  }

  if (!mqtt.connected()) {
    if (!mqtt.connect(clienteId)) {
      Serial.printf("Falha no broker MQTT. Codigo: %d\n", mqtt.state());
      delay(2000);
      return;
    }
    publicou = false;
    Serial.printf("MQTT conectado. Topico: %s\n", topico);
  }
  mqtt.loop();

  if (publicou && millis() - ultimaPublicacao < 15000) return;
  struct tm horario;
  if (!getLocalTime(&horario, 500)) {
    Serial.println("Aguardando sincronizacao do relogio por NTP...");
    delay(1000);
    return;
  }

  char medidoEm[25];
  strftime(medidoEm, sizeof(medidoEm), "%Y-%m-%dT%H:%M:%SZ", &horario);
  char mensagemId[37];
  gerarUuid(mensagemId);

  char payload[256];
  snprintf(payload, sizeof(payload),
           "{\"versao\":1,\"mensagemId\":\"%s\",\"dispositivoId\":\"%s\","
           "\"medidoEm\":\"%s\",\"simulado\":true,\"estado\":\"ONLINE\"}",
           mensagemId, dispositivoId, medidoEm);

  publicou = mqtt.publish(topico, payload, true);
  ultimaPublicacao = millis();
  Serial.println(publicou ? "ONLINE publicado." : "Falha ao publicar ONLINE.");
  if (!publicou) delay(1000);
}
