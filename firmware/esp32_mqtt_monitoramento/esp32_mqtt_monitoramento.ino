#include <Arduino.h>
#include <WiFi.h>
#include <MQTT.h>
#include <ArduinoJson.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <time.h>

#if !defined(CONFIG_IDF_TARGET_ESP32)
#error "Selecione ESP32 Dev Module: este programa usa GPIO34 e GPIO35 do ESP32 classico."
#endif

#if __has_include("config.local.h")
#include "config.local.h"
#else
#include "config.exemplo.h"
#endif

// Rega de bancada iniciada SOMENTE pelo comando local 'r' no Serial.
// Rele confirmado ativo em LOW, IN1=GPIO26; use COM/NO para a bomba.
// Solo: VCC=3V3, GND=GND, AOUT=D34. Nivel: +=3V3, -=GND, S=D35.
constexpr uint8_t PINO_SOLO = 34;
constexpr uint8_t PINO_NIVEL = 35;
constexpr size_t JANELA = 5;
constexpr float INICIAR_REGA_ADC = 2700.0f;
constexpr float ENCERRAR_REGA_ADC = 2533.0f;
constexpr float RESERVATORIO_BAIXO_ADC = 450.0f;
constexpr uint8_t PINO_RELE = 26;
constexpr uint32_t DURACAO_TESTE_MS = 3000;
constexpr uint32_t INTERVALO_TESTES_MS = 60000;
constexpr size_t CAPACIDADE_FILA = 16;

struct JanelaLeituras {
  uint16_t valores[JANELA] = {};
  size_t quantidade = 0;
  size_t proxima = 0;
  void adicionar(uint16_t valor) {
    valores[proxima] = valor;
    proxima = (proxima + 1) % JANELA;
    if (quantidade < JANELA) quantidade++;
  }
  float mediana() const {
    if (!quantidade) return NAN;
    uint16_t ordenadas[JANELA];
    for (size_t i = 0; i < quantidade; i++) ordenadas[i] = valores[i];
    for (size_t i = 1; i < quantidade; i++) {
      uint16_t valor = ordenadas[i];
      size_t j = i;
      while (j && ordenadas[j - 1] > valor) { ordenadas[j] = ordenadas[j - 1]; j--; }
      ordenadas[j] = valor;
    }
    const size_t meio = quantidade / 2;
    return quantidade % 2 ? ordenadas[meio] : (ordenadas[meio - 1] + ordenadas[meio]) / 2.0f;
  }
};

struct Publicacao { String sufixo; String payload; };
Publicacao fila[CAPACIDADE_FILA];
size_t quantidadeFila = 0;
JanelaLeituras solo, nivel;
WiFiClient transporte;
MQTTClient mqtt(2048);
String topicoBase, topicoStatus, topicoConfig;
String configPendente, ultimaConfigId, ultimaConfigPayload, payloadWill;
char clienteId[48];
uint32_t intervaloMs = 5000;
uint32_t ultimaLeitura = 0, tentativaWifi = 0, tentativaMqtt = 0, ultimoAvisoHora = 0;
bool configurado = false, solicitaRega = false;
bool regando = false, jaRegou = false;
volatile bool tempoRegaEsgotado = false;
esp_timer_handle_t timerRega = nullptr;
uint32_t inicioRega = 0, fimUltimaRega = 0, ultimaProtecao = 0;
String irrigacaoAtual;

void desligarPorTempo(void *) {
  // Executado pela tarefa do timer, mesmo se a rede bloquear o loop.
  digitalWrite(PINO_RELE, HIGH);
  tempoRegaEsgotado = true;
}

bool uuidValido(const char *id) {
  if (!id || strlen(id) != 36) return false;
  for (size_t i = 0; i < 36; i++) {
    if (i == 8 || i == 13 || i == 18 || i == 23) { if (id[i] != '-') return false; }
    else if (!isxdigit(static_cast<unsigned char>(id[i]))) return false;
  }
  return id[14] >= '1' && id[14] <= '8' && strchr("89aAbB", id[19]);
}

bool horaPronta() { return time(nullptr) >= 1704067200; }

