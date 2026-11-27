# MQTT da Horta Inteligente

O backend agora assina MQTT, valida e persiste leituras, status, eventos e confirmações no PostgreSQL. O simulador representa uma placa ESP32. Não há controle elétrico de bomba nem firmware dependente de modelo de sensor nesta entrega. Configurações aceitam apenas `automacaoHabilitada: false`; perfis e firmware com proteções locais são necessários antes de permitir automação. O cadastro de perfis e a correlação de eventos de irrigação estão documentados em [perfis e histórico](irrigacao.md); a seleção de um perfil não modifica a configuração de monitoramento.

## Início rápido no Windows

Na pasta `backend`, com PostgreSQL e `.env` já configurados:

```powershell
npm.cmd ci
npm.cmd run db:migrate
npm.cmd run mqtt:setup
```

Acrescente ou ajuste no `backend/.env`:

```dotenv
MQTT_ENABLED=true
MQTT_TEST_MODE=true
MQTT_URL=mqtt://test.mosquitto.org:1883
MQTT_PREFIX=senai/mateu-horta-7c91
```

Inicie a API (`npm.cmd start`) e aguarde `MQTT: assinaturas ativas.`. Em outro PowerShell, na pasta backend:

```powershell
.\scripts\mqtt-demo.ps1
```

O roteiro pede login de um usuário já cadastrado, cria dispositivo/zona e mostra os comandos para iniciar o simulador em um terceiro terminal. Depois publica uma configuração, espera o ACK e mostra as últimas leituras. O sensor de nível usa a mediana de até cinco leituras e o limite padrão de 450 ADC para indicar reservatório baixo. Não é necessário manter o broker local aberto ao usar o servidor público.

Cada dispositivo tem UUID criado pela API. O antigo nome `esp32-teste` e os JSONs reduzidos dos primeiros exercícios não atendem ao contrato completo abaixo. O simulador já envia todos os campos.

### Alternativa quando o broker público não responder

O código não depende do servidor público. Abra um terminal para o Mosquitto local:

```powershell
& "C:\Program Files\mosquitto\mosquitto.exe" -p 1884 -v
```

No terminal da API, antes de `npm.cmd start`, e no terminal do simulador, antes de `npm.cmd run mqtt:simulate`, execute:

```powershell
$env:MQTT_URL="mqtt://127.0.0.1:1884"
```

Use o mesmo prefixo nos dois processos. A variável do terminal tem prioridade sobre `.env`. Para voltar ao broker do arquivo `.env`, abra um novo terminal ou execute `Remove-Item Env:MQTT_URL`. A demonstração via API e a persistência no banco funcionam da mesma maneira.

## Contrato de comunicação — versão 1

Prefixo configurável, sem barra final. Padrão de teste: `senai/mateu-horta-7c91`; privado: pode ser `horta`.

| Sufixo do tópico `{prefixo}/{dispositivoId}/…` | Direção | Retain |
| --- | --- | --- |
| `sensores` | placa → backend | false |
| `status` | placa → backend | true |
| `eventos` | placa → backend | false |
| `config` | backend → placa | false |
| `config/ack` | placa → backend | false |

Publicar com QoS 1. O processamento de entrada aguarda a transação do banco antes do ACK MQTT. O banco impede duplicação por dispositivo + `mensagemId`; todo reenvio de uma mensagem precisa preservar esse identificador. Identificadores não devem ser reutilizados entre tipos de mensagem. QoS 1 permite duplicação, não garante entrega exatamente uma vez. A sessão é limpa: mensagens publicadas enquanto o backend estiver desconectado podem se perder; firmware deve manter fila local e reenviar ao voltar, conservando os IDs. Não há promessa de recuperação de dados não publicados/persistidos.

Envelope comum de entrada:

```json
{
  "versao": 1,
  "mensagemId": "UUID-gerado-para-cada-mensagem",
  "dispositivoId": "UUID-cadastrado-na-API",
  "medidoEm": "2026-10-28T15:00:00Z",
  "simulado": true
}
```

