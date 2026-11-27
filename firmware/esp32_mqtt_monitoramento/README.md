# ESP32 físico com MQTT — teste de monitoramento

Programa para o ESP32 clássico de 30 pinos mostrado na conversa. Publica leituras reais (`simulado: false`) e recebe configurações de monitoramento do backend. Este programa não configura saídas de relé nem aciona bomba. Durante este teste, mantenha o relé e a bomba desconectados da placa e alimente o ESP32 pelo USB.

## Ligações dos sensores

Monte com o USB desconectado. Confira as inscrições da sua peça, sem depender da cor dos fios.

| Componente | Pino do módulo | ESP32 |
| --- | --- | --- |
| Solo capacitivo | VCC | 3V3 |
| Solo capacitivo | GND | GND |
| Solo capacitivo | AOUT | D34 / GPIO34 |
| Nível de água | + | 3V3 |
| Nível de água | - | GND |
| Nível de água | S | D35 / GPIO35 |

Os sensores compartilham 3V3 e GND. Não conecte 12 V aos sensores nem ao ESP32. Mantenha os componentes e conectores dos sensores fora da água e do substrato molhado. GPIO34 e GPIO35 usam ADC1 no ESP32 clássico.

## Backend

O `.env` local foi atualizado com `MQTT_HARDWARE_MONITORING=true`. Reinicie a API para carregar a alteração. O conjunto de parâmetros para a bancada é:

```dotenv
MQTT_ENABLED=true
MQTT_TEST_MODE=true
MQTT_HARDWARE_MONITORING=true
MQTT_URL=mqtt://broker.mqtt.cool:1883
MQTT_PREFIX=senai/mateu-horta-7c91
```

Essa opção aceita sensores, status, ACKs e alertas de sensores de dispositivos físicos. Eventos de irrigação física são recusados nesse modo. `automacaoHabilitada` permanece obrigatoriamente false. A opção só funciona fora de produção e com `MQTT_TEST_MODE=true`; o modo real com broker privado mantém seus requisitos de TLS e credenciais.

O broker público não autentica a origem das mensagens e qualquer cliente pode publicar nesses tópicos. Use essa conexão para o ensaio de monitoramento. A publicação confirmada pelo broker não comprova que o backend aceitou ou gravou a mensagem; confira a API ou a interface.

## Cadastro e IDs

1. Entre no frontend com sua conta e abra **Dispositivos → Novo dispositivo**.
2. Cadastre **ESP32 da horta** e selecione **Dispositivo físico**. O modo do dispositivo é imutável: crie um cadastro físico em vez de reutilizar o UUID de um simulador.
3. Abra esse dispositivo e copie o campo **UUID do dispositivo**, na aba **Visão geral**.
4. Na aba **Zonas**, crie uma zona. Ela já usa o padrão do sensor de nível, sem pontos ADC de vazio/cheio.
5. Na aba **Irrigação** da planta, vincule a zona desse dispositivo. Libere primeiro o vínculo anterior da planta, se houver.
6. Na aba **Zonas**, copie o **UUID da zona** mostrado abaixo do nome. Também é possível consultar a lista pela API; o campo `id` da zona contém esse UUID.

Exemplos HTTP com `Authorization: Bearer <token>`:

```http
POST /api/v1/dispositivos
Content-Type: application/json

{"nome":"ESP32 da horta","simulado":false}
```

```http
POST /api/v1/dispositivos/<dispositivoId>/zonas
Content-Type: application/json

{"nome":"Vaso de teste"}
```

```http
GET /api/v1/dispositivos/<dispositivoId>/zonas
```

## Arduino IDE

Dependências verificadas nesta entrega:

- Placa **ESP32 Dev Module**, pacote esp32 de Espressif Systems **3.3.12**.
- Biblioteca **MQTT**, autor Joel Gaehwiler / 256dpi, **2.6.0**. O código usa `MQTT.h` e publicação QoS 1.
- Biblioteca **ArduinoJson**, autor Benoit Blanchon, **7.4.3**.

As duas bibliotecas foram instaladas no Arduino IDE deste computador. Para outra máquina, instale pelo Gerenciador de Bibliotecas, procurando esses nomes e autores.

1. Abra `config.local.h`, já criado neste computador. Em outra máquina, copie `config.exemplo.h` para `config.local.h` nesta pasta.
2. Preencha nome e senha do Wi-Fi de 2,4 GHz, `DISPOSITIVO_ID` e `ZONA_ID`.
3. Mantenha broker, porta e prefixo iguais aos do backend. No código, o host é `broker.mqtt.cool`, sem `mqtt://`.
4. Abra `esp32_mqtt_monitoramento.ino`, selecione **ESP32 Dev Module** e a porta da placa, e clique em **Carregar**.
5. Abra o Monitor Serial em **115200 baud**. Se necessário, pressione EN para reiniciar; em caso de falha durante Connecting, mantenha BOOT pressionado até começar a gravação.

`config.local.h` é ignorado pelo Git para não versionar a senha do Wi-Fi. O exemplo compila com os marcadores, mas o programa fica parado até receber Wi-Fi e UUIDs válidos. Não envie sua senha pelo chat.

## Mensagens e confirmação