void envelope(JsonDocument &documento) {
  uint8_t bytes[16];
  esp_fill_random(bytes, sizeof(bytes));
  bytes[6] = (bytes[6] & 0x0f) | 0x40;
  bytes[8] = (bytes[8] & 0x3f) | 0x80;
  char id[37];
  snprintf(id, sizeof(id), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
    bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7],
    bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
  time_t agora = time(nullptr);
  struct tm utc;
  gmtime_r(&agora, &utc);
  char horario[25];
  strftime(horario, sizeof(horario), "%Y-%m-%dT%H:%M:%SZ", &utc);
  documento["versao"] = 1;
  documento["mensagemId"] = id;
  documento["dispositivoId"] = DISPOSITIVO_ID;
  documento["medidoEm"] = horario;
  documento["simulado"] = false;
}

String criarStatus(const char *estado) {
  JsonDocument documento;
  envelope(documento);
  documento["estado"] = estado;
  String texto;
  serializeJson(documento, texto);
  return texto;
}

void removerDaFila(size_t indice) {
  for (size_t i = indice + 1; i < quantidadeFila; i++) fila[i - 1] = fila[i];
  fila[--quantidadeFila] = Publicacao{};
}

void enfileirar(const char *sufixo, const String &payload) {
  if (quantidadeFila == CAPACIDADE_FILA) {
    size_t descartavel = CAPACIDADE_FILA;
    for (size_t i = 0; i < quantidadeFila; i++) {
      if (fila[i].sufixo == "sensores") { descartavel = i; break; }
    }
    if (descartavel == CAPACIDADE_FILA) {
      Serial.println("Fila cheia de ACKs: nova mensagem descartada. Consulte a configuracao na API.");
      return;
    }
    removerDaFila(descartavel);
    Serial.println("Fila cheia: leitura mais antiga descartada.");
  }
  fila[quantidadeFila++] = Publicacao{String(sufixo), payload};
}

void publicarEventoRega(const char *tipo, bool falha = false, const char *motivo = nullptr) {
  JsonDocument documento;
  envelope(documento);
  documento["zonaId"] = ZONA_ID;
  documento["tipo"] = tipo;
  documento["irrigacaoId"] = irrigacaoAtual;
  if (!strcmp(tipo, "IRRIGACAO_FINALIZADA")) {
    // O corte do timer pode ocorrer antes do processamento deste registro.
    documento["duracaoSegundos"] = min(millis() - inicioRega, DURACAO_TESTE_MS) / 1000.0f;
    documento["resultado"] = falha ? "FALHA" : "CONCLUIDA";
    if (falha && motivo) documento["motivoFalha"] = motivo;
  }
  String texto;
  serializeJson(documento, texto);
  enfileirar("eventos", texto);
}

void finalizarRega(bool falha = false, const char *motivo = nullptr) {
  digitalWrite(PINO_RELE, HIGH);
  if (!regando) return;
  esp_timer_stop(timerRega);
  regando = false;
  fimUltimaRega = millis();
  publicarEventoRega("IRRIGACAO_FINALIZADA", falha, motivo);
  Serial.println(falha ? "Bomba desligada por bloqueio; fim na fila." : "Bomba desligada; fim da rega na fila.");
}

void iniciarRegaTeste() {
  if (regando) return;
  if (!timerRega || !horaPronta() || !mqtt.connected() ||
      WiFi.status() != WL_CONNECTED || quantidadeFila > CAPACIDADE_FILA - 2 ||
      nivel.quantidade < JANELA || millis() - ultimaLeitura > 6000 ||
      nivel.mediana() <= RESERVATORIO_BAIXO_ADC ||
      analogRead(PINO_NIVEL) <= RESERVATORIO_BAIXO_ADC) {
    Serial.println("Rega bloqueada: confira agua (>450 ADC), 5 amostras recentes, rede, NTP e fila.");
    return;
  }
  if (jaRegou && millis() - fimUltimaRega < INTERVALO_TESTES_MS) {
    Serial.println("Aguarde 60 segundos entre testes de rega.");
    return;
  }
  JsonDocument identidade;
  envelope(identidade);
  irrigacaoAtual = identidade["mensagemId"].as<String>();
  inicioRega = millis();
  tempoRegaEsgotado = false;
  // Arma o corte antes de energizar a bomba; falha do timer impede a partida.
  if (esp_timer_start_once(timerRega, DURACAO_TESTE_MS * 1000ULL) != ESP_OK) {
    Serial.println("Rega bloqueada: falha ao armar timer.");
    return;
  }
  regando = true;
  jaRegou = true;
  digitalWrite(PINO_RELE, LOW);
  publicarEventoRega("IRRIGACAO_INICIADA");
  Serial.println("Bomba ligada por ate 3 segundos. Envie p para parar.");
}