Os textos UUID acima são marcadores; envie UUIDs reais. Data ISO com fuso obrigatório, tolerância de 30 s no futuro. Dispositivo deve existir, estar ativo, coincidir com o tópico e com o campo `simulado` cadastrado. Campos extras são rejeitados. Limite de entrada: 16 KiB. Mensagens inválidas são descartadas sem derrubar a API. Erros de persistência são tratados como falha, não como leitura salva.

Campos específicos adicionados ao envelope:

* `sensores`: `zonaId` UUID, `umidadeSoloPercentual` número 0–100 ou null e `nivelAguaBruto` inteiro entre 0 e 4095 ou null. A leitura do nível corresponde ao ADC configurado para 12 bits no ESP32. Em simulação, `configuracaoId` pode apontar para uma configuração confirmada da zona. O backend registra a escala da umidade a partir desse perfil. Zona deve pertencer ao dispositivo. Null representa ausência de leitura. Zero ADC é uma leitura válida. Mensagens anteriores com `distanciaAguaCm` continuam aceitas no lugar de `nivelAguaBruto`. Informe apenas um desses campos por mensagem.
* `status`: `estado` ONLINE ou OFFLINE; sem zona. Use Last Will OFFLINE. Timestamp do Last Will pode representar a criação da conexão, não o momento exato da queda; `recebidoEm` é o instante de observação pelo backend. Último status não garante conectividade atual: compare também idade da última leitura.
* `eventos`: `zonaId`, `tipo` IRRIGACAO_INICIADA, IRRIGACAO_FINALIZADA, FALHA_SENSOR ou RESERVATORIO_BAIXO; `duracaoSegundos` opcional, 0–86400. Novos eventos de irrigação devem repetir `irrigacaoId` no início e fim; finalização aceita `resultado` CONCLUIDA/FALHA e `motivoFalha` opcional quando FALHA. `configuracaoId` é opcional para referenciar uma configuração do mesmo dispositivo/zona. Os campos novos exigem `irrigacaoId`; eventos antigos sem esse ID continuam somente no histórico geral. Veja [contrato completo](irrigacao.md). São registros informativos e não acionam equipamento.
* `config/ack`: `zonaId`, `configuracaoId` UUID e `aplicada` booleano. ACK de outro dispositivo/zona não é aceito.

### Reservatório

O componente adotado é uma placa com trilhas expostas e saída analógica de nível. O firmware deve enviar a leitura bruta do ADC em `nivelAguaBruto`.

O cadastro de zona não pede pontos de vazio e cheio nem valores ADC. Basta enviar `{"nome":"Couve"}`; `calibracao: null` significa usar o padrão do sensor de nível para as novas leituras ADC.

O backend aplica o limite fixo **450 ADC** à **mediana das últimas cinco leituras da mesma zona e dispositivo**, incluindo a atual. O limite é uma referência definida para este protótipo a partir do exemplo fornecido pelo usuário, e precisa ser validado com o sensor físico.

| Mediana ADC | Estado |
| --- | --- |
| Menor ou igual a 450 | `BAIXO` — Reservatório baixo |
| Maior que 450 | `NORMAL` — Nível adequado |
| Leitura atual ausente (`null`) | `SEM_LEITURA` |

Exemplo: `[440, 450, 3900, 445, 455]`, ordenadas como `[440, 445, 450, 455, 3900]`, produzem **mediana 450 → reservatório baixo**. A mediana é a leitura central após ordenar; 450 é o limite fixo de comparação, não uma média recalculada que substitui esse limite.

Na inicialização, usa as amostras disponíveis até completar cinco; com quantidade par, usa a média dos dois valores centrais. Uma leitura ausente reinicia a janela. Zero ADC é uma leitura válida e indica nível baixo. Mensagens duplicadas não entram novamente. Mensagens atrasadas usam apenas medições anteriores ou simultâneas à sua data e não alteram os registros já calculados. A janela é recuperada do banco após reiniciar a API.

O backend acrescenta aos dados salvos:

```json
{
  "nivelAguaBruto": 455,
  "nivelAguaMediana": 450,
  "amostrasNivelAgua": 5,
  "estadoReservatorio": "BAIXO",
  "nivelAguaValido": true,
  "nivelAguaPercentual": null
}
```