O relógio é sincronizado por NTP antes de iniciar o MQTT. A placa publica ONLINE, configura um Last Will OFFLINE e assina a configuração antes de publicar as leituras. A publicação dos sensores ocorre a cada cinco segundos inicialmente, com QoS 1 e sem retenção.

Exemplo ilustrativo de uma leitura; os UUIDs e o horário são gerados/preenchidos pela placa:

```json
{
  "versao": 1,
  "mensagemId": "<UUID novo da mensagem>",
  "dispositivoId": "<UUID do dispositivo físico>",
  "medidoEm": "<data UTC sincronizada por NTP>",
  "simulado": false,
  "zonaId": "<UUID da zona>",
  "umidadeSoloBruta": 2898,
  "umidadeSoloPercentual": 0,
  "nivelAguaBruto": 3500
}
```

A umidade usa o índice relativo `(ADC - 2898) / (1457 - 2898) × 100`, com pontos médios dos intervalos seco e recém-molhado informados pelo usuário. Fora dessa faixa, o percentual é null, preservando a leitura bruta. O backend registra a escala `RELATIVA_CALIBRADA`. Esse índice não equivale à umidade volumétrica dos perfis agronômicos. ADC zero é um número válido; o firmware não consegue detectar confiavelmente um sensor desconectado somente pelo ADC.

O Serial também mostra a mediana de cinco amostras de solo e a indicação de rega: acima de 2700 solicita; até 2533 encerra; entre os limites mantém a indicação anterior. Esses limites não acionam relé. Para o reservatório, mediana até 3210 indica baixo. No início, o reservatório usa as amostras disponíveis. O backend calcula a mediana do nível com as leituras brutas efetivamente recebidas; durante falhas de rede, ela pode diferir temporariamente da mediana local.

Após conectar, no frontend abra **Dispositivos → seu ESP32 → Configuração**, selecione a zona, escolha **Monitoramento** e sincronize. O firmware só aceita monitoramento, automação false, intervalo inteiro de 2 a 86400 segundos e `calibracaoReservatorio: null`. Para zonas com calibração anterior, salve a zona no formulário para aplicar o padrão e sincronize de novo. A API deverá mostrar a configuração **CONFIRMADA** após receber o ACK positivo da placa.

## Onde conferir

- **Dispositivos → seu ESP32 → Eventos → Leituras**: ADC bruto, índice relativo, mediana e estado do reservatório. A primeira página atualiza a cada cinco segundos.
- **Dashboard**: leituras mais recentes das plantas vinculadas, com ADC do solo, escala relativa e estado do reservatório.
- **Planta → Histórico**: leituras vinculadas à planta na data do recebimento. A vinculação precisa existir antes da publicação.
- No cliente MQTT.Cool: assine `senai/mateu-horta-7c91/<dispositivoId>/sensores`, substituindo o UUID. Para status, assine o mesmo caminho com `/status`.
- Na API: `GET /api/v1/dispositivos/<dispositivoId>/leituras`, `/status` e `GET /api/v1/dispositivos/<dispositivoId>/zonas/<zonaId>/configuracao`, com Bearer token.

## Testes de bancada

| Ensaio | Resultado esperado |
| --- | --- |
| Sensor no solo seco | ADC próximo ao ensaio anterior; Serial indica rega após cinco amostras acima de 2700 |
| Sensor no substrato umedecido | ADC diminui; até 2533 encerra a indicação |
| Pouca e bastante água no reservatório | ADC e mediana variam; confira se 3210 distingue os estados reais antes de usar esse limite em controle físico |
| Wi-Fi ou broker indisponível | Tentativas espaçadas; leituras com horário válido entram na fila limitada |
| Reconexão | Reassina configuração, publica ONLINE atual e reenvia pendências com os mesmos UUIDs e horários |
| Sincronização em MONITORAMENTO | ACK positivo e configuração CONFIRMADA na API |
| Configuração incompatível com IDs locais válidos | ACK negativo e configuração anterior preservada |
| Reinício da placa | Configuração volátil e fila são perdidas; intervalo volta a cinco segundos; sincronize novamente |

A fila guarda até 16 leituras/ACKs na RAM. Na lotação, descarta a leitura mais antiga e informa no Serial; ACKs têm prioridade de envio. Se a fila contiver somente ACKs, a mensagem nova é descartada com aviso. A fila não sobrevive ao reset. Last Will indica queda observada pelo broker; o horário no payload corresponde à criação da conexão, e o backend também registra o recebimento.

## Referências

O firmware foi compilado para `esp32:esp32:esp32` com o pacote e bibliotecas acima; o build do frontend também passou. Os novos testes automatizados do backend foram escritos, mas sua execução não foi autorizada nesta etapa. A gravação na placa e o teste com sensores reais continuam pendentes.

- [Arduino-ESP32 ADC](https://docs.espressif.com/projects/arduino-esp32/en/latest/api/adc.html)
- [Arduino-ESP32 Wi-Fi](https://docs.espressif.com/projects/arduino-esp32/en/latest/api/wifi.html)
- [MQTT 256dpi: QoS, callback e API](https://github.com/256dpi/arduino-mqtt)
- [ArduinoJson](https://arduinojson.org/)
