const s = require("../../src/validators/mqttValidators");
const { testEnvironment } = require("../helpers/fixture");
const MqttService = require("../../src/services/MqttService");
const { randomUUID } = require("node:crypto");
const { calcularNivelAgua, resumirNivelAgua } = require("../../src/utils/reservatorio");
test("MQTT real exige TLS, credenciais e broker privado", () => {
  for (const overrides of [{}, { MQTT_URL: "mqtts://test.mosquitto.org:8883", MQTT_USERNAME: "x", MQTT_PASSWORD: "x" }]) expect(() => testEnvironment({ MQTT_ENABLED: "true", MQTT_TEST_MODE: "false", ...overrides })).toThrow();
  expect(testEnvironment({ MQTT_ENABLED: "true", MQTT_TEST_MODE: "false", MQTT_URL: "mqtts://broker.example:8883", MQTT_USERNAME: "x", MQTT_PASSWORD: "x" }).MQTT_ENABLED).toBe(true);
  expect(() => testEnvironment({ MQTT_PREFIX: "horta/#" })).toThrow();
});
test("configuração rejeita automação e calibração invertida", () => {
  const config = { intervaloLeituraSegundos: 5, automacaoHabilitada: false, calibracaoReservatorio: null };
  expect(s.config.safeParse(config).success).toBe(true);
  expect(s.config.safeParse({ ...config, automacaoHabilitada: true }).success).toBe(false);
  expect(s.config.safeParse({ ...config, calibracaoReservatorio: { distanciaVazioCm: 5, distanciaCheioCm: 30 } }).success).toBe(false);
});

test("monitoramento fisico e opt-in de bancada e nao enfraquece o modo real", () => {
  expect(testEnvironment().MQTT_HARDWARE_MONITORING).toBe(false);
  expect(testEnvironment({ MQTT_HARDWARE_MONITORING: "true" }).MQTT_HARDWARE_MONITORING).toBe(true);
  for (const overrides of [{ NODE_ENV: "production" }, { MQTT_TEST_MODE: "false" }]) {
    expect(() => testEnvironment({ MQTT_HARDWARE_MONITORING: "true", ...overrides })).toThrow();
  }
});
test("sensor de nível valida a leitura ADC e distingue zero de ausência de leitura", () => {
  const base = { versao: 1, mensagemId: randomUUID(), dispositivoId: randomUUID(), zonaId: randomUUID(),
    medidoEm: new Date().toISOString(), simulado: true, umidadeSoloPercentual: 24 };
  for (const nivelAguaBruto of [0, 1880, 4095, null]) {
    expect(s.sensores.safeParse({ ...base, nivelAguaBruto }).success).toBe(true);
  }
  for (const extra of [{}, { nivelAguaBruto: -1 }, { nivelAguaBruto: 4096 },
    { nivelAguaBruto: 1.5 }, { nivelAguaBruto: "1880" }, { nivelAguaBruto: 1880, distanciaAguaCm: 15 }]) {
    expect(s.sensores.safeParse({ ...base, ...extra }).success).toBe(false);
  }
  expect(s.sensores.safeParse({ ...base, distanciaAguaCm: 15 }).success).toBe(true);
  expect(s.sensores.safeParse({ ...base, nivelAguaBruto: 3500, umidadeSoloBruta: 2898 }).success).toBe(true);
  for (const umidadeSoloBruta of [-1, 4096, 1.5, "2898"]) {
    expect(s.sensores.safeParse({ ...base, nivelAguaBruto: 3500, umidadeSoloBruta }).success).toBe(false);
  }
  const calibracaoReservatorio = { tipo: "NIVEL_ANALOGICO", leituraVazio: 0, leituraCheio: 3000 };
  const config = { intervaloLeituraSegundos: 5, automacaoHabilitada: false, calibracaoReservatorio };
  expect(s.config.safeParse(config).success).toBe(true);
  for (const extra of [{ leituraCheio: 0 }, { leituraVazio: -1 }, { leituraCheio: 5000 },
    { leituraVazio: 1.5 }, { distanciaVazioCm: 30 }]) {
    expect(s.config.safeParse({ ...config, calibracaoReservatorio: { ...calibracaoReservatorio, ...extra } }).success).toBe(false);
  }
});

