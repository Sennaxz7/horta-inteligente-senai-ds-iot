#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <MQTT.h>
#include <ArduinoJson.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <driver/gpio.h>
#include <time.h>

#if !defined(CONFIG_IDF_TARGET_ESP32)
#error "Selecione ESP32 Dev Module: este programa usa GPIO34 e GPIO35 do ESP32 classico."
#endif

#if __has_include("config.local.h")
#include "config.local.h"
#else
#include "config.exemplo.h"
#endif

// Rega automatica local pela umidade do solo, ou pulso manual pelo Serial.
// Rele confirmado ativo em LOW, IN1=GPIO26; use COM/NO para a bomba.
// Solo: VCC=3V3, GND=GND, AOUT=D34. Nivel: +=3V3, -=GND, S=D35.
constexpr uint8_t PINO_SOLO = 34;
constexpr uint8_t PINO_NIVEL = 35;
constexpr size_t JANELA = 5;
constexpr float INICIAR_REGA_ADC = 2700.0f;
constexpr float ENCERRAR_REGA_ADC = 2533.0f;
constexpr float RESERVATORIO_BAIXO_ADC = 450.0f;
constexpr gpio_num_t PINO_RELE = GPIO_NUM_26;
constexpr uint32_t DURACAO_TESTE_MS = 3000;
constexpr uint32_t DURACAO_BOTAO_MS = 1000;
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
WiFiClient transportePublico;
WiFiClientSecure transportePrivado;
#ifdef HORTA_MQTT_PRIVADO
Client &transporte = transportePrivado;
#else
Client &transporte = transportePublico;
#endif
Preferences memoriaRega;
bool memoriaRegaPronta = false;
MQTTClient mqtt(2048);
String topicoBase, topicoStatus, topicoConfig;
String topicoRega, pedidoPendente;
String configPendente, ultimaConfigId, ultimaConfigPayload, payloadWill;
char clienteId[48];
uint32_t intervaloMs = 5000;
uint32_t ultimaLeitura = 0, tentativaWifi = 0, tentativaMqtt = 0, ultimoAvisoHora = 0;
bool configurado = false, solicitaRega = false;
bool regaAutomaticaHabilitada = true;
bool regando = false, jaRegou = false;
uint32_t duracaoPulsoMs = DURACAO_TESTE_MS;
volatile bool tempoRegaEsgotado = false;
esp_timer_handle_t timerRega = nullptr;
uint32_t inicioRega = 0, fimUltimaRega = 0, ultimaProtecao = 0;
String irrigacaoAtual;

