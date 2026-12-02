# ESP32 físico com MQTT — monitoramento e rega de bancada

## Botão Regar agora por Wi-Fi

Na aba **Irrigação** da planta, **Regar agora** solicita um pulso na zona física vinculada. A API só confirma a rega depois de gravar o evento final do ESP32. Se o pedido ficar sem confirmação, consulte o histórico antes de tentar novamente.

Use um broker privado com TLS. Crie credenciais distintas para API e ESP32. Nas permissões por tópico, permita que apenas a API publique em `<prefixo>/<dispositivoId>/rega/comando` e que apenas o ESP32 daquele dispositivo publique seus eventos e respostas. Mantenha as permissões de sensores, status e sincronização já usadas pelo projeto.

No `backend/.env`, configure `MQTT_ENABLED=true`, `MQTT_TEST_MODE=false`, `MQTT_HARDWARE_MONITORING=false`, `MQTT_HARDWARE_IRRIGATION=false`, `MQTT_URL=mqtts://<host-privado>:8883`, `MQTT_USERNAME` e `MQTT_PASSWORD`. Preserve o prefixo e reinicie a API.

No `config.local.h` da placa, aponte `MQTT_HOST` para o mesmo host e use `MQTT_PORTA = 8883` (ou a porta TLS indicada pelo provedor). Acrescente:

```cpp
#define HORTA_MQTT_PRIVADO
constexpr char MQTT_USUARIO[] = "usuario-exclusivo-do-esp32";
constexpr char MQTT_SENHA[] = "senha-do-esp32";
constexpr char MQTT_CA_PEM[] = R"PEM(
-----BEGIN CERTIFICATE-----
COLE O CERTIFICADO DA CA DO BROKER
-----END CERTIFICATE-----
)PEM";
```

Antes de gravar, substitua o bloco pelo certificado PEM da autoridade certificadora indicado pelo provedor. O ESP32 valida o certificado e precisa sincronizar a hora. Os modos de bancada abaixo continuam disponíveis para testes locais.

O botão usa `DURACAO_BOTAO_MS` no sketch, em milissegundos (atualmente 1000). O intervalo `INTERVALO_TESTES_MS` e o nível mínimo do reservatório valem tanto para o botão quanto para a rega automática. Após ajustar, regrave o ESP32. Para uso cotidiano, o botão depende do Wi-Fi e do backend.

O ESP32 publica leituras reais (`simulado: false`) e recebe configurações de monitoramento do backend. O GPIO26 inicia em HIGH, com o relé desligado. A rega automática é decidida localmente com a mediana do sensor de solo. Cada pulso dura até 3 segundos, com intervalo mínimo de 60 segundos após o término. O comando `p` interrompe o pulso e pausa a rega automática até receber `a` ou reiniciar. O comando `r` solicita um pulso manual.

A inicialização do relé usa `gpio_set_level(GPIO_NUM_26, 1)` antes de habilitar sua saída com `gpio_set_direction`, como no programa `teste_rele`. No Arduino-ESP32 3.3.12, `digitalWrite` antes de configurar o pino é ignorado e não prepara o estado desligado. O corte por tempo e os comandos locais usam o mesmo driver GPIO. Para manter IN1 alto também durante boot/reset, use um resistor de **10 kΩ entre IN1 e 3V3**, com a alimentação lógica do módulo em 3,3 V e o jumper VCC–JD-VCC retirado.

Após gravar esta correção, teste primeiro com a alimentação da bomba desconectada: reinicie pelo EN e desligando/religando o USB. O canal deve permanecer desligado, sem precisar enviar `p`; a inicialização imprime `GPIO26 em HIGH`. Se o relé continuar acionado depois dessa mensagem, confira a ligação IN1–GPIO26 e a alimentação lógica. A confirmação física do estado depende do teste na bancada.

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

Essa opção aceita sensores, status, ACKs e alertas de sensores de dispositivos físicos. Por padrão, eventos de irrigação física são recusados nesse modo. Para registrar os pulsos locais descritos abaixo, habilite também `MQTT_HARDWARE_IRRIGATION=true`. Essa opção exige monitoramento e modo de teste fora de produção; não habilita acionamento remoto. `automacaoHabilitada` permanece obrigatoriamente false. A opção só funciona fora de produção e com `MQTT_TEST_MODE=true`; o modo real com broker privado mantém seus requisitos de TLS e credenciais.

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