void controlarRega() {
  if (regando) {
    if (tempoRegaEsgotado) finalizarRega();
    else if (WiFi.status() != WL_CONNECTED) finalizarRega(true, "Wi-Fi desconectado");
    else if (millis() - ultimaProtecao >= 50) {
      ultimaProtecao = millis();
      if (analogRead(PINO_NIVEL) <= RESERVATORIO_BAIXO_ADC)
        finalizarRega(true, "Reservatorio baixo durante a rega");
    }
  }
  while (Serial.available()) {
    const char comando = Serial.read();
    if (comando == 'p' || comando == 'P') finalizarRega();
    else if (comando == 'r' || comando == 'R') iniciarRegaTeste();
  }
}

void enviarUmaPendente() {
  if (!mqtt.connected() || !quantidadeFila) return;
  size_t indice = 0;
  // ACKs de configuracao nao ficam presos atras de leituras durante reconexao.
  for (size_t i = 0; i < quantidadeFila; i++) {
    if (fila[i].sufixo == "config/ack") { indice = i; break; }
  }
  const String topico = topicoBase + "/" + fila[indice].sufixo;
  if (mqtt.publish(topico, fila[indice].payload, false, 1)) {
    Serial.println("Broker confirmou QoS 1: " + topico);
    Serial.println(fila[indice].payload);
    removerDaFila(indice);
  } else {
    // Mantem exatamente o JSON, UUID e horario para o reenvio e deduplicacao.
    transporte.stop();
    Serial.println("Publicacao sem confirmacao; mensagem mantida para reenviar.");
  }
}

void receberMensagem(String &topico, String &payload) {
  // Nao publicar dentro do callback: a biblioteca pode chama-lo aguardando PUBACK.
  if (topico != topicoConfig) return;
  if (payload.length() > 1800 || configPendente.length()) {
    Serial.println("Configuracao descartada: grande demais ou outra ainda pendente.");
    return;
  }
  configPendente = payload;
}

bool camposConfigValidos(JsonDocument &documento) {
  const char *permitidos[] = {"versao", "configuracaoId", "dispositivoId", "zonaId", "modo",
    "intervaloLeituraSegundos", "automacaoHabilitada", "calibracaoReservatorio"};
  bool temCalibracao = false, temModo = false;
  for (JsonPair campo : documento.as<JsonObject>()) {
    bool permitido = false;
    for (const char *nome : permitidos) if (!strcmp(campo.key().c_str(), nome)) permitido = true;
    if (!permitido) return false;
    if (!strcmp(campo.key().c_str(), "calibracaoReservatorio")) temCalibracao = true;
    if (!strcmp(campo.key().c_str(), "modo")) temModo = true;
  }
  return documento["versao"].is<int>() && documento["versao"].as<int>() == 1 &&
    documento["intervaloLeituraSegundos"].is<int>() &&
    documento["intervaloLeituraSegundos"].as<int>() >= 2 &&
    documento["intervaloLeituraSegundos"].as<int>() <= 86400 &&
    documento["automacaoHabilitada"].is<bool>() && !documento["automacaoHabilitada"].as<bool>() &&
    temCalibracao && documento["calibracaoReservatorio"].isNull() &&
    (!temModo || (documento["modo"].is<const char *>() &&
      !strcmp(documento["modo"].as<const char *>(), "MONITORAMENTO")));
}