O Dashboard e os históricos exibem o estado. O histórico do dispositivo também mostra a leitura bruta, a mediana e a quantidade de amostras. A classificação não estima litros, percentual ou esvaziamento completo.

Para testar, publique cinco mensagens no tópico `{prefixo}/{dispositivoId}/sensores`, com o envelope completo descrito acima. Altere `mensagemId` e `medidoEm` a cada mensagem e envie os valores do exemplo em `nivelAguaBruto`. O simulador já gera essa sequência, seguida de cinco valores acima do limite, repetindo o ciclo.

As calibrações anteriores permanecem aceitas na API para compatibilidade. Leituras novas com `nivelAguaBruto` sempre usam a mediana e o limite 450, mesmo que a zona tenha pontos ADC antigos. As zonas ultrassônicas anteriores mantêm a interpretação de `distanciaAguaCm`. Para passar uma zona anterior ao padrão, abra **Dispositivos → Zonas → Editar zona**, salve e sincronize novamente. O script `demo-hortalicas.ps1` faz essa atualização somente nas suas zonas de demonstração. Os históricos já persistidos mantêm seus valores.

### Configuração

POST de sincronização recebe:

```json
{
  "intervaloLeituraSegundos": 5,
  "automacaoHabilitada": false,
  "calibracaoReservatorio": null
}
```

A calibração deve coincidir com a da zona (ou ambas null). O backend acrescenta `versao` do protocolo, `configuracaoId`, `dispositivoId` e `zonaId`. Cada sincronização gera um novo ID de configuração. A configuração fica `ENVIADA` enquanto aguarda o ACK e fica `CONFIRMADA` quando o dispositivo confirma o ID; falha de envio ou ACK negativo produz `ERRO`. A confirmação de publicação pelo broker não equivale à confirmação do dispositivo. Após reiniciar o simulador, sincronize novamente; não há reenvio automático nem mensagem de configuração retida.

### Demonstração de irrigação com perfil

1. Cadastre um dispositivo com `simulado: true` e vincule uma planta ativa a uma zona com o padrão do sensor de nível. Selecione Hortaliças no grupo de irrigação da planta para usar o padrão da fase atual, ou associe um perfil validado por espécie. Em um ensaio fictício, com mínima de 50 e alvo de 65, o simulador gera leituras acima e abaixo de 50 para demonstrar o disparo.
2. Inicie o simulador conforme o guia acima, com `$env:MQTT_SIM_IRRIGACOES = 'true'` no terminal antes de `npm.cmd run mqtt:simulate`.
3. Com Bearer JWT, envie `POST /api/v1/dispositivos/:id/zonas/:zonaId/sincronizacao` com:

```json
{
  "modo": "SIMULACAO_IRRIGACAO",
  "intervaloLeituraSegundos": 2,
  "automacaoHabilitada": false,
  "calibracaoReservatorio": null
}
```

Para zonas com o padrão do sensor de nível, envie `calibracaoReservatorio: null`. Em cadastros anteriores, envie o mesmo valor de `calibracao` da zona ou salve a zona pelo formulário para adotar o padrão. No modo simulado o backend guarda a planta, o perfil, a versão e seus parâmetros em `dados.irrigacao` e publica o mesmo objeto como `irrigacao` no MQTT. Dispositivo físico recebe `409` se a simulação for solicitada. Se faltar planta ativa, vínculo ou perfil compatível e validado, o backend envia `modo: MONITORAMENTO`, sem parâmetros de irrigação, e expõe `dados.motivoMonitoramento` na API. O modo omitido mantém o contrato anterior de monitoramento.

4. Consulte `GET /api/v1/dispositivos/:id/zonas/:zonaId/configuracao` até o ID enviado ficar `CONFIRMADA`. O simulador gera uma leitura inicial acima da mínima, depois uma abaixo da mínima. Com a opção de irrigação ativa, inicia um ciclo se o intervalo desde o fim da rega anterior tiver passado. A execução dura até dois segundos, limitada pela duração máxima do perfil. A leitura seguinte representa o alvo da configuração. As leituras são roteirizadas para a demonstração.
5. Consulte `GET /api/v1/plantas/:id/irrigacoes` para conferir `configuracaoId` e `configuracaoSnapshot.irrigacao`. O histórico unificado e o dashboard mostram o ID e a versão do perfil usados. Editar o perfil não altera a cópia registrada. Depois de editar, sincronize novamente: enquanto a revisão do vínculo estiver pendente, o dispositivo receberá monitoramento. A edição não envia uma configuração automaticamente.