A umidade usa o índice relativo `(ADC - 2898) / (1457 - 2898) × 100`, com pontos médios dos intervalos seco e recém-molhado informados pelo usuário. Leituras fora da faixa de calibração são limitadas a 0% ou 100%. Os extremos do ADC (0 e 4095) são enviados sem percentual para indicar uma leitura a conferir. O ADC bruto continua disponível no Serial e nas mensagens MQTT. O backend registra a escala `RELATIVA_CALIBRADA`. Esse índice não equivale à umidade volumétrica dos perfis agronômicos. O firmware não consegue detectar confiavelmente um sensor desconectado somente pelo ADC.

Após cinco amostras do solo, mediana acima de 2700 ADC inicia a demanda por rega. Na faixa acima de 2533 até 2700 ADC, a demanda anterior é mantida. Mediana até 2533 ADC encerra a demanda e impede novos pulsos. Um valor de solo igual a 0 ou 4095 reinicia a janela usada para acionar a bomba. Para o reservatório, mediana até 450 indica nível baixo. O backend calcula a mediana com as leituras de nível recebidas.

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
| Pouca e bastante água no reservatório | ADC e mediana variam; confira se 450 distingue os estados reais antes de usar esse limite em controle físico |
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


## Teste real de bomba e registro no frontend

1. Use o módulo já testado, com IN1 no GPIO26 e acionamento LOW. JD-VCC usa 5 V; com VCC em 3,3 V, o jumper que une as alimentações deve estar removido. Os contatos COM/NO comutam a fonte da bomba de 12 V CC, conforme a montagem validada. O ESP32 não alimenta a bomba.
2. No `backend/.env`, habilite `MQTT_HARDWARE_MONITORING=true` e `MQTT_HARDWARE_IRRIGATION=true`, mantendo `MQTT_ENABLED=true`, `MQTT_TEST_MODE=true` e `NODE_ENV=development`. Reinicie a API. Use o mesmo broker e prefixo nos dois lados.
3. Vincule a planta à zona antes do teste. Registros anteriores não são associados retroativamente.
4. Grave este firmware no ESP32. Abra o Monitor Serial em **115200 baud**. Aguarde Wi-Fi, NTP, MQTT e cinco leituras de nível. O sensor deve ter mediana e leitura atual **acima de 450 ADC**; a última leitura deve ter no máximo seis segundos. Mantenha o intervalo de monitoramento em cinco segundos.
5. Com a bomba desconectada, teste o automático no solo seco e verifique o clique do relé e a mensagem de rega automática. Umedeça o solo e confirme que, quando a mediana chegar a 2533 ADC ou menos, a demanda termina. Cada pulso dura até **3 segundos**. Uma leitura de nível até 450 durante o pulso ou perda de Wi-Fi interrompe e registra falha. O timer independente corta a saída no limite de tempo. Envie **p** para parar e pausar, **a** para retomar ou **r** para solicitar um pulso manual. O intervalo de 60 segundos é contado em RAM.
6. Após desligar, a placa envia início e fim em `/eventos`, com `simulado:false`, UUIDs próprios e o mesmo `irrigacaoId`. As mensagens ficam em uma fila em RAM com QoS 1 e deduplicação no backend. Não desligue a placa antes de confirmar o envio; queda de energia perde mensagens pendentes. Durante os três segundos de rega, as operações de rede aguardam para priorizar o controle local.
7. Veja **Dispositivos → seu ESP32 → Eventos → Eventos**. Aparecem início, fim, duração e resultado. Em **Planta → Histórico**, filtre **Irrigação**. Também pode consultar `GET /api/v1/plantas/<plantaId>/irrigacoes`, com Bearer Token; cada par de eventos forma um registro.

Os 3 segundos e 60 segundos são limites de ensaio, não parâmetros agronômicos. O perfil da planta não governa este pulso manual. O limite 450 foi informado para a montagem atual; ADC acima dele não comprova volume suficiente, e ausência de sensor não é diagnosticável com certeza pelo ADC. Um reservatório baixo bloqueia a partida; confirme leituras e abastecimento antes do teste. O broker público não autentica publicações: registros recebidos não comprovam a origem física e este modo não deve ser usado em produção.