void aplicarConfiguracaoPendente() {
  if (configPendente.isEmpty()) return;
  const String payload = configPendente;
  configPendente = "";
  JsonDocument documento;
  if (deserializeJson(documento, payload) || !documento.is<JsonObject>()) {
    Serial.println("Configuracao ignorada: JSON invalido.");
    return;
  }
  const char *id = documento["configuracaoId"] | "";
  if (!uuidValido(id) || strcmp(documento["dispositivoId"] | "", DISPOSITIVO_ID) ||
      strcmp(documento["zonaId"] | "", ZONA_ID)) {
    Serial.println("Configuracao ignorada: IDs invalidos ou de outro dispositivo/zona.");
    return;
  }
  bool aplicada = camposConfigValidos(documento);
  if (ultimaConfigId == id && ultimaConfigPayload != payload) aplicada = false;
  if (aplicada && ultimaConfigId != id) {
    intervaloMs = documento["intervaloLeituraSegundos"].as<uint32_t>() * 1000UL;
    ultimaConfigId = id;
    ultimaConfigPayload = payload;
  }
  JsonDocument ack;
  envelope(ack);
  ack["zonaId"] = ZONA_ID;
  ack["configuracaoId"] = id;
  ack["aplicada"] = aplicada;
  String texto;
  serializeJson(ack, texto);
  enfileirar("config/ack", texto);
  Serial.println(aplicada ? "Configuracao de monitoramento aplicada; ACK na fila."
    : "Configuracao recusada; configuracao anterior preservada e ACK negativo na fila.");
}

void lerSensores() {
  const uint16_t brutoSolo = analogRead(PINO_SOLO);
  const uint16_t brutoNivel = analogRead(PINO_NIVEL);
  solo.adicionar(brutoSolo);
  nivel.adicionar(brutoNivel);
  const float medianaSolo = solo.mediana(), medianaNivel = nivel.mediana();
  if (solo.quantidade == JANELA) {
    if (medianaSolo > INICIAR_REGA_ADC) solicitaRega = true;
    else if (medianaSolo <= ENCERRAR_REGA_ADC) solicitaRega = false;
  }
  Serial.printf("Solo: %u ADC, mediana %.1f | Nivel: %u ADC, mediana %.1f\n",
    brutoSolo, medianaSolo, brutoNivel, medianaNivel);
  Serial.printf("Diagnostico: %s; reservatorio %s. Rega somente por comando Serial r.\n",
    solo.quantidade < JANELA ? "aguardando 5 amostras do solo" : solicitaRega ? "solo solicita rega" : "solo sem solicitacao",
    medianaNivel <= RESERVATORIO_BAIXO_ADC ? "BAIXO" : "ADEQUADO");
  if (!horaPronta()) { Serial.println("Leitura somente no Serial: aguardando horario NTP."); return; }
  JsonDocument documento;
  envelope(documento);
  documento["zonaId"] = ZONA_ID;
  documento["umidadeSoloBruta"] = brutoSolo;
  documento["nivelAguaBruto"] = brutoNivel;
  const float indice = (brutoSolo - SOLO_SECO_ADC) / (SOLO_MOLHADO_ADC - SOLO_SECO_ADC) * 100.0f;
  if (isfinite(indice) && indice >= 0 && indice <= 100) documento["umidadeSoloPercentual"] = roundf(indice * 100) / 100;
  else documento["umidadeSoloPercentual"] = nullptr;
  String texto;
  serializeJson(documento, texto);
  enfileirar("sensores", texto);
}