## API — JWT Bearer obrigatório

Todos os recursos são filtrados pelo proprietário autenticado; IDs de terceiros retornam 404. Paginação usa `pagina` e `limite` (até 100).

| Método e caminho após `/api/v1` | Função |
| --- | --- |
| POST `/dispositivos` | `{nome, simulado}`; retorna UUID |
| GET `/dispositivos` | lista paginada e estado da conexão MQTT do backend |
| GET `/dispositivos/:id` | dispositivo e último status observado |
| PATCH `/dispositivos/:id` | altera nome; modo simulado é imutável |
| DELETE `/dispositivos/:id` | arquiva, preservando histórico |
| POST `/dispositivos/:id/zonas` | `{nome, plantaId?, calibracao?}` |
| GET `/dispositivos/:id/zonas` | zonas paginadas |
| PUT `/dispositivos/:id/zonas/:zonaId` | substitui nome, vínculo e calibração; null desvincula |
| PATCH `/dispositivos/:id/zonas/:zonaId` | altera apenas os campos enviados; retorna a zona em `data` |
| PUT `/plantas/:id/zona` | vincula a planta a uma zona existente; mantém nome e calibração |
| DELETE `/plantas/:id/zona` | libera a zona sem remover a planta, a zona ou seus históricos |
| GET `/dispositivos/:id/leituras` | histórico paginado, incluindo nível calculado |
| GET `/plantas/:id/leituras` | histórico da planta, preservado após mudança de zona |
| GET `/dispositivos/:id/eventos` | eventos paginados |
| GET `/dispositivos/:id/status` | histórico de estados paginado |
| GET `/dispositivos/:id/zonas/:zonaId/configuracao` | última configuração e estado do ACK |
| POST `/dispositivos/:id/zonas/:zonaId/sincronizacao` | publica nova versão; retorna 202 |

