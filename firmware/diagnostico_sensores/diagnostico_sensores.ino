#include <Arduino.h>

#if !defined(CONFIG_IDF_TARGET_ESP32)
#error "Este diagnostico usa os pinos do ESP32 classico. Selecione ESP32 Dev Module."
#endif

// Etapa de bancada: ESP32 pelo USB, sem rele nem bomba conectados.
// Solo: VCC -> 3V3; GND -> GND; AOUT -> D34.
// Nivel: + -> 3V3; - -> GND; S -> D35.
// Confira as inscricoes reais dos modulos; nao use a cor dos fios como pinagem.
constexpr uint8_t PINO_SOLO = 34;
constexpr uint8_t PINO_NIVEL = 35;
constexpr size_t TAMANHO_JANELA = 5;
// Referencia informada pelo usuario nos testes do sensor de solo.
constexpr float LIMITE_SOLO_SECO_ADC = 2700.0f;
// Maior leitura do ensaio de solo meio umido (2526 a 2533 ADC).
// Referencia inicial de parada para a bancada; nao e validacao agronomica.
constexpr float ALVO_SOLO_UMIDO_ADC = 2533.0f;
constexpr float LIMITE_RESERVATORIO_BAIXO = 3210.0f;
constexpr uint32_t INTERVALO_MS = 5000;

struct Janela {
  uint16_t valores[TAMANHO_JANELA] = {};
  size_t quantidade = 0;
  size_t proxima = 0;

  void adicionar(uint16_t valor) {
    valores[proxima] = valor;
    proxima = (proxima + 1) % TAMANHO_JANELA;
    if (quantidade < TAMANHO_JANELA) quantidade++;
  }

  float mediana() const {
    if (quantidade == 0) return NAN;
    uint16_t ordenados[TAMANHO_JANELA];
    for (size_t i = 0; i < quantidade; i++) ordenados[i] = valores[i];
    for (size_t i = 1; i < quantidade; i++) {
      const uint16_t valor = ordenados[i];
      size_t j = i;
      while (j > 0 && ordenados[j - 1] > valor) {
        ordenados[j] = ordenados[j - 1];
        j--;
      }
      ordenados[j] = valor;
    }
    const size_t meio = quantidade / 2;
    return quantidade % 2 ? ordenados[meio]
      : (ordenados[meio - 1] + ordenados[meio]) / 2.0f;
  }
};

Janela solo;
Janela nivel;
// Pontos medios das faixas informadas: seco 2895-2901 e molhado 1455-1459.
// Aproximacoes para um indice relativo; nao sao medianas de amostras individuais.
float soloSeco = 2898.0f;
float soloUmido = 1457.0f;
bool solicitacaoRega = false;
uint32_t ultimaLeitura = 0;

void imprimirAjuda() {
  Serial.println("\nDIAGNOSTICO DOS SENSORES - ESP32 CLASSICO");
  Serial.println("USB e sensores apenas. Rele, bomba e fonte de 12 V desconectados.");
  Serial.println("Solo: D34. Nivel: D35. ADC 12 bits, faixa de 0 a 4095.");
  Serial.println("Leitura a cada 5 s. Mediana de ate 5 amostras.");
  Serial.println("Solo: mediana de 5 amostras > 2700 -> INDICACAO DE REGA (diagnostico apenas).");
  Serial.println("Solo: mediana <= 2533 -> encerrar solicitacao; entre 2533 e 2700 mantem o estado.");
  Serial.println("Essa indicacao NAO aciona GPIO, rele ou bomba.");
  Serial.println("Reservatorio: mediana <= 3210 -> BAIXO; acima -> NIVEL ADEQUADO.");
  Serial.println("3210 e uma referencia do prototipo, ainda sem validacao fisica.");
  Serial.println("Comandos pelo Monitor Serial:");
  Serial.println("  s: registrar referencia de solo seco (aguarde 5 amostras estaveis)");
  Serial.println("  u: registrar referencia de solo umido (aguarde 5 amostras estaveis)");
  Serial.println("  r: apagar referencias e reiniciar as janelas");
  Serial.println("  h: mostrar esta ajuda");
  Serial.println("Referencias iniciais aproximadas: seco 2898 e molhado 1457 ADC, a conferir na montagem.");
  Serial.println("Comandos s/u substituem essas referencias na RAM; reiniciar restaura as iniciais.");
  Serial.println("O indice relativo do solo NAO e umidade volumetrica dos estudos.");
  Serial.println("Uma entrada desconectada pode gerar numeros; este teste nao detecta desconexao.");
}