void manterConexoes() {
  const uint32_t agora = millis();
  if (WiFi.status() != WL_CONNECTED) {
    if (agora - tentativaWifi >= 10000) {
      tentativaWifi = agora;
      Serial.println("Aguardando Wi-Fi; nova tentativa de conexao.");
      WiFi.reconnect();
    }
    return;
  }
  if (!horaPronta()) {
    if (agora - ultimoAvisoHora >= 10000) {
      ultimoAvisoHora = agora;
      Serial.println("Wi-Fi conectado. Aguardando horario NTP antes do MQTT.");
    }
    return;
  }
  if (mqtt.connected() || agora - tentativaMqtt < 5000) return;
  tentativaMqtt = agora;
  payloadWill = criarStatus("OFFLINE");
  mqtt.setWill(topicoStatus.c_str(), payloadWill.c_str(), true, 1);
  if (!mqtt.connect(clienteId)) {
    Serial.printf("Falha MQTT: erro %d, retorno %d.\n", mqtt.lastError(), mqtt.returnCode());
    return;
  }
  if (!mqtt.subscribe(topicoConfig, 1) || !mqtt.publish(topicoStatus, criarStatus("ONLINE"), true, 1)) {
    transporte.stop();
    Serial.println("Assinatura ou publicacao ONLINE falhou. Nova tentativa em 5 s.");
    return;
  }
  Serial.println("MQTT conectado e ONLINE enviado. Confira persistencia na API.");
  Serial.println("Assinando configuracoes: " + topicoConfig);
  Serial.println("Publicando sensores: " + topicoBase + "/sensores");
}

void setup() {
  digitalWrite(PINO_RELE, HIGH);
  pinMode(PINO_RELE, OUTPUT);
  Serial.begin(115200);
  delay(1000);
  Serial.println("ESP32 MQTT - sensores reais. r: rega de 3s; p: parar. Intervalo minimo: 60s.");
  esp_timer_create_args_t argumentosTimer = {};
  argumentosTimer.callback = desligarPorTempo;
  argumentosTimer.name = "corte_bomba";
  if (esp_timer_create(&argumentosTimer, &timerRega) != ESP_OK) {
    timerRega = nullptr;
    Serial.println("Timer indisponivel: acionamento da bomba bloqueado.");
  }
  configurado = uuidValido(DISPOSITIVO_ID) && uuidValido(ZONA_ID) &&
    strcmp(WIFI_NOME, "NOME_DO_WIFI_2_4_GHZ") && strlen(WIFI_NOME) &&
    strlen(MQTT_PREFIXO) <= 150 && strlen(MQTT_PREFIXO) &&
    MQTT_PREFIXO[strlen(MQTT_PREFIXO) - 1] != '/' &&
    SOLO_SECO_ADC >= 0 && SOLO_SECO_ADC <= 4095 && SOLO_MOLHADO_ADC >= 0 &&
    SOLO_MOLHADO_ADC <= 4095 && SOLO_SECO_ADC != SOLO_MOLHADO_ADC;
  if (!configurado) {
    Serial.println("Preencha config.local.h com Wi-Fi, UUID do dispositivo FISICO e UUID da zona.");
    return;
  }
  analogReadResolution(12);
  analogSetPinAttenuation(PINO_SOLO, ADC_11db);
  analogSetPinAttenuation(PINO_NIVEL, ADC_11db);
  pinMode(PINO_SOLO, INPUT);
  pinMode(PINO_NIVEL, INPUT);
  topicoBase = String(MQTT_PREFIXO) + "/" + DISPOSITIVO_ID;
  topicoStatus = topicoBase + "/status";
  topicoConfig = topicoBase + "/config";
  snprintf(clienteId, sizeof(clienteId), "horta-monitor-%llx", (unsigned long long)ESP.getEfuseMac());
  transporte.setConnectionTimeout(3000);
  mqtt.begin(MQTT_HOST, MQTT_PORTA, transporte);
  mqtt.setOptions(30, true, 1500);
  mqtt.onMessage(receberMensagem);
  mqtt.dropOverflow(true);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_NOME, WIFI_SENHA);
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  ultimaLeitura = millis() - intervaloMs;
  tentativaMqtt = millis() - 5000;
}

void loop() {
  if (!configurado) { delay(1000); return; }
  controlarRega();
  // Durante o pulso, evita chamadas de rede que podem bloquear. O timer corta
  // independentemente do loop. Inicio/fim sao enviados em seguida, com QoS 1.
  if (regando) { delay(2); return; }
  manterConexoes();
  if (mqtt.connected()) mqtt.loop();
  aplicarConfiguracaoPendente();
  const uint32_t agora = millis();
  if (agora - ultimaLeitura >= intervaloMs) { ultimaLeitura = agora; lerSensores(); }
  enviarUmaPendente();
  delay(2);
}