Vínculo com planta é opcional; quando informado, deve pertencer ao mesmo usuário, estar ativa e não ter outra zona. Cada leitura conserva a planta vinculada no instante de recebimento, mesmo após mudar a zona. Perfis e histórico de irrigações possuem [rotas próprias](irrigacao.md). O [dashboard](api.md#dashboard) resume as últimas leituras, as irrigações e o status informado pelos dispositivos.

Para vincular pela planta, envie `{"dispositivoId":"UUID_DO_DISPOSITIVO","zonaId":"UUID_DA_ZONA"}` ao `PUT /plantas/:id/zona`. O retorno é `200` com a zona em `data`. Repetir o mesmo vínculo retorna a zona sem alterá-la. Planta/dispositivo arquivado, recurso de terceiro ou zona fora do dispositivo retornam `404`. Uma zona ocupada por outra planta ou uma planta vinculada a outra zona retorna `409`. Leituras e irrigações anteriores mantêm seu vínculo original.

O `DELETE /plantas/:id/zona` não recebe corpo. Retorna `204` inclusive se a planta já estiver sem zona, e `404` se ela não existir ou pertencer a outro usuário. O dono pode liberar vínculos mesmo com planta ou dispositivo arquivado. Apenas o vínculo atual é removido; o histórico continua associado à planta original.

Para renomear uma zona sem alterar o restante, envie `{"nome":"Vaso da varanda"}` ao `PATCH /dispositivos/:id/zonas/:zonaId`. São aceitos `nome`, `plantaId` e `calibracao`, com pelo menos um campo. `plantaId: null` desfaz o vínculo e `calibracao: null` ativa o padrão do sensor de nível nas novas leituras ADC. Calibrações legadas continuam aceitas para compatibilidade: o objeto é substituído por inteiro. Planta já vinculada a outra zona retorna `409`; zona fora do dispositivo ou recursos indisponíveis ao usuário retornam `404`.

## Broker privado e hardware

### Teste do ESP32 físico no broker público

O programa de monitoramento está em [firmware/esp32_mqtt_monitoramento](../firmware/esp32_mqtt_monitoramento/README.md). Publica `simulado: false`, `umidadeSoloBruta`, `umidadeSoloPercentual` (índice relativo) e `nivelAguaBruto`, com QoS 1. O cadastro deve ser **Dispositivo físico**. O backend marca a escala do solo como `RELATIVA_CALIBRADA` quando recebe ADC bruto de um dispositivo físico. Essa escala não equivale às escalas dos perfis agronômicos.

Para essa bancada, habilite `MQTT_ENABLED=true`, `MQTT_TEST_MODE=true` e `MQTT_HARDWARE_MONITORING=true`, mantendo a URL e o prefixo compartilhados pela placa e pelo backend. A opção de monitoramento é desabilitada por padrão e só funciona fora de produção. Ela aceita leituras, status, ACKs e alertas de sensores físicos. Para registrar regas de bancada iniciadas localmente no Serial, habilite também `MQTT_HARDWARE_IRRIGATION=true`; sem essa opção, eventos de irrigação física continuam recusados. As configurações continuam exigindo `automacaoHabilitada: false`. O firmware permite um pulso manual de até 3 segundos no GPIO26 (LOW liga), iniciado por `r` e interrompido por `p`, com intervalo mínimo de 60 segundos. Não há comando remoto MQTT de acionamento. Veja as condições de partida e o roteiro no [guia do firmware](../firmware/esp32_mqtt_monitoramento/README.md#teste-real-de-bomba-e-registro-no-frontend). O broker público não autentica a origem dos dados. Reinicie a API após alterar o `.env`.

### Instalação com broker privado

O broker público permite que qualquer pessoa publique no tópico; UUID/prefixo não autenticam a origem. A exceção de bancada acima permite monitoramento físico sem acionamento. O backend bloqueia modo real (`MQTT_TEST_MODE=false`) sem URL mqtts, usuário e senha, e recusa `test.mosquitto.org` nesse modo. TLS verifica certificados normalmente; não há opção para desativar a verificação.

Modelos em `backend/mqtt/` mostram listener TLS e ACL. O administrador precisa fornecer certificados válidos, criar `passwords` com `mosquitto_passwd`, ajustar os caminhos e aplicar a ACL no broker. Use usuário `horta-backend` no backend e o UUID do dispositivo como username da placa; cada placa ganha senha exclusiva. A ACL permite que a placa publique apenas seus tópicos e leia apenas sua configuração. Configure `MQTT_PREFIX=horta` em ambos. Não versionar senhas/chaves. O backend não cria contas no broker automaticamente.

O simulador usa `MQTT_SIM_USERNAME` / `MQTT_SIM_PASSWORD`, separados das credenciais do backend. Requer `MQTT_SIM_DEVICE_ID` e `MQTT_SIM_ZONE_ID`. Interrompa com Ctrl+C para publicar OFFLINE.

Firmware real deve implementar esse contrato, calibração de solo e reservatório, fila de reenvio, reconexão, Last Will, validação e confirmação de configurações, bomba desligada no boot e proteções locais. O modelo/pinos/tensão dos sensores ainda não foram definidos, portanto não há firmware físico validado nesta entrega.

Referências: [MQTT.js](https://github.com/mqttjs/MQTT.js), [Mosquitto configuração/ACL/TLS](https://mosquitto.org/man/mosquitto-conf-5.html), [broker público](https://test.mosquitto.org/).

## Verificação

Na pasta `backend`, `npm.cmd test` executa no Jest os testes unitários e HTTP sem PostgreSQL ou broker. As requisições HTTP usam o `fetch` nativo do Node.js.

`npm.cmd run test:postgres` requer os executáveis do PostgreSQL para criar um banco temporário e testar persistência, deduplicação, isolamento e reversão e reaplicação das migrations. O cenário MQTT por TCP inicia o Mosquitto local quando encontra `C:\Program Files\mosquitto\mosquitto.exe` no Windows ou `/usr/sbin/mosquitto` nos demais ambientes. Sem esse executável, só esse cenário é ignorado. Não é preciso iniciar o broker manualmente nem usar um broker público ou o banco de desenvolvimento.