void lerSensores() {
  const uint16_t soloBruto = analogRead(PINO_SOLO);
  const uint16_t nivelBruto = analogRead(PINO_NIVEL);
  solo.adicionar(soloBruto);
  nivel.adicionar(nivelBruto);
  const float medianaSolo = solo.mediana();
  const float medianaNivel = nivel.mediana();
  Serial.printf("\nSolo bruto: %u ADC | Mediana: %.1f | Amostras: %u/5\n",
    soloBruto, medianaSolo, static_cast<unsigned>(solo.quantidade));
  if (solo.quantidade < TAMANHO_JANELA) {
    Serial.println("Indicacao de rega: aguardando 5 amostras do solo.");
  } else {
    if (medianaSolo > LIMITE_SOLO_SECO_ADC) solicitacaoRega = true;
    else if (medianaSolo <= ALVO_SOLO_UMIDO_ADC) solicitacaoRega = false;
    Serial.printf("Indicacao de rega: %s (diagnostico, sem acionar bomba)\n",
      solicitacaoRega ? "REGA SOLICITADA PELO SOLO" : "SEM SOLICITACAO DE REGA");
  }
  if (!isnan(soloSeco) && !isnan(soloUmido) && soloSeco != soloUmido) {
    const float indice = 100.0f * (medianaSolo - soloSeco) / (soloUmido - soloSeco);
    if (indice >= 0.0f && indice <= 100.0f) {
      Serial.printf("Indice relativo do solo: %.1f%% (faixa calibrada, nao volumetrico)\n", indice);
    } else {
      Serial.println("Indice relativo: fora da faixa registrada; confira as referencias e a instalacao.");
    }
  } else {
    Serial.println("Indice relativo do solo: sem referencias (use s e u apos estabilizar).");
  }
  Serial.printf("Nivel bruto: %u ADC | Mediana: %.1f | Amostras: %u/5\n",
    nivelBruto, medianaNivel, static_cast<unsigned>(nivel.quantidade));
  Serial.printf("Estado do reservatorio: %s\n",
    medianaNivel <= LIMITE_RESERVATORIO_BAIXO ? "RESERVATORIO BAIXO" : "NIVEL ADEQUADO");
  if (solicitacaoRega && medianaNivel <= LIMITE_RESERVATORIO_BAIXO) {
    Serial.println("Solo solicita rega, mas o nivel do reservatorio bloqueia o acionamento.");
  }
  if (soloBruto == 0 || soloBruto == 4095 || nivelBruto == 0 || nivelBruto == 4095) {
    Serial.println("Aviso: leitura no extremo do ADC. Confira sinal e alimentacao; isso nao prova falha.");
  }
}

void processarSerial() {
  while (Serial.available()) {
    const char comando = static_cast<char>(Serial.read());
    if (comando == '\n' || comando == '\r' || comando == ' ') continue;
    if (comando == 'h') {
      imprimirAjuda();
    } else if (comando == 'r') {
      solo = Janela{};
      nivel = Janela{};
      soloSeco = NAN;
      soloUmido = NAN;
      solicitacaoRega = false;
      ultimaLeitura = millis() - INTERVALO_MS;
      Serial.println("Referencias e janelas apagadas.");
    } else if (comando == 's' || comando == 'u') {
      if (solo.quantidade < TAMANHO_JANELA) {
        Serial.println("Aguarde completar 5 amostras antes de registrar uma referencia.");
        continue;
      }
      const float valor = solo.mediana();
      const float outra = comando == 's' ? soloUmido : soloSeco;
      if (!isnan(outra) && outra == valor) {
        Serial.println("Referencia recusada: seco e umido precisam ter leituras diferentes.");
        continue;
      }
      if (comando == 's') soloSeco = valor;
      else soloUmido = valor;
      Serial.printf("Referencia %s registrada: %.1f ADC\n", comando == 's' ? "SECA" : "UMIDA", valor);
      if (!isnan(soloSeco) && !isnan(soloUmido)) {
        Serial.printf("Guarde estes valores: SOLO_SECO_ADC=%.1f; SOLO_UMIDO_ADC=%.1f\n", soloSeco, soloUmido);
      }
    } else {
      Serial.println("Comando desconhecido. Envie h para ver as opcoes.");
    }
  }
}

void setup() {
  Serial.begin(115200);
  analogReadResolution(12);
  analogSetPinAttenuation(PINO_SOLO, ADC_11db);
  analogSetPinAttenuation(PINO_NIVEL, ADC_11db);
  pinMode(PINO_SOLO, INPUT);
  pinMode(PINO_NIVEL, INPUT);
  delay(1000);
  imprimirAjuda();
  ultimaLeitura = millis() - INTERVALO_MS;
}

void loop() {
  processarSerial();
  const uint32_t agora = millis();
  if (static_cast<uint32_t>(agora - ultimaLeitura) < INTERVALO_MS) return;
  ultimaLeitura = agora;
  lerSensores();
}