void desligarPorTempo(void *) {
  // Executado pela tarefa do timer, mesmo se a rede bloquear o loop.
  gpio_set_level(PINO_RELE, 1);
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

void rejeitarPedido(const char *id, const char *motivo) {
  if (!id) return;
  JsonDocument resposta;
  resposta["id"] = id;
  resposta["zonaId"] = ZONA_ID;
  resposta["motivo"] = motivo;
  String texto;
  serializeJson(resposta, texto);
  enfileirar("rega/bloqueada", texto);
}

void publicarEventoRega(const char *tipo, bool falha = false, const char *motivo = nullptr) {
  JsonDocument documento;
  envelope(documento);
  documento["zonaId"] = ZONA_ID;
  documento["tipo"] = tipo;
  documento["irrigacaoId"] = irrigacaoAtual;
  if (!strcmp(tipo, "IRRIGACAO_FINALIZADA")) {
    // O corte do timer pode ocorrer antes do processamento deste registro.
    documento["duracaoSegundos"] = min(millis() - inicioRega, duracaoPulsoMs) / 1000.0f;
    documento["resultado"] = falha ? "FALHA" : "CONCLUIDA";
    if (falha && motivo) documento["motivoFalha"] = motivo;
  }
  String texto;
  serializeJson(documento, texto);
  enfileirar("eventos", texto);
}

void finalizarRega(bool falha = false, const char *motivo = nullptr) {
  gpio_set_level(PINO_RELE, 1);
  if (!regando) return;
  esp_timer_stop(timerRega);
  regando = false;
  fimUltimaRega = millis();
  publicarEventoRega("IRRIGACAO_FINALIZADA", falha, motivo);
  Serial.println(falha ? "Bomba desligada por bloqueio; fim na fila." : "Bomba desligada; fim da rega na fila.");
}

void iniciarRega(bool automatica, const char *pedidoId) {
  if (regando) {
    rejeitarPedido(pedidoId, "Já existe uma rega em andamento.");
    return;
  }
  if (jaRegou && millis() - fimUltimaRega < INTERVALO_TESTES_MS) {
    if (!automatica) Serial.println("Aguarde 60 segundos entre pulsos de rega.");
    rejeitarPedido(pedidoId, "Aguarde o intervalo mínimo entre regas.");
    return;
  }
  if (!timerRega || !horaPronta() || !mqtt.connected() ||
      WiFi.status() != WL_CONNECTED || quantidadeFila > CAPACIDADE_FILA - 2 ||
      nivel.quantidade < JANELA || millis() - ultimaLeitura > 6000 ||
      nivel.mediana() <= RESERVATORIO_BAIXO_ADC ||
      analogRead(PINO_NIVEL) <= RESERVATORIO_BAIXO_ADC) {
    Serial.println("Rega bloqueada: confira agua (>450 ADC), 5 amostras recentes, rede, NTP e fila.");
    rejeitarPedido(pedidoId, "Confira o reservatório, as leituras recentes e a conexão MQTT.");
    return;
  }
  JsonDocument identidade;
  envelope(identidade);
  irrigacaoAtual = pedidoId ? String(pedidoId) : identidade["mensagemId"].as<String>();
  inicioRega = millis();
  tempoRegaEsgotado = false;
  duracaoPulsoMs = pedidoId ? DURACAO_BOTAO_MS : DURACAO_TESTE_MS;
  // Arma o corte antes de energizar a bomba; falha do timer impede a partida.
  if (esp_timer_start_once(timerRega, duracaoPulsoMs * 1000ULL) != ESP_OK) {
    Serial.println("Rega bloqueada: falha ao armar timer.");
    rejeitarPedido(pedidoId, "Falha ao armar o temporizador.");
    return;
  }
  regando = true;
  jaRegou = true;
  gpio_set_level(PINO_RELE, 0);
  publicarEventoRega("IRRIGACAO_INICIADA");
  Serial.printf("Rega %s iniciada por ate %lu ms.\n", automatica ? "automatica" : "manual",
    static_cast<unsigned long>(duracaoPulsoMs));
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
    if (comando == 'p' || comando == 'P') {
      regaAutomaticaHabilitada = false;
      finalizarRega();
      Serial.println("Rega automatica pausada. Envie a para retomar.");
    } else if (comando == 'a' || comando == 'A') {
      regaAutomaticaHabilitada = true;
      Serial.println("Rega automatica habilitada. Aguardando a proxima leitura.");
    } else if (comando == 'r' || comando == 'R') {
      iniciarRega(false, nullptr);
    }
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
#ifdef HORTA_MQTT_PRIVADO
  if (topico == topicoRega) {
    if (payload.length() <= 256 && pedidoPendente.isEmpty()) pedidoPendente = payload;
    return;
  }
#endif
  // Nao publicar dentro do callback: a biblioteca pode chama-lo aguardando PUBACK.
  if (topico != topicoConfig) return;
  if (payload.length() > 1800 || configPendente.length()) {
    Serial.println("Configuracao descartada: grande demais ou outra ainda pendente.");
    return;
  }
  configPendente = payload;
}

void aplicarPedidoRega() {
  if (pedidoPendente.isEmpty()) return;
  JsonDocument pedido;
  const auto erro = deserializeJson(pedido, pedidoPendente);
  pedidoPendente = "";
  if (erro || !pedido.is<JsonObject>()) return;
  const char *id = pedido["id"] | "";
  if (!uuidValido(id) || strcmp(pedido["zonaId"] | "", ZONA_ID) ||
      !pedido["expiraEm"].is<uint32_t>() || !horaPronta()) return;
  const uint32_t expiracao = pedido["expiraEm"].as<uint32_t>();
  const auto agora = time(nullptr);
  if (expiracao <= agora || expiracao > agora + 10) {
    rejeitarPedido(id, "Pedido de rega expirado.");
    return;
  }
  // Grava antes de acionar, para ignorar reentregas QoS 1 inclusive após reset.
  if (!memoriaRegaPronta) {
    rejeitarPedido(id, "Memória de proteção indisponível.");
    return;
  }
  if (expiracao <= memoriaRega.getUInt("expira", 0)) return;
  if (memoriaRega.putUInt("expira", expiracao) != sizeof(uint32_t)) {
    rejeitarPedido(id, "Falha ao registrar o pedido de rega.");
    return;
  }
  iniciarRega(false, id);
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
  // Uma leitura no extremo do ADC invalida a janela usada para acionar a bomba.
  if (brutoSolo == 0 || brutoSolo == 4095) {
    solo = JanelaLeituras{};
    solicitaRega = false;
  } else {
    solo.adicionar(brutoSolo);
  }
  nivel.adicionar(brutoNivel);
  const float medianaSolo = solo.mediana(), medianaNivel = nivel.mediana();
  if (solo.quantidade == JANELA) {
    if (medianaSolo > INICIAR_REGA_ADC) solicitaRega = true;
    else if (medianaSolo <= ENCERRAR_REGA_ADC) solicitaRega = false;
  }
  Serial.printf("Solo: %u ADC, mediana %.1f | Nivel: %u ADC, mediana %.1f\n",
    brutoSolo, medianaSolo, brutoNivel, medianaNivel);
  Serial.printf("Diagnostico: %s; reservatorio %s; rega automatica %s.\n",
    solo.quantidade < JANELA ? "aguardando 5 amostras do solo" : solicitaRega ? "solo solicita rega" : "solo sem solicitacao",
    medianaNivel <= RESERVATORIO_BAIXO_ADC ? "BAIXO" : "ADEQUADO",
    regaAutomaticaHabilitada ? "habilitada" : "pausada");
  if (!horaPronta()) { Serial.println("Leitura somente no Serial: aguardando horario NTP."); return; }
  JsonDocument documento;
  envelope(documento);
  documento["zonaId"] = ZONA_ID;
  documento["umidadeSoloBruta"] = brutoSolo;
  documento["nivelAguaBruto"] = brutoNivel;
  const float indice = (brutoSolo - SOLO_SECO_ADC) / (SOLO_MOLHADO_ADC - SOLO_SECO_ADC) * 100.0f;
  if (brutoSolo == 0 || brutoSolo == 4095 || !isfinite(indice)) {
    documento["umidadeSoloPercentual"] = nullptr;
  } else {
    const float percentual = constrain(indice, 0.0f, 100.0f);
    documento["umidadeSoloPercentual"] = roundf(percentual * 100.0f) / 100.0f;
  }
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
#ifdef HORTA_MQTT_PRIVADO
  if (!mqtt.connect(clienteId, MQTT_USUARIO, MQTT_SENHA)) {
#else
  if (!mqtt.connect(clienteId)) {
#endif
    Serial.printf("Falha MQTT: erro %d, retorno %d.\n", mqtt.lastError(), mqtt.returnCode());
    return;
  }
  bool assinou = mqtt.subscribe(topicoConfig, 1);
#ifdef HORTA_MQTT_PRIVADO
  assinou = assinou && mqtt.subscribe(topicoRega, 1);
#endif
  if (!assinou || !mqtt.publish(topicoStatus, criarStatus("ONLINE"), true, 1)) {
    transporte.stop();
    Serial.println("Assinatura ou publicacao ONLINE falhou. Nova tentativa em 5 s.");
    return;
  }
  Serial.println("MQTT conectado e ONLINE enviado. Confira persistencia na API.");
  Serial.println("Assinando configuracoes: " + topicoConfig);
  Serial.println("Publicando sensores: " + topicoBase + "/sensores");
}

void setup() {
  // No Arduino-ESP32 3.x, digitalWrite antes de pinMode e ignorado.
  // Prepara HIGH no registrador antes de habilitar a saida, como no teste_rele.
  // O resistor externo de 10 kohms entre IN1 e 3V3 mantem o estado desligado
  // durante boot/reset, antes de o firmware executar.
  gpio_set_level(PINO_RELE, 1);
  gpio_set_direction(PINO_RELE, GPIO_MODE_OUTPUT);
  Serial.begin(115200);
  delay(1000);
  Serial.println("Inicializacao: GPIO26 em HIGH; rele desligado. Aguardando leituras para a rega automatica.");
  Serial.println("ESP32 MQTT - r: pulso manual; p: parar e pausar; a: retomar rega automatica.");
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
#ifdef HORTA_MQTT_PRIVADO
  configurado = configurado && strlen(MQTT_USUARIO) && strlen(MQTT_SENHA) && strlen(MQTT_CA_PEM) &&
    strcasecmp(MQTT_HOST, "broker.hivemq.com") && strcasecmp(MQTT_HOST, "broker.mqtt.cool") &&
    strcasecmp(MQTT_HOST, "test.mosquitto.org");
#endif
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
  topicoRega = topicoBase + "/rega/comando";
#ifdef HORTA_MQTT_PRIVADO
  transportePrivado.setCACert(MQTT_CA_PEM);
  transportePrivado.setHandshakeTimeout(5);
  memoriaRegaPronta = memoriaRega.begin("horta-rega", false);
#else
  transportePublico.setConnectionTimeout(3000);
#endif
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
  aplicarPedidoRega();
  const uint32_t agora = millis();
  if (agora - ultimaLeitura >= intervaloMs) {
    ultimaLeitura = agora;
    lerSensores();
    if (regaAutomaticaHabilitada && solicitaRega) {
      iniciarRega(true, nullptr);
      if (regando) return;
    }
  }
  enviarUmaPendente();
  delay(2);
}