test("calcula o nível na faixa calibrada e mantém a calibração ultrassônica existente", () => {
  const calibration = { tipo: "NIVEL_ANALOGICO", leituraVazio: 200, leituraCheio: 3000 };
  for (const [nivelAguaBruto, expected] of [[200, 0], [1600, 50], [1880, 60], [3000, 100],
    [0, null], [3001, null], [null, null], [undefined, null]]) {
    expect(calcularNivelAgua(calibration, { nivelAguaBruto })).toBe(expected);
  }
  expect(calcularNivelAgua({ ...calibration, leituraVazio: 0 }, { nivelAguaBruto: 0 })).toBe(0);
  expect(calcularNivelAgua({ ...calibration, leituraVazio: 3000, leituraCheio: 200 }, { nivelAguaBruto: 1600 })).toBe(50);
  expect(calcularNivelAgua(calibration, { distanciaAguaCm: 17 })).toBeNull();
  expect(calcularNivelAgua(null, { nivelAguaBruto: 1600 })).toBeNull();
  expect(calcularNivelAgua({ distanciaVazioCm: 30, distanciaCheioCm: 5 }, { distanciaAguaCm: 17 })).toBe(52);
});
test("JSON inválido, payload grande e tópicos estranhos não acessam banco", async () => {
  const service = new MqttService({ env: testEnvironment(), database: { transaction() { throw new Error("Não deveria acessar banco"); } } });
  for (const [topic, payload] of [["outro/id/sensores", "{}"], [`${service.env.MQTT_PREFIX}/id/sensores`, "{"], [`${service.env.MQTT_PREFIX}/id/sensores`, "x".repeat(16385)]]) expect(await service.ingest(topic, Buffer.from(payload))).toBe(false);
});

test("mediana do exemplo ignora o pico e considera o limite 450 como reservatório baixo", () => {
  const readings = [440, 450, 3900, 445, 455];
  expect(resumirNivelAgua(readings)).toEqual({ nivelAguaMediana: 450, amostrasNivelAgua: 5,
    estadoReservatorio: "BAIXO", nivelAguaPercentual: null, nivelAguaValido: true });
  expect(readings).toEqual([440, 450, 3900, 445, 455]);
  expect(resumirNivelAgua([451]).estadoReservatorio).toBe("NORMAL");
  expect(resumirNivelAgua([0]).estadoReservatorio).toBe("BAIXO");
  expect(resumirNivelAgua([4095]).estadoReservatorio).toBe("NORMAL");
});

test("janela usa apenas cinco amostras, inicia com as disponíveis e reinicia após falha", () => {
  expect(resumirNivelAgua([0, 3500, 3600, 3700, 3800, 3900])).toMatchObject({
    nivelAguaMediana: 3700, amostrasNivelAgua: 5, estadoReservatorio: "NORMAL" });
  expect(resumirNivelAgua([3200, 3211])).toMatchObject({ nivelAguaMediana: 3205.5, amostrasNivelAgua: 2 });
  for (const invalid of [null, undefined, -1, 4096, "3210", 1.5]) {
    expect(resumirNivelAgua([3500, invalid])).toMatchObject({ nivelAguaMediana: null,
      amostrasNivelAgua: 0, estadoReservatorio: "SEM_LEITURA", nivelAguaValido: false });
    expect(resumirNivelAgua([3500, invalid, 3200])).toMatchObject({ nivelAguaMediana: 3200, amostrasNivelAgua: 1 });
  }
  expect(resumirNivelAgua([]).estadoReservatorio).toBe("SEM_LEITURA");
});


test("regas fisicas de bancada exigem opt-in explicito e nao permitem producao", () => {
  expect(testEnvironment().MQTT_HARDWARE_IRRIGATION).toBe(false);
  expect(testEnvironment({ MQTT_HARDWARE_MONITORING: "true", MQTT_HARDWARE_IRRIGATION: "true" }).MQTT_HARDWARE_IRRIGATION).toBe(true);
  for (const overrides of [{ MQTT_HARDWARE_MONITORING: "false" }, { NODE_ENV: "production" }, { MQTT_TEST_MODE: "false" }]) {
    expect(() => testEnvironment({ MQTT_HARDWARE_MONITORING: "true", MQTT_HARDWARE_IRRIGATION: "true", ...overrides })).toThrow();
  }
});
